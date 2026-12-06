/**
* @file main.c
* @brief Ark RTOS 在 QEMU `virt`（RISC-V RV32）上的验证示例
* @details 这不是一个"跑个空任务证明能启动"的最小例子，而是把内核真正会
*          依赖硬件的四条链路各自压一遍边：
*
*          1) **节拍**：CLINT 机器定时器每 500 us 进一次 trap，
*             tick 与 ms 时间必须同步增长（读数不一致就说明节拍换算错了）；
*          2) **任务切换**：两个任务 + 空闲任务三方轮转，靠 CLINT 软件中断
*             （PendSV 的对应物）完成，切换次数必须随节拍增长；
*          3) **同步原语**：信号量 create/post/wait 全部经 `ecall` 进内核，
*             这是对 trap 帧 a7/a0 约定与 mepc+4 的端到端验证；
*          4) **阻塞态唤醒**：任务用 arkrtos_task_wait() 挂进延时链，
*             到期由节拍唤醒 —— 走的是"trap 里改调度状态、软件中断里换栈"
*             这条最容易出问题的组合路径；
*          5) **U 模式 + PMP 内存保护**：任务 C 以 is_priv = 0 运行，
*             它读 CLINT（不在任何 PMP 窗口里）必须被打回并重启 ——
*             这条负对照是整套保护机制唯一的现场证据，不是推断。
*
*          打印全部走板级轮询 16550，不依赖 libc 的 printf。
*
* @note 启动顺序严格照 arkrtos_init.c 文件头的八步：
*       board_init → cfg_load → irq_init → kernel_module_init →
*       注册任务 → start_idle（内部再起节拍并开门闩）
* @author xw
*/

#include "arkrtos_cfg.h"
#include "arkrtos_init.h"
#include "arkrtos_task.h"
#include "arkrtos_hal.h"
#include "arkrtos_sync.h"      /* 内核侧 *_internal 接口 */
#include "arkrtos_config.h"
#include "arkrtos.h"
#include "arkrtos_board.h"
#include "arkrtos_blk.h"
#include "arkrtos_log.h"       /* 整行持锁：心跳行与 Shell 输出共用一个串口 */
#include "arkrtos_fs.h"
#include "arkrtos_vfs.h"
#include "arkrtos_shell.h"     /* arkrtos_shell_init()：内核 Shell 控制台 */
#include "arkrtos_ptable.h"
#if (ARKRTOS_USE_SMP == 1)
#include "arkrtos_smp.h"     /* 多核自检：在线掩码 / IPI 往返 */
#endif
#if (ARKRTOS_USE_ELF == 1)
#include "hello32_blob.h"
#endif
#if (ARKRTOS_USE_ARKVM == 1)
#include "hello_arkvm_blob.h"
#include "svc_demo_arkvm_blob.h"
#include "lx_demo_arkvm_blob.h"
#include "arkrtos_arkvm.h"   /* arkrtos_arkvm_shell_cmd：开机自检直接调它 */
#endif
#include "arkrtos_crash.h"
#include "arkrtos_guard.h"   /* 心跳窗口守卫（ARKRTOS_USE_KERNEL_GUARD） */
#include "drvblk.h"

/* 任务栈：RISC-V 没有硬件压栈，只有软件帧，512 字（2 KB）很宽裕。
 * 栈必须是静态的（QEMU 上也没有堆分配器可用）。 */
#define TASK_STACK_WORDS     512u
/* 本目标实测深度 504 B（1 KB 与 4 KB 两档读数一致，说明不是被截断的），
 * 仍与 la64 同取 1024 字 = 4 KB：三个示例的 idle 栈尺寸保持一致，避免
 * 「换个目标就换一套余量」的隐性口径漂移。见 docs/QEMU模拟器移植与验证.md
 * §5.13.4 复核。 */
#define IDLE_STACK_WORDS     1024u
#define FS_STACK_WORDS       1024u   /* 存储链路实测最深的栈（见 s_stack_fs） */

static uint32 s_stack_a[TASK_STACK_WORDS];
static uint32 s_stack_b[TASK_STACK_WORDS];
static uint32 s_stack_u[TASK_STACK_WORDS];
static uint32 s_stack_rx[TASK_STACK_WORDS];
/* 存储任务单独给 4 KB：littlefs + VFS + 日志格式化这条链是本示例里
 * 最深的调用栈 —— 2 KB 时 shell `stack` 命令实测峰值就已到 1408/2048
 * （68%），而写文件/挂载的瞬时峰值比这个观测点还深。栈不够的后果不是
 * "变慢"，是回到别处的一个随机指针（本轮就抓到过一次 memcpy 从 0x100
 * 读的事故），所以这里按实测留一倍余量，不按"看起来够"留。 */
static uint32 s_stack_fs[FS_STACK_WORDS];
#if (ARKRTOS_USE_ARKVM == 1)
/* 开机自检任务要跑一次完整的 vm run（VFS 读 + 控制台格式化），
 * 单独开栈是为了让它能阻塞 2 s 而不占着 FS 任务的栈。 */
static uint32 s_stack_vmdemo[2048u];   /* 8 KB：vm run 走到 VFS 读 + 控制台格式化，实测 2 KB 不够 */
#endif
static uint32 s_idle_stack[IDLE_STACK_WORDS];

static int32 s_sem = -1;
static int32 s_sem_uart = -1;   /* 串口接收：ISR 里 post、任务里 wait */

/* 统计变量：让读数本身可被观察，而不是"看起来在跑" */
static volatile uint32 s_a_loops = 0u;
static volatile uint32 s_b_loops = 0u;

/**
* @brief 任务 A：周期性打印节拍与毫秒时间，并释放一次信号量
* @details 500 ms 一个周期。两次打印之间的差值就是节拍读数，能直接看出
*          定时器是不是按 10 MHz / 500 us 在走。
*/
static void task_a(void)
{
    uint32 tick_prev = 0u;
    uint32 ms_prev   = 0u;
    uint32 round     = 0u;

    for(;;)
    {
        uint32 tick = arkrtos_kernel_get_tick();
        /* 毫秒由节拍换算，不经 SVC：内核任务跑在内核态，SVC 是给 App 的
         * 入口；在调度器内部拿 SVC 换毫秒只是多一次 ecall 往返。 */
        uint32 ms   = (tick * ARKRTOS_TICK_PERIOD_US) / 1000u;

        /* SVC 通路自检。内核任务跑在内核态，本可以直接读节拍；这里每轮
         * 仍走一次 ecall（arkrtos_get_time_ms），把 「trap → SVC_Server →
         * 返回 a0」整条链也当成被测对象：它坏了，ms_svc 就会和 ms 对不上。
         *
         * 两侧紧贴同一个时刻取值，容差才只需要 ±1 ms：中间若隔着一整行
         * 打印（16550 上一轮就是 2~3 ms），会打出假的 SVC_MISMATCH。
         * 两次读数都在取锁之前，整行锁只包打印、不横跨 ecall —— 否则
         * ecall 里的控制台写会撞上自己正持有的锁。 */
        uint32 ms_now = (arkrtos_kernel_get_tick() * ARKRTOS_TICK_PERIOD_US) / 1000u;
        uint32 ms_svc = arkrtos_get_time_ms();
        const char *p_svc = (ms_svc + 1u < ms_now || ms_now + 1u < ms_svc)
                            ? " SVC_MISMATCH" : " svc_ok";

        ARKRTOS_CONSOLE_PRINTF("[A] round=%lu tick=%lu d_tick=%lu ms=%lu d_ms=%lu ms_svc=%lu%s\n", (unsigned long)(round), (unsigned long)(tick), (unsigned long)(tick - tick_prev), (unsigned long)(ms), (unsigned long)(ms - ms_prev), (unsigned long)(ms_svc), p_svc);

        tick_prev = tick;
        ms_prev   = ms;
        round++;
        s_a_loops++;

        /* 释放信号量：唤醒任务 B */
        (void)arkrtos_sem_post_internal(s_sem);

        /* 阻塞 500 ms：挂进延时链，由节拍唤醒 */
        arkrtos_task_wait_internal(500u);
    }
}

/**
* @brief 任务 B：等信号量，拿到就打印一次
* @details 与 A 的 500 ms 周期一一对应。B 的 round 落后 A 一拍是正常的
*          （A 先 post 再 sleep，B 被唤醒后要等下一次调度）。
*/
static void task_b(void)
{
    uint32 round = 0u;

    for(;;)
    {
        if(arkrtos_sem_wait_internal(s_sem, -1) == 0)
        {
            round++;
            s_b_loops++;


            ARKRTOS_CONSOLE_PRINTF("[B] woke, round=%lu tick=%lu\n", (unsigned long)(round), (unsigned long)(arkrtos_kernel_get_tick()));
        }
    }
}

/* ============================================================
 * 任务 C'：中断驱动串口接收
 * @details 这一条验证的是「外设中断能不能从 PLIC 一路走到内核里，并且
 *          在中断里唤醒一个任务」。三件事各有一个读数：
 *          1) `isr=`   串口 ISR 进了多少次（来自板级计数器）—— 证明 PLIC
 *                      的 claim/complete 通了，不是轮询装出来的；
 *          2) `rx=`    中断里收了多少字节 —— 证明 16550 的 RDA 中断真的
 *                      被清干净了（没清干净会中断风暴，节拍会停）；
 *          3) `wake=`  本任务被信号量唤醒的次数 —— 信号量是在 **ISR 里**
 *                      post 的，唤醒则发生在中断返回之后（本 port 的换栈
 *                      不在 trap 里做，而是靠 mret 之后取走的软件中断）。
 *          回显本身（把收到的字节原样打回去）也走同一个串口，所以终端
 *          上看到 "[R] ... -> hello" 就是端到端证据。
 * ============================================================ */
static volatile uint32 s_rx_wakes = 0u;

/* 唤醒报告的上次打印时刻（ms）。只用于给"控制台归 shell"模式节流，
 * 免得每敲一个字符就插一行，把交互界面糊满。 */
static uint32 s_rx_report_ms = 0u;

/**
* @brief 串口接收钩子（在中断里执行）
* @details 只做一件事：post 信号量。这里刻意**不**直接调用调度器的切换
*          函数 —— 中断里能做的只应该是"唤醒谁"，"换给谁"由内核在中断
*          返回后的软件中断里决定。
*/
void arkrtos_board_uart_rx_hook(uint8 byte)
{
    (void)byte;
    (void)arkrtos_sem_post_from_isr(s_sem_uart);
}

static void task_rx(void)
{
    for(;;)
    {
        if(arkrtos_sem_wait_internal(s_sem_uart, -1) == 0)
        {
            s_rx_wakes++;

#if (SHELL_ENABLE == 1)
            /* 有 shell 时，控制台归 shell 独占：同一个 16550 RX 环形缓冲只能
             * 有一个读者，本任务再去 read 会把用户刚敲的命令字节吃掉（实测
             * 表现为"提示符在、输入没反应"）。所以这里只把"ISR 里 post 的
             * 信号量真的把阻塞任务唤醒了"这件事打出来 —— 这仍然是中断链路
             * 的证据，而且是逐字节的（rx= 由 ISR 累加）。
             *
             * 但**每条命令都打一行会把交互界面糊满**（每敲一个字符唤醒一次），
             * 所以这里按 1 s 节流：唤醒次数是累计值，报告频率与打字速度无关。
             * 判据仍然是"这一行出现过、且 isr/rx 非零"。 */
            {
                uint32 now = arkrtos_kernel_get_time();

                if((now - s_rx_report_ms) < 1000u)
                {
                    continue;
                }
                s_rx_report_ms = now;
            }


            ARKRTOS_CONSOLE_PRINTF("[R] wake=%lu isr=%lu rx=%lu drop=%lu (console owned by shell)\n", (unsigned long)(s_rx_wakes), (unsigned long)(arkrtos_board_uart_isr_count()), (unsigned long)(arkrtos_board_uart_rx_bytes()), (unsigned long)(arkrtos_board_uart_rx_dropped()));
#else
            uint8 buf[32];
            uint32 n;
            uint32 i;

            /* 没有 shell：本任务独占控制台 RX，边收边回显（D-2 的证据）。
             * 一次可能收到多个字节（FIFO/粘贴），全部取完再打印。 */
            for(;;)
            {
                n = arkrtos_board_uart_rx_read(buf, (uint32)sizeof(buf));
                if(n == 0u)
                {
                    break;
                }

                int32 held = ARKRTOS_CONSOLE_LINE_BEGIN();

                ARKRTOS_CONSOLE_PRINTF("[R] wake=%lu n=%lu isr=%lu rx=%lu drop=%lu -> ", (unsigned long)(s_rx_wakes), (unsigned long)(n), (unsigned long)(arkrtos_board_uart_isr_count()), (unsigned long)(arkrtos_board_uart_rx_bytes()), (unsigned long)(arkrtos_board_uart_rx_dropped()));

                for(i = 0u; i < n; i++)
                {
                    if((buf[i] >= 0x20u) && (buf[i] < 0x7Fu))
                    {
                        ARKRTOS_CONSOLE_PRINTF("%c", (char)buf[i]);
                    }
                    else
                    {
                        ARKRTOS_CONSOLE_PRINTF("%c", '.');
                    }
                }
                ARKRTOS_CONSOLE_PRINTF("\n");
                ARKRTOS_CONSOLE_LINE_END(held);
            }
#endif /* SHELL_ENABLE */
        }
    }
}

/* ============================================================
 * 任务 C：U 模式负对照（内存保护自检）
 * @details 这个任务以 is_priv = 0 注册，运行在 **U 模式**。三件事各验一条：
 *          1) 打印走板级给定的外设窗（UART 4 KB RW）—— 证明窗口本身是通的，
 *             不是"什么都没给、所以什么都没跑"；
 *          2) 读毫秒时间走 arkrtos_get_time_ms()（照旧是 ecall），
 *             证明 U 模式的 trap 入口（mcause = 8）也接得住；
 *          3) 故意读 CLINT（0x02000000）—— 该地址不在任何 PMP 窗口里。
 *             M 模式读它是合法的（PMP 不管 M），U 模式读它必然被拒
 *             （mcause = 5，mtval = 目标地址）。真被拦住时下面那行
 *             "UNEXPECTED / no isolation" 永远打不出来，这是本用例的防假绿。
 *          每次故障后内核记 MEMFAULT 并把任务重启，round 接着涨，
 *          所以连续三条 [U] round=N 本身就是"拦住了 + 能恢复"的证据。
 * @note 本任务由内核注册（rom_start = 0），因此拿到的是内核代码窗 + 整片
 *       内核 RAM —— 隔离的是**特权级**（U 碰不到窗口外的地址、执行不了
 *       csrw），不是任务间隔离。任务间隔离要等 App 镜像走 loader 拿到
 *       自己的 slot，见 docs/QEMU模拟器移植与验证.md 的未完成项。
 * ============================================================ */
#define U_FAULT_ROUNDS       3u
#define RV_CLINT_PROBE_ADDR  0x02000000u

static volatile uint32 s_u_rounds = 0u;

/* port 层的 ecall 来源计数（mcause=8 来自 U，11 来自 M）。放在这里读，
 * 是为了让"这个任务真的在 U 模式"变成可读数字，而不是靠"没崩"推断。 */
extern volatile uint32 g_rv_ecall_u;
extern volatile uint32 g_rv_ecall_m;

static void task_u(void)
{
    uint32 round = s_u_rounds + 1u;

    s_u_rounds = round;

    ARKRTOS_CONSOLE_PRINTF("[U] round=%lu t=%lu ms ecall_u=%lu ecall_m=%lu\n", (unsigned long)(round), (unsigned long)(arkrtos_get_time_ms()), (unsigned long)(g_rv_ecall_u), (unsigned long)(g_rv_ecall_m));

    if(round <= U_FAULT_ROUNDS)
    {
        volatile uint32 *p_probe = (volatile uint32 *)RV_CLINT_PROBE_ADDR;
        uint32 v;

        ARKRTOS_CONSOLE_PRINTF("[U] reading CLINT (outside every PMP window) ...\n");

        /* 这一句是整条用例的判据：U 模式下它必须 trap，永不返回。 */
        v = *p_probe;

        ARKRTOS_CONSOLE_PRINTF("[U] UNEXPECTED: read=0x%08lx -> no isolation\n", (unsigned long)(v));
    }

    /* 第四条负对照：写 CSR。特权级隔离除了“碰不到窗口外地址”，还有一条
     * “改不了控制寄存器”。U 模式执行任何 csr 写指令会被硬件报 mcause=2
     * （非法指令），port 层把它归入越权处理（与 PMP 拒绝同一个出口）。
     * 没接这条之前实测：U 任务只要碰一下内核内部函数就 FATAL: mcause=0x2。 */
    if(round == (U_FAULT_ROUNDS + 1u))
    {
        ARKRTOS_CONSOLE_PRINTF("[U] writing mstatus (privileged CSR) ...\n");

        /* 这一句必须在 U 模式 trap，永不返回。 */
        __asm__ volatile("csrsi mstatus, 8" ::: "memory");

        ARKRTOS_CONSOLE_PRINTF("[U] UNEXPECTED: csrsi mstatus ok -> no isolation\n");
    }

    /* 尾部循环的两条约束，都是实测踩出来的：
     *  a) 不能用 arkrtos_task_delay() 当循环体：它是 SVC → port 忙等，而 SVC
     *     在 trap 里执行时 mstatus.MIE = 0，忙等全程关中断；实测 200 ms 忙等
     *     让节拍只按 ~5 Hz 前进、A/B 永远排不上（8 s 宿主只跑出 18 个 tick）。
     *  b) 不能用 arkrtos_task_wait_internal()：它是内核内部函数，开头就
     *     ARKRTOS_DISABLE_IRQ()（csrrc），U 模式一执行就是 mcause=2。
     * 所以走 App 侧的 SVC 接口 arkrtos_task_wait()，一次 2 ms 忙等保留下来
     * 当 SVC 通路的轻量探针（ecall_u 仍会随轮次增长），真正的让出 CPU 靠它。 */
    for(;;)
    {
        arkrtos_task_delay(2000u);
        arkrtos_task_wait(1000u);
    }
}

/* ============================================================
 * 任务 D：存储栈自检（块设备 → littlefs → VFS → procfs）
 * @details 这一条链路是「全功能」考题里最容易被跳过的一段：不做它，示例里
 *          只剩调度器与两个同步原语，“文件系统能挂载、能读写、路径能解析”
 *          全都只是文档上的话。四道读数：
*
*          1) 块设备：ram0 注册成功且能起得来（见 board/qemu_riscv32/drvblk.c）；
*          2) littlefs：format 一个 512 KB 的卷，再 mount 上去（挂载不格式化，
*             所以必须先 format，这是它自己的契约）；
*          3) VFS：把同一个卷挂到 /mnt/ram，按路径写一个文件再读回来逐字节对比；
*          4) procfs：读 /proc/version，证明 VFS 的另一个驱动也在岗。
*
*          另加一条**负对照**：对已经写过的偏移再写一次（不擦），块设备必须
*          回 -1。这是 NOR 语义“只能 1→0”的现场证据，也是“写成功”这个读数
*          唯一能证明自己不是空转的地方。
*
* @note 本任务跑一次就阻塞到底。它必须在内核模块初始化之后（VFS 与文件系统
*       的模块状态在那里建），且在调度启动之后（它要用信号量/延时以外的
*       普通阻塞——这里用 arkrtos_task_wait）。
 * ============================================================ */
static volatile uint32 s_fs_ok = 0u;

static int fs_list_cb(const char *name, const arkrtos_vfs_stat_t *st, void *arg)
{
    (void)arg;

    ARKRTOS_CONSOLE_PRINTF("  %s%s size=%lu\n", name,
                          ((st != 0) &&
                           ((st->mode & ARKRTOS_VFS_S_IFMT) == ARKRTOS_VFS_S_IFDIR)) ? "/" : "",
                          (unsigned long)((st != 0) ? (uint32)st->size : 0u));

    return 0;
}

static void task_fs(void)
{
    const arkrtos_blk_dev_t *dev;
    uint8 rbuf[64];
    uint32 n = 0u;
    uint32 i;
    uint32 diff = 0u;
    int32 rc;
    const char *msg = "ark rv32 vfs ok\n";
    uint32 ok = 1u;

    /* ---- 1) 块设备 ---- */
    dev = arkrtos_blk_find(ARKRTOS_QEMU_BLK_NAME);
    ARKRTOS_CONSOLE_PRINTF("[FS] blk %s found=%lu", ARKRTOS_QEMU_BLK_NAME, (unsigned long)((dev != 0) ? 1u : 0u));
    if(dev == 0)
    {
        ARKRTOS_CONSOLE_PRINTF(" -> no storage, skip\n");
        for(;;) { arkrtos_task_wait(1000u); }
    }

    rc = arkrtos_blk_init(dev);
    ARKRTOS_CONSOLE_PRINTF(" init=%lu size=%lu erase=%lu\n", (unsigned long)((uint32)(rc == 0 ? 1u : 0u)), (unsigned long)(arkrtos_blk_size(dev)), (unsigned long)(ARKRTOS_QEMU_BLK_ERASE));

    /* ---- 2) littlefs：format 再 mount ---- */
    rc = arkrtos_fs_format(ARKRTOS_QEMU_BLK_NAME, 0u, (uint32)ARKRTOS_QEMU_BLK_SIZE);
    ARKRTOS_CONSOLE_PRINTF("[FS] format rc=%lu", (unsigned long)((uint32)rc));
    if(rc != 0)
    {
        ARKRTOS_CONSOLE_PRINTF(" last_error=%lu -> FAIL\n", (unsigned long)((uint32)arkrtos_fs_last_error()));
        ok = 0u;
    }
    ARKRTOS_CONSOLE_PRINTF("\n");

    /* format 成功时会自己把卷挂上；接下来走 VFS 的挂载点，所以先摘掉，
     * 让 arkrtos_vfs_mount_volume() 按同一窗口重新挂一次（它会把几何对齐核对）。 */
    if(ok != 0u)
    {
        (void)arkrtos_fs_unmount();
    }

    /* ---- 3) VFS：/mnt/ram ---- */
    if(ok != 0u)
    {
        rc = arkrtos_vfs_init();
        ARKRTOS_CONSOLE_PRINTF("[FS] vfs_init rc=%lu", (unsigned long)((uint32)rc));

        rc = arkrtos_vfs_mount_volume(ARKRTOS_QEMU_BLK_NAME, 0u,
                                     (uint32)ARKRTOS_QEMU_BLK_SIZE, "/mnt/ram");
        ARKRTOS_CONSOLE_PRINTF(" mount rc=%lu mounts=%lu\n", (unsigned long)((uint32)rc), (unsigned long)((uint32)arkrtos_vfs_mount_count()));
        if(rc != 0)
        {
            ok = 0u;
        }
    }

    /* ---- 3b) 按路径写一个文件，再读回来逐字节对比 ---- */
    if(ok != 0u)
    {
        rc = arkrtos_vfs_write_file("/mnt/ram/hello.txt", (const uint8 *)msg, 17u);
        ARKRTOS_CONSOLE_PRINTF("[FS] write rc=%lu", (unsigned long)((uint32)rc));

        rc = arkrtos_vfs_read_file("/mnt/ram/hello.txt", rbuf, (uint32)sizeof(rbuf), &n);
        ARKRTOS_CONSOLE_PRINTF(" read rc=%lu len=%lu", (unsigned long)((uint32)rc), (unsigned long)(n));

        /* 逐字节对比：长度不对或内容不对都算失败，不给“差不多对”的结论。
         * 自己写循环而不是调 memcmp：本目标 -nostdlib，字符串函数全部来自
         * libc_shim.c，而那里没有 memcmp 的宽原型保证；这里不需要任何技巧。 */
        diff = 0u;
        if(n != 17u)
        {
            diff = 1u;
        }
        else
        {
            for(i = 0u; i < n; i++)
            {
                if(rbuf[i] != (uint8)msg[i]) { diff = 1u; break; }
            }
        }
        if(diff != 0u)
        {
            ok = 0u;
            ARKRTOS_CONSOLE_PRINTF(" -> MISMATCH");
        }
        else
        {
            ARKRTOS_CONSOLE_PRINTF(" -> match");
        }
        ARKRTOS_CONSOLE_PRINTF("\n");
    }

#if (ARKRTOS_USE_ARKVM == 1)
    /* ---- 3b3) .arkvm 示例落进 ramfs ----
     * 与上一段同一个理由：QEMU 没有宿主文件注入通道，数组只是把文件送到
     * 板子上的手段；`vm run /mnt/ram/hello` 读的还是 VFS 里的这个文件。 */
    if(ok != 0u)
    {
        rc = arkrtos_vfs_write_file("/mnt/ram/hello",
                                    (const uint8 *)ark_example_hello_arkvm,
                                    (uint32)ARK_EXAMPLE_HELLO_ARKVM_LEN);
        ARKRTOS_CONSOLE_PRINTF("[ARKVM] write hello rc=%lu bytes=%lu\n",
                               (unsigned long)((uint32)rc),
                               (unsigned long)((uint32)ARK_EXAMPLE_HELLO_ARKVM_LEN));
        if(rc != 0)
        {
            ok = 0u;
        }
    }

    /* M3 系统服务示例（event/sem/mq/timer/mempool/fs/net 七类）。与 hello 同一
     * 手法：blob 只负责送进 VFS，真正执行走 `vm run /mnt/ram/svc_demo.arkvm`。 */
    if(ok != 0u)
    {
        rc = arkrtos_vfs_write_file("/mnt/ram/svc_demo.arkvm",
                                    (const uint8 *)ark_example_svc_demo_arkvm,
                                    (uint32)ARK_EXAMPLE_SVC_DEMO_ARKVM_LEN);
        ARKRTOS_CONSOLE_PRINTF("[ARKVM] write svc_demo rc=%lu bytes=%lu\n",
                               (unsigned long)((uint32)rc),
                               (unsigned long)((uint32)ARK_EXAMPLE_SVC_DEMO_ARKVM_LEN));
        if(rc != 0)
        {
            ok = 0u;
        }
    }

    /* M4 Linux 人格示例（ark_vm tests/linux/uname01 的容器）：guest 走 Linux
     * 号表（uname/getpid/gettid/getcwd/sched_yield），装载时 `--linux` 决定人格。
     * 同样只是把文件送进 VFS，真正执行走 `vm run --linux /mnt/ram/lx_demo.arkvm`。 */
    if(ok != 0u)
    {
        rc = arkrtos_vfs_write_file("/mnt/ram/lx_demo.arkvm",
                                    (const uint8 *)ark_example_lx_demo_arkvm,
                                    (uint32)ARK_EXAMPLE_LX_DEMO_ARKVM_LEN);
        ARKRTOS_CONSOLE_PRINTF("[ARKVM] write lx_demo rc=%lu bytes=%lu\n",
                               (unsigned long)((uint32)rc),
                               (unsigned long)(ARK_EXAMPLE_LX_DEMO_ARKVM_LEN));
        if(rc != 0)
        {
            ok = 0u;
        }
    }
#endif

#if (ARKRTOS_USE_ELF == 1)
    /* ---- 3b2) ELF32 示例程序落进 ramfs ----
     * 数组只是把文件送到板子上的手段（QEMU 没有宿主文件注入通道）；
     * 装载器读的是 VFS 里的这个文件。随后在 shell 里
     *     exec /mnt/ram/hello32 a b c
     * 走真正的装载路径。 */
    if(ok != 0u)
    {
        rc = arkrtos_vfs_write_file("/mnt/ram/hello32",
                                    (const uint8 *)ark_example_hello32,
                                    (uint32)ARK_EXAMPLE_HELLO32_LEN);
        ARKRTOS_CONSOLE_PRINTF("[ELF32] write hello32 rc=%lu bytes=%lu\n", (unsigned long)((uint32)rc), (unsigned long)((uint32)ARK_EXAMPLE_HELLO32_LEN));
        if(rc != 0)
        {
            ok = 0u;
        }
    }
#endif

    /* ---- 3c) 列目录 + 读 procfs ---- */
    if(ok != 0u)
    {
        ARKRTOS_CONSOLE_PRINTF("[FS] ls /mnt/ram:\n");
        (void)arkrtos_vfs_list("/mnt/ram", fs_list_cb, 0);

        rc = arkrtos_vfs_read_file("/proc/version", rbuf, (uint32)sizeof(rbuf) - 1u, &n);
        if((rc == 0) && (n > 0u))
        {
            /* 只打前 40 字节：内容是内核版本串，长度由它自己决定 */
            if(n > 40u) { n = 40u; }
            ARKRTOS_CONSOLE_PRINTF("[FS] /proc/version: ");
            for(i = 0u; i < n; i++)
            {
                ARKRTOS_CONSOLE_PRINTF("%c", (char)(((rbuf[i] >= 0x20u) && (rbuf[i] < 0x7Fu)) ? rbuf[i] : (uint8)'.'));
            }
            ARKRTOS_CONSOLE_PRINTF("\n");
        }
        else
        {
            ARKRTOS_CONSOLE_PRINTF("[FS] /proc/version rc=%lu -> FAIL\n", (unsigned long)((uint32)rc));
            ok = 0u;
        }
    }

    /* ---- 4) 负对照：不擦就覆写，NOR 语义必须拒绝 ---- */
    {
        const uint8 probe[4] = { 0x11u, 0x22u, 0x33u, 0x44u };
        uint32 rej_before = arkrtos_board_blk_write_rejected();

        /* 卷的首个 4 字节已经被 littlefs 写过，此刻不可能是 0xFF */
        rc = arkrtos_blk_write(dev, 0u, probe, 4u);
        ARKRTOS_CONSOLE_PRINTF("[FS] overwrite-without-erase rc=%lu rejected=%lu", (unsigned long)((uint32)rc), (unsigned long)(arkrtos_board_blk_write_rejected() - rej_before));
        if(rc != -1)
        {
            ARKRTOS_CONSOLE_PRINTF(" -> UNEXPECTED: NOR semantics not enforced");
            ok = 0u;
        }
        ARKRTOS_CONSOLE_PRINTF("\n");
    }

    ARKRTOS_CONSOLE_PRINTF("[FS] counters written=%lu rejected=%lu erases=%lu\n", (unsigned long)(arkrtos_board_blk_bytes_written()), (unsigned long)(arkrtos_board_blk_write_rejected()), (unsigned long)(arkrtos_board_blk_erase_count()));

    s_fs_ok = ok;
    ARKRTOS_CONSOLE_PRINTF("%s", ok ? "[FS] PASS\n" : "[FS] FAIL\n");

    for(;;)
    {
        arkrtos_task_wait(1000u);
    }
}

#if (ARKRTOS_USE_SMP == 1)
/* ============================================================
 * SMP 自检（只在 ARKRTOS_USE_SMP=1 的镜像里编进来）
 * @details 与 LA64 那份（example/qemu_loongarch64/main.c）同一条判据，
 *          但这里量的是另一条硬件通路：CLINT/ACLINT 的 msip。
 *          1) 有界自旋等在线掩码长成「每核一位」；
 *          2) 对每个次核「一发一等」地发 5 次 IPI，等它的 ipi_count 涨到 5。
 *          为什么一发一等：msip 是**挂起位**，连发 N 次只会合并成一次中断，
 *          连发 5 次收到 1 次会被误读成通路坏了。
 * ============================================================ */
#define SMP_SELF_TEST_IPI     5u
#define SMP_SELF_TEST_SPIN    20000000u

static void arkrtos_smp_self_test(void)
{
    uint32 cpu;
    uint32 i;
    uint32 full;
    uint32 online = 0u;
    uint32 sent_ok = 1u;
    uint32 spin;

#if (ARKRTOS_CPU_NUM < 2)
    ARKRTOS_CONSOLE_PRINTF("[smp] cpus=1 ipi=0 result=skip(no secondary)\n");
    return;
#else
    full = ((uint32)1u << (uint32)ARKRTOS_CPU_NUM) - 1u;

    for(i = 0u; i < SMP_SELF_TEST_SPIN; i++)
    {
        online = arkrtos_smp_online_mask_get();
        if(online == full)
        {
            break;
        }
        arkrtos_port_spin_hint();   /* 不用 WFI：此刻定时器还没起 */
    }

    /* 写 cpus= 而不是 cores=：这个数字是编译期 ARKRTOS_CPU_NUM，
     * 真正起来了几个核看 mask。-smp 1 跑这份镜像时
     * cpus=2 mask=0x1，不能读成「两个核都在」。 */
    ARKRTOS_CONSOLE_PRINTF("[smp] cpus=%lu mask=0x%08lx", (unsigned long)((uint32)ARKRTOS_CPU_NUM), (unsigned long)(online));
    if(online != full)
    {
        ARKRTOS_CONSOLE_PRINTF(" ipi=0 result=FAIL(secondary offline)\n");
        return;
    }

    for(cpu = 1u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
    {
        for(i = 1u; i <= SMP_SELF_TEST_IPI; i++)
        {
            if(arkrtos_smp_send_ipi(cpu) != 0)
            {
                sent_ok = 0u;
                break;
            }
            for(spin = 0u; spin < SMP_SELF_TEST_SPIN; spin++)
            {
                if(arkrtos_smp_cpu[cpu].ipi_count >= i)
                {
                    break;
                }
                arkrtos_port_spin_hint();
            }
            if(arkrtos_smp_cpu[cpu].ipi_count < i)
            {
                sent_ok = 0u;
                break;
            }
        }
    }

    ARKRTOS_CONSOLE_PRINTF(" sent=%lu ipi1=%lu%s", (unsigned long)(sent_ok), (unsigned long)(arkrtos_smp_cpu[1].ipi_count), sent_ok ? " result=ok\n" : " result=FAIL(ipi not received)\n");
#endif
}
#endif /* ARKRTOS_USE_SMP == 1 */

/**
* @brief 进入空闲上下文并启动调度
* @details 顺序不可换：
*          1) enter_idle：把 sp 换到空闲栈（RISC-V 上必须是汇编）；
*          2) start_timer：节拍开始走；
*          3) switch_enable：打开切换门闩并立刻置一次软件中断，
*             第一个任务在这一步之后才开始运行；
*          4) 之后进入 WFI 循环，CPU 只在有中断时醒来。
*/
#if (ARKRTOS_DEMO_HWSAFE == 1)
/* ============================================================
 * A5：遗言机制在非 ARM 上的三条通道（QEMU 算上板，不是真机）
 * @details 三个任务的生死形态各不相同，因此三条通道互不顶替：
 *            task_hw_dead_will —— 开 led0、留遗言（ctrl 0 = 关），正常退出；
 *            task_hw_dead_cb   —— 开 led1、**不留遗言**，正常退出
 *                                 （内核必须退回驱动注册的安全态回调）；
 *            task_hw_hold      —— 开 led2 并一直活着（台账里始终有所有者，
 *                                 证明中和只针对死者）。
 *          读完应看到 hwsafe: devs=3 owners=1 neutralized=2 (will=1 cb=1)，
 *          以及 led0=0 led1=0 led2=1。
 * ============================================================ */
#include "arkrtos_hwsafe.h"
#include "arkrtos_dev.h"   /* 内核侧 *_internal：演示任务跑在内核态 */

extern uint32 arkrtos_board_hw_demo_safe_hits(void);
extern uint32 arkrtos_board_hw_demo_level(uint32 idx);

static uint32 s_hw_stack_dead_will[TASK_STACK_WORDS];
static uint32 s_hw_stack_dead_cb[TASK_STACK_WORDS];
static uint32 s_hw_stack_hold[TASK_STACK_WORDS];

static void task_hw_dead_will(void)
{
    /* 这三个演示任务是**内核任务**，名字/参数块都在内核 Flash 里，走 App 侧
     * （SVC）的 arkrtos_dev_open() 会被 arkrtos_kernel_user_name_ok() 按
     * 「不在用户 RAM / 固件窗口内」拒掉。所以这里用内核侧 *_internal 入口，
     * 与 task_fs / shell 打开 ttyS0 的方式一致。 */
    int32 h = arkrtos_dev_open_internal("led0", 0u);
    int32 rc = arkrtos_hwsafe_set_will("led0", arkrtos_current_task_id, 0, 0);

    ARKRTOS_CONSOLE_PRINTF("[hwsafe] task %lu opened led0 level=%lu will_rc=%lu handle=%lu -> exits normally\n", (unsigned long)((uint32)arkrtos_current_task_id), (unsigned long)(arkrtos_board_hw_demo_level(0u)), (unsigned long)((uint32)rc), (unsigned long)((uint32)h));

    arkrtos_task_kill_internal();
    for(;;)
    {
    }
}

static void task_hw_dead_cb(void)
{
    int32 h = arkrtos_dev_open_internal("led1", 0u);

    ARKRTOS_CONSOLE_PRINTF("[hwsafe] task %lu opened led1 level=%lu no will, handle=%lu -> exits normally\n", (unsigned long)((uint32)arkrtos_current_task_id), (unsigned long)(arkrtos_board_hw_demo_level(1u)), (unsigned long)((uint32)h));

    arkrtos_task_kill_internal();
    for(;;)
    {
    }
}

static void task_hw_hold(void)
{
    int32 h = arkrtos_dev_open_internal("led2", 0u);

    ARKRTOS_CONSOLE_PRINTF("[hwsafe] task %lu holds led2 (live owner), handle=%lu\n", (unsigned long)((uint32)arkrtos_current_task_id), (unsigned long)((uint32)h));

    arkrtos_task_wait_internal(500u);

    ARKRTOS_CONSOLE_PRINTF("[hwsafe] after deaths: devs=%lu owners=%lu neutralized=%lu safe_hits=%lu led0=%lu led1=%lu led2=%lu\n", (unsigned long)((uint32)arkrtos_hwsafe_dev_count()), (unsigned long)((uint32)arkrtos_hwsafe_owner_count()), (unsigned long)(arkrtos_hwsafe_neutralized_count()), (unsigned long)(arkrtos_board_hw_demo_safe_hits()), (unsigned long)(arkrtos_board_hw_demo_level(0u)), (unsigned long)(arkrtos_board_hw_demo_level(1u)), (unsigned long)(arkrtos_board_hw_demo_level(2u)));

    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}
#endif /* ARKRTOS_DEMO_HWSAFE */

#if (ARKRTOS_USE_ARKVM == 1)
/**
* @brief 开机自检：把 svc_demo 真正跑一遍（不靠操作者敲命令）
* @details 存在的意义是让「ark_vm 在 Ark RTOS 上能跑」这件事有可复现的读数：
*          guest 的 30 行输出与 tests/golden/svc_demo.txt 逐行一致，
*          收尾的 [VM] stat 给出 blocks/wakes（真阻塞的证据）。
*          走的就是 `vm` 命令的同一条路径（arkrtos_arkvm_shell_cmd），
*          所以它证明的是命令能用，而不是另开一条后门。
*/
static void task_vmdemo(void)
{
    static char s_arg0[] = "vm";
    static char s_arg1[] = "run";
    static char s_arg2[] = "/mnt/ram/svc_demo.arkvm";
    static char *s_argv[] = { s_arg0, s_arg1, s_arg2 };
    /* M4：同一个 `vm run` 带上 `--linux`，装载期就把 guest 人格换成 Linux 号表。
     * 选项排在路径之前 —— 应用自己的 `-x` 参数不会被这里吃掉。 */
    static char l_arg1[] = "run";
    static char l_arg2[] = "--linux";
    static char l_arg3[] = "/mnt/ram/lx_demo.arkvm";
    static char *l_argv[] = { s_arg0, l_arg1, l_arg2, l_arg3 };
    static char i_arg1[] = "info";
    static char *i_argv[] = { s_arg0, i_arg1 };

    /* 存储任务的优先级比本任务高：阻塞 2 s 让它先把 blob 写进 /mnt/ram。
     * 这里不检查文件存在与否 —— 真要没写进去，vm run 会自己报错，
     * 那行错误同样是证据。 */
    arkrtos_task_wait_internal(2000u);


    /* 先报来源版本：这条读数回答的是「这一份解释器是哪次同步进来的」，
     * 门禁把它与 VENDOR.md 对账。 */
    ARKRTOS_CONSOLE_PRINTF("[VMDEMO] boot self-test: vm info\n");
    (void)arkrtos_arkvm_shell_cmd(2, i_argv);
    /* 先跑小的那个：lx_demo 是一次性退出（无阻塞），跑完槽位立刻空出来，
     * 后面 svc_demo 才拿得到唯一那个槽。 */
    ARKRTOS_CONSOLE_PRINTF("[VMDEMO] boot self-test: vm run --linux /mnt/ram/lx_demo.arkvm\n");
    (void)arkrtos_arkvm_shell_cmd(4, l_argv);
    arkrtos_task_wait_internal(1000u);

    ARKRTOS_CONSOLE_PRINTF("[VMDEMO] boot self-test: vm run /mnt/ram/svc_demo.arkvm\n");
    (void)arkrtos_arkvm_shell_cmd(3, s_argv);

    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}
#endif /* ARKRTOS_USE_ARKVM */

static void arkrtos_start_idle(void)
{
    uint32 sp = (uint32)(&s_idle_stack[IDLE_STACK_WORDS]);

    sp &= ~0xFu;      /* RISC-V 栈 16 字节对齐（ABI 硬要求） */

    #if (ARKRTOS_USE_STACK_GUARD == 1)
    /* 必须在 enter_idle 之前布防：这一刻 idle 栈还没被当作栈用，整段填图案
     * 是安全的；进入之后 main 的活帧就搬到这块栈上了。 */
    arkrtos_stack_guard_watch_context((uint32)(unsigned long)&s_idle_stack[0],
                                      (uint32)sizeof(s_idle_stack), sp);
    #endif

    arkrtos_port_enter_idle(sp, 1u);

    arkrtos_port_start_timer(ARKRTOS_TICK_PERIOD_US);

    arkrtos_port_switch_enable();

    for(;;)
    {
#if (ARKRTOS_USE_TICKLESS == 1)
        /* 没有任务要跑：按"下一个事件"睡整段，醒来一次补齐节拍。
         * 与 ARM 三个例程同一入口；本 port 的 start_timer_counts 用
         * CLINT mtimecmp 做一次性比较，正好是 tickless 要的形状。 */
        (void)arkrtos_tickless_idle();
#else
        ARKRTOS_WFI();
#endif
    }
}

/* C++ 运行期演示（见 example/cpp_demo/cpp_demo.cpp，与 LA64 同一份源码）：
 * 全局构造 / 虚调用 / new-delete / 函数内静态对象 / atexit 表，一串 [cpp]
 * 读数。只在 USE_CPP=1 的构建里存在 —— 关档时那份 .cpp 根本不进编译，
 * 这里也不能去引用它。 */
#if (ARKRTOS_USE_CPP == 1)
extern int32 arkrtos_cpp_demo_run(void);
#endif

int main(void)
{
    int32 id_a;
    int32 id_b;
    int32 id_u;
    int32 id_rx;
    int32 id_fs;
    int32 id_shell;

    arkrtos_port_board_init();

    arkrtos_cfg_load();

    /* 任务先注册、再开中断：irq_init() 一开 mstatus.MIE，节拍就可能来，
     * 那时任务表必须已经就位（顺序见 arkrtos_init.h 文件头 1~8 步）。 */
    id_a = arkrtos_task_register(task_a, s_stack_a, sizeof(s_stack_a), 10u, 0u);
    id_b = arkrtos_task_register(task_b, s_stack_b, sizeof(s_stack_b), 11u, 0u);
    id_u = arkrtos_task_register(task_u, s_stack_u, sizeof(s_stack_u), 12u, 0u);
    /* 接收任务优先级最高：串口 ISR 靠它把字节取走，拖着不动就会丢。 */
    id_rx = arkrtos_task_register(task_rx, s_stack_rx, sizeof(s_stack_rx), 9u, 0u);
    /* 存储自检放最低优先级：它跑一次就阻塞，不能跟 A/B 抢节拍读数 */
    id_fs = arkrtos_task_register(task_fs, s_stack_fs, sizeof(s_stack_fs), 13u, 0u);
#if (ARKRTOS_USE_ARKVM == 1)
    /* 自检任务优先级最低：它只等 2 s 再跑一次演示，任何业务任务都比它急。 */
    (void)arkrtos_task_register(task_vmdemo, s_stack_vmdemo,
                                sizeof(s_stack_vmdemo), 14u, 0u);
#endif

    /* 把它降到 U 模式：内核注册出来的任务默认 is_priv = 1（见 arkrtos_cfg.c），
     * 这里显式改 0 —— 与 loader / apprun 把 App 置 0 是同一处语义，
     * 也是本目标上"特权隔离真的在起作用"的唯一入口。 */
    if(id_u > 0)
    {
        arkrtos_task_table[id_u - 1].is_priv = 0u;
    }

    arkrtos_port_irq_init();

    arkrtos_kernel_module_init();

#if (ARKRTOS_USE_CPP == 1)
    /* 位置与 LA64 同义：内核模块初始化之后（临界区、日志都已经能用），
     * 又在 shell 起来之前（读数按启动顺序读得通）。全局构造器不在这里跑 ——
     * start.S 遍历 .init_array 时就跑完了，本函数只读它的结果。 */
    (void)arkrtos_cpp_demo_run();
#endif

#if (ARKRTOS_USE_SMP == 1)
    /* 次核是在 kernel_module_init() 里拉起来的。放在任务注册/启动之前：
     * 失败就在串口上单独一行看清，不埋在后面的输出里。 */
    arkrtos_smp_self_test();
#endif

    /* 分区表 + 跨复位崩溃日志。
     * 顺序与 STM32 工程一致（见 example/stm32f427 的 arkrtos_kernel_init）：
     * 分区表先就位，崩溃日志才能按槽位记账；crash_init() 只校验/播种日志，
     * 不碰池扫描；scan_apply() 把日志里记着的「已禁用」落回槽位记录。
     * 日志关闭时两者都是空实现，这两行的代价是零。 */
    arkrtos_ptable_init();
#if (ARKRTOS_USE_CRASH_LOG == 1)
    arkrtos_crash_init();
    arkrtos_crash_scan_apply();
#endif

    /* 内核守护：先声明「谁应该按时心跳」，再由任务自己打拍（arkrtos_guard_beat）。
     * 开关关闭时 init/beat 都是空实现，这里的代价是零。 */
#if (ARKRTOS_USE_KERNEL_GUARD == 1)
    arkrtos_guard_init();
#endif

    /* 信号量表由 kernel_module_init() 里的同步模块初始化，所以在这里创建 */
    s_sem = arkrtos_sem_create_internal("qemu_sem", 0);
    if(s_sem < 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[boot] sem_create FAILED, halted\n");
        for(;;)
        {
            ARKRTOS_WFI();
        }
    }

    /* Shell 控制台任务：优先级 / 栈 / 周期取 config/arkrtos_partition.h 的
     * SHELL_TASK_*（14 / 3 KB / 2 ms）。它打开的控制台设备 ttyS0 已经在
     * arkrtos_kernel_module_init() 里由板级 arkrtos_dev_board_init() 注册，
     * 所以这一步必须在 kernel_module_init() 之后。 */
    id_shell = arkrtos_shell_init();

    ARKRTOS_CONSOLE_PRINTF("[boot] sem=%lu taskA=%lu taskB=%lu taskU=%lu mpu=%lu priv=%lu taskRX=%lu taskFS=%lu blk=%lu fs=%lu vfs=%lu shell=%lu log=%lu", (unsigned long)((uint32)s_sem), (unsigned long)((uint32)id_a), (unsigned long)((uint32)id_b), (unsigned long)((uint32)id_u), (unsigned long)((uint32)ARKRTOS_USE_MPU), (unsigned long)((uint32)ARKRTOS_USE_PRIV), (unsigned long)((uint32)id_rx), (unsigned long)((uint32)id_fs), (unsigned long)((uint32)ARKRTOS_USE_BLK), (unsigned long)((uint32)ARKRTOS_USE_FS), (unsigned long)((uint32)ARKRTOS_USE_VFS), (unsigned long)((uint32)id_shell), (unsigned long)((uint32)ARKRTOS_USE_LOG));
#if (ARKRTOS_USE_CRASH_LOG == 1)
    ARKRTOS_CONSOLE_PRINTF(" crasharea=0x%08lx boots=%lu", (unsigned long)(arkrtos_crash_area_base()), (unsigned long)(arkrtos_crash_boots()));
#endif
    ARKRTOS_CONSOLE_PRINTF(" tick_period_us=%lu\n", (unsigned long)(ARKRTOS_TICK_PERIOD_US));

    /* 串口接收信号量：ISR 里 post、task_rx 里 wait。
     * 必须先建再开 PLIC 源 —— 钩子里 post 的句柄不能是 -1。 */
    s_sem_uart = arkrtos_sem_create_internal("qemu_uart", 0);
    if(s_sem_uart < 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[boot] uart sem_create FAILED, halted\n");
        for(;;)
        {
            ARKRTOS_WFI();
        }
    }

    /* 开中断接收：16550 IER.RDA + PLIC UART0 源。
     * 位置很关键：必须在 irq_init()（mtvec/mie）之后，否则第一个字节
     * 可能在中断入口还没装好时到来。 */
    arkrtos_board_uart_irq_init();

    ARKRTOS_CONSOLE_PRINTF("[boot] uart irq on, send bytes to see [R] echo\n");

    /* 块设备驱动在这里先注册（只登记描述符，不碰介质）；真正 init 交给
     * task_fs —— 让“注册”和“起来”两件事各有一次可读的打印。 */
    (void)arkrtos_board_blk_init();

#if (ARKRTOS_DEMO_HWSAFE == 1)
    /* A5 读数装置：三个生死形态不同的任务（优先级比所有自检都低，
     * 只在别人跑完之后依次上演，不干扰节拍/切换读数）。 */
    (void)arkrtos_task_register(task_hw_dead_will, s_hw_stack_dead_will,
                                sizeof(s_hw_stack_dead_will), 20u, 0u);
    (void)arkrtos_task_register(task_hw_dead_cb, s_hw_stack_dead_cb,
                                sizeof(s_hw_stack_dead_cb), 21u, 0u);
    (void)arkrtos_task_register(task_hw_hold, s_hw_stack_hold,
                                sizeof(s_hw_stack_hold), 22u, 0u);
#endif

    if((id_a < 0) || (id_b < 0) || (id_u < 0) || (id_fs < 0))
    {
        ARKRTOS_CONSOLE_PRINTF("[boot] task register FAILED, halted\n");
        for(;;)
        {
            ARKRTOS_WFI();
        }
    }

    arkrtos_start_idle();

    return 0;
}

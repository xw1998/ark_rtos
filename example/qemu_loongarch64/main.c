/**
* @file main.c
* @brief Ark RTOS 在 QEMU `virt`（LoongArch64）上的验证示例
* @details 这不是一个"跑个空任务证明能启动"的最小例子，而是把内核真正会
*          依赖硬件的六条链路各自压一遍边：
*
*          1) **节拍**：TCFG 周期定时器每 500 us 进一次异常，
*             tick 与 ms 时间必须同步增长（读数不一致就说明节拍换算错了）；
*          2) **任务切换**：两个任务 + 空闲任务三方轮转，走「就地切换」
*             （LoongArch 没有可用软中断，见 port 文件头）完成，切换次数必须随节拍增长；
*          3) **同步原语**：信号量 create/post/wait 全部经 `syscall` 进内核，
*             这是对 syscall 指令编码解号与 ERA+4 的端到端验证；
*          4) **阻塞态唤醒**：任务用 arkrtos_task_wait() 挂进延时链，
*             到期由节拍唤醒 —— 走的是"异常里改调度状态、异常出口结算切换"
*             这条最容易出问题的组合路径；
*          5) **存储栈**：块设备 → littlefs → VFS → procfs，写在 RAM 介质上
*             读回逐字节一致，并以 NOR 语义负对照（1→0 才允许、0→1 必须被拒）
*             证明这条链不是"假成功"（见 docs/QEMU模拟器移植与验证.md §5.10）。
*          6) **控制台 Shell**：ttyS0 → ark_shell（行编辑 / 命令分发 / 历史 /
*             补全），收是 16550 轮询（本移植没接外部中断控制器）；
*
*          打印全部走板级轮询 ns16550a，不依赖 libc 的 printf。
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
#include "arkrtos_shell.h"     /* arkrtos_shell_init()：内核 Shell 控制台 */
#include "arkrtos_blk.h"
#include "arkrtos_log.h"       /* 整行持锁：心跳行与 Shell 输出共用一个串口 */
#include "arkrtos_smp.h"       /* SMP 自检：每核状态 / 在线掩码 / IPI（默认关时空头） */
#if (ARKRTOS_USE_SMP_SCHED == 1)
#include "arkrtos_smp_sched.h" /* 调度分核自检：次核运行队列 / 显式迁移（默认关时空头） */
#endif
#if (ARKRTOS_USE_SMP_TLB_SD == 1)
#include "arkrtos_smp_shootdown.h" /* 跨核 TLB 失效 + 回执（R4，默认关时空头） */
#endif
#if (ARKRTOS_USE_PAGING == 1)
#include "arkrtos_mpu.h"       /* 分页后端：arkrtos_paging_bind_task（R3 共享 VA 演示用） */
#endif
#include "arkrtos_ptable.h"    /* 分区表：崩溃日志按槽位记账，必须先于它初始化 */
#include "arkrtos_crash.h"
#include "arkrtos_guard.h"   /* 心跳窗口守卫（ARKRTOS_USE_KERNEL_GUARD） */     /* 跨复位崩溃日志（ARKRTOS_USE_CRASH_LOG） */
#include "arkrtos_fs.h"
#include "arkrtos_vfs.h"
#include "arkrtos_elf.h"       /* ARKRTOS_USE_ELF：ELF64 装载器（M1） */
#if (ARKRTOS_USE_CRYPTO == 1)
#include "arkrtos_crypto.h"     /* 静态加密：信封封装与校验（USE_CRYPTO=1 才有） */
#endif
#if (ARKRTOS_USE_ARKVM == 1)
#include "hello_arkvm_blob.h"   /* 编进镜像的 .arkvm 示例（USE_ARKVM=1 才有） */
#include "svc_demo_arkvm_blob.h" /* M3 系统服务示例（同上） */
#include "lx_demo_arkvm_blob.h"  /* M4 Linux 人格用例（同上） */
#include "arkrtos_arkvm.h"       /* arkrtos_arkvm_shell_cmd：开机自检直接调它 */
#endif
#include "drvblk.h"
#include "arkrtos_softbus_line.h"  /* 软总线物理线（第二条 UART，默认关时空头） */
#if (ARKRTOS_USE_LWIP == 1)
#include "lwip_port.h"         /* lwIP 服务任务：第一轮 tcpip_init + 接网卡 */
#endif
#if (ARKRTOS_USE_FDT == 1)
#include "arkrtos_fdt.h"       /* MMU 档：启动时解析镜像里的标准 .dtb */
#endif
#if (ARKRTOS_USE_FDT_CONSOLE == 1)
#include "arkrtos_fdt_console.h" /* 消费 /chosen/stdout-path */
#include "arkrtos_fdt_res.h"   /* 把树当驱动配置源：时基/定时器口径核对 */
#endif

/* 心跳行整行原子：控制台是多写者共享的，分多次 put 的一行会被切走，
 * 别处的半行插进来。仲裁点是控制台锁（arkrtos_console_lock）：内核日志、
 * Shell 的命令输出、用户态经 SVC 转发的写都走它——只挡调度器挡不住
 * 「别人正拿着控制台锁写到一半」。日志关档时宏退化为直写，行为不变。 */
#define DEMO_LINE_LOCK()    ARKRTOS_CONSOLE_LINE_BEGIN()
#define DEMO_LINE_UNLOCK(h) ARKRTOS_CONSOLE_LINE_END(h)

/* PLV3 探针与 ELF 装载器抢同一块 2 MB 窗口（0x02000000）：
 * 探针的代码/栈全在 .appprobe 里，而装载器要往同一页拷程序，先跑探针再
 * 覆盖它等于让程序踩正在执行的代码。所以二选一——本板打开 ELF 装载器时
 * 不注册探针任务，PLV3 的现场证据改由跑在 PLV3 的 ELF 程序给出
 * （它只能走 SVC，读内核页会 PPI）。 */
#define ARK_EXAMPLE_PLV3_PROBE   ((ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_ELF == 0))

/* 演示任务：把编进镜像的 hello.elf 写进 ramfs 再跑（见 elf_demo.c）。 */
#if (ARKRTOS_USE_ELF == 1)
extern int32 arkrtos_elf_demo_register(void);
#endif
/* 演示任务：把编进镜像的 modhello.o 写进 ramfs 再现场链接跑（见 mod_demo.c）。
 * 与上面的 ELF 演示**并列**：两条路都跑一遍，才能在串口上直接对照
 * 「Linux 式（PLV3、定址）」与「VxWorks 式（PLV0、装载期定址）」的差别。 */
#if (ARKRTOS_USE_MODLOAD == 1)
extern int32 arkrtos_mod_demo_register(void);
#endif
/* C++ 运行期演示（见 cpp_demo.cpp）：全局构造 / 虚调用 / new-delete /
 * 函数内静态对象 / atexit 表，一串 [cpp] 读数。只在 USE_CPP=1 的构建里
 * 存在 —— 关档时那份 .cpp 根本不进编译，这里也不能去引用它。 */
#if (ARKRTOS_USE_CPP == 1)
extern int32 arkrtos_cpp_demo_run(void);
#endif
/* 真实以太网演示（见 net_demo.c）：对 10.0.2.2 发三次 ICMP echo，判据是
 * 串口上的回包读数 + QEMU 抓包。只在 ARKRTOS_NET_DEMO=1 时存在。 */
#if defined(ARKRTOS_NET_DEMO) && (ARKRTOS_NET_DEMO == 1)
extern int32 arkrtos_net_demo_register(void);
#endif
/* ark_tcp 的同一套演示（见 arktcp_demo.c）：自己 `arkrtos_arktcp_init()` + 在
 * 自己的循环里泵帧（ark_tcp 单上下文），不调 arkrtos_arktcp_start()——那是给
 * "命令到才上线"的板子用的，与演示同时存在就会变成两条任务各泵一次这张卡。 */
#if defined(ARKRTOS_ARKTCP_DEMO) && (ARKRTOS_ARKTCP_DEMO == 1)
extern int32 arkrtos_arktcp_demo_register(void);
#endif

/* 任务栈：LoongArch 没有硬件压栈，只有软件帧，栈必须是静态的（QEMU 上也没有
 * 堆分配器可用）。本板 ARKRTOS_USE_LASX=1 时一次陷阱帧固定 2080 B（GPR/FPR/
 * FCSR/LSX/LASX 槽全量保存，见 port/loongarch/la64/arkrtos_context.S 的
 * LA_FRAME_BYTES），T124 实测原 1024 字（4 KB）只剩不到 2 KB 给任务自身调用
 * 链：tick 打到较深的任务时帧压到栈底、改写守卫字（icount-stack 门禁里 task 20
 * 模块任务命中）。统一放到 2048 字（8 KB）：扣除 2080 B 帧后约 6 KB 留给任务
 * 与中断处理链。 */
#define TASK_STACK_WORDS     2048u
/* 实测深度 984 B（在线水位 low=top-984，另有 QEMU monitor 直读逐字节核对，
 * 见 docs/QEMU模拟器移植与验证.md §5.13.4 复核）：这块栈在启动之后仍要承接
 * 空闲上下文的陷阱帧与调用深度。1 KB（256 字）实测只剩 28 B 余量、128 字实测
 * 溢出（守卫报 context stack overflow），故取 1024 字 = 4 KB 留 3 KB 余量。 */
#define IDLE_STACK_WORDS     1024u
#define FS_STACK_WORDS       2048u   /* 存储链路实测最深的栈（见 s_stack_fs）；同 TASK_STACK_WORDS 扣 2080 B 帧 */

static uint32 s_stack_a[TASK_STACK_WORDS];
static uint32 s_stack_b[TASK_STACK_WORDS];
/* 存储任务单独给 4 KB：littlefs + VFS 这条链是本示例里最深的调用栈。
 * 栈不够的后果不是"变慢"，是回到别处的一个随机指针，所以按实测留余量。 */
static uint32 s_stack_fs[FS_STACK_WORDS];
#if (ARKRTOS_USE_ARKVM == 1)
/* 自检任务只做一次 vm run，但 vm 装载要过 VFS 与控制台格式化：
 * 实测 2 KB 在 LA64 上会被 [STK] 抓到踩穿，统一按 8 KB 给。 */
static uint32 s_stack_vmdemo[2048u];   /* 8 KB：LA64 上 2 KB 实测被 [STK] 抓到踩穿 */
#endif

/* 容量读数用的静态缓冲：640 KiB 正好比**旧整卷**（512 KiB）大，也大于
 * 真实发行版静态 hello 的 623728 B。任务栈只有 4 KB，所以缓冲必须是静态的；
 * 内容按偏移现算、读回来现比，不在内存里留第二份"原文"。 */
#define FS_CAP_BYTES           (640u * 1024u)
static uint8 s_cap_buf[FS_CAP_BYTES];
static uint32 s_idle_stack[IDLE_STACK_WORDS];
#if (ARKRTOS_USE_SMP_SCHED == 1) && (ARKRTOS_USE_SMP_BALANCE != 1)
static uint32 s_stack_chk[TASK_STACK_WORDS];
#endif

static int32 s_sem = -1;

/* 统计变量：让读数本身可被观察，而不是"看起来在跑" */
static volatile uint32 s_a_loops = 0u;
static volatile uint32 s_b_loops = 0u;

/**
* @brief 任务 A：周期性打印节拍与毫秒时间，并释放一次信号量
* @details 500 ms 一个周期。两次打印之间的差值就是节拍读数，能直接看出
*          定时器是不是按 25 MHz / 500 us 在走。
*/
static void task_a(void)
{
    uint32 tick_prev = 0u;
    uint32 ms_prev   = 0u;
    uint32 round     = 0u;

    for(;;)
    {
        uint32 tick = arkrtos_kernel_get_tick();
#if !defined(ARKRTOS_QEMU_DEMO_QUIET) || (ARKRTOS_QEMU_DEMO_QUIET == 0)
        /* 毫秒取内核时钟（T139）：与 SVC arkrtos_get_time_ms() 同源
         * （svc_sys_info TIME 返回的就是 arkrtos_kernel_get_time()）。T138
         * 起 LA64 动态档的毫秒钟走自由运行 rdtime，不再等于节拍换算；
         * 本地读数继续按 tick 公式算会每轮和 SVC 对不上（D6）。 */
        uint32 ms   = arkrtos_kernel_get_time();
        /* SVC 通路自检。内核任务跑在内核态，本可以直接读时钟；这里每轮
         * 仍走一次 syscall（arkrtos_get_time_ms），把 「异常 → SVC_Server →
         * 返回 a0」整条链也当成被测对象：它坏了，ms_svc 就会和 ms 对不上。
         * 先取读数再打印：整行锁只包打印，不能横跨一次 SVC。 */
        uint32 ms_svc = arkrtos_get_time_ms();
        const char *p_svc = (ms_svc + 2u < ms || ms + 2u < ms_svc) ? " SVC_MISMATCH" : " svc_ok";

        /* 一行一次发完：控制台是多写者共享的（任务心跳 / Shell / App 经
         * SVC 的写都落在同一个串口上）。分多次 put 时，节拍一到就能切走，
         * 别处的半行会插进这一行中间——不是功能失败，但日志按行解析就会
         * 少一条读数（实测 [fork] 的写入证据被这一行劈成两半；Shell 的
         * `dt` 节点行也被劈成 `compat` + 半行，fdt 门禁读到错位读数）。
         * 控制台锁把整行变成不可抢占：别的写者要么整段插在前面，要么
         * 整段排在这行之后。 */

        ARKRTOS_CONSOLE_PRINTF("[A] round=%lu tick=%lu d_tick=%lu ms=%lu d_ms=%lu ms_svc=%lu%s\n", (unsigned long)(round), (unsigned long)(tick), (unsigned long)(tick - tick_prev), (unsigned long)(ms), (unsigned long)(ms - ms_prev), (unsigned long)(ms_svc), p_svc);

        tick_prev = tick;
        ms_prev   = ms;
        round++;
        s_a_loops++;
#endif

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

#if !defined(ARKRTOS_QEMU_DEMO_QUIET) || (ARKRTOS_QEMU_DEMO_QUIET == 0)
            /* 同任务 A：整行持控制台锁，别处的半行不会插进来。 */

            ARKRTOS_CONSOLE_PRINTF("[B] woke, round=%lu tick=%lu\n", (unsigned long)(round), (unsigned long)(arkrtos_kernel_get_tick()));
#endif
        }
    }
}

/* ============================================================
 * FPU 上下文自检：FCSR（舍入模式 / 异常使能）是不是按任务保存
 * @details 32 个 FPR 从加上 FPU 档起就在 trap 帧里，但 FCSR 一直只是
 *          「预留 8 字节、没人存」。FCSR 的 RM[9:8] 会改同一条 FP 指令
 *          算出的结果（2^24 + 1 在 RZ 下舍成 2^24，在 RP 下舍成 2^24+2），
 *          异常使能位还会决定 FP 异常陷不陷进来 —— 它是线程上下文，
 *          不是全局设置。
 *
 *          两个任务各锁一种舍入模式，跑 50 轮「设 → 睡 1 ms → 读回 +
 *          实算一次」，睡下去一定被切走。判据三条：
 *            a) 读回的 RM 每轮都是自己那种；
 *            b) 实算的 2^24+1 每轮都符合自己那种舍入；
 *            c) 两个任务都跑满 50 轮（否则「都成功」可能只是没跑）。
 *          B 等 A 收工后再打一行总判决，避免两行交错读不清。
 * ============================================================ */
#if (ARKRTOS_USE_FPU == 1)
#define FCSR_ROUNDS  (50u)
#define FCSR_RZ      (1u)
#define FCSR_RP      (2u)

static uint32 s_fcsr_stack_a[2048];   /* 8 KB：扣 2080 B 陷阱帧（T124，同 TASK_STACK_WORDS） */
static uint32 s_fcsr_stack_b[2048];
static volatile uint32 s_fcsr_a_bad;
static volatile uint32 s_fcsr_b_bad;
static volatile uint32 s_fcsr_a_rounds;
static volatile uint32 s_fcsr_b_rounds;
static volatile uint32 s_fcsr_a_done;

/* FCSR 的读写由 port 层提供（arkrtos_context.S 的 .text.arkrtos_port_fcsr）。
 * 不在 C 里写内联汇编：这两条指令在本工具链的 as 里没有可用助记符，只能
 * 写字面编码，而编码里寄存器号是写死的（$a0），交给汇编原语才不会错位。 */
extern unsigned long arkrtos_port_fcsr_get(void);
extern void arkrtos_port_fcsr_set(unsigned long value);

static unsigned long fcsr_self_read(void)
{
    return arkrtos_port_fcsr_get();
}

static void fcsr_self_set_rm(unsigned long rm)
{
    unsigned long v = fcsr_self_read();

    v = (v & ~(0x3UL << 8)) | ((rm & 0x3UL) << 8);
    arkrtos_port_fcsr_set(v);
}

/* 2^24 + 1 在单精度里不可表示：RN/RZ 舍到 2^24，RP 舍到 2^24+2。
 * volatile 是必须的，否则 -O2 会把整条表达式折成常量，测的就不是 FCSR。 */
static uint32 fcsr_self_add_probe(void)
{
    volatile float big = 16777216.0f;
    volatile float one = 1.0f;

    return (uint32)(big + one);
}

static void fcsr_self_loop(volatile uint32 *p_bad, volatile uint32 *p_rounds,
                           unsigned long rm, uint32 expect)
{
    uint32 i;

    fcsr_self_set_rm(rm);
    for(i = 0u; i < FCSR_ROUNDS; i++)
    {
        if(((fcsr_self_read() >> 8) & 0x3UL) != rm)
        {
            (*p_bad)++;
        }
        if(fcsr_self_add_probe() != expect)
        {
            (*p_bad)++;
        }
        (*p_rounds)++;
        arkrtos_task_wait_internal(1u);       /* 1 ms，一定被切走 */
    }
}

static void task_fcsr_a(void)
{
    fcsr_self_loop(&s_fcsr_a_bad, &s_fcsr_a_rounds, FCSR_RZ, 16777216u);
    s_fcsr_a_done = 1u;
    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}

static void task_fcsr_b(void)
{
    uint32 guard;

    fcsr_self_loop(&s_fcsr_b_bad, &s_fcsr_b_rounds, FCSR_RP, 16777218u);
    /* 等 A 收工的上限。原来写 500（≈500 ms），在"整机被 ELF/dup 演示拖慢"
     * 的那些次里会提前到期，于是打出「A rounds=4 -> FAIL」——那不是 FCSR
     * 泄漏，是 A **还没跑完**。判据只允许在 A 收工之后下：坏值才是泄漏，
     * 没收工就是没测完。上限放大到 20000（≈20 s）仍是有界的，真卡住会
     * 单独报「A never finished」，不冒充泄漏。 */
    for(guard = 0u; (s_fcsr_a_done == 0u) && (guard < 20000u); guard++)
    {
        arkrtos_task_wait_internal(1u);
    }

    int32 held = DEMO_LINE_LOCK();

    ARKRTOS_CONSOLE_PRINTF("[fcsr] A rm=1 bad=%lu rounds=%lu | B rm=2 bad=%lu rounds=%lu", (unsigned long)(s_fcsr_a_bad), (unsigned long)(s_fcsr_a_rounds), (unsigned long)(s_fcsr_b_bad), (unsigned long)(s_fcsr_b_rounds));
    if((s_fcsr_a_done == 0u) || (s_fcsr_a_rounds != FCSR_ROUNDS) ||
       (s_fcsr_b_rounds != FCSR_ROUNDS))
    {
        /* 两种"没测完"要能和"泄漏"分开读：没收工 = 本轮没测到；坏值 = 泄漏。 */
        ARKRTOS_CONSOLE_PRINTF(" -> FAIL (A never finished: done=%lu a_rounds=%lu b_rounds=%lu)\n",
                               (unsigned long)s_fcsr_a_done,
                               (unsigned long)s_fcsr_a_rounds,
                               (unsigned long)s_fcsr_b_rounds);
    }
    else if((s_fcsr_a_bad == 0u) && (s_fcsr_b_bad == 0u))
    {
        ARKRTOS_CONSOLE_PRINTF(" -> PASS (FCSR per task across switches)\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF(" -> FAIL (FCSR leaked between tasks)\n");
    }
    DEMO_LINE_UNLOCK(held);

    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}
#endif /* ARKRTOS_USE_FPU */

/* ============================================================
 * LSX 上下文自检：$vr0..$vr31 是不是按任务保存（U-19）
 * @details FPU 档只存 32 个 $f（低 64 位）与 FCSR，向量寄存器的高 64 位
 *          （$vr 是 128 位）一直是「没开 SXE、用到就落 Ecode=13 INE」的
 *          显式故障。打开 ARKRTOS_USE_LSX 后帧追加 512 字节向量区，
 *          本自检就是这条路径的现场证据：
 *            两个任务各拿一份 512 字节图案（32 x 16 字节），
 *            每轮 vld 全量装进 $vr0..$vr31 -> 睡 1 ms（一定被切走）->
 *            vst 全量存回 -> 与自己的图案逐字比对。
 *          没保存的后果只有一种：对方任务装进去的图案盖在自己身上，
 *          存回来就与自己的图案不符。判据三条：两边 bad 都为 0；
 *          两边 rounds 都跑满；两边图案互不相同（否则"都相同"会是假绿）。
 * ============================================================ */
#if (ARKRTOS_USE_LSX == 1)
#define LSX_ROUNDS      (50u)
#define LSX_WORDS       (128u)          /* 32 个寄存器 x 4 个 32 位字 */

static uint32 s_lsx_stack_a[2048];    /* 8 KB：扣 2080 B 陷阱帧（T124） */
static uint32 s_lsx_stack_b[2048];
static volatile uint32 s_lsx_a_bad;
static volatile uint32 s_lsx_b_bad;
static volatile uint32 s_lsx_a_rounds;
static volatile uint32 s_lsx_b_rounds;
static volatile uint32 s_lsx_a_done;

/* 16 字节对齐是 vld/vst 的硬要求（不对齐落 ALE，不是静默偏移）。 */
static uint32 s_lsx_pat_a[LSX_WORDS] __attribute__((aligned(16)));
static uint32 s_lsx_pat_b[LSX_WORDS] __attribute__((aligned(16)));
static uint32 s_lsx_out_a[LSX_WORDS] __attribute__((aligned(16)));
static uint32 s_lsx_out_b[LSX_WORDS] __attribute__((aligned(16)));

/* 一次装/存 32 个向量寄存器。只借 $t0 当基址（它在帧的 88 槽里有原值，
 * 跨这个 asm 块也由编译器负责保存），不改任何别的 GPR。 */
static void lsx_load_all(const void *base)
{
    __asm__ volatile(
    "vld $vr0, %0, 0\n"
    "vld $vr1, %0, 16\n"
    "vld $vr2, %0, 32\n"
    "vld $vr3, %0, 48\n"
    "vld $vr4, %0, 64\n"
    "vld $vr5, %0, 80\n"
    "vld $vr6, %0, 96\n"
    "vld $vr7, %0, 112\n"
    "vld $vr8, %0, 128\n"
    "vld $vr9, %0, 144\n"
    "vld $vr10, %0, 160\n"
    "vld $vr11, %0, 176\n"
    "vld $vr12, %0, 192\n"
    "vld $vr13, %0, 208\n"
    "vld $vr14, %0, 224\n"
    "vld $vr15, %0, 240\n"
    "vld $vr16, %0, 256\n"
    "vld $vr17, %0, 272\n"
    "vld $vr18, %0, 288\n"
    "vld $vr19, %0, 304\n"
    "vld $vr20, %0, 320\n"
    "vld $vr21, %0, 336\n"
    "vld $vr22, %0, 352\n"
    "vld $vr23, %0, 368\n"
    "vld $vr24, %0, 384\n"
    "vld $vr25, %0, 400\n"
    "vld $vr26, %0, 416\n"
    "vld $vr27, %0, 432\n"
    "vld $vr28, %0, 448\n"
    "vld $vr29, %0, 464\n"
    "vld $vr30, %0, 480\n"
    "vld $vr31, %0, 496\n"
        : : "r"(base) : "memory");
}

static void lsx_store_all(void *base)
{
    __asm__ volatile(
    "vst $vr0, %0, 0\n"
    "vst $vr1, %0, 16\n"
    "vst $vr2, %0, 32\n"
    "vst $vr3, %0, 48\n"
    "vst $vr4, %0, 64\n"
    "vst $vr5, %0, 80\n"
    "vst $vr6, %0, 96\n"
    "vst $vr7, %0, 112\n"
    "vst $vr8, %0, 128\n"
    "vst $vr9, %0, 144\n"
    "vst $vr10, %0, 160\n"
    "vst $vr11, %0, 176\n"
    "vst $vr12, %0, 192\n"
    "vst $vr13, %0, 208\n"
    "vst $vr14, %0, 224\n"
    "vst $vr15, %0, 240\n"
    "vst $vr16, %0, 256\n"
    "vst $vr17, %0, 272\n"
    "vst $vr18, %0, 288\n"
    "vst $vr19, %0, 304\n"
    "vst $vr20, %0, 320\n"
    "vst $vr21, %0, 336\n"
    "vst $vr22, %0, 352\n"
    "vst $vr23, %0, 368\n"
    "vst $vr24, %0, 384\n"
    "vst $vr25, %0, 400\n"
    "vst $vr26, %0, 416\n"
    "vst $vr27, %0, 432\n"
    "vst $vr28, %0, 448\n"
    "vst $vr29, %0, 464\n"
    "vst $vr30, %0, 480\n"
    "vst $vr31, %0, 496\n"
        : : "r"(base) : "memory");
}

static void lsx_fill_pattern(uint32 *p, uint32 seed)
{
    uint32 i;

    for(i = 0u; i < LSX_WORDS; i++)
    {
        p[i] = seed ^ (i * 0x01010101u);
    }
}

static void lsx_self_loop(const uint32 *pat, uint32 *out,
                          volatile uint32 *p_bad, volatile uint32 *p_rounds)
{
    uint32 i;
    uint32 k;
    uint32 diff;

    /* 前置对照：同一条路径上「装完立刻存」，中间不经过任何任务切换。
     * 它排掉的是「vld/vst 本身写错、或 SXE 没开」这一类原因 —— 那种情况下
     * 下面那条跨切换的读数会一直失败，而修法完全不同。实测这一行 bad=0
     * 之后，跨切换那行仍是 bad=50 的那一轮就是向量区没存（见反假绿）。 */
    for(k = 0u; k < LSX_WORDS; k++)
    {
        out[k] = 0u;
    }
    lsx_load_all(pat);
    lsx_store_all(out);
    diff = 0u;
    for(k = 0u; k < LSX_WORDS; k++)
    {
        if(out[k] != pat[k])
        {
            diff++;
        }
    }

    ARKRTOS_CONSOLE_PRINTF("[lsx] pre bad=%lu out0=%lu pat0=%lu out16=%lu pat16=%lu\n", (unsigned long)(diff), (unsigned long)((uint32)out[0]), (unsigned long)((uint32)pat[0]), (unsigned long)((uint32)out[16]), (unsigned long)((uint32)pat[16]));

    for(i = 0u; i < LSX_ROUNDS; i++)
    {
        for(k = 0u; k < LSX_WORDS; k++)
        {
            out[k] = 0u;
        }
        lsx_load_all(pat);
        arkrtos_task_wait_internal(1u);        /* 1 ms，一定被切走 */
        lsx_store_all(out);
        diff = 0u;
        for(k = 0u; k < LSX_WORDS; k++)
        {
            if(out[k] != pat[k])
            {
                diff++;
            }
        }
        if(diff != 0u)
        {
            (*p_bad)++;
        }
        (*p_rounds)++;
    }
}

static void task_lsx_a(void)
{
    lsx_self_loop(s_lsx_pat_a, s_lsx_out_a, &s_lsx_a_bad, &s_lsx_a_rounds);
    s_lsx_a_done = 1u;
    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}

static void task_lsx_b(void)
{
    uint32 guard;

    lsx_self_loop(s_lsx_pat_b, s_lsx_out_b, &s_lsx_b_bad, &s_lsx_b_rounds);
    for(guard = 0u; (s_lsx_a_done == 0u) && (guard < 500u); guard++)
    {
        arkrtos_task_wait_internal(1u);
    }

    int32 held = DEMO_LINE_LOCK();

    ARKRTOS_CONSOLE_PRINTF("[lsx] A bad=%lu rounds=%lu | B bad=%lu rounds=%lu", (unsigned long)(s_lsx_a_bad), (unsigned long)(s_lsx_a_rounds), (unsigned long)(s_lsx_b_bad), (unsigned long)(s_lsx_b_rounds));
    if((s_lsx_a_bad == 0u) && (s_lsx_b_bad == 0u) &&
       (s_lsx_a_rounds == LSX_ROUNDS) && (s_lsx_b_rounds == LSX_ROUNDS))
    {
        ARKRTOS_CONSOLE_PRINTF(" -> PASS (vr0..vr31 per task across switches)\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF(" -> FAIL (vector regs leaked between tasks)\n");
    }
    DEMO_LINE_UNLOCK(held);

    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}
#endif /* ARKRTOS_USE_LSX */

/* ============================================================
 * LASX 上下文自检：$xr0..$xr31（每个 256 位）是不是按任务保存（T107）
 * @details 打开 ARKRTOS_USE_LASX 后帧长从 1040 涨到 2080（槽区 1040..2079，
 *          起点按 32 字节对齐取 1040 或 1056），EUEN.ASXE 同时置位。本自检
 *          与 LSX 同形：两个任务各拿一份 1024 字节图案（32 x 32 字节），
 *          每轮 xvld 全量装进 $xr0..$xr31 -> 睡 1 ms（一定被切走）-> xvst
 *          全量存回 -> 与自己的图案逐字比对。若 ASXE 没开，第一条 xvld 就
 *          落 Ecode=13 INE（显式故障，不是静默算错）；若槽没保存/没恢复，
 *          对方任务装进去的图案盖在自己身上，存回来就与自己的图案不符。
 *          判据三条：两边 bad 都为 0；两边 rounds 都跑满；前置对照
 *          （装完立刻存、不经切换）bad=0 排掉「xvld/xvst 本身写错」。
 * ============================================================ */
#if (ARKRTOS_USE_LASX == 1)
#define LASX_ROUNDS     (50u)
#define LASX_WORDS      (256u)          /* 32 个寄存器 x 8 个 32 位字 */

static uint32 s_lasx_stack_a[2048];   /* 8 KB：扣 2080 B 陷阱帧（T124） */
static uint32 s_lasx_stack_b[2048];
static volatile uint32 s_lasx_a_bad;
static volatile uint32 s_lasx_b_bad;
static volatile uint32 s_lasx_a_rounds;
static volatile uint32 s_lasx_b_rounds;
static volatile uint32 s_lasx_a_done;

/* 32 字节对齐是 xvld/xvst 的硬要求（不对齐落 ALE，不是静默偏移）。 */
static uint32 s_lasx_pat_a[LASX_WORDS] __attribute__((aligned(32)));
static uint32 s_lasx_pat_b[LASX_WORDS] __attribute__((aligned(32)));
static uint32 s_lasx_out_a[LASX_WORDS] __attribute__((aligned(32)));
static uint32 s_lasx_out_b[LASX_WORDS] __attribute__((aligned(32)));

static void lasx_load_all(const void *base)
{
    __asm__ volatile(
    "xvld $xr0, %0, 0\n"
    "xvld $xr1, %0, 32\n"
    "xvld $xr2, %0, 64\n"
    "xvld $xr3, %0, 96\n"
    "xvld $xr4, %0, 128\n"
    "xvld $xr5, %0, 160\n"
    "xvld $xr6, %0, 192\n"
    "xvld $xr7, %0, 224\n"
    "xvld $xr8, %0, 256\n"
    "xvld $xr9, %0, 288\n"
    "xvld $xr10, %0, 320\n"
    "xvld $xr11, %0, 352\n"
    "xvld $xr12, %0, 384\n"
    "xvld $xr13, %0, 416\n"
    "xvld $xr14, %0, 448\n"
    "xvld $xr15, %0, 480\n"
    "xvld $xr16, %0, 512\n"
    "xvld $xr17, %0, 544\n"
    "xvld $xr18, %0, 576\n"
    "xvld $xr19, %0, 608\n"
    "xvld $xr20, %0, 640\n"
    "xvld $xr21, %0, 672\n"
    "xvld $xr22, %0, 704\n"
    "xvld $xr23, %0, 736\n"
    "xvld $xr24, %0, 768\n"
    "xvld $xr25, %0, 800\n"
    "xvld $xr26, %0, 832\n"
    "xvld $xr27, %0, 864\n"
    "xvld $xr28, %0, 896\n"
    "xvld $xr29, %0, 928\n"
    "xvld $xr30, %0, 960\n"
    "xvld $xr31, %0, 992\n"
        : : "r"(base) : "memory");
}

static void lasx_store_all(void *base)
{
    __asm__ volatile(
    "xvst $xr0, %0, 0\n"
    "xvst $xr1, %0, 32\n"
    "xvst $xr2, %0, 64\n"
    "xvst $xr3, %0, 96\n"
    "xvst $xr4, %0, 128\n"
    "xvst $xr5, %0, 160\n"
    "xvst $xr6, %0, 192\n"
    "xvst $xr7, %0, 224\n"
    "xvst $xr8, %0, 256\n"
    "xvst $xr9, %0, 288\n"
    "xvst $xr10, %0, 320\n"
    "xvst $xr11, %0, 352\n"
    "xvst $xr12, %0, 384\n"
    "xvst $xr13, %0, 416\n"
    "xvst $xr14, %0, 448\n"
    "xvst $xr15, %0, 480\n"
    "xvst $xr16, %0, 512\n"
    "xvst $xr17, %0, 544\n"
    "xvst $xr18, %0, 576\n"
    "xvst $xr19, %0, 608\n"
    "xvst $xr20, %0, 640\n"
    "xvst $xr21, %0, 672\n"
    "xvst $xr22, %0, 704\n"
    "xvst $xr23, %0, 736\n"
    "xvst $xr24, %0, 768\n"
    "xvst $xr25, %0, 800\n"
    "xvst $xr26, %0, 832\n"
    "xvst $xr27, %0, 864\n"
    "xvst $xr28, %0, 896\n"
    "xvst $xr29, %0, 928\n"
    "xvst $xr30, %0, 960\n"
    "xvst $xr31, %0, 992\n"
        : : "r"(base) : "memory");
}

static void lasx_fill_pattern(uint32 *p, uint32 seed)
{
    uint32 i;

    for(i = 0u; i < LASX_WORDS; i++)
    {
        p[i] = seed ^ (i * 0x01010101u);
    }
}

static void lasx_self_loop(const uint32 *pat, uint32 *out,
                           volatile uint32 *p_bad, volatile uint32 *p_rounds)
{
    uint32 i;
    uint32 k;
    uint32 diff;

    for(k = 0u; k < LASX_WORDS; k++)
    {
        out[k] = 0u;
    }
    lasx_load_all(pat);
    lasx_store_all(out);
    diff = 0u;
    for(k = 0u; k < LASX_WORDS; k++)
    {
        if(out[k] != pat[k])
        {
            diff++;
        }
    }

    ARKRTOS_CONSOLE_PRINTF("[lasx] pre bad=%lu out0=%lu pat0=%lu out32=%lu pat32=%lu\n", (unsigned long)(diff), (unsigned long)((uint32)out[0]), (unsigned long)((uint32)pat[0]), (unsigned long)((uint32)out[32]), (unsigned long)((uint32)pat[32]));

    for(i = 0u; i < LASX_ROUNDS; i++)
    {
        for(k = 0u; k < LASX_WORDS; k++)
        {
            out[k] = 0u;
        }
        lasx_load_all(pat);
        arkrtos_task_wait_internal(1u);        /* 1 ms，一定被切走 */
        lasx_store_all(out);
        diff = 0u;
        for(k = 0u; k < LASX_WORDS; k++)
        {
            if(out[k] != pat[k])
            {
                diff++;
            }
        }
        if(diff != 0u)
        {
            (*p_bad)++;
        }
        (*p_rounds)++;
    }
}

static void task_lasx_a(void)
{
    lasx_self_loop(s_lasx_pat_a, s_lasx_out_a, &s_lasx_a_bad, &s_lasx_a_rounds);
    s_lasx_a_done = 1u;
    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}

static void task_lasx_b(void)
{
    uint32 guard;

    lasx_self_loop(s_lasx_pat_b, s_lasx_out_b, &s_lasx_b_bad, &s_lasx_b_rounds);
    for(guard = 0u; (s_lasx_a_done == 0u) && (guard < 500u); guard++)
    {
        arkrtos_task_wait_internal(1u);
    }

    int32 held = DEMO_LINE_LOCK();

    ARKRTOS_CONSOLE_PRINTF("[lasx] A bad=%lu rounds=%lu | B bad=%lu rounds=%lu", (unsigned long)(s_lasx_a_bad), (unsigned long)(s_lasx_a_rounds), (unsigned long)(s_lasx_b_bad), (unsigned long)(s_lasx_b_rounds));
    if((s_lasx_a_bad == 0u) && (s_lasx_b_bad == 0u) &&
       (s_lasx_a_rounds == LASX_ROUNDS) && (s_lasx_b_rounds == LASX_ROUNDS))
    {
        ARKRTOS_CONSOLE_PRINTF(" -> PASS (xr0..xr31 per task across switches)\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF(" -> FAIL (256-bit vector regs leaked between tasks)\n");
    }
    DEMO_LINE_UNLOCK(held);

    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}
#endif /* ARKRTOS_USE_LASX */

/* ============================================================
 * 任务 D：存储栈自检（块设备 → littlefs → VFS → procfs）
 * @details 这一条链路是「全功能」考题里最容易被跳过的一段：不做它，示例里
 *          只剩调度器与两个同步原语，"文件系统能挂载、能读写、路径能解析"
 *          全都只是文档上的话。四道读数：
*
*          1) 块设备：ram0 注册成功且能起得来（见 board/qemu_loongarch64/drvblk.c）；
*          2) littlefs：format 一个 12 MB 的卷（T123 扩卷），再 mount 上去（挂载不格式化，
*             所以必须先 format，这是它自己的契约）；
*          3) VFS：把同一个卷挂到 /mnt/ram，按路径写一个文件再读回来逐字节对比；
*          4) procfs：读 /proc/version，证明 VFS 的另一个驱动也在岗。
*
*          另加一条**负对照**：对已经写过的偏移再写一次（不擦），块设备必须
*          回 -1。这是 NOR 语义"只能 1→0"的现场证据，也是"写成功"这个读数
*          唯一能证明自己不是空转的地方。
*
* @note 本任务跑一次就阻塞到底。它必须在内核模块初始化之后（VFS 与文件系统
*       的模块状态在那里建），且在调度启动之后（它要用普通阻塞——
*       这里用 arkrtos_task_wait）。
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

struct fs_proc_scan {
    uint32 saw_self;
    uint32 saw_net;
    uint32 saw_sys;
    uint32 saw_pid;
};

static int fs_proc_scan_cb(const char *name, const arkrtos_vfs_stat_t *st, void *arg)
{
    struct fs_proc_scan *s = (struct fs_proc_scan *)arg;
    (void)st;
    if (name == 0) { return 0; }
    ARKRTOS_CONSOLE_PRINTF("  %s\n", name);
    if ((name[0] == 's') && (name[1] == 'e') && (name[2] == 'l') &&
        (name[3] == 'f') && (name[4] == '\0'))
    {
        s->saw_self = 1u;
    }
    else if ((name[0] == 'n') && (name[1] == 'e') && (name[2] == 't') &&
             (name[3] == '\0'))
    {
        s->saw_net = 1u;
    }
    else if ((name[0] == 's') && (name[1] == 'y') && (name[2] == 's') &&
             (name[3] == '\0'))
    {
        s->saw_sys = 1u;
    }
    else if ((name[0] >= '0') && (name[0] <= '9'))
    {
        s->saw_pid = 1u;
    }
    return 0;
}

/* 子串查找：-nostdlib 本目标没有 strstr，长度很小的样本自己扫。 */
static uint32 fs_buf_has(const uint8 *buf, uint32 len, const char *pat)
{
    uint32 plen = 0u;
    uint32 i;
    uint32 k;

    while (pat[plen] != '\0') { plen++; }
    if ((plen == 0u) || (plen > len)) { return 0u; }
    for (i = 0u; i + plen <= len; i++)
    {
        for (k = 0u; k < plen; k++)
        {
            if (buf[i + k] != (uint8)pat[k]) { break; }
        }
        if (k == plen) { return 1u; }
    }
    return 0u;
}

static void task_fs(void)
{
    const arkrtos_blk_dev_t *dev;
    uint8 rbuf[64];
    uint32 n = 0u;
    uint32 i;
    uint32 diff = 0u;
    int32 rc;
    const char *msg = "ark la64 vfs ok\n";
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

        /* 逐字节对比：长度不对或内容不对都算失败，不给"差不多对"的结论。
         * 自己写循环而不是调 memcmp：本目标 -nostdlib，字符串函数全部来自
         * libc_shim.c，这里不需要任何技巧。 */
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

    /* ---- 3b2) 容量：写一个比旧整卷还大的文件，读回来逐字节核对 ----
     * 这条读数存在的理由很具体：真实发行版二进制（本机龙芯 glibc 工具链
     * 编出的静态 hello 623728 B、它依赖的 libc.so.6 1571208 B）根本塞不进
     * 旧卷。这里不看容量宏说什么，只看"真的写进去、真的读回来、字节对得上"。
     * 负对照：长度或内容任一不符都判 FAIL，不给"差不多"的结论。 */
    if(ok != 0u)
    {
        uint32 ncap = 0u;
        uint32 bad  = 0u;
        uint32 rcw;

        for(i = 0u; i < FS_CAP_BYTES; i++)
        {
            s_cap_buf[i] = (uint8)((i * 31u + 7u) & 0xFFu);
        }
        rcw = (uint32)arkrtos_vfs_write_file("/mnt/ram/cap.bin", s_cap_buf,
                                             (uint32)FS_CAP_BYTES);
        ARKRTOS_CONSOLE_PRINTF("[FS] cap write rc=%lu bytes=%lu", (unsigned long)(rcw), (unsigned long)((uint32)FS_CAP_BYTES));

        for(i = 0u; i < FS_CAP_BYTES; i++)
        {
            s_cap_buf[i] = 0u;
        }
        if(rcw == 0u)
        {
            (void)arkrtos_vfs_read_file("/mnt/ram/cap.bin", s_cap_buf,
                                        (uint32)FS_CAP_BYTES, &ncap);
        }
        ARKRTOS_CONSOLE_PRINTF(" read len=%lu", (unsigned long)(ncap));

        if((rcw != 0u) || (ncap != (uint32)FS_CAP_BYTES))
        {
            bad = 1u;
        }
        else
        {
            for(i = 0u; i < FS_CAP_BYTES; i++)
            {
                if(s_cap_buf[i] != (uint8)((i * 31u + 7u) & 0xFFu))
                {
                    bad = 1u;
                    break;
                }
            }
        }
        if(bad != 0u)
        {
            ok = 0u;
            ARKRTOS_CONSOLE_PRINTF(" -> CAP MISMATCH");
        }
        else
        {
            ARKRTOS_CONSOLE_PRINTF(" -> match");
        }
        ARKRTOS_CONSOLE_PRINTF("\n");
    }

#if (ARKRTOS_USE_ARKVM == 1)
    /* ---- 3b3) .arkvm 示例落进 ramfs ----
     * QEMU 没有宿主文件注入通道，数组是把文件送到板子上的手段；
     * `vm run /mnt/ram/hello.arkvm` 读的还是 VFS 里的这个文件。
     * 路径必须带 `.arkvm` 后缀：本板的 ELF 演示（见 elf_demo.c）用的是
     * `/mnt/ram/hello`，同名会把 6392 B 的 ELF 覆盖到 VM 镜像上
     * （实测：`[VM] not a valid .arkvm (rc=-2, 6392 B)`）。
     * 与 rv32 档共用同一份 hello.arkvm：LA64 上跑出同样的 guest 输出，
     * 才是「一次编译、到处运行」的现场证据。 */
    if(ok != 0u)
    {
        rc = arkrtos_vfs_write_file("/mnt/ram/hello.arkvm",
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

    /* M3 系统服务示例：同样的容器在 rv32 与 LA64 上逐行一致，
     * 这一份存在的意义是让接入文档的读数是可复现的，不是新增依赖。 */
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

    /* M4 Linux 人格用例：同一份 rv32i 容器，`vm run --linux` 交给 Linux 号表。
     * 与 rv32 档逐行相同的输出就是“一份二进制到处跑”的读数。 */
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
#if (ARKRTOS_USE_CRYPTO == 1) && (ARKRTOS_USE_ARKVM == 1)
    /* 静态加密演示：把同一份 hello.arkvm 现场封成信封写进 ramfs，再写一份
     * 篡改副本。密钥只在内存里装上，不落盘。门禁读的是 `vm run` 对两份文件
     * 的差别：封装件跑出 guest 输出，篡改件被 tag 拦住。 */
    if(ok != 0u)
    {
        static const uint8 crypto_demo_key[32] =
        {
            0x00u,0x11u,0x22u,0x33u,0x44u,0x55u,0x66u,0x77u,
            0x88u,0x99u,0xAAu,0xBBu,0xCCu,0xDDu,0xEEu,0xFFu,
            0x00u,0x11u,0x22u,0x33u,0x44u,0x55u,0x66u,0x77u,
            0x88u,0x99u,0xAAu,0xBBu,0xCCu,0xDDu,0xEEu,0xFFu
        };
        static const uint8 crypto_demo_nonce[12] =
        { 0xA1u,0xA2u,0xA3u,0xA4u,0xA5u,0xA6u,0xA7u,0xA8u,0xA9u,0xAAu,0xABu,0xACu };
        static uint8 s_env[ARKRTOS_CRYPTO_ENV_HDR_SIZE + 16384u];
        uint32 env_len = 0u;

        (void)arkrtos_crypto_key_set(0u, crypto_demo_key);
        rc = arkrtos_crypto_seal(crypto_demo_key, 0u, crypto_demo_nonce,
                                 (const uint8 *)ark_example_hello_arkvm,
                                 (uint32)ARK_EXAMPLE_HELLO_ARKVM_LEN,
                                 s_env, (uint32)sizeof(s_env), &env_len);
        ARKRTOS_CONSOLE_PRINTF("[CRYPTO] seal hello rc=%lu inner=%lu env=%lu\n",
                               (unsigned long)((uint32)rc),
                               (unsigned long)((uint32)ARK_EXAMPLE_HELLO_ARKVM_LEN),
                               (unsigned long)env_len);
        if(rc == 0)
        {
            rc = arkrtos_vfs_write_file("/mnt/ram/hello_arkvm.enc", s_env, env_len);
            ARKRTOS_CONSOLE_PRINTF("[CRYPTO] write hello.enc rc=%lu\n",
                                   (unsigned long)((uint32)rc));

            /* 篡改副本：翻信封密文区第一个字节，tag 必不过。 */
            s_env[ARKRTOS_CRYPTO_ENV_HDR_SIZE + 0u] ^= 0x01u;
            rc = arkrtos_vfs_write_file("/mnt/ram/hello_arkvm.bad", s_env, env_len);
            ARKRTOS_CONSOLE_PRINTF("[CRYPTO] write hello.bad rc=%lu\n",
                                   (unsigned long)((uint32)rc));
            s_env[ARKRTOS_CRYPTO_ENV_HDR_SIZE + 0u] ^= 0x01u;
        }
        else
        {
            ok = 0u;
        }
    }
#endif /* ARKRTOS_USE_CRYPTO */

    /* ---- 3c) 列目录 + 读 procfs ---- */
    if(ok != 0u)
    {
        ARKRTOS_CONSOLE_PRINTF("[FS] ls /mnt/ram:\n");
        (void)arkrtos_vfs_list("/mnt/ram", fs_list_cb, 0);

        rc = arkrtos_vfs_read_file("/proc/version", rbuf, (uint32)sizeof(rbuf) - 1u, &n);
        if((rc == 0) && (n > 0u))
        {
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

    /* ---- 3d) ram1 + FAT：format → 挂 /mnt/fat → 写读回比对 → ls ---- */
    if(ok != 0u)
    {
        const arkrtos_blk_dev_t *dev1;
        uint32 nfat = 0u;
        uint32 fdiff = 0u;
        uint32 rc1;
        const char *fmsg = "fat ok\n";

        dev1 = arkrtos_blk_find(ARKRTOS_QEMU_BLK_RAM1_NAME);
        ARKRTOS_CONSOLE_PRINTF("[FS] blk %s found=%lu", ARKRTOS_QEMU_BLK_RAM1_NAME, (unsigned long)((dev1 != 0) ? 1u : 0u));
        if(dev1 == 0)
        {
            ARKRTOS_CONSOLE_PRINTF(" -> FAIL\n");
            ok = 0u;
        }
        else
        {
            rc1 = (uint32)arkrtos_blk_init(dev1);
            ARKRTOS_CONSOLE_PRINTF(" init=%lu size=%lu\n", (unsigned long)((rc1 == 0u) ? 1u : 0u), (unsigned long)(arkrtos_blk_size(dev1)));

            rc1 = (uint32)arkrtos_vfs_format_fat(ARKRTOS_QEMU_BLK_RAM1_NAME, 0u,
                                                 (uint32)ARKRTOS_QEMU_BLK_RAM1_SIZE, 16u, 1u);
            ARKRTOS_CONSOLE_PRINTF("[FS] fat format rc=%lu\n", (unsigned long)rc1);
            if(rc1 != 0u) { ok = 0u; }

            if(ok != 0u)
            {
                rc1 = (uint32)arkrtos_vfs_mount_fat(ARKRTOS_QEMU_BLK_RAM1_NAME, 0u,
                                                    (uint32)ARKRTOS_QEMU_BLK_RAM1_SIZE, "/mnt/fat");
                ARKRTOS_CONSOLE_PRINTF("[FS] fat mount rc=%lu\n", (unsigned long)rc1);
                if(rc1 != 0u) { ok = 0u; }
            }

            if(ok != 0u)
            {
                for(i = 0u; i < (uint32)sizeof(rbuf); i++) { rbuf[i] = 0u; }
                rc1 = (uint32)arkrtos_vfs_write_file("/mnt/fat/hi.txt", (const uint8 *)fmsg, 7u);
                ARKRTOS_CONSOLE_PRINTF("[FS] fat write rc=%lu", (unsigned long)rc1);
                rc = arkrtos_vfs_read_file("/mnt/fat/hi.txt", rbuf, (uint32)sizeof(rbuf), &nfat);
                ARKRTOS_CONSOLE_PRINTF(" read rc=%lu len=%lu", (unsigned long)((uint32)rc), (unsigned long)nfat);

                if((rc1 != 0u) || (rc != 0) || (nfat != 7u))
                {
                    fdiff = 1u;
                }
                else
                {
                    for(i = 0u; i < nfat; i++)
                    {
                        if(rbuf[i] != (uint8)fmsg[i]) { fdiff = 1u; break; }
                    }
                }
                if(fdiff != 0u)
                {
                    ok = 0u;
                    ARKRTOS_CONSOLE_PRINTF(" -> MISMATCH\n");
                }
                else
                {
                    ARKRTOS_CONSOLE_PRINTF(" -> match\n");
                }

                ARKRTOS_CONSOLE_PRINTF("[FS] ls /mnt/fat:\n");
                (void)arkrtos_vfs_list("/mnt/fat", fs_list_cb, 0);
            }
        }
    }

    /* ---- 3e) /proc 层次结构：self/net/sys/数字目录 + self/stat 字段数 +
     *          filesystems 表 ---- */
    if(ok != 0u)
    {
        struct fs_proc_scan scan;
        uint32 rc2;
        uint32 fields = 0u;
        uint32 after = 0u;
        uint32 seen_rp = 0u;
        uint32 i2;

        for(i2 = 0u; i2 < (uint32)sizeof(scan); i2++) { ((uint8 *)&scan)[i2] = 0u; }
        ARKRTOS_CONSOLE_PRINTF("[FS] ls /proc:\n");
        (void)arkrtos_vfs_list("/proc", fs_proc_scan_cb, &scan);
        ARKRTOS_CONSOLE_PRINTF("[FS] proc entries self=%lu net=%lu sys=%lu pid=%lu\n",
                               (unsigned long)scan.saw_self,
                               (unsigned long)scan.saw_net,
                               (unsigned long)scan.saw_sys,
                               (unsigned long)scan.saw_pid);
        if((scan.saw_self == 0u) || (scan.saw_net == 0u) ||
           (scan.saw_sys == 0u) || (scan.saw_pid == 0u))
        {
            ok = 0u;
        }

        /* /proc/self/stat：Linux 格式 1 pid, 2 (comm), 3 state, 4..52 领域字段。
         * 数法：跳过 ")" 之后的空格分隔 token，总字段数 = 3 + 后续 token 数。 */
        {
            static uint8 pstat[512];
            uint32 pn = 0u;

            for(i2 = 0u; i2 < (uint32)sizeof(pstat); i2++) { pstat[i2] = 0u; }
            rc2 = (uint32)arkrtos_vfs_read_file("/proc/self/stat", pstat,
                                                (uint32)sizeof(pstat) - 1u, &pn);
            if(rc2 == 0u)
            {
                for(i2 = 0u; i2 < pn; i2++)
                {
                    if(pstat[i2] == ')') { seen_rp = i2; break; }
                }
                if((seen_rp != 0u) && (seen_rp + 2u <= pn))
                {
                    after = 1u;   /* state 字段本身 */
                    for(i2 = seen_rp + 2u; i2 < pn; i2++)
                    {
                        if(pstat[i2] == '\n') { break; }
                        if(pstat[i2] == ' ') { after++; }
                    }
                }
                fields = 3u + after;
            }
            ARKRTOS_CONSOLE_PRINTF("[FS] /proc/self/stat rc=%lu fields=%lu\n",
                                   (unsigned long)rc2, (unsigned long)fields);
            if(fields < 52u) { ok = 0u; }
        }

        /* /proc/filesystems：树驱动自身应该在表里 */
        {
            static uint8 pfsb[256];
            uint32 fn = 0u;

            for(i2 = 0u; i2 < (uint32)sizeof(pfsb); i2++) { pfsb[i2] = 0u; }
            rc2 = (uint32)arkrtos_vfs_read_file("/proc/filesystems", pfsb,
                                                (uint32)sizeof(pfsb) - 1u, &fn);
            ARKRTOS_CONSOLE_PRINTF("[FS] /proc/filesystems rc=%lu fat=%lu ext2=%lu lfs=%lu\n",
                                   (unsigned long)rc2,
                                   (unsigned long)fs_buf_has(pfsb, fn, "fat"),
                                   (unsigned long)fs_buf_has(pfsb, fn, "ext2"),
                                   (unsigned long)fs_buf_has(pfsb, fn, "lfs"));
            if((rc2 != 0u) || (fs_buf_has(pfsb, fn, "fat") == 0u) ||
               (fs_buf_has(pfsb, fn, "ext2") == 0u) ||
               (fs_buf_has(pfsb, fn, "lfs") == 0u))
            {
                ok = 0u;
            }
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

/* ============================================================
 * 任务 E：PLV3 App 保护自检（分页 + TLB 条目 PLV 的现场证据）
 * @details 这个任务以 is_priv = 0 注册，于是 port 在返回它的帧时把
 *          PRMD.PPLV 写成 3，由 ertn 落到 CRMD.PLV = 3。它与内核的隔离
 *          完全来自 TLB 条目的 PLV 位（内核页 PLV0、App 页 PLV3），
 *          不是靠「什么都没给」。
 *
 *          四条探针，每条都必须「被拒」才算通过：
 *            round 1：读 0x00300000（内核 RAM，PLV0 页）=> PPI(7)
 *            round 2：读 0x05000000（没有任何条目）    => refill(1)
 *            round 3：csrrd CRMD（特权 CSR）           => IPE(14)
 *            round 4：syscall 取时间 + 延时            => 正常返回
 *          被拒之后内核把本任务原地重启并重建栈帧，所以 round 会接着涨 ——
 *          连续几条 [U] round=N 本身就是「拦住了 + 恢复了」的证据。
 *
 *          两个必须写在代码里的前提：
 *          1) **App 的代码/数据/字符串全部放 .appprobe**。这一节被链接到
 *             0x02000000（App 页），页条目是 PLV3；内核的 .text/.rodata
 *             在 PLV0 页里，App 连取指都过不去。字面量若落 .rodata，
 *             被测的就不是保护机制了。
 *          2) **App 不能调内核封装**（arkrtos_get_time_ms 之类是 PLV0 代码），
 *             只能自己内联 syscall 指令。
 * @note 已知边界（见 docs/QEMU模拟器移植与验证.md 的 LA64 PLV3 小节）：
 *       App 页整页 RWX（不做 W^X）；没有页表遍历 / 按需换页 / swap；
 *       App 的 sp 由内核给的栈顶决定，App 自己改坏了就是它自己的事。
 * ============================================================ */
#if (ARKRTOS_USE_PRIV == 1)

/* App 页里的一切都带这一节属性。noinline 是必需的：一个被内联进内核
 * 函数的 App 辅助函数会落在内核页里，App 一调就 PPI。
 * 代码 / 只读常量 / 可写数据分三个节名：汇编器不允许同名节带两种类型
 * （"ax" 与 "aw" 撞在一起会直接报 section type conflict）。三个名字都被
 * 链接脚本收进同一个输出段 .appprobe。 */
#define LA_APP_DATA     __attribute__((section(".appprobe"), used))
#define LA_APP_RODATA   __attribute__((section(".appprobe.rodata"), used))
#define LA_APP_CODE     __attribute__((section(".appprobe.text"), used, noinline))
#define LA_APP_STR(n,t) static LA_APP_RODATA const char n[] = t

/* 探针地址。第一个是内核 RAM 的首地址（PLV0 页，内核稍后会读成功一次），
 * 第二个在 16 MB 以上、没有任何条目覆盖。 */
#define LA_APP_KERNEL_ADDR   0x00300000u
#define LA_APP_UNMAPPED      0x05000000u

#define LA_APP_STACK_WORDS   2048u   /* 8 KB：扣 2080 B 陷阱帧（T124） */

static LA_APP_DATA uint32 s_app_stack[LA_APP_STACK_WORDS];
/* round 必须活过「故障 -> 重建栈帧 -> 重启」，所以不能放栈上 */
static LA_APP_DATA volatile uint32 s_app_round = 0u;
/* 装载自证：内核读这个值等于魔数，说明 ELF 的 .appprobe 段真的被
 * QEMU 按 p_paddr 装进了 0x02000000（否则读到的是 DRAM 复位值）。 */
LA_APP_RODATA const unsigned long la_app_magic = 0x4C413634UL;

LA_APP_STR(la_s_round,      "[U] round=");
LA_APP_STR(la_s_nl,         "\n");
LA_APP_STR(la_s_kern_probe, "[U] probe: read kernel page 0x00300000 ...\n");
LA_APP_STR(la_s_unm_probe,  "[U] probe: read unmapped 0x05000000 ...\n");
LA_APP_STR(la_s_csr_probe,  "[U] probe: csrrd CRMD (privileged) ...\n");
LA_APP_STR(la_s_unexpect,   "[U] UNEXPECTED: no protection, value=");
LA_APP_STR(la_s_svc_ms,     " ms=");
LA_APP_STR(la_s_svc_ok,     " svc_ok\n");
LA_APP_STR(la_s_fatal,      "[U] FATAL: protection not enforced, halted\n");

/* 10 的幂表：App 里不用除法（不依赖 libgcc 的 __udivsi3） */
static LA_APP_RODATA const uint32 la_p10[10] = {
    1000000000u, 100000000u, 10000000u, 1000000u, 100000u,
    10000u, 1000u, 100u, 10u, 1u
};

/* UART 用 PLV3 别名页：0x02200000 页内 0x1E0 对应 PA 0x1FE001E0 */
#define LA_APP_UART_PTR  ((volatile uint8 *)(unsigned long)ARKRTOS_QEMU_APP_UART)

static LA_APP_CODE void app_putc(char c)
{
    /* LSR(5) bit5 = THR 空 */
    while((LA_APP_UART_PTR[5] & 0x20u) == 0u)
    {
    }
    LA_APP_UART_PTR[0] = (uint8)c;
}

static LA_APP_CODE void app_puts(const char *str)
{
    while(*str != 0)
    {
        app_putc(*str);
        str++;
    }
}

static LA_APP_CODE void app_putu(uint32 val)
{
    uint32 i;
    uint32 started = 0u;

    for(i = 0u; i < 10u; i++)
    {
        uint32 digit = 0u;

        while(val >= la_p10[i])
        {
            val -= la_p10[i];
            digit++;
        }
        if((digit != 0u) || (started != 0u) || (i == 9u))
        {
            app_putc((char)('0' + digit));
            started = 1u;
        }
    }
}

static LA_APP_CODE void app_puthex(uint32 val)
{
    int32 i;
    static LA_APP_RODATA const char hex[] = "0123456789abcdef";

    app_puts("0x");
    for(i = 7; i >= 0; i--)
    {
        app_putc(hex[(val >> (uint32)(i * 4)) & 0xFu]);
    }
}

/* syscall 的号码编在指令立即数里（见 port 文件头），子功能在 a0、参数在 a1。
 * 返回值由内核写回帧里的 a0，所以这里 a0 既是入参也是出参。 */
static LA_APP_CODE uint32 app_get_time_ms(void)
{
    register unsigned long r_a0 __asm__("$a0") = (unsigned long)ARKRTOS_SYS_SUB_TIME;

    __asm__ volatile("syscall 0x12" : "+r"(r_a0) : : "memory");

    return (uint32)r_a0;
}

static LA_APP_CODE void app_delay_us(uint32 us)
{
    register unsigned long r_a0 __asm__("$a0") = (unsigned long)ARKRTOS_TASK_SUB_DELAY;
    register unsigned long r_a1 __asm__("$a1") = (unsigned long)us;

    __asm__ volatile("syscall 0x11" : "+r"(r_a0), "+r"(r_a1) : : "memory");
}

/* 让出 CPU 的等待（SUB_WAIT，单位毫秒）。与 SUB_DELAY 的区别是实测出来的：
 * SUB_DELAY 是 port 里的忙等，而 SVC 在 trap 里执行时 CRMD.IE=0 —— 忙等
 * 全程关中断，节拍走不动。实测 App 每轮忙等 500 ms，主机过了 20 s 而
 * arkrtos_get_time_ms() 只前进 37 ms（丢掉了约 39 个节拍）。所以「读数
 * 随时间增长」这条正对照必须靠 SUB_WAIT（真正阻塞让出），忙等那条只留
 * 一个 2 ms 的轻探针证明它没坏。 */
static LA_APP_CODE void app_wait_ms(uint32 ms)
{
    register unsigned long r_a0 __asm__("$a0") = (unsigned long)ARKRTOS_TASK_SUB_WAIT;
    register unsigned long r_a1 __asm__("$a1") = (unsigned long)ms;

    __asm__ volatile("syscall 0x11" : "+r"(r_a0), "+r"(r_a1) : : "memory");
}

static LA_APP_CODE void la_app_task(void)
{
    uint32 round = s_app_round + 1u;

    s_app_round = round;

    app_puts(la_s_round);
    app_putu(round);
    app_puts(la_s_nl);

    if(round == 1u)
    {
        volatile uint32 *probe = (volatile uint32 *)(unsigned long)LA_APP_KERNEL_ADDR;

        app_puts(la_s_kern_probe);
        (void)*probe;                       /* 这一句必须 PPI，永不返回 */
        app_puts(la_s_unexpect);            /* 走到这里就是没有隔离 */
        app_puts(la_s_fatal);
        for(;;) { }
    }

    if(round == 2u)
    {
        volatile uint32 *probe = (volatile uint32 *)(unsigned long)LA_APP_UNMAPPED;

        app_puts(la_s_unm_probe);
        (void)*probe;                       /* 这一句必须 refill，永不返回 */
        app_puts(la_s_unexpect);
        app_puts(la_s_fatal);
        for(;;) { }
    }

    if(round == 3u)
    {
        unsigned long crmd = 0ul;

        app_puts(la_s_csr_probe);
        __asm__ volatile("csrrd %0, 0x0" : "=r"(crmd) : : "memory");  /* 必须 IPE */
        app_puts(la_s_unexpect);
        app_puthex((uint32)crmd);
        app_puts(la_s_fatal);
        for(;;) { }
    }

    /* round >= 4：只剩「合法路径也通」这条正对照。写成循环而不是只跑一轮，
     * 是为了让读数随时间增长 —— 静止的数字说明不了任何事。 */
    for(;;)
    {
        app_puts(la_s_round);
        app_putu(round);
        app_puts(la_s_svc_ms);
        app_putu(app_get_time_ms());
        app_puts(la_s_svc_ok);

        round++;
        s_app_round = round;

        app_delay_us(2000u);                /* 忙等通路：2 ms 轻探针 */
        app_wait_ms(500u);                  /* 让出 CPU：500 ms */
    }
}

#endif /* ARKRTOS_USE_PRIV == 1 */

/**
* @brief 进入空闲上下文并启动调度
* @details 顺序不可换：
*          1) enter_idle：把 sp 换到空闲栈（必须是汇编）；
*          2) start_timer：节拍开始走；
*          3) switch_enable：打开切换门闩并立刻置一次软件中断，
*             第一个任务在这一步之后才开始运行；
*          4) 之后进入 WFI 循环，CPU 只在有中断时醒来。
*/
#if (ARKRTOS_USE_STACK_GUARD == 1)
/* 栈底守卫的演示任务：先把自己的栈底保护字写坏，再主动让出 CPU。
 * 守卫打开时应该看到一行 [STK] task N: ... 且该任务被摘除（task 里 INVALID）；
 * 守卫关闭时这整段不参与编译，行为与之前逐字节相同。
 * 写的是它自己的栈底字，不会碰到别人的栈。 */
#define STKGUARD_STACK_WORDS   2048u   /* 与 A/B 同档（8 KB）：LASX 开时一帧 2080 B + 调用链（T124） */
static uint32 s_stack_guard_demo[STKGUARD_STACK_WORDS];

static void task_stack_guard_demo(void)
{
    volatile uint32 *bottom;

    arkrtos_task_delay(200u);      /* 等 A/B 先跑起来，串口顺序好读 */

    /* 顺序很要紧：**先把这一行整句送出去，再踩栈底**。踩完之后的下一次
     * 切走守卫就会摘除本任务，若摘除发生在打印途中，串口上只剩半句
     * （实测 2026-11-28：一次 -icount 跑里只剩 "[boot] sta"，后半句连同
     * "stack guard demo" 这个标记一起丢了，门禁的白名单于是认不出这是
     * 演示任务、把健康镜像判成「非演示任务栈底被踩」）。
     * 行里带上自己的任务号：判据改成「标记里的号 == 被报的号」对账，
     * 不再靠行距窗口猜。 */
    ARKRTOS_CONSOLE_PRINTF("[boot] stack guard demo: task %lu about to clobber its own bottom guard word\n", (unsigned long)((uint32)arkrtos_current_task_id));

    bottom = (volatile uint32 *)(unsigned long)s_stack_guard_demo;
    *bottom = 0u;                  /* 模拟一次越界写：保护字不再是 0xed01 */

    for(;;)
    {
        arkrtos_task_delay(100u);  /* 下一次切走时由守卫发现并摘除 */
    }
}
#endif

#if (ARKRTOS_USE_SMP == 1)
/* ============================================================
 * SMP 自检（只在 ARKRTOS_USE_SMP=1 的镜像里编进来）
 * @details 判据是**串口上的原始读数**，不是"编过了"：
 *            1) 等在线掩码长成"每核一位"（有界自旋，超时如实报 FAIL）；
 *            2) 给每个非引导核发 5 次 IPI，等它的 ipi_count 涨到 5。
 *          自旋里不用 WFI：此刻定时器还没启动，idle 下去没人唤醒。
 *          用 arkrtos_port_spin_hint()（nop）让 QEMU 的另一个 vCPU 线程
 *          有机会被调度。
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
    ARKRTOS_CONSOLE_PRINTF("[smp] cores=1 ipi=0 result=skip(no secondary)\n");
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
        arkrtos_port_spin_hint();
    }

    ARKRTOS_CONSOLE_PRINTF("[smp] cores=%lu mask=0x%08lx", (unsigned long)((uint32)ARKRTOS_CPU_NUM), (unsigned long)(online));
    if(online != full)
    {
        ARKRTOS_CONSOLE_PRINTF(" ipi=0 result=FAIL(secondary offline)\n");
        return;
    }

    /* 一发一等地发：连续用同一个向量号发多次，硬件会把它们合并成一次
     * 中断（QEMU 与真机同语义：status 只置一位），5 发只数到 1 次会被
     * 误读成"通路坏了"。逐个发、逐个等计数涨上去，才是真的 5 次往返。 */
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
                break;                    /* 这一发没到，不再追后面的 */
            }
        }
    }

    ARKRTOS_CONSOLE_PRINTF(" sent=%lu", (unsigned long)(sent_ok));
    for(cpu = 1u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
    {
        ARKRTOS_CONSOLE_PRINTF(" ipi%lu=%lu", (unsigned long)(cpu), (unsigned long)(arkrtos_smp_cpu[cpu].ipi_count));
    }

    if(sent_ok != 0u)
    {
        for(cpu = 1u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
        {
            if(arkrtos_smp_cpu[cpu].ipi_count < SMP_SELF_TEST_IPI)
            {
                sent_ok = 0u;
                break;
            }
        }
    }

    if(sent_ok != 0u)
    {
        ARKRTOS_CONSOLE_PRINTF(" result=ok\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF(" result=FAIL(ipi not received)\n");
    }
#endif
}

/* ============================================================
 * 主核 IPI 入口自检（R1，2026-11-23）
 * @details 上面那一段证明「主核能发给次核」，这一段证明反向：
 *            1) 次核收到主核的 IPI 后，按登记回一个给 CPU0，CPU0 自己的
 *               ipi_count 必须涨——这一条同时咬 port 层 send_ipi(0) 被放行、
 *               主核 trap 的 IS_IPI 分支、CORE_EN 与 ECFG.LIE[12] 三处；
 *            2) 自投（CPU0 → CPU0）也走同一条分支，单独记一位。
 *          判据是串口上的原始计数，不是「编过了」。全部自旋有上限，超时就
 *          如实打 FAIL，不挂死。
 * ============================================================ */
static void arkrtos_smp_ping_self_test(void)
{
    uint32 cpu;
    uint32 spin;
    uint32 self_ok = 0u;
    uint32 back_ok = 0u;
    uint32 base;

#if (ARKRTOS_CPU_NUM < 2)
    ARKRTOS_CONSOLE_PRINTF("[smp] ping result=skip(no secondary)\n");
    return;
#else
    base = arkrtos_smp_cpu[0].ipi_count;

    /* --- 1. 自投：主核发给主核 -------------------------------- */
    if(arkrtos_smp_send_ipi(0u) == 0)
    {
        for(spin = 0u; spin < SMP_SELF_TEST_SPIN; spin++)
        {
            if(arkrtos_smp_cpu[0].ipi_count > base)
            {
                self_ok = 1u;
                break;
            }
            arkrtos_port_spin_hint();
        }
    }

    /* --- 2. 次核回 ping：每一个次核各一次 -------------------- */
    base = arkrtos_smp_cpu[0].ipi_count;
    for(cpu = 1u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
    {
        if(arkrtos_smp_ping_main(cpu) != 0)
        {
            break;
        }
        for(spin = 0u; spin < SMP_SELF_TEST_SPIN; spin++)
        {
            if((arkrtos_smp_cpu[cpu].ipi_back >= 1u) &&
               (arkrtos_smp_cpu[0].ipi_count > base))
            {
                back_ok++;
                break;
            }
            arkrtos_port_spin_hint();
        }
        base = arkrtos_smp_cpu[0].ipi_count;
        if(back_ok != cpu)
        {
            break;                    /* 这一核没回来，不再追后面的 */
        }
    }

    ARKRTOS_CONSOLE_PRINTF("[smp] ping ipi0=%lu self=%lu", (unsigned long)(arkrtos_smp_cpu[0].ipi_count), (unsigned long)(self_ok));
    for(cpu = 1u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
    {
        ARKRTOS_CONSOLE_PRINTF(" back%lu=%lu", (unsigned long)(cpu), (unsigned long)(arkrtos_smp_cpu[cpu].ipi_back));
    }

    /* 判据（逐条都可核）：自投收到 1 次；每个次核都把自己的那一次回执
     * 交上来。任一不成立就是 FAIL，并保留原始计数供判读。 */
    if((self_ok == 1u) && (back_ok == ((uint32)ARKRTOS_CPU_NUM - 1u)))
    {
        ARKRTOS_CONSOLE_PRINTF(" result=ok\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF(" result=FAIL(main ipi path)\n");
    }
#endif
}

#if ((ARKRTOS_USE_PAGING == 1) && (ARKRTOS_USE_PRIV == 1))
/* ============================================================
 * 次核分页自检（R2）
 * @details 次核在 arkrtos_smp_secondary_main() 里打开分页，本核（CPU0）只读它
 *          留下的读数。三列缺一不可：
 *            on   = 1 表示 CRMD.PG 真的置上了（不是「请求过」）；
 *            rc   = port 层返回码，0 成功，负数是原因（-1 无快照 / -2 溢出 /
 *                   -3 开了但翻译不对）；
 *            look = 次核自己在内核 .bss 地址上读回恒等映射的结果。
 *          判据同样是串口上的原始读数。超时如实打 FAIL，不挂死。
 * ============================================================ */
static void arkrtos_smp_paging_self_test(void)
{
    uint32 cpu;
    uint32 spin;
    uint32 ok = 0u;

#if (ARKRTOS_CPU_NUM < 2)
    ARKRTOS_CONSOLE_PRINTF("[smp] pg result=skip(no secondary)\n");
#else
    for(cpu = 1u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
    {
        for(spin = 0u; spin < SMP_SELF_TEST_SPIN; spin++)
        {
            if(arkrtos_smp_cpu[cpu].pg_rc != 0xFFFFFFFFu)
            {
                break;                /* 次核已经报过结果了 */
            }
            arkrtos_port_spin_hint();
        }

        ARKRTOS_CONSOLE_PRINTF("[smp] pg cpu%lu on=%lu rc=", (unsigned long)(cpu), (unsigned long)(arkrtos_smp_cpu[cpu].pg_on));
        if(arkrtos_smp_cpu[cpu].pg_rc == 0xFFFFFFFFu)
        {
            ARKRTOS_CONSOLE_PRINTF("(not reported)");
        }
        else if(arkrtos_smp_cpu[cpu].pg_rc == 0u)
        {
            ARKRTOS_CONSOLE_PRINTF("%lu", (unsigned long)(0u));
        }
        else
        {
            /* 负码：先打符号再打绝对值（putu 只认无符号） */
            ARKRTOS_CONSOLE_PRINTF("-%lu", (unsigned long)((uint32)(0u - arkrtos_smp_cpu[cpu].pg_rc)));
        }
        ARKRTOS_CONSOLE_PRINTF(" look=");
        if(arkrtos_smp_cpu[cpu].pg_look == 0xFFFFFFFFu)
        {
            ARKRTOS_CONSOLE_PRINTF("(none)");
        }
        else
        {
            ARKRTOS_CONSOLE_PRINTF("%lu", (unsigned long)(arkrtos_smp_cpu[cpu].pg_look));
        }

        if((arkrtos_smp_cpu[cpu].pg_on == 1u) &&
           (arkrtos_smp_cpu[cpu].pg_rc == 0u) &&
           (arkrtos_smp_cpu[cpu].pg_look == 1u))
        {
            ok++;
        }
        else
        {
            /* 失败时把读回的原始读数一并打出来：hit 分辨「条目没进去」与
             * 「进去了但翻译不对」，ppn/ps 是那条条目的实际内容。 */
            ARKRTOS_CONSOLE_PRINTF(" hit=%lu ppn=0x%08lx ps=%lu", (unsigned long)(arkrtos_smp_cpu[cpu].pg_hit), (unsigned long)(arkrtos_smp_cpu[cpu].pg_ppn), (unsigned long)(arkrtos_smp_cpu[cpu].pg_ps));
        }
        ARKRTOS_CONSOLE_PRINTF("\n");
    }

    ARKRTOS_CONSOLE_PRINTF("[smp] pg result=");
    if(ok == ((uint32)ARKRTOS_CPU_NUM - 1u))
    {
        ARKRTOS_CONSOLE_PRINTF("ok\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("FAIL(secondary paging)\n");
    }
#endif
}
#endif /* ARKRTOS_USE_PAGING && ARKRTOS_USE_PRIV */
#endif /* ARKRTOS_USE_SMP == 1 */

#if ((ARKRTOS_USE_PAGING_SHM == 1) && (ARKRTOS_USE_PAGING_DEMAND == 1))
/* ============================================================
 * SysV shm 第一步：[SX] 同 PA 跨 space 映射原语的 QEMU 自检
 * @details 被测对象是 port 层四个新原语：pair_acquire / pair_release /
 *          map_foreign / unmap_foreign —— 「段持有帧、空间只挂载」这套
 *          所有权模型的最小可证形态。判据全部是串口上的原始读数：
 *            1) 同一对帧同时映射进 space 0 / space 1 的两个不同 VA，
 *               在 space 0 写、到 space 1 读得到，反向亦然：看到对方的字
 *               是「同一个物理页」的唯一证据；
 *            2) 八种坏参数（重复认领、空间越界、VA 未 8 KB 对齐、长度非
 *               8 KB 倍数、PA 未对齐、VA 越窗、PA 越池、重复映射）逐条必须
 *               回 -1 —— 全回则 neg=255；
 *            3) 撤销是「减引用不还帧」：两个空间都撤之后 release 才归零，
 *               再 release 必须回 -1（帧已经不在段手里），随后帧池可再分
 *               配到帧（池账是对的）。
 *
 *          窗口是每核一份、随空间漂移的状态：每次窗口 VA 访问都按
 *          「关中断 -> activate(space) -> 读写 -> 恢复」做（与 [shva] 同范式）。
 *          本函数在 main 初始化里、调度器起来之前跑，不睡眠、不等外部事件。
 * ============================================================ */
#define SX_VA0       ((unsigned long)ARKRTOS_QEMU_APP_BASE + 0x180000ul)
#define SX_VA1       ((unsigned long)ARKRTOS_QEMU_APP_BASE + 0x182000ul)
#define SX_LEN       0x2000ul
#define SX_SEED_A    0x53483041u        /* "SH0A" */
#define SX_SEED_B    0x53483042u        /* "SH0B" */

static uint32 s_sx_irq = 0u;

static int32 sx_win(uint32 space)
{
    s_sx_irq = ARKRTOS_ENTER_CRITICAL();
    return arkrtos_port_paging_activate(space);
}

static void sx_leave(void)
{
    ARKRTOS_EXIT_CRITICAL(s_sx_irq);
}

static void arkrtos_sysv_shm_prim_self_test(void)
{
    uint32 pa = 0u;
    uint32 pa2 = 0u;
    uint32 neg = 0u;
    uint32 see0 = 0u;
    uint32 see1 = 0u;
    uint32 see0b = 0u;
    int32  acq  = -2;
    int32  acq2 = -2;
    int32  m0 = -2;
    int32  m1 = -2;
    int32  u1 = -2;
    int32  u0 = -2;
    int32  u1b = -2;
    int32  rel = -2;
    int32  rel2 = -2;
    int32  ra = -2;
    int32  rf = -2;

    if(arkrtos_port_paging_frame_alloc(2u, &pa) != 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[SX] result=FAIL(no frames)\n");
        return;
    }

    acq  = arkrtos_port_paging_pair_acquire(pa);
    acq2 = arkrtos_port_paging_pair_acquire(pa);    /* 重复认领必须 -1 */
    neg |= (acq2 == -1) ? 1u : 0u;

    m0 = arkrtos_port_paging_map_foreign(0u, SX_VA0, SX_LEN, pa);
    m1 = arkrtos_port_paging_map_foreign(1u, SX_VA1, SX_LEN, pa);

    /* 越界空间号取板级上限本身（T132 APPS_MAX 2→4 后写死 2 会变成合法空间）。 */
    neg |= (arkrtos_port_paging_map_foreign((uint32)ARKRTOS_PAGING_APPS_MAX, SX_VA0, SX_LEN, pa) == -1) ? 2u : 0u;
    neg |= (arkrtos_port_paging_map_foreign(0u, SX_VA0 + 0x1000ul, SX_LEN, pa) == -1) ? 4u : 0u;
    neg |= (arkrtos_port_paging_map_foreign(0u, SX_VA0, 0x1000ul, pa) == -1) ? 8u : 0u;
    neg |= (arkrtos_port_paging_map_foreign(0u, SX_VA0, SX_LEN, pa + 4u) == -1) ? 16u : 0u;
    neg |= (arkrtos_port_paging_map_foreign(0u,
                                            (unsigned long)ARKRTOS_QEMU_APP_BASE - 0x2000ul,
                                            SX_LEN, pa) == -1) ? 32u : 0u;
    neg |= (arkrtos_port_paging_map_foreign(0u, SX_VA0, SX_LEN,
                                            pa + 0x01000000u) == -1) ? 64u : 0u;
    neg |= (arkrtos_port_paging_map_foreign(0u, SX_VA0, SX_LEN, pa) == -1) ? 128u : 0u;

    if(sx_win(0u) == 0)
    {
        *(volatile uint32 *)(unsigned long)SX_VA0 = SX_SEED_A;
        see0 = *(volatile uint32 *)(unsigned long)SX_VA0;
    }
    sx_leave();

    if(sx_win(1u) == 0)
    {
        see1 = *(volatile uint32 *)(unsigned long)SX_VA1;
        *(volatile uint32 *)(unsigned long)SX_VA1 = SX_SEED_B;
    }
    sx_leave();

    if(sx_win(0u) == 0)
    {
        see0b = *(volatile uint32 *)(unsigned long)SX_VA0;
    }
    sx_leave();

    u1  = arkrtos_port_paging_unmap_foreign(1u, SX_VA1, SX_LEN);
    u0  = arkrtos_port_paging_unmap_foreign(0u, SX_VA0, SX_LEN);
    u1b = arkrtos_port_paging_unmap_foreign(1u, SX_VA1, SX_LEN);   /* 已撤：-1 */
    rel  = arkrtos_port_paging_pair_release(pa);
    rel2 = arkrtos_port_paging_pair_release(pa);    /* ref 已 0：-1 */
    ra   = arkrtos_port_paging_frame_alloc(2u, &pa2);
    if(ra == 0)
    {
        rf = arkrtos_port_paging_frame_free(pa2, 2u);
    }

    ARKRTOS_CONSOLE_PRINTF("[SX] alloc pa=0x%08lx acq=%d acq2=%d\n",
                           (unsigned long)pa, (int)acq, (int)acq2);
    ARKRTOS_CONSOLE_PRINTF("[SX] map s0=%d s1=%d neg=%lu\n",
                           (int)m0, (int)m1, (unsigned long)neg);
    ARKRTOS_CONSOLE_PRINTF("[SX] see0=0x%08lx see1=0x%08lx see0b=0x%08lx\n",
                           (unsigned long)see0, (unsigned long)see1,
                           (unsigned long)see0b);
    ARKRTOS_CONSOLE_PRINTF("[SX] unmap1=%d unmap0=%d unmap-again=%d\n",
                           (int)u1, (int)u0, (int)u1b);
    ARKRTOS_CONSOLE_PRINTF("[SX] release=%d release-again=%d realloc=%d free=%d\n",
                           (int)rel, (int)rel2, (int)ra, (int)rf);
    ARKRTOS_CONSOLE_PRINTF("[SX] result=");
    if((acq == 0) && (m0 == 0) && (m1 == 0) &&
       (see0 == SX_SEED_A) && (see1 == SX_SEED_A) && (see0b == SX_SEED_B) &&
       (neg == 255u) && (u1 == 0) && (u0 == 0) && (u1b == -1) &&
       (rel == 0) && (rel2 == -1) && (ra == 0) && (rf == 0))
    {
        ARKRTOS_CONSOLE_PRINTF("ok\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("FAIL(same-pa)\n");
    }
}
#endif /* PAGING_SHM && PAGING_DEMAND */


#if (ARKRTOS_USE_SMP_SCHED == 1) && (ARKRTOS_USE_SMP_BALANCE != 1)
/* ============================================================
 * 调度分核自检（只在 ARKRTOS_USE_SMP_SCHED=1 的镜像里编进来）
 * @details 判据同样是**串口上的原始读数**，不是"编过了"：
 *          1) 把一个纯计算任务迁到次核（arkrtos_smp_sched_task_to）；
 *          2) 在 CPU0 上读它的循环计数——它只可能由次核推进，因为 CPU0
 *             的就绪链里已经没有它了；
 *          3) 读次核的 cur/切换/迁入迁出计数，确认它真的挂在次核上；
 *          4) 要回 CPU0（arkrtos_smp_sched_task_back），确认归属回到 0、
 *             次核空闲、计数继续涨（这次是 CPU0 在跑它）。
 *
 *          **这个任务不调任何内核 API**：次核没有跨核保护，同步对象 /
 *          文件系统 / 设备表都不能碰；它只累加自己的计数，延时用
 *          arkrtos_port_delay_us（纯 rdtime 忙等，不碰全局结构）。
 * ============================================================ */

static volatile uint32 s_w_loops = 0u;
static uint32 s_stack_w[TASK_STACK_WORDS];
static int32  s_id_w = -1;

static void task_w(void)
{
    for(;;)
    {
        s_w_loops++;
        arkrtos_port_delay_us(200u);
    }
}

static void task_smp_chk(void)
{
    uint32 out[8];
    uint32 prev;
    uint32 round;

    for(round = 1u; round <= 6u; round++)
    {
        arkrtos_task_wait_internal(300u);

        prev = s_w_loops;
        arkrtos_task_wait_internal(200u);

        (void)arkrtos_smp_sched_selftest(out);

        ARKRTOS_CONSOLE_PRINTF("[sched] r=%lu cur1=0x%08lx q=%lu sw=%lu in=%lu out=%lu t=%lu owned=%lu loops=+%lu\n", (unsigned long)(round), (unsigned long)(out[0]), (unsigned long)(out[1]), (unsigned long)(out[2]), (unsigned long)(out[3]), (unsigned long)(out[4]), (unsigned long)(out[5]), (unsigned long)(out[7]), (unsigned long)(s_w_loops - prev));

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
        /* 对称档：次核上「用户任务真的跑起来」的硬读数。`user_in >= 1` 才
         * 说明有非特权任务被换到次核上执行过；夹具断这一条，不看日志时序。
         * 其余三项是同一快照里的换帧/当前任务/节拍计数，供人读。 */
        {
            uint32 ss[4];

            if(arkrtos_smp_sched_sym_stat(1u, ss) == 0)
            {
                ARKRTOS_CONSOLE_PRINTF("[sym] cpu1 user_in=%lu sw=%lu cur=%lu tick=%lu\n", (unsigned long)(ss[0]), (unsigned long)(ss[1]), (unsigned long)(ss[2]), (unsigned long)(ss[3]));
            }
        }
#endif

        if(round == 3u)
        {
            int32 rc = arkrtos_smp_sched_task_back(s_id_w);

            ARKRTOS_CONSOLE_PRINTF("[sched] back rc=%lu\n", (unsigned long)((uint32)rc));
        }
    }
}
#endif /* ARKRTOS_USE_SMP_SCHED == 1 */

#if (ARKRTOS_USE_SMP_SCHED == 1) && (ARKRTOS_USE_SMP_BALANCE != 1) && \
    (ARKRTOS_USE_PAGING == 1) && (ARKRTOS_USE_PRIV == 1) && \
    (ARKRTOS_USE_PAGING_DEMAND != 1)
/* ============================================================
 * 跨核共享 VA 自检（R3）
 * @note **按需档整段不编**：本演示押在「次核切到任务前自己把整张窗口
 *       装好」上，而 `ARKRTOS_USE_PAGING_DEMAND=1` 的窗口按第一次访问逐对
 *       装条目、切空间后窗口为空（见 `arkrtos_port_paging_activate` 的
 *       按需分支）。一个「栈/代码在窗口里、又要迁到次核」的内核任务在
 *       这一档会先在次核上落一次按需缺页，恢复出的帧 sp 是 0，随后
 *       一次压栈就 refill 到 `0xfffffe48` 停机 —— 那不是本演示要证的
 *       「同 VA 同帧」，而是按需档尚未覆盖「次核恢复窗口内内核帧」这条
 *       路径。与其打一个解读不出结论的 FAIL，不如按档编掉；这条边界
 *       登记在 已知限制。
 * @details 要证明的事情只有一句：**同一个窗口 VA 在两核上翻译到同一块
 *          物理帧**。此前只有引导核能装这张窗口（它的 256 条页级条目不进
 *          次核的静态快照），所以一个 PLV3 任务被迁到次核会在第一条取指上
 *          就 refill 死。R3 让次核在切到用户任务前自己装一遍窗口，并在同
 *          一帧上补 PRMD 的 PPLV。
 *
 *          判据是串口上的原始读数：
 *            1) `[shva] win inst` >= 1 且 `rc=0` —— 次核真的自己装了；
 *            2) `[shva] core1=1` —— 迁移期间次核的 cur 指向这个任务；
 *            3) `[shva] data` 等于种子 + 1 —— 次核读到 CPU0 写的值并写回
 *               同一段 VA，CPU0 再读回来（跨核共享 VA 的直接证据）；
 *            4) `[shva] back rc=0 owned=0` —— 归属回到 CPU0，次核空闲。
 *
 *          **这个任务不调任何内核 API**：次核上的 SYS 一律致命停机，
 *          连入口返回（arkrtos_task_entry_return 走内核）都不行，所以它
 *          置完 ACK 之后原地自旋，由 CPU0 侧收尾。
 *
 *          **为什么这个任务不是 PLV3**：页级窗口档下 0x02000000 起 2 MB 的
 *          翻译由「当前装着的空间」决定 —— space 0 的窗口指向帧池里自己那
 *          2 MB，不是 QEMU 把 .appprobe 装进去的那块物理内存。所以放在
 *          .appprobe 里的**代码**一旦窗口装好就取不到了（读回来是池里的
 *          零）。本演示要量的是「栈与数据经窗口在两核间共享」，不是 PLV3 保护
 *          （那条由 ELF 程序与 PLV3 探针各自覆盖），所以任务保持 PLV0：代码在
 *          内核恒等映射里天然可执行，栈与信箱放在窗口里一段保留 VA 上。
 * ============================================================ */
#define LA_SHVA_MAGIC   0x53485641u      /* "SHVA" */
#define SHVA_REQ        0u               /* CPU0 写的请求魔数 */
#define SHVA_DATA       1u               /* 种子；次核 +1 写回 */
#define SHVA_ACK        2u               /* 次核置成魔数 */
#define SHVA_LOOPS      3u               /* 次核自旋次数（证明它真跑起来了） */

/* 信箱与任务栈都在**窗口 VA 里的一段保留地址**上：CPU0 按这段 VA 写，
 * 次核按同一段 VA 读写 —— 这就是被测的东西本身。
 *
 * 为什么不是 .appprobe 里的两个静态数组：页级窗口档下窗口 VA 的物理落点由
 * 「当前装着的空间」决定（space 0 -> 帧池里自己那 2 MB），静态数组所在的
 * 那 2 MB 物理页在不装窗口时才是 0x02000000。演示要的恰恰是「经窗口」的访问，
 * 所以地址必须是窗口 VA，而且必须落在**没人占**的一段上：
 *   0x02000000 起    ELF 装载器放程序段（实测 6392 字节）
 *   0x02100000       本演示保留区（窗口里 1 MB 处，装载器的程序段与用户栈
 *                    都在它两边的远处）
 *   窗口顶端向下      ELF 程序的用户栈（32 KB）
 *   [0x02100000, 0x02100800)  任务栈（2 KB，从高往低用）
 *   [0x02100800, 0x02100810)  信箱（4 字）
 */
#define SHVA_STACK_VA   0x02100000u
#define SHVA_STACK_LEN  0x800u
#define SHVA_BOX_VA     0x02100800u
#define SHVA_BOX        ((volatile uint32 *)(unsigned long)SHVA_BOX_VA)

static uint32 s_stack_shva_chk[TASK_STACK_WORDS];
static int32  s_id_shva = -1;

static void task_shva(void)
{
    uint32 n = 0u;

    /* 等 CPU0 把种子写好（PLV3 里只能读自己的页，不能发 SVC） */
    while(SHVA_BOX[SHVA_DATA] == 0u)
    {
    }
    SHVA_BOX[SHVA_DATA] = SHVA_BOX[SHVA_DATA] + 1u;
    SHVA_BOX[SHVA_ACK]  = LA_SHVA_MAGIC;

    /* 不退出、不调内核：次核上这两件事都是致命停机 */
    for(;;)
    {
        n++;
        SHVA_BOX[SHVA_LOOPS] = n;
    }
}

/* 窗口是**每核**一份、随调度漂移的状态：观察者在 wait 里一阻塞，别的用户
 * 任务就会把窗口换成自己的空间；醒来再按窗口 VA 去读，轻则读到别人的帧，
 * 重则 PLV0 直接 refill 致命（实测踩到过：badv=0x02000808 = 信箱的 ACK 槽）。
 * 所以窗口 VA 的每一次访问都按「关中断 -> 装 space 0 -> 读写 -> 恢复中断」
 * 这一段做，中间不给调度器插进来的机会。 */
static uint32 s_shva_irq = 0u;

/* 关中断走内核自己的临界区 API，不手写内联汇编。
 * 手写版本（csrrd CRMD + csrxchg 清 bit2）在 -O2 下把掩码常量放在一个
 * callee-saved 寄存器里跨调用复用，实测出现过掩码变成 0x10（CRMD.PG）的
 * 情形 —— 那一下关掉的不是中断而是**分页**，随后任何跨页取指都变成
 * PPI，整机停死（QEMU -d int 抓到 pc=0x24e640 反复 exception 7）。
 * 内核 API 的掩码在函数内是局部量，且进入/退出成对，不依赖调用者的寄存器分配。 */
static int32 shva_win_enter(void)
{
    s_shva_irq = ARKRTOS_ENTER_CRITICAL();

    return arkrtos_port_paging_activate(0u);
}

static void shva_win_leave(void)
{
    ARKRTOS_EXIT_CRITICAL(s_shva_irq);
}

#if (ARKRTOS_USE_SMP_TLB_SD == 1)
/* 跨核 TLB 失效 + 回执自检（R4）
 * @details 只有在次核真的装过 space 0 的窗口时才有可证的对象：本函数由
 *          [shva] 观测者在「次核已经跑起窗口里的任务」之后调用，因此
 *          arkrtos_smp_sched_win_space(1) 必须等于 0（这是前置条件，先打印
 *          再判，不满足就如实 FAIL，不把 skip 当成功）。
 *
 *          三段读数：
 *            1) 正向：arkrtos_smp_tlb_shootdown(0, 任务栈页 VA, 1) 必须回 0，
 *               且 sd_ack / sd_inval 各涨 1。sd_ack 由**目标核写、发起核读**，
 *               所以「发完就假装成功」的假实现过不了这一条；
 *            2) 负控制：sd_drop 置 1，目标核看了请求但故意不回执 -> 必须
 *               回 -2 且 sd_timeout 涨 1（证明没回执不会被当成成功）；
 *            3) 恢复：sd_drop 清 0 再来一次 -> 必须回 0 且 sd_inval 再涨 1
 *               （证明 -2 没把协议搞坏）。
 *
 *          **不证明的事**：旧 TLB 条目「确实消失了」这一层没有数据级证明
 *          （需要 remap API 或真机观察访存行为），本档只证「请求被目标核
 *          处理并回执」。真机未验证（R5）。 */
static void sd_self_test(void)
{
    uint32 wspace;
    uint32 a0;
    uint32 k0;
    uint32 i0;
    uint32 t0;
    uint32 a1;
    uint32 k1;
    uint32 i1;
    uint32 t1;
    uint32 a2;
    uint32 k2;
    uint32 i_ini;
    uint32 i_end;
    int32  rc_pos;
    int32  rc_neg;
    int32  rc_rec;

    wspace = arkrtos_smp_sched_win_space(1u);

    a0 = arkrtos_smp_sd_ack;
    k0 = arkrtos_smp_sd_inval;
    i0 = arkrtos_smp_sd_skip;
    t0 = arkrtos_smp_sd_timeout;

    i_ini = arkrtos_smp_cpu[1].ipi_count;
    rc_pos = arkrtos_smp_tlb_shootdown(0u, (unsigned long)SHVA_STACK_VA, 1u);
    i_end = arkrtos_smp_cpu[1].ipi_count;

    a1 = arkrtos_smp_sd_ack;
    k1 = arkrtos_smp_sd_inval;
    i1 = arkrtos_smp_sd_skip;
    t1 = arkrtos_smp_sd_timeout;

    ARKRTOS_CONSOLE_PRINTF("[sd] win=%lu pos rc=%lu dack=%lu dinval=%lu dskip=%lu dtimeout=%lu dipi1=%lu seq1=%lu ack1=%lu rc1=%lu\n", (unsigned long)(wspace), (unsigned long)((uint32)rc_pos), (unsigned long)(a1 - a0), (unsigned long)(k1 - k0), (unsigned long)(i1 - i0), (unsigned long)(t1 - t0), (unsigned long)(i_end - i_ini), (unsigned long)(arkrtos_smp_sd_slot[1].seq), (unsigned long)(arkrtos_smp_sd_slot[1].ack), (unsigned long)(arkrtos_smp_sd_slot[1].last_rc));

    /* 负控制：目标核看了请求但不回执 */
    arkrtos_smp_sd_drop = 1u;
    rc_neg = arkrtos_smp_tlb_shootdown(0u, (unsigned long)SHVA_STACK_VA, 1u);
    arkrtos_smp_sd_drop = 0u;
    a2 = arkrtos_smp_sd_ack;
    k2 = arkrtos_smp_sd_inval;
    ARKRTOS_CONSOLE_PRINTF("[sd] neg rc=%lu dack=%lu\n", (unsigned long)((uint32)rc_neg), (unsigned long)(a2 - a1));

    rc_rec = arkrtos_smp_tlb_shootdown(0u, (unsigned long)SHVA_STACK_VA, 1u);
    ARKRTOS_CONSOLE_PRINTF("[sd] rec rc=%lu dack=%lu dinval=%lu\n", (unsigned long)((uint32)rc_rec), (unsigned long)(arkrtos_smp_sd_ack - a2), (unsigned long)(arkrtos_smp_sd_inval - k2));

    ARKRTOS_CONSOLE_PRINTF("[sd] result=");
    if((wspace == 0u) &&
       (rc_pos == 0) && ((a1 - a0) >= 1u) && ((k1 - k0) == 1u) &&
       ((i1 - i0) == 0u) &&
       (rc_neg == -2) && ((a2 - a1) == 0u) &&
       (rc_rec == 0) && ((arkrtos_smp_sd_inval - k2) == 1u))
    {
        ARKRTOS_CONSOLE_PRINTF("ok\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("FAIL(shootdown ack)\n");
    }
}
#endif /* ARKRTOS_USE_SMP_TLB_SD */

/* CPU0 侧观测者：迁移 -> 等 ACK -> 收回 -> 确认归属 -> 停掉任务 -> 判结果 */
static void task_shva_chk(void)
{
    uint32 st[8];
    uint32 win[3];
    uint32 seed = 0x1234u;
    uint32 i;
    uint32 ack = 0u;
    uint32 core1 = 0u;
    uint32 loops = 0u;
    uint32 data = 0u;
    uint32 owned = 0xFFFFFFFFu;
    int32  rc_to = -99;
    int32  rc_back = -99;
    int32  idx = s_id_shva - 1;
    uint32 win_rc_bad = 0u;

    /* 窗口必须停在 space 0：下面按同一段 VA 读写信箱，窗口若停在别的
     * 空间，读到的就是别人的帧（那会变成自欺的读数）。 */
    if(shva_win_enter() != 0)
    {
        win_rc_bad = 0xFFFFu;
    }
    SHVA_BOX[SHVA_REQ]   = LA_SHVA_MAGIC;
    SHVA_BOX[SHVA_DATA]  = seed;
    SHVA_BOX[SHVA_ACK]   = 0u;
    SHVA_BOX[SHVA_LOOPS] = 0u;
    shva_win_leave();

    if(s_id_shva > 0)
    {
        rc_to = arkrtos_smp_sched_task_to(s_id_shva, 1u);
    }

    ARKRTOS_CONSOLE_PRINTF("[shva] id=%lu to rc=%lu\n", (unsigned long)((uint32)s_id_shva), (unsigned long)((uint32)rc_to));

    for(i = 0u; i < 40u; i++)
    {
        uint32 rcw;

        arkrtos_task_wait_internal(50u);
        (void)arkrtos_smp_sched_selftest(st);
        if(st[0] == (uint32)idx)
        {
            core1 = 1u;
        }

        rcw = (uint32)shva_win_enter();
        if(rcw != 0u)
        {
            win_rc_bad = rcw;
        }
        if(SHVA_BOX[SHVA_ACK] == LA_SHVA_MAGIC)
        {
            ack = 1u;
        }
        shva_win_leave();

        if(ack != 0u)
        {
            break;
        }
    }

    if(shva_win_enter() == 0)
    {
        data  = SHVA_BOX[SHVA_DATA];
        loops = SHVA_BOX[SHVA_LOOPS];
    }
    else
    {
        win_rc_bad = 0xEEEEu;
    }
    shva_win_leave();
#if (ARKRTOS_USE_SMP_TLB_SD == 1)
    /* R4：次核此刻正跑着窗口里的任务（ack == 1 的前提），窗口一定装着
     * space 0 —— 这是跨核失效唯一有意义的对象。任务还没迁回，别先收回。 */
    if(ack == 1u)
    {
        sd_self_test();
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[sd] skip: core1 task not up\n[sd] result=FAIL(shootdown ack)\n");
    }
#endif

    if(s_id_shva > 0)
    {
        rc_back = arkrtos_smp_sched_task_back(s_id_shva);
    }

    for(i = 0u; i < 40u; i++)
    {
        arkrtos_task_wait_internal(50u);
        (void)arkrtos_smp_sched_selftest(st);
        owned = st[7];
        if((owned == 0u) && (st[0] == 0xFFFFFFFFu))
        {
            break;
        }
    }

    (void)arkrtos_smp_sched_win_stat(win);

    ARKRTOS_CONSOLE_PRINTF("[shva] win inst=%lu rc=%lu space=%lu\n", (unsigned long)(win[0]), (unsigned long)((uint32)win[1]), (unsigned long)(win[2]));

    ARKRTOS_CONSOLE_PRINTF("[shva] ack=%lu core1=%lu data=0x%08lx loops=%lu\n", (unsigned long)(ack), (unsigned long)(core1), (unsigned long)(data), (unsigned long)(loops));

    ARKRTOS_CONSOLE_PRINTF("[shva] back rc=%lu owned=%lu winrc=%lu\n", (unsigned long)((uint32)rc_back), (unsigned long)(owned), (unsigned long)(win_rc_bad));

    /* 停掉演示任务：它已经是 CPU0 的普通 READY 用户任务，留着只会一直自旋。
     * 摘链 + 降到最低优先级就够（与 [bal] park 同一手法），不删槽位 ——
     * 删除任务要有回收路径，这里没有。 */
    if((idx >= 0) && (idx < (int32)arkrtos_task_count))
    {
        arkrtos_ready_del(idx);
        arkrtos_task_table[idx].priority      = 200u;
        arkrtos_task_table[idx].base_priority = 200u;
    }

    ARKRTOS_CONSOLE_PRINTF("[shva] result=");
    if((rc_to == 0) && (ack == 1u) && (core1 == 1u) &&
       (data == (seed + 1u)) && (loops != 0u) &&
       (rc_back == 0) && (owned == 0u) && (win_rc_bad == 0u) &&
       (win[0] >= 1u) && (win[1] == 0u))
    {
        ARKRTOS_CONSOLE_PRINTF("ok\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("FAIL(shared va)\n");
    }
}
#endif /* R3: SMP_SCHED && !BALANCE && PAGING && PRIV */

#if (ARKRTOS_USE_SMP_BALANCE == 1)
/* ============================================================
 * 自动负载均衡自检（AMP 策略层，不是对称调度）
 * @details 两个纯计算任务登记进候选表，之后**不由人迁移**：策略自己会在
 *          次核空闲、且 CPU0 还有两个以上就绪任务时迁一个过去。
 *
 *          判据是串口上的原始读数，不是"编过了"：
 *            1) `[bal] out` 非 0 —— 自动迁出确实发生；
 *            2) 两个循环计数**都在涨**，且被迁走的那个 `c1`/`c2` 变成 1
 *               —— 它在次核上继续推进；
 *            3) `[bal] cur1` 指向被迁任务的下标（任务号减一）；
 *            4) 演示结束后 `[bal] park` 把两个 worker 降到最低优先级并
 *               停下来，CPU0 交还给镜像里的其它任务。
 *
 *          **边界**：两个 worker 只累加自己的计数、只用 rdtime 忙等，
 *          不碰任何内核 API —— 次核没有跨核保护，任何会走内核调度器的
 *          路径（阻塞、退出、改优先级）都不许在次核上出现。
 *          它们刻意同优先级：CPU0 上按时间片轮转，两个计数才会一起涨。
 * ============================================================ */

static volatile uint32 s_b1_loops = 0u;
static volatile uint32 s_b2_loops = 0u;
static volatile uint32 s_b1_core  = 0xFFFFFFFFu;
static volatile uint32 s_b2_core  = 0xFFFFFFFFu;
static volatile uint32 s_bal_stop = 0u;
static uint32 s_stack_b1[TASK_STACK_WORDS];
static uint32 s_stack_b2[TASK_STACK_WORDS];
static uint32 s_stack_bal[TASK_STACK_WORDS];
static int32  s_id_b1 = -1;
static int32  s_id_b2 = -1;

/* 两个 worker 共用同一条循环体：差别只有各自的计数与核号落点。 */
static void bal_worker_body(volatile uint32 *loops, volatile uint32 *core)
{
    for(;;)
    {
        if(s_bal_stop != 0u)
        {
            /* 演示收尾：停在原地不占 CPU。worker 不能退出——任务退出要走
             * 内核调度器，而次核上的任务绝不能碰那条路径。 */
            arkrtos_port_wfi();
            continue;
        }
        *core = arkrtos_port_cpu_id();
        (*loops)++;
        arkrtos_port_delay_us(200u);
    }
}

static void task_b1(void)
{
    bal_worker_body(&s_b1_loops, &s_b1_core);
}

static void task_b2(void)
{
    bal_worker_body(&s_b2_loops, &s_b2_core);
}

/* 把 worker 降到最低优先级（与 idle 同级）并停掉。
 * 次核上的 worker 不在 CPU0 就绪链上，改完优先级**不能**往 CPU0 链上挂。 */
static void bal_park(int32 task_id)
{
    int32 idx = task_id - 1;

    if((idx < 0) || (idx >= (int32)arkrtos_task_count))
    {
        return;
    }
    arkrtos_ready_del(idx);
    arkrtos_task_table[idx].priority      = 200u;
    arkrtos_task_table[idx].base_priority = 200u;
    if(arkrtos_smp_sched_owned_by_other(idx) == 0u)
    {
        arkrtos_ready_add(idx);
    }
}

static void task_bal_chk(void)
{
    uint32 out[8];
    uint32 bst[4];
    uint32 prev1;
    uint32 prev2;
    uint32 round;

    for(round = 1u; round <= 6u; round++)
    {
        arkrtos_task_wait_internal(300u);

        prev1 = s_b1_loops;
        prev2 = s_b2_loops;
        arkrtos_task_wait_internal(200u);

        (void)arkrtos_smp_sched_selftest(out);
        (void)arkrtos_smp_sched_balance_stat(bst);

        ARKRTOS_CONSOLE_PRINTF("[bal] r=%lu out=%lu back=%lu idle=%lu tick=%lu cur1=%lu q1=%lu b1=+%lu c1=%lu b2=+%lu c2=%lu\n", (unsigned long)(round), (unsigned long)(bst[0]), (unsigned long)(bst[1]), (unsigned long)(bst[2]), (unsigned long)(bst[3]), (unsigned long)(out[0]), (unsigned long)(out[1]), (unsigned long)(s_b1_loops - prev1), (unsigned long)(s_b1_core), (unsigned long)(s_b2_loops - prev2), (unsigned long)(s_b2_core));
    }

    /* 收尾：先把两个 worker 从候选表摘掉（策略不再动它们），再降到
     * 最低优先级并停下。必须在关中断下改优先级与就绪链，避免与本核
     * 下一次调度决策交错。 */
    (void)arkrtos_smp_sched_auto_del(s_id_b1);
    (void)arkrtos_smp_sched_auto_del(s_id_b2);
    s_bal_stop = 1u;

    ARKRTOS_DISABLE_IRQ();
    bal_park(s_id_b1);
    bal_park(s_id_b2);
    ARKRTOS_ENABLE_IRQ();

    ARKRTOS_CONSOLE_PRINTF("[bal] park b1=%lu b2=%lu done\n", (unsigned long)((uint32)s_id_b1), (unsigned long)((uint32)s_id_b2));
}
#endif /* ARKRTOS_USE_SMP_BALANCE == 1 */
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

/* ==================================================================
 * 软总线物理线的双节点演示（默认不编：ARKRTOS_BUS_LINE_DEMO 未定义）
 *
 * 为什么要有这一段：`bus selftest` 走的是板内 loopback —— 帧编解码/环形
 * 缓冲/收发路径都是真的，但字节没有出过芯片。这里补的另一半是把同一个总线
 * 节点接到**第二路 UART**上，让两台机器实例经一根真线对连（QEMU 上是
 * 两个 -chardev socket 互连）。
 *
 * 三种角色，由 -DARKRTOS_BUS_LINE_ROLE 选：
 *   0  接线核验：只往线上写三行文本，不建总线。用来回答「第二路 UART 到底
 *      连上没有」——它绕开帧编码，对端任何字节都能看到。
 *   1  发起方：定向发布（QoS1）+ 远程调用，拿到回包后打一行 result=ok。
 *      判据是**回包内容**（每个参数字节 +1），不是"我发出去了"。
 *   2  应答方：订阅 + 注册回显方法，收到消息/服务过一次调用就打 result=ok，
 *      之后继续 pump（发起方的重传要靠它答）。
 *
 * 防假绿：发起方在 20 s 内没拿到回包就打 result=fail —— 没有对端时它必须
 * 失败，否则这个演示什么也没证明。工具 tools/bus_line_two_nodes.py 同时跑
 * 「有对端」与「只有发起方」两种情形来钉住这条。
 * ================================================================== */
#if defined(ARKRTOS_BUS_LINE_DEMO) && (ARKRTOS_BUS_LINE_DEMO == 1)

#ifndef ARKRTOS_BUS_LINE_ROLE
#define ARKRTOS_BUS_LINE_ROLE      1
#endif
#ifndef ARKRTOS_BUS_LINE_NODE_ID
#define ARKRTOS_BUS_LINE_NODE_ID   0x00002101u
#endif
#ifndef ARKRTOS_BUS_LINE_PEER_ID
#define ARKRTOS_BUS_LINE_PEER_ID   0x00002102u
#endif

#define LINE_STACK_WORDS          2048u   /* 8 KB：扣 2080 B 陷阱帧（T124） */
#define LINE_TOPIC                "line/hb"
#define LINE_METHOD               0x0001u   /* = ARK_BUS_M_PING */
#define LINE_PUB_EVERY_TICKS      600u      /* 300 ms @ 500 us/拍 */
#define LINE_RPC_EVERY_TICKS      1200u     /* 600 ms */
/* 20 s。门禁的"无对端必须失败"那一档会用 -D 覆盖成 2 s：判据的语义没变，
 * 只是不必为了让一件事失败而把自动化测试拖到 20 s。 */
#ifndef LINE_GIVE_UP_TICKS
#define LINE_GIVE_UP_TICKS        40000u
#endif

static uint32 s_stack_line[LINE_STACK_WORDS];
static uint32 s_line_rx;          /* 应答方：收到的消息数 */
static uint32 s_line_served;      /* 应答方：服务过的调用数 */
static uint32 s_line_replies;     /* 发起方：收到的回包数 */
static int    s_line_last_status; /* 发起方：回包状态 */
static uint32 s_line_rpc_fail;    /* 发起方：RPC 超时/失败次数 */
static uint8  s_line_echo[16];    /* 发起方：回包内容 */
static uint16 s_line_echo_len;

static void line_on_msg(const char *topic, const uint8 *payload, uint16 len,
                        void *user)
{
    (void)payload;
    (void)user;
    s_line_rx++;
    ARKRTOS_CONSOLE_PRINTF("[line] rx topic=%s len=%lu\n", (topic != NULL) ? topic : "-", (unsigned long)((uint32)len));
}

/* 回显处理器：每个参数字节 +1。选这个形状是因为它既是"服务真的执行了"的
 * 证据（内容是算出来的，不是回填的），又能一眼看出字节序有没有错位。 */
static int line_echo_handler(struct ark_bus *bus, uint32 from,
                             const uint8 *params, uint16 plen,
                             uint8 *reply, uint16 rcap, uint16 *rlen,
                             void *user)
{
    uint16 i;
    uint16 n = plen;

    (void)bus;
    (void)from;
    (void)user;
    s_line_served++;
    if(n > rcap)
    {
        n = rcap;
    }
    for(i = 0u; i < n; i++)
    {
        reply[i] = (uint8)((params != NULL) ? (params[i] + 1u) : 1u);
    }
    *rlen = n;
    return ARK_BUS_OK;
}

static void line_on_rpc(int status, const uint8 *result, uint16 len, void *user)
{
    uint16 i;
    uint16 n = len;

    (void)user;
    /* 超时/失败也会回调（len=0、result 可能为空），那不是"收到回包"。
     * 只统计 status==0 的成功应答，否则无对端时会被自己的超时回调骗成 ok。 */
    if(status != 0)
    {
        s_line_rpc_fail++;
        return;
    }
    s_line_replies++;
    s_line_last_status = status;
    if(n > (uint16)sizeof(s_line_echo))
    {
        n = (uint16)sizeof(s_line_echo);
    }
    s_line_echo_len = n;
    for(i = 0u; i < n; i++)
    {
        s_line_echo[i] = (result != NULL) ? result[i] : (uint8)0u;
    }
}

static void task_bus_line(void)
{
    int32  rc;
    uint32 now;
    uint32 t0;
    uint32 last_pub = 0u;
    uint32 last_rpc = 0u;
    uint32 n_pub = 0u;
    uint32 n_rpc = 0u;
    uint32 done = 0u;
    uint32 reported = 0u;

    /* 让启动行先出去：串口是逐字节轮询写的，这里只求日志顺序好读。 */
    arkrtos_task_wait_internal(300u);

#if (ARKRTOS_BUS_LINE_ROLE == 0)
    /* 接线核验：不建总线，只往第二路 UART 写三行。 */
    rc = arkrtos_softbus_line_probe(3u);
    ARKRTOS_CONSOLE_PRINTF("[line] role=probe bytes=%lu%s", (unsigned long)((rc > 0) ? (uint32)rc : 0u), (rc > 0) ? " result=ok\n" : " result=fail\n");
    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
#else
    rc = arkrtos_softbus_line_init(ARKRTOS_BUS_LINE_NODE_ID,
                                   (ARKRTOS_BUS_LINE_ROLE == 2) ? 2u : 1u);
    ARKRTOS_CONSOLE_PRINTF("[line] init node=0x%08lx role=%lu rc=%lu\n", (unsigned long)(ARKRTOS_BUS_LINE_NODE_ID), (unsigned long)(ARKRTOS_BUS_LINE_ROLE), (unsigned long)((uint32)rc));
    if(rc != 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[line] result=fail (line init failed)\n");
        for(;;)
        {
            arkrtos_task_wait_internal(1000u);
        }
    }

#if (ARKRTOS_BUS_LINE_ROLE == 2)
    (void)arkrtos_softbus_line_subscribe(LINE_TOPIC, line_on_msg, NULL);
    (void)arkrtos_softbus_line_rpc_register(LINE_METHOD, line_echo_handler, NULL);
#else
    (void)arkrtos_softbus_line_subscribe(LINE_TOPIC, line_on_msg, NULL);
#endif

    t0 = arkrtos_kernel_get_tick();

    for(;;)
    {
        (void)arkrtos_softbus_line_pump(1u);
        now = arkrtos_kernel_get_tick();

#if (ARKRTOS_BUS_LINE_ROLE == 1)
        if(done == 0u)
        {
            if((now - last_pub) >= LINE_PUB_EVERY_TICKS)
            {
                last_pub = now;
                rc = arkrtos_softbus_line_publish(ARKRTOS_BUS_LINE_PEER_ID,
                                                  LINE_TOPIC, "hello", 5u);
                if(rc > 0)
                {
                    n_pub++;
                }
            }
            if((s_line_replies == 0u) && ((now - last_rpc) >= LINE_RPC_EVERY_TICKS))
            {
                last_rpc = now;
                rc = arkrtos_softbus_line_rpc(ARKRTOS_BUS_LINE_PEER_ID, LINE_METHOD,
                                              "ping", 4u, line_on_rpc, NULL);
                if(rc > 0)
                {
                    n_rpc++;
                }
            }
            if(s_line_replies > 0u)
            {
                /* 期望 'p','i','n','g' + 1 = 'q','j','o','h' */
                int echo_ok = (s_line_last_status == 0)
                              && (s_line_echo_len == 4u)
                              && (s_line_echo[0] == (uint8)'q')
                              && (s_line_echo[1] == (uint8)'j')
                              && (s_line_echo[2] == (uint8)'o')
                              && (s_line_echo[3] == (uint8)'h');

                ARKRTOS_CONSOLE_PRINTF("[line] node=0x%08lx pubs=%lu rpc=%lu reply_len=%lu%s%s", (unsigned long)(ARKRTOS_BUS_LINE_NODE_ID), (unsigned long)(n_pub), (unsigned long)(n_rpc), (unsigned long)((uint32)s_line_echo_len), echo_ok ? " echo=ok" : " echo=BAD", echo_ok ? " result=ok\n" : " result=fail\n");
                done = 1u;
            }
            else if((now - t0) >= LINE_GIVE_UP_TICKS)
            {
                ARKRTOS_CONSOLE_PRINTF("[line] node=0x%08lx pubs=%lu rpc=%lu rpc_fail=%lu result=fail (no reply)\n", (unsigned long)(ARKRTOS_BUS_LINE_NODE_ID), (unsigned long)(n_pub), (unsigned long)(n_rpc), (unsigned long)(s_line_rpc_fail));
                done = 1u;
            }
        }
#else
        /* 应答方：两件事都发生过才打 ok，之后继续 pump（重传要靠它答）。 */
        if((reported == 0u) && (s_line_rx > 0u) && (s_line_served > 0u))
        {
            ARKRTOS_CONSOLE_PRINTF("[line] node=0x%08lx rx=%lu served=%lu result=ok\n", (unsigned long)(ARKRTOS_BUS_LINE_NODE_ID), (unsigned long)(s_line_rx), (unsigned long)(s_line_served));
            reported = 1u;
        }
#endif

        arkrtos_task_wait_internal(5u);
    }
#endif /* ARKRTOS_BUS_LINE_ROLE */
}
#endif /* ARKRTOS_BUS_LINE_DEMO */

#if (ARKRTOS_USE_ARKVM == 1)
/**
* @brief 开机自检：把 svc_demo 真正跑一遍（不靠操作者敲命令）
* @details 与本目标上的 hello.arkvm 演示同一思路：镜像里已经带好 blob，
*          这里只等存储任务写完，再走 `vm` 命令的同一条路径把它跑起来。
*          guest 是 rv32i 容器，在 LA64 上由 ark_vm 解释执行 —— 这正是
*          "一次编译、到处运行"要拿读数的地方：两边输出应逐行一致。
*/
static void task_vmdemo(void)
{
    static char s_arg0[] = "vm";
    static char s_arg1[] = "run";
    static char s_arg2[] = "/mnt/ram/svc_demo.arkvm";
    static char *s_argv[] = { s_arg0, s_arg1, s_arg2 };
    static char l_arg1[] = "run";
    static char l_arg2[] = "--linux";
    static char l_arg3[] = "/mnt/ram/lx_demo.arkvm";
    static char *l_argv[] = { s_arg0, l_arg1, l_arg2, l_arg3 };
    static char i_arg1[] = "info";
    static char *i_argv[] = { s_arg0, i_arg1 };

    arkrtos_task_wait_internal(2000u);


    /* 先报来源版本：这条读数回答的是「这一份解释器是哪次同步进来的」，
     * 门禁把它与 VENDOR.md 对账。 */
    ARKRTOS_CONSOLE_PRINTF("[VMDEMO] boot self-test: vm info\n");
    (void)arkrtos_arkvm_shell_cmd(2, i_argv);
    /* 先跑小的那个：lx_demo 一次性退出，跑完槽位立刻空出来。 */
    ARKRTOS_CONSOLE_PRINTF("[VMDEMO] boot self-test: vm run --linux /mnt/ram/lx_demo.arkvm\n");
    (void)arkrtos_arkvm_shell_cmd(4, l_argv);
    arkrtos_task_wait_internal(1000u);

#if (ARKRTOS_USE_CRYPTO == 1)
    {
        static char c_arg1[] = "run";
        static char c_enc[]  = "/mnt/ram/hello_arkvm.enc";
        static char c_bad[]  = "/mnt/ram/hello_arkvm.bad";
        static char *c_enc_argv[] = { s_arg0, c_arg1, c_enc };
        static char *c_bad_argv[] = { s_arg0, c_arg1, c_bad };

        /* 封装件必须与明文 hello 跑出同一行 guest 输出；篡改件必须被 tag
         * 拦在 execute 之前（只出现 verify failed，没有 guest 输出）。 */
        ARKRTOS_CONSOLE_PRINTF("[VMDEMO] crypto self-test: vm run /mnt/ram/hello_arkvm.enc\n");
        (void)arkrtos_arkvm_shell_cmd(3, c_enc_argv);
        arkrtos_task_wait_internal(1000u);

        ARKRTOS_CONSOLE_PRINTF("[VMDEMO] crypto self-test: vm run /mnt/ram/hello_arkvm.bad\n");
        (void)arkrtos_arkvm_shell_cmd(3, c_bad_argv);
        arkrtos_task_wait_internal(1000u);
    }
#endif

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
    uint32 sp = (uint32)(unsigned long)(&s_idle_stack[IDLE_STACK_WORDS]);

    sp &= ~0xFu;      /* LoongArch 栈 16 字节对齐（ABI 硬要求） */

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
        /* 与 ARM 三个例程同一入口；TCFG 由 start_timer_counts 重新编程成
         * 一段更长的周期，醒来按实际经过的时间补拍。 */
        (void)arkrtos_tickless_idle();
#else
        ARKRTOS_WFI();
#endif
    }
}

#if (ARKRTOS_USE_SWAP_ROLLBACK == 1)
/* ============================================================
 * A6：热切换失败自动回滚的编排（QEMU 算上板，不是真机）
 * @details 本演示不真换镜像（那要一对 App 槽），只跑编排本身：
 *           1) 给自己声明 100ms 心跳契约，按槽 0->槽 1 布防；
 *           2) 健康路径：照常报到，等三周期窗口过去 -> CONFIRMED；
 *           3) 失败路径：再次布防后停止报到，节拍里判出违约 -> FAILED；
 *           4) 调用 service()：停新槽、启旧槽（槽里没镜像 -> GAVE_UP）。
 *          读法：healthy 段应看到 state=2(confirmed)，failing 段应看到
 *          state=3(failed)，service 段在无真实镜像时落到 state=5(gave up)、
 *          last_rc<=0 —— 「宁可如实报没起来，也不假装回滚成功」。
 *          边界：service() 这里由内核任务直接调用以代替 SVC 挂点（内核任务
 *          不走 SVC）；那条挂点由 tools/swap_syntax_gate.py 与宿主用例保证
 *          被编进去、被跑到。
 * ============================================================ */
#include "arkrtos_swap_rollback.h"
#include "arkrtos_guard.h"

static uint32 s_rb_stack[TASK_STACK_WORDS];

static void task_rb_demo(void)
{
    int32 my = arkrtos_current_task_id;
    arkrtos_swap_rollback_status_t st;
    int32 rc;
    uint32 i;

    (void)arkrtos_guard_beat(my, 100u);

    rc = arkrtos_swap_rollback_arm(my, 0u, 1u);
    (void)arkrtos_swap_rollback_status(&st);
    ARKRTOS_CONSOLE_PRINTF("[swaprb] arm rc=%lu task=%lu window=%lu\n", (unsigned long)((uint32)rc), (unsigned long)((uint32)my), (unsigned long)(st.window_ticks));

    /* 健康路径：边报到边等窗口过去。100ms 周期下窗口约 600 拍(300ms)，
     * 报到 8 次、每次睡 50ms 就够。 */
    for(i = 0u; (i < 8u) && (st.state == ARKRTOS_ROLLBACK_ARMED); i++)
    {
        (void)arkrtos_guard_beat(my, 100u);
        arkrtos_task_wait_internal(50u);
        (void)arkrtos_swap_rollback_status(&st);
    }
    ARKRTOS_CONSOLE_PRINTF("[swaprb] healthy state=%lu reason=%lu\n", (unsigned long)(st.state), (unsigned long)(st.reason));

    /* 失败路径：重新布防后停止报到，让违约累积到被判 FAILED。 */
    rc = arkrtos_swap_rollback_arm(my, 0u, 1u);
    ARKRTOS_CONSOLE_PRINTF("[swaprb] rearm rc=%lu\n", (unsigned long)((uint32)rc));
    arkrtos_task_wait_internal(200u);
    (void)arkrtos_swap_rollback_status(&st);
    ARKRTOS_CONSOLE_PRINTF("[swaprb] failing state=%lu misses=%lu\n", (unsigned long)(st.state), (unsigned long)(st.misses_now));

    /* 执行回滚动作（代替 SVC 挂点）。槽里没有真实镜像，应落到 GAVE_UP。 */
    arkrtos_swap_rollback_service();
    (void)arkrtos_swap_rollback_status(&st);
    ARKRTOS_CONSOLE_PRINTF("[swaprb] service state=%lu last_rc=", (unsigned long)(st.state));
    if(st.last_rc < 0)
    {
        ARKRTOS_CONSOLE_PRINTF("-%lu", (unsigned long)((uint32)(0 - (int32)st.last_rc)));
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("%lu", (unsigned long)((uint32)st.last_rc));
    }
    ARKRTOS_CONSOLE_PRINTF("\n");

    for(;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}
#endif /* ARKRTOS_USE_SWAP_ROLLBACK */

int main(void)
{
    int32 id_a;
    int32 id_b;
    int32 id_fs;
    int32 id_shell;
#if ARK_EXAMPLE_PLV3_PROBE
    int32 id_u;
#endif

    arkrtos_port_board_init();

    arkrtos_cfg_load();

    /* 任务先注册、再开中断：irq_init() 一开 mstatus.MIE，节拍就可能来，
     * 那时任务表必须已经就位（顺序见 arkrtos_init.h 文件头 1~8 步）。 */
    id_a = arkrtos_task_register(task_a, s_stack_a, sizeof(s_stack_a), 10u, 0u);
    id_b = arkrtos_task_register(task_b, s_stack_b, sizeof(s_stack_b), 11u, 0u);
    /* 存储任务优先级低于 A/B：它是自检，不该抢占节拍/切换观测 */
    id_fs = arkrtos_task_register(task_fs, s_stack_fs, sizeof(s_stack_fs), 13u, 0u);
#if (ARKRTOS_USE_ARKVM == 1)
    /* 自检任务优先级最低：演示要等所有业务读数先出完。 */
    (void)arkrtos_task_register(task_vmdemo, s_stack_vmdemo,
                                sizeof(s_stack_vmdemo), 14u, 0u);
#endif
    #if (ARKRTOS_USE_FPU == 1)
    /* FPU 上下文自检（FCSR）：两个任务各占一种舍入模式，切换后必须各归各。
     * 优先级 17：低于存储/ELF 演示，不与它们的读数抢顺序。 */
    (void)arkrtos_task_register(task_fcsr_a, s_fcsr_stack_a,
                                sizeof(s_fcsr_stack_a), 17u, 0u);
    (void)arkrtos_task_register(task_fcsr_b, s_fcsr_stack_b,
                                sizeof(s_fcsr_stack_b), 17u, 0u);
    #endif

    #if (ARKRTOS_USE_LSX == 1)
    /* LSX 上下文自检（$vr0..$vr31）：两份不同图案交替装填，切换后各归各。
     * 图案必须先填好，再注册任务（任务一开跑就可能读）。优先级 17。 */
    lsx_fill_pattern(s_lsx_pat_a, 0xA5A50000u);
    lsx_fill_pattern(s_lsx_pat_b, 0x5A5A0000u);
    (void)arkrtos_task_register(task_lsx_a, s_lsx_stack_a,
                                sizeof(s_lsx_stack_a), 17u, 0u);
    (void)arkrtos_task_register(task_lsx_b, s_lsx_stack_b,
                                sizeof(s_lsx_stack_b), 17u, 0u);
    #endif

    #if (ARKRTOS_USE_LASX == 1)
    /* LASX 上下文自检（$xr0..$xr31）：两份不同图案交替装填，切换后各归各。
     * 图案必须先填好，再注册任务。优先级 17。 */
    lasx_fill_pattern(s_lasx_pat_a, 0xC3C30000u);
    lasx_fill_pattern(s_lasx_pat_b, 0x3C3C0000u);
    (void)arkrtos_task_register(task_lasx_a, s_lasx_stack_a,
                                sizeof(s_lasx_stack_a), 17u, 0u);
    (void)arkrtos_task_register(task_lasx_b, s_lasx_stack_b,
                                sizeof(s_lasx_stack_b), 17u, 0u);
    #endif

#if (ARKRTOS_USE_STACK_GUARD == 1)
    /* 栈底守卫演示任务：优先级最低，只在 A/B/存储/装载都跑过之后踩自己的栈底。 */
    (void)arkrtos_task_register(task_stack_guard_demo, s_stack_guard_demo,
                                sizeof(s_stack_guard_demo), 18u, 0u);
    #endif

    #if ARK_EXAMPLE_PLV3_PROBE
    /* PLV3 探针。栈在 App 页（.appprobe）里，代码也在那里 ——
     * 注册时内核只按地址造帧，所以这两点都由链接脚本保证。 */
    id_u = arkrtos_task_register(la_app_task, s_app_stack, sizeof(s_app_stack), 12u, 0u);
    if(id_u > 0)
    {
        /* 内核注册出来的任务默认 is_priv = 1，必须显式降级，
         * 否则 port 会按 PLV0 放它下去，探针就都在内核态跑（假绿）。 */
        arkrtos_task_table[id_u - 1].is_priv = 0u;
    }
    #endif

    #if (ARKRTOS_USE_SMP_SCHED == 1) && (ARKRTOS_USE_SMP_BALANCE != 1)
    /* 调度分核演示：一个纯计算任务 + 一个 CPU0 侧的观测任务。
     * worker 优先级 200 —— 它是个**后台**自检任务（只累加自己的循环计数，
     * 不调任何内核 API），唯一职责是把「能不能迁到次核 / 能不能要回来」
     * 变成可读的读数。它绝不能挡在别人前面：这个任务是纯忙等
     * （arkrtos_port_delay_us），一旦优先级高于别的任务，它就会在那一拍
     * 里把对方永久挤下 CPU。2026-12-07 `-smp 2` 实测就是这个后果：
     * Linux ABI 夹具按 POSIX 语义把自己降到 FIFO 80（内核优先级 20）后，
     * 被当时优先级 16 的 worker 饿死，fork 演示 3 s 超时、占着的空间
     * 让后续 clone 拿到 -11。降到最末档（仅高于 idle）后，任何真实任务
     * 都能随时抢在它前面，迁移读数照旧（空闲拍里它仍在推进）。
     * **均衡档下不编这段**：它和自动均衡演示抢同一个次核，两个演示同时
     * 在次核上挪任务，读数会互相污染。 */
    s_id_w = arkrtos_task_register(task_w, s_stack_w, sizeof(s_stack_w), 200u, 0u);
    (void)arkrtos_task_register(task_smp_chk, s_stack_chk, sizeof(s_stack_chk), 9u, 0u);
    #endif

    #if (ARKRTOS_USE_SMP_SCHED == 1) && (ARKRTOS_USE_SMP_BALANCE != 1) && \
        (ARKRTOS_USE_PAGING == 1) && (ARKRTOS_USE_PRIV == 1) && \
        (ARKRTOS_USE_PAGING_DEMAND != 1)
    /* R3：PLV3 用户任务 + CPU0 侧观测者。用户任务的栈与代码都在
     * .appprobe（0x02000000），所以它在次核上能否跑起来直接取决于
     * 「次核有没有装上这张窗口」——这正是本演示要量的东西。
     * 这个任务是 PLV0：判据是「它的栈/信箱在不在窗口 VA 里」，不是特权级
     * （页级窗口下窗口 VA 的物理落点由空间决定，paddr 取不到 .appprobe）。
     * **优先级必须高于调度分核演示 worker 的 16**：worker 是纯计算、永不主动
     * 让出，次核 `sms_pick_next()` 对 `next == cur` 走 `stay` 不抢占（不按优先级
     * 抢），所以 ≤16 的这个任务会永远排不到次核，观测者的 ack 预算先耗尽 ⇒
     * `[shva] result=FAIL(shared va)`。15 保证次核下一拍就会切过来。 */
    /* 注册必须在 **space 0 的窗口装着** 的时候做：任务注册会把栈底保护字与
     * 初始帧直接写到那两段地址上，窗口装的是别的空间，这两写就落进了别人的
     * 物理页（实测症状：次核恢复出来的 ERA/PRMD 是池里的零，ertn 跳到 0）。
     * 装完把引导核原来的视图恢复回去，不把它的记账改掉。 */
    s_id_shva = -1;
    {
        uint32 prev_space = arkrtos_paging_space_current();
        int32  arc = arkrtos_paging_space_activate(0u);

        if(arc == 0)
        {
            s_id_shva = arkrtos_task_register(task_shva,
                                              (uint32 *)(unsigned long)SHVA_STACK_VA,
                                              SHVA_STACK_LEN, 15u, 0u);
        }
        if(s_id_shva > 0)
        {
            arkrtos_task_t *p_shva = &arkrtos_task_table[s_id_shva - 1];

            #if (ARKRTOS_USE_STACK_GUARD == 1)
            /* 栈守卫对「窗口里的栈」不成立：检查读的是同一个 VA，窗口漂到
             * 别的空间时读到的就是别人的页（假溢出，还会把任务摘掉）。
             * 这类任务的栈底字没法由内核安全复核，显式关掉而不是留个假绿。 */
            p_shva->stack_guard_armed = 0u;
            #endif
            (void)arkrtos_paging_bind_task(p_shva, 0u);
        }
        (void)arkrtos_paging_space_activate(prev_space);
    }
    (void)arkrtos_task_register(task_shva_chk, s_stack_shva_chk,
                                sizeof(s_stack_shva_chk), 2u, 0u);
    #endif
    #if (ARKRTOS_USE_SMP_BALANCE == 1)
    /* 自动均衡演示：两个纯计算任务登记进候选表，之后不再由人迁移。 */
    s_id_b1 = arkrtos_task_register(task_b1, s_stack_b1, sizeof(s_stack_b1), 3u, 0u);
    s_id_b2 = arkrtos_task_register(task_b2, s_stack_b2, sizeof(s_stack_b2), 3u, 0u);
    (void)arkrtos_task_register(task_bal_chk, s_stack_bal, sizeof(s_stack_bal), 2u, 0u);
    if(s_id_b1 > 0)
    {
        int32 arc = arkrtos_smp_sched_auto_add(s_id_b1);

        ARKRTOS_CONSOLE_PRINTF("[bal] id1=%lu id2=%lu\n[bal] add b1 rc=%lu\n", (unsigned long)((uint32)s_id_b1), (unsigned long)((uint32)s_id_b2), (unsigned long)((uint32)arc));
    }
    if(s_id_b2 > 0)
    {
        int32 arc = arkrtos_smp_sched_auto_add(s_id_b2);

        ARKRTOS_CONSOLE_PRINTF("[bal] add b2 rc=%lu n=%lu\n", (unsigned long)((uint32)arc), (unsigned long)(arkrtos_smp_sched_auto_count()));
    }
    #endif

    #if (ARKRTOS_USE_ELF == 1)
    /* ELF 装载演示：优先级 14（比存储任务 13 低），等 ramfs 挂上再写文件。 */
    (void)arkrtos_elf_demo_register();
    #endif

    #if (ARKRTOS_USE_MODLOAD == 1)
    /* 模块装载演示：优先级 15，排在 ELF 演示之后，输出顺序读得通。 */
    (void)arkrtos_mod_demo_register();
    #endif

    arkrtos_port_irq_init();

#if ((ARKRTOS_USE_PAGING_SHM == 1) && (ARKRTOS_USE_PAGING_DEMAND == 1))
    /* SysV shm 第一步：同 PA 跨 space 映射原语自检（[SX]）。放在分页已
     * 打开、调度器还没起来的位置：窗口访问全部在临界区里同步做完。 */
    arkrtos_sysv_shm_prim_self_test();
#endif

    arkrtos_kernel_module_init();

#if (ARKRTOS_USE_CPP == 1)
    /* 位置有讲究：放在内核模块初始化之后（临界区、日志都已经能用），
     * 又在 shell 起来之前（读数按启动顺序读得通）。全局构造器不在这里跑 ——
     * 它在 start.S 遍历 .init_array 时就跑完了，本函数只读它的结果。 */
    (void)arkrtos_cpp_demo_run();
#endif

#if (ARKRTOS_USE_FDT == 1)
    /* 设备树：MMU 档按正常项目的做法，镜像里带一块标准 .dtb，启动时解析。
     * 解不出来就打印真实错误码并继续（不拿 C 平表凑一棵"看起来对"的树）——
     * 把"dtb 坏了"变成"设备悄悄少了一个"是更坏的失败方式。 */
    {
        uint32 dtb_len = 0u;
        const void *dtb = arkrtos_board_dtb(&dtb_len);
        int32 rc = arkrtos_fdt_init(dtb, dtb_len);

        ARKRTOS_CONSOLE_PRINTF("[fdt] blob=%lu rc=", (unsigned long)(dtb_len));
        if(rc < 0)
        {
            ARKRTOS_CONSOLE_PRINTF("-%lu", (unsigned long)((uint32)(0 - rc)));
        }
        else
        {
            ARKRTOS_CONSOLE_PRINTF("%lu", (unsigned long)((uint32)rc));
        }
        if(rc == ARKRTOS_FDT_OK)
        {
            const char *model = arkrtos_fdt_model();

            ARKRTOS_CONSOLE_PRINTF(" model=%s nodes=%lu", (model != 0) ? model : "(none)", (unsigned long)(arkrtos_fdt_node_count()));
        }
        else
        {
            ARKRTOS_CONSOLE_PRINTF(" (blob refused, tree NOT parsed)");
        }
        ARKRTOS_CONSOLE_PRINTF("\n");
    }
#endif

#if (ARKRTOS_USE_FDT_CONSOLE == 1)
    /* 消费 /chosen/stdout-path：树说控制台是哪个设备，这里核对它是否就是
     * 镜像按板级常量起来的这一个。一致才叫绑上；不一致保留板级默认并打出
     * 原因码——树与板级矛盾是配置错误，不能悄悄挑一个继续。 */
    {
        arkrtos_console_expect_t exp;
        arkrtos_console_bind_t   bind;
        int32 crc;

        exp.compatible = "ns16550a";
        exp.reg_base = ARKRTOS_QEMU_UART_BASE;
        exp.clock_hz = ARKRTOS_QEMU_UART_CLK;
        crc = arkrtos_console_from_fdt(&exp, &bind);
        ARKRTOS_CONSOLE_PRINTF("[fdt] console path=%s baud=%lu clk=%lu reason=%s match=%lu\n", (bind.path[0] != 0) ? bind.path : "(none)", (unsigned long)(bind.baud), (unsigned long)(bind.clock_hz), arkrtos_console_reason(crc), (unsigned long)((crc == ARKRTOS_CONSOLE_OK) ? 1u : 0u));
    }
#endif

#if (ARKRTOS_USE_FDT_RES == 1)
    /* 把树当驱动配置源：内核按 ARKRTOS_PORT_RDTIME_HZ 算节拍，树里的
     * /cpus/timebase-frequency 必须与它一致，否则时间口径有两套，症状是
     * 时间走得快/慢而看起来像调度器坏了。本板定时器 TCFG 是 CPU 内部 CSR，
     * 树里没有对应内存窗口节点，因此 timer_compat=0（不核对定时器节点）；
     * 这不是"漏了一项"，而是该硬件本来就没有可描述的 reg。
     * 只读：不改定时器、不改节拍。 */
    {
        arkrtos_fdt_res_expect_t rexp;
        arkrtos_fdt_res_t        res;
        int32 rrc;

        rexp.expect_timebase = ARKRTOS_PORT_RDTIME_HZ;
        rexp.timer_compat = 0;
        rexp.expect_timer_reg = 0u;
        rexp.expect_timer_hz = 0u;
        rrc = arkrtos_fdt_res_check(&rexp, &res);
        ARKRTOS_CONSOLE_PRINTF("[fdt] res timebase=%lu expect=%lu timer=%s rc=%s\n", (unsigned long)(res.timebase), (unsigned long)(ARKRTOS_PORT_RDTIME_HZ), (res.has_timer != 0) ? res.timer_node : "(none described)", arkrtos_fdt_res_reason(rrc));
    }
#endif

#if (ARKRTOS_USE_SMP == 1)
    /* 次核是在 kernel_module_init() 里拉起来的，这里等它上线并发 IPI 验证。
     * 放在任何任务注册/启动之前：失败就在串口上一行看清，不埋在后续输出里。 */
    arkrtos_smp_self_test();
    arkrtos_smp_ping_self_test();   /* R1：主核 IPI 入口 + 次核回执 */
#if ((ARKRTOS_USE_PAGING == 1) && (ARKRTOS_USE_PRIV == 1))
    arkrtos_smp_paging_self_test(); /* R2：次核按快照重放静态映射并打开分页 */
#endif
#endif

#if (ARKRTOS_USE_SMP_SCHED == 1) && (ARKRTOS_USE_SMP_BALANCE != 1)
    /* 把 worker 迁到 1 号核。此刻 worker 还是 READY（调度尚未启动），
     * 是迁移 API 唯一接受的形态；迁完之后 CPU0 的就绪链里没有它。
     * 均衡档下这段与自动均衡演示互斥（同一个次核）。 */
    if(s_id_w > 0)
    {
        int32 rc = arkrtos_smp_sched_task_to(s_id_w, 1u);

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
        /* 对称档：s_id_w 是内核（特权）任务，按 R5 的亲和性规则被钉在 CPU0——
         * 掩码里带次核位必须被拒（-EINVAL 语义）。所以这里的 -1 是**预期内
         * 的拒绝**，不是迁移失败；把它标成 PASS/FAIL 让门禁能直接断言，
         * 避免读数被误读成「次核迁移坏了」。真正的「用户任务能上次核」证据
         * 由后面 [sym] cpu1 user_in>=1 提供，那条走的是非特权任务。 */
        ARKRTOS_CONSOLE_PRINTF("[sched] to cpu1 rc=%lu priv-pinned=%s (expected refusal)\n",
                               (unsigned long)((uint32)rc), (rc == -1) ? "PASS" : "FAIL");
#else
        ARKRTOS_CONSOLE_PRINTF("[sched] to cpu1 rc=%lu\n", (unsigned long)((uint32)rc));
#endif
    }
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
#if (ARKRTOS_USE_SWAP_ROLLBACK == 1)
    /* 热切换回滚编排演示（低优先级，只在开了开关时编）。 */
    (void)arkrtos_task_register(task_rb_demo, s_rb_stack,
                                sizeof(s_rb_stack), 19u, 0u);
#endif

    /* 块设备驱动在这里先注册（只登记描述符，不碰介质）；真正 init 交给
     * task_fs —— 让"注册"和"起来"两件事各有一次可读的打印。 */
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
     * SHELL_TASK_*（14 / 3 KB / 2 ms）。它打开的 ttyS0 由板级
     * arkrtos_dev_board_init() 在 kernel_module_init() 里注册，
     * 所以这一步必须在 kernel_module_init() 之后。 */
    id_shell = arkrtos_shell_init();

    ARKRTOS_CONSOLE_PRINTF("[boot] sem=%lu taskA=%lu taskB=%lu taskFS=%lu blk=%lu fs=%lu vfs=%lu shell=%lu log=%lu", (unsigned long)((uint32)s_sem), (unsigned long)((uint32)id_a), (unsigned long)((uint32)id_b), (unsigned long)((uint32)id_fs), (unsigned long)((uint32)ARKRTOS_USE_BLK), (unsigned long)((uint32)ARKRTOS_USE_FS), (unsigned long)((uint32)ARKRTOS_USE_VFS), (unsigned long)((uint32)id_shell), (unsigned long)((uint32)ARKRTOS_USE_LOG));
    #if ARK_EXAMPLE_PLV3_PROBE
    ARKRTOS_CONSOLE_PRINTF(" taskU=%lu", (unsigned long)((uint32)id_u));
    #endif
    #if (ARKRTOS_USE_PRIV == 1)
    ARKRTOS_CONSOLE_PRINTF(" app_base=0x%08lx elf=%lu", (unsigned long)(ARKRTOS_QEMU_APP_BASE), (unsigned long)((uint32)ARKRTOS_USE_ELF));
    #endif
    #if (ARKRTOS_USE_CRASH_LOG == 1)
    ARKRTOS_CONSOLE_PRINTF(" crasharea=0x%08lx boots=%lu", (unsigned long)(arkrtos_crash_area_base()), (unsigned long)(arkrtos_crash_boots()));
    #endif
    ARKRTOS_CONSOLE_PRINTF(" utest=%lu tick_period_us=%lu\n", (unsigned long)((uint32)ARKRTOS_USE_UTEST), (unsigned long)(ARKRTOS_TICK_PERIOD_US));

    #if ARK_EXAMPLE_PLV3_PROBE
    if(id_u < 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[boot] PLV3 probe task register FAILED, halted\n");
        for(;;)
        {
            ARKRTOS_WFI();
        }
    }
    #endif
    #if ((ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_ELF == 1))
    ARKRTOS_CONSOLE_PRINTF("[PRIV] PLV3 probe task skipped: ARKRTOS_USE_ELF owns "
                           "the app window\n");
    #endif

    if((id_a < 0) || (id_b < 0) || (id_fs < 0) || (id_shell < 0))
    {
        ARKRTOS_CONSOLE_PRINTF("[boot] task register FAILED, halted\n");
        for(;;)
        {
            ARKRTOS_WFI();
        }
    }

    #if (ARKRTOS_USE_PRIV == 1)
    /* 两条正对照，都在 PLV0 侧做，作用是让「App 被拒」这件事有参照：
     *  a) 内核读 0x00300000（同一页，App 读它必须 PPI）—— 读得到说明
     *     映射在、是特权级拒绝而不是「没映射」；
     *  b) 读 App 页里的装载魔数 —— 等于定值说明 .appprobe 被 QEMU 按
     *     p_paddr 装进了 0x02000000，App 的代码真的在那里。 */
    ARKRTOS_CONSOLE_PRINTF("[boot] paging on: kernel read 0x00300000=0x%08lx app_magic=0x%08lx", (unsigned long)(*(volatile uint32 *)(unsigned long)0x00300000u), (unsigned long)((uint32)la_app_magic));
    ARKRTOS_CONSOLE_PRINTF("%s", (((uint32)la_app_magic) == 0x4C413634u) ? " (probe image loaded)\n"
                                                                          : " -> APP IMAGE NOT LOADED\n");
    #endif

#if (ARKRTOS_USE_LWIP == 1)
    /* lwIP 服务任务（优先级 9）：第一轮 tcpip_init() 把协议栈与 tcpip 线程
     * 起起来，随后接上真实网卡。为什么放在这里而不是 main() 里直接调
     * tcpip_init()：那会阻塞在一个信号量上等 tcpip 线程，而 main() 跑在
     * 调度器启动之前，等不到任何任务。 */
    {
        int32 id_lwip = arkrtos_lwip_start();

        ARKRTOS_CONSOLE_PRINTF("[boot] lwip task=%lu\n", (unsigned long)((uint32)id_lwip));
    }
#endif

#if defined(ARKRTOS_NET_DEMO) && (ARKRTOS_NET_DEMO == 1)
    /* 以太网演示任务：优先级 13，250 ms 一轮。它不做收包（收包由 lwIP 接入层
     * 自己那个 1 ms 轮询任务搬），只负责按时发请求并把回包读数打出来。 */
    {
        int32 id_net = arkrtos_net_demo_register();

        ARKRTOS_CONSOLE_PRINTF("[boot] net task=%lu\n", (unsigned long)((uint32)id_net));
    }
#endif

#if defined(ARKRTOS_ARKTCP_DEMO) && (ARKRTOS_ARKTCP_DEMO == 1)
    /* ark_tcp 演示任务：优先级 13、1 ms 一拍。它在自己的循环里既泵帧又发
     * ping（ark_tcp 单上下文），见 arktcp_demo.c 顶部那条约束。 */
    {
        int32 id_arktcp = arkrtos_arktcp_demo_register();

        ARKRTOS_CONSOLE_PRINTF("[boot] arktcp task=%lu\n", (unsigned long)((uint32)id_arktcp));
    }
#endif

#if defined(ARKRTOS_BUS_LINE_DEMO) && (ARKRTOS_BUS_LINE_DEMO == 1)
    /* 软总线物理线演示任务：优先级 13（低于 A/B/存储/自检，高于 shell 的 14），
     * 5 ms 一轮 poll + 抽 UART —— 这条线是轮询的，不能占着 CPU 不让别人跑。 */
    {
        int32 id_line = arkrtos_task_register(task_bus_line, s_stack_line,
                                             sizeof(s_stack_line), 13u, 0u);

        ARKRTOS_CONSOLE_PRINTF("[boot] busline task=%lu\n", (unsigned long)((uint32)id_line));
    }
#endif

    arkrtos_start_idle();

    return 0;
}

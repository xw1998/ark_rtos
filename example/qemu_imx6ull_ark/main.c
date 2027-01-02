/**
* @file main.c
* @brief Ark RTOS 在 QEMU `mcimx6ul-evk`（Cortex-A7）上的内核 bring-up 示例
* @details 被测链路三条，每一条都给出可对账的读数：
*
*          1) **节拍**：ARMv7 通用定时器 CNTP 每 500 us 进一次 IRQ
*             （62.5 MHz / 500 us = 31250 个计数）。任务 A 每 500 ms 打印一次
*             tick 与 ms，`d_tick` 必须稳定为 1000、`d_ms` 稳定为 500；
*          2) **任务切换**：A / B / idle 三方轮转。A-profile 没有 PendSV，
*             切换走「就地构造 64 字节帧 + rfeia」这条路（见
*             arkrtos_context.S 的 arkrtos_port_switch_task_inline）。B 只在
*             A post 之后才打印，所以 B 的每一行都是「一次真实切换」；
*          3) **SVC 通路**：A 每轮调一次 arkrtos_get_time_ms()，它走 SVC 指令
*             进内核、读节拍、再返回。这是对 SVC 帧解析（A32 立即数低 8 位）
*             唯一的端到端验证，读数与紧邻的本地换算对不上就打 SVC_MISMATCH。
*
*          本档 MPU（A-profile 本来没有）/ MMU 按任务分页 / 特权分离 / 文件
*          系统 / Shell 全关（见板级配置），所以这里没有它们的用例 —— 不是
*          "跑过了"，是"这一档不测"。
*
* @note 启动顺序严格照 arkrtos_init.h 文件头的八步：
*       board_init → cfg_load → 注册任务 → irq_init → kernel_module_init
*       → start_idle（内部再起节拍并开门闩）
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
#include "arkrtos_log.h"       /* 整行持锁：控制台是多写者共享的 */
#include "arkrtos_mpu.h"        /* 分页后端抽象层：space/帧池读数（PAGING 自证探针用） */
#include "arkrtos_a7_platform.h" /* arkrtos_port_svc_user_count() 的声明 */
#include "arkrtos_ushell.h"     /* arkrtos_shell_print()：用户任务的控制台通道 */
#if (ARKRTOS_USE_IRQ == 1)
#include "arkrtos_irq.h"        /* 内核中断核心：控制器表 + 线号账本（[IRQ] 自证段用） */
#endif
#if (ARKRTOS_USE_LINUX_ABI == 1)
#include "arkrtos_vfs.h"        /* LX 演示：ramfs 落盘 + 按路径装载 */
#include "arkrtos_elf.h"
#include "linux_hello_arm_blob.h" /* 夹具由 Makefile 在构建时生成（LX=1 才有） */
#include "linux_signal_arm_blob.h" /* 第二份夹具：信号端到端 */
#include "linux_compat_arm_blob.h" /* 第三份夹具（T149）：Linux ARM EABI 兼容面 */
#endif
#if (ARKRTOS_USE_LINUX_DRV == 1)
#include "arkrtos_ldrv.h"       /* Linux 驱动源码级移植层：总线/账本入口 */
#include <linux/gpio.h>         /* 编号 API：gpio_request / direction_xxx / get / set */
#include <linux/gpio/consumer.h> /* 描述符 API：gpiod_get / get_value / set_value */
#include <linux/gpio/driver.h>   /* 控制器登记：gpiochip_add_data（hog 演示要造假控制器） */
#include <linux/device.h>        /* struct device：属性挂在 dev.of_node 上 */
#include <linux/of.h>            /* 静态 device_node / ldrv_property */
#include <linux/regmap.h>        /* 寄存器映射：regmap_read / write / update_bits */
#include <linux/pinctrl/consumer.h> /* pinctrl 状态：pinctrl_get / select_state */
#include <linux/dma-mapping.h>      /* DMA 映射：派发给板级 ops */
#include <linux/interrupt.h>       /* request_irq / request_threaded_irq：共享线与下半部演示 */
#include <linux/clk.h>             /* 时钟：句柄/深度在本层，速率与门控交板级 ops */
#include <linux/sysfs.h>           /* 属性表：登记/分组前缀/mode 判权/emit 截断（不做 VFS） */
#include <linux/debugfs.h>       /* 调试值表：u8..u64/x8..x64/bool 按名读写（不做 file_operations） */
#include <linux/dmaengine.h>     /* 传输引擎：描述符/cookie/提交队列/完成回调/terminate（引擎在板级） */
#include <linux/i2c.h>          /* I2C 总线：适配器/客户端/驱动/传输/SMBus 助手 */
#include <linux/iommu.h>
#include <linux/spi.h>          /* SPI 总线：控制器/设备/驱动/消息泵（寄存器时序在板级） */         /* IOMMU：域/设备绑定/映射账本（页表与 TLB 在板级） */

/* 板级私有读数 API（`drvgpio_mxc.c` / `drvgpiokey.c` 导出）。声明就近放在
 * 调用方 —— 与 imx_ecspi_stat 同做法：它们是**板级事实**（这颗 SoC 的寄存器
 * 与这颗板上的键），不进内核头，也不进 shim。 */
int mxc_gpio_irq_stat(unsigned int bank, uint32 *icr1, uint32 *icr2,
                      uint32 *imr, uint32 *isr, int32 *virq_base);
int imx_gpio_key_stat(uint32 *count, int *irq, uint32 *gpio, uint32 *need_rearm);
int imx_gpio_key_rearm(void);
#if (ARKRTOS_USE_LDRVFS == 1)
#include "arkrtos_vfs.h"         /* LDRVFS 演示：按路径读 /sys（属性与调试值） */
#endif
#endif

/* A-profile 的软件帧是 64 字节整帧（16 字），一个任务 2 KB 与其它 QEMU 目标
 * 同档，避免"换个目标就换一套余量"的口径漂移。 */
#define TASK_STACK_WORDS     512u
/* LX 演示任务要穿过 VFS 读路径与 ELF 装载器两层调用，比纯打印任务深，
 * 给 6 KB（1.5K words）。 */
#define LX_STACK_WORDS       1536u
#define IDLE_STACK_WORDS     512u

static uint32 s_stack_a[TASK_STACK_WORDS];
static uint32 s_stack_b[TASK_STACK_WORDS];
#if (ARKRTOS_USE_PRIV == 1)
static uint32 s_stack_u[TASK_STACK_WORDS];
/* 用户态计数由 port 层统计：trap 帧里的 CPSR 模式位 == 0x10 就加一。
 * 内核不认识帧布局，这个读数只能从 port 取（见 arkrtos_port.c）。 */
#endif
#if (ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_A7_USER_FAULT == 1)
static uint32 s_stack_f[TASK_STACK_WORDS];
#endif
#if (ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_A7_FPU == 1)
/* 浮点现场保存的两个夹具任务：都是**特权**任务（不占用户页、不掺进用户态
 * 判据），只用来压「任务切换时 s0-s31 是否原样交接」。 */
static uint32 s_stack_v[TASK_STACK_WORDS];
static uint32 s_stack_w[TASK_STACK_WORDS];
#endif
#if (ARKRTOS_USE_LINUX_ABI == 1)
static uint32 s_stack_lx[LX_STACK_WORDS];
#endif
static uint32 s_idle_stack[IDLE_STACK_WORDS];

#if (ARKRTOS_USE_PRIV == 1)
/* ============================================================
 * 用户页（每任务一页 4 KB，放 .userram = SLOT_RAM 池头部，见 link.ld.in）
 * @details 打开按任务页表（ARKRTOS_USE_MMU_PER_TASK）后，用户任务在 User 态
 *          能碰到的内存只有两处：只读镜像区（取指 + 常量）与**它自己这一页**。
 *          所以用户任务的一切可写数据 —— 用户栈、行缓冲、轮次计数 —— 都必须
 *          落在这一页里；内核 .bss 里的任何变量（哪怕只是读）都会 DABT。
 *
 *          页内布局（4 KB 整页，低 2 KB 静态区 + 高 2 KB 用户栈）：
 *            0x000..0x09F  char line[160]   行缓冲（整行一次 SVC 送出）
 *            0x0A0..0x0A3  u32 round        用户侧自增轮次（内核也读它做对账）
 *            0x0A4..0x0A7  u32 pass         task_f 的趟号（1 = 读内核标记踩雷，
 *                                           2 = udf，3 = 活着）
 *            0x0A8..0x0AB  u32 kmark        内核 .data 里那个标记的地址
 *            0x800..0xFFF  用户栈（向下生长，栈顶 = 页尾）
 *
 *          为什么用户栈不能和内核帧共用生长区（旧做法）：共用时用户能改写自己
 *          trap 帧里保存的 CPSR，一条 `msr spsr_cxsf` 就回到 SVC 特权 —— 那是
 *          提权通道，不是风格问题。现在帧留在内核栈（PL1 独占）上，用户栈在
 *          这一页（PL0 可读写），两者物理上分开。
 *
 *          NOLOAD + 显式清零：段不占镜像体积，初值由 main() 在起调度前清零。
 * ============================================================ */
#define USER_PAGE_BYTES     4096u
#define USER_LINE_BYTES     160u
#define USER_STACK_BYTES    2048u

typedef struct
{
    char           line[USER_LINE_BYTES];
    volatile uint32 round;
    volatile uint32 pass;
    volatile uint32 kmark;
    uint8          pad[(USER_PAGE_BYTES - USER_STACK_BYTES) - (USER_LINE_BYTES + 12u)];
    uint32         stack[USER_STACK_BYTES / 4u];
} ark_user_page_t;

/* 尺寸契约：整页 4 KB，用户栈顶 = 页尾。写歪了在编译期就报，不留到运行期。 */
typedef char ark_user_page_size_check[
    ((sizeof(ark_user_page_t) == USER_PAGE_BYTES) &&
     ((__builtin_offsetof(ark_user_page_t, stack) + USER_STACK_BYTES) == USER_PAGE_BYTES))
    ? 1 : -1];

static ark_user_page_t s_upage_u __attribute__((section(".userram"), aligned(USER_PAGE_BYTES)));
#if (ARKRTOS_USE_A7_USER_FAULT == 1)
static ark_user_page_t s_upage_f __attribute__((section(".userram"), aligned(USER_PAGE_BYTES)));

/* 只读页：与可写页同池，但每任务页表把它映射成 PL0 只读 / PL1 可写。
 * task_f 先读它拿到 magic（读得到 = 映射对），再写它（写就 DABT，fsr=权限
 * 中止、far = 这一页）—— 同一地址空间里同时给出两种权限，这是多段权限的
 * 第一档。内容由内核（PL1）在启动时写入，用户态只能读。 */
#define RO_PAGE_MAGIC   0x5A5A0002u
static uint32 s_ro_page[USER_PAGE_BYTES / 4u]
    __attribute__((section(".userram"), aligned(USER_PAGE_BYTES)));
#endif

/* 内核 .data 里的标记：task_f 第一趟从用户态读它的地址，期望**权限中止**。
 * 非零初值 ⇒ 落在 .data（KERNEL_RAM），不是 .bss 也不是只读区；门禁核对
 * 「DABT 的 far 等于横幅里这个地址」。 */
static volatile uint32 s_kernel_marker = 0x5A5A0001u;

/* ---- 用户侧（非特权）小工具：只碰本页内存，不碰内核 .bss、不碰 MMIO ---- */
static char *u_puts(char *p, const char *s)
{
    while(*s != '\0')
    {
        *p++ = *s++;
    }
    return p;
}

static char *u_putu(char *p, uint32 v)
{
    char b[11];
    int n = 0;

    if(v == 0u)
    {
        *p++ = '0';
        return p;
    }
    while((v != 0u) && (n < 10))
    {
        b[n++] = (char)('0' + (char)(v % 10u));
        v /= 10u;
    }
    while(n != 0)
    {
        *p++ = b[--n];
    }
    return p;
}

/**
* @brief 把行缓冲整行送出去（一次 SVC 0x1A）
* @details 缓冲区在这一页里（RAM 窗口），内核的 user_ro_ok 才认；内核把长度
*          夹在 128 字节以内，所以行缓冲只写短行。用户任务**不能**调
*          arkrtos_board_puts：UART 是 MMIO，按任务页表下它落在 PL1 独占段，
*          从 User 写它会数据中止。
*/
static void u_flush(ark_user_page_t *pg)
{
    pg->line[USER_LINE_BYTES - 1u] = '\0';
    (void)arkrtos_shell_print(pg->line);
}

/* 页内清零：段是 NOLOAD，不能指望镜像里的初值（真机上电 RAM 内容不确定）。 */
static void user_page_reset(ark_user_page_t *pg)
{
    uint32 i;

    for(i = 0u; i < (uint32)(sizeof(ark_user_page_t) / 4u); i++)
    {
        ((uint32 *)(void *)pg)[i] = 0u;
    }
}

/**
* @brief 内核侧的控制台输出（shell 打印桩的强符号，见 kernel_stubs.c 的弱桩）
* @details 本档没有 shell 任务，`arkrtos_shell_print_n()` 在这里直接写板级
*          控制台：用户任务的 SVC 0x1A print 就是落到这里。返回已写字节数
*          （>= 0 表示成功），与内核 svc_shell 的约定一致。
*/
int32 arkrtos_shell_print_n(const char *msg, uint32 len)
{
    uint32 i;

    if((msg == 0) || (len == 0u))
    {
        return -1;
    }
    for(i = 0u; i < len; i++)
    {
        ARKRTOS_CONSOLE_PRINTF("%c", msg[i]);
    }
    return (int32)len;
}
#endif /* ARKRTOS_USE_PRIV == 1 */

static int32 s_sem = -1;

/* 让读数本身可被观察，而不是"看起来在跑" */
static volatile uint32 s_a_rounds = 0u;
static volatile uint32 s_b_rounds = 0u;

#if (ARKRTOS_USE_PRIV == 1)
/* 用户任务号：main() 注册成功后写入。任务体自己**不**读它们 —— 按任务页表
 * 打开后用户任务读不到内核 .bss，读数统一由特权任务 task_a 在 `[K]` 行给出；
 * 这里留给 task_a 索引「本任务 SVC 分桶」与异常栈水位线。
 * 任务只可能在 start_idle 之后被切上 CPU，而注册在此之前，无可见性竞争。 */
static volatile int32 s_u_tid = -1;
#if (ARKRTOS_USE_A7_USER_FAULT == 1)
static volatile int32 s_f_tid = -1;
#endif
#endif /* ARKRTOS_USE_PRIV == 1 */

/**
* @brief 任务 A：周期性打印节拍与毫秒时间，并释放一次信号量
*/
static void task_a(void)
{
    uint32 tick_prev = 0u;
    uint32 ms_prev   = 0u;
    uint32 round     = 0u;

    for(;;)
    {
        uint32 tick = arkrtos_kernel_get_tick();
        uint32 ms   = (tick * ARKRTOS_TICK_PERIOD_US) / 1000u;

        /* SVC 通路自检：两侧紧贴同一时刻取值，容差只需要 ±1 ms（中间若
         * 隔着一整行打印，串口上一轮就是 2~3 ms，会打出假失配）。两次读数
         * 都在取锁之前：整行锁只包打印，不横跨一次 SVC。 */
        uint32 ms_now = (arkrtos_kernel_get_tick() * ARKRTOS_TICK_PERIOD_US) / 1000u;
        uint32 ms_svc = arkrtos_get_time_ms();
        const char *p_svc = (ms_svc + 1u < ms_now || ms_now + 1u < ms_svc)
                            ? " SVC_MISMATCH" : " svc_ok";

        ARKRTOS_CONSOLE_PRINTF("[A] round=%lu tick=%lu d_tick=%lu ms=%lu d_ms=%lu ms_svc=%lu%s\n", (unsigned long)(round), (unsigned long)(tick), (unsigned long)(tick - tick_prev), (unsigned long)(ms), (unsigned long)(ms - ms_prev), (unsigned long)(ms_svc), p_svc);

        tick_prev = tick;
        ms_prev   = ms;
        round++;
        s_a_rounds++;

#if (ARKRTOS_USE_PRIV == 1)
        /* 内核侧观测行 `[K]`：用户任务自己读不到内核 .bss（按任务页表打开后
         * 就是 DABT），所以「用户任务做了几次 SVC、异常栈用了多少、页面里的
         * 轮次走到哪」必须由特权任务代读。这一行是本档所有用户态读数的唯一
         * 事实来源，门禁 tools/qemu_a7_kernel_gate.py 逐列判红。
         *
         * 列序固定（门禁按列名取值，不按位置）：
         *   svc_user 全局用户态 SVC 计数，svc_u 本用户任务分桶；
         *   tstk_u   本用户任务异常栈历史最深字节（0 < x < 4096）；
         *   faults   用户故障回收次数；u_round 页面里的轮次计数。
         */
        ARKRTOS_CONSOLE_PRINTF("[K] svc_user=%lu svc_u=%lu tstk_u=%lu", (unsigned long)(arkrtos_port_svc_user_count()), (unsigned long)(arkrtos_port_svc_user_count_task(s_u_tid)), (unsigned long)(arkrtos_port_trap_stack_watermark(s_u_tid)));
#if (ARKRTOS_USE_A7_USER_FAULT == 1)
        ARKRTOS_CONSOLE_PRINTF(" svc_f=%lu tstk_f=%lu faults=%lu f_pass=%lu", (unsigned long)(arkrtos_port_svc_user_count_task(s_f_tid)), (unsigned long)(arkrtos_port_trap_stack_watermark(s_f_tid)), (unsigned long)(arkrtos_port_user_fault_count()), (unsigned long)(s_upage_f.pass));
#endif
        ARKRTOS_CONSOLE_PRINTF(" u_round=%lu\n", (unsigned long)(s_upage_u.round));
#endif /* ARKRTOS_USE_PRIV == 1 */

        (void)arkrtos_sem_post_internal(s_sem);

        /* 阻塞 500 ms：挂进延时链，由节拍唤醒 */
        arkrtos_task_wait_internal(500u);
    }
}

/**
* @brief 任务 B：等信号量，拿到就打印一次
* @details B 的 round 落后 A 一拍是正常的（A 先 post 再 sleep）。
*/
static void task_b(void)
{
    uint32 round = 0u;

    for(;;)
    {
        if(arkrtos_sem_wait_internal(s_sem, -1) == 0)
        {
            round++;
            s_b_rounds++;


            ARKRTOS_CONSOLE_PRINTF("[B] woke, round=%lu tick=%lu\n", (unsigned long)(round), (unsigned long)(arkrtos_kernel_get_tick()));
        }
    }
}

#if (ARKRTOS_USE_PRIV == 1)

/**
* @brief 任务 U：User(0x10) 模式下的任务，每轮在自己那一页里拼一行再 SVC 送出
* @details 它是这一档唯一跑在非特权态的上下文，用来把四条链路一起压住：
*          1) 首入：port 改初始帧（第 13 字 = 用户栈顶、CPSR 模式位 = User），
*             出口宏 A7_EXIT 装好 r13_usr 后 rfeia 到入口 —— 与普通
*             「从 SVC 返回用户任务」同一条路径，没有专用 trampoline；
*          2) 每轮切换：r13_usr 是 CPU bank、不随任务走，所以 port 必须在
*             进/出时把它从/向帧的第 13 字搬一次（见 arkrtos_context.S 的
*             A7_EXIT）；
*          3) SVC：`arkrtos_get_time_ms()` 与 `arkrtos_shell_print()` 都从 User
*             发起，trap 帧的 CPSR 模式位必须是 0x10 —— svc_from_user 递增
*             就是这条的硬证据（读数由 task_a 的 `[K]` 行给出，用户任务自己
*             读不到内核计数器，这也正好验证了隔离）；
*          4) 按任务页表：本任务只被授予这一页（PL0 可读写），所以
*             **行缓冲与用户栈都在页内**；写内核 .bss、写 UART(MMIO) 都会
*             数据中止。能打印出这一行，就是「用户态只能碰自己那页」的实证。
*
*          这一行不能再用 arkrtos_board_puts：UART 是 MMIO，按任务页表下它
*          落在 PL1 独占段，从 User 写它就是 DABT。整行由 u_puts/u_putu 拼进
*          pg->line，再由一次 SVC 0x1A 送出（内核 user_ro_ok 认 RAM 窗口）。
*/
static void task_u(void)
{
    ark_user_page_t *pg = &s_upage_u;

    for(;;)
    {
        char *p = pg->line;

        p = u_puts(p, "[U] round=");
        p = u_putu(p, pg->round);
        p = u_puts(p, " mode=user ms=");
        p = u_putu(p, arkrtos_get_time_ms());
        p = u_puts(p, "\n");
        *p = '\0';
        u_flush(pg);

        pg->round++;
        /* 用户态只能走 SVC 版阻塞：`_internal` 是内核侧的直调实现，里面会
         * 直接做特权指令（cps / rfeia）与关中断，在 User 模式下必然 UNDEF。
         * 这一行是「非特权任务必须经系统调用进入内核」的实证约束，不是风格
         * 选择。 */
        arkrtos_task_wait(500u);
    }
}
#endif /* ARKRTOS_USE_PRIV == 1 */

#if (ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_A7_USER_FAULT == 1)

/**
* @brief 任务 F：用户态三趟故意踩雷，验证「故障回收而非停机」与多段权限
* @details 趟号 **存进本任务那一页**（pg->pass），不存内核静态量：任务重启
*          会重建栈帧，局部变量回到初值；而页面是静态数据，重启不动它。这也
*          正好说明「重启只换栈，不换地址空间」。
*
*          期望序列（门禁 tools/qemu_a7_kernel_gate.py 按此判红）：
*          pass=0 → 1：打印 `[F] enter pass=1`，然后从用户态读内核 `.data`
*                      里的 s_kernel_marker ⇒ 期望 **DABT(kind=4)**，且
*                      `[A7 FAULT]` 行的 `far` 恰好等于横幅里的 kmark 地址。
*                      这是「按任务页表把 PL0 挡在内核 RAM 之外」最硬的证据：
*                      far 对得上说明是那条 ld、而不是别的野指针。
*          pass=1 → 2：打印 `[F] pass=2 ro`，先读只读页拿到 magic（必须读得
*                      到、且等于 RO_PAGE_MAGIC），再写同一页 ⇒ 期望第二次
*                      **DABT(kind=4)**，`far` 等于横幅里的 ro 地址。这一条
*                      证明同一地址空间里能同时存在「可写页」与「只读页」。
*          pass=2 → 3：打印 `[F] pass=3 udf`，`udf #0` ⇒ 期望 **UNDEF(kind=1)**。
*          pass=3 → 4：每 1000 ms 打印 `[F] alive pass=4`：三次回收之后任务
*                      仍在跑，不是整机 wfi。
*
*          若按任务页表没打开（MMU=0/PRIV=0 的构建），第一趟那条读**不会**
*          fault，任务会打印 `[F] no fault on kmark read`、跳过只读页那趟写，
*          直接走到 udf —— 这正是「该档不做隔离」的诚实读数，门禁按横幅有无
*          `[ark] mmu` 分流。
*/
static void task_f(void)
{
    ark_user_page_t *pg = &s_upage_f;

    for(;;)
    {
        if(pg->pass == 0u)
        {
            char *p = pg->line;

            pg->pass = 1u;

            p = u_puts(p, "[F] enter pass=1\n");
            *p = '\0';
            u_flush(pg);

            /* 用户态读内核 .data：按任务页表下必 DABT，far == 下面的地址。 */
            (void)*(volatile uint32 *)((unsigned long)pg->kmark);

            /* 没 fault = 本档没有按任务页表（例如分页后端 LX=1）：用户页
             * 与内核 RAM 都是 PL0 可读写，隔离这件事根本没生效。后面两趟
             * （写只读页、udf）在这里都拿不到「越权被拒」的读数，只会平白
             * 制造一条 [A7 FAULT] —— 而 Linux 可执行文件档的门禁把「出现
             * 用户态故障」当红线（那一档不许有故障恢复路径被触发）。所以
             * 如实停在一条「本档没隔离」上，直接进常驻段。 */
            p = pg->line;
            p = u_puts(p, "[F] no fault on kmark read (isolation off)\n");
            *p = '\0';
            u_flush(pg);
            pg->pass = 4u;
            break;
        }

        if(pg->pass == 1u) /* 被「读内核标记」的 DABT 回收后从入口重跑 */
        {
            char *p = pg->line;
            volatile uint32 *ro = &s_ro_page[0];

            pg->pass = 2u;

            p = u_puts(p, "[F] pass=2 ro\n");
            *p = '\0';
            u_flush(pg);

            /* 先读：只读页对 PL0 可读；读不到 magic 说明映射或权限搭错了。 */
            if(*ro != RO_PAGE_MAGIC)
            {
                p = pg->line;
                p = u_puts(p, "[F] ro magic BAD\n");
                *p = '\0';
                u_flush(pg);
            }

            /* 再写：PL0 写只读页 ⇒ 权限中止（DABT），far == 这一页。 */
            *ro = 0xDEAD0002u;

            /* 没 fault：内核表下这页对 PL0 可写，如实记下来。 */
            p = pg->line;
            p = u_puts(p, "[F] ro write did not fault (isolation off)\n");
            *p = '\0';
            u_flush(pg);
            pg->pass = 3u;
            continue;
        }

        if(pg->pass == 2u) /* 被「写只读页」的 DABT 回收后重跑 */
        {
            char *p = pg->line;

            pg->pass = 3u;

            p = u_puts(p, "[F] pass=3 udf\n");
            *p = '\0';
            u_flush(pg);

            /* A32 未定义指令（udf 是架构里保证 UNDEF 的那条）。 */
            __asm__ volatile("udf #0" ::: "memory");

            /* 走到这里说明 udf 没触发异常 —— 只可能是回收被关掉后 port 把
             * UNDEF 当致命停机、根本回不来；正常时永远打印不到。 */
            p = pg->line;
            p = u_puts(p, "[F] udf did not trap?!\n");
            *p = '\0';
            u_flush(pg);
            pg->pass = 4u;
            continue;
        }

        break; /* pass >= 3：三次踩雷全部跑完 */
    }

    /* 进常驻段前把趟号定格在 4：`[K] f_pass` 与 `[F] alive pass=4` 必须
     * 说同一件事，否则「页面读数」和「串口读数」对不上。 */
    pg->pass = 4u;

    for(;;)
    {
        char *p = pg->line;

        p = u_puts(p, "[F] alive pass=4\n");
        *p = '\0';
        u_flush(pg);

        arkrtos_task_wait(1000u);
    }
}
#endif /* PRIV && A7_USER_FAULT */

#if (ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_A7_FPU == 1)

/**
* @brief VFP 现场保存的两个夹具任务（V = 验证方，W = 破坏方）
* @details 这一对要证明的是一件很具体的事：**s0-s31 是全局唯一的物理寄存器
*          堆，切换时如果不存/不装，两个用浮点的任务就会互相覆盖**。
*
*          V：把 s0..s7 写成「轮次派生值」（每轮都不同）→ 阻塞 300 ms →
*             读回逐字比对 → 打 `[V] round=N ok` 或 `[V] round=N BAD ...`。
*          W：每轮往同一批寄存器写垃圾（0xDEAD....+轮次），打 `[W] clobber
*             round=N`，再阻塞 250 ms。两者周期错开，保证 V 睡着的窗口里
*             W 至少醒一次、真的把寄存器写过。
*
*          为什么夹具用**内联汇编**而不是 C 浮点表达式：本档全程
*          `-mfloat-abi=soft`，编译器不生成 VFP 代码（这是刻意的 —— 内核对
*          浮点的依赖要显式可见）。浮点只从这两个 `vldmia/vstmia` 进出，
*          C 侧的算术与打印全是整数。
*
*          两个任务都是特权任务：用户态下 VFP 访问还涉及 CPACR 的 PL0 位，
*          那属于「用户态能不能用浮点」的另一个问题，不在本项欠账里。
*          边界见 docs/QEMU模拟器移植与验证.md §21。
*/
static uint32 s_v_want[8] __attribute__((aligned(8)));
static uint32 s_v_got[8]  __attribute__((aligned(8)));
static volatile uint32 s_v_round = 0u;
static volatile uint32 s_w_round = 0u;

/* src[0..7] → s0..s7 */
static void fp_load8(const uint32 *src)
{
    /* `.fpu vfpv4` 必须写在 asm 里：本档 -mfloat-abi=soft，编译器不会替我们
     * 输出 .fpu 指令（它一个 VFP 指令也不生成），只剩汇编器还认这些
     * mnemonic —— 不给它这个指令就报 "selected processor does not support"。 */
    __asm__ volatile(".fpu vfpv4\n\tvldmia %0, {s0-s7}" : : "r"(src) : "memory");
}

/* s0..s7 → dst[0..7] */
static void fp_store8(uint32 *dst)
{
    __asm__ volatile(".fpu vfpv4\n\tvstmia %0, {s0-s7}" : : "r"(dst) : "memory");
}

static void task_v(void)
{
    uint32 round = 0u;

    for(;;)
    {
        uint32 i;
        uint32 bad = 0u;
        uint32 want = 0x5A5A0000u + ((round & 0xFFu) << 8);

        for(i = 0u; i < 8u; i++)
        {
            s_v_want[i] = want + i;
        }
        fp_load8(s_v_want);          /* s0..s7 = want */

        /* 睡一觉：窗口里 task_w 会往同一批寄存器写垃圾。本任务的现场
         * 要么由切换代码保管（ok），要么被它踩掉（BAD）。 */
        arkrtos_task_wait_internal(300u);

        fp_store8(s_v_got);

        for(i = 0u; i < 8u; i++)
        {
            if(s_v_got[i] != s_v_want[i])
            {
                bad = 1u;

                ARKRTOS_CONSOLE_PRINTF("[V] round=%lu BAD i=%lu want=%08lX got=%08lX\n", (unsigned long)(round), (unsigned long)(i), (unsigned long)(s_v_want[i]), (unsigned long)(s_v_got[i]));
                break;
            }
        }
        if(bad == 0u)
        {

            ARKRTOS_CONSOLE_PRINTF("[V] round=%lu ok\n", (unsigned long)(round));
        }

        round++;
        s_v_round++;
    }
}

static void task_w(void)
{
    uint32 round = 0u;
    uint32 junk[8] __attribute__((aligned(8)));

    for(;;)
    {
        uint32 i;
        uint32 base = 0xDEAD0000u + ((round & 0xFFu) << 8);

        for(i = 0u; i < 8u; i++)
        {
            junk[i] = base + i;
        }
        fp_load8(junk);              /* s0..s7 = 垃圾 */

        {

            ARKRTOS_CONSOLE_PRINTF("[W] clobber round=%lu\n", (unsigned long)(round));
        }

        round++;
        s_w_round++;

        arkrtos_task_wait_internal(250u);
    }
}

#endif /* PRIV && A7_FPU */

/**
* @brief 进入空闲上下文并启动调度
* @details 顺序不可换：
*          1) enter_idle：把 sp 换到空闲栈、开中断；
*          2) start_timer：节拍开始走；
*          3) switch_enable：打开切换门闩并立刻请求一次切换，
*             第一个任务在这一步之后才开始运行；
*          4) 之后进入 WFI 循环。
*/
#if (ARKRTOS_USE_PAGING == 1)
/* ============================================================
 * 分页后端自证（ARKRTOS_USE_PAGING=1）
 * @details 三件事，每件都必须是「读得出来」而不是「看起来没崩」：
 *          1) 窗口 VA 与帧池真的存在（spaces / pool 读数）；
 *          2) space 0 与 space 1 的同一个 VA 落在不同物理帧：给 space 0 写
 *             一个值，切到 space 1 读同一地址必须读到 0（帧池清零），写另一个
 *             值再切回 space 0，读到的必须还是第一个值 —— 这一条是「同一 VA
 *             两个空间互不可见」的硬证据；
 *          3) 帧池账本对得上：用了两个空间的窗口帧，used 必须等于 2×窗口页数；
 *          4) 还帧与重建：释放 space 1 必须把整窗帧还给池子（used 掉回一个
 *             窗口），再激活必须重新拿到一整窗且内容清零（帧池不许把上一个
 *             空间的字节漏给下一个），同时 space 0 的帧不受影响。
 *          读数前缀 [PG]，门禁 `tools/qemu_a7_paging_gate.py` 逐条对账。
 * @note 探针跑在开调度之前（start_idle 之前），此刻只有引导任务在跑，
 *       切 TTBR0 不影响任何在场任务的栈：内核栈都在恒等映射里。
 * ============================================================ */
#define A7PG_PROBE_MAGIC_A  0xA7A70001u
#define A7PG_PROBE_MAGIC_B  0xA7A70002u

static void a7pg_probe(void)
{
    volatile uint32 *win =
        (volatile uint32 *)(unsigned long)arkrtos_paging_window_va();
    uint32 used0 = arkrtos_paging_frame_used();
    uint32 pairs = arkrtos_paging_pair_total();
    uint32 used1;
    uint32 used2;
    uint32 used3;
    int32  rc0;
    int32  rc1;
    int32  rc_rel;
    int32  rc_re;
    uint32 rd_a;
    uint32 rd_b;
    uint32 zero;
    uint32 zero2;
    uint32 back;
    uint32 keep;

    ARKRTOS_CONSOLE_PRINTF("[PG] spaces=%lu pool=%lu pairs=%lu\n", (unsigned long)(arkrtos_paging_space_count()), (unsigned long)(used0), (unsigned long)(pairs));

    rc0 = arkrtos_paging_space_activate(0u);
    win[0] = A7PG_PROBE_MAGIC_A;
    rd_a = win[0];

    rc1 = arkrtos_paging_space_activate(1u);
    zero = win[0];
    win[0] = A7PG_PROBE_MAGIC_B;
    rd_b = win[0];

    (void)arkrtos_paging_space_activate(0u);
    back = win[0];

    used1 = arkrtos_paging_frame_used();

    ARKRTOS_CONSOLE_PRINTF("[PG] act0=%lu wr_a=%lu\n", (unsigned long)((uint32)rc0), (unsigned long)((rd_a == A7PG_PROBE_MAGIC_A) ? 1u : 0u));

    ARKRTOS_CONSOLE_PRINTF("[PG] act1=%lu zero=%lu wr_b=%lu\n", (unsigned long)((uint32)rc1), (unsigned long)((zero == 0u) ? 1u : 0u), (unsigned long)((rd_b == A7PG_PROBE_MAGIC_B) ? 1u : 0u));

    ARKRTOS_CONSOLE_PRINTF("[PG] iso=%lu used0=%lu used1=%lu\n", (unsigned long)((back == A7PG_PROBE_MAGIC_A) ? 1u : 0u), (unsigned long)(used0), (unsigned long)(used1));

    /* 4) 还帧与重建：见函数头第 4 条。release 时若正好站在该空间上，
     *    port 会先切回内核表，所以之后的读不再走旧窗口。 */
    rc_rel = arkrtos_paging_space_release(1u);
    used2 = arkrtos_paging_frame_used();

    rc_re = arkrtos_paging_space_activate(1u);
    zero2 = win[0];
    used3 = arkrtos_paging_frame_used();

    (void)arkrtos_paging_space_activate(0u);
    keep = win[0];

    ARKRTOS_CONSOLE_PRINTF("[PG] rel=%lu used2=%lu re=%lu used3=%lu zero2=%lu keep=%lu\n", (unsigned long)((uint32)rc_rel), (unsigned long)(used2), (unsigned long)((uint32)rc_re), (unsigned long)(used3), (unsigned long)((zero2 == 0u) ? 1u : 0u), (unsigned long)((keep == A7PG_PROBE_MAGIC_A) ? 1u : 0u));
}

#endif /* ARKRTOS_USE_PAGING */

#if (ARKRTOS_USE_LINUX_ABI == 1)
/* ============================================================
 * LX 演示：Linux 可执行文件走真实装载路径
 * @details 四步、四条读数，缺一不可：
 *   1) arkrtos_vfs_init()        -> 命名空间（/ = ramfs）站起来；
 *   2) arkrtos_vfs_write_file()  -> 把夹具 ELF 写进 /self.elf；
 *   3) arkrtos_elf_exec()        -> 按路径装载并起降权任务；
 *   4) 等程序自己 exit_group，核对空间/退出码读数。
 * 程序本身只发 ARM EABI 的 Linux 号（见 elf/linux_hello_arm.c），
 * 所以 `[LX] PASS` 能出现在串口上，就说明「可执行文件 + 系统调用号表
 * + 用户内存拷贝 + 分页窗口」四段同时是通的。
 * ============================================================ */
#define LX_PATH      "/self.elf"
#define LX_WAIT_MS   20000u
#define LX_POLL_MS   50u

#define LXSIG_PATH   "/sig.elf"
#define LXCMP_PATH   "/cmp.elf"

/* 信号端到端夹具的落地与观察。判据（门禁里逐条对账）：
 *   [SIG] write rc=0 len=<n>
 *   [SIG] exec rc=0
 *   [SIG] start on Linux ARM EABI / 每一条 check 都是 ok
 *   [SIG] PASS pid=<n> depth=2          （嵌套深度 2 是内核"返回用户态前投递"
 *                                        这条实现的直接后果）
 *   [SIG] default action -> terminate   （打完 PASS 之后才做默认动作）
 *   [SIG] done running=0 exit_set=1 exit=138 bysig=1
 * 最后一行是本轮补的读数：exit=138 是 shell 口径（128+SIGUSR1），bysig=1 是
 * wait4 口径（WIFSIGNALED）。两个都要有——只有一个就说明内核把「被信号打死」
 * 和「自己 exit(138)」混成了同一件事。 */
static void lx_run_signal(void)
{
    arkrtos_elf_info_t info;
    char *argv[2];
    int32 rc;
    uint32 waited = 0u;
    uint32 running;

    {
        uint32 c = ARKRTOS_ENTER_CRITICAL();
        rc = arkrtos_vfs_write_file(LXSIG_PATH, ark_example_linux_signal_arm,
                                    (uint32)ARK_EXAMPLE_LINUX_SIGNAL_ARM_LEN);
        ARKRTOS_EXIT_CRITICAL(c);
    }
    ARKRTOS_CONSOLE_PRINTF("[SIG] write rc=%lu len=%lu\n", (unsigned long)((uint32)rc), (unsigned long)((uint32)ARK_EXAMPLE_LINUX_SIGNAL_ARM_LEN));
    if (rc < 0)
    {
        return;
    }

    argv[0] = (char *)"sig.elf";
    argv[1] = (char *)0;
    rc = arkrtos_elf_exec(LXSIG_PATH, 1, argv);
    ARKRTOS_CONSOLE_PRINTF("[SIG] exec rc=%lu\n", (unsigned long)((uint32)rc));
    if (rc != 0)
    {
        return;
    }

    running = (uint32)arkrtos_elf_running();
    while ((running != 0u) && (waited < LX_WAIT_MS))
    {
        arkrtos_task_wait_internal(LX_POLL_MS);
        waited += LX_POLL_MS;
        running = (uint32)arkrtos_elf_running();
    }

    info.exit_code      = 0;
    info.exit_code_set  = 0u;
    info.exit_by_signal = 0u;
    (void)arkrtos_elf_info(&info);

    ARKRTOS_CONSOLE_PRINTF("[SIG] done waitms=%lu running=%lu task=%lu", (unsigned long)(waited), (unsigned long)(running), (unsigned long)((uint32)((info.task > 0) ? info.task : 0)));
#if (ARKRTOS_USE_EXIT_CODE == 1)
    ARKRTOS_CONSOLE_PRINTF(" exit_set=%lu exit=%lu bysig=%lu", (unsigned long)((uint32)info.exit_code_set), (unsigned long)((uint32)info.exit_code), (unsigned long)((uint32)info.exit_by_signal));
#endif
    ARKRTOS_CONSOLE_PRINTF("\n");
}

/* 第三份夹具（T149）：Linux ARM EABI 兼容面。与信号夹具同一条链路：写进 ramfs
 * → arkrtos_elf_exec 按路径装载 → 等它退出 → 读出退出码。读数：
 *   [CMP] write rc=0 len=<n>     夹具真的落盘了（不是半截）
 *   [CMP] exec rc=0              装载器接受了第三份 ELF
 *   [CMP] ... = <n> ok           夹具里 104 条 check（门禁逐条计数 + 锚点校验）
 *   [CMP] PASS compat checks all ok
 *   [CMP] done waitms=<n> running=0 task=<n> exit_set=1 exit=0
 * 信号夹具最后以默认动作结束任务（exit=138），所以这份夹具放在它后面跑：
 * 同一个任务里顺序执行，VFS 已 init 过、上一份的空间已释放，读数不混。 */
static void lx_run_compat(void)
{
    arkrtos_elf_info_t info;
    char *argv[2];
    int32 rc;
    uint32 waited = 0u;
    uint32 running;

    {
        uint32 c = ARKRTOS_ENTER_CRITICAL();
        rc = arkrtos_vfs_write_file(LXCMP_PATH, ark_example_linux_compat_arm,
                                    (uint32)ARK_EXAMPLE_LINUX_COMPAT_ARM_LEN);
        ARKRTOS_EXIT_CRITICAL(c);
    }
    ARKRTOS_CONSOLE_PRINTF("[CMP] write rc=%lu len=%lu\n", (unsigned long)((uint32)rc), (unsigned long)((uint32)ARK_EXAMPLE_LINUX_COMPAT_ARM_LEN));
    if (rc < 0)
    {
        return;
    }

    argv[0] = (char *)"cmp.elf";
    argv[1] = (char *)0;
    rc = arkrtos_elf_exec(LXCMP_PATH, 1, argv);
    ARKRTOS_CONSOLE_PRINTF("[CMP] exec rc=%lu\n", (unsigned long)((uint32)rc));
    if (rc != 0)
    {
        return;
    }

    running = (uint32)arkrtos_elf_running();
    while ((running != 0u) && (waited < LX_WAIT_MS))
    {
        arkrtos_task_wait_internal(LX_POLL_MS);
        waited += LX_POLL_MS;
        running = (uint32)arkrtos_elf_running();
    }

    info.exit_code      = 0;
    info.exit_code_set  = 0u;
    info.exit_by_signal = 0u;
    (void)arkrtos_elf_info(&info);

    ARKRTOS_CONSOLE_PRINTF("[CMP] done waitms=%lu running=%lu task=%lu", (unsigned long)(waited), (unsigned long)(running), (unsigned long)((uint32)((info.task > 0) ? info.task : 0)));
#if (ARKRTOS_USE_EXIT_CODE == 1)
    ARKRTOS_CONSOLE_PRINTF(" exit_set=%lu exit=%lu", (unsigned long)((uint32)info.exit_code_set), (unsigned long)((uint32)info.exit_code));
#endif
    ARKRTOS_CONSOLE_PRINTF("\n");
}

static void task_lx(void)
{
    arkrtos_elf_info_t info;
    char *argv[2];
    int32 rc;
    uint32 waited = 0u;
    uint32 running;

    rc = arkrtos_vfs_init();
    ARKRTOS_CONSOLE_PRINTF("[LX] vfs rc=%lu\n", (unsigned long)((uint32)rc));

    {
        uint32 c = ARKRTOS_ENTER_CRITICAL();
        rc = arkrtos_vfs_write_file(LX_PATH, ark_example_linux_hello_arm,
                                    (uint32)ARK_EXAMPLE_LINUX_HELLO_ARM_LEN);
        ARKRTOS_EXIT_CRITICAL(c);
    }

    ARKRTOS_CONSOLE_PRINTF("[LX] write rc=%lu len=%lu\n", (unsigned long)((uint32)rc), (unsigned long)((uint32)ARK_EXAMPLE_LINUX_HELLO_ARM_LEN));

    if (rc < 0)
    {
        return;
    }

    argv[0] = (char *)"self.elf";
    argv[1] = (char *)0;
    rc = arkrtos_elf_exec(LX_PATH, 1, argv);
    ARKRTOS_CONSOLE_PRINTF("[LX] exec rc=%lu\n", (unsigned long)((uint32)rc));

    if (rc != 0)
    {
        return;
    }

    info.entry = 0u;
    info.bytes = 0u;
    info.segs = 0u;
    info.argc = 0u;
    info.sp = 0u;
    info.stack_size = 0u;
    info.task = 0;
    info.dynamic = 0u;
    info.interp_base = 0u;
    info.interp_entry = 0u;
    info.upcall_base = 0ul;
    info.stub_va = 0ul;
    info.upcall_sp = 0ul;
#if (ARKRTOS_USE_EXIT_CODE == 1)
    info.exit_code = 0;
    info.exit_code_set = 0u;
#endif
    rc = arkrtos_elf_info(&info);

    /* 装载回读（证据行）：切到装载所用的空间，直接读窗口里的
     * 头部字和入口字。两个读数都非 0 才说明「镜像真的落进了这块
     * 帧」；它和「程序能跑起来」是两条独立判据，出问题时能立刻
     * 分出是「没写进去」还是「写进去了但切表没落地」。 */
    {
        uint32 sp_last = (uint32)arkrtos_elf_last_space();
        uint32 sp_cur  = arkrtos_paging_space_current();
        uint32 wva     = (uint32)arkrtos_paging_window_va();
        uint32 at_base = 0u;
        uint32 at_entry = 0u;
        int32  act_rc  = -1;

        if (sp_last >= 0)
        {
            act_rc = (int32)arkrtos_paging_space_activate(sp_last);
            at_base = *(volatile uint32 *)(unsigned long)wva;
            if (info.entry >= (uint32)ARKRTOS_ELF_WINDOW_BASE)
            {
                at_entry = *(volatile uint32 *)(unsigned long)
                           (wva + (info.entry - (uint32)ARKRTOS_ELF_WINDOW_BASE));
            }
            (void)arkrtos_paging_space_activate(sp_cur);
        }

        {
            uint32 fpa = arkrtos_paging_space_frame(0u);
            ARKRTOS_CONSOLE_PRINTF("[LX] pa=%08lX ph0=%08lX ph56c=%08lX bytes=%lu segs=%lu sp=%08lX\n", (unsigned long)(fpa), (unsigned long)((fpa != 0u) ? *(volatile uint32 *)(unsigned long)fpa : 0u), (unsigned long)((fpa != 0u) ? *(volatile uint32 *)(unsigned long)(fpa + 0x56Cu) : 0u), (unsigned long)((uint32)info.bytes), (unsigned long)((uint32)info.segs), (unsigned long)((uint32)info.sp));
        }
        {
            uint32 lppn = 0u;
            uint32 lps = 0u;
            uint32 lok;
            (void)arkrtos_paging_space_activate(sp_last);
            lok = (uint32)arkrtos_port_paging_lookup((unsigned long)wva, 0, &lppn, &lps);
            ARKRTOS_CONSOLE_PRINTF("[LX] walk ok=%lu pa=%08lX ps=%08lX\n", (unsigned long)(lok), (unsigned long)(lppn), (unsigned long)(lps));
            (void)arkrtos_paging_space_activate(sp_cur);
        }

        ARKRTOS_CONSOLE_PRINTF("[LX] win cur=%lu last=%lu act=%lu va=%08lX first=%08lX entry@%08lX=%08lX\n", (unsigned long)(sp_cur), (unsigned long)(sp_last), (unsigned long)((uint32)act_rc), (unsigned long)(wva), (unsigned long)(at_base), (unsigned long)(info.entry), (unsigned long)(at_entry));
    }

    running = (uint32)arkrtos_elf_running();
    while ((running != 0u) && (waited < LX_WAIT_MS))
    {
        arkrtos_task_wait_internal(LX_POLL_MS);
        waited += LX_POLL_MS;
        running = (uint32)arkrtos_elf_running();
    }

    /* 退出码只在「任务死了、TCB 还没被复用」的那一次观察里被 elf_slot_live()
     * 取进 s_elf_info；上面那份 info 是装载时的快照，没有退出码。这里重读一次，
     * 否则 exit_set 永远是 0，门禁无法证明退出码。 */
#if (ARKRTOS_USE_EXIT_CODE == 1)
    (void)arkrtos_elf_info(&info);
#endif

    ARKRTOS_CONSOLE_PRINTF("[LX] done rc=%lu waitms=%lu running=%lu task=%lu bytes=%lu segs=%lu spaces=%lu last=%lu", (unsigned long)((uint32)rc), (unsigned long)(waited), (unsigned long)(running), (unsigned long)((uint32)((info.task > 0) ? info.task : 0)), (unsigned long)((uint32)info.bytes), (unsigned long)((uint32)info.segs), (unsigned long)((uint32)arkrtos_elf_space_count()), (unsigned long)((uint32)arkrtos_elf_last_space()));
#if (ARKRTOS_USE_EXIT_CODE == 1)
    ARKRTOS_CONSOLE_PRINTF(" exit_set=%lu exit=%lu", (unsigned long)((uint32)info.exit_code_set), (unsigned long)((uint32)info.exit_code));
#endif
    ARKRTOS_CONSOLE_PRINTF("\n");

    /* 第二份夹具：信号端到端。放在同一个任务里顺序跑而不是另起一个任务，
     * 理由有两条：
     *   1) VFS 已经由上面初始化过，第二个程序不需要再 init 一次（init 会
     *      重建命名空间，把 /self.elf 抹掉）；
     *   2) 第一个程序退出后空间已被 elf_slot_live() 释放，第二个程序复用
     *      同一块空间，`spaces=` 读数仍是 1 —— 读数不受"两个空间同时在飞"
     *      这件事影响，出问题时不会把两件事混在一起。 */
    lx_run_signal();
    lx_run_compat();
    for (;;)
    {
        arkrtos_task_wait_internal(1000u);
    }
}
#endif /* ARKRTOS_USE_LINUX_ABI */

#if (ARKRTOS_USE_LINUX_DRV == 1)
/* ============================================================
 * Linux 驱动源码级移植层的端到端读数（[LDRV] 行）
 * @details 这一段的判据全部在 tools/ldrv_gate.py 里逐条对账：
 *          - 5 路 GPIO 控制器按 compatible `fsl,imx6ul-gpio` 探测成功，
 *            每路 probe 自己用 `dev_info()` 打出基址/ngpio/GDIR/DR/PSR
 *            （这本身就是"Linux 驱动写法 + dev_* 打印"能跑的证明）；
 *          - 负向设备必须探测失败，且 devres 逆序回卷到 heap_used=0；
 *          - 消费者 API 的每条失败路径都返回确定的负 errno（不静默放行）；
 *          - 输出电平走 DR_SET/DR_CLEAR，读回走 PSR（硅片语义）。
 *          这段在进入调度之前跑：单线程、无并发、读数确定。
 * ============================================================ */
static void ldrv_regs_line(const char *tag)
{
    volatile uint32 *g1 = (volatile uint32 *)0x0209C000u;

    ARKRTOS_CONSOLE_PRINTF("[LDRV] regs %s gdir=%08lX dr=%08lX psr=%08lX%c", tag, (unsigned long)(g1[1]), (unsigned long)(g1[0]), (unsigned long)(g1[2]), '\n');
}

static void ldrv_kv_int(const char *key, int32 value)
{
    ARKRTOS_CONSOLE_PRINTF("[LDRV] %s%c", key, '=');
    if(value < 0)
    {
        ARKRTOS_CONSOLE_PRINTF("%c%lu", '-', (unsigned long)((uint32)(-value)));
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("%lu", (unsigned long)((uint32)value));
    }
    ARKRTOS_CONSOLE_PRINTF("%c", '\n');
}

static void ldrv_stats_line(void)
{
    arkrtos_ldrv_stats_t st;

    if(arkrtos_ldrv_stats(&st) != 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[LDRV] stats unavailable\n");
        return;
    }
    ARKRTOS_CONSOLE_PRINTF("[LDRV] stats devices=%lu drivers=%lu probed=%lu failed=%lu chips=%lu gpios=%lu requests=%lu heap_used=%lu peak=%lu fail=%lu devres=%lu%c", (unsigned long)(st.devices), (unsigned long)(st.drivers), (unsigned long)(st.probed), (unsigned long)(st.probe_failed), (unsigned long)(st.chips), (unsigned long)(st.gpios), (unsigned long)(st.requests), (unsigned long)(st.heap_used), (unsigned long)(st.heap_peak), (unsigned long)(st.heap_fail), (unsigned long)(st.devres_live), '\n');
}

/* ldrv 的控制台钩子是 `void (*)(const char *)`，而整行写口返回写出的字节数：
 * 中间垫一层，把 ldrv 的一行（它自己已经格式化好一整行）接到锁上。 */
static void ldrv_console_line(const char *text)
{
    (void)arkrtos_console_puts(text);
}

static void ldrv_demo(void)
{
    int32 bad = 0;
    int32 rc;

    arkrtos_ldrv_console_set(ldrv_console_line);
    rc = arkrtos_ldrv_init();
    ldrv_kv_int("init", rc);

    /* 总线读数：登记了 8 个平台设备（5 GPIO + I2C1 + ECSPI4 + 1 负向），
     * 4 个驱动，探测成功 7、失败 1 —— 仪器先说清楚自己看见了什么。
     * 这里的数字随板级表走（见 board/imx6ull_100ask/arkrtos_board.c）。 */
    ARKRTOS_CONSOLE_PRINTF("[LDRV] bus devices=%lu probed=%lu failed=%lu%c", (unsigned long)(arkrtos_ldrv_device_count()), (unsigned long)(arkrtos_ldrv_probed_count()), (unsigned long)(arkrtos_ldrv_failed_count()), '\n');

    /* 编号区间：5 路 × 32 线 = 0..159 有效，160 必须是非法编号。 */
    ARKRTOS_CONSOLE_PRINTF("[LDRV] valid 0=%lu 31=%lu 32=%lu 159=%lu 160=%lu%c", (unsigned long)((uint32)gpio_is_valid(0)), (unsigned long)((uint32)gpio_is_valid(31)), (unsigned long)((uint32)gpio_is_valid(32)), (unsigned long)((uint32)gpio_is_valid(159)), (unsigned long)((uint32)gpio_is_valid(160)), '\n');

    /* 消费者 API：申请 → 输出 1 → 读回 → 输出 0 → 读回 → 切输入 → 查方向。 */
    rc = gpio_request(5u, "ldrv-demo");
    ldrv_kv_int("req", rc);
    if(rc != 0) { bad = 1; }

    rc = gpio_direction_output(5u, 1);
    ldrv_kv_int("out1", rc);
    if(rc != 0) { bad = 1; }
    ldrv_regs_line("out1");
    rc = gpio_get_value(5u);
    ldrv_kv_int("get1", rc);
    if(rc != 1) { bad = 1; }

    gpio_set_value(5u, 0);
    ldrv_regs_line("set0");
    rc = gpio_get_value(5u);
    ldrv_kv_int("get0", rc);
    if(rc != 0) { bad = 1; }

    rc = gpio_direction_input(5u);
    ldrv_kv_int("in", rc);
    if(rc != 0) { bad = 1; }
    rc = gpio_get_direction(5u);
    ldrv_kv_int("dir_in", rc);
    if(rc != 1) { bad = 1; }

    /* 失败路径：重复申请 -EBUSY(16)、非法编号 -EINVAL(22)、未申请就操作
     * -EPERM(1)、无中断回调 -ENOSYS(38)。一条都不能返回 0。 */
    rc = gpio_request(5u, "dup");
    ldrv_kv_int("req_dup", rc);
    if(rc != -16) { bad = 1; }
    rc = gpio_request(999u, "bad");
    ldrv_kv_int("req_bad", rc);
    if(rc != -22) { bad = 1; }
    rc = gpio_direction_output(7u, 1);
    ldrv_kv_int("noreq", rc);
    if(rc != -1) { bad = 1; }
    /* 中断号：gpio-mxc 在 probe 里建了线性域，`gpio_to_irq()` 返回的是**域分配
     * 的 virq**（动态区从 ARKRTOS_IRQ_DOMAIN_BASE = 160 起，每路 32 条），
     * 不再是"合并中断号 + 线偏移"——那个旧口径在 bank 之间会重叠（bank0 的
     * 66..97 与 bank1 的 67..98 抢号），域正是为消除它而存在。期望值用驱动
     * 现场报出的域基址算（不抄常数），绝对值另由门禁按头文件里的基址独立核对：
     * bank0 5 号线 = 160+5，bank1 的 5 号线 = 192+5，最后一条 = 288+31。 */
    {
        uint32 icr1;
        uint32 icr2;
        uint32 imr;
        uint32 isr;
        int32 vb0 = -1;
        int32 vb1 = -1;
        int32 vb4 = -1;

        (void)mxc_gpio_irq_stat(0u, &icr1, &icr2, &imr, &isr, &vb0);
        (void)mxc_gpio_irq_stat(1u, &icr1, &icr2, &imr, &isr, &vb1);
        (void)mxc_gpio_irq_stat(4u, &icr1, &icr2, &imr, &isr, &vb4);

        rc = gpio_to_irq(5u);
        ldrv_kv_int("to_irq", rc);
        if((vb0 < 0) || (rc != vb0 + 5)) { bad = 1; }
        rc = gpio_to_irq(37u);
        ldrv_kv_int("to_irq_b1", rc);
        if((vb1 < 0) || (rc != vb1 + 5)) { bad = 1; }
        rc = gpio_to_irq(159u);
        ldrv_kv_int("to_irq_end", rc);
        if((vb4 < 0) || (rc != vb4 + 31)) { bad = 1; }
    }

    /* 释放后 request 计数必须回到 0（账本不能漏减）。 */
    gpio_free(5u);

    /* 直接读回 GPIO1 的三个寄存器：门禁拿这一行证明"驱动真的碰了硬件"，
     * 并把 GDIR/DR/PSR 的关系钉死（输出位：PSR 应等于 DR）。 */
    ldrv_regs_line("after-free");

    ldrv_stats_line();
    if(arkrtos_ldrv_failed_count() != 1u) { bad = 1; }

    if(bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[LDRV] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[LDRV] FAIL\n");
    }
}

/* ============================================================
 * gpiod 描述符层的端到端读数（[GPIOD] 行）
 * @details Linux 4.5+ 的驱动只该用 `gpiod_*`：拿描述符，方向/电平/
 *          active-low 都挂在描述符上，驱动不碰全局编号。判据在
 *          tools/ldrv_gate.py 的 GPIOD 段里逐条对账：
 *          - 属性按「两格一个描述符」读：<全局编号, 标志>，标志 1 =
 *            active low（与 Linux GPIO_ACTIVE_LOW 同值）；
 *          - active-low + OUT_LOW：逻辑 0 落成 raw=1，逻辑值与 raw 值
 *            必须相反（写反了驱动会以为继电器吸合、其实是断开）；
 *          - 与 legacy `gpio_*` 共用一份请求记账：put 后 requests 回 0；
 *          - 不猜中断：chip 没实现 to_irq，就返回 -ENOSYS；
 *          - devm 申请由 `arkrtos_ldrv_devres_release_all()` 放线。
 * ============================================================ */
static const u32 s_gpiod_gpios[2] = { 6u, 0u };
static const u32 s_gpiod_reset[2] = { 7u, 1u };  /* 7 号脚，active low */

static const struct ldrv_property s_gpiod_props[] = {
    { "gpios",       8u, s_gpiod_gpios },
    { "reset-gpios", 8u, s_gpiod_reset },
    { 0, 0u, 0 }
};

static const struct device_node s_gpiod_np = {
    "gpiod-demo", "ark,gpiod-demo", s_gpiod_props, 2u, 0u
};

static void gpiod_kv(const char *key, int32 value)
{
    ARKRTOS_CONSOLE_PRINTF("[GPIOD] %s%c", key, '=');
    if(value < 0)
    {
        ARKRTOS_CONSOLE_PRINTF("%c%lu", '-', (unsigned long)((uint32)(-value)));
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("%lu", (unsigned long)((uint32)value));
    }
    ARKRTOS_CONSOLE_PRINTF("%c", '\n');
}

static void gpiod_demo(void)
{
    struct device dev = { 0 };
    struct gpio_desc *hi;
    struct gpio_desc *lo;
    struct gpio_desc *dm;
    arkrtos_ldrv_stats_t st;
    uint32 req_base = 0u;
    int32 bad = 0;

    /* "requests 回到 0"这类判据在本 demo 里必须相对**本段入口**算：
     * gpio-key 驱动 probe 时申请 1 条线并一直占着（按键必须守着），
     * 全局计数因此不是 0。拿绝对值当判据，仪器就会把外来消费者误判成
     * 自己的泄漏。 */
    if (arkrtos_ldrv_stats(&st) == 0) {
        req_base = st.requests;
    }

    dev.init_name = "gpiod-demo";
    dev.of_node = &s_gpiod_np;

    gpiod_kv("count_null", gpiod_count(&dev, (const char *)0));
    gpiod_kv("count_reset", gpiod_count(&dev, "reset"));
    if((gpiod_count(&dev, (const char *)0) != 1) ||
       (gpiod_count(&dev, "reset") != 1))
    {
        bad = 1;
    }

    hi = gpiod_get(&dev, (const char *)0, GPIOD_ASIS);
    lo = gpiod_get(&dev, "reset", GPIOD_OUT_LOW);
    gpiod_kv("get_hi_err", (int32)IS_ERR(hi));
    gpiod_kv("get_lo_err", (int32)IS_ERR(lo));
    gpiod_kv("lo_active_low", gpiod_is_active_low(lo));
    if(IS_ERR(hi) || IS_ERR(lo) || (gpiod_is_active_low(lo) != 1))
    {
        bad = 1;
        ARKRTOS_CONSOLE_PRINTF("[GPIOD] FAIL\n");
        return;
    }

    /* active low + 逻辑 0：物理线拉高（raw=1），逻辑读回 0 */
    gpiod_kv("out_low_raw", gpiod_get_raw_value(lo));
    gpiod_kv("out_low_logic", gpiod_get_value(lo));
    if((gpiod_get_raw_value(lo) != 1) || (gpiod_get_value(lo) != 0))
    {
        bad = 1;
    }

    /* 写逻辑 1：raw 必须翻成 0，逻辑读回 1 */
    gpiod_set_value(lo, 1);
    gpiod_kv("set1_raw", gpiod_get_raw_value(lo));
    gpiod_kv("set1_logic", gpiod_get_value(lo));
    if((gpiod_get_raw_value(lo) != 0) || (gpiod_get_value(lo) != 1))
    {
        bad = 1;
    }

    /* 描述符到中断号：gpio-mxc 的 to_irq 走域（reset-gpios 是 bank0 offset 7
     * → 域基址 + 7），不猜、也不返回 0。域基址从驱动现场读，不抄常数。 */
    {
        uint32 icr1;
        uint32 icr2;
        uint32 imr;
        uint32 isr;
        int32 vb0 = -1;
        int32 want;

        (void)mxc_gpio_irq_stat(0u, &icr1, &icr2, &imr, &isr, &vb0);
        want = (vb0 >= 0) ? (vb0 + 7) : -1;
        gpiod_kv("to_irq", gpiod_to_irq(lo));
        if(gpiod_to_irq(lo) != want)
        {
            bad = 1;
        }
    }

    /* 属性不存在 → -ENOENT，不能返回 NULL 让驱动空指针 */
    dm = gpiod_get(&dev, "nope", GPIOD_ASIS);
    gpiod_kv("noent", IS_ERR(dm) ? (int32)PTR_ERR(dm) : 0);
    if(!IS_ERR(dm))
    {
        bad = 1;
        gpiod_put(dm);
    }

    gpiod_put(hi);
    gpiod_put(lo);
    if((arkrtos_ldrv_stats(&st) == 0) && (st.requests != req_base))
    {
        bad = 1;
    }
    gpiod_kv("requests_after_put", (arkrtos_ldrv_stats(&st) == 0) ?
             (int32)st.requests : -1);

    /* devm：申请即登记，卸载路径（release_all）自动放线 */
    dm = devm_gpiod_get(&dev, (const char *)0, GPIOD_IN);
    gpiod_kv("devm_err", (int32)IS_ERR(dm));
    gpiod_kv("devm_requests", (arkrtos_ldrv_stats(&st) == 0) ?
             (int32)st.requests : -1);
    arkrtos_ldrv_devres_release_all(&dev);
    gpiod_kv("devm_after_release", (arkrtos_ldrv_stats(&st) == 0) ?
             (int32)st.requests : -1);
    if(IS_ERR(dm) ||
       ((arkrtos_ldrv_stats(&st) == 0) && (st.requests != req_base)))
    {
        bad = 1;
    }

    if(bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[GPIOD] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[GPIOD] FAIL\n");
    }
}

/* ============================================================
 * regmap（MMIO 寄存器映射）的端到端读数（[REGMAP] 行）
 * @details 判据在 tools/ldrv_gate.py 的 REGMAP 段里逐条对账。用 GPIO1 的
 *          寄存器窗口（0x0209C000，QEMU imx.gpio 32 字节）当被测硬件：
 *          - 同一份代码只换 `base` 就能指向任意片内外设，本层不认识芯片；
 *          - 写 DR → 读回必须一致，update_bits 只动掩码位（读真硬件，
 *            没有寄存器缓存，所以读回值就是硬件当前值）；
 *          - 寄存器号超过 max_register 必须 -EIO（10 = 0x0A > 0x08）；
 *          - devm 走 res[]，release_all 之后 devres_live 回 0。
 *          跑完把 DR 恢复成进来时的值，不污染后续段。
 * ============================================================ */
static void regmap_kv(const char *key, int32 value)
{
    ARKRTOS_CONSOLE_PRINTF("[REGMAP] %s%c", key, '=');
    if(value < 0)
    {
        ARKRTOS_CONSOLE_PRINTF("%c%lu", '-', (unsigned long)((uint32)(-value)));
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("%lu", (unsigned long)((uint32)value));
    }
    ARKRTOS_CONSOLE_PRINTF("%c", '\n');
}

static void regmap_demo(void)
{
    uint32 *base = (uint32 *)0x0209C000u;   /* GPIO1 DR/GDIR/PSR：读走 readl */
    struct regmap_config cfg = { 0 };
    struct regmap *m;
    struct device dev = { 0 };
    unsigned int old_dr = 0u;
    unsigned int v = 0u;
    int32 rc;
    int32 bad = 0;

    cfg.name = "gpio1-regmap";
    cfg.reg_bits = 32;
    cfg.val_bits = 32;
    cfg.max_register = 0x08u;   /* DR(0x00) / GDIR(0x04) / PSR(0x08) */

    m = regmap_init_mmio((struct device *)0, (void __iomem *)base, &cfg);
    regmap_kv("init_err", IS_ERR(m) ? (int32)PTR_ERR(m) : 0);
    if(IS_ERR(m))
    {
        ARKRTOS_CONSOLE_PRINTF("[REGMAP] FAIL\n");
        return;
    }

    /* 用 GDIR（0x04）当被测寄存器：QEMU 的 imx.gpio 里 GDIR 是纯读写状态
     * 寄存器，而 DR 读回会被 GDIR/PSR 混算（输入脚读回 PSR），不适合当
     * "写什么读什么"的探针。写后恢复，不改变后续段的引脚方向账本。 */
    rc = regmap_read(m, 0x04u, &old_dr);
    regmap_kv("read_gdir", rc);
    if(rc != 0) { bad = 1; }

    /* 写 GDIR 的 bit5 → 读回一致（写穿透，没有寄存器缓存） */
    rc = regmap_write(m, 0x04u, old_dr | 0x20u);
    regmap_kv("write_bit5", rc);
    if(rc != 0) { bad = 1; }
    rc = regmap_read(m, 0x04u, &v);
    regmap_kv("gdir_bit5_set", (int32)(v & 0x20u));
    if((rc != 0) || ((v & 0x20u) == 0u)) { bad = 1; }

    /* update_bits 清掉 bit5，其余位不动 */
    rc = regmap_update_bits(m, 0x04u, 0x20u, 0u);
    regmap_kv("update_clr", rc);
    if(rc != 0) { bad = 1; }
    rc = regmap_read(m, 0x04u, &v);
    regmap_kv("gdir_bit5_clr", (int32)(v & 0x20u));
    if((rc != 0) || ((v & 0x20u) != 0u)) { bad = 1; }

    /* 越界：寄存器号 0x10 > max_register 0x08 → -EIO */
    rc = regmap_read(m, 0x10u, &v);
    regmap_kv("oob", rc);
    if(rc != -5) { bad = 1; }

    /* 恢复 GDIR */
    (void)regmap_write(m, 0x04u, (unsigned int)old_dr);
    regmap_exit(m);

    /* devm：登记进 res[]，release_all 后 devres_live 回 0 */
    dev.init_name = "regmap-demo";
    m = devm_regmap_init_mmio(&dev, (void __iomem *)base, &cfg);
    regmap_kv("devm_err", IS_ERR(m) ? (int32)PTR_ERR(m) : 0);
    if(IS_ERR(m)) { bad = 1; }
    regmap_kv("devm_used", (int32)arkrtos_ldrv_devres_used(&dev));
    arkrtos_ldrv_devres_release_all(&dev);
    regmap_kv("devm_after", (int32)arkrtos_ldrv_devres_used(&dev));
    if(arkrtos_ldrv_devres_used(&dev) != 0u) { bad = 1; }

    if(bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[REGMAP] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[REGMAP] FAIL\n");
    }
}

/* ============================================================
 * pinctrl 的端到端读数（[PINCTRL] 行）
 * @details 内核侧 pinctrl 只管「状态名」，真正写 IOMUX 的是板级回调。这里
 *          把两段都验掉：
 *          - 没有注册板级回调时 `pinctrl_select_state()` 必须 `-ENOTSUP`
 *            （不假装引脚已复用）；
 *          - 注册回调后，回调收到的正是 `pinctrl-names` 里的名字；
 *          - 状态名只从静态 `device_node` 的 `pinctrl-names`（NUL 分隔）来；
 *          - devm 走 `res[]`，显式 put 会摘掉自己的登记。
 *          QEMU 不建模 IOMUXC（0x020E0000），所以这里的回调只记录状态名、
 *          不写复用寄存器 —— 真机上板级的 apply 才动 IOMUX，内核核心一行不改。
 * ============================================================ */
static const char s_pnc_names[] = "default\0sleep";   /* 14 B，含末尾 NUL */
static const struct ldrv_property s_pnc_props[] = {
    { "pinctrl-names", (u32)sizeof(s_pnc_names), s_pnc_names },
    { 0, 0u, 0 }
};
static const struct device_node s_pnc_np = {
    "pinctrl-demo", "ark,pinctrl-demo", s_pnc_props, 1u, 0u
};

static uint32 s_pnc_calls;
static uint32 s_pnc_last_is_default;
static uint32 s_pnc_last_is_sleep;

/* freestanding：没有 strcmp，自己比（只比 ASCII 名，够了）。 */
static uint32 pnc_name_is(const char *a, const char *b)
{
    while((*a != '\0') && (*a == *b))
    {
        a++;
        b++;
    }
    return (uint32)((*a == '\0') && (*b == '\0'));
}

static int pnc_demo_apply(struct device *dev, const char *state)
{
    (void)dev;
    s_pnc_calls++;
    s_pnc_last_is_default = pnc_name_is(state, "default");
    s_pnc_last_is_sleep = pnc_name_is(state, "sleep");
    return 0;
}

static void pinctrl_kv(const char *key, int32 value)
{
    ARKRTOS_CONSOLE_PRINTF("[PINCTRL] %s%c", key, '=');
    if(value < 0)
    {
        ARKRTOS_CONSOLE_PRINTF("%c%lu", '-', (unsigned long)((uint32)(-value)));
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("%lu", (unsigned long)((uint32)value));
    }
    ARKRTOS_CONSOLE_PRINTF("%c", '\n');
}

static void pinctrl_demo(void)
{
    struct device dev = { 0 };
    struct pinctrl *p;
    struct pinctrl *dm;
    struct pinctrl_state *st_def;
    struct pinctrl_state *st_slp;
    int32 bad = 0;
    int32 rc;
    int32 hook_def;
    int32 hook_slp;

    dev.init_name = "pinctrl-demo";
    dev.of_node = &s_pnc_np;

    p = pinctrl_get(&dev);
    pinctrl_kv("get_err", IS_ERR(p) ? (int32)PTR_ERR(p) : 0);
    if(IS_ERR(p))
    {
        ARKRTOS_CONSOLE_PRINTF("[PINCTRL] FAIL\n");
        return;
    }
    st_def = pinctrl_lookup_state(p, "default");
    st_slp = pinctrl_lookup_state(p, "sleep");
    pinctrl_kv("lookup_default", IS_ERR(st_def) ? (int32)PTR_ERR(st_def) : 0);
    pinctrl_kv("lookup_sleep", IS_ERR(st_slp) ? (int32)PTR_ERR(st_slp) : 0);
    if(IS_ERR(st_def) || IS_ERR(st_slp))
    {
        bad |= 1;
    }
    pinctrl_kv("lookup_nope", (int32)PTR_ERR(pinctrl_lookup_state(p, "nope")));

    /* 没有板级回调：必须明确不支持，而不是静默成功 */
    rc = pinctrl_select_state(p, st_def);
    pinctrl_kv("select_nohook", rc);
    if(rc != -95)
    {
        bad |= 2;
    }

    /* 装上板级回调（真机上是 IOMUX 写寄存器；这里只记录状态名）。
     * 注意：s_pnc_last_is_* 每次回调都会重写，所以每个状态的结果必须
     * 在「紧随其后的那次 select」之后立刻捕获，不能留到最后再判。 */
    arkrtos_ldrv_pinctrl_set_apply(pnc_demo_apply);
    s_pnc_calls = 0u;
    rc = pinctrl_select_state(p, st_def);
    hook_def = (int32)s_pnc_last_is_default;
    pinctrl_kv("apply_default", rc);
    pinctrl_kv("hook_default", hook_def);
    rc = pinctrl_select_state(p, st_slp);
    hook_slp = (int32)s_pnc_last_is_sleep;
    pinctrl_kv("apply_sleep", rc);
    pinctrl_kv("hook_sleep", hook_slp);
    pinctrl_kv("hook_calls", (int32)s_pnc_calls);
    if((s_pnc_calls != 2u) || (hook_def == 0) || (hook_slp == 0) ||
       (rc != 0))
    {
        bad |= 4;
    }
    pinctrl_put(p);

    /* devm：登记进 res[]，显式 put 摘掉登记，release_all 收尾 */
    dm = devm_pinctrl_get(&dev);
    pinctrl_kv("devm_err", IS_ERR(dm) ? (int32)PTR_ERR(dm) : 0);
    pinctrl_kv("devm_used", (int32)arkrtos_ldrv_devres_used(&dev));
    devm_pinctrl_put(dm);
    pinctrl_kv("devm_after_put", (int32)arkrtos_ldrv_devres_used(&dev));
    if(IS_ERR(dm) || (arkrtos_ldrv_devres_used(&dev) != 0u))
    {
        bad |= 8;
    }
    arkrtos_ldrv_pinctrl_set_apply((arkrtos_ldrv_pinctrl_apply_fn)0);

    if(bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[PINCTRL] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[PINCTRL] FAIL\n");
    }
}

/* ============================================================
 * DMA 的端到端读数（[DMA] 行）
 * @details 这一层**不假设**恒等映射，也不替板级决定缓存策略：分配与 cache
 *          维护全部由板级 `struct arkrtos_ldrv_dma_ops` 负责。QEMU 不建模任何
 *          DMA 控制器，所以这里装一份「identity 映射 + 记账」的板级 ops，验证：
 *          - 没有 ops 时 alloc/map **响亮失败**（不假装可用）；
 *          - 有 ops 时方向与参数原样透传、identity 地址成立、sync 的 to_cpu
 *            方向对；dmam 走设备自己的 DMA 登记表并正确收尾。
 *          真机上板级 ops 里做 dcache clean/invalidate 并返回真实总线地址，
 *          内核核心一行不改。
 * ============================================================ */
static unsigned char s_dma_demo_buf[32];
static u32 s_dma_demo_frees;
static u32 s_dma_demo_sync_dev;
static u32 s_dma_demo_sync_cpu;
static u32 s_dma_demo_unmaps;
static u32 s_sg_maps;
static int s_dma_demo_dir;

static void *dma_demo_alloc(struct device *dev, arkrtos_uptr_t size,
                            dma_addr_t *handle)
{
    (void)dev;
    if (size > (arkrtos_uptr_t)sizeof(s_dma_demo_buf))
    {
        return (void *)0;
    }
    *handle = (dma_addr_t)(arkrtos_uptr_t)s_dma_demo_buf;
    return s_dma_demo_buf;
}

static void dma_demo_free(struct device *dev, arkrtos_uptr_t size, void *cpu,
                          dma_addr_t handle)
{
    (void)dev;
    (void)size;
    (void)handle;
    if (cpu == (void *)s_dma_demo_buf)
    {
        s_dma_demo_frees++;
    }
}

static dma_addr_t dma_demo_map(struct device *dev, void *cpu,
                               arkrtos_uptr_t size, int dir)
{
    (void)dev;
    if ((size == 0u) || (size > (arkrtos_uptr_t)sizeof(s_dma_demo_buf)))
    {
        return DMA_MAPPING_ERROR;
    }
    s_dma_demo_dir = dir;
    s_sg_maps++;
    return (dma_addr_t)(arkrtos_uptr_t)cpu;
}

static void dma_demo_unmap(struct device *dev, dma_addr_t addr,
                           arkrtos_uptr_t size, int dir)
{
    (void)dev;
    (void)addr;
    (void)size;
    (void)dir;
    s_dma_demo_unmaps++;
}

static void dma_demo_sync(struct device *dev, dma_addr_t addr,
                          arkrtos_uptr_t size, int dir, int to_cpu)
{
    (void)dev;
    (void)addr;
    (void)size;
    (void)dir;
    if (to_cpu)
    {
        s_dma_demo_sync_cpu++;
    }
    else
    {
        s_dma_demo_sync_dev++;
    }
}

static const struct arkrtos_ldrv_dma_ops s_dma_demo_ops = {
    dma_demo_alloc, dma_demo_free, dma_demo_map, dma_demo_unmap, dma_demo_sync
};

static void dma_kv(const char *key, int32 value)
{
    ARKRTOS_CONSOLE_PRINTF("[DMA] %s%c", key, '=');
    if(value < 0)
    {
        ARKRTOS_CONSOLE_PRINTF("%c%lu", '-', (unsigned long)((uint32)(-value)));
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("%lu", (unsigned long)((uint32)value));
    }
    ARKRTOS_CONSOLE_PRINTF("%c", '\n');
}

static void dma_demo(void)
{
    struct device dev = { 0 };
    const struct arkrtos_ldrv_dma_ops *prev;
    dma_addr_t h;
    void *cpu;
    int32 bad = 0;

    dev.init_name = "dma-demo";

    /* ① 没有板级 ops：必须响亮失败 */
    prev = arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);
    dma_kv("ops_prev_null", (prev == (const struct arkrtos_ldrv_dma_ops *)0) ? 1 : 0);
    if(prev != (const struct arkrtos_ldrv_dma_ops *)0)
    {
        bad |= 1;
    }
    h = (dma_addr_t)1;
    cpu = dma_alloc_coherent(&dev, 16u, &h, GFP_KERNEL);
    dma_kv("noops_alloc_null", (cpu == (void *)0) ? 1 : 0);
    if((cpu != (void *)0) || (h != DMA_MAPPING_ERROR))
    {
        bad |= 2;
    }
    dma_kv("noops_map_err",
           (dma_map_single(&dev, s_dma_demo_buf, 8u, DMA_TO_DEVICE) ==
            DMA_MAPPING_ERROR) ? 1 : 0);
    if(dma_map_single(&dev, s_dma_demo_buf, 8u, DMA_TO_DEVICE) !=
       DMA_MAPPING_ERROR)
    {
        bad |= 4;
    }

    /* ② 装上 identity 板级 ops */
    (void)arkrtos_ldrv_dma_set_ops(&s_dma_demo_ops);
    h = (dma_addr_t)0;
    cpu = dma_alloc_coherent(&dev, 32u, &h, GFP_KERNEL);
    dma_kv("alloc_err", (cpu == (void *)0) ? 1 : 0);
    dma_kv("handle_identity",
           (h == (dma_addr_t)(arkrtos_uptr_t)s_dma_demo_buf) ? 1 : 0);
    if((cpu != (void *)s_dma_demo_buf) ||
       (h != (dma_addr_t)(arkrtos_uptr_t)s_dma_demo_buf))
    {
        bad |= 8;
    }
    dma_kv("map_identity",
           (dma_map_single(&dev, s_dma_demo_buf, 8u, DMA_TO_DEVICE) ==
            (dma_addr_t)(arkrtos_uptr_t)s_dma_demo_buf) ? 1 : 0);
    dma_kv("dir_to_device", (int32)s_dma_demo_dir);
    if(s_dma_demo_dir != (int)DMA_TO_DEVICE)
    {
        bad |= 16;
    }

    s_dma_demo_sync_dev = 0u;
    s_dma_demo_sync_cpu = 0u;
    dma_sync_single_for_device(&dev, (dma_addr_t)(arkrtos_uptr_t)s_dma_demo_buf,
                               8u, DMA_TO_DEVICE);
    dma_sync_single_for_cpu(&dev, (dma_addr_t)(arkrtos_uptr_t)s_dma_demo_buf,
                            8u, DMA_FROM_DEVICE);
    s_dma_demo_unmaps = 0u;
    dma_unmap_single(&dev, (dma_addr_t)(arkrtos_uptr_t)s_dma_demo_buf, 8u,
                     DMA_TO_DEVICE);
    dma_kv("sync_dev", (int32)s_dma_demo_sync_dev);
    dma_kv("sync_cpu", (int32)s_dma_demo_sync_cpu);
    dma_kv("unmap", (int32)s_dma_demo_unmaps);
    if((s_dma_demo_sync_dev != 1u) || (s_dma_demo_sync_cpu != 1u) ||
       (s_dma_demo_unmaps != 1u))
    {
        bad |= 32;
    }
    dma_free_coherent(&dev, 32u, cpu, h);

    /* ③ dmam：设备自己的登记表（上限 2），表满明确失败并把块退回 */
    s_dma_demo_frees = 0u;
    cpu = dmam_alloc_coherent(&dev, 32u, &h, GFP_KERNEL);
    dma_kv("dmam_used", (int32)arkrtos_ldrv_devres_dma_used(&dev));
    (void)dmam_alloc_coherent(&dev, 32u, &h, GFP_KERNEL);
    dma_kv("dmam_full_err",
           (dmam_alloc_coherent(&dev, 32u, &h, GFP_KERNEL) == (void *)0) ? 1 : 0);
    if((arkrtos_ldrv_devres_dma_used(&dev) != 2u) || (s_dma_demo_frees != 1u))
    {
        bad |= 64;
    }
    dmam_free_coherent(&dev, 32u, cpu, (dma_addr_t)(arkrtos_uptr_t)s_dma_demo_buf);
    dma_kv("dmam_after", (int32)arkrtos_ldrv_devres_dma_used(&dev));
    if(arkrtos_ldrv_devres_dma_used(&dev) != 1u)
    {
        bad |= 128;
    }
    arkrtos_ldrv_devres_release_all(&dev);

    /* 掩码：没有 dma_mask 指针 -> -EIO（Linux 同口径）；挂上指针后 0 才是
     * -EINVAL。两个读数分开打，别让「设备没有地址宽」被当成「参数没给」。 */
    dma_kv("mask_noptr", dma_set_mask(&dev, DMA_BIT_MASK(32)));
    if(dma_set_mask(&dev, DMA_BIT_MASK(32)) != -EIO)
    {
        bad |= 512;
    }
    dev.dma_mask = &dev.dma_mask_store;
    dma_kv("mask_bad", dma_set_mask(&dev, (u64)0));
    if(dma_set_mask(&dev, (u64)0) != -EINVAL)
    {
        bad |= 256;
    }
    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);

    if(bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[DMA] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[DMA] FAIL\n");
    }
}

/** 期望值比对：打印读数，不符就记坏（最后一行据此判 PASS/FAIL）。 */
static void gext_kv(const char *pfx, const char *key, int32 value);

static int32 s_sg_bad;

static void sg_expect(const char *key, int32 got, int32 want)
{
    gext_kv("SG", key, got);
    if(got != want)
    {
        s_sg_bad = 1;
    }
}

/* ============================================================
 * scatterlist 多段映射的端到端读数（[SG] 行）
 * @details 一张三段表（段 0/1 有内容、段 2 空）走同一份 identity 板级 ops，
 *          对账四件事：① 末项标记与 sg_virt 的段内偏移；② 逐段派发、空段不派发、
 *          dma_address 带段偏移；③ sync/unmap 只动已映射段；④ 坏表（超板级
 *          上限的段）整表回卷 —— 已映射的段解掉、一条都不留在设备侧。
 * ============================================================ */
static void sg_demo(void)
{
    static struct scatterlist sg[3];
    struct device dev = { 0 };
    int32 n;
    u32 maps;
    u32 unmaps;

    dev.init_name = "sg-demo";
    (void)arkrtos_ldrv_dma_set_ops(&s_dma_demo_ops);
    s_sg_bad = 0;

    sg_init_table(sg, 3u);
    sg_set_buf(&sg[0], s_dma_demo_buf, 8u);
    sg_set_buf(&sg[1], s_dma_demo_buf, 8u);
    sg[1].offset = 8u;                     /* 段内偏移必须进 sg_virt 与映射地址 */

    sg_expect("nents", (int32)sg_nents(sg), 3);
    sg_expect("last", sg_is_last(&sg[2]) ? 1 : 0, 1);
    sg_expect("next_null", (sg_next(&sg[2]) == (struct scatterlist *)0) ? 1 : 0, 1);
    sg_expect("virt_off",
              (sg_virt(&sg[1]) == (void *)(s_dma_demo_buf + 8)) ? 1 : 0, 1);
    sg_expect("empty_len", (int32)sg[2].length, 0);

    s_sg_maps = 0u;
    s_dma_demo_sync_dev = 0u;
    s_dma_demo_sync_cpu = 0u;
    s_dma_demo_unmaps = 0u;
    n = dma_map_sg(&dev, sg, 3, DMA_TO_DEVICE);
    maps = s_sg_maps;
    sg_expect("map", n, 3);
    sg_expect("maps", (int32)maps, 2);
    sg_expect("addr0",
              (sg_dma_address(&sg[0]) ==
               (dma_addr_t)(arkrtos_uptr_t)s_dma_demo_buf) ? 1 : 0, 1);
    sg_expect("addr1",
              (sg_dma_address(&sg[1]) ==
               (dma_addr_t)(arkrtos_uptr_t)(s_dma_demo_buf + 8)) ? 1 : 0, 1);
    sg_expect("len0", (int32)sg_dma_len(&sg[0]), 8);
    sg_expect("len2", (int32)sg_dma_len(&sg[2]), 0);

    dma_sync_sg_for_device(&dev, sg, 3, DMA_TO_DEVICE);
    dma_sync_sg_for_cpu(&dev, sg, 3, DMA_FROM_DEVICE);
    sg_expect("sync_dev", (int32)s_dma_demo_sync_dev, 2);
    sg_expect("sync_cpu", (int32)s_dma_demo_sync_cpu, 2);
    dma_unmap_sg(&dev, sg, 3, DMA_TO_DEVICE);
    sg_expect("unmap", (int32)s_dma_demo_unmaps, 2);

    /* 坏表：第二段 64 字节超出板级上限 -> 整表回卷 */
    sg_init_table(sg, 3u);
    sg_set_buf(&sg[0], s_dma_demo_buf, 8u);
    sg_set_buf(&sg[1], s_dma_demo_buf, 64u);
    s_dma_demo_unmaps = 0u;
    n = dma_map_sg(&dev, sg, 3, DMA_TO_DEVICE);
    unmaps = s_dma_demo_unmaps;
    sg_expect("rollback", n, 0);
    sg_expect("rollback_unmap", (int32)unmaps, 1);
    sg_expect("left", (int32)sg_dma_len(&sg[0]), 0);

    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);
    if(s_sg_bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[SG] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[SG] FAIL\n");
    }
}

/* ============================================================
 * dma_pool 定长块池的端到端读数（[DMAPOOL] 行）
 * @details 块仍然由板级 `alloc_coherent` 一块一块给（这里是一份只给两块、
 *          记账 free 的 identity 板级 ops），池只做「对齐/边界挑偏移 + 空闲表
 *          复用 + 销毁整体退回」。对账五件事：① create 不预分配；② 对齐在块内
 *          算死；③ 复用不回头找板级、total 不涨；④ 活跃块下 destroy 回 -EBUSY
 *          且一块不放；⑤ 边界池挑出的块不跨窗口；没 ops 时 alloc 响亮失败。
 * ============================================================ */
static unsigned char s_pool_demo_mem[2][96];
static u32 s_pool_demo_allocs;
static u32 s_pool_demo_frees;
static dma_addr_t s_pool_demo_base;

static void *pool_demo_alloc(struct device *dev, arkrtos_uptr_t size,
                             dma_addr_t *handle)
{
    u32 i;

    (void)dev;
    if ((size > (arkrtos_uptr_t)sizeof(s_pool_demo_mem[0])) ||
        (s_pool_demo_allocs >= 2u))
    {
        *handle = DMA_MAPPING_ERROR;
        return (void *)0;
    }
    i = s_pool_demo_allocs++;
    *handle = s_pool_demo_base + (dma_addr_t)(i * 0x100u);
    return s_pool_demo_mem[i];
}

static void pool_demo_free(struct device *dev, arkrtos_uptr_t size, void *cpu,
                           dma_addr_t handle)
{
    u32 i;

    (void)dev;
    (void)size;
    (void)handle;
    for (i = 0u; i < 2u; i++)
    {
        if ((void *)s_pool_demo_mem[i] == cpu)
        {
            s_pool_demo_frees++;
            return;
        }
    }
}

static dma_addr_t pool_demo_map(struct device *dev, void *cpu,
                                arkrtos_uptr_t size, int dir)
{
    (void)dev;
    (void)size;
    (void)dir;
    return (dma_addr_t)(arkrtos_uptr_t)cpu;
}

static void pool_demo_unmap(struct device *dev, dma_addr_t addr,
                            arkrtos_uptr_t size, int dir)
{
    (void)dev;
    (void)addr;
    (void)size;
    (void)dir;
}

static void pool_demo_sync(struct device *dev, dma_addr_t addr,
                           arkrtos_uptr_t size, int dir, int to_cpu)
{
    (void)dev;
    (void)addr;
    (void)size;
    (void)dir;
    (void)to_cpu;
}

static const struct arkrtos_ldrv_dma_ops s_pool_demo_ops = {
    pool_demo_alloc, pool_demo_free, pool_demo_map, pool_demo_unmap,
    pool_demo_sync
};

static int32 s_pool_bad;

static int32 s_mask_bad;

static void mask_kv(const char *key, int32 got, int32 want)
{
    gext_kv("DMAMASK", key, got);
    if(got != want)
    {
        s_mask_bad = 1;
    }
}

static void pool_kv(const char *key, int32 got, int32 want)
{
    gext_kv("DMAPOOL", key, got);
    if(got != want)
    {
        s_pool_bad = 1;
    }
}

static void dma_pool_demo(void)
{
    struct device dev = { 0 };
    struct dma_pool *p;
    void *a;
    void *b;
    void *c;
    dma_addr_t ha = DMA_MAPPING_ERROR;
    dma_addr_t hb = DMA_MAPPING_ERROR;
    dma_addr_t hc = DMA_MAPPING_ERROR;

    dev.init_name = "pool-demo";
    s_pool_bad = 0;
    s_pool_demo_allocs = 0u;
    s_pool_demo_frees = 0u;
    s_pool_demo_base = (dma_addr_t)0x1009u;

    /* ① 没有板级 ops：create 仍成功、alloc 响亮失败 */
    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);
    p = dma_pool_create("pnoops", &dev, 16u, 1u, 0u);
    pool_kv("noops_create", (p != (struct dma_pool *)0) ? 1 : 0, 1);
    pool_kv("noops_alloc",
            (dma_pool_alloc(p, GFP_KERNEL, &ha) == (void *)0) ? 1 : 0, 1);
    pool_kv("noops_handle", (ha == DMA_MAPPING_ERROR) ? 1 : 0, 1);
    pool_kv("noops_destroy", dma_pool_destroy(p), 0);

    /* ② 对齐池：create 不预分配，首块 32 对齐 */
    (void)arkrtos_ldrv_dma_set_ops(&s_pool_demo_ops);
    p = dma_pool_create("p32", &dev, 32u, 32u, 0u);
    pool_kv("create", (p != (struct dma_pool *)0) ? 1 : 0, 1);
    pool_kv("create_board_calls", (int32)s_pool_demo_allocs, 0);
    a = dma_pool_alloc(p, GFP_KERNEL, &ha);
    pool_kv("alloc", (a != (void *)0) ? 1 : 0, 1);
    pool_kv("align_ok", ((ha & (dma_addr_t)31u) == 0u) ? 1 : 0, 1);
    pool_kv("dma0", (int32)ha, 0x1020);
    pool_kv("cpu_bump", (a == (void *)(s_pool_demo_mem[0] + 23)) ? 1 : 0, 1);
    pool_kv("total1", (int32)arkrtos_ldrv_dma_pool_total(p), 1);

    b = dma_pool_alloc(p, GFP_KERNEL, &hb);
    pool_kv("total2", (int32)arkrtos_ldrv_dma_pool_total(p), 2);
    pool_kv("board2", (int32)s_pool_demo_allocs, 2);

    /* ③ 复用：free 后再要，不回头找板级 */
    dma_pool_free(p, a, ha);
    c = dma_pool_alloc(p, GFP_KERNEL, &hc);
    pool_kv("reuse", (c == a) ? 1 : 0, 1);
    pool_kv("reuse_dma", (hc == ha) ? 1 : 0, 1);
    pool_kv("reuse_board", (int32)s_pool_demo_allocs, 2);
    pool_kv("reuse_total", (int32)arkrtos_ldrv_dma_pool_total(p), 2);

    /* ④ 活跃块下 destroy：-EBUSY，一块都不放 */
    pool_kv("busy_destroy", dma_pool_destroy(p), -EBUSY);
    pool_kv("busy_live", (int32)arkrtos_ldrv_dma_pool_live(p), 2);
    pool_kv("busy_frees", (int32)s_pool_demo_frees, 0);
    dma_pool_free(p, c, hc);
    dma_pool_free(p, b, hb);
    pool_kv("after_free_live", (int32)arkrtos_ldrv_dma_pool_live(p), 0);
    pool_kv("destroy", dma_pool_destroy(p), 0);
    pool_kv("board_free", (int32)s_pool_demo_frees, 2);

    /* ⑤ 边界池：整块必须落在同一个 32 字节窗口里 */
    s_pool_demo_allocs = 0u;
    s_pool_demo_frees = 0u;
    s_pool_demo_base = (dma_addr_t)0x2019u;
    p = dma_pool_create("p16b32", &dev, 16u, 1u, 32u);
    pool_kv("b_create", (p != (struct dma_pool *)0) ? 1 : 0, 1);
    ha = DMA_MAPPING_ERROR;
    a = dma_pool_alloc(p, GFP_KERNEL, &ha);
    pool_kv("b_alloc", (a != (void *)0) ? 1 : 0, 1);
    pool_kv("b_dma", (int32)ha, 0x2020);
    pool_kv("b_window",
            ((((arkrtos_uptr_t)ha) >> 5) == (((arkrtos_uptr_t)ha + 15u) >> 5)) ? 1 : 0, 1);
    dma_pool_free(p, a, ha);
    pool_kv("b_destroy", dma_pool_destroy(p), 0);

    /* ⑥ 参数关：边界比块小必须当场拒绝 */
    pool_kv("bad_boundary",
            (dma_pool_create("bad", &dev, 16u, 1u, 8u) ==
             (struct dma_pool *)0) ? 1 : 0, 1);

    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);
    if(s_pool_bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[DMAPOOL] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[DMAPOOL] FAIL\n");
    }
}

/* 掩码协商 + dmam 池：设备没有 dma_mask 指针时设置必须 -EIO（Linux 同口径）；
 * 记下的掩码就是 dma_get_required_mask() 的读数；dmam 池在设备卸载时把活跃块
 * 强制退回并计数。读数一律落成布尔比较（32 位掩码放不进 int32 正数）。 */
static void dma_mask_demo(void)
{
    struct device dev = { 0 };
    struct dma_pool *p;
    void *a;
    dma_addr_t ha = DMA_MAPPING_ERROR;

    dev.init_name = "mask-demo";
    s_pool_demo_allocs = 0u;
    s_pool_demo_frees = 0u;
    s_pool_demo_base = (dma_addr_t)0x3009u;

    mask_kv("no_ptr", dma_set_mask(&dev, DMA_BIT_MASK(32)), -EIO);
    mask_kv("unknown", (dma_get_required_mask(&dev) == (u64)0) ? 1 : 0, 1);
    dev.dma_mask = &dev.dma_mask_store;
    mask_kv("zero", dma_set_mask(&dev, (u64)0), -EINVAL);
    mask_kv("set32", dma_set_mask(&dev, DMA_BIT_MASK(32)), 0);
    mask_kv("req32", (dma_get_required_mask(&dev) == DMA_BIT_MASK(32)) ? 1 : 0, 1);
    mask_kv("set24", dma_set_mask(&dev, DMA_BIT_MASK(24)), 0);
    mask_kv("req_never_below32",
            (dma_get_required_mask(&dev) == DMA_BIT_MASK(32)) ? 1 : 0, 1);
    mask_kv("and64", dma_set_mask_and_coherent(&dev, DMA_BIT_MASK(64)), 0);
    mask_kv("req64", (dma_get_required_mask(&dev) == DMA_BIT_MASK(64)) ? 1 : 0, 1);
    mask_kv("and_zero", dma_set_mask_and_coherent(&dev, (u64)0), -EINVAL);
    mask_kv("req_kept", (dma_get_required_mask(&dev) == DMA_BIT_MASK(64)) ? 1 : 0, 1);
    mask_kv("max_seg", (int32)dma_get_max_seg_size(&dev), 0x10000);

    (void)arkrtos_ldrv_dma_set_ops(&s_pool_demo_ops);
    p = dmam_pool_create("dmam", &dev, 16u, 4u, 0u);
    mask_kv("dmam_create", (p != (struct dma_pool *)0) ? 1 : 0, 1);
    mask_kv("dmam_reg", (int32)dev.res_pool_used, 1);
    a = dma_pool_alloc(p, GFP_KERNEL, &ha);
    mask_kv("dmam_alloc", (a != (void *)0) ? 1 : 0, 1);
    mask_kv("dmam_busy", dma_pool_destroy(p), -EBUSY);
    mask_kv("dmam_forced0", (int32)arkrtos_ldrv_dma_pool_forced(), 0);
    arkrtos_ldrv_devres_release_all(&dev);
    mask_kv("dmam_release_reg", (int32)dev.res_pool_used, 0);
    mask_kv("dmam_release_forced", (int32)arkrtos_ldrv_dma_pool_forced(), 1);
    mask_kv("dmam_release_free", (int32)s_pool_demo_frees, 1);
    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);

    if(s_mask_bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[DMAMASK] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[DMAMASK] FAIL\n");
    }
}

/* ============================================================
 * 时钟层的端到端读数（[CLK] 行）
 * @details 两段对照：
 *          - **没有板级 ops**：句柄照发（Linux 驱动用 IS_ERR 判），但速率回 0
 *            （=不知道）、设频/取整一律 -ENOTSUP —— 不编频率；
 *          - **装上 demo 板级 ops**：速率由板级给 24 MHz，`clk_set_rate()` 真的
 *            派发到板级并回读新速率，`clk_round_rate()` 按 16 Hz 取整。
 *          另外验证：同一 (dev,id) 复用句柄、prepare/enable 深度、以及
 *          "多 unprepare / 多 disable" 只进账本（`unbalanced`）不改状态。
 * ============================================================ */
static int32 s_clk_bad;
static uint32 s_clk_demo_rate = 24000000u;
static uint32 s_clk_demo_set_hz;
static uint32 s_clk_demo_set_calls;

static void clk_kv(const char *key, int32 got, int32 want)
{
    gext_kv("CLK", key, got);
    if(got != want)
    {
        s_clk_bad = 1;
    }
}

static int32 clk_demo_streq(const char *a, const char *b)
{
    uint32 i = 0u;

    while((a[i] != '\0') && (b[i] != '\0'))
    {
        if(a[i] != b[i])
        {
            return 0;
        }
        i++;
    }
    return (a[i] == b[i]) ? 1 : 0;
}

static uint32 clk_demo_get_rate(struct device *dev, const char *id)
{
    (void)dev;
    if((id != (const char *)0) && (clk_demo_streq(id, "gpio") != 0))
    {
        return s_clk_demo_rate;
    }
    return 0u;   /* 本板不认识的时钟：0 = 不知道 */
}

static int32 clk_demo_set_rate(struct device *dev, const char *id, uint32 hz)
{
    (void)dev;
    (void)id;
    s_clk_demo_set_calls++;
    s_clk_demo_set_hz = hz;
    s_clk_demo_rate = hz;
    return 0;
}

static int32 clk_demo_round_rate(struct device *dev, const char *id, uint32 hz,
                                 uint32 *out)
{
    (void)dev;
    (void)id;
    *out = (hz + 15u) & ~15u;   /* 演示板：按 16 Hz 取整 */
    return 0;
}

static const struct arkrtos_ldrv_clk_ops s_clk_demo_ops = {
    clk_demo_get_rate, clk_demo_set_rate, clk_demo_round_rate
};

static void clk_demo(void)
{
    struct device dev = { 0 };
    struct clk *c;
    struct clk *c2;
    arkrtos_ldrv_clk_stats_t st0;
    arkrtos_ldrv_clk_stats_t st1;

    dev.init_name = "clk-demo";
    s_clk_bad = 0;
    s_clk_demo_rate = 24000000u;
    s_clk_demo_set_hz = 0u;
    s_clk_demo_set_calls = 0u;

    /* ① 没有板级 ops：句柄照发，频率"不知道"，设频/取整响亮失败 */
    (void)arkrtos_ldrv_clk_set_ops((const struct arkrtos_ldrv_clk_ops *)0);
    c = clk_get(&dev, "gpio");
    clk_kv("noops_get", ((c != (struct clk *)0) && (IS_ERR(c) == 0)) ? 1 : 0, 1);
    clk_kv("noops_rate", (int32)clk_get_rate(c), 0);
    clk_kv("noops_set", clk_set_rate(c, 48000000u), -ENOTSUP);
    clk_kv("noops_round", clk_round_rate(c, 1000u), -ENOTSUP);
    clk_kv("name_ok", (clk_demo_streq(clk_get_name(c), "gpio") != 0) ? 1 : 0, 1);
    clk_kv("same", (clk_get(&dev, "gpio") == c) ? 1 : 0, 1);

    /* ② prepare/enable 深度；不平衡只进账本 */
    clk_kv("prep", clk_prepare_enable(c), 0);
    clk_kv("enabled1", clk_is_enabled(c), 1);
    clk_disable(c);
    clk_kv("enabled0", clk_is_enabled(c), 0);
    (void)arkrtos_ldrv_clk_stats(&st0);
    clk_disable(c);       /* 多关一次 */
    clk_unprepare(c);
    clk_unprepare(c);     /* 多 unprepare 一次 */
    (void)arkrtos_ldrv_clk_stats(&st1);
    clk_kv("unbal", (int32)(st1.unbalanced - st0.unbalanced), 2);

    /* ③ 装板级 ops：速率/设频/取整都走板级 */
    (void)arkrtos_ldrv_clk_set_ops(&s_clk_demo_ops);
    clk_kv("rate", (int32)clk_get_rate(c), 24000000);
    clk_kv("set", clk_set_rate(c, 48000000u), 0);
    clk_kv("set_calls", (int32)s_clk_demo_set_calls, 1);
    clk_kv("rate_after", (int32)clk_get_rate(c), 48000000);
    clk_kv("round", clk_round_rate(c, 1000u), 1008);

    /* ④ 板级不认识的时钟：rate 0、可选 API 回 NULL（不是错误） */
    c2 = clk_get(&dev, "uart");
    clk_kv("unknown_rate", (int32)clk_get_rate(c2), 0);
    clk_kv("optional_null",
           (devm_clk_get_optional(&dev, "uart") == (struct clk *)0) ? 1 : 0, 1);

    /* ⑤ devm 登记：卸载时自动 put，引用归零后槽位可复用 */
    (void)devm_clk_get(&dev, "gpio");
    clk_kv("devm_rows", (int32)dev.res_clk_used, 1);
    arkrtos_ldrv_devres_release_all(&dev);
    clk_kv("devm_after", (int32)dev.res_clk_used, 0);

    clk_put(c2);
    clk_put(c);
    (void)arkrtos_ldrv_clk_set_ops((const struct arkrtos_ldrv_clk_ops *)0);

    if(s_clk_bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[CLK] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[CLK] FAIL\n");
    }
}

/* ============================================================
 * sysfs 属性表的端到端读数（[SYSFS] 行）
 * @details 本层没有 `/sys` 文件系统，验的是**表的语义**，也就是驱动把
 *          `DEVICE_ATTR_RW()` 那张静态表填对之后能不能被正确理解：
 *          - 登记：同名冲突 `-EEXIST`、空指针 `-EINVAL`、名字装不下
 *            `-ENAMETOOLONG`（截断会让两个属性撞名，所以不截）；
 *          - 分组：`demo.val` 前缀、重复组 `-EEXIST`、摘组只摘自己；
 *          - 派发（本层的 cat/echo）：show 长度与内容、store 返回值传播、
 *            只读属性写 `-EACCES`、只写属性读 `-EACCES`、名字不存在
 *            `-ENOENT`、缓冲太小 `-EINVAL`、短缓冲可见截断；
 *          - 缺 store 的 0644 属性：写必须 `-EIO`，不静默成功；
 *          - `sysfs_emit()` 按 4 KiB 页截断、`sysfs_emit_at()` 越界不写、
 *            `sysfs_streq()` 只容忍一个行尾换行；
 *          - devm：登记一行、重复 `-EEXIST`、卸载回卷；非 devm 属性在卸载
 *            时被强摘并计入 leftover（驱动漏摘的证据，不是静默泄漏）。
 * ============================================================ */
static int32 s_sysfs_bad;
static uint32 s_sysfs_val;
static uint32 s_sysfs_stores;

static void sysfs_kv(const char *key, int32 got, int32 want)
{
    gext_kv("SYSFS", key, got);
    if(got != want)
    {
        s_sysfs_bad = 1;
    }
}

static ssize_t sysval_show(struct device *dev, struct device_attribute *attr,
                              char *buf)
{
    (void)dev;
    (void)attr;
    return sysfs_emit(buf, "%u\n", s_sysfs_val);
}

static ssize_t sysval_store(struct device *dev, struct device_attribute *attr,
                               const char *buf, size_t count)
{
    uint32 v = 0u;
    size_t i;

    (void)dev;
    (void)attr;
    if((count == 0u) || (buf[0] == 'x'))
    {
        return -EINVAL;      /* 坏值：派发层必须把错误原样传回调用者 */
    }
    for(i = 0u; i < count; i++)
    {
        if((buf[i] < '0') || (buf[i] > '9'))
        {
            break;
        }
        v = (v * 10u) + (uint32)(buf[i] - '0');
    }
    s_sysfs_val = v;
    s_sysfs_stores++;
    return (ssize_t)count;
}

static ssize_t syscnt_show(struct device *dev, struct device_attribute *attr,
                              char *buf)
{
    (void)dev;
    (void)attr;
    return sysfs_emit(buf, "%u\n", s_sysfs_stores);
}

static ssize_t syskick_store(struct device *dev, struct device_attribute *attr,
                                const char *buf, size_t count)
{
    (void)dev;
    (void)attr;
    (void)buf;
    s_sysfs_stores++;
    return (ssize_t)count;
}

static DEVICE_ATTR_RW(sysval);
static DEVICE_ATTR_RO(syscnt);
static DEVICE_ATTR_WO(syskick);
/* mode 0644 但没有 store：写必须是 -EIO（Linux 的 dev_attr_store 同口径）。 */
static DEVICE_ATTR(sysbroken, 0644, sysval_show, (ldrv_attr_store_fn)0);
/* 名字装不下表里的 32 字节：建属性要响亮失败，不能截断。 */
static struct device_attribute sysfs_long_attr =
    __ATTR(a_very_long_attribute_name_that_overflows_the_table, 0444,
           sysval_show, (ldrv_attr_store_fn)0);

static struct attribute *sysfs_demo_attrs[] = {
    &dev_attr_sysval.attr,
    &dev_attr_syscnt.attr,
    (struct attribute *)0
};
static const struct attribute_group sysfs_demo_grp = { "demo", sysfs_demo_attrs };

static struct attribute *sysfs_g2_attrs[] = {
    &dev_attr_syskick.attr,
    &dev_attr_sysval.attr,
    (struct attribute *)0
};
static const struct attribute_group sysfs_g2_grp = { "g2", sysfs_g2_attrs };

static void sysfs_demo(void)
{
    static struct device dev;
    static char page[ARK_SYSFS_PAGE_SIZE];
    static char big[ARK_SYSFS_PAGE_SIZE + 64];
    char buf[64];
    int32 n;
    uint32 before;
    uint32 i;

    dev.init_name = "sysfs-demo";
    s_sysfs_bad = 0;
    s_sysfs_val = 0u;
    s_sysfs_stores = 0u;

    /* ① 单个属性：建/计数/名字/重复/空指针/超长名/摘除 */
    sysfs_kv("create", sysfs_create_file(&dev, &dev_attr_sysbroken.attr), 0);
    sysfs_kv("count1", (int32)arkrtos_ldrv_sysfs_count(&dev), 1);
    sysfs_kv("name0",
             (clk_demo_streq(arkrtos_ldrv_sysfs_name(&dev, 0u), "sysbroken") != 0)
                 ? 1 : 0, 1);
    sysfs_kv("dup", sysfs_create_file(&dev, &dev_attr_sysbroken.attr), -EEXIST);
    sysfs_kv("null", sysfs_create_file(&dev, (const struct attribute *)0), -EINVAL);
    sysfs_kv("toolong", sysfs_create_file(&dev, &sysfs_long_attr.attr),
             -ENAMETOOLONG);
    sysfs_remove_file(&dev, &dev_attr_sysbroken.attr);
    sysfs_kv("removed", (int32)arkrtos_ldrv_sysfs_count(&dev), 0);

    /* ② 分组前缀、重复组、只摘自己 */
    sysfs_kv("group", sysfs_create_group(&dev, &sysfs_demo_grp), 0);
    sysfs_kv("gcount", (int32)arkrtos_ldrv_sysfs_count(&dev), 2);
    sysfs_kv("gname0",
             (clk_demo_streq(arkrtos_ldrv_sysfs_name(&dev, 0u), "demo.sysval") != 0)
                 ? 1 : 0, 1);
    sysfs_kv("gname1",
             (clk_demo_streq(arkrtos_ldrv_sysfs_name(&dev, 1u), "demo.syscnt") != 0)
                 ? 1 : 0, 1);
    sysfs_kv("gdup", sysfs_create_group(&dev, &sysfs_demo_grp), -EEXIST);
    sysfs_kv("gdup_count", (int32)arkrtos_ldrv_sysfs_count(&dev), 2);
    sysfs_kv("g2", sysfs_create_group(&dev, &sysfs_g2_grp), 0);
    sysfs_kv("g2count", (int32)arkrtos_ldrv_sysfs_count(&dev), 4);
    sysfs_remove_group(&dev, &sysfs_g2_grp);
    sysfs_kv("g2gone", (int32)arkrtos_ldrv_sysfs_count(&dev), 2);

    /* ③ 按名派发：本层的 cat / echo */
    n = arkrtos_ldrv_sysfs_read(&dev, "demo.sysval", buf, (uint32)sizeof(buf));
    sysfs_kv("read_len", n, 2);
    sysfs_kv("read_zero", (clk_demo_streq(buf, "0\n") != 0) ? 1 : 0, 1);
    sysfs_kv("write", arkrtos_ldrv_sysfs_write(&dev, "demo.sysval", "321", 3u), 3);
    sysfs_kv("wrote_val", (int32)s_sysfs_val, 321);
    n = arkrtos_ldrv_sysfs_read(&dev, "demo.sysval", buf, (uint32)sizeof(buf));
    sysfs_kv("read_back", n, 4);
    sysfs_kv("read_back_val", (clk_demo_streq(buf, "321\n") != 0) ? 1 : 0, 1);
    sysfs_kv("store_err", arkrtos_ldrv_sysfs_write(&dev, "demo.sysval", "x", 1u),
             -EINVAL);
    sysfs_kv("ro_write", arkrtos_ldrv_sysfs_write(&dev, "demo.syscnt", "1", 1u),
             -EACCES);
    sysfs_kv("missing", arkrtos_ldrv_sysfs_read(&dev, "nope", buf,
                                               (uint32)sizeof(buf)), -ENOENT);
    sysfs_kv("small", arkrtos_ldrv_sysfs_read(&dev, "demo.sysval", buf, 1u),
             -EINVAL);
    n = arkrtos_ldrv_sysfs_read(&dev, "demo.sysval", buf, 3u);
    sysfs_kv("trunc_len", n, 2);
    sysfs_kv("trunc_val", (clk_demo_streq(buf, "32") != 0) ? 1 : 0, 1);

    /* 只写属性（顶层建一个）：读必须 -EACCES */
    sysfs_kv("wo_add", device_create_file(&dev, &dev_attr_syskick), 0);
    sysfs_kv("wo_read", arkrtos_ldrv_sysfs_read(&dev, "syskick", buf,
                                               (uint32)sizeof(buf)), -EACCES);
    device_remove_file(&dev, &dev_attr_syskick);

    /* 0644 但缺 store：写 -EIO（不静默成功） */
    sysfs_kv("eio_add", sysfs_create_file(&dev, &dev_attr_sysbroken.attr), 0);
    sysfs_kv("eio_write", arkrtos_ldrv_sysfs_write(&dev, "sysbroken", "1", 1u),
             -EIO);
    sysfs_remove_file(&dev, &dev_attr_sysbroken.attr);

    /* ④ emit / emit_at / streq */
    n = sysfs_emit(page, "%u/%s/%08x", 7u, "abc", 0x20u);
    sysfs_kv("emit_len", n, 14);
    sysfs_kv("emit_val", (clk_demo_streq(page, "7/abc/00000020") != 0) ? 1 : 0, 1);
    for(i = 0u; i < (uint32)(sizeof(big) - 1u); i++)
    {
        big[i] = 'a';
    }
    big[sizeof(big) - 1u] = '\0';
    sysfs_kv("emit_trunc", sysfs_emit(page, "%s", big),
             (int32)(ARK_SYSFS_PAGE_SIZE - 1u));
    sysfs_kv("emit_at_oob",
             sysfs_emit_at(page, (int)ARK_SYSFS_PAGE_SIZE, "x"), 0);
    sysfs_kv("emit_at_neg", sysfs_emit_at(page, -1, "x"), 0);
    sysfs_kv("streq_nl", sysfs_streq("abc", "abc\n") ? 1 : 0, 1);
    sysfs_kv("streq_2nl", sysfs_streq("abc", "abc\n\n") ? 1 : 0, 0);

    /* ⑤ devm 组：登记一行、重复 -EEXIST、卸载回卷 */
    sysfs_remove_group(&dev, &sysfs_demo_grp);
    sysfs_kv("devm_add", devm_device_add_group(&dev, &sysfs_demo_grp), 0);
    sysfs_kv("devm_rows", (int32)dev.res_sysfs_used, 1);
    sysfs_kv("devm_count", (int32)arkrtos_ldrv_sysfs_count(&dev), 2);
    sysfs_kv("devm_dup", devm_device_add_group(&dev, &sysfs_demo_grp), -EEXIST);

    /* ⑥ 非 devm 属性在卸载时被强摘并计数（驱动漏摘的证据） */
    sysfs_kv("leftover_add", sysfs_create_file(&dev, &dev_attr_syscnt.attr), 0);
    before = arkrtos_ldrv_sysfs_leftover();
    arkrtos_ldrv_devres_release_all(&dev);
    sysfs_kv("devm_after", (int32)dev.res_sysfs_used, 0);
    sysfs_kv("teardown_count", (int32)arkrtos_ldrv_sysfs_count(&dev), 0);
    sysfs_kv("leftover", (int32)(arkrtos_ldrv_sysfs_leftover() - before), 1);
    sysfs_kv("after_read", arkrtos_ldrv_sysfs_read(&dev, "syscnt", buf,
                                                  (uint32)sizeof(buf)), -ENOENT);

    if(s_sysfs_bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[SYSFS] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[SYSFS] FAIL\n");
    }
}


/* ============================================================
 * debugfs：调试值表的登记与按名读写（[DBGFS] 行，本层没有 /sys/kernel/debug）
 * @details `debugfs_create_u32("count", 0644, dir, &drv->count)` 这一族把
 *          「名字 + 位宽 + 读写格式」压在一次调用里，驱动不写回调。演示覆盖：
 *          - 目录前缀拼接；重名/外来句柄/父非目录/坏参数分别记账；
 *          - u8..u64 读十进制、x8..x64 读补零十六进制、bool 读 `Y`/`N`；
 *          - 写十进制与 0x 前缀、容忍一个行尾换行、溢出 `-ERANGE`、非法
 *            `-EINVAL`；目录读写 `-EISDIR`、不存在 `-ENOENT`、mode 判权限；
 *          - `debugfs_remove()` 递归摘子项；stats 账本计数。
 * ============================================================ */
static int32 s_dbg_bad;
static u8    s_dbg_u8 = 7u;
static u16   s_dbg_u16 = 0x1234u;
static u32   s_dbg_u32 = 4000000000u;
static u64   s_dbg_u64 = 0x1122334455667788ull;
static u8    s_dbg_x8 = 0xabu;
static u32   s_dbg_x32 = 0xdeadbeefu;
static bool  s_dbg_bool = 1;

static void debugfs_kv(const char *key, int32 got, int32 want)
{
    gext_kv("DBGFS", key, got);
    if(got != want)
    {
        s_dbg_bad = 1;
    }
}

static void debugfs_demo(void)
{
    static char buf[64];
    struct dentry *dir;
    struct dentry *d2;
    struct dentry *v32;
    arkrtos_ldrv_debugfs_stats_t st;
    int32 n;

    s_dbg_bad = 0;

    /* ① 目录、嵌套前缀、重名、外来句柄、父非目录、坏参数 */
    dir = debugfs_create_dir("dbg", (struct dentry *)0);
    debugfs_kv("dir", (dir != (struct dentry *)0) ? 1 : 0, 1);
    debugfs_kv("count1", (int32)arkrtos_ldrv_debugfs_count(), 1);
    debugfs_kv("name0",
               (clk_demo_streq(arkrtos_ldrv_debugfs_name(0u), "dbg") != 0) ? 1 : 0,
               1);
    debugfs_kv("dup",
               (debugfs_create_dir("dbg", (struct dentry *)0) != (struct dentry *)0)
                   ? 1 : 0, 0);
    (void)debugfs_create_u8("u8", 0644, dir, &s_dbg_u8);
    (void)debugfs_create_u16("u16", 0644, dir, &s_dbg_u16);
    v32 = debugfs_create_u32("u32", 0644, dir, &s_dbg_u32);
    (void)debugfs_create_u64("u64", 0644, dir, &s_dbg_u64);
    (void)debugfs_create_x8("x8", 0644, dir, &s_dbg_x8);
    (void)debugfs_create_x32("x32", 0644, dir, &s_dbg_x32);
    (void)debugfs_create_bool("bool", 0644, dir, &s_dbg_bool);
    debugfs_kv("nested_name",
               (clk_demo_streq(arkrtos_ldrv_debugfs_name(1u), "dbg/u8") != 0)
                   ? 1 : 0, 1);
    debugfs_kv("stray",
               (debugfs_create_u32("evil", 0644, (struct dentry *)&st, &s_dbg_u32)
                != (struct dentry *)0) ? 1 : 0, 0);
    debugfs_kv("badparent",
               (debugfs_create_u32("under-val", 0644, v32, &s_dbg_u32)
                != (struct dentry *)0) ? 1 : 0, 0);
    debugfs_kv("badparam",
               (debugfs_create_u32("noval", 0644, dir, (u32 *)0)
                != (struct dentry *)0) ? 1 : 0, 0);

    /* ② 读格式：十进制、补零十六进制、bool Y/N */
    n = arkrtos_ldrv_debugfs_read("dbg/u32", buf, (uint32)sizeof(buf));
    debugfs_kv("u32_len", n, 11);
    debugfs_kv("u32_val", (clk_demo_streq(buf, "4000000000\n") != 0) ? 1 : 0, 1);
    n = arkrtos_ldrv_debugfs_read("dbg/u64", buf, (uint32)sizeof(buf));
    debugfs_kv("u64_len", n, 20);
    debugfs_kv("u64_val",
               (clk_demo_streq(buf, "1234605616436508552\n") != 0) ? 1 : 0, 1);
    n = arkrtos_ldrv_debugfs_read("dbg/x8", buf, (uint32)sizeof(buf));
    debugfs_kv("x8_val", (clk_demo_streq(buf, "ab\n") != 0) ? 1 : 0, 1);
    n = arkrtos_ldrv_debugfs_read("dbg/x32", buf, (uint32)sizeof(buf));
    debugfs_kv("x32_val",
               (clk_demo_streq(buf, "deadbeef\n") != 0) ? 1 : 0, 1);
    n = arkrtos_ldrv_debugfs_read("dbg/bool", buf, (uint32)sizeof(buf));
    debugfs_kv("bool_Y", (clk_demo_streq(buf, "Y\n") != 0) ? 1 : 0, 1);

    /* ③ 写：十进制/0x/换行、溢出、非法、bool */
    debugfs_kv("write", arkrtos_ldrv_debugfs_write("dbg/u32", "123", 3u), 3);
    debugfs_kv("wrote", (int32)s_dbg_u32, 123);
    debugfs_kv("hex_write",
               arkrtos_ldrv_debugfs_write("dbg/u32", "0x10", 4u), 4);
    debugfs_kv("hex_val", (int32)s_dbg_u32, 16);
    debugfs_kv("overflow",
               arkrtos_ldrv_debugfs_write("dbg/u8", "256", 3u), -ERANGE);
    debugfs_kv("invalid",
               arkrtos_ldrv_debugfs_write("dbg/u32", "abc", 3u), -EINVAL);
    debugfs_kv("bool_clear",
               arkrtos_ldrv_debugfs_write("dbg/bool", "n", 1u), 1);
    debugfs_kv("bool_val", (int32)s_dbg_bool, 0);

    /* ④ 目录读写、不存在、权限 */
    debugfs_kv("eisdir",
               arkrtos_ldrv_debugfs_read("dbg", buf, (uint32)sizeof(buf)),
               -EISDIR);
    debugfs_kv("noent",
               arkrtos_ldrv_debugfs_read("dbg/nope", buf,
                                         (uint32)sizeof(buf)), -ENOENT);
    debugfs_kv("missing2",
               arkrtos_ldrv_debugfs_write("dbg/zz", "1", 1u), -ENOENT);

    /* ⑤ 递归摘除 + stats */
    d2 = debugfs_create_dir("sub", dir);
    (void)debugfs_create_u8("leaf", 0644, d2, &s_dbg_u8);
    (void)debugfs_create_dir("deep", d2);
    debugfs_remove(dir);
    debugfs_kv("removed", (int32)arkrtos_ldrv_debugfs_count(), 0);
    debugfs_kv("stats", arkrtos_ldrv_debugfs_stats(&st), 0);
    debugfs_kv("stats_dup", (int32)st.dup, 1);
    debugfs_kv("stats_stray", (int32)st.stray, 1);
    debugfs_kv("stats_badparent", (int32)st.badparent, 1);
    debugfs_kv("stats_badparam", (int32)st.badparam, 1);
    debugfs_kv("stats_eisdir", (int32)st.eisdir, 1);

    if(s_dbg_bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[DBGFS] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[DBGFS] FAIL\n");
    }
}

/* ============================================================
 * dmaengine：框架在内核层、引擎在板级的端到端读数（[DMAENG] 行）
 * @details 演示里的"引擎"是 CPU 拷贝：它只认设备地址（这里按恒等映射当指针
 *          用），和真 DMA 控制器走同一条框架路径 —— 描述符由框架分配、cookie
 *          由框架发号、完成后由引擎调 `arkrtos_ldrv_dmaengine_complete()`
 *          回报，`terminate()` 让板级 `stop()` 停引擎再丢队列。读数覆盖：
 *          无引擎 -> `ERR_PTR(-ENODEV)`、按名取通道、通道独占、无空闲、
 *          从设备配置、memcpy/sg 两条提交路径、完成后的状态与残留量回放、
 *          队列满 `cookie=0`、terminate 后状态 `DMA_ERROR`、start 失败不回调、
 *          描述符表满 `desc_full`、release/注销清账。
 * ============================================================ */
#define DMAENG_CH_MAX ARK_LDRV_DMA_CH_MAX

static int32 s_dmaeng_bad;
static uint32 s_dmaeng_stops;
static uint32 s_dmaeng_configs;
static int32 s_dmaeng_fail_next;
static int32 s_dmaeng_async;      /* 1 = 引擎只记录、等用例回报（模拟异步控制器） */
static arkrtos_ldrv_dma_slave_cfg_t s_dmaeng_cfg;
static uint8 s_dmaeng_src[8];
static uint8 s_dmaeng_dst[16];

static void dmaeng_kv(const char *key, int32 got, int32 want)
{
    gext_kv("DMAENG", key, got);
    if(got != want)
    {
        s_dmaeng_bad = 1;
    }
}

static int32 dmaeng_start(uint32 chan, uint32 cookie,
                          const arkrtos_ldrv_dma_xfer_t *x)
{
    if(s_dmaeng_fail_next > 0)
    {
        s_dmaeng_fail_next--;
        return -EIO;
    }
    if(x->kind == 0)
    {
        uint32 i;

        for(i = 0u; i < x->len; i++)
        {
            ((uint8 *)(void *)x->dst)[i] = ((const uint8 *)(const void *)x->src)[i];
        }
    }
    else
    {
        struct scatterlist *sg = x->sgl;
        arkrtos_uptr_t dst = x->dst;
        uint32 off = 0u;
        uint32 i;

        if(dst == (arkrtos_uptr_t)0)
        {
            dst = (arkrtos_uptr_t)s_dmaeng_cfg.dst_addr;
        }
        for(i = 0u; (i < x->sg_len) && sg; i++)
        {
            const uint8 *p = (const uint8 *)sg_virt(sg);
            uint32 n = sg->length;
            uint32 k;

            for(k = 0u; (k < n) && p; k++)
            {
                ((uint8 *)(void *)(dst + off))[k] = p[k];
            }
            off += n;
            sg = sg_next(sg);
        }
    }
    if(s_dmaeng_async != 0)
    {
        return 0;                     /* 异步控制器：完成由中断路径回报 */
    }
    arkrtos_ldrv_dmaengine_complete(chan, cookie, 0u);
    return 0;
}

static int32 dmaeng_stop(uint32 chan)
{
    (void)chan;
    s_dmaeng_stops++;
    return 0;
}

static int32 dmaeng_config(uint32 chan, const arkrtos_ldrv_dma_slave_cfg_t *cfg)
{
    (void)chan;
    s_dmaeng_cfg = *cfg;
    s_dmaeng_configs++;
    return 0;
}

static const struct arkrtos_ldrv_dmaengine_ops s_dmaeng_ops = {
    dmaeng_start, dmaeng_stop, dmaeng_config
};

static void dmaeng_demo(void)
{
    struct dma_chan *c0;
    struct dma_chan *c1;
    struct dma_chan *c2;
    struct dma_async_tx_descriptor *tx;
    struct dma_tx_state txs;
    struct dma_slave_config cfg;
    arkrtos_ldrv_dmaengine_stats_t st;
    dma_cookie_t cookie;
    dma_cookie_t ck1;
    dma_cookie_t sg_cookie_hold = 0;
    uint32 i;

    s_dmaeng_bad = 0;
    s_dmaeng_stops = 0u;
    s_dmaeng_configs = 0u;
    s_dmaeng_fail_next = 0;
    s_dmaeng_async = 0;
    for(i = 0u; i < 8u; i++)
    {
        s_dmaeng_src[i] = (uint8)(0xa0u + i);
        s_dmaeng_dst[i] = 0u;
    }

    /* ① 无引擎：响亮失败 */
    c0 = dma_request_chan((struct device *)0, "dma0");
    dmaeng_kv("noeng_errno", IS_ERR(c0) ? (int32)PTR_ERR(c0) : 0, -ENODEV);

    /* ② 登记引擎、按名取通道、通道独占、无空闲 */
    dmaeng_kv("register", arkrtos_ldrv_dmaengine_set_engine("dma0", 2u,
                                                            &s_dmaeng_ops), 0);
    c0 = dma_request_chan((struct device *)0, "dma0");
    c1 = dma_request_slave_channel((struct device *)0, (const char *)0);
    dmaeng_kv("req_ok", (!IS_ERR(c0) && !IS_ERR(c1)) ? 1 : 0, 1);
    dmaeng_kv("exclusive", (c0 != c1) ? 1 : 0, 1);
    c2 = dma_request_chan((struct device *)0, (const char *)0);
    dmaeng_kv("nofree_errno", IS_ERR(c2) ? (int32)PTR_ERR(c2) : 0, -ENODEV);

    /* ③ 从设备配置（板级回调拿到 direction/位宽/burst/slave_id） */
    for(i = 0u; i < (uint32)sizeof(cfg); i++)
    {
        ((uint8 *)(void *)&cfg)[i] = 0u;
    }
    cfg.direction = DMA_MEM_TO_MEM;
    cfg.src_addr_width = DMA_SLAVE_BUSWIDTH_1_BYTE;
    cfg.dst_addr_width = DMA_SLAVE_BUSWIDTH_1_BYTE;
    cfg.src_maxburst = 1u;
    cfg.slave_id = 3u;
    dmaeng_kv("config_rc", dmaengine_slave_config(c0, &cfg), 0);
    dmaeng_kv("config_cb", (int32)s_dmaeng_configs, 1);

    /* ④ memcpy 全流程：提交 -> 在途 -> 启动 -> 完成 -> 数据 -> 残留量 */
    tx = dmaengine_prep_dma_memcpy(c0, (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_dst,
                                   (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_src, 4u, 0ul);
    dmaeng_kv("prep_memcpy", (tx != (struct dma_async_tx_descriptor *)0) ? 1 : 0, 1);
    ck1 = dmaengine_submit(tx);
    dmaeng_kv("cookie1", (int32)ck1, 1);
    dmaeng_kv("status_queued", (int32)dmaengine_tx_status(c0, ck1, &txs), 1);
    dma_async_issue_pending(c0);
    dmaeng_kv("status_done", (int32)dmaengine_tx_status(c0, ck1, &txs), 0);
    dmaeng_kv("memcpy_data",
              ((s_dmaeng_dst[0] == 0xa0u) && (s_dmaeng_dst[3] == 0xa3u)) ? 1 : 0, 1);
    dmaeng_kv("residue", (int32)txs.residue, 0);

    /* ⑤ slave_sg：两段拼到配置里的设备地址（框架不替调用方映射段） */
    {
        struct scatterlist sg[2];
        static uint8 sga[3] = { 0x11u, 0x22u, 0x33u };
        static uint8 sgb[2] = { 0x44u, 0x55u };

        for(i = 0u; i < 8u; i++)
        {
            s_dmaeng_dst[i] = 0u;
        }
        sg_init_table(sg, 2u);
        sg_set_buf(&sg[0], sga, 3u);
        sg_set_buf(&sg[1], sgb, 2u);
        cfg.dst_addr = (arkrtos_uptr_t)s_dmaeng_dst;
        (void)dmaengine_slave_config(c0, &cfg);
        tx = dmaengine_prep_slave_sg(c0, sg, 2u, DMA_MEM_TO_MEM, 0ul);
        dmaeng_kv("prep_sg", (tx != (struct dma_async_tx_descriptor *)0) ? 1 : 0, 1);
        cookie = dmaengine_submit(tx);
        sg_cookie_hold = cookie;
        dmaeng_kv("sg_cookie", (int32)cookie, 2);
        dmaeng_kv("sg_residue",
                  (int32)(dmaengine_tx_status(c0, cookie, &txs), txs.residue), 5);
        dma_async_issue_pending(c0);
        dmaeng_kv("sg_status", (int32)dmaengine_tx_status(c0, cookie, &txs), 0);
        dmaeng_kv("sg_data",
                  ((s_dmaeng_dst[0] == 0x11u) && (s_dmaeng_dst[2] == 0x33u) &&
                   (s_dmaeng_dst[3] == 0x44u) && (s_dmaeng_dst[4] == 0x55u) &&
                   (s_dmaeng_dst[5] == 0x00u)) ? 1 : 0, 1);
    }

    /* ⑥ 队列满：第五笔提交必须回 cookie 0，不静默吞掉（这一段的引擎切成
     *    异步模式，好让 ⑦ 的 terminate 真的有在途工作要停）。 */
    s_dmaeng_async = 1;
    for(i = 0u; i < 4u; i++)
    {
        tx = dmaengine_prep_dma_memcpy(c0, (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_dst,
                                       (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_src,
                                       1u, 0ul);
        (void)dmaengine_submit(tx);
    }
    tx = dmaengine_prep_dma_memcpy(c0, (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_dst,
                                   (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_src, 1u, 0ul);
    dmaeng_kv("queue_full", (int32)dmaengine_submit(tx), 0);
    dmaeng_kv("pending4", (int32)arkrtos_ldrv_dmaengine_pending(0u), 4);

    /* ⑦ terminate：板级 stop 被调用、队列丢干净、被丢的 cookie 如实报错 */
    dma_async_issue_pending(c0);
    cookie = sg_cookie_hold + 1;      /* 队里第二笔：会被 terminate 丢掉 */
    dmaeng_kv("terminate_rc", dmaengine_terminate_sync(c0), 0);
    dmaeng_kv("stops", (int32)s_dmaeng_stops, 1);
    dmaeng_kv("pending0", (int32)arkrtos_ldrv_dmaengine_pending(0u), 0);
    dmaeng_kv("terminated_status", (int32)dmaengine_tx_status(c0, cookie, &txs), 3);
    s_dmaeng_async = 0;

    /* ⑧ 引擎 start 失败：不回调、记 start_errors、描述符不留在表里 */
    s_dmaeng_fail_next = 1;
    tx = dmaengine_prep_dma_memcpy(c0, (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_dst,
                                   (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_src, 4u, 0ul);
    cookie = dmaengine_submit(tx);
    dma_async_issue_pending(c0);
    dmaeng_kv("fail_status", (int32)dmaengine_tx_status(c0, cookie, &txs), 3);
    dmaeng_kv("fail_pending", (int32)arkrtos_ldrv_dmaengine_pending(0u), 0);
    dmaeng_kv("stats_start_errors", arkrtos_ldrv_dmaengine_stats(&st) == 0 ?
              (int32)st.start_errors : -1, 1);

    /* ⑨ 描述符表满：16 条预满后第 17 条回 NULL，terminate 全部收回 */
    {
        struct dma_async_tx_descriptor *t[ARK_LDRV_DMA_DESC_MAX + 1];
        uint32 got = 0u;

        for(i = 0u; i < (ARK_LDRV_DMA_DESC_MAX + 1u); i++)
        {
            t[i] = dmaengine_prep_dma_memcpy(c0,
                    (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_dst,
                    (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_src, 1u, 0ul);
            if(t[i])
            {
                got++;
            }
        }
        dmaeng_kv("desc_max", (int32)got, (int32)ARK_LDRV_DMA_DESC_MAX);
        dmaeng_kv("stats_desc_full", arkrtos_ldrv_dmaengine_stats(&st) == 0 ?
                  (int32)st.desc_full : -1, 1);
        (void)dmaengine_terminate_sync(c0);
        tx = dmaengine_prep_dma_memcpy(c0, (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_dst,
                                       (dma_addr_t)(arkrtos_uptr_t)s_dmaeng_src, 1u, 0ul);
        dmaeng_kv("desc_reclaim", (tx != (struct dma_async_tx_descriptor *)0) ? 1 : 0, 1);
        (void)dmaengine_terminate_sync(c0);
    }

    /* ⑩ release 与注销：账本收干净，注销后立刻回到"没引擎" */
    dma_release_channel(c0);
    dma_release_channel(c1);
    dmaeng_kv("stats_ok", arkrtos_ldrv_dmaengine_stats(&st), 0);
    dmaeng_kv("stats_releases", (int32)st.releases, 2);
    dmaeng_kv("unregister",
              arkrtos_ldrv_dmaengine_set_engine((const char *)0, 0u,
                  (const struct arkrtos_ldrv_dmaengine_ops *)0), 0);
    dmaeng_kv("stats_cleared", arkrtos_ldrv_dmaengine_stats(&st) == 0 ?
              (int32)st.requests : -1, 0);
    c0 = dma_request_chan((struct device *)0, (const char *)0);
    dmaeng_kv("noeng_again", IS_ERR(c0) ? (int32)PTR_ERR(c0) : 0, -ENODEV);

    if(s_dmaeng_bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[DMAENG] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[DMAENG] FAIL\n");
    }
}

/* ============================================================
 * I2C 端到端：板级控制器驱动 -> 适配器 -> 客户端 -> 客户端驱动 -> 寄存器读数
 *          （[I2C] 行）
 * @details 这条链上没有一段是本文件造的：
 *          - `i2c_get_adapter(0)` 拿到的是 `drvi2c_imx.c` 在 platform 探测里
 *            用 `i2c_add_adapter()` 登记的那一个（总线号 0 = I2C1，板级事实）；
 *          - `i2c_new_device()` 建客户端后，`tmp105` 驱动立刻被认领并 probe，
 *            probe 里已经经 SMBus 助手读过温度/上下限三只寄存器；
 *          - 下面再走一遍用户态口径：sysfs 属性 `temp1_input` / `temp1_max`
 *            的读回与写入，写下去的值经寄存器再读回来必须一致。
 *          QEMU 侧由命令行 `-device tmp105,bus=i2c-bus.0,address=0x48` 挂
 *          从设备；没有这条参数时地址阶段会 NAK，读数就不是下面这些值。
 * ============================================================ */
static int32 s_i2c_bad;

static void i2c_kv(const char *key, int32 got, int32 want)
{
    gext_kv("I2C", key, got);
    if(got != want)
    {
        s_i2c_bad = 1;
    }
}

/* 十进制解析（sysfs 读回的是 "25000\n" 这种）。失败回 0x7FFFFFFF。 */
static int32 i2c_parse_dec(const char *s)
{
    int32 v = 0;
    int32 neg = 0;

    if((s == (const char *)0) || (*s == '\0'))
    {
        return 0x7FFFFFFF;
    }
    if(*s == '-')
    {
        neg = 1;
        s++;
    }
    while((*s >= '0') && (*s <= '9'))
    {
        v = (v * 10) + (int32)(*s - '0');
        s++;
    }
    return neg ? -v : v;
}

static void i2c_demo(void)
{
    struct i2c_adapter *adap;
    struct i2c_board_info bi;
    struct i2c_client *cli;
    arkrtos_ldrv_i2c_stats_t st;
    static char buf[64];
    int32 rc;
    int32 milli;
    s32 raw;

    s_i2c_bad = 0;

    /* ① 适配器来自板级 platform 探测；没登记过的总线号必须取不到 */
    adap = i2c_get_adapter(0);
    i2c_kv("adapter", (adap != (struct i2c_adapter *)0) ? 1 : 0, 1);
    i2c_kv("unknown_bus", (i2c_get_adapter(9) == (struct i2c_adapter *)0) ? 1 : 0, 1);

    /* ② 坏参数：7 位地址范围外回 NULL、不占客户端表 */
    bi.addr = 0x03u;
    bi.flags = 0u;
    bi.type = "tmp105";
    bi.of_node = (const struct device_node *)0;
    i2c_kv("bad_addr", (i2c_new_device(adap, &bi) == (struct i2c_client *)0) ? 1 : 0, 1);

    /* ③ 建客户端：tmp105 驱动当场认领并 probe（probe 里已读过三只寄存器） */
    bi.addr = 0x48u;
    cli = i2c_new_device(adap, &bi);
    i2c_kv("client", (cli != (struct i2c_client *)0) ? 1 : 0, 1);
    i2c_kv("stats_ok", arkrtos_ldrv_i2c_stats(&st), 0);
    i2c_kv("adapters", (int32)st.adapters, 1);
    i2c_kv("clients", (int32)st.clients, 1);
    i2c_kv("probes", (int32)st.probes, 1);
    i2c_kv("probe_failures", (int32)st.probe_failures, 0);

    /* ④ 用户态口径读温度：属性名与 Linux hwmon 相同 */
    rc = arkrtos_ldrv_sysfs_read(&cli->dev, "temp1_input", buf, (uint32)sizeof(buf));
    i2c_kv("read_rc", (rc > 0) ? 1 : 0, 1);
    milli = i2c_parse_dec(buf);
    /* QEMU 的 tmp105 模型复位温度就是 0 ℃（`temperature` 属性在 realize 的
     * 复位里会被清零，命令行 `,temperature=` 设不进去），所以这里读到的 0
     * 是"真的从寄存器读出来的 0"，不是读失败——下面再用复位默认的下限
     * 75.0 ℃ 证明非零读数也对得上。 */
    i2c_kv("temp_milli", milli, 0);

    /* ⑤ 下限寄存器是器件复位默认值 75.0 ℃：非零读数，证明 SMBus 读真的
     *    读到了器件里的值，不是"随便回个 0 也算过"。 */
    rc = i2c_smbus_read_word_swapped(cli, 0x02u);
    i2c_kv("tlow_raw", (int32)rc, 0x4b00);         /* 75.0 ℃ 左对齐 = 19200 */
    rc = arkrtos_ldrv_sysfs_read(&cli->dev, "temp1_min", buf, (uint32)sizeof(buf));
    i2c_kv("tlow_milli", i2c_parse_dec(buf), 75000);

    /* ⑦ 直接走 SMBus 助手读温度寄存器，两路读数必须一致 */
    raw = i2c_smbus_read_word_swapped(cli, 0x00u);
    i2c_kv("smbus_temp_raw", (int32)raw, 0);       /* 0 ℃ */

    /* ⑧ 写上限 -> 读回（寄存器真被写了，不是只改了缓存） */
    rc = arkrtos_ldrv_sysfs_write(&cli->dev, "temp1_max", "60000\n", 6u);
    i2c_kv("write_rc", rc, 6);
    rc = arkrtos_ldrv_sysfs_read(&cli->dev, "temp1_max", buf, (uint32)sizeof(buf));
    i2c_kv("max_rc", (rc > 0) ? 1 : 0, 1);
    i2c_kv("max_milli", i2c_parse_dec(buf), 60000);
    raw = i2c_smbus_read_word_swapped(cli, 0x03u);
    i2c_kv("max_raw", (int32)raw, 15360);  /* 60.0 ℃ 左对齐 = 15360 */

    /* ⑨ 越界写入被拒（millidegree 上界 127937），缓存保持原值 */
    rc = arkrtos_ldrv_sysfs_write(&cli->dev, "temp1_max", "200000\n", 7u);
    i2c_kv("write_range", rc, -EINVAL);
    rc = arkrtos_ldrv_sysfs_read(&cli->dev, "temp1_max", buf, (uint32)sizeof(buf));
    i2c_kv("max_milli2", i2c_parse_dec(buf), 60000);

    /* ⑩ 账本 */
    i2c_kv("stats_ok2", arkrtos_ldrv_i2c_stats(&st), 0);
    /* 3 次 probe 读（温度/下限/上限）+ 下限读 + 温度读 + 写上限 + 上限读
     * = 7 次传输；`msgs` 数的是**消息条数**：6 次读各 2 条（写寄存器指针 +
     * 读 2 字节），写上限 1 条（指针 + 2 字节数据在同一消息里）= 13。 */
    i2c_kv("transfers", (int32)st.transfers, 7);
    i2c_kv("msgs", (int32)st.msgs, 13);
    i2c_kv("smbus", (int32)st.smbus, 7);
    i2c_kv("xfer_errors", (int32)st.xfer_errors, 0);

    /* ⑪ 注销客户端：remove 被调、属性摘掉、客户端表回 0 */
    i2c_unregister_device(cli);
    i2c_kv("clients_after", arkrtos_ldrv_i2c_stats(&st) == 0 ? (int32)st.clients : -1, 0);
    i2c_kv("gone", (arkrtos_ldrv_sysfs_name(&cli->dev, 0u) == (const char *)0) ? 1 : 0, 1);

    if(s_i2c_bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[I2C] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[I2C] FAIL\n");
    }
}

/* ============================================================
 * SPI 总线框架 + i.MX ECSPI + spi-nor 客户端的端到端读数（[SPI] 行）
 * @details 这条链上每一段都来自别的文件：
 *          - 控制器由 `drvspi_imx.c` 在 platform 探测里用
 *            `spi_register_controller()` 登记（总线号 0 = ECSPI1，板级事实）；
 *          - 客户端由下面 `spi_new_device()` 建，`drvspiflash.c` 的
 *            `spi-nor-lite` 驱动当场认领并在 probe 里读 JEDEC + 状态；
 *          - 下面再走一遍用户态口径（sysfs `jedec_id` / `status` / `partname`），
 *            与直调 `spi_write_then_read()` 的读数互校。
 *          QEMU 侧由命令行 `-device m25p80,bus=spi` 挂器件（`m25p80` 模型的
 *          默认 JEDEC 是 Micron M25P80 = 0x202014，1 MiB）；没有这条参数时
 *          MISO 全 0/全 FF，probe 会按"无器件"报 -ENODEV，读数就不是下面这些值。
 * ============================================================ */
static int32 s_spi_bad;

static void spi_kv(const char *key, int32 got, int32 want)
{
    gext_kv("SPI", key, got);
    if(got != want)
    {
        s_spi_bad = 1;
    }
}

/* 十六进制解析（sysfs 读回的是 "ef4016\n" 这种）。失败回 0x7FFFFFFF。 */
static int32 spi_parse_hex(const char *s)
{
    int32 v = 0;
    int32 n = 0;

    if((s == (const char *)0) || (*s == '\0'))
    {
        return 0x7FFFFFFF;
    }
    while((*s != '\0') && (*s != '\n') && (*s != '\r'))
    {
        if((*s >= '0') && (*s <= '9'))      { v = (v << 4) + (int32)(*s - '0'); }
        else if((*s >= 'a') && (*s <= 'f')) { v = (v << 4) + (int32)(*s - 'a' + 10); }
        else if((*s >= 'A') && (*s <= 'F')) { v = (v << 4) + (int32)(*s - 'A' + 10); }
        else { return 0x7FFFFFFF; }
        s++;
        n++;
    }
    return (n == 0) ? 0x7FFFFFFF : v;
}

/* 字符串读数比较（只用于 partname：相等回 1）。 */
static int32 spi_str_eq(const char *got, const char *want)
{
    if((got == (const char *)0) || (want == (const char *)0))
    {
        return 0;
    }
    while(*want != '\0')
    {
        if(*got != *want)
        {
            return 0;
        }
        got++;
        want++;
    }
    return ((*got == '\0') || (*got == '\n') || (*got == '\r')) ? 1 : 0;
}

/* 板级控制器驱动的读数（声明就近放在这里：`imx_ecspi_stat()` 是板级 API，
 * 不进内核核心头文件——内核核心里不许出现芯片名）。 */
int imx_ecspi_stat(uint32 *conreg, uint32 *statreg, u32 *cs_asserts, u32 *bytes);

static void spi_demo(void)
{
    struct spi_controller *ctlr;
    struct spi_board_info bi;
    struct spi_device *spi;
    arkrtos_ldrv_spi_stats_t st;
    static char buf[64];
    static const char longname[] = "spi-nor-lite-name-too-long-0123456789";
    int32 rc;
    int32 jedec;
    uint32 conreg = 0u;
    uint32 statreg = 0u;
    uint32 cs_asserts = 0u;
    uint32 ecspi_bytes = 0u;
    u8 cmd = 0x9Fu;
    u8 id[6];
    u32 i;

    s_spi_bad = 0;

    /* ① 控制器来自板级 platform 探测；没登记过的总线号必须取不到 */
    ctlr = spi_busnum_to_master(0u);
    spi_kv("ctlr", (ctlr != (struct spi_controller *)0) ? 1 : 0, 1);
    spi_kv("unknown_bus",
           (spi_busnum_to_master(9u) == (struct spi_controller *)0) ? 1 : 0, 1);

    /* ② 坏参数：片选越界、超控制器 max_hz、模态名超长，全部回 NULL */
    bi.modalias = "spi-nor-lite";
    bi.max_speed_hz = 1000000u;
    bi.bus_num = 0u;
    bi.chip_select = 9u;                 /* 控制器只有 4 个片选 */
    bi.mode = 0u;
    bi.irq = 0;
    bi.of_node = (const struct device_node *)0;
    spi_kv("bad_cs", (spi_new_device(ctlr, &bi) == (struct spi_device *)0) ? 1 : 0, 1);

    bi.chip_select = 0u;
    bi.max_speed_hz = 120000000u;        /* 控制器上限 60 MHz */
    spi_kv("bad_speed", (spi_new_device(ctlr, &bi) == (struct spi_device *)0) ? 1 : 0, 1);

    bi.modalias = longname;
    bi.max_speed_hz = 1000000u;
    spi_kv("bad_name", (spi_new_device(ctlr, &bi) == (struct spi_device *)0) ? 1 : 0, 1);

    /* ③ 建客户端：spi-nor-lite 驱动当场认领并 probe（probe 里已读 JEDEC） */
    bi.modalias = "spi-nor-lite";
    spi = spi_new_device(ctlr, &bi);
    spi_kv("device", (spi != (struct spi_device *)0) ? 1 : 0, 1);
    spi_kv("stats_ok", arkrtos_ldrv_spi_stats(&st), 0);
    spi_kv("controllers", (int32)st.controllers, 1);
    spi_kv("devices", (int32)st.devices, 1);
    spi_kv("drivers", (int32)st.drivers, 1);
    spi_kv("probes", (int32)st.probes, 1);
    spi_kv("probe_failures", (int32)st.probe_failures, 0);

    /* ④ 同一片选重复建设备必须被拒（否则读数会串） */
    spi_kv("cs_conflict", (spi_new_device(ctlr, &bi) == (struct spi_device *)0) ? 1 : 0, 1);

    /* ⑤ 用户态口径读 JEDEC：QEMU `m25p80` 默认器件是 Micron M25P80（0x202014） */
    rc = arkrtos_ldrv_sysfs_read(&spi->dev, "jedec_id", buf, (uint32)sizeof(buf));
    spi_kv("jedec_rc", (rc > 0) ? 1 : 0, 1);
    jedec = spi_parse_hex(buf);
    spi_kv("jedec", jedec, 0x202014);

    /* `partname` 只查表（用 probe 缓存的 jedec），不发总线 */
    rc = arkrtos_ldrv_sysfs_read(&spi->dev, "partname", buf, (uint32)sizeof(buf));
    spi_kv("partname_rc", (rc > 0) ? 1 : 0, 1);
    spi_kv("partname", spi_str_eq(buf, "m25p80"), 1);

    /* ⑥ 直调总线助手读同一份 ID：两路读数必须一致（证明 sysfs 没有走捷径） */
    for(i = 0u; i < 6u; i++)
    {
        id[i] = 0u;
    }
    /* 6 字节是 Linux `spi_nor_read_id()` 的读数（3 字节 JEDEC + 3 字节 EID） */
    rc = spi_write_then_read(spi, &cmd, 1u, id, 6u);
    spi_kv("rdid_rc", rc, 0);
    spi_kv("rdid", ((int32)id[0] << 16) | ((int32)id[1] << 8) | (int32)id[2], 0x202014);

    /* ⑦ 状态寄存器**最后读**：QEMU 的 RDSR 进连续读循环且 CS 撤不掉（见
     * drvspiflash.c 文件头「仿真边界」），读完这条之后同器件的命令都会被当
     * 数据吞掉。把它排在最后，读数在两端（真机 / QEMU）都成立。 */
    rc = arkrtos_ldrv_sysfs_read(&spi->dev, "status", buf, (uint32)sizeof(buf));
    spi_kv("status_rc", (rc > 0) ? 1 : 0, 1);
    spi_kv("status", spi_parse_hex(buf), 0x00);

    /* ⑧ 控制器自己的读数：CS 真的被拉了、字节真的换过 */
    rc = imx_ecspi_stat(&conreg, &statreg, &cs_asserts, &ecspi_bytes);
    spi_kv("ecspi_stat_rc", rc, 0);
    /* probe 1 条 + sysfs jedec 1 条 + 直调 1 条 + status 1 条 = 4 次 CS */
    spi_kv("cs_asserts", (int32)cs_asserts, 4);
    /* 换过的字节：jedec 3 次 × 7 B + status 1 次 × 2 B = 23 B */
    spi_kv("ecspi_bytes", (int32)ecspi_bytes, 23);
    /* CONREG 里必须留着 EN（bit0）与通道 0 的主机位（bit4） */
    spi_kv("conreg_en", (int32)(conreg & 1u), 1);
    spi_kv("conreg_chmode0", (int32)((conreg >> 4) & 1u), 1);
    spi_kv("statreg_tc", (int32)((statreg >> 7) & 1u), 0);   /* 传输完已清 TC */

    /* ⑨ 账面：4 条消息 / 8 段（读写各一）/ 4 B 发 / 19 B 收
     *    6+6+6（三条 RDID 读 6 字节）+ 1（RDSR 读 1 字节）= 19 */
    spi_kv("stats_ok2", arkrtos_ldrv_spi_stats(&st), 0);
    spi_kv("messages", (int32)st.messages, 4);
    spi_kv("transfers", (int32)st.transfers, 8);
    spi_kv("tx_bytes", (int32)st.tx_bytes, 4);
    spi_kv("rx_bytes", (int32)st.rx_bytes, 19);
    spi_kv("xfer_errors", (int32)st.errors, 0);

    /* ⑩ 注销客户端：remove 被调、属性摘掉、设备表回 0 */
    spi_unregister_device(spi);
    spi_kv("devices_after", arkrtos_ldrv_spi_stats(&st) == 0 ? (int32)st.devices : -1, 0);
    spi_kv("gone", (arkrtos_ldrv_sysfs_name(&spi->dev, 0u) == (const char *)0) ? 1 : 0, 1);

    if(s_spi_bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[SPI] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[SPI] FAIL\n");
    }
}

/* ============================================================
 * IOMMU 框架的端到端读数（[IOMMU] 行）
 * @details i.MX6UL **没有** IOMMU，所以这里装的不是控制器驱动，而是
 *          "影子页表 + 记账"的板级 ops：它证明的是框架层的每一条决定（域池、
 *          设备绑定、对齐/窗口/重叠/权限校验、整条撤销、缺页派发、账本），
 *          不证明任何硬件地址转换。接真 IOMMU 时换掉这份 ops 即可，驱动代码
 *          一行不改 —— 这正是"寄存器时序归板级"的分工。
 * ============================================================ */

#define IOMMU_DEMO_ENT 4

static int  s_iommu_demo_root;
static int32 s_iommu_demo_bad;
static uint32 s_iommu_demo_map_calls;
static uint32 s_iommu_demo_unmap_calls;
static uint32 s_iommu_demo_tlb_calls;
static uint32 s_iommu_demo_domain_frees;
static int32 s_iommu_demo_fault_calls;
static unsigned long s_iommu_demo_fault_iova;
static struct
{
    arkrtos_uptr_t iova;
    arkrtos_uptr_t paddr;
    arkrtos_uptr_t size;
} s_iommu_demo_pt[IOMMU_DEMO_ENT];
static uint32 s_iommu_demo_pt_n;

static void *iommu_demo_domain_alloc(void)
{
    return (void *)&s_iommu_demo_root;
}

static void iommu_demo_domain_free(void *priv)
{
    if(priv == (void *)&s_iommu_demo_root)
    {
        s_iommu_demo_domain_frees++;
    }
}

static int32 iommu_demo_map(void *priv, arkrtos_uptr_t iova,
                            arkrtos_uptr_t paddr, arkrtos_uptr_t size,
                            uint32 prot)
{
    (void)prot;
    if(priv != (void *)&s_iommu_demo_root)
    {
        return -EINVAL;
    }
    s_iommu_demo_map_calls++;
    if(s_iommu_demo_pt_n >= (uint32)IOMMU_DEMO_ENT)
    {
        return -ENOSPC;
    }
    s_iommu_demo_pt[s_iommu_demo_pt_n].iova = iova;
    s_iommu_demo_pt[s_iommu_demo_pt_n].paddr = paddr;
    s_iommu_demo_pt[s_iommu_demo_pt_n].size = size;
    s_iommu_demo_pt_n++;
    return 0;
}

static arkrtos_uptr_t iommu_demo_unmap(void *priv, arkrtos_uptr_t iova,
                                       arkrtos_uptr_t size)
{
    uint32 i;

    if(priv != (void *)&s_iommu_demo_root)
    {
        return 0u;
    }
    s_iommu_demo_unmap_calls++;
    for(i = 0u; i < s_iommu_demo_pt_n; i++)
    {
        if((s_iommu_demo_pt[i].iova == iova) && (s_iommu_demo_pt[i].size == size))
        {
            uint32 k;

            for(k = i; (k + 1u) < s_iommu_demo_pt_n; k++)
            {
                s_iommu_demo_pt[k] = s_iommu_demo_pt[k + 1u];
            }
            s_iommu_demo_pt_n--;
            return size;
        }
    }
    return 0u;
}

static arkrtos_uptr_t iommu_demo_iova_to_phys(void *priv, arkrtos_uptr_t iova)
{
    uint32 i;

    (void)priv;
    for(i = 0u; i < s_iommu_demo_pt_n; i++)
    {
        if((iova >= s_iommu_demo_pt[i].iova) &&
           (iova < (s_iommu_demo_pt[i].iova + s_iommu_demo_pt[i].size)))
        {
            return s_iommu_demo_pt[i].paddr + (iova - s_iommu_demo_pt[i].iova);
        }
    }
    return 0u;
}

static void iommu_demo_tlb_sync(void *priv, arkrtos_uptr_t iova,
                                arkrtos_uptr_t size, int all)
{
    (void)priv;
    (void)iova;
    (void)size;
    (void)all;
    s_iommu_demo_tlb_calls++;
}

static int iommu_demo_fault(struct iommu_domain *domain, struct device *dev,
                            unsigned long iova, int flags, void *token)
{
    (void)domain;
    (void)dev;
    (void)flags;
    (void)token;
    s_iommu_demo_fault_calls++;
    s_iommu_demo_fault_iova = iova;
    return 0;
}

static const struct arkrtos_ldrv_iommu_ops s_iommu_demo_ops =
{
    "demo-iommu",
    65536u,
    iommu_demo_domain_alloc,
    iommu_demo_domain_free,
    iommu_demo_map,
    iommu_demo_unmap,
    iommu_demo_iova_to_phys,
    iommu_demo_tlb_sync,
};

static void iommu_kv(const char *key, int32 got, int32 want)
{
    gext_kv("IOMMU", key, got);
    if(got != want)
    {
        s_iommu_demo_bad = 1;
    }
}

static void iommu_demo(void)
{
    struct device dev = { 0 };
    const struct arkrtos_ldrv_iommu_ops *prev;
    struct iommu_domain *dom;
    struct iommu_domain *dom2;
    arkrtos_ldrv_iommu_stats_t st;
    uint32 i;

    s_iommu_demo_bad = 0;
    s_iommu_demo_map_calls = 0u;
    s_iommu_demo_unmap_calls = 0u;
    s_iommu_demo_tlb_calls = 0u;
    s_iommu_demo_domain_frees = 0u;
    s_iommu_demo_fault_calls = 0;
    s_iommu_demo_fault_iova = 0ul;
    s_iommu_demo_pt_n = 0u;
    for(i = 0u; i < (uint32)IOMMU_DEMO_ENT; i++)
    {
        s_iommu_demo_pt[i].iova = 0u;
        s_iommu_demo_pt[i].paddr = 0u;
        s_iommu_demo_pt[i].size = 0u;
    }
    dev.init_name = "iommu-demo";

    /* ① 没有板级 ops：申请域必须回 NULL —— 没有隔离就说没有 */
    prev = arkrtos_ldrv_iommu_set_ops((const struct arkrtos_ldrv_iommu_ops *)0);
    iommu_kv("ops_prev_null", (prev == (const struct arkrtos_ldrv_iommu_ops *)0) ? 1 : 0, 1);
    iommu_kv("noops_domain",
             (iommu_domain_alloc(IOMMU_DOMAIN_UNMANAGED) == (struct iommu_domain *)0) ? 1 : 0,
             1);

    /* ② 装上影子页表 ops，申请一个域（窗口 64 KiB） */
    (void)arkrtos_ldrv_iommu_set_ops(&s_iommu_demo_ops);
    dom = iommu_domain_alloc(IOMMU_DOMAIN_UNMANAGED);
    iommu_kv("domain", (dom != (struct iommu_domain *)0) ? 1 : 0, 1);

    /* ③ 参数关：越窗 / 未对齐 / 无权限位 都必须 -EINVAL，且不进板级 */
    iommu_kv("past_window", iommu_map(dom, 0x10000ul, 0x9000ul, 0x1000ul,
                                      IOMMU_READ), -EINVAL);
    iommu_kv("unaligned", iommu_map(dom, 0x1001ul, 0x9000ul, 0x1000ul,
                                    IOMMU_READ), -EINVAL);
    iommu_kv("prot_zero", iommu_map(dom, 0x1000ul, 0x9000ul, 0x1000ul, 0),
             -EINVAL);
    iommu_kv("bad_rejected", (s_iommu_demo_map_calls == 0u) ? 1 : 0, 1);

    /* ④ 两条映射 + 查询（偏移必须保住） */
    iommu_kv("map1", iommu_map(dom, 0x1000ul, 0x9000ul, 0x2000ul,
                               IOMMU_READ | IOMMU_WRITE), 0);
    iommu_kv("map2", iommu_map(dom, 0x4000ul, 0xb000ul, 0x1000ul,
                               IOMMU_READ), 0);
    iommu_kv("pa_off", (iommu_iova_to_phys(dom, 0x1800ul) == 0x9800ul) ? 1 : 0, 1);
    iommu_kv("pa_absent", (iommu_iova_to_phys(dom, 0x3000ul) == 0ul) ? 1 : 0, 1);
    iommu_kv("overlap", iommu_map(dom, 0x2000ul, 0xc000ul, 0x1000ul,
                                  IOMMU_READ), -EEXIST);

    /* ⑤ 撤销只认整条：半撤回 0，整条回 size */
    iommu_kv("unmap_half", (int32)iommu_unmap(dom, 0x1000ul, 0x1000ul), 0);
    iommu_kv("unmap_whole", (int32)iommu_unmap(dom, 0x1000ul, 0x2000ul), 0x2000);

    /* ⑥ 设备绑定：一个设备只能挂一个域；再挂回 -EBUSY；缺页交给处理函数 */
    iommu_kv("attach", iommu_attach_device(dom, &dev), 0);
    iommu_kv("attach_twice", iommu_attach_device(dom, &dev), -EBUSY);
    iommu_kv("for_dev",
             (iommu_get_domain_for_dev(&dev) == dom) ? 1 : 0, 1);
    iommu_kv("fault_nohandler",
             arkrtos_ldrv_iommu_report_fault(&dev, 0x1000ul, 1u), -EINVAL);
    (void)iommu_set_fault_handler(dom, iommu_demo_fault, (void *)&s_iommu_demo_root);
    iommu_kv("fault_rc", arkrtos_ldrv_iommu_report_fault(&dev, 0x1234ul, 1u), 0);
    iommu_kv("fault_calls", s_iommu_demo_fault_calls, 1);
    iommu_kv("fault_iova", (s_iommu_demo_fault_iova == 0x1234ul) ? 1 : 0, 1);

    /* ⑦ 账本：每一条都要对上，对不上就是框架错了 */
    if(arkrtos_ldrv_iommu_stats(&st) != 0)
    {
        s_iommu_demo_bad = 1;
    }
    iommu_kv("domains", (int32)st.domains, 1);
    iommu_kv("mappings", (int32)st.mappings, 1);
    iommu_kv("mapped_bytes", (int32)st.mapped_bytes, 4096);
    iommu_kv("attached", (int32)st.attached, 1);
    iommu_kv("maps", (int32)st.maps, 2);
    iommu_kv("unmaps", (int32)st.unmaps, 1);
    iommu_kv("unmap_misses", (int32)st.unmap_misses, 1);
    iommu_kv("bad_param", (int32)st.bad_param, 3);
    iommu_kv("overlap_n", (int32)st.overlap, 1);
    iommu_kv("no_ops", (int32)st.no_ops, 1);
    iommu_kv("tlb_syncs", (int32)st.tlb_syncs, 3);
    iommu_kv("faults", (int32)st.faults, 2);
    iommu_kv("faults_handled", (int32)st.faults_handled, 1);
    iommu_kv("faults_unhandled", (int32)st.faults_unhandled, 1);
    iommu_kv("phys_mismatch", (int32)st.phys_mismatch, 0);

    /* ⑧ 释放域：剩余那条映射交还板级，域/绑定/字节全部归零 */
    iommu_domain_free(dom);
    if(arkrtos_ldrv_iommu_stats(&st) != 0)
    {
        s_iommu_demo_bad = 1;
    }
    iommu_kv("after_domains", (int32)st.domains, 0);
    iommu_kv("after_mappings", (int32)st.mappings, 0);
    iommu_kv("after_attached", (int32)st.attached, 0);
    iommu_kv("unmap_calls", (int32)s_iommu_demo_unmap_calls, 2);
    iommu_kv("domain_frees", (int32)s_iommu_demo_domain_frees, 1);

    /* ⑨ 释放后的域再用必须被拒；另一类域也能申请 */
    iommu_kv("freed_map", iommu_map(dom, 0x1000ul, 0x9000ul, 0x1000ul,
                                    IOMMU_READ), -EINVAL);
    dom2 = iommu_domain_alloc(IOMMU_DOMAIN_DMA);
    iommu_kv("dma_domain", (dom2 != (struct iommu_domain *)0) ? 1 : 0, 1);
    if(dom2 != (struct iommu_domain *)0)
    {
        iommu_domain_free(dom2);
    }
    (void)arkrtos_ldrv_iommu_set_ops((const struct arkrtos_ldrv_iommu_ops *)0);
    arkrtos_ldrv_iommu_reset();

    if(s_iommu_demo_bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[IOMMU] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[IOMMU] FAIL\n");
    }
}

/* ============================================================
 * gpiod 数组 / 硬件防抖 / gpio-hog 的端到端读数
 *          （[GPIOARR] / [DEBOUNCE] / [HOG] 行）
 * @details 三段都在 QEMU 上跑真链路：
 *          - 数组：`gpios = <6 0; 7 1>` 两个描述符一次取到，`put_array`
 *            后 requests 必须回 0（半途失败的坏档同理，一条都不许留下）；
 *          - 防抖：没有板级钩子必须 `-ENOTSUP`，装了钩子才派发，卸掉又回到
 *            `-ENOTSUP` —— 不假装硬件支持；
 *          - hog：给一个假控制器（base 64、8 线）挂带 `gpio-hog` 属性的
 *            节点，`gpiochip_add_data()` 必须自动申请两条线并按
 *            `output-high` 锁方向；active-low 那条的 raw 电平必须取反。
 *            越界 offset 的坏档必须让整个 chip 注册回卷、requests 留 0。
 *          QEMU 的 imx.gpio 只有 32 字节窗口，假控制器只记 gdir/dr，
 *          不碰真硬件 —— 但走的是同一条 gpioid 派发路径。
 * ============================================================ */
static const u32 s_garr_lines[4] = { 6u, 0u, 7u, 1u };
static const u32 s_garr_bad[4]   = { 6u, 0u, 999u, 0u };
static const u32 s_ghog_lines[4] = { 2u, 0u, 5u, 1u };
static const u32 s_ghog_oob[2]   = { 9u, 0u };
static const u32 s_ghog_one[1]   = { 1u };

static const struct ldrv_property s_garr_props[] = {
    { "gpios",        16u, s_garr_lines },
    { "badarr-gpios", 16u, s_garr_bad },
    { 0, 0u, 0 }
};

static const struct device_node s_garr_np = {
    "gpioarr-demo", "ark,gpioarr-demo", s_garr_props, 2u, 0u
};

static const struct ldrv_property s_ghog_props[] = {
    { "gpio-hog",    4u, s_ghog_one },
    { "gpios",       16u, s_ghog_lines },
    { "output-high", 4u, s_ghog_one },
    { 0, 0u, 0 }
};

static const struct device_node s_ghog_np = {
    "gpiohog-demo", "ark,gpiohog-demo", s_ghog_props, 3u, 0u
};

static const struct ldrv_property s_ghog_oob_props[] = {
    { "gpio-hog",   4u, s_ghog_one },
    { "gpios",      8u, s_ghog_oob },
    { "output-low", 4u, s_ghog_one },
    { 0, 0u, 0 }
};

static const struct device_node s_ghog_oob_np = {
    "gpiohog-oob", "ark,gpiohog-oob", s_ghog_oob_props, 3u, 0u
};

/* 假控制器：只记 gdir/dr，不碰 MMIO。chip 必须是第一个成员（回调里取回自身）。 */
struct gext_fake_chip {
    struct gpio_chip chip;
    uint32 gdir[8];
    uint32 dr[8];
};

static struct gext_fake_chip s_gext_chip;

static int gext_dir_in(struct gpio_chip *chip, unsigned offset)
{
    struct gext_fake_chip *g = (struct gext_fake_chip *)chip;

    g->gdir[offset] = 1u;
    return 0;
}

static int gext_dir_out(struct gpio_chip *chip, unsigned offset, int value)
{
    struct gext_fake_chip *g = (struct gext_fake_chip *)chip;

    g->gdir[offset] = 0u;
    g->dr[offset] = (value != 0) ? 1u : 0u;
    return 0;
}

static int gext_get(struct gpio_chip *chip, unsigned offset)
{
    struct gext_fake_chip *g = (struct gext_fake_chip *)chip;

    return (g->dr[offset] != 0u) ? 1 : 0;
}

static void gext_set(struct gpio_chip *chip, unsigned offset, int value)
{
    struct gext_fake_chip *g = (struct gext_fake_chip *)chip;

    g->dr[offset] = (value != 0) ? 1u : 0u;
}

static void gext_kv(const char *pfx, const char *key, int32 value)
{
    ARKRTOS_CONSOLE_PRINTF("[%s] %s%c", pfx, key, '=');
    if(value < 0)
    {
        ARKRTOS_CONSOLE_PRINTF("%c%lu", '-', (unsigned long)((uint32)(-value)));
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("%lu", (unsigned long)((uint32)value));
    }
    ARKRTOS_CONSOLE_PRINTF("%c", '\n');
}

static int32 s_gext_db_calls;
static uint32 s_gext_db_gpio;
static uint32 s_gext_db_usec;

static int32 gext_debounce(uint32 gpio, uint32 usec)
{
    s_gext_db_calls++;
    s_gext_db_gpio = gpio;
    s_gext_db_usec = usec;
    return 0;
}

static void gpio_ext_demo(void)
{
    struct device dev = { 0 };
    struct gpio_descs *arr;
    struct gpio_desc *d;
    arkrtos_ldrv_stats_t st;
    struct gext_fake_chip *g = &s_gext_chip;
    uint32 req_base = 0u;
    int32 bad = 0;
    int32 v;

    /* 同 gpiod_demo：requests 判据全部相对本段入口。gpio-key 常驻占 1 条线，
     * 绝对 0 已经不是这个系统的合法稳定值。 */
    if (arkrtos_ldrv_stats(&st) == 0) {
        req_base = st.requests;
    }

    /* ---------- 数组 ---------- */
    dev.init_name = "gpioarr-demo";
    dev.of_node = &s_garr_np;
    gext_kv("GPIOARR", "count", gpiod_count(&dev, (const char *)0));
    arr = gpiod_get_array(&dev, (const char *)0, GPIOD_ASIS);
    if(IS_ERR(arr))
    {
        gext_kv("GPIOARR", "get_err", (int32)PTR_ERR(arr));
        bad = 1;
    }
    else
    {
        gext_kv("GPIOARR", "ndescs", (int32)arr->ndescs);
        gext_kv("GPIOARR", "desc0_low", gpiod_is_active_low(arr->desc[0]));
        gext_kv("GPIOARR", "desc1_low", gpiod_is_active_low(arr->desc[1]));
        if((arr->ndescs != 2u) || (gpiod_is_active_low(arr->desc[0]) != 0) ||
           (gpiod_is_active_low(arr->desc[1]) != 1))
        {
            bad = 1;
        }
        gext_kv("GPIOARR", "requests",
                (arkrtos_ldrv_stats(&st) == 0) ? (int32)st.requests : -1);
        gpiod_put_array(arr);
        gext_kv("GPIOARR", "after_put",
                (arkrtos_ldrv_stats(&st) == 0) ? (int32)st.requests : -1);
        if((arkrtos_ldrv_stats(&st) != 0) || (st.requests != req_base))
        {
            bad = 1;
        }
    }
    /* 半途失败：第二个编号越界 → -ENODEV，第一条线必须回卷 */
    arr = gpiod_get_array(&dev, "badarr", GPIOD_ASIS);
    gext_kv("GPIOARR", "bad", IS_ERR(arr) ? (int32)PTR_ERR(arr) : 0);
    if(!IS_ERR(arr))
    {
        bad = 1;
        gpiod_put_array(arr);
    }
    gext_kv("GPIOARR", "bad_left",
            (arkrtos_ldrv_stats(&st) == 0) ? (int32)st.requests : -1);
    if((arkrtos_ldrv_stats(&st) != 0) || (st.requests != req_base))
    {
        bad = 1;
    }
    if(bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[GPIOARR] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[GPIOARR] FAIL\n");
    }

    /* ---------- 硬件防抖 ---------- */
    bad = 0;
    d = gpiod_get(&dev, (const char *)0, GPIOD_OUT_LOW);
    if(IS_ERR(d))
    {
        gext_kv("DEBOUNCE", "get_err", (int32)PTR_ERR(d));
        ARKRTOS_CONSOLE_PRINTF("[DEBOUNCE] FAIL\n");
        goto hog_part;
    }
    gext_kv("DEBOUNCE", "nohook", gpiod_set_debounce(d, 1000u));
    if(gpiod_set_debounce(d, 1000u) != -ENOTSUP)
    {
        bad = 1;
    }
    arkrtos_ldrv_gpio_debounce_set_apply(gext_debounce);
    gext_kv("DEBOUNCE", "hook_rc", gpiod_set_debounce(d, 1000u));
    gext_kv("DEBOUNCE", "hook_gpio", (int32)s_gext_db_gpio);
    gext_kv("DEBOUNCE", "hook_usec", (int32)s_gext_db_usec);
    gext_kv("DEBOUNCE", "calls", s_gext_db_calls);
    v = gpiod_set_debounce(d, 0u);
    gext_kv("DEBOUNCE", "off_rc", v);
    gext_kv("DEBOUNCE", "off_usec", (int32)s_gext_db_usec);
    if((s_gext_db_gpio != 6u) || (s_gext_db_usec != 0u))
    {
        bad = 1;
    }
    arkrtos_ldrv_gpio_debounce_set_apply((arkrtos_ldrv_gpio_debounce_fn)0);
    gext_kv("DEBOUNCE", "unhook", gpiod_set_debounce(d, 1000u));
    if(gpiod_set_debounce(d, 1000u) != -ENOTSUP)
    {
        bad = 1;
    }
    gpiod_put(d);
    if(bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[DEBOUNCE] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[DEBOUNCE] FAIL\n");
    }

hog_part:
    /* ---------- gpio-hog ---------- */
    bad = 0;
    {
        struct device hogdev = { 0 };

        hogdev.init_name = "gpiohog-demo";
        hogdev.of_node = &s_ghog_np;
        g->chip.label = "gext-hog";
        g->chip.parent = &hogdev;
        g->chip.base = 200;   /* 真 i.MX 五组 bank 占 0..159，200 起是空的 */
        g->chip.ngpio = 8;
        g->chip.direction_input = gext_dir_in;
        g->chip.direction_output = gext_dir_out;
        g->chip.get = gext_get;
        g->chip.set = gext_set;
        gext_kv("HOG", "add", gpiochip_add_data(&g->chip, (void *)0));
        gext_kv("HOG", "requests",
                (arkrtos_ldrv_stats(&st) == 0) ? (int32)st.requests : -1);
        gext_kv("HOG", "gdir2", (int32)g->gdir[2]);
        gext_kv("HOG", "dr2", (int32)g->dr[2]);
        gext_kv("HOG", "dr5", (int32)g->dr[5]);
        if((arkrtos_ldrv_stats(&st) != 0) || (st.requests != (req_base + 2u)) ||
           (g->gdir[2] != 0u) || (g->dr[2] != 1u) || (g->dr[5] != 0u))
        {
            bad = 1;
        }
        gpiochip_remove(&g->chip);
        gext_kv("HOG", "after_remove",
                (arkrtos_ldrv_stats(&st) == 0) ? (int32)st.requests : -1);
        if((arkrtos_ldrv_stats(&st) != 0) || (st.requests != req_base))
        {
            bad = 1;
        }
    }
    {
        struct device oobdev = { 0 };
        struct gext_fake_chip *oob = (struct gext_fake_chip *)0;
        uint32 k;

        /* 复用同一块静态存储：先清零，避免上一段的 gdir/dr 读数混进来 */
        oob = g;
        for(k = 0u; k < 8u; k++)
        {
            oob->gdir[k] = 0u;
            oob->dr[k] = 0u;
        }
        oobdev.init_name = "gpiohog-oob";
        oobdev.of_node = &s_ghog_oob_np;
        oob->chip.label = "gext-hog-oob";
        oob->chip.parent = &oobdev;
        oob->chip.base = 200;
        oob->chip.ngpio = 8;
        oob->chip.direction_input = gext_dir_in;
        oob->chip.direction_output = gext_dir_out;
        oob->chip.get = gext_get;
        oob->chip.set = gext_set;
        gext_kv("HOG", "oob", gpiochip_add_data(&oob->chip, (void *)0));
        gext_kv("HOG", "oob_left",
                (arkrtos_ldrv_stats(&st) == 0) ? (int32)st.requests : -1);
        gext_kv("HOG", "oob_valid", gpio_is_valid(200));
        if((arkrtos_ldrv_stats(&st) != 0) || (st.requests != req_base))
        {
            bad = 1;
        }
    }
    if(bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[HOG] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[HOG] FAIL\n");
    }
}

#if (ARKRTOS_USE_IRQ == 1)
/* ---------- 共享线 + 线程化下半部（[IRQSHARE] / [IRQTHREAD] 行） ----------
 * @details 走真 GIC 投递（SGI 5/6），不是直接调处理器：注入 → 取 IAR →
 *          arkrtos_irq_dispatch 查账本 → 本层的扇出/适配器 → 处理器 →
 *          GICC_EOIR。下半部由**任务上下文**的泵跑，这里直接调
 *          arkrtos_ldrv_irq_thread_run()，演示板级该怎么接（真实系统里是
 *          低优先级任务的循环体，或主循环的一站）。
 *
 *          读数为什么值得逐条对：
 *            - 共享线上第一条说 IRQ_NONE、第二条说 HANDLED，两条都必须被调到
 *              （只调第一条 = 典型的"假装支持共享"）；
 *            - 线程化：硬处理器返回 WAKE_THREAD 时下半部**不得**在中断里跑
 *              （soft_before=0），入队后线被 ONESHOT 关住（masked=1），
 *              泵跑完才开（masked_after=0）；
 *            - 读不到线程账（stats 失败）就算不过 —— 不靠"看起来像"。
 * */
#define IRQ_DEMO_SHARED 5u
#define IRQ_DEMO_THREAD 6u

/* 注入是「挂起 GIC 的 SGI」，异常在下一个指令边界才取。本演示在注入后
 * **立刻**读数，若不等等到处理器真跑过，读数就会随代码布局/icount 相位漂移
 * （实测踩过：a=0 b=1，第二次读数才凑齐）。有界自旋等账本涨到位 —— 超时
 * 不掩盖失败，判据照旧按「必须等于 1」比。 */
static void irq_ext_wait(volatile uint32 *counter, uint32 want)
{
    uint32 spin;

    for(spin = 0u; (spin < 2000000u) && (*counter < want); spin++)
    {
        if((spin & 0xFFFFu) == 0u)
        {
            /* 纯计算自循环在 icount 下可能一直被 TB 链接，核不回宿主循环，
             * 挂起的 SGI 就取不到（实测 a=0）。wfi 会让核退出当前 TB：有
             * 挂起中断时它立即返回，异常在返回点取。 */
            __asm__ volatile("wfi" ::: "memory");
        }
    }
}

static volatile uint32 s_sh_a_calls;
static volatile uint32 s_sh_b_calls;
static volatile uint32 s_sh_wrong;
static volatile uint32 s_th_hard;
static volatile uint32 s_th_soft;

static irqreturn_t irq_sh_a(int irq, void *dev_id)
{
    if(dev_id != (void *)&s_sh_a_calls)
    {
        s_sh_wrong++;
    }
    if(irq != (int)IRQ_DEMO_SHARED)
    {
        s_sh_wrong++;
    }
    s_sh_a_calls++;
    return IRQ_NONE;      /* 不是我的：扇出必须继续问下一条 */
}

static irqreturn_t irq_sh_b(int irq, void *dev_id)
{
    if(dev_id != (void *)&s_sh_b_calls)
    {
        s_sh_wrong++;
    }
    if(irq != (int)IRQ_DEMO_SHARED)
    {
        s_sh_wrong++;
    }
    s_sh_b_calls++;
    return IRQ_HANDLED;
}

static irqreturn_t irq_th_hard(int irq, void *dev_id)
{
    (void)irq;
    (void)dev_id;
    s_th_hard++;
    return IRQ_WAKE_THREAD;
}

static irqreturn_t irq_th_soft(int irq, void *dev_id)
{
    (void)irq;
    (void)dev_id;
    s_th_soft++;
    return IRQ_HANDLED;
}

static void irq_ext_demo(void)
{
    arkrtos_ldrv_irq_thread_stats_t ts;
    int32 bad_sh = 0;
    int32 bad_th = 0;
    int32 rc;

    /* ---------- 共享线 ---------- */
    s_sh_a_calls = 0u;
    s_sh_b_calls = 0u;
    s_sh_wrong = 0u;
    rc = request_irq(IRQ_DEMO_SHARED, irq_sh_a, IRQF_SHARED, "sh-a",
                     (void *)&s_sh_a_calls);
    gext_kv("IRQSHARE", "req_a", rc);
    if(rc != 0)
    {
        bad_sh = 1;
    }
    rc = request_irq(IRQ_DEMO_SHARED, irq_sh_b, IRQF_SHARED, "sh-b",
                     (void *)&s_sh_b_calls);
    gext_kv("IRQSHARE", "req_b", rc);
    if(rc != 0)
    {
        bad_sh = 1;
    }
    arkrtos_port_irq_inject(IRQ_DEMO_SHARED);
    irq_ext_wait(&s_sh_a_calls, 1u);
    irq_ext_wait(&s_sh_b_calls, 1u);
    gext_kv("IRQSHARE", "a", (int32)s_sh_a_calls);
    gext_kv("IRQSHARE", "b", (int32)s_sh_b_calls);
    gext_kv("IRQSHARE", "wrong", (int32)s_sh_wrong);
    if((s_sh_a_calls != 1u) || (s_sh_b_calls != 1u) || (s_sh_wrong != 0u))
    {
        bad_sh = 1;
    }
    free_irq(IRQ_DEMO_SHARED, (void *)&s_sh_a_calls);
    gext_kv("IRQSHARE", "after_one", irq_is_requested(IRQ_DEMO_SHARED));
    if(irq_is_requested(IRQ_DEMO_SHARED) != 1)
    {
        bad_sh = 1;       /* 还有一条 action 在，线不许摘 */
    }
    free_irq(IRQ_DEMO_SHARED, (void *)&s_sh_b_calls);
    gext_kv("IRQSHARE", "after_all", irq_is_requested(IRQ_DEMO_SHARED));
    if(irq_is_requested(IRQ_DEMO_SHARED) != 0)
    {
        bad_sh = 1;
    }
    if(bad_sh == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[IRQSHARE] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[IRQSHARE] FAIL\n");
    }

    /* ---------- 线程化下半部 ---------- */
    s_th_hard = 0u;
    s_th_soft = 0u;
    rc = request_threaded_irq(IRQ_DEMO_THREAD, irq_th_hard, irq_th_soft,
                              IRQF_ONESHOT, "th", (void *)&s_th_soft);
    gext_kv("IRQTHREAD", "req", rc);
    if(rc != 0)
    {
        bad_th = 1;
    }
    arkrtos_port_irq_inject(IRQ_DEMO_THREAD);
    irq_ext_wait(&s_th_hard, 1u);
    gext_kv("IRQTHREAD", "hard", (int32)s_th_hard);
    gext_kv("IRQTHREAD", "soft_before", (int32)s_th_soft);
    gext_kv("IRQTHREAD", "masked", (int32)arkrtos_irq_is_masked(IRQ_DEMO_THREAD));
    if((s_th_hard != 1u) || (s_th_soft != 0u) ||
       (arkrtos_irq_is_masked(IRQ_DEMO_THREAD) != 1u))
    {
        bad_th = 1;       /* 下半部在中断里跑过 / ONESHOT 没关线 */
    }
    if(arkrtos_ldrv_irq_thread_stats(&ts) != 0)
    {
        bad_th = 1;
    }
    else
    {
        gext_kv("IRQTHREAD", "pending", (int32)ts.pending);
        if(ts.pending != 1u)
        {
            bad_th = 1;
        }
    }
    /* 板级该做的事：任务上下文的泵。这里当场泵一次 */
    gext_kv("IRQTHREAD", "ran", (int32)arkrtos_ldrv_irq_thread_run());
    gext_kv("IRQTHREAD", "soft_after", (int32)s_th_soft);
    gext_kv("IRQTHREAD", "masked_after", (int32)arkrtos_irq_is_masked(IRQ_DEMO_THREAD));
    if((s_th_soft != 1u) || (arkrtos_irq_is_masked(IRQ_DEMO_THREAD) != 0u))
    {
        bad_th = 1;
    }
    if(arkrtos_ldrv_irq_thread_stats(&ts) != 0)
    {
        bad_th = 1;
    }
    else
    {
        gext_kv("IRQTHREAD", "pending_after", (int32)ts.pending);
        gext_kv("IRQTHREAD", "runs", (int32)ts.runs);
        if((ts.pending != 0u) || (ts.runs != 1u) || (ts.drops != 0u) ||
           (ts.wake_no_thread != 0u))
        {
            bad_th = 1;
        }
    }
    free_irq(IRQ_DEMO_THREAD, (void *)&s_th_soft);
    gext_kv("IRQTHREAD", "after_free", irq_is_requested(IRQ_DEMO_THREAD));
    if(irq_is_requested(IRQ_DEMO_THREAD) != 0)
    {
        bad_th = 1;
    }
    if(bad_th == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[IRQTHREAD] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[IRQTHREAD] FAIL\n");
    }
}
#endif /* ARKRTOS_USE_IRQ */

#if (ARKRTOS_USE_IRQ == 1)
/* ============================================================
 * GPIO 中断触发链的端到端读数（[GPIOIRQ] 行）
 * @details 这条链是「irq_domain + irq_chip + 级联」三件事合起来的验收：
 *          gpio-mxc 在 probe 里给每路建线性域（基址 160 + 32*bank）、挂
 *          irq_chip（ICR/IMR/ISR）、把两条合并线（98/99 …）挂上级联处理器；
 *          gpio-key 客户端用 gpio_to_irq() 拿域编号并 request_irq(IRQF_TRIGGER_LOW)。
 *
 *          **为什么低电平能触发**：QEMU 的 imx_gpio 在写 ICR/IMR/ISR/GDIR 时
 *          会按当前 PSR 重新评估挂起位，而 PSR 复位为 0。于是「把某线配成低
 *          电平有效」这一动作本身就让 `0 == PSR[line]` 成立 → ISR 置位 →
 *          IMR 一开就是一条真中断。前提是这条线按**输入**配（GDIR=0）：QEMU
 *          10/11 起方向守卫与真硅一致（只有输入引脚按 pad 电平评估），按键
 *          驱动 drvgpiokey.c 也就是真机的 `gpio_direction_input()` 写法。
 *          边沿型在 EVK 上没法验证（没有器件驱动 GPIO 输入），本档不假装能验。
 *
 *          **处理器为什么必须关自己**：引脚恒在低电平，处理完放开就立刻重入
 *          （真硅上按键按住不放也是同一个物理事实）。所以处理器
 *          disable_irq_nosync() 收敛，再由 `imx_gpio_key_rearm()` 模拟
 *          "下半部重新武装"：高电平（清旧挂起）→ 低电平（重新置起）→ 使能。
 * ============================================================ */
/* 等按键计数到 want。返回 1 = 等到了，0 = 超时（仪器不能因为一个没来的
 * 中断就永久卡在自旋里 —— 那样门禁只会看到"超时"，看不到 IMR/ISR 读数，
 * 根因就被埋掉了）。上限按 icount 下每秒可走的轮数量级取。 */
static uint32 gpioirq_wait(uint32 want)
{
    uint32 spin;
    uint32 c;
    uint32 g;
    uint32 n;
    int i;

    for(spin = 0u; spin < 20000u; spin++)
    {
        c = 0u;
        g = 0u;
        n = 0u;
        i = -1;
        if((imx_gpio_key_stat(&c, &i, &g, &n) == 0) && (c >= want))
        {
            return 1u;
        }
        if((spin & 0xFFFFu) == 0u)
        {
            /* 同 irq_ext_wait：纯自循环在 icount 下可能一直被 TB 链接，核
             * 不回宿主循环，挂起的中断就取不到；wfi 让核退出当前 TB。 */
            __asm__ volatile("wfi" ::: "memory");
        }
    }
    return 0u;
}

static void gpioirq_regs_line(const char *tag)
{
    uint32 icr1 = 0u;
    uint32 icr2 = 0u;
    uint32 imr = 0u;
    uint32 isr = 0u;
    int32 vb = -1;

    if(mxc_gpio_irq_stat(0u, &icr1, &icr2, &imr, &isr, &vb) != 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[GPIOIRQ] regs unavailable\n");
        return;
    }
    ARKRTOS_CONSOLE_PRINTF("[GPIOIRQ] regs %s icr1=%08lX icr2=%08lX imr=%08lX isr=%08lX%c", tag, (unsigned long)(icr1), (unsigned long)(icr2), (unsigned long)(imr), (unsigned long)(isr), '\n');
}

static void gpio_irq_demo(void)
{
    arkrtos_ldrv_irq_domain_stats_t ds;
    uint32 count = 0u;
    uint32 gpio = 0u;
    uint32 need_rearm = 0u;
    uint32 icr1;
    uint32 icr2;
    uint32 imr;
    uint32 isr;
    int32 vb0 = -1;
    int irq = -1;
    int32 rc;
    int32 bad = 0;

    if(imx_gpio_key_stat(&count, &irq, &gpio, &need_rearm) != 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[GPIOIRQ] key=ENODEV\n[GPIOIRQ] FAIL\n");
        return;
    }
    (void)mxc_gpio_irq_stat(0u, &icr1, &icr2, &imr, &isr, &vb0);

    /* 等待之前先把寄存器读出来：ICR/IMR/ISR 是"链有没有武装"的唯一证据，
     * 中断一直不来时，没有这一行就只剩"卡死"一个症状。 */
    gpioirq_regs_line("before");
    /* GIC 侧的两个位是把"控制器内"与"控制器外"分开的关键证据：
     * ISPENDR（0xA0120C，INTID 98 = 3*32+2）为 1 说明 GPIO 的合并线真的
     * 拉高了；ISENABLER（0xA0110C）为 1 说明这条 SPI 在分发侧是开的。
     * 两者都对而处理器没跑 → 问题在中断入口；两者有 0 → 问题在连线。 */
    {
        uint32 pend = *(volatile uint32 *)(0x00A01000u + 0x200u + 12u);
        uint32 enab = *(volatile uint32 *)(0x00A01000u + 0x100u + 12u);
        gext_kv("GPIOIRQ", "gic_pend98", (int32)((pend >> 2) & 1u));
        gext_kv("GPIOIRQ", "gic_enab98", (int32)((enab >> 2) & 1u));
    }

    /* probe 时就武装了；第一条中断是异步投递的，等它落地再读数（确定性）。 */
    if(gpioirq_wait(1u) == 0u)
    {
        gext_kv("GPIOIRQ", "wait1_timeout", 1);
        bad = 1;
        gpioirq_regs_line("timeout1");
    }
    (void)imx_gpio_key_stat(&count, &irq, &gpio, &need_rearm);

    gext_kv("GPIOIRQ", "gpio", (int32)gpio);
    gext_kv("GPIOIRQ", "virq", irq);
    gext_kv("GPIOIRQ", "virq_base", vb0);
    gext_kv("GPIOIRQ", "count1", (int32)count);
    gext_kv("GPIOIRQ", "need_rearm1", (int32)need_rearm);
    if((gpio != 8u) || (vb0 < 0) || (irq != (int32)((uint32)vb0 + 8u)) ||
       (count != 1u) || (need_rearm != 1u))
    {
        bad = 1;
    }
    gpioirq_regs_line("after1");

    rc = imx_gpio_key_rearm();
    gext_kv("GPIOIRQ", "rearm", rc);
    if(rc != 0)
    {
        bad = 1;
    }
    if(gpioirq_wait(2u) == 0u)
    {
        gext_kv("GPIOIRQ", "wait2_timeout", 1);
        bad = 1;
        gpioirq_regs_line("timeout2");
    }
    (void)imx_gpio_key_stat(&count, &irq, &gpio, &need_rearm);
    gext_kv("GPIOIRQ", "count2", (int32)count);
    gext_kv("GPIOIRQ", "need_rearm2", (int32)need_rearm);
    if((count != 2u) || (need_rearm != 1u))
    {
        bad = 1;
    }
    gpioirq_regs_line("after2");

    /* 唤醒源与亲和性的读数：这两条刻意选「本档说不出话」的方向 ——
     * irq_chip 没有实现 irq_set_wake（i.MX6UL 的唤醒在 GPC 里，GPIO 这一层
     * 本来就没有唤醒位），所以 enable_irq_wake 必须回 -EOPNOTSUPP 且**不记账**；
     * 亲和性在单核上只接受带 CPU0 的掩码，给一个 CPU1 就回 -EINVAL。三句都
     * 是 fail-closed：答不上来就明确拒绝，绝不假装配好。 */
    {
        struct cpumask empty_mask;
        int32 wrc = enable_irq_wake((unsigned int)irq);
        int32 wdp = irq_get_wake_depth((unsigned int)irq);
        int32 arc = irq_set_affinity_hint((unsigned int)irq, cpumask_of(0u));
        int32 erc;
        int32 brc;

        cpumask_clear(&empty_mask);
        erc = irq_set_affinity_hint((unsigned int)irq, &empty_mask);
        brc = irq_set_affinity((unsigned int)irq, cpumask_of(1u));
        gext_kv("GPIOIRQ", "wake_rc", wrc);
        gext_kv("GPIOIRQ", "wake_depth", wdp);
        gext_kv("GPIOIRQ", "aff_hint_rc", arc);
        gext_kv("GPIOIRQ", "aff_empty_rc", erc);
        gext_kv("GPIOIRQ", "aff_cpu1_rc", brc);
        if((wrc != -EOPNOTSUPP) || (wdp != 0) || (arc != 0) ||
           (erc != -EINVAL) || (brc != -EINVAL))
        {
            bad = 1;
        }
    }

    /* 域层读数：5 个域（每路一个）、160 条映射（5×32）、每条真中断一次
     * generic 与一次 chained。bad/type_missing 必须是 0 —— 前者是"域层被
     * 乱调用"，后者是"触发类型没编程上"（本档 chip 实现了 set_type，漏掉
     * 就说明 request_irq 的上使能次序坏了）。 */
    if(arkrtos_ldrv_irq_domain_stats(&ds) == 0)
    {
        gext_kv("GPIOIRQ", "domains", (int32)ds.domains);
        gext_kv("GPIOIRQ", "maps", (int32)ds.maps);
        gext_kv("GPIOIRQ", "descs", (int32)ds.descs);
        gext_kv("GPIOIRQ", "generic", (int32)ds.generic_calls);
        gext_kv("GPIOIRQ", "chained", (int32)ds.chained_calls);
        gext_kv("GPIOIRQ", "bad", (int32)ds.bad_calls);
        gext_kv("GPIOIRQ", "type_missing", (int32)ds.type_missing);
        gext_kv("GPIOIRQ", "wake_lines", (int32)ds.wake_lines);
        gext_kv("GPIOIRQ", "wake_refused", (int32)ds.wake_refused);
        gext_kv("GPIOIRQ", "affinity_set", (int32)ds.affinity_set);
        gext_kv("GPIOIRQ", "affinity_refused", (int32)ds.affinity_refused);
        if((ds.domains != 5u) || (ds.maps != 160u) ||
           (ds.generic_calls != 2u) || (ds.chained_calls != 2u) ||
           (ds.bad_calls != 0u) || (ds.type_missing != 0u) ||
           (ds.wake_lines != 0u) || (ds.wake_refused != 1u) ||
           (ds.affinity_set != 1u) || (ds.affinity_refused != 2u))
        {
            bad = 1;
        }
    }
    else
    {
        bad = 1;
    }

    if(bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[GPIOIRQ] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[GPIOIRQ] FAIL\n");
    }
}
#endif /* ARKRTOS_USE_IRQ */

#endif /* ARKRTOS_USE_LINUX_DRV */

#if (ARKRTOS_USE_IRQ == 1)
/* ============================================================
 * 内核中断核心的端到端读数（[IRQ] 行）
 * @details 判据全在 tools/qemu_a7_kernel_gate.py 的 IRQ 档里逐条对账。
 *
 *          为什么值得单独一段：直接调处理器不叫「中断能用」。这里每一跳都是
 *          真的 —— GIC 收到 GICD_SGIR 写 → 挂起 → CPU 取 IRQ 异常 →
 *          a7_irq_dispatch 读到 IAR → arkrtos_irq_dispatch 查表 → 调处理器
 *          → 写 GICC_EOIR → 回到这里。少任何一跳，读数就对不上：
 *            - 控制器没登记：attach 返回 -3，hits 永远是 0；
 *            - 没真的投递（比如实现成「直接调 handler」）：orphan 段的
 *              unclaimed 不会涨 —— 「直接调用」没有线号可查，也验不出应答；
 *            - 忘了 EOI：SGI 是边沿型不会活锁，但同样的错落在 SPI 上是会
 *              卡死的；所以应答路径必须每次都走（核心对「没人认领」的线也
 *              应答，读数看 unclaimed 与后续行的继续输出）；
 *            - 屏蔽语义**不在这里验**：GICv2 的 SGI 是 RAO/WI（永远使能、
 *              不可屏蔽），硬件不配合；那段读数本身就是这条架构事实的记录，
 *              真正的屏蔽/嵌套语义由宿主用例 test_irq_host.c 用假控制器验。
 *
 *          跑在调度起来之前（与 ldrv_demo 同位置）：单线程、读数确定。
 * ============================================================ */
#define IRQ_DEMO_LINE   3u    /* SGI 3：自检用的那条线 */
#define IRQ_DEMO_ORPHAN 4u    /* SGI 4：故意不挂处理器，验「不吞中断」 */

static volatile uint32 s_irq_hits;
static volatile uint32 s_irq_arg_ok;
static volatile uint32 s_irq_last;

static int32 irq_demo_handler(uint32 irq, void *arg)
{
    if(irq == IRQ_DEMO_LINE)
    {
        s_irq_hits++;
    }
    if(arg == (void *)&s_irq_hits)
    {
        s_irq_arg_ok++;
    }
    s_irq_last = irq;
    return 0;
}

static uint32 irq_unclaimed(void)
{
    arkrtos_irq_stats_t st;

    if(arkrtos_irq_stats(&st) != 0)
    {
        return 0xFFFFFFFFu;
    }
    return st.unclaimed;
}

static void irq_demo(void)
{
    arkrtos_irq_stats_t st;
    int32 bad = 0;
    int32 rc;
    uint32 u0;
    uint32 h0;

    /* 本段只看「自己贡献的那部分」：更早的 GPIO 中断链演示已经用
     * generic_handle_irq 记过 handled，绝对计数不再属于本演示。 */
    h0 = 0u;
    if(arkrtos_irq_stats(&st) == 0)
    {
        h0 = st.handled;
    }
    ARKRTOS_CONSOLE_PRINTF("[IRQ] core max=%lu", (unsigned long)(arkrtos_irq_max()));
    rc = arkrtos_irq_attach(IRQ_DEMO_LINE, irq_demo_handler,
                            (void *)&s_irq_hits, "sgi3-demo");
    ARKRTOS_CONSOLE_PRINTF(" attach=%lu%c", (unsigned long)((uint32)rc), '\n');
    if(rc != 0)
    {
        bad++;
    }

    /* 一次真投递 */
    arkrtos_port_irq_inject(IRQ_DEMO_LINE);
    ARKRTOS_CONSOLE_PRINTF("[IRQ] raise hits=%lu arg=%lu last=%lu%c", (unsigned long)(s_irq_hits), (unsigned long)(s_irq_arg_ok), (unsigned long)(s_irq_last), '\n');
    if((s_irq_hits != 1u) || (s_irq_arg_ok != 1u) || (s_irq_last != IRQ_DEMO_LINE))
    {
        bad++;
    }

    /* 再投递一次：同一处理器能重复叫起来（不是"只认第一次"的边沿配置错误） */
    arkrtos_port_irq_inject(IRQ_DEMO_LINE);
    ARKRTOS_CONSOLE_PRINTF("[IRQ] again hits=%lu%c", (unsigned long)(s_irq_hits), '\n');
    if(s_irq_hits != 2u)
    {
        bad++;
    }

    /* 屏蔽：这里要如实记一条**架构事实** —— GICv2 的 SGI 位 ISENABLER0/ICENABLER0
     * [15:0] 是 RAO/WI：SGI **永远使能、不可屏蔽**。所以软件账本说「已屏蔽」，
     * 硬件照样投递。这段读数就是那个事实本身（hits 仍然 +1），不是缺陷：
     *   - 若某颗芯片/某个模型真的按 ICENABLER 屏蔽了 SGI，这一行会变成 +0，
     *     门禁立刻报出来（说明我们对这条架构约束的理解或 QEMU 行为变了）；
     *   - 屏蔽语义（disable 嵌套、enable 平衡）由宿主用例 test_irq_host.c
     *     用假控制器逐条验，不在这里演戏。
     * SPI/PPI 上是真屏蔽 —— 但 GICv2 的 SPI/PPI 不能软件触发，没法在自检里
     * 造出来，那正是需要一条真设备的场合。 */
    rc = arkrtos_irq_disable(IRQ_DEMO_LINE);
    arkrtos_port_irq_inject(IRQ_DEMO_LINE);
    ARKRTOS_CONSOLE_PRINTF("[IRQ] sgi_rao_wi disable=%lu masked=%lu hits=%lu%c", (unsigned long)((uint32)rc), (unsigned long)(arkrtos_irq_is_masked(IRQ_DEMO_LINE)), (unsigned long)(s_irq_hits), '\n');
    if((rc != 0) || (arkrtos_irq_is_masked(IRQ_DEMO_LINE) != 1u) || (s_irq_hits != 3u))
    {
        bad++;
    }

    /* 复使能：账本回到"未屏蔽"，再投递一次照样能进（s_irq_hits=4） */
    rc = arkrtos_irq_enable(IRQ_DEMO_LINE);
    arkrtos_port_irq_inject(IRQ_DEMO_LINE);
    ARKRTOS_CONSOLE_PRINTF("[IRQ] enable enable=%lu masked=%lu hits=%lu%c", (unsigned long)((uint32)rc), (unsigned long)(arkrtos_irq_is_masked(IRQ_DEMO_LINE)), (unsigned long)(s_irq_hits), '\n');
    if((rc != 0) || (arkrtos_irq_is_masked(IRQ_DEMO_LINE) != 0u) || (s_irq_hits != 4u))
    {
        bad++;
    }

    /* enable 多于 disable：记账错误必须报出来，不能静默加一 */
    rc = arkrtos_irq_enable(IRQ_DEMO_LINE);
    ARKRTOS_CONSOLE_PRINTF("[IRQ] over_enable=%lu%c", (unsigned long)((uint32)rc), '\n');
    if(rc >= 0)
    {
        bad++;
    }

    /* 摘掉处理器后投递：没人认领，但必须应答（不吞），系统继续往下跑 */
    rc = arkrtos_irq_detach(IRQ_DEMO_LINE);
    u0 = irq_unclaimed();
    arkrtos_port_irq_inject(IRQ_DEMO_ORPHAN);
    ARKRTOS_CONSOLE_PRINTF("[IRQ] orphan detach=%lu attached=%lu unclaimed+=%lu%c", (unsigned long)((uint32)rc), (unsigned long)(arkrtos_irq_attached(IRQ_DEMO_LINE)), (unsigned long)(irq_unclaimed() - u0), '\n');
    if((rc != 0) || (arkrtos_irq_attached(IRQ_DEMO_LINE) != 0u) ||
       ((irq_unclaimed() - u0) != 1u))
    {
        bad++;
    }

    /* 负向：越界线号 / 空处理器 / 未挂就 enable */
    rc = arkrtos_irq_attach(0x7FFu, irq_demo_handler, 0, "oob");
    ARKRTOS_CONSOLE_PRINTF("[IRQ] neg range=%lu", (unsigned long)((uint32)rc));
    rc = arkrtos_irq_attach(IRQ_DEMO_LINE, 0, 0, "null");
    ARKRTOS_CONSOLE_PRINTF(" null=%lu", (unsigned long)((uint32)rc));
    rc = arkrtos_irq_enable(IRQ_DEMO_LINE);
    ARKRTOS_CONSOLE_PRINTF(" unbound=%lu%c", (unsigned long)((uint32)rc), '\n');
    if(rc != ARKRTOS_IRQ_ERR_STATE)
    {
        bad++;
    }

    if(arkrtos_irq_stats(&st) != 0)
    {
        bad++;
    }
    ARKRTOS_CONSOLE_PRINTF("[IRQ] stats chips=%lu lines=%lu attached=%lu dispatches=%lu handled=%lu hdelta=%lu unclaimed=%lu bad=%lu enable_fail=%lu%c", (unsigned long)(st.chips), (unsigned long)(st.lines), (unsigned long)(st.attached), (unsigned long)(st.dispatches), (unsigned long)(st.handled), (unsigned long)(st.handled - h0), (unsigned long)(st.unclaimed), (unsigned long)(st.bad_call), (unsigned long)(st.enable_fail), '\n');

    /* 处理器认领的次数必须与 hits 对得上：差一条就说明「答复」与「记账」
     * 不在同一条路上（比如分发成功但处理器被调了两次）。 */
    if((st.handled - h0) != s_irq_hits)
    {
        bad++;
    }
    ARKRTOS_CONSOLE_PRINTF("[IRQ] %s", (bad == 0) ? "PASS\n" : "FAIL\n");
}

#endif /* ARKRTOS_USE_IRQ */

static void arkrtos_start_idle(void)
{
    uint32 sp = (uint32)(&s_idle_stack[IDLE_STACK_WORDS]);

    /* A-profile 的 sp 至少 4 字节对齐（LDRD 只要求 4），这里按 8 对齐是
     * AAPCS 的公共接口要求，也让后面构造 64 字节帧时不用再补。 */
    sp &= ~0x7u;

    #if (ARKRTOS_USE_STACK_GUARD == 1)
    /* 必须在 enter_idle 之前布防：这一刻 idle 栈还没被当作栈用，
     * 整段填图案是安全的；进入之后 main 的活帧就搬到这块栈上了。 */
    arkrtos_stack_guard_watch_context((uint32)(&s_idle_stack[0]),
                                      (uint32)sizeof(s_idle_stack), sp);
    #endif

    arkrtos_port_enter_idle(sp, 1u);

    arkrtos_port_start_timer(ARKRTOS_TICK_PERIOD_US);

    arkrtos_port_switch_enable();

    for(;;)
    {
        ARKRTOS_WFI();
    }
}

#if (ARKRTOS_USE_LDRVFS == 1)
/* ============================================================
 * LDRVFS：把驱动 shim 的两张登记表挂成 /sys（[LDRVFS] 行）
 * @details 每一条读数都走**命名空间**而不是 C 入口。要证明的四件事：
 *          1) 目录树来自登记表：列出的就是登记过的，注销掉的设备不再出现；
 *          2) 读是现读现生成、写落到 store：经 /sys 写一个属性，再读回来；
 *          3) 错误口径沿用 shim：只读属性写回 ARK_E_ROFS，不存在的名字回
 *             ARK_E_NOENT，打开目录回 ARK_E_ISDIR；
 *          4) debugfs 名字里的 '/' 就是命名空间里的 '/'（`lvfs/count`）。
 *
 *          设备用本段自己的 `ldrvfs-probe`（不是 tmp105）：i2c_demo 结束时
 *          已经把它注销了，正好顺带证明「注销后 /sys 上不再列出它」。
 *          跑之前必须 arkrtos_vfs_init()：/sys 是 VFS 里的一个挂载点。
 * ============================================================ */
static int32 s_ldrvfs_bad;
static uint32 s_ldrvfs_u32;
static uint32 s_ldrvfs_val;
static struct device s_ldrvfs_dev;

static ssize_t ldrvfs_val_show(struct device *dev, struct device_attribute *a,
                               char *buf)
{
    (void)dev; (void)a;
    return sysfs_emit(buf, "%u\n", s_ldrvfs_val);
}

static ssize_t ldrvfs_val_store(struct device *dev, struct device_attribute *a,
                                const char *buf, size_t count)
{
    uint32 v = 0u;
    size_t i = 0u;

    (void)dev; (void)a;
    while ((i < count) && (buf[i] >= '0') && (buf[i] <= '9'))
    {
        v = (v * 10u) + (uint32)(buf[i] - '0');
        i++;
    }
    if (i == 0u)
    {
        return -EINVAL;
    }
    s_ldrvfs_val = v;
    return (ssize_t)count;
}

static ssize_t ldrvfs_ro_show(struct device *dev, struct device_attribute *a,
                              char *buf)
{
    (void)dev; (void)a;
    return sysfs_emit(buf, "ro\n");
}

static DEVICE_ATTR_RW(ldrvfs_val);
static DEVICE_ATTR_RO(ldrvfs_ro);

static void ldrvfs_kv(const char *key, int32 got, int32 want)
{
    gext_kv("LDRVFS", key, got);
    if(got != want)
    {
        s_ldrvfs_bad = 1;
    }
}

/* 按路径读一个小文件：开、读、关，返回长度（负数为错误码）。 */
static int32 ldrvfs_read(const char *path, char *buf, uint32 cap)
{
    int32 h;
    int32 n;

    h = arkrtos_vfs_app_open(path, ARKRTOS_VFS_O_RDONLY);
    if(h < 0)
    {
        return h;
    }
    n = arkrtos_vfs_app_read(h, (uint8 *)buf, cap - 1u);
    (void)arkrtos_vfs_app_close(h);
    if(n >= 0)
    {
        buf[n] = '\0';
    }
    return n;
}

/* 按路径写一个小文件：开（写）、写、关，返回写入长度（负数为错误码）。 */
static int32 ldrvfs_write(const char *path, const char *text, uint32 len)
{
    int32 h;
    int32 n;

    h = arkrtos_vfs_app_open(path, ARKRTOS_VFS_O_WRONLY);
    if(h < 0)
    {
        return h;
    }
    n = arkrtos_vfs_app_write(h, (const uint8 *)text, len);
    (void)arkrtos_vfs_app_close(h);
    return n;
}

/* 目录列举的记账：总数、目录/文件数、以及几个必须出现的名字。 */
#define LDRVFS_WANT   5u
static const char *const s_ldrvfs_want[LDRVFS_WANT] = {
    "devices", "kernel", "ldrvfs-probe", "ldrvfs_val", "count"
};

typedef struct
{
    uint32 count;
    uint32 dirs;
    uint32 files;
    uint32 hit[LDRVFS_WANT];
} ldrvfs_list_t;

static int ldrvfs_on_entry(const char *name, const arkrtos_vfs_stat_t *st,
                           void *arg)
{
    ldrvfs_list_t *l = (ldrvfs_list_t *)arg;
    uint32 i;

    l->count++;
    if((st->mode & ARKRTOS_VFS_S_IFMT) == ARKRTOS_VFS_S_IFDIR)
    {
        l->dirs++;
    }
    else
    {
        l->files++;
    }
    for(i = 0u; i < LDRVFS_WANT; i++)
    {
        if(clk_demo_streq(name, s_ldrvfs_want[i]) != 0)
        {
            l->hit[i]++;
        }
    }
    return 0;
}

static void ldrvfs_list(const char *dir, ldrvfs_list_t *l)
{
    int32 rc;
    uint32 i;

    l->count = 0u;
    l->dirs  = 0u;
    l->files = 0u;
    for(i = 0u; i < LDRVFS_WANT; i++)
    {
        l->hit[i] = 0u;
    }
    rc = arkrtos_vfs_list(dir, ldrvfs_on_entry, (void *)l);
    if(rc != 0)
    {
        ldrvfs_kv("list_rc", rc, 0);
    }
}

static void ldrvfs_demo(void)
{
    static struct dentry *dir;
    char buf[64];
    ldrvfs_list_t l;
    int32 rc;

    s_ldrvfs_bad = 0;
    s_ldrvfs_u32 = 7u;
    s_ldrvfs_val = 5u;

    /* ① 先有 VFS：/sys 是它的一个挂载点（幂等，重复调用不重复挂） */
    rc = arkrtos_vfs_init();
    ldrvfs_kv("vfs_init", rc, 0);

    /* ② 根的目录树来自登记：只有 devices 与 kernel 两项 */
    ldrvfs_list("/sys", &l);
    ldrvfs_kv("root_count", (int32)l.count, 2);
    ldrvfs_kv("root_dirs", (int32)l.dirs, 2);
    ldrvfs_kv("root_devices", (int32)l.hit[0], 1);
    ldrvfs_kv("root_kernel", (int32)l.hit[1], 1);

    /* ③ i2c_demo 已注销 tmp105：它的名字不许再出现在 /sys/devices 里
     *    （属性全摘掉就该从 owner 表里退出来，而不是留一个空壳） */
    ldrvfs_list("/sys/devices", &l);
    ldrvfs_kv("stale_dev", (int32)l.hit[2], 0);
    ldrvfs_kv("dev_is_dir", (int32)l.dirs, (int32)l.count);

    /* ④ 本段自己的一台设备：两个属性（rw + ro），走 device_create_file */
    s_ldrvfs_dev.init_name = "ldrvfs-probe";
    ldrvfs_kv("add_rw", device_create_file(&s_ldrvfs_dev, &dev_attr_ldrvfs_val), 0);
    ldrvfs_kv("add_ro", device_create_file(&s_ldrvfs_dev, &dev_attr_ldrvfs_ro), 0);

    ldrvfs_list("/sys/devices", &l);
    ldrvfs_kv("probe_dir", (int32)l.hit[2], 1);

    /* ⑤ 属性表：两个名字，都是普通文件 */
    ldrvfs_list("/sys/devices/ldrvfs-probe", &l);
    ldrvfs_kv("attr_count", (int32)l.count, 2);
    ldrvfs_kv("attr_files", (int32)l.files, (int32)l.count);
    ldrvfs_kv("attr_val", (int32)l.hit[3], 1);

    /* ⑥ 读是现读现生成、写落到 store 回调 */
    rc = ldrvfs_read("/sys/devices/ldrvfs-probe/ldrvfs_val", buf,
                     (uint32)sizeof(buf));
    ldrvfs_kv("val_len", rc, 2);
    ldrvfs_kv("val_read", (clk_demo_streq(buf, "5\n") != 0) ? 1 : 0, 1);
    rc = ldrvfs_write("/sys/devices/ldrvfs-probe/ldrvfs_val", "61", 2u);
    ldrvfs_kv("val_write", rc, 2);
    ldrvfs_kv("val_word", (int32)s_ldrvfs_val, 61);
    rc = ldrvfs_read("/sys/devices/ldrvfs-probe/ldrvfs_val", buf,
                     (uint32)sizeof(buf));
    ldrvfs_kv("val_readback", (clk_demo_streq(buf, "61\n") != 0) ? 1 : 0, 1);

    /* ⑦ 错误口径：只读属性写 -> ARK_E_ROFS；没这个名字 -> ENOENT；
     *    打开目录 -> 不是文件 */
    rc = ldrvfs_write("/sys/devices/ldrvfs-probe/ldrvfs_ro", "1", 1u);
    ldrvfs_kv("ro_write", rc, -9);           /* ARK_E_ROFS */
    rc = ldrvfs_read("/sys/devices/ldrvfs-probe/nope", buf, (uint32)sizeof(buf));
    ldrvfs_kv("noent", rc, -1);              /* ARK_E_NOENT */
    rc = arkrtos_vfs_app_open("/sys/devices/ldrvfs-probe", ARKRTOS_VFS_O_RDONLY);
    ldrvfs_kv("open_dir", (rc >= 0) ? 1 : -1, -1);

    /* ⑧ debugfs：本段自己登记一个目录 + 一个 u32 值，再看命名空间 */
    dir = debugfs_create_dir("lvfs", (struct dentry *)0);
    ldrvfs_kv("dbg_dir", (dir != (struct dentry *)0) ? 1 : 0, 1);
    ldrvfs_kv("dbg_add",
              (debugfs_create_u32("count", 0644, dir, &s_ldrvfs_u32)
               != (struct dentry *)0) ? 1 : 0, 1);

    ldrvfs_list("/sys/kernel/debug", &l);
    ldrvfs_kv("dbg_root", (int32)l.hit[1], 0);   /* no "kernel" here */
    ldrvfs_list("/sys/kernel/debug/lvfs", &l);
    ldrvfs_kv("dbg_sub_count", (int32)l.count, 1);
    ldrvfs_kv("dbg_sub_file", (int32)l.hit[4], 1);

    rc = ldrvfs_read("/sys/kernel/debug/lvfs/count", buf, (uint32)sizeof(buf));
    ldrvfs_kv("dbg_len", rc, 2);
    ldrvfs_kv("dbg_val", (clk_demo_streq(buf, "7\n") != 0) ? 1 : 0, 1);
    rc = ldrvfs_write("/sys/kernel/debug/lvfs/count", "42", 2u);
    ldrvfs_kv("dbg_write", rc, 2);
    ldrvfs_kv("dbg_word", (int32)s_ldrvfs_u32, 42);
    rc = ldrvfs_read("/sys/kernel/debug/lvfs/count", buf, (uint32)sizeof(buf));
    ldrvfs_kv("dbg_readback", (clk_demo_streq(buf, "42\n") != 0) ? 1 : 0, 1);

    /* ⑨ 不存在的 debugfs 名不编：/sys 上没有这一项 */
    rc = ldrvfs_read("/sys/kernel/debug/lvfs/nope", buf, (uint32)sizeof(buf));
    ldrvfs_kv("dbg_noent", rc, -1);

    /* ⑩ 摘掉属性后这台设备就该从 /sys/devices 上消失（不留空壳） */
    device_remove_file(&s_ldrvfs_dev, &dev_attr_ldrvfs_val);
    device_remove_file(&s_ldrvfs_dev, &dev_attr_ldrvfs_ro);
    ldrvfs_list("/sys/devices", &l);
    ldrvfs_kv("drop_dev", (int32)l.hit[2], 0);
    rc = ldrvfs_read("/sys/devices/ldrvfs-probe/ldrvfs_val", buf,
                     (uint32)sizeof(buf));
    ldrvfs_kv("drop_path", rc, -1);

    if(s_ldrvfs_bad == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[LDRVFS] PASS\n");
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[LDRVFS] FAIL\n");
    }
}
#endif /* ARKRTOS_USE_LDRVFS */


int main(void)
{
    int32 id_a;
    int32 id_b;
#if (ARKRTOS_USE_PRIV == 1)
    int32 id_u;
#endif
#if (ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_A7_USER_FAULT == 1)
    int32 id_f;
#endif
#if (ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_A7_FPU == 1)
    int32 id_v;
    int32 id_w;
#endif
#if (ARKRTOS_USE_LINUX_ABI == 1)
    int32 id_lx;
#endif

    arkrtos_port_board_init();

#if (ARKRTOS_USE_MMU_PER_TASK == 1) || (ARKRTOS_USE_PAGING == 1)
    /* MMU bring-up 必须在任何任务起来之前：内核表是恒等映射（VA == PA），所以
     * 打开它不改任何地址，只是让权限位开始生效。此后每次切换到用户任务，
     * port 会把 TTBR0 换成该任务自己的那张表（见 arkrtos_port.c 的两处钩子）。 */
    a7_mmu_init();
#endif

    arkrtos_cfg_load();

    /* 任务先注册、再开中断：irq_init() 之后节拍随时可能来，
     * 那时任务表必须已经就位（顺序见 arkrtos_init.h 文件头 1~8 步）。 */
    id_a = arkrtos_task_register(task_a, s_stack_a, sizeof(s_stack_a), 10u, 0u);
    id_b = arkrtos_task_register(task_b, s_stack_b, sizeof(s_stack_b), 11u, 0u);
#if (ARKRTOS_USE_PRIV == 1)
    /* 只把这一个任务降成用户态：A / B 仍是特权任务，同一份镜像里两种
     * 帧并存 —— 切换若把 CPSR 恢复错，特权任务下一轮就会取指异常，
     * 不需要额外的判据。 */
    id_u = arkrtos_task_register(task_u, s_stack_u, sizeof(s_stack_u), 12u, 0u);
    if(id_u > 0)
    {
        arkrtos_task_table[id_u - 1].is_priv = 0u;
        s_u_tid = id_u;
    }
#endif
#if (ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_A7_USER_FAULT == 1)
    /* 故障回收用例：同样是用户任务（is_priv = 0），优先级排在 U 之后。 */
    id_f = arkrtos_task_register(task_f, s_stack_f, sizeof(s_stack_f), 13u, 0u);
    if(id_f > 0)
    {
        arkrtos_task_table[id_f - 1].is_priv = 0u;
        s_f_tid = id_f;
    }
#endif

#if (ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_A7_FPU == 1)
    /* 浮点夹具：两个特权任务，优先级排在用户任务之后，让用户态读数先稳定。 */
    id_v = arkrtos_task_register(task_v, s_stack_v, sizeof(s_stack_v), 14u, 0u);
    id_w = arkrtos_task_register(task_w, s_stack_w, sizeof(s_stack_w), 15u, 0u);
#endif
#if (ARKRTOS_USE_LINUX_ABI == 1)
    /* LX 演示任务排在最后：先让 A/B/U/F/V/W 的读数稳定，再走文件系统与装载器。
     * 装载出来的用户程序自己占一个地址空间（共 ARCH_PAGING_APPS_MAX 个）。 */
    id_lx = arkrtos_task_register(task_lx, s_stack_lx, sizeof(s_stack_lx), 16u, 0u);
#endif

#if (ARKRTOS_USE_PRIV == 1)
    /* 用户页是 NOLOAD 段（不占镜像体积），RAM 上电内容不确定，必须自己清零。
     * 放在注册之后、开中断之前：任务只可能在 start_idle 之后被切上 CPU。 */
    user_page_reset(&s_upage_u);
#if (ARKRTOS_USE_A7_USER_FAULT == 1)
    user_page_reset(&s_upage_f);
    /* task_f 第一趟要读的「内核地址」由这里发下来：用户页里只存地址，不存
     * 值 —— 值留在内核 .data，用户态越过页表就是 DABT。 */
    s_upage_f.kmark = (uint32)(unsigned long)&s_kernel_marker;
    /* 只读页的 magic 由内核写（PL1 可写），用户态只读：能读到它证明只读
     * 映射本身是通的，再去写它才是有意义的一次越权。 */
    s_ro_page[0] = RO_PAGE_MAGIC;
#endif

#if (ARKRTOS_USE_MMU_PER_TASK == 1)
    /* 把每个用户任务绑到它自己那一页：页表在该页所在的 1 MiB 段上建 L2，
     * 只给这一页 PL0 可读写，其余保持 PL1 独占。未登记的用户任务会在切换
     * 时打一次告警并退回内核表（隔离对该任务失效），不静默降级。 */
    if(id_u > 0)
    {
        a7_mmu_per_task_register(id_u,
                                 (uint32)(unsigned long)&s_upage_u);
    }
#if (ARKRTOS_USE_A7_USER_FAULT == 1)
    if(id_f > 0)
    {
        a7_mmu_per_task_register(id_f,
                                 (uint32)(unsigned long)&s_upage_f);
    }
    /* 同一个任务再登记一页用户只读：多段权限的第一档。 */
    a7_mmu_per_task_register_ro(id_f, (uint32)(unsigned long)&s_ro_page);
#endif
#endif /* ARKRTOS_USE_MMU_PER_TASK */
#endif /* ARKRTOS_USE_PRIV */

    arkrtos_port_irq_init();

    arkrtos_kernel_module_init();

#if (ARKRTOS_USE_LINUX_DRV == 1)
    /* Linux 驱动层自证：探测在调度起来之前一次做完（单线程、读数确定）。
     * 板级已在 arkrtos_dev_board_init() 里登记好 platform 设备。 */
    ldrv_demo();
    gpiod_demo();
    gpio_ext_demo();
    regmap_demo();
    pinctrl_demo();
    dma_demo();
    sg_demo();
    dma_pool_demo();
    dma_mask_demo();
    clk_demo();
    sysfs_demo();
    debugfs_demo();
    dmaeng_demo();
    i2c_demo();
    spi_demo();
    iommu_demo();
    gpio_irq_demo();
#if (ARKRTOS_USE_LDRVFS == 1)
    /* /sys：把上面两张登记表挂成命名空间（必须在 i2c/debugfs 之后，
     * 那时 tmp105 的属性才存在） */
    ldrvfs_demo();
#endif
#endif

#if (ARKRTOS_USE_IRQ == 1)
    /* 内核中断核心自证：真 GIC 投递 → 异常入口 → 分发 → 处理器 → 应答。
     * 放在调度之前，与 ldrv_demo 同位置（单线程、读数确定）。 */
    irq_demo();
#if (ARKRTOS_USE_LINUX_DRV == 1)
    /* 共享线/线程化演示放在 [IRQ] 自证之后：那一段按 hits 逐条对账派发次数，
     * 先跑这里会把它读到的 handled 计数污染掉。 */
    irq_ext_demo();
#endif
#endif

#if (ARKRTOS_USE_PAGING == 1)
    /* 页表后端的一趟自证：窗口 VA 在两个空间里指向不同物理帧（见 a7pg_probe） */
    a7pg_probe();
#endif

    s_sem = arkrtos_sem_create_internal("imx6ull", 0);

    ARKRTOS_CONSOLE_PRINTF("\n[ark] mcimx6ul-evk cortex-a7 bring-up\n[ark] task_a=%lu task_b=%lu", (unsigned long)((uint32)id_a), (unsigned long)((uint32)id_b));
#if (ARKRTOS_USE_PRIV == 1)
    ARKRTOS_CONSOLE_PRINTF(" task_u=%lu", (unsigned long)((uint32)id_u));
#endif
#if (ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_A7_USER_FAULT == 1)
    ARKRTOS_CONSOLE_PRINTF(" task_f=%lu", (unsigned long)((uint32)id_f));
#endif
#if (ARKRTOS_USE_LINUX_ABI == 1)
    ARKRTOS_CONSOLE_PRINTF(" task_lx=%lu", (unsigned long)((uint32)id_lx));
#endif
    ARKRTOS_CONSOLE_PRINTF(" sem=%lu sysclk=%lu tick_us=%lu\n", (unsigned long)((uint32)s_sem), (unsigned long)(arkrtos_port_get_system_clock()), (unsigned long)(ARKRTOS_TICK_PERIOD_US));

    /* 每任务异常栈的栈顶地址：门禁判「四个任务四块不同的物理栈」。
     * 这是结构证据，与运行期水位线互补：水位线证明「在用」，地址证明
     * 「不是同一块」。 */
    ARKRTOS_CONSOLE_PRINTF("[ark] tstack a=%08lX b=%08lX", (unsigned long)(arkrtos_port_trap_stack_base(id_a)), (unsigned long)(arkrtos_port_trap_stack_base(id_b)));
#if (ARKRTOS_USE_PRIV == 1)
    ARKRTOS_CONSOLE_PRINTF(" u=%08lX", (unsigned long)(arkrtos_port_trap_stack_base(id_u)));
#endif
#if (ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_A7_USER_FAULT == 1)
    ARKRTOS_CONSOLE_PRINTF(" f=%08lX", (unsigned long)(arkrtos_port_trap_stack_base(id_f)));
#endif
    ARKRTOS_CONSOLE_PRINTF(" idle=%08lX\n", (unsigned long)(arkrtos_port_trap_stack_base(0)));

#if (ARKRTOS_USE_PRIV == 1)
    /* 用户页与内核标记的地址：门禁拿这一行当对账基准 ——
     *   kmark 是 task_f 第一趟要读的地址（期望 DABT 的 far == kmark），
     *   u/f   是两个用户任务各自被授予的那一页（期望落在 SLOT_RAM 池内、
     *         互不相同、4 KB 对齐）。
     *   ro    是 task_f 额外登记的那一页用户只读页（期望 4 KB 对齐、在池内、
     *         与 u/f 三者互不相同）：用户态读得到、写就 DABT。
     * MMU 没打开时 u/f 仍是「登记值」，但页表不会用它 —— 门禁按这一行前面
     * 有没有 `[ark] mmu on` 分流判据，不会把「登记了」当成「隔离生效了」。 */
    ARKRTOS_CONSOLE_PRINTF("[ark] mmu on=%lu u=%08lX", (unsigned long)((uint32)ARKRTOS_USE_MMU_PER_TASK), (unsigned long)((uint32)(unsigned long)&s_upage_u));
#if (ARKRTOS_USE_A7_USER_FAULT == 1)
    ARKRTOS_CONSOLE_PRINTF(" f=%08lX", (unsigned long)((uint32)(unsigned long)&s_upage_f));
    ARKRTOS_CONSOLE_PRINTF(" ro=%08lX", (unsigned long)((uint32)(unsigned long)&s_ro_page));
#endif
    ARKRTOS_CONSOLE_PRINTF(" kmark=%08lX slot_base=%08lX slot_total=%08lX\n", (unsigned long)((uint32)(unsigned long)&s_kernel_marker), (unsigned long)((uint32)SLOT_RAM_BASE), (unsigned long)((uint32)SLOT_RAM_TOTAL));

    /* 浮点现场保存横幅：on=1 时给出两个夹具的任务号，门禁据此判 `[V]`/`[W]`
     * 两组读数；on=0 时不得出现这两组行（否则就是把「没开」当成「开了」）。 */
    ARKRTOS_CONSOLE_PRINTF("[ark] fpu on=%lu", (unsigned long)((uint32)ARKRTOS_USE_A7_FPU));
#if (ARKRTOS_USE_A7_FPU == 1)
    ARKRTOS_CONSOLE_PRINTF(" v=%lu w=%lu", (unsigned long)((uint32)id_v), (unsigned long)((uint32)id_w));
#endif
    ARKRTOS_CONSOLE_PRINTF("\n");
#endif

    arkrtos_start_idle();

    return 0;
}

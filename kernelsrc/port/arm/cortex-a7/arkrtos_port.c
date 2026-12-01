/**
* @file arkrtos_port.c
* @brief Ark RTOS Cortex-A7（ARMv7-A，A32 状态）移植层实现
* @details 实现 arkrtos_hal.h 声明的全部硬件抽象接口。目标载体是 QEMU 的
*          `mcimx6ul-evk`（i.MX6ULL）与真硅 i.MX6ULL，两者只有 GIC/UART/定时器
*          的基址不同，这些常量全部来自板级配置头，本文件只出现架构约定。
*
*          ## 与 Cortex-M 移植的对应关系（内核侧零改动）
*
*          | Cortex-M              | 本移植（A-profile）                |
*          |-----------------------|------------------------------------|
*          | SVC 异常（8 位立即数）| SVC 异常（A32 立即数低 8 位同一口径）|
*          | PendSV 切换           | **就地切换**（无 PendSV 可用）      |
*          | SysTick 节拍          | ARMv7 通用定时器 CNTP（PPI 29/30）  |
*          | 硬件自动压栈异常帧    | SRSDB + stmia 手写 72 字节帧        |
*          | PRIMASK               | CPSR.I（cpsid i / cpsie i）         |
*          | IPSR != 0 判在中断里  | 软件计数 s_in_trap                  |
*
*          ## 为什么没有「挂起切换」
*
*          ARMv7-A 没有 PendSV：异常向量是固定的 8 条，没有可编程优先级的
*          软件异常（GIC 的 SGI 是核间/等级中断，拿它做单核切换会让「谁
*          打断谁」不可判定）。于是与 LoongArch64 同一套拆分：任务上下文里
*          就地构造帧并 rfeia；异常里只置 s_switch_pending，由 a7_trap_c()
*          出口结算。两条路径共用同一种 72 字节帧。
*
*          ## GIC 只用 group0（实测结论，不是偏好）
*
*          QEMU 的 A7MPCore 模型 `GICD_TYPER.bit10 = 1`（有安全扩展），但
*          **group1 中断不投递**：pending 位竖着、GICC_IAR/HPPIR 回 1022
*          （GICv2 里 1022 = 该中断所属组在本接口上不投递）。同一根线改成
*          group0 之后立刻正常（实测 IAR=0x1d、spurious=0）。真硅上 group0
*          走 nFIQ，所以 `_fiq` 与 `_irq` 接的是同一段入口；两种载体对上层
*          完全一致。这条实测记录同步写在
*          docs/QEMU模拟器移植与验证.md §15.3。
*
*          ## 定时器用 CNTP（PPI 29/30）
*
*          ARMv7 的 CP15 `CNTP_*` 按 SCR.NS 分组：复位后 SCR.NS=0，CP15
*          操作的是「安全态物理定时器」，中断号是 **PPI 29**；非安全态
*          （Linux 在 NS 世界）看到的是 **PPI 30**。本 port 两条都使能、
*          分发器两条都认，并在 irq_init 里打印实际投递号（可证伪）。
*
*          ## 已知识别不了的边界
*
*          1) **User 模式已支持，但只有「特权级」这一层隔离**：
*             - 帧里有用户 sp 槽（字 13），每次恢复前由 A7_EXIT 装上 r13_usr；
*             - 首入只改帧（字 13 = 帧基址、CPSR 模式位 = User），
*               降权动作完全走 A7_EXIT 的同一条分支（见 a7_first_entry_fixup）；
*             - 内核帧压在任务栈顶，用户 sp 从帧基址往下长；两者**共用
*               同一个生长区** —— 用户代码向上越界就能压到内核帧，
*               这条要靠 MMU 页权限才堵得住，登记为欠账；
*             - 默认关（板级 ARKRTOS_USE_PRIV=0）：打开它是为了让 ELF/App
*               能以用户身份起跑，不是默认行为；
*          2) 没有 VFP/NEON 现场保存（板级 ARKRTOS_USE_FPU=0）；
*          3) MMU **已打开**（SCTLR.M=1，4096 条 1 MiB 恒等映射段），但段表
*             是唯一一张：所有段 AP = 0x0C00（PL1 与 PL0 都可读写）⇒ 用户任务
*             能访问全部物理内存。按任务页表未做，这一条与上面「共用生长区」
*             是同一个缺口的两面；
*          4) 未定义/中止默认致命：打印现场后 wfi，不假装能恢复。
*             唯一的例外是 ARKRTOS_USE_A7_USER_FAULT == 1：当故障帧的 CPSR
*             模式位是 User、且当前任务在任务表里标注为 is_priv == 0 时，
*             判为「用户任务自己踩雷」，打印现场后**复用**内核既有的
*             arkrtos_cpu_fault_handler() 重启该任务（重建初始帧、任务号不变）；
*             内核上下文的故障仍一律致命（内核 bug 被悄悄重启比停机更危险）。
*             详见 a7_user_fault_recover()。
*
* @author xw
*/

#include "arkrtos_hal.h"
#include "arkrtos_task.h"
#include "arkrtos_config.h"
#include "arkrtos_cfg.h"        /* arkrtos_task_table：用户态故障回收要读 is_priv */
#include "arkrtos_irq.h"       /* 内核中断核心：GIC 作为控制器登记，线号交给它分发 */
#if (ARKRTOS_USE_A7_USER_FAULT == 1)
#include "arkrtos_fault.h"     /* arkrtos_fault_record() + USGFAULT/BUSFAULT */
#endif

#ifdef ARKRTOS_BOARD_CONFIG
#include ARKRTOS_BOARD_CONFIG
#endif

#if (ARKRTOS_USE_RTSTAT == 1)
#include "arkrtos_rt.h"
#endif

/* ============================================================
 * 板级符号（弱引用）
 * @details port 层不包含 board/<板>/arkrtos_board.h（换板时那个头会换）。
 *          控制台与故障输出都是板级的事，这里弱引用；没有板上实现时
 *          致命路径只 wfi，不假装打印过。
* ============================================================ */
extern void arkrtos_board_puts(const char *s) __attribute__((weak));
extern void arkrtos_board_putu(uint32 value) __attribute__((weak));
extern void arkrtos_board_puthex(uint32 value) __attribute__((weak));

#if (ARKRTOS_USE_MMU_PER_TASK == 1)
/* 平台层（arkrtos_a7_platform.c）的按任务页表接口。不整头包含 platform.h：
 * port 只需要这两个符号，包含平台头会把 UART/GIC/GPT 的声明一并拉进来。 */
void a7_mmu_use_kernel_table(void);
uint32 a7_mmu_use_task_table(int32 tid);
uint32 a7_mmu_user_stack_top(int32 tid);
#endif

#if (ARKRTOS_USE_A7_FPU == 1)
/* VFP/NEON 现场保存的汇编半段（arkrtos_context.S）。函数体里的 vstmia 等
 * 在 -mfloat-abi=soft 下只能由汇编写，C 侧只负责「什么时候存、存谁的」。 */
void a7_fp_save(uint32 *p);
void a7_fp_restore(const uint32 *p);
void a7_fp_hw_init(void);
#endif

/* ============================================================
 * CP15 / 协处理器访问
 * ============================================================ */
static inline uint32 a7_cpsr_read(void)
{
    uint32 v;

    __asm__ volatile("mrs %0, cpsr" : "=r"(v) :: "memory");
    return v;
}

static inline void a7_cpsid_i(void)
{
    __asm__ volatile("cpsid i" ::: "memory");
}

static inline void a7_cpsie_i(void)
{
    __asm__ volatile("cpsie i" ::: "memory");
}

static inline void a7_cpsid_if(void)
{
    __asm__ volatile("cpsid if" ::: "memory");
}

static inline void a7_cpsie_if(void)
{
    __asm__ volatile("cpsie if" ::: "memory");
}

/* CP15 c14：通用定时器（ARMv7 架构定时器）。
 * CNTFRQ / CNTPCT / CNTP_TVAL / CNTP_CTL 的编码是架构固定的。 */
static inline uint32 a7_cntfrq_read(void)
{
    uint32 v;

    __asm__ volatile("mrc p15, 0, %0, c14, c0, 0" : "=r"(v) :: "memory");
    return v;
}

static inline void a7_cntpct_read(uint32 *p_lo, uint32 *p_hi)
{
    uint32 lo;
    uint32 hi;

    __asm__ volatile("mrrc p15, 0, %0, %1, c14" : "=r"(lo), "=r"(hi) :: "memory");
    *p_lo = lo;
    *p_hi = hi;
}

static inline void a7_cntp_tval_write(uint32 v)
{
    __asm__ volatile("mcr p15, 0, %0, c14, c2, 0" :: "r"(v) : "memory");
}

static inline uint32 a7_cntp_ctl_read(void)
{
    uint32 v;

    __asm__ volatile("mrc p15, 0, %0, c14, c2, 1" : "=r"(v) :: "memory");
    return v;
}

static inline void a7_cntp_ctl_write(uint32 v)
{
    __asm__ volatile("mcr p15, 0, %0, c14, c2, 1" :: "r"(v) : "memory");
}

/* VBAR：VBAR 的低 5 位是保留位，写入前必须清零。 */
static inline void a7_vbar_write(uint32 v)
{
    __asm__ volatile("mcr p15, 0, %0, c12, c0, 0" :: "r"(v & ~0x1Fu) : "memory");
}

/* MPIDR：多核身份；单核上恒为 0，但仍然如实读，不写死。 */
static inline uint32 a7_mpidr_read(void)
{
    uint32 v;

    __asm__ volatile("mrc p15, 0, %0, c0, c0, 5" : "=r"(v) :: "memory");
    return v;
}

/* ============================================================
 * GIC（GICv2：Distributor + CPU Interface）
 * @details 两个基址来自板级：`arkrtos_board_config.h` 包含的
 *          `arkrtos_a7_platform_cfg.h` 给出 A7_GIC_DIST_BASE /
 *          A7_GIC_CPU_BASE；下面全是 GICv2 架构固定偏移，与芯片无关。
 *
 *          这里**故意不再写 #ifndef 兜底值**：兜底值就是「port 认识这颗
 *          芯片」，换一颗 A7 SoC 时会静默编成错地址（能打印、一进中断就丢），
 *          而不是在编译期报「你没告诉我 GIC 在哪」。
 * ============================================================ */

#define A7_GICD_CTLR        (*(volatile uint32 *)(A7_GIC_DIST_BASE + 0x000u))
#define A7_GICD_TYPER       (*(volatile uint32 *)(A7_GIC_DIST_BASE + 0x004u))
#define A7_GICD_IGROUPR     (*(volatile uint32 *)(A7_GIC_DIST_BASE + 0x080u))
#define A7_GICD_ISENABLER   (*(volatile uint32 *)(A7_GIC_DIST_BASE + 0x100u))
#define A7_GICD_ICENABLER   (*(volatile uint32 *)(A7_GIC_DIST_BASE + 0x180u))
#define A7_GICD_ICFGR       (*(volatile uint32 *)(A7_GIC_DIST_BASE + 0xC00u))
#define A7_GICD_IPRIORITYR  (*(volatile uint32 *)(A7_GIC_DIST_BASE + 0x400u))
#define A7_GICD_ITARGETSR   (*(volatile uint32 *)(A7_GIC_DIST_BASE + 0x800u))
/* 软件触发（SGI）：GICv2 规范偏移 0xF00。只有 0..15 能软件触发，目标过滤位
 * [25:24] = 0b10 = 只给发起请求的那颗核。它只服务自检：直接调处理器不是中断，
 * 必须让控制器真的投递一次，整条链路才算被验过。 */
#define A7_GICD_SGIR        (*(volatile uint32 *)(A7_GIC_DIST_BASE + 0xF00u))

#define A7_GICC_CTLR        (*(volatile uint32 *)(A7_GIC_CPU_BASE + 0x000u))
#define A7_GICC_PMR         (*(volatile uint32 *)(A7_GIC_CPU_BASE + 0x004u))
#define A7_GICC_IAR         (*(volatile uint32 *)(A7_GIC_CPU_BASE + 0x00Cu))
#define A7_GICC_EOIR        (*(volatile uint32 *)(A7_GIC_CPU_BASE + 0x010u))

#define A7_GIC_INT_SPURIOUS 1023u
#define A7_GIC_INT_GROUP1   1022u   /* 组1不吃：QEMU 模型上实测的返回值 */

/* 通用定时器的两条 PPI（见文件头「定时器用 CNTP」）。 */
#ifndef A7_TIMER_PPI
#define A7_TIMER_PPI        29u
#endif
#ifndef A7_TIMER_PPI_NS
#define A7_TIMER_PPI_NS     30u
#endif

/* 可观测读数：门禁与故障转储都读这几个，不许只靠串口文字。 */
volatile uint32 a7_port_irq_count = 0u;
volatile uint32 a7_port_last_iar = 0u;
volatile uint32 a7_port_spurious = 0u;
volatile uint32 a7_port_tick_reload = 0u;
volatile uint32 a7_port_tick_irqn = 0u;
volatile uint32 a7_port_trap_depth = 0u;

static volatile uint32 s_in_trap = 0u;
static volatile uint32 s_switch_ready = 0u;
static volatile uint32 s_switch_pending = 0u;
/* 就地切换前的原 CPSR 快照（arkrtos_context.S 在关中断后读它）。
 * 为什么不在汇编里现取：`mrs rX, cpsr` 会毁掉一个尚未入帧的活动寄存器，
 * 而 CPSID 之后读到的 I/F 已经不是原来那一份。C 侧在调用前读一次代价为零。 */
volatile uint32 arkrtos_a7_switch_cpsr = 0x13u;
static uint32 s_tick_reload = 0u;
#if (ARKRTOS_USE_TICKLESS == 1)
static uint32 s_sleep_time = 0u;
#endif
#if (ARKRTOS_USE_TASK_SWAP == 1)
static volatile uint32 *s_swap_frame = 0;
#endif

/* 板级控制台的三层包装（弱引用，未实现时静默）。前向声明放在这里，
 * 因为切换路径与 trap 入口都要打印调试/致命输出。 */
static void a7_puts(const char *s);
static void a7_putu(uint32 v);
static void a7_puthex(uint32 v);

/* 异常种类：与 arkrtos_context.S 的 A7_TRAP_* 一字不差。 */
#define A7_TRAP_UNDEF       1u
#define A7_TRAP_SVC         2u
#define A7_TRAP_PABT        3u
#define A7_TRAP_DABT        4u
#define A7_TRAP_IRQ         5u
#define A7_TRAP_FIQ         6u
#define A7_TRAP_RESERVED    7u
#define A7_TRAP_RESET       8u

/* ============================================================
 * CPU 控制
 * ============================================================ */
void arkrtos_port_wfi(void)
{
    __asm__ volatile("wfi" ::: "memory");
}

void arkrtos_port_wfe(void)
{
    __asm__ volatile("wfe" ::: "memory");
}

void arkrtos_port_nop(void)
{
    __asm__ volatile("nop" ::: "memory");
}

void arkrtos_port_isb(void)
{
    __asm__ volatile("isb" ::: "memory");
}

void arkrtos_port_dsb(void)
{
    __asm__ volatile("dsb" ::: "memory");
}

void arkrtos_port_dmb(void)
{
    __asm__ volatile("dmb" ::: "memory");
}

/* ============================================================
 * 原子操作与多核
 * @details LDREX/STREX 是 ARMv7 的独占访问原语，语义与 ARMv6K 之后的
 *          所有 A/R profile 一致。单核上 CPU ID 取 MPIDR[7:0]（真硅上
 *          恒 0），多核时如实返回硬件号。
 * ============================================================ */
uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect, uint32 new_value)
{
    uint32 old;
    uint32 status;

    do
    {
        __asm__ volatile("ldrex %0, [%1]" : "=r"(old) : "r"(p_addr) : "memory");
        if(old != expect)
        {
            __asm__ volatile("clrex" ::: "memory");
            return 0u;
        }
        __asm__ volatile("strex %0, %2, [%1]"
                         : "=&r"(status) : "r"(p_addr), "r"(new_value) : "memory");
    } while(status != 0u);

    return 1u;
}

uint32 arkrtos_port_cpu_id(void)
{
    return a7_mpidr_read() & 0xFFu;
}

void arkrtos_port_spin_hint(void)
{
    /* ARMv7 有 YIELD 提示；单核上退化为一条提示指令，无副作用。 */
    __asm__ volatile("yield" ::: "memory");
}

/* ============================================================
 * 中断开关与临界区
 * @details 返回值是**整份 CPSR**（与 Cortex-M 返回 PRIMASK 不同），
 *          exit_critical 只看 I 位：A-profile 的 I 位是 bit7。
 *          返回整份 CPSR 而不是一个布尔值，是为了让「进临界区之前
 *          已经关中断」这种嵌套情形不被重新打开。
 * ============================================================ */
#define A7_CPSR_I_BIT   0x00000080u

void arkrtos_port_disable_irq(void)
{
    a7_cpsid_i();
}

void arkrtos_port_enable_irq(void)
{
    /* **异常内部不允许开中断。** A-profile 的 CPSR 是每模式一份的 bank，异常
     * 入口已经把它置成 I=1；在异常处理程序里再 `cpsie i` 打开，节拍连接进来
     * 就成了嵌套异常 —— 而嵌套异常的出口一旦发生任务切换，外层处理程序的 C
     * 栈帧就再也回不去了（它那句 `s_in_trap--` 永远执行不到）。更糟的是
     * 嵌套帧压在**同一块栈**上，与外层 a7_trap_c 的 push 块重叠：外层的
     * `pop {...pc}` 会拿到被覆盖的垃圾，实测跳到 setUp 图案 0xcdcdcdd0 上
     * 取指、随后按中止停机。
     *
     * 异常返回时 rfeia 会按被打断时的 CPSR 恢复 I/F，所以这里不做事才是对的：
     * 该开的中断由 rfeia 负责开。这一条与 LoongArch64 port 的
     * arkrtos_port_enable_irq() 完全同构（同一类坑，同一个判据）。 */
    if(s_in_trap != 0u)
    {
        return;
    }

    a7_cpsie_i();
}

uint32 arkrtos_port_enter_critical(void)
{
    uint32 old = a7_cpsr_read();

    a7_cpsid_i();
    /* 关中断之后再插一道 DSB：保证之前发出的内存访问在任何后续
     * 中断/异常看到新状态之前完成（与其它 port 的 enter_critical 同序）。 */
    __asm__ volatile("dsb" ::: "memory");

#if (ARKRTOS_USE_RTSTAT == 1)
    arkrtos_rt_crit_enter();
#endif

    return old;
}

void arkrtos_port_exit_critical(uint32 state)
{
#if (ARKRTOS_USE_RTSTAT == 1)
    arkrtos_rt_crit_exit();
#endif

    /* **条件不能反过来。** A-profile 的 CPSR.I 是「置 1 = 关中断」，与
     * LoongArch 的 CRMD.IE、RISC-V 的 mstatus.MIE（置 1 = 开）方向相反：
     * 只有「进临界区之前是**开着**的」（I 位为 0）才需要在出口开回来；
     * 之前就已经关着（嵌套）的，出口必须保持关着。
     * 写成 `!= 0` 会同时犯两个错：从开着的上下文进来后永远不开中断（任务
     * 从此收不到节拍、调度器静默瘫痪），从关着的上下文进来却在出口开中断
     * （异常内的嵌套由 arkrtos_port_enable_irq 的 s_in_trap 门控兜住，但
     * 语义已经错了）。QEMU 上实测到的现象是：主流程里注入的 SGI 只能等
     * 某次 putc 的临界区尾巴「碰巧」开中断才被取到，读数随代码布局漂移。 */
    if((state & A7_CPSR_I_BIT) == 0u)
    {
        /* 走统一入口：异常内部由它压住不开（原因见 arkrtos_port_enable_irq） */
        arkrtos_port_enable_irq();
    }
}

uint8 arkrtos_port_in_isr(void)
{
    /* 任务也跑在 SVC 模式，所以「模式位」分不出中断里与任务里 ——
     * 用 trap 深度计数（与 LoongArch64 的 s_in_trap 同一手法）。 */
    return (s_in_trap != 0u) ? 1u : 0u;
}

/* ============================================================
 * 系统调用上下文
 * @details 帧布局见 arkrtos_context.S 文件头：r0-r12 在 [0..12]，
 *          用户 sp 在 [13]，被打断的 lr 在 [14]，[15] 保留（初始帧里放
 *          魔数，用来认出「这个任务还没跑过」），PC 在 [16]，CPSR 在 [17]。
 *          为什么要用户 sp 槽：r13_usr 是一个 CPU bank，不随任务走，
 *          用户任务被切走时必须把它的用户 sp 存进自己的帧，切回来再装回
 *          去 —— 详见 arkrtos_context.S 文件头第 5 条。
 * ============================================================ */
#define A7_FR_R0        0u
#define A7_FR_USP       13u
#define A7_FR_LR        14u
#define A7_FR_PAD       15u
#define A7_FR_PC        16u
#define A7_FR_CPSR      17u
#define A7_FRAME_WORDS  18u
#define A7_FRAME_BYTES  (A7_FRAME_WORDS * 4u)

/* 初始帧在保留字里的魔数：a7_switch_inline() 靠它区分「还没跑过的任务」
 * 与「跑到一半的任务」。0xA7B007 只是“A7 boot”的记号，任何值都行，
 * 只要不与真实使用中的保留字冲突 —— 保留字在运行期恒为 0。 */
#define A7_BOOT_MAGIC   0x00A7B007u

/* ============================================================
 * 每任务异常栈（SVC / IRQ / ABT / UNDEF 的 C 段运行栈）
 * @details **为什么需要专用栈**（踩出来的）：异常帧建在任务栈顶，帧基址
 *          以下的空间在 User 任务里正是用户栈的生长区。若 a7_trap_c()
 *          直接接着帧基址往下压自己的 C 帧（SVC 服务、中断分发、调度都是
 *          几百字节），就会覆盖用户任务已压栈的局部变量与返回地址，异常
 *          返回后用户代码跳到垃圾地址（实测 UNDEF）。所以入口把 sp 换到
 *          这块栈再进 C，C 返回帧指针后再换回来（A7_EXIT 需要 sp = 帧基址）。
 *
 *          **为什么逐任务**：全局单块会把「不可重入」升级成一条跨任务的
 *          隐含约束 —— 只要某条路径允许「任务 A 的异常 C 段被切到任务 B」
 *          （故障回收里 arkrtos_sched_activate() 就是这种），B 的异常帧就会
 *          压在 A 还在用的那块 C 栈上，冲掉 A 的返回地址。逐任务后约束退化
 *          为「同一任务不重入」，而入口第一件事是 cpsid if，单核下天然成立。
 *
 *          **选择时机**：入口宏只做 `ldr r2,=a7_trap_stack_cur; ldr sp,[r2]`
 *          —— 此刻还没有可用的 C 栈，读不了任务表。指针由两条**出口**按
 *          「即将恢复的那个任务」同步：a7_switch_inline()（任务上下文切换）
 *          与 a7_trap_c()（异常出口结算）。复位后到第一次切换之间指针默认
 *          指向 idle 块，那时只有 main 上下文会异常，用哪块都正确。
 *
 *          **水位线**：池子在 arkrtos_port_irq_init() 里整体填图案，之后
 *          按「从池底往上第一处非图案」反推历史最深用量，见
 *          arkrtos_port_trap_stack_watermark()。填充放在初始化而不是异常路径：
 *          4 KB 一次写进千条 store，在 62.5 MHz 上是几十微秒，不能放进
 *          中断延迟里。图案只在真正被写到的位置被破坏，因此反推得到的是
 *          **历史最坏**用量，不是「此刻」用量。
 *
 *          **容量**：实测 SVC 服务 + 调度 + 栈守护扫描最深约 1 KB，4 KB 留
 *          4 倍余量。池子 32 × 4 KB = 128 KB .bss（ker 链接断言 __bss_end <=
 *          KERNEL_RAM 覆盖它，KERNEL_RAM 约 7.9 MB）。
 *
 *          **已知边界**：tid 复用时水位线不清零，读数是上一任任务与本任的
 *          最大值（上界，不会低估）；栈守护（ARKRTOS_USE_STACK_GUARD）只扫
 *          任务栈与 idle 栈，不扫这块。
 * ============================================================ */
#define A7_TRAP_STACK_WORDS   1024u                 /* 4 KB / 任务 */
#define A7_TRAP_STACK_PATTERN 0xA7C0DE01u           /* 水位线图案（非 0、非指针形状） */

static uint32 s_trap_stack_pool[ARKRTOS_TASK_MAX_NUM][A7_TRAP_STACK_WORDS]
    __attribute__((aligned(8)));
static uint32 s_trap_stack_idle[A7_TRAP_STACK_WORDS] __attribute__((aligned(8)));

/* 用户任务（非特权）的**内核异常帧专用落点**：与用户栈、C 异常栈三者分开。
 * 背景：本 port 的异常帧固定落在「r13_svc - 72」。非 ELF 的用户任务里用户 sp
 * 就取帧基址（帧基址以上用户不碰），不冲突；但 ELF 程序的用户 sp = argv 起点
 * = 任务栈顶，帧就压在用户栈顶 72 字节上，两者互相踩（见 a7_first_entry_fixup
 * 的注释）。ELF 用户任务的帧搬到这里以后，r13_svc 由 A7_EXIT 从区基址恢复
 * （区基址 + 72），此后的 SVC/IRQ 都在本区重建帧，再不碰用户栈。
 * 每任务一块、静态分配：跨切换稳定（activate 记的就是这块地址），互不复用。
 * 只在 MMU_PER_TASK=0 档用到（MMU 档用户栈已搬到用户页尾、与内核帧天然
 * 分开），MMU 档不定义，免得 -Werror 报未用变量。 */
#if (ARKRTOS_USE_MMU_PER_TASK == 0)
static uint32 s_a7_user_frame[ARKRTOS_TASK_MAX_NUM][A7_FRAME_WORDS]
    __attribute__((aligned(8)));
#endif

/* 入口宏直接读这个指针（见 arkrtos_context.S）。默认 idle 块。 */
uint32 *a7_trap_stack_cur = &s_trap_stack_idle[A7_TRAP_STACK_WORDS];

/**
* @brief 池子整体填图案（水位线基线）
* @details 只在初始化调用一次；之后任何写入都会破坏图案，从而留下水位线。
*/
static void a7_trap_stack_pool_init(void)
{
    uint32 i;
    uint32 j;

    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        for(j = 0u; j < A7_TRAP_STACK_WORDS; j++)
        {
            s_trap_stack_pool[i][j] = A7_TRAP_STACK_PATTERN;
        }
    }
    for(j = 0u; j < A7_TRAP_STACK_WORDS; j++)
    {
        s_trap_stack_idle[j] = A7_TRAP_STACK_PATTERN;
    }
}

/**
* @brief 把异常 C 段栈切到 tid 对应的那一块（0 / 越界 = idle 块）
* @param tid 即将恢复的任务号（arkrtos_current_task_id 的口径，0 = idle）
* @details 只在两条出口调用，且调用时**已经不在**目标任务的异常栈上：
*          正要返回它，或被切到它。因此不需要任何重入保护。
*/
static void a7_trap_stack_select(int32 tid)
{
    if((tid > 0) && ((uint32)tid <= (uint32)ARKRTOS_TASK_MAX_NUM))
    {
        a7_trap_stack_cur = &s_trap_stack_pool[tid - 1][A7_TRAP_STACK_WORDS];
    }
    else
    {
        a7_trap_stack_cur = &s_trap_stack_idle[A7_TRAP_STACK_WORDS];
    }
}

/**
* @brief 该任务的异常栈顶地址（0 / 越界 = idle 块的栈顶）
* @details 用于门禁证明「每个任务用的是不同的物理栈」，不参与调度。
*/
uint32 arkrtos_port_trap_stack_base(int32 tid)
{
    if((tid > 0) && ((uint32)tid <= (uint32)ARKRTOS_TASK_MAX_NUM))
    {
        return (uint32)(unsigned long)&s_trap_stack_pool[tid - 1][A7_TRAP_STACK_WORDS];
    }

    return (uint32)(unsigned long)&s_trap_stack_idle[A7_TRAP_STACK_WORDS];
}

/**
* @brief 该任务异常栈的历史最深用量（字节；0 = 从没用过）
* @details 从池底往上找第一处非图案字：它以下的字数就是最深用量。容量不足
*          时返回值会顶到 A7_TRAP_STACK_WORDS*4，门禁据此判红。
*/
uint32 arkrtos_port_trap_stack_watermark(int32 tid)
{
    uint32 *p_base;
    uint32 k = 0u;

    if((tid <= 0) || ((uint32)tid > (uint32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }

    p_base = &s_trap_stack_pool[tid - 1][0];
    while((k < A7_TRAP_STACK_WORDS) && (p_base[k] == A7_TRAP_STACK_PATTERN))
    {
        k++;
    }

    return (uint32)((A7_TRAP_STACK_WORDS - k) * 4u);
}

uint32 arkrtos_port_syscall_num(void *p_exc_ctx)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;
    uint32 pc;
    uint32 insn;

    if(p_frame == 0)
    {
        return 0u;
    }

    /* PC 已经指向「SVC 的下一条指令」，所以 SVC 在 PC-4。
     * A32 的 SVC 编码是 0xEF000000 | imm24；内核现行两级分发只用低 8 位
     * （与 ARM Cortex-M 家族同一口径），高 16 位保留给将来扩号段。 */
    pc = p_frame[A7_FR_PC];
    if((pc < 4u) || ((pc & 3u) != 0u))
    {
        return 0u;
    }
    insn = *(volatile uint32 *)(pc - 4u);
    if((insn & 0xFF000000u) != 0xEF000000u)
    {
        /* 不是 SVC 指令：返回一个不可能被分发的号，让 SVC_Server 报错，
         * 而不是把任意数据当系统调用号执行。 */
        return 0xFFFFFFFFu;
    }

    return insn & 0xFFu;
}

unsigned long arkrtos_port_svc_get_arg(void *p_exc_ctx, uint32 idx)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;

    /* Linux ABI 的 mmap 是**六参**（addr/len/prot/flags/fd/offset），而原生
     * SVC 的参数块只有 4 个槽（ARKRTOS_ARCH_SVC_ARG_MAX）。这里在 Linux ABI
     * 档里放宽到 6：A7 的帧里 r0..r12 本来就在（A7_FR_R0 + 0..12），取第 5/6
     * 个参数不需要改帧布局；原生 SVC 一侧仍然只用 0..3，两侧互不影响。
     * 不放宽的话，开文件映射档时 fd 会读成 0 —— 读成一个"合法但不属于调用方"
     * 的 fd，回 -EBADF 看着像调用方写错，其实是取参被截断（只有上板才看得见）。 */
#if (ARKRTOS_USE_LINUX_ABI == 1)
    if((p_frame == 0) || (idx >= 6u))
#else
    if((p_frame == 0) || (idx >= ARKRTOS_ARCH_SVC_ARG_MAX))
#endif
    {
        return 0ul;
    }

    return (unsigned long)p_frame[A7_FR_R0 + idx];
}

void arkrtos_port_svc_set_ret(void *p_exc_ctx, unsigned long value)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;

    if(p_frame != 0)
    {
        p_frame[A7_FR_R0] = (uint32)value;
    }
}

/* ============================================================
 * Linux ABI 端口能力（ARM 32 位 EABI 档，ARKRTOS_USE_LINUX_ABI == 1）
 * @details 内核侧的 Linux 兼容层（arkrtos_linux_abi.c）只认语义，不认寄存器；
 *          寄存器布局、帧长、用户栈位置全部由端口给。这一块是 A7 的答案。
 *
 *          与 LoongArch64 的三处**本质差异**（照抄会错）：
 *          1) 号的位置：ARM 的 Linux 系统调用号在 **r7**（帧字 A7_FR_R0+7），
 *             不是 r0；返回值和错误号仍在 r0。
 *          2) C 段栈：LA64 的异常处理链就跑在用户栈下、trap 帧之上，信号帧
 *             必须让开那一段；A7 的 C 段跑在**独立每任务 trap 栈**上，用户
 *             栈与内核帧已经在物理上分开（ARKRTOS_USE_MMU_PER_TASK=1 时更是
 *             不同页），所以信号帧按**用户 sp** 往下铺，而不是按内核 sp。
 *          3) TP：ARM 的线程指针是 CP15 的 TPIDRURO（c13,c0,3），不在帧里，
 *             读写都走协处理器指令；任务切换不保存它（见 HAL 注释）。
 *
 *          A7 的用户帧就是那张 72 字节的异常帧（r0-r12 / usp / lr / pad /
 *          pc / cpsr），所以「整帧快照」= 72 字节整块拷贝，语义编号与
 *          LA64 的六个对齐（0 = pc、1 = sp、2 = lr、3 = tp、4 = r1、5 = r2）。
 * ============================================================ */
#if (ARKRTOS_USE_LINUX_ABI == 1)

#define A7_CPSR_MODE_MASK   0x1Fu
#define A7_MODE_USER        0x10u
/* 用户页大小：与 arkrtos_a7_platform.c 的 A7_PAGE_BYTES 同值。那边是文件
 * 私有的，不为了一个常数把平台头整份拉进来；门禁里「信号帧不越用户页」
 * 的用例就是这条约束的证明。 */
#define A7_USER_PAGE_BYTES  4096u

/**
* @brief 本次异常是否是 Linux ABI 系统调用，是则返回 Linux 系统调用号
* @details 分界与 LoongArch64 同一口径：Ark 自己的服务号写在 SVC 的立即数
*          低 8 位（非 0），Linux 用 `svc 0` 并把号放进 r7。所以「立即数为 0」
*          就是 Linux 侧，两边不会撞号。
*/
uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;
    uint32 pc;
    uint32 insn;

    if(p_frame == 0)
    {
        return 0xFFFFFFFFu;
    }

    pc = p_frame[A7_FR_PC];
    if((pc < 4u) || ((pc & 3u) != 0u))
    {
        return 0xFFFFFFFFu;
    }
    insn = *(volatile uint32 *)(pc - 4u);
    if(((insn & 0xFF000000u) != 0xEF000000u) || ((insn & 0x00FFFFFFu) != 0u))
    {
        return 0xFFFFFFFFu;
    }

    return p_frame[A7_FR_R0 + 7u];      /* Linux ARM EABI：号在 r7 */
}

void arkrtos_port_svc_set_ret_signed(void *p_exc_ctx, int32 value)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;

    if(p_frame != 0)
    {
        /* ARM 是 32 位寄存器，负 errno 直接按位写回就是 Linux 的约定
         * （与 LA64 必须符号扩展到 64 位的情形不同）。 */
        p_frame[A7_FR_R0] = (uint32)value;
    }
}

uint32 arkrtos_port_svc_frame_bytes(void)
{
    return A7_FRAME_BYTES;              /* 72：18 字 */
}

/**
* @brief 在**用户栈**上给信号帧找一块地方
* @details 基准是帧里保存的用户 sp，不是内核 sp，也不是 trap 帧基址：
*          A7 的异常 C 段在独立 trap 栈上跑，trap 帧留在任务栈（PL1 独占）；
*          User 任务在 MMU 按任务页表档下更有一页自己的栈。信号帧是铺给
*          **用户态处理函数**用的，必须落在用户能读写的那一页里。
*
*          下界：登记了用户页就取该页页首（用户越不出去）；没有页（本档未开
*          按任务 MMU）时退回任务栈底 —— 那种情况下用户栈与内核帧共用一个
*          生长区（见文件头边界 1），页边界不存在。
*/
unsigned long arkrtos_port_svc_frame_reserve(void *p_exc_ctx, uint32 bytes)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;
    unsigned long usp;
    unsigned long fsp;
    unsigned long floor = 0UL;
    int32 tid;

    if((p_frame == 0) || (bytes == 0u))
    {
        return 0UL;
    }
    /* 内核上下文不发信号：CPSR 模式位不是 User 时直接拒，绝不把一帧铺到
     * 内核栈上再让用户态去读。 */
    if((p_frame[A7_FR_CPSR] & A7_CPSR_MODE_MASK) != A7_MODE_USER)
    {
        return 0UL;
    }

    usp = (unsigned long)p_frame[A7_FR_USP];
    if(usp <= ((unsigned long)bytes + 64UL))
    {
        return 0UL;
    }
    /* 留 64 字节余量给处理函数的序言（它会在帧以下继续压栈），与 LA64 的
     * 128 字节同类，只是 A7 不需要给内核调用链留 —— 那条链在 trap 栈上。 */
    fsp = (usp - (unsigned long)bytes - 64UL) & ~15UL;

    tid = arkrtos_current_task_id;
    if((tid > 0) && ((uint32)tid <= (uint32)ARKRTOS_TASK_MAX_NUM))
    {
#if (ARKRTOS_USE_MMU_PER_TASK == 1)
        uint32 uptop = a7_mmu_user_stack_top(tid);

        if(uptop != 0u)
        {
            floor = (unsigned long)uptop - (unsigned long)A7_USER_PAGE_BYTES;
        }
#endif
        if(floor == 0UL)
        {
            floor = (unsigned long)arkrtos_task_table[tid - 1].stack_bottom + 64UL;
        }
    }

    if((floor != 0UL) && (fsp < floor))
    {
        return 0UL;                     /* 栈不够：调用方把 pending 位留着，下次再试 */
    }

    return fsp;
}

void arkrtos_port_svc_frame_export(void *p_exc_ctx, void *p_dst)
{
    uint32 *p_src = (uint32 *)p_exc_ctx;
    uint32 *p_out = (uint32 *)p_dst;
    uint32 i;

    if((p_src == 0) || (p_out == 0))
    {
        return;
    }
    for(i = 0u; i < A7_FRAME_WORDS; i++)
    {
        p_out[i] = p_src[i];
    }
}

int32 arkrtos_port_svc_frame_import(void *p_exc_ctx, const void *p_src)
{
    uint32 *p_dst = (uint32 *)p_exc_ctx;
    const uint32 *p_in = (const uint32 *)p_src;
    uint32 keep_mode;
    uint32 i;

    if((p_dst == 0) || (p_in == 0))
    {
        return -1;
    }

    /* 唯一不认的是模式位：特权级由当前上下文决定，用户铺在栈上的快照不许
     * 把自己的 CPSR 写成 SVC（否则一条 rt_sigreturn 就是提权通道）。T 位
     * 也一并清掉 —— 本 port 只在 ARM 态执行（stack_init 已经清过 bit0）。 */
    keep_mode = p_dst[A7_FR_CPSR] & A7_CPSR_MODE_MASK;
    for(i = 0u; i < A7_FRAME_WORDS; i++)
    {
        p_dst[i] = p_in[i];
    }
    p_dst[A7_FR_CPSR] = (p_dst[A7_FR_CPSR] & ~0x2FFu) | keep_mode;
    p_dst[A7_FR_PAD]  = 0u;
    return 0;
}

/* TPIDRURO（c13,c0,3）：ARM 的线程指针。读给信号帧、写给 set_tls。 */
static inline uint32 a7_tpidruro_read(void)
{
    uint32 v;

    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(v) :: "memory");
    return v;
}

static inline void a7_tpidruro_write(uint32 v)
{
    __asm__ volatile("mcr p15, 0, %0, c13, c0, 3" :: "r"(v) : "memory");
    __asm__ volatile("isb" ::: "memory");
}

/* 语义编号与 LA64 对齐：0 = pc、1 = sp、2 = lr、3 = tp、4 = r1、5 = r2 */
#define A7_UREG_PC          0u
#define A7_UREG_SP          1u
#define A7_UREG_LR          2u
#define A7_UREG_TP          3u
#define A7_UREG_R1          4u
#define A7_UREG_R2          5u

unsigned long arkrtos_port_svc_user_reg(void *p_exc_ctx, uint32 id)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;

    if(p_frame == 0)
    {
        return 0UL;
    }
    switch(id)
    {
    case A7_UREG_PC: return (unsigned long)p_frame[A7_FR_PC];
    case A7_UREG_SP: return (unsigned long)p_frame[A7_FR_USP];
    case A7_UREG_LR: return (unsigned long)p_frame[A7_FR_LR];
    case A7_UREG_TP: return (unsigned long)a7_tpidruro_read();
    case A7_UREG_R1: return (unsigned long)p_frame[A7_FR_R0 + 1u];
    case A7_UREG_R2: return (unsigned long)p_frame[A7_FR_R0 + 2u];
    default:         return 0UL;
    }
}

int32 arkrtos_port_svc_set_user_reg(void *p_exc_ctx, uint32 id,
                                    unsigned long value)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;

    if(p_frame == 0)
    {
        return -1;
    }
    switch(id)
    {
    case A7_UREG_PC: p_frame[A7_FR_PC]  = (uint32)value; return 0;
    case A7_UREG_SP: p_frame[A7_FR_USP] = (uint32)value; return 0;
    case A7_UREG_LR: p_frame[A7_FR_LR]  = (uint32)value; return 0;
    case A7_UREG_TP: a7_tpidruro_write((uint32)value); return 0;
    case A7_UREG_R1: p_frame[A7_FR_R0 + 1u] = (uint32)value; return 0;
    case A7_UREG_R2: p_frame[A7_FR_R0 + 2u] = (uint32)value; return 0;
    default:         return -1;
    }
}

/**
* @brief 把当前任务的 trap 帧改写成「新镜像的第一条指令」（execve 落地）
* @details 改完之后 A7_EXIT 直接按帧恢复：PC = entry、CPSR = User|ARM、
*          用户 sp = sp，中间不再回到旧镜像。通用寄存器一律清零（Linux 在
*          execve 之后不保留任何寄存器），r7 也清零 —— 它现在是系统调用号
*          槽，不清的话新镜像的第一条系统调用之前读到的是旧号。
*
*          写代码之后必须 DSB + ICIALLU + ISB：execve 是**就地覆盖**，
*          那些地址的旧指令可能还在 I-cache 里（当前 a7_mmu_init 没开
*          I-cache，但这条路径不能依赖「碰巧没开」）。
*/
int32 arkrtos_port_svc_exec_frame(void *p_exc_ctx, unsigned long entry,
                                  unsigned long sp, unsigned long tp)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;
    uint32 i;

    if((p_frame == 0) || (entry == 0UL) || ((entry & 3UL) != 0UL) ||
       (sp == 0UL) || ((sp & 7UL) != 0UL))
    {
        return -1;
    }
    /* 入口必须落在可执行窗口内：窗口外的地址一恢复就从别处取指，
     * 那是「跑起来了但跑的不是这个文件」——宁可拒绝。 */
    if((entry < (unsigned long)ARKRTOS_ELF_WINDOW_BASE) ||
       (entry >= ((unsigned long)ARKRTOS_ELF_WINDOW_BASE +
                  (unsigned long)ARKRTOS_ELF_WINDOW_SIZE)))
    {
        return -1;
    }

    for(i = 0u; i < A7_FRAME_WORDS; i++)
    {
        p_frame[i] = 0u;
    }
    p_frame[A7_FR_USP]  = (uint32)sp;
    p_frame[A7_FR_LR]   = 0u;
    p_frame[A7_FR_PAD]  = 0u;
    p_frame[A7_FR_PC]   = (uint32)entry;
    p_frame[A7_FR_CPSR] = A7_MODE_USER;     /* User、ARM、I/F 在用户态本就被忽略 */

    if(tp != 0UL)
    {
        a7_tpidruro_write((uint32)tp);
    }

    __asm__ volatile("dsb" ::: "memory");
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0" :: "r"(0u) : "memory");
    __asm__ volatile("isb" ::: "memory");
    return 0;
}

int32 arkrtos_port_svc_restart(void *p_exc_ctx)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;

    if(p_frame == 0)
    {
        return -1;
    }
    p_frame[A7_FR_PC] -= 4u;        /* SVC 指令占 4 字节；进异常前已经 +4 */
    return 0;
}

int32 arkrtos_port_set_user_tls(unsigned long tls)
{
    a7_tpidruro_write((uint32)tls);
    return 0;
}

void arkrtos_port_user_cache_flush(unsigned long start, unsigned long end,
                                   unsigned long flags)
{
    unsigned long addr;

    if((flags != 0UL) || (end < start))
    {
        /* 参数不合法：调用方（ABI 层）据此回 -EINVAL。本函数没有返回值
         * 通道，所以只做「什么都不刷」。 */
        return;
    }
    if(end == start)
    {
        return;
    }

    /* 当前 a7_mmu_init() 只置 SCTLR.M，I/D-cache 全关，这条路径事实上是
     * 空操作；但仍然按真缓存维护写：将来开 cache 时不必回头改这里。
     * 按 32 字节行 DCCIMVAC（clean+invalidate）逐行刷，再整刷 I-cache。 */
    addr = start & ~31UL;
    while(addr < end)
    {
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"((uint32)addr) : "memory");
        addr += 32UL;
    }
    __asm__ volatile("dsb" ::: "memory");
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0" :: "r"(0u) : "memory");
    __asm__ volatile("isb" ::: "memory");
}

#endif /* ARKRTOS_USE_LINUX_ABI == 1 */

/* ============================================================
 * 任务切换
 * ============================================================ */
uint32 *a7_switch_inline(uint32 *frame);

/* 「即将恢复的那个任务该不该跑用户态」：由 arkrtos_port_set_thread_priv()
 * 在每次激活时写入（内核在 arkrtos_sched_activate() 里按 TCB 的 is_priv
 * 调它）。默认 1 = 内核态：任何没走激活路径的恢复都不能被误降权。 */
static uint32 s_next_is_priv = 1u;

/* 「这条任务第一次进用户态时，用户 sp 用哪个值」：由装载器通过
 * arkrtos_port_set_boot_user_sp() 交接（见 arkrtos_elf.h）。0 = 没交接，
 * 沿用本 port 自己的首入规则（帧基址 / MMU_PER_TASK 的用户页尾）。
 * 为什么按任务号记、而不是「一次性全局」：装载器可能同时为两条任务做
 * 交接（两次 ELF 装载落在两个空间里），任一方起跑时都要拿到自己那一份。 */
static uint32 s_a7_boot_user_sp[ARKRTOS_TASK_MAX_NUM];

int32 arkrtos_port_set_boot_user_sp(int32 task_id, unsigned long sp)
{
    /* 只接受「能落到本任务栈区间里」的值：sp 是用户栈顶，必须 8 字节对齐
     * （帧长 72 也是 8 的倍数，任何非对齐值都意味着调用方算错了）。
     * 这里不做区间检查 —— 任务刚注册时 stack_top/stack_bottom 由内核写好，
     * 但那属于内核的账本，port 读它反而把边界责任摊到两边；区间校验放在
     * 真正的使用点 a7_first_entry_fixup() 里做，一处判定。 */
    if((task_id <= 0) || ((uint32)task_id > (uint32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }
    if((sp == 0UL) || ((sp & 7UL) != 0UL))
    {
        return -1;
    }
    s_a7_boot_user_sp[task_id - 1] = (uint32)sp;
    return 0;
}

/**
* @brief 首入改写：把一个「还没跑过」的任务帧改成该跑的样子
* @param p_next 即将恢复的帧
* @param tid    这条帧属于哪个任务（>0）；装载器可能给它交接了用户 sp
* @return 同一个帧指针（就地改写）
* @details stack_init() 造的帧在保留字里带着 A7_BOOT_MAGIC，表示「这个任务
*          一次都没跑过」。此刻若它应当跑用户态，就**只改帧本身**：把字 13
*          写成用户栈顶、CPSR 模式位写成 User。r13_usr 是 CPU bank，C 写不了；
*          但不需要写 —— A7_EXIT 的 User 分支本来就会用字 13 去装 r13_usr，
*          与「用户任务从 SVC 返回」走的是同一条宏。
*          魔数一律清掉（内核任务也清），否则任务被切走再切回来会被再改一次。
*
*          **两条出口路径必须共用本函数**：任务上下文就地切换（a7_switch_inline）
*          与异常出口结算（a7_trap_c）都可能「第一次」把某个任务切上 CPU。
*          只在前者改写、后者漏掉的话，一个经 trap 出口首调的 User 任务会以
*          SVC 特权身份从 entry 起跑 —— 特权级形同虚设（2026-11-29 修）。
*
*          为什么早期版本用 a7_user_bootstrap（SVC 帧 + `movs pc, lr` 降权），
*          现在改成帧内直接描述（2026-11-29 修）：bootstrap 隐含一个约定
*          ——「进入时 sp 必须正好是帧基址 + 72」。故障回收路径里帧由
*          stack_init() 就地重建，这条约定一旦不成立，bootstrap 的
*          `sub ip, sp, #72` 就把 r13_usr 装成垃圾（实测 0），任务以 user 态
*          从 entry 起跑、第一次 push 就写 0xFFFFFFF8 数据中止，然后无限重启。
*          改成「帧里写死用户栈顶」后，恢复路径不再依赖任何寄存器约定。
*/
static uint32 *a7_first_entry_fixup(uint32 *p_next, int32 tid)
{
    if(p_next == 0)
    {
        return p_next;
    }

    if(p_next[A7_FR_PAD] != A7_BOOT_MAGIC)
    {
        return p_next;
    }

    if(s_next_is_priv == 0u)
    {
        /* 用户栈顶 = 帧基址：用户栈从下往上长（低地址），内核帧固定在
         * [帧基址, 帧基址+72) 这一段重建，两者不重叠。
         *
         * LR 也换成入口：初始帧的 LR 是 arkrtos_task_entry_return（特权态
         * 收尸路径），用户态跳进去只会取指异常；换成 entry 后，即使任务
         * 从入口正常 return，也只是回到自己入口（用户态下 entry 不可返回，
         * 但回溯链干净）。 */
#if (ARKRTOS_USE_MMU_PER_TASK == 1)
        /* 登记了用户页时，用户栈长在那一页的尾部（PL0 可读写），**不再**与
         * 内核帧共用生长区：共用一个生长区时，用户能改写自己帧里保存的
         * CPSR，一条 `msr spsr_cxsf` 就回到 SVC 特权（提权通道）。帧留在
         * 内核栈（PL1 独占）上，用户碰不到。没有登记页时退回旧行为
         * （帧基址），关掉本开关的档位行为逐字节不变。 */
        {
            uint32 uptop = a7_mmu_user_stack_top(arkrtos_current_task_id);

            p_next[A7_FR_USP] = (uptop != 0u) ? uptop : (uint32)(unsigned long)p_next;
        }
#else
        /* 装载器交接过的用户 sp 优先（ELF 程序：sp = argv 区起点，sp[0] 是
         * argc）；没有交接时退回帧基址 —— 那是「用户栈与内核帧共用一段
         * 生长区」的老行为，不带 ELF 的构建逐字节不变。
         *
         * 为什么必须优先用它：本 port 的陷阱帧固定在「任务栈顶 - 72」（
         * A7_TRAP_LOCAL 用进来的 SVC sp 建帧），帧基址 = 栈顶 - 72。用户
         * sp 若取帧基址，程序第一条 `ldr r0,[sp]` 读的就是帧里的 r0 槽
         * （stack_init 填 0）—— Linux crt 会得到 argc = 0（实测）。
         *
         * 区间校验放在这里：交接值是「装载时算的」，而任务槽会复用，
         * 只有用它自己的栈区间能反驳「这是上一条任务的遗留值」的才用。 */
        if((tid > 0) && ((uint32)tid <= (uint32)ARKRTOS_TASK_MAX_NUM) &&
           (s_a7_boot_user_sp[tid - 1] != 0u) &&
           ((unsigned long)s_a7_boot_user_sp[tid - 1] >
            (unsigned long)arkrtos_task_table[tid - 1].stack_bottom) &&
           ((unsigned long)s_a7_boot_user_sp[tid - 1] <= arkrtos_task_table[tid - 1].stack_top))
        {
            /* ELF 程序：用户 sp = argv 起点，[argv_start, win_top) 是参数区，
             * [stack_bottom, argv_start) 是用户栈。此时用户 sp == 任务栈顶，
             * 而本 port 的异常帧固定落在「r13_svc - 72」= 任务栈顶 - 72，两者
             * 在栈顶 72 字节上重叠：用户第一条 push 就压在帧上，反过来每次
             * SVC 重建的帧又把用户栈顶保存的返回地址踩成帧里的 CPSR
             * （实测 lx_main 的保存 LR@栈顶-4 被写成 0x60000010，`return` 时
             * 以该地址取指中止）。根治办法：把「内核异常帧」搬进专用区
             * s_a7_user_frame[tid]，用户栈 / 内核帧 / C 异常栈三者彻底分开。
             * 搬走后 A7_EXIT 用新帧基址恢复 r13_svc（= 区基址 + 72），此后
             * 的 SVC / IRQ 都在专用区重建帧，永不碰用户栈。 */
            uint32 *p_uf = &s_a7_user_frame[tid - 1][0];
            uint32  k;

            for(k = 0u; k < A7_FRAME_WORDS; k++)
            {
                p_uf[k] = p_next[k];
            }
            p_uf[A7_FR_USP] = s_a7_boot_user_sp[tid - 1];
            p_next = p_uf;
        }
        else
        {
            p_next[A7_FR_USP] = (uint32)(unsigned long)p_next;
        }
#endif
        p_next[A7_FR_LR]   = p_next[A7_FR_PC];
        p_next[A7_FR_CPSR] = 0x00000010u;   /* User、ARM、I/F 开 */
    }
    p_next[A7_FR_PAD] = 0u;

    return p_next;
}

/* ============================================================
 * 每任务 VFP 现场（ARKRTOS_USE_A7_FPU，默认 0）
 * @details 为什么必须是「每任务一块」：s0-s31 是**一个**物理寄存器堆，不随
 *          任务走（A-profile 的 VFP 没有 M-profile 那种 lazy stacking）。
 *          不在切换时整块搬走，两个都用浮点的任务就会互相看到对方的草稿纸
 *          —— 第一个任务的校验值被第二个任务的垃圾覆盖，症状是「逻辑对、
 *          读数随机错」，与内存踩坏同形但根因完全不同。
 *
 *          布局：33 字 = s0..s31（128 字节）+ FPSCR。按 8 字节对齐，VSTM
 *          只要求字对齐，多出来的约束是给将来存 d 寄存器留的位。
 *
 *          **不保存**的部分（文档 §21 的「仍不构成」）：d16-d31（NEON 高半）
 *          与 FPSID/MVFR 这类只读 ID 寄存器；本档不走 NEON 数据通路。
 * ============================================================ */
#if (ARKRTOS_USE_A7_FPU == 1)

static uint32 s_fp_save[ARKRTOS_TASK_MAX_NUM][33] __attribute__((aligned(8)));

/* 「这个任务的 FP 现场要作废」的标记：故障回收把任务重建成「从入口重跑」，
 * 它的浮点状态必须是复位初值，而不是故障点那一刻。标记在切换时兑现 ——
 * 那里才知道该不该写（prev == next 时不保存，槽位保持清零）。 */
static int32 s_fp_reset_tid = 0;

static uint32 a7_fp_tid_ok(int32 tid)
{
    return ((tid > 0) && ((uint32)tid <= (uint32)ARKRTOS_TASK_MAX_NUM)) ? 1u : 0u;
}

/**
* @brief 切换时的 FP 现场交接：存 outgoing、装 incoming
* @param prev 切换前在跑的任务号（0 = idle）
* @param next 切换后要跑的任务号（0 = idle）
* @details 只在「真的换了任务」时动寄存器：prev == next（调度器算出下一个还是
*          自己）时保存再恢复是等价操作，但会白白多走 33 个字、还会把
*          「故障回收刚清零的槽」用故障点现场写回去，所以直接返回。
*          idle 没有 FP 上下文（它只 WFI），两侧都跳过。
*/
static void a7_fp_switch(int32 prev, int32 next)
{
    if(prev == next)
    {
        return;
    }

    if(a7_fp_tid_ok(prev) != 0u)
    {
        if(prev == s_fp_reset_tid)
        {
            /* 刚被故障回收、还没重跑：不保存那一刻的现场，槽保持清零，
             * 任务从入口起跑时看到的是复位初值。 */
            uint32 i;

            for(i = 0u; i < 33u; i++)
            {
                s_fp_save[prev - 1][i] = 0u;
            }
            s_fp_reset_tid = 0;
        }
        else
        {
            a7_fp_save(&s_fp_save[prev - 1][0]);
        }
    }

    if(a7_fp_tid_ok(next) != 0u)
    {
        a7_fp_restore(&s_fp_save[next - 1][0]);
    }
}

#endif /* ARKRTOS_USE_A7_FPU == 1 */

/* 从 User 模式进来的 SVC 次数。这是「用户任务真的在用户态跑过」的硬证据：
 * 内核侧看的是 trap 帧里保存的 CPSR 模式位，不是任务属性。
 *
 * 除总数外还按任务分桶：同一镜像里可能有多个用户任务（比如 task_u 量时序、
 * task_f 故意踩雷），全局总数会被别的任务搅动，无法证明「某个任务的每一轮
 * 都发了该发的 SVC」。分桶让每个任务的读数可归因，门禁据此判「每轮 +2」。 */
static volatile uint32 s_svc_from_user = 0u;
static volatile uint32 s_svc_user_by_task[ARKRTOS_TASK_MAX_NUM];

/**
* @brief 就地切换的 C 半段（由 arkrtos_context.S 调用）
* @param frame 刚构造好的当前帧
* @return 要恢复的帧；不需要切换时原样返回
* @details 与 LoongArch64 的 la_switch_inline 同一职责：问调度器「下一个
*          是谁」，拿到目标帧。0 = 切到 idle（内核用 0 表示空闲上下文），
*          这时返回原帧（idle 上下文由 enter_idle 那套栈，不在这里换）。
*/
uint32 *a7_switch_inline(uint32 *frame)
{
    int32 next;
    unsigned long next_sp;
#if (ARKRTOS_USE_A7_FPU == 1)
    int32 prev_fp;
#endif

#if (ARKRTOS_USE_A7_FPU == 1)
    /* 必须在 activate 之前取：activate 会把 current_task_id 改成目标，
     * 之后就不知道「谁的浮点现场还留在寄存器里」了。 */
    prev_fp = arkrtos_current_task_id;
#endif

    next = arkrtos_sched_is_switching();
    if(next < 0)
    {
        return frame;
    }

    next_sp = arkrtos_sched_activate(next, (unsigned long)frame);
    if(next_sp == 0ul)
    {
        /* activate 拒绝（任务号越界）或 idle 栈尚未捕获：不换帧，留在原
         * 上下文，异常栈指针也**不动** —— 它仍指向当前正在跑的这块。 */
        return frame;
    }

#if (ARKRTOS_USE_A7_FPU == 1)
    /* 浮点现场交接：此刻寄存器里是 prev 的 s0-s31，装完就是 next 的。
     * 与下面两段同一个时刻 —— 返回之后的第一条指令就跑在 next 的现场上。 */
    a7_fp_switch(prev_fp, arkrtos_current_task_id);
#endif

    /* 已经决定换到 next 上跑：异常栈同步到 next（切过去之后来的第一个异常
     * 用它）。必须在返回前做，入口宏没有 C 栈可用、读不了任务表。 */
    a7_trap_stack_select(arkrtos_current_task_id);

#if (ARKRTOS_USE_MMU_PER_TASK == 1)
    /* 页表同步到 next：切过去之后，用户任务只能看见自己那一页（见
     * arkrtos_a7_platform.c 的「MMU 按任务页表」）。内核任务回到内核表。
     * 必须在返回帧之前做完：返回之后的第一条指令就用新表的权限取指。 */
    if(s_next_is_priv == 0u)
    {
        (void)a7_mmu_use_task_table(arkrtos_current_task_id);
    }
    else
    {
        a7_mmu_use_kernel_table();
    }
#endif

    /* 首入改写共用 a7_first_entry_fixup()：trap 出口结算也调它，两条路径
     * 才不会一条改一条不改（见函数注释）。 */
    return a7_first_entry_fixup((uint32 *)next_sp, arkrtos_current_task_id);
}

/**
* @brief 请求一次任务切换
* @details 两种落点与 LoongArch64 相同：异常里只置挂起，由 a7_trap_c()
*          出口结算；任务上下文里直接走汇编的就地切换路径。
*/
void arkrtos_port_switch_task(void)
{
    if(s_switch_ready == 0u)
    {
        return;
    }

    if(s_in_trap != 0u)
    {
        s_switch_pending = 1u;
        return;
    }

    {
        extern void arkrtos_port_switch_task_inline(void);

        /* 先抓原 CPSR 再进汇编：汇编第一条就是 cpsid，之后读到的 I/F 已变。 */
        arkrtos_a7_switch_cpsr = a7_cpsr_read();
        arkrtos_port_switch_task_inline();
    }
}

void arkrtos_port_switch_enable(void)
{
    s_switch_ready = 1u;

    /* 立刻请求一次切换：第一个任务在这一步之后才开始运行。
     * 此刻仍在任务上下文（idle 栈上），走就地切换路径。 */
    arkrtos_port_switch_task();
}

/* ============================================================
 * A-profile 上没有 PSP / CONTROL 这组寄存器
 * @details 三个接口保留是为了满足 HAL 的完整声明。线程级特权在 A-profile
 *          上是 CPSR 的模式位（User vs SVC/FIQ/...），需要「每任务 SVC 栈」
 *          才能安全落地 —— 那是打开 ARKRTOS_USE_PRIV 的前置条件，本 port
 *          还没做，所以 set_thread_priv 只记账、不改模式（任务恒在 SVC）。
 * ============================================================ */
void arkrtos_port_set_psp(uint32 val)
{
    (void)val;
}

uint32 arkrtos_port_get_control(void)
{
    return 0u;
}

void arkrtos_port_set_control(uint32 val)
{
    (void)val;
}

void arkrtos_port_set_thread_priv(uint32 is_priv)
{
    /* A-profile 上没有 CONTROL.nPRIV：特权级是 CPSR 的模式位，而且是
     * 帧的一部分，随帧一起被恢复。所以这里只记「下一个要恢复的任务该
     * 跑哪个级」，由 a7_switch_inline() 在首入时改写帧、由出口的
     * A7_EXIT 宏在每次恢复前装好 r13_usr。
     * 不在这里改当前 CPSR：调用者是内核（SVC），改了自己就回不去了。 */
    s_next_is_priv = (is_priv != 0u) ? 1u : 0u;
}

uint32 arkrtos_port_svc_user_count(void)
{
    return s_svc_from_user;
}

uint32 arkrtos_port_svc_user_count_task(int32 tid)
{
    if((tid <= 0) || ((uint32)tid > (uint32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }
    return s_svc_user_by_task[tid - 1];
}

/* ============================================================
 * 用户态故障回收（ARKRTOS_USE_A7_USER_FAULT，默认 0）
 * @details 判据只有一条：**故障帧的 CPSR 模式位是 User，且当前任务在任务表
 *          里标注 is_priv == 0**。两个条件都成立才认为「是用户任务自己踩
 *          了雷」，否则一律走 a7_fatal() 停机 —— 内核上下文的 UNDEF/ABT
 *          说明内核有 bug，悄悄重启成「没事」比停机更危险（航空级取向）。
 *
 *          为什么重启任务而不是杀掉：Ark 现有的 arkrtos_task_recover() 就是
 *          「重建栈帧、重新入就绪、保留任务号」的语义（与 Cortex-M 上的
 *          故障恢复同一套），复用它可以避免多写一条杀任务路径，也免得
 *          用户任务因为一次越界就永久消失。
 *
 *          边界（写在这里免得下一轮当成 bug 查）：
 *          1) 没有 MMU 按任务页表 ⇒ 「故障」只有非法指令/非法地址两类能被
 *             捕获，用户任务仍可读整个物理空间；隔离性靠后续 MMU 工作；
 *          2) 没有限流 ⇒ 一个每轮必崩的任务会按节拍反复重启，日志会刷；
 *          3) 单核、Cortex-A7 无 VFP 现场保存 ⇒ 故障点若在浮点指令上，
 *             重启后浮点状态按复位初值处理，不做现场续跑；
 *          4) 只覆盖 UNDEF/PABT/DABT；SVC 里的非法系统调用号由 SVC_Server
 *             自行处理，不属于本函数职责。
 * ============================================================ */
#if (ARKRTOS_USE_A7_USER_FAULT == 1)

static volatile uint32 s_user_faults = 0u;

uint32 arkrtos_port_user_fault_count(void)
{
    return s_user_faults;
}

/**
* @brief 用户任务故障判定与回收
* @param kind   A7_TRAP_UNDEF / A7_TRAP_PABT / A7_TRAP_DABT
* @param frame  故障帧
* @param pp_new 输出：要恢复的新帧（成功时写；调用方据此替换返回值）
* @return 1 = 已回收（不要停机，用 *pp_new 返回）；0 = 不是用户任务故障
*         （调用方走致命路径）
*
* @details 回收动作**复用内核既有的 arkrtos_cpu_fault_handler()**，不自己拼
*          一套「摘就绪 + 重建帧 + 选下一个」：那条链已经带了 App 连续故障
*          上限（arkrtos_loader_on_fault）、资源回收、优先级复位，并且它是
*          **唯一**会在故障路径里调 arkrtos_sched_activate() 的地方 —— 一并
*          复用它才不会出现「port 自己切一次、退出结算又切一次」的双切。
*
*          踩过的坑（2026-11-29）：早先这里直接调 arkrtos_task_recover()，
*          它只把切换请求挂起（s_switch_pending=1），指望 a7_trap_c 的出口
*          结算去落地。但故障任务往往是**当时唯一就绪的任务**，调度器算出来
*          「下一个还是它自己」→ arkrtos_sched_is_switching() 返回
*          ARKRTOS_TASK_NONE(-1) → 结算整段被跳过 → 返回的仍是那块被
*          stack_init() 就地重建过的内存 → 任务以 SVC 特权从 entry 起跑，
*          用户态形同虚设（实测 psr=0x13 二次 UNDEF 停机）。
*/
static uint32 a7_user_fault_recover(uint32 kind, uint32 *frame, uint32 **pp_new)
{
    int32 tid;
    unsigned long sp;
    uint32 ft;

    if(frame == 0)
    {
        return 0u;
    }
    if((frame[A7_FR_CPSR] & 0x1Fu) != 0x10u)
    {
        return 0u;
    }
    if((kind != A7_TRAP_UNDEF) && (kind != A7_TRAP_PABT) && (kind != A7_TRAP_DABT))
    {
        return 0u;
    }

    tid = arkrtos_current_task_id;
    if((tid <= 0) || ((uint32)tid > (uint32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }
    if(arkrtos_task_table[tid - 1].is_priv != 0u)
    {
        return 0u;
    }

    switch(kind)
    {
    case A7_TRAP_UNDEF:
        ft = ARKRTOS_FAULT_USGFAULT;
        break;
    case A7_TRAP_PABT:
        ft = ARKRTOS_FAULT_BUSFAULT;
        break;
    default:
        ft = ARKRTOS_FAULT_BUSFAULT;
        break;
    }

    a7_puts("\n[A7 FAULT] task=");
    a7_putu((uint32)tid);
    a7_puts(" kind=");
    a7_putu(kind);
    a7_puts(" pc=");
    a7_puthex(frame[A7_FR_PC]);
    a7_puts(" psr=");
    a7_puthex(frame[A7_FR_CPSR]);
    a7_puts(" lr=");
    a7_puthex(frame[A7_FR_LR]);
    a7_puts(" usp=");
    a7_puthex(frame[A7_FR_USP]);
    if(kind != A7_TRAP_UNDEF)
    {
        unsigned long fsr;
        unsigned long far;

        /* 精确中止时 CP15 的 FSR/FAR 就是「哪一类、哪个地址」，比帧里的
         * 寄存器更能定根因（帧里 r3 可能只是撞巧对上）。 */
        if(kind == A7_TRAP_DABT)
        {
            __asm__ volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(fsr));
            __asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(far));
        }
        else
        {
            __asm__ volatile("mrc p15, 0, %0, c5, c0, 1" : "=r"(fsr));
            __asm__ volatile("mrc p15, 0, %0, c6, c0, 2" : "=r"(far));
        }
        a7_puts(" fsr=");
        a7_puthex((uint32)fsr);
        a7_puts(" far=");
        a7_puthex((uint32)far);
    }
    a7_puts("\n");
    a7_puts("[A7 FRAME]");
    {
        uint32 k;
        for(k = 0u; k < 18u; k++)
        {
            a7_puts(" ");
            a7_puthex(frame[k]);
        }
        a7_puts("\n");
    }

    /* 复核一次：上面的打印与 arkrtos_fault_record 都可能让 tick 在中间推进，
     * 但任务属性不会变，这里只是把「判据在动作之前成立」写死成读得到的顺序。 */
    s_user_faults++;

    sp = arkrtos_cpu_fault_handler(ft);
    if(sp == 0ul)
    {
        a7_puts("[A7 FAULT] recover failed\n");
        return 0u;
    }

#if (ARKRTOS_USE_A7_FPU == 1)
    /* 任务被重建成「从入口重跑」，它的浮点现场也要回到复位初值：槽清掉，
     * 下次切换离开它时不保存故障点那一刻的 s0-s31（见 a7_fp_switch）。 */
    s_fp_reset_tid = tid;
#endif

    *pp_new = (uint32 *)sp;
    return 1u;
}

#else

uint32 arkrtos_port_user_fault_count(void)
{
    return 0u;
}

#endif

/* 异常路径取证开关，默认关。
 *
 * 打开后会在 IRQ / trap 入口与出口打帧内容（PC / CPSR / sp），用于定位
 * 「帧在哪一步被写坏」。**默认必须为 0，且不能靠它跑回归**：
 * 串口忙等（每字符 2000 次循环）在 `-icount shift=3` 下会把虚拟时间推进
 * 好几毫秒，远大于 500 us 节拍周期，于是「刚重装完比较器就又到点」，
 * 表现成一条指令一次中断的假风暴，并把执行流推进到与真实缺陷无关的路径上。
 * 2026-11-29 在 mcimx6ul-evk 上就被这个假风暴误导过一整轮。
 * 需要取证时改为 1 重编、只跑短时程，判定完立刻改回 0。 */
#ifndef A7_DBG
#define A7_DBG  0
#endif

/* ============================================================
 * 任务热切换（A/B 双缓冲），只在 ARKRTOS_USE_TASK_SWAP == 1 时存在
 * ============================================================ */
#if (ARKRTOS_USE_TASK_SWAP == 1)

uint32 arkrtos_port_swap_frame_bytes(const void *p_exc_ctx, uint32 avail)
{
    const uint32 *p_words = (const uint32 *)p_exc_ctx;
    uint32 psr;

    if((p_words == 0) || (avail < A7_FRAME_BYTES))
    {
        return 0u;
    }

    /* 形状复核：CPSR 的模式位必须是 SVC(0x13)。AB 双缓冲换帧只服务内核
     * 任务：用户任务(0x10)的帧里 r13/r14 语义是 User bank 的副本，swap
     * 路径不会重装它们，换过去就会带着错误栈返回，所以这里必须拒收，
     * 让它走普通保存/恢复路径。内容只用来复核，绝不据此猜形状。 */
    psr = p_words[A7_FR_CPSR];
    if((psr & 0x1Fu) != 0x13u)
    {
        return 0u;
    }

    return A7_FRAME_BYTES;
}

void arkrtos_port_swap_rewrite(void *p_exc_ctx, uint32 entry)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;
    uint32 i;

    if(p_frame == 0)
    {
        return;
    }

    for(i = 0u; i < 13u; i++)
    {
        p_frame[i] = 0u;
    }
    p_frame[A7_FR_USP]  = 0u;
    p_frame[A7_FR_LR]   = 0u;
    p_frame[A7_FR_PAD]  = 0u;
    p_frame[A7_FR_PC] = entry & ~1u;
    p_frame[A7_FR_CPSR] = 0x13u;
}

void arkrtos_port_swap_activate(void *p_old_ctx, void *p_new_ctx)
{
    (void)p_old_ctx;

    s_swap_frame = (volatile uint32 *)p_new_ctx;
}

#endif /* ARKRTOS_USE_TASK_SWAP == 1 */

/* ============================================================
 * 上下文层
 * ============================================================ */
extern void arkrtos_task_entry_return(void);

/**
* @brief 构造初始栈帧（与异常入口同格式的 64 字节帧）
* @details 第一个任务从这里开始：rfeia 把 PC 装成 entry、CPSR 装成 0x13
*          （SVC 模式、ARM 态、IRQ/FIQ 开）。lr 装成
*          arkrtos_task_entry_return，任务函数真的返回时按自我结束收尸，
*          而不是跳到地址 0 报一条和野指针同形的取指中止。
*/
unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*entry)(void))
{
    uint32 *p_frame;
    uint32 i;

    p_frame = (uint32 *)(stack_top & ~7ul) - A7_FRAME_WORDS;

    for(i = 0u; i < 13u; i++)
    {
        p_frame[i] = 0u;                        /* r0-r12 */
    }
    p_frame[A7_FR_USP]  = 0u;                   /* 用户 sp：首入时由 a7_first_entry_fixup 写 */
    p_frame[A7_FR_LR]   = (uint32)(unsigned long)arkrtos_task_entry_return;
    p_frame[A7_FR_PAD]  = A7_BOOT_MAGIC;        /* 魔数：这个任务还没跑过 */
    p_frame[A7_FR_PC] = (uint32)(unsigned long)entry & ~1u;
    p_frame[A7_FR_CPSR] = 0x00000013u;          /* SVC、ARM、IRQ/FIQ 开 */

    return (unsigned long)p_frame;
}

/**
* @brief 把 CPU 切到空闲上下文（栈换成 idle 栈、开中断）
* @details A-profile 上就是「改 sp + 开中断」：之后 switch_enable() 会在
*          这块栈上构造第一份帧并就地切换。use_priv 参数在 A-profile 上
*          没有对应动作（任务恒在 SVC 模式，见文件头边界 1）。
*/
__attribute__((naked)) void arkrtos_port_enter_idle(unsigned long stack_ptr, uint32 use_priv)
{
    (void)use_priv;

    __asm__ volatile("mov sp, r0\n"
                     "cpsie if\n"
                     "bx  lr\n");
}

/* ============================================================
 * 定时器层（ARMv7 通用定时器 CNTP）
 * ============================================================ */
uint32 arkrtos_port_get_system_clock(void)
{
    uint32 frq = a7_cntfrq_read();

    /* CNTFRQ 由固件写；QEMU mcimx6ul-evk 上是 62.5 MHz。读回 0 说明固件没
     * 写（真硅上会有），此时退回板级常量，而不是让所有换算除零。 */
    if(frq == 0u)
    {
        frq = ARKRTOS_MACHINE_TIMER_HZ;
    }

    return frq;
}

uint32 arkrtos_port_get_timer_counter(void)
{
    uint32 lo;
    uint32 hi;

    a7_cntpct_read(&lo, &hi);
    return lo;
}

uint32 arkrtos_port_get_timer_reload(void)
{
    return s_tick_reload;
}

#if (ARKRTOS_USE_RTSTAT == 1)
/* 周期计数器：CNTPCT（与节拍同源，频率 = CNTFRQ）。同源就没有「两条不同
 * 频率的计数」可校准，所以 cycle_clock_measured() 报 0（板级常量口径）。 */
static uint32 s_cycle_hz = 0u;

int32 arkrtos_port_cyccnt_init(void)
{
    s_cycle_hz = arkrtos_port_get_system_clock();
    return (s_cycle_hz == 0u) ? -1 : 0;
}

uint32 arkrtos_port_get_cyccnt(void)
{
    return arkrtos_port_get_timer_counter();
}

uint32 arkrtos_port_get_cycle_clock(void)
{
    return s_cycle_hz;
}

int32 arkrtos_port_cycle_clock_measured(void)
{
    return 0;
}
#else
int32 arkrtos_port_cyccnt_init(void)
{
    return -1;
}

uint32 arkrtos_port_get_cyccnt(void)
{
    return 0u;
}
#endif

#if (ARKRTOS_USE_TICKLESS == 1)
uint32 arkrtos_port_timer_sleep_max(void)
{
    /* CNTP_TVAL 是 32 位有符号倒数计数器，留一半余量：
     * 62.5 MHz 下 0x7FFFFFFF 约 34 秒，足够覆盖一次最长睡眠。 */
    return 0x7FFFFFFFu;
}

uint32 arkrtos_port_timer_elapsed_counts(uint32 programmed)
{
    uint32 lo;
    uint32 hi;
    uint32 now;

    a7_cntpct_read(&lo, &hi);
    now = lo;

    (void)programmed;

    {
        uint32 d = now - s_sleep_time;

        return (d == 0u) ? 1u : d;
    }
}
#endif /* ARKRTOS_USE_TICKLESS */

/**
* @brief 启动节拍定时器
* @param tick_period_us 节拍周期（微秒）
* @details CNTP 是「写 TVAL 就倒数、到 0 触发中断」的定时器（不是自动重装），
*          所以重装在中断里做（a7_trap_c 里先写 TVAL 再进节拍体）。
*          64 位乘除法在这里是必需的：62.5 MHz * 1000 us = 6.25e10 超过 32 位。
*/
void arkrtos_port_start_timer(uint32 tick_period_us)
{
    unsigned long long counts;

    if(tick_period_us == 0u)
    {
        tick_period_us = 1u;
    }

    counts = ((unsigned long long)arkrtos_port_get_system_clock() * (unsigned long long)tick_period_us) / 1000000ull;
    if(counts == 0ull)
    {
        counts = 1ull;
    }
    if(counts > 0x7FFFFFFFull)
    {
        counts = 0x7FFFFFFFull;
    }

    s_tick_reload = (uint32)counts;
    a7_port_tick_reload = s_tick_reload;

    a7_cntp_tval_write((uint32)counts);
    a7_cntp_ctl_write(0x1u);        /* ENABLE=1, IMASK=0 */
    __asm__ volatile("isb" ::: "memory");
}

void arkrtos_port_start_timer_counts(uint32 counts)
{
    if(counts == 0u)
    {
        counts = 1u;
    }

#if (ARKRTOS_USE_TICKLESS == 1)
    {
        uint32 lo;
        uint32 hi;

        a7_cntpct_read(&lo, &hi);
        s_sleep_time = lo;
    }
#endif

    s_tick_reload = counts;
    a7_port_tick_reload = counts;
    a7_cntp_tval_write(counts);
    a7_cntp_ctl_write(0x1u);
    __asm__ volatile("isb" ::: "memory");
}

uint32 arkrtos_port_timer_countflag_take(void)
{
    /* CNTP 没有「计到过 0」的粘滞标志（CTL.ISTATUS 只看当前是否到点，
     * 重装即清）。返回 0 让上层按「提前唤醒」处理：结果仍正确，只是少省
     * 一次睡。 */
    return 0u;
}

void arkrtos_port_delay_us(uint32 us)
{
    uint32 lo;
    uint32 hi;
    uint32 start;
    unsigned long long wait;

    a7_cntpct_read(&lo, &hi);
    start = lo;

    wait = ((unsigned long long)arkrtos_port_get_system_clock() * (unsigned long long)us) / 1000000ull;
    if(wait == 0ull)
    {
        wait = 1ull;
    }

    for(;;)
    {
        uint32 now_lo;
        uint32 now_hi;

        a7_cntpct_read(&now_lo, &now_hi);
        /* 32 位截断后再比较，与 get_timer_counter 同一口径；最长一次
         * 延时被上游按 tick 长度夹住，不会超过回绕周期（68 秒 @62.5 MHz）。 */
        if((uint32)(now_lo - start) >= (uint32)wait)
        {
            break;
        }
    }
}

/* ============================================================
 * 异常分发
 * ============================================================ */

static void a7_puts(const char *s)
{
    if(arkrtos_board_puts != 0)
    {
        arkrtos_board_puts(s);
    }
}

static void a7_putu(uint32 v)
{
    if(arkrtos_board_putu != 0)
    {
        arkrtos_board_putu(v);
    }
}

static void a7_puthex(uint32 v)
{
    if(arkrtos_board_puthex != 0)
    {
        arkrtos_board_puthex(v);
    }
}


/**
* @brief 致命异常：打印现场后停机（不做假恢复）
* @param kind   异常种类
* @param frame  帧指针
*/
static void a7_fatal(uint32 kind, uint32 *frame)
{
    static const char *const k_name[] = {
        "?", "undef", "svc", "pabt", "dabt", "irq", "fiq", "reserved", "reset"
    };
    const char *name = (kind <= 8u) ? k_name[kind] : "?";

    a7_puts("\n[A7 FATAL] ");
    a7_puts(name);
    if(frame != 0)
    {
        a7_puts(" pc=");
        a7_puthex(frame[A7_FR_PC]);
        a7_puts(" psr=");
        a7_puthex(frame[A7_FR_CPSR]);
        a7_puts(" lr=");
        a7_puthex(frame[A7_FR_LR]);
        a7_puts(" r0=");
        a7_puthex(frame[A7_FR_R0]);
        a7_puts(" usp=");
        a7_puthex(frame[A7_FR_USP]);
        a7_puts(" fp=");
        a7_puthex((uint32)(unsigned long)frame);
        /* 中止类异常把「哪一类、哪个地址」一起打出来：帧里的寄存器只是旁证，
         * CP15 的 DFSR/DFAR（指令侧 IFSR/IFAR）才是根因。别的异常没有 FAR。 */
        if((kind == 4u) || (kind == 3u))
        {
            unsigned long fsr;
            unsigned long far;

            if(kind == 4u)
            {
                __asm__ volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(fsr));
                __asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(far));
            }
            else
            {
                __asm__ volatile("mrc p15, 0, %0, c5, c0, 1" : "=r"(fsr));
                __asm__ volatile("mrc p15, 0, %0, c6, c0, 2" : "=r"(far));
            }
            a7_puts(" fsr=");
            a7_puthex((uint32)fsr);
            a7_puts(" far=");
            a7_puthex((uint32)far);
        }
    }
    a7_puts(" depth=");
    a7_putu(s_in_trap);
    a7_puts(" irq=");
    a7_putu((uint32)a7_port_irq_count);
    a7_puts(" spur=");
    a7_putu((uint32)a7_port_spurious);
    a7_puts(" tick=");
    a7_putu(arkrtos_kernel_get_tick());
    a7_puts(" ctl=");
    a7_puthex(a7_cntp_ctl_read());
    a7_puts("\n");

    for(;;)
    {
        __asm__ volatile("wfi" ::: "memory");
    }
}

/**
* @brief 中断分发（IRQ 与 FIQ 共用）
* @details 顺序是硬的：**先重装 TVAL 再进节拍体**。定时器是电平型中断
*          （ICFGR 两位清 0），不重装的话 EOI 之后立刻重新挂起，形成
*          「进了中断出不去」的活锁。
*/
static void a7_irq_dispatch(void)
{
    uint32 iar;

    iar = A7_GICC_IAR;
    a7_port_last_iar = iar;
    /* 取证用中断计数（见 A7_DBG 注释），默认关。 */
    if(A7_DBG != 0)
    {
        static uint32 s_dbg_n = 0u;
        s_dbg_n++;
        if((s_dbg_n < 12u) || ((s_dbg_n % 200u) == 0u))
        {
            a7_puts("[irq n=");
            a7_putu(s_dbg_n);
            a7_puts(" iar=");
            a7_puthex(iar);
            a7_puts(" ctl=");
            a7_puthex(a7_cntp_ctl_read());
            a7_puts(" spur=");
            a7_putu((uint32)a7_port_spurious);
            a7_puts(" tick=");
            a7_putu(arkrtos_kernel_get_tick());
            a7_puts("]\n");
        }
    }

    if(iar == A7_GIC_INT_SPURIOUS)
    {
        a7_port_spurious++;
    }
    else if(iar == A7_GIC_INT_GROUP1)
    {
        /* 组1不吃：QEMU 模型上 group1 不投递，走到这里说明配置错了。
         * 计数报警，不 EOI（1022 不是有效中断号）。 */
        a7_port_spurious++;
        return;
    }
    else
    {
        if((iar == A7_TIMER_PPI) || (iar == A7_TIMER_PPI_NS))
        {
            a7_port_tick_irqn = iar;
            a7_cntp_tval_write(s_tick_reload);   /* 重装（清 ISTATUS） */
            arkrtos_kernel_tick_handler();
            /* 节拍线的应答在这里做一次；下面非节拍线由中断核心按认领结果应答 */
            A7_GICC_EOIR = iar;
        }
        else
        {
#if (ARKRTOS_USE_IRQ == 1)
            /* 非节拍线交给内核中断核心：查表 → 调处理器 → 应答（chip->ack）。
             * 返回值必须三段处理，不能合并：
             *   HANDLED   —— 处理器认领了，核心已经 EOI，这里什么都不做；
             *   UNHANDLED —— 线上没人、或处理器说「不是我」，核心也已 EOI，
             *                只计数（不吞中断：应答照做，账照记）；
             *   < 0       —— 线号越界 / 没有控制器 / 处理器自己报错。核心**没有**
             *                应答（没有控制器就没有 ack），必须在这里补 EOI，
             *                否则电平型中断在异常出口立刻重新挂起 = 整机卡死。 */
            int32 rc = arkrtos_irq_dispatch(iar);

            if(rc != ARKRTOS_IRQ_HANDLED)
            {
                a7_port_spurious++;
                if(rc < 0)
                {
                    A7_GICC_EOIR = iar;
                }
            }
#else
            /* 中断核心关档：本 port 没有别的中断源。来了就是配置错误：
             * 计数，不吞（照常应答）。 */
            a7_port_spurious++;
            A7_GICC_EOIR = iar;
#endif
        }
        a7_port_irq_count++;
    }
}

/**
* @brief 统一的异常 C 入口（由 arkrtos_context.S 调用）
* @param frame 帧指针（可能被换成另一个任务的帧）
* @param kind  异常种类（A7_TRAP_*）
* @return 要 rfeia 恢复的帧
 */
uint32 *a7_trap_c(uint32 *frame, uint32 kind)
{
#if (ARKRTOS_USE_A7_FPU == 1)
    /* 同 a7_switch_inline：异常里也可能切任务（SVC 阻塞、故障回收），
     * 而 activate 会改 current_task_id，所以入口就得记住「被打断的是谁」。 */
    int32 prev_fp = arkrtos_current_task_id;
#endif

    /* 取证件：入口帧（见 A7_DBG 注释），默认关。 */
    if(A7_DBG != 0)
    {
        static uint32 s_dbg_t = 0u;
        if(s_dbg_t < 40u)
        {
            s_dbg_t++;
            a7_puts("[trap kind=");
            a7_putu(kind);
            a7_puts(" psr=");
            a7_puthex(frame[A7_FR_CPSR]);
            a7_puts(" pc=");
            a7_puthex(frame[A7_FR_PC]);
            a7_puts(" usp=");
            a7_puthex(frame[A7_FR_USP]);
            a7_puts("]\n");
        }
    }
    s_in_trap++;
    a7_port_trap_depth = s_in_trap;

    if(kind == A7_TRAP_SVC)
    {
        /* 用户态证据：帧里的 CPSR 模式位就是「这次 SVC 从哪个模式发出」。
         * 用帧而不是任务属性 —— 一个内核任务也能发 SVC，那时这条计数
         * 不应增加。 */
        if((frame[A7_FR_CPSR] & 0x1Fu) == 0x10u)
        {
            int32 tid_now = arkrtos_current_task_id;

            s_svc_from_user++;
            if((tid_now > 0) && ((uint32)tid_now <= (uint32)ARKRTOS_TASK_MAX_NUM))
            {
                s_svc_user_by_task[tid_now - 1]++;
            }
        }

        SVC_Server((void *)frame);

#if (ARKRTOS_USE_TASK_SWAP == 1)
        if(s_swap_frame != 0)
        {
            frame = (uint32 *)s_swap_frame;
            s_swap_frame = 0;
        }
#endif
    }
    else if((kind == A7_TRAP_IRQ) || (kind == A7_TRAP_FIQ))
    {
        a7_irq_dispatch();
    }
    else
    {
#if (ARKRTOS_USE_A7_USER_FAULT == 1)
        /* 用户任务自己踩雷：记一条故障后重启它，而不是停机。判据与边界
         * 见 a7_user_fault_recover() 的注释。内核上下文仍走 a7_fatal()。 */
        uint32 *p_new = 0;

        if(a7_user_fault_recover(kind, frame, &p_new) == 0u)
        {
            a7_fatal(kind, frame);
        }
        frame = p_new;
#else
        a7_fatal(kind, frame);
#endif
    }

    /* 出口结算：异常内部请求的切换在这里落地（与 LoongArch64 同一判定：
     * arkrtos_sched_is_switching() >= 0 才切，0 = 切到 idle）。 */
    if((s_switch_ready != 0u) && (s_switch_pending != 0u))
    {
        int32 next;

        s_switch_pending = 0u;
        next = arkrtos_sched_is_switching();
        if(next >= 0)
        {
            unsigned long next_sp = arkrtos_sched_activate(next, (unsigned long)frame);


            /* 取证件：切换落地后的新帧（见 A7_DBG 注释），默认关。 */
            if(A7_DBG != 0)
            {
                static uint32 s_dbg_s = 0u;
                if(s_dbg_s < 24u)
                {
                    s_dbg_s++;
                    a7_puts("[sw next=");
                    a7_putu((uint32)next);
                    a7_puts(" nsp=");
                    a7_puthex((uint32)next_sp);
                    a7_puts(" npc=");
                    a7_puthex((next_sp != 0ul) ? ((uint32 *)next_sp)[A7_FR_PC] : 0u);
                    a7_puts("]")        ;
                    a7_puts("\n");
                }
            }

            if(next_sp != 0ul)
            {
                frame = (uint32 *)next_sp;
            }
        }
    }

    s_in_trap--;
    a7_port_trap_depth = s_in_trap;

    /* 取证件：出口帧（见 A7_DBG 注释），默认关。 */
    if(A7_DBG != 0)
    {
        static uint32 s_dbg_x = 0u;
        if(s_dbg_x < 40u)
        {
            s_dbg_x++;
            a7_puts("[out kind=");
            a7_putu(kind);
            a7_puts(" fp=");
            a7_puthex((uint32)(unsigned long)frame);
            a7_puts(" pc=");
            a7_puthex(frame[A7_FR_PC]);
            a7_puts("]\n");
        }
    }
    /* 取证件：正要回 User 态的帧（r13_usr 由 A7_EXIT 装，这里打的是帧里的
     * 副本），默认关。 */
    if((A7_DBG != 0) && (frame != 0) && ((frame[A7_FR_CPSR] & 0x1Fu) == 0x10u))
    {
        static uint32 s_dbg_e = 0u;
        if(s_dbg_e < 12u)
        {
            s_dbg_e++;
            a7_puts("[exit->usr pc=");
            a7_puthex(frame[A7_FR_PC]);
            a7_puts(" usp=");
            a7_puthex(frame[A7_FR_USP]);
            a7_puts(" lr=");
            a7_puthex(frame[A7_FR_LR]);
            a7_puts("]\n");
        }
    }

    /* 首入改写统一放在这里，两条出口都覆盖：
     *   1) 切换落地 → 新任务的帧（可能是刚恢复、保留字重新带上
     *      A7_BOOT_MAGIC 的初始帧）；
     *   2) 不需要切换（调度器认为「下一个还是它自己」）→ 原样返回的帧 ——
     *      故障回收就地重建的正是这种情况。
     * 对普通陷阱帧是空操作（保留字为 0），所以放在唯一出口最省心。 */
    /* 异常栈同步到最后决定恢复的那个任务：切换落地时是 next，没切换时就是
     * 自己（同值重设，无副作用）。放在首入改写旁边，保证「返回哪块帧」与
     * 「下次从哪块 C 栈起跑」永远成对更新。 */
#if (ARKRTOS_USE_A7_FPU == 1)
    /* 与下面两段同一时刻：返回谁的帧、装谁的异常栈、装谁的表、装谁的
     * 浮点现场，四件事必须成对更新。没切过时 prev == next，函数内直接返回。 */
    a7_fp_switch(prev_fp, arkrtos_current_task_id);
#endif

    a7_trap_stack_select(arkrtos_current_task_id);

#if (ARKRTOS_USE_MMU_PER_TASK == 1)
    /* 与上面同一时刻、同一判据：出口结算可能已经在异常里切过任务（故障
     * 回收就走这条），所以「返回谁的帧」与「装谁的表」必须成对更新。
     * 没切过时同值重设，a7_mmu_use_* 内部按「已在该表上」直接返回。 */
    if(s_next_is_priv == 0u)
    {
        (void)a7_mmu_use_task_table(arkrtos_current_task_id);
    }
    else
    {
        a7_mmu_use_kernel_table();
    }
#endif

    frame = a7_first_entry_fixup(frame, arkrtos_current_task_id);
    return frame;
}

/* ============================================================
 * GIC 初始化与板级默认实现
 * ============================================================ */
static void a7_gic_init(void)
{
    /* 先关分发与 CPU 接口，避免配置过程中的半成品状态被投递。 */
    A7_GICD_CTLR = 0u;
    A7_GICC_CTLR = 0u;
    __asm__ volatile("dsb" ::: "memory");

    /* 优先级掩码全开：本 port 没有优先级分组策略，全部按 0xA0。 */
    A7_GICC_PMR = 0xFFu;

    /* 打开分发与 CPU 接口（bit0 = enable；安全扩展下的 group0 使能）。 */
    A7_GICD_CTLR = 0x3u;
    A7_GICC_CTLR = 0x3u;
    __asm__ volatile("dsb" ::: "memory");
}

static void a7_gic_enable_irq(uint32 irq)
{
    uint32 bit = 1u << (irq & 31u);
    uint32 word = irq >> 5;
    uint32 sh = (irq & 31u) * 2u;

    /* 显式 group0：QEMU 模型不投递 group1（实测 IAR 回 1022）。
     * **必须带 word 偏移**：IGROUPR/ISENABLER 都是「每 32 条中断一个字」的
     * 数组，不带偏移就永远只改 0..31。此前这条线只走过 SGI（0..15）和
     * PPI（29/30），全在 word 0，所以漏写偏移一直没暴露；接上 GPIO 合并线
     * （SPI 66 → INTID 98，word 3）后症状是"硬件已挂起（ISPENDR=1）却永远
     * 不进处理器（ISENABLER=0）"。 */
    (&A7_GICD_IGROUPR)[word] &= ~bit;

    /* ICFGR 每中断两位：0b00 = 电平触发。QEMU 复位值是 0xAAAAAAAA
     * （全边沿），不显式清掉的话电平型定时器只在第一次下降沿被看见。 */
    {
        volatile uint32 *p_cfg = &A7_GICD_ICFGR + (irq >> 4);
        uint32 cfg = *p_cfg;

        cfg &= ~(0x3u << sh);
        *p_cfg = cfg;
    }

    /* 优先级 0xA0（数值越大优先级越低，0xA0 让内核节拍不与任何东西抢最高）。 */
    {
        volatile uint8 *p_prio = (volatile uint8 *)&A7_GICD_IPRIORITYR;

        p_prio[irq] = 0xA0u;
    }

    /* 目标 CPU：CPU0（ITARGETSR 每中断一个字节）。 */
    {
        volatile uint8 *p_tgt = (volatile uint8 *)&A7_GICD_ITARGETSR;

        p_tgt[irq] = 0x01u;
    }

    (&A7_GICD_ISENABLER)[word] = bit;    /* ISENABLER[word] = 1 即使能 */
    __asm__ volatile("dsb" ::: "memory");
}


#if (ARKRTOS_USE_IRQ == 1)
/* ---- GIC 作为「中断核心」的一个控制器 ------------------------------------
 * 三处都值得解释，因为它们都是「写漏了不会报错、只会静默错」的地方：
 *   1) 使能走 a7_gic_enable_irq()：它同时配 group0 / 电平触发 / 优先级 / 目标核。
 *      attach 一条 SGI 或 SPI 时这些配置必须一起生效，只写 ISENABLER 不够
 *      （ICFGR 复位值是全边沿，QQMU 上只写使能位会得到「只认第一次」的线）；
 *   2) 关闭写 ICENABLER：GICv2 的置位/清除寄存器都是**写 1 生效**，不是读改写；
 *   3) 应答是 GICC_EOIR：它必须在处理器**之后**调用，顺序由 arkrtos_irq.c 保证，
 *      所以这里只写寄存器 —— 不在这里判断谁认领，那是核心的账。 */
static int32 a7_gic_irq_set_enabled(uint32 irq, int32 on)
{
    uint32 bit = 1u << (irq & 31u);
    uint32 word = irq >> 5;

    if(on != 0)
    {
        a7_gic_enable_irq(irq);
    }
    else
    {
        /* 同 enable：ICENABLER 也是数组，不带偏移只关得掉 0..31。 */
        (&A7_GICD_ICENABLER)[word] = bit;
        __asm__ volatile("dsb" ::: "memory");
    }
    return 0;
}

static int32 a7_gic_irq_ack(uint32 irq)
{
    A7_GICC_EOIR = irq;
    return 0;
}

/* 线号条数来自板级（A7_GIC_IRQ_LINES 是 SoC 事实，见 arkrtos_a7_platform_cfg.h）；
 * base 恒为 0：GICv2 的线号空间本来就是 0..N-1，没有「外挂控制器再往高段挂」
 * 那种事 —— 那类级联在 GICv2 上走的是某一条 SPI 的中断处理里再分发。 */
static const arkrtos_irq_chip_t s_a7_gic_chip = {
    "gicv2",
    0u,
    A7_GIC_IRQ_LINES,
    a7_gic_irq_set_enabled,
    a7_gic_irq_ack
};
#endif /* ARKRTOS_USE_IRQ */

/**
* @brief 中断控制器初始化（内核在任务注册之后调用）
* @details 顺序：装向量表 → 初始化 GIC → 使能通用定时器的两条 PPI。
*          向量表必须在任何中断使能之前装好，否则第一条中断会落到 VBAR=0
*          （NOR 地址 0 上是向量表还是别的，真硅上不一定）。
*/
void arkrtos_port_irq_init(void)
{
    extern char a7_vectors[];

    /* 异常栈池先建基线：图案填好之后，任何一次异常 C 段都会在池子里留下
     * 水位线（见 arkrtos_port_trap_stack_watermark 的注释）。放在这一层而
     * 不是异常路径：4 KB × 33 块一次性填充，几十毫秒级的初始化开销，
     * 绝不能进中断延迟。 */
    a7_trap_stack_pool_init();

#if (ARKRTOS_USE_A7_FPU == 1)
    /* 浮点单元上电：CPACR 放 CP10/CP11、置 FPEXC.EN。**必须在第一个任务
     * 起来之前**（首个 VFP 指令之前），否则第一条 vldmia 就 UNDEF。放在
     * 这一层而不是 board_init：它是 port 的职责（CPACR 是 CPU 的），
     * 板级只管时钟与引脚。 */
    a7_fp_hw_init();
#endif

    a7_vbar_write((uint32)(unsigned long)a7_vectors);
    __asm__ volatile("isb" ::: "memory");

    a7_gic_init();
    a7_gic_enable_irq(A7_TIMER_PPI);
    if(A7_TIMER_PPI_NS != A7_TIMER_PPI)
    {
        a7_gic_enable_irq(A7_TIMER_PPI_NS);
    }

#if (ARKRTOS_USE_IRQ == 1)
    /* 把 GIC 登记成中断核心的一个控制器。失败要能看出来：-4 = 这段线号已被
     * 别的控制器认领，-6 = 控制器表满。两种都是构建配置错误，打出来，不静默。 */
    {
        int32 irc = arkrtos_irq_chip_register(&s_a7_gic_chip);

        a7_puts("[a7] irq core rc=");
        a7_putu((uint32)irc);
        a7_puts(" lines=");
        a7_putu(A7_GIC_IRQ_LINES);
        a7_puts("\n");
    }
#endif

    a7_puts("[a7] gic enabled, typer=");
    a7_puthex(A7_GICD_TYPER);
    a7_puts(" timer ppi=");
    a7_putu(A7_TIMER_PPI);
    a7_puts("/");
    a7_putu(A7_TIMER_PPI_NS);
    a7_puts(" vbar=");
    a7_puthex((uint32)(unsigned long)a7_vectors);
    a7_puts("\n");

    /* 复位后 CPSR.I = 1，GIC/定时器都就绪了就得显式开 —— 上面每一次打印
     * 都会进出临界区，靠 exit_critical 的副作用「碰巧」开中断是不允许的：
     * 临界区必须恢复进它之前的状态，不能兼任开机开关。 */
    arkrtos_port_enable_irq();
}

/**
* @brief 软件触发一条中断线（GICv2 SGI，见 arkrtos_hal.h 的"可选能力"）
* @details 只接受 SGI（0..15）：PPI/SPI 在 GICv2 上不能软件触发，写 SGIR 也
*          不会让它们挂起。传别的号静默忽略 —— 这是「参数非法」，不是
*          「中断丢了」，用它的只有自检与门禁。
*          目标过滤位 [25:24] = 0b10（只投给发起请求的这颗核）：多核上必须写，
*          0b00 会广播给所有核，自检会看到两倍的次数。
*/
void arkrtos_port_irq_inject(uint32 irq)
{
    if(irq >= 16u)
    {
        return;
    }
    __asm__ volatile("dsb" ::: "memory");
    A7_GICD_SGIR = (irq & 0x0Fu) | 0x02000000u;
    __asm__ volatile("dsb" ::: "memory");
}

__attribute__((weak)) void arkrtos_port_board_init(void)
{
    /* 板级会覆盖它（控制台/时钟树/MMU 表）。缺省什么都不做：
     * QEMU 起来时 UART 与定时器频率已经是可用的。 */
}

__attribute__((weak)) void arkrtos_port_set_idle_mpu(uint32 task_func, uint32 stack_addr,
                                                     uint32 stack_size)
{
    (void)task_func;
    (void)stack_addr;
    (void)stack_size;
}

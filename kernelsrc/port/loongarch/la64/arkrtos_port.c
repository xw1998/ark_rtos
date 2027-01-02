/**
* @file arkrtos_port.c
* @brief Ark RTOS LoongArch64 移植层实现
* @details 实现 arkrtos_hal.h 声明的全部硬件抽象接口。目标平台是 QEMU 的
*          `virt` 机器（单核、PLV0、无页表），但本文件里只有 CSR 编号、
*          定时器与 UART 的常量是平台相关的，其余都是 LoongArch 架构本身
*          的约定，换到真实的 LA64 芯片时只需要改板级头。
*
*          ## 与 Cortex-M / RISC-V 移植的对应关系
*
*          | Cortex-M              | RISC-V                  | 本移植                       |
*          |-----------------------|-------------------------|------------------------------|
*          | SVC 异常              | `ecall`（号经 a7）      | `syscall code`（号在指令里） |
*          | PendSV 切换           | CLINT 软件中断          | **就地切换**（无软中断可用） |
*          | SysTick 节拍          | CLINT 机器定时器        | TCFG/TICLR 定时器            |
*          | 硬件自动压栈异常帧    | trap_entry 手写 144 字节| eentry 手写 256 字节帧       |
*          | PRIMASK               | mstatus.MIE             | CRMD.IE                      |
*          | IPSR != 0 判在中断里  | 软件计数 s_in_trap      | 软件计数 s_in_trap           |
*
*          ## 为什么没有「挂起切换」
*
*          LoongArch 的 CSR.IPI 只向**其他核**发中断：单核上 `csrwr` 自触发
*          实测不产生任何中断（docs 里有探针记录），所以没有 RISC-V 中
*          MSIP/PendSV 那样的「置挂起位、异常返回后再进一次 trap」的机制。
*          于是切换分成两种落点，共用同一种 256 字节帧：
*
*          - **任务上下文调用**（arkrtos_port_switch_task）：直接在调用者栈上
*            构造同格式帧并 ertn，见 arkrtos_context.S 的
*            `arkrtos_port_switch_task`。此时若在异常内部则只置
*            `s_switch_pending`，由异常出口结算。
*          - **异常内部调用**（节拍 / SVC 处理程序里）：置 `s_switch_pending`，
*            la_trap_c() 在返回前调一次 arkrtos_sched_is_switching() /
*            activate()，等价于 RISC-V 那次「异常返回后立刻进的软中断」。
*
*          ## 已经知道的边界（不得当成「已有隔离」对外表述）
*
*          1) **PLV3 用户态隔离已打开**（ARKRTOS_USE_PRIV=1）：内核低 20 MB
*             （RAM 16 MB 档；RAM 8 MB 档仍是 16 MB）、
*             内核 UART 都是 PLV0 页，App 只拿到一页 2 MB（PLV3）加一页 UART
*             别名。App 碰内核页 = PPI(7)、碰未映射地址 = 重填异常(1/2/3)、
*             执行 CSR = IPE(14)，三条都走内核的故障恢复而不是停机。
*             **没有做的**：没有软件页表（TLB 条目是启动时写死的静态映射，
*             没有按需换页、没有 swap）、App 页是整页 RWX（不做 W^X）、
*             App 的 sp 由 App 自己决定 —— 它若指向内核页，trap 帧就会按它
*             给的位置写；
*          2) 普通异常（eentry）与被中断的任务共用同一个栈（没有独立 handler
*             栈）；只有 TLB 重填这条入口用静态故障栈（la_refill_stack），
*             因为重填可能是「被打断的 sp 本身就是坏的」引起的；
*          3) trap 不可嵌套：进异常时 CRMD.IE 已被硬件清零，处理程序全程关中断；
*          4) `syscall` 之后 ERA 由本层加 4（硬件不会自己前进，不加上就是死循环）；
*          5) **64 位指针、32 位内核**：内核的地址字段是 uint32，本 port 在两处
*             （sched_activate 的帧指针、任务栈指针）显式截断到 32 位再回填。
*             QEMU virt 的 RAM 全在低 4 GB 内，所以截断不丢信息；换到高地址
*             布局的机器上必须先改内核的地址宽度，不能靠这个 port。
*
* @author xw
*/

#include "arkrtos_hal.h"
#include "arkrtos_task.h"
#include "arkrtos_fault.h"
#if (ARKRTOS_USE_LINUX_ABI == 1)
#include "arkrtos_linux_abi.h"   /* rseq_cs 的中止点（见 la_trap_c 出口） */
#endif
#include "arkrtos_ushell_upcall.h"   /* SEC-G08：upcall 桩与初始帧的 port 契约 */
#include "arkrtos_smp.h"       /* arkrtos_smp_ipi_handler()：主核 IPI 入口（R1） */

/* COW 调试打印（写复制逐对一行 `[LA64U] pg cow copy idx=`、fork 收口一行
 * `[LA64U] pg cow fork shared=`）默认关闭：一次 fork 后写满窗口就是六万多行
 * 串口输出，会把 wall 与节拍一起拖到无法当性能读数（T136 实测 tick 与 wall
 * 差约 80×）。门禁需要这两类行时在编译参数里给 `-DARKRTOS_LA64_COW_TRACE=1`
 * （`tools/fork_gate.py` 的 COW 档即如此），默认档一个字符都不输出。 */
#ifndef ARKRTOS_LA64_COW_TRACE
#define ARKRTOS_LA64_COW_TRACE 0
#endif

/* 板级输出。port 层不包含 board/<板>/arkrtos_board.h（换板时这个头会换），
 * 这几个函数是唯一需要解析的板级符号，就地声明即可。 */
extern void arkrtos_board_puts(const char *s);
extern void arkrtos_board_putu(uint32 val);
extern void arkrtos_board_puthex(uint32 val);
#include "arkrtos_config.h"
#if (ARKRTOS_USE_SMP == 1)
#include "arkrtos_smp.h"
#endif
#if (ARKRTOS_USE_SMP_SCHED == 1)
#include "arkrtos_smp_sched.h"
#endif
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
#include "arkrtos_smp_symmetric.h"   /* BKL：所有核的内核入口共用一把锁 */
#endif

#if (ARKRTOS_USE_RTSTAT == 1)
#include "arkrtos_rt.h"
#endif

#ifdef ARKRTOS_BOARD_CONFIG
#include ARKRTOS_BOARD_CONFIG
#endif

/* ============================================================
 * CSR 编号（LoongArch 手册固定值，不随平台变化）
 * ============================================================ */
#define LA_CSR_CRMD         0x0
#define LA_CSR_PRMD         0x1
#define LA_CSR_EUEN         0x2         /* bit0 = FPE（浮点使能） */
#define LA_CSR_ECFG         0x4
#define LA_CSR_ESTAT        0x5
#define LA_CSR_ERA          0x6
#define LA_CSR_EENTRY       0xC
#define LA_CSR_TCFG         0x41
#define LA_CSR_TVAL         0x42
#define LA_CSR_TICLR        0x44
#define LA_CSR_TID          0x40        /* 只读：本核硬件号 */

/* 分页 / TLB 相关（PRIV=1 时才用到）。TLBEHI 的低 13 位是 VPPN 的起点，
 * 所以「页基址」直接写进 TLBEHI 就是对的，不需要移位。 */
#define LA_CSR_BADV         0x7
#define LA_CSR_TLBIDX       0x10
#define LA_CSR_TLBEHI       0x11
#define LA_CSR_TLBELO0      0x12
#define LA_CSR_TLBELO1      0x13
#define LA_CSR_ASID         0x18
#define LA_CSR_STLBPS       0x1e        /* STLB 页大小（PS 在 [4:0]） */
#define LA_CSR_TLBRENTRY    0x88
#define LA_CSR_TLBRBADV     0x89
#define LA_CSR_TLBRERA      0x8A
#define LA_CSR_TLBRELO0     0x8C
#define LA_CSR_TLBRELO1     0x8D
#define LA_CSR_TLBREHI      0x8E        /* 重填入口用的 entryhi（PS 在 [5:0]，VPPN 从 bit13 起） */
#define LA_CSR_TLBRPRMD     0x8F

/* CRMD：PLV[1:0]、IE[2]、DA[3]、PG[4] */
#define LA_CRMD_IE          (1u << 2)
#define LA_CRMD_DA          (1u << 3)   /* 直接地址模式：不翻译、也不做任何 PLV 检查 */
#define LA_CRMD_PG          (1u << 4)   /* 分页使能：访存经 TLB 翻译并做权限检查 */

/* PRMD：PPLV[1:0]、PIE[2]、PWE[3]（位序与 CRMD 低 4 位相同，容易记反）。
 * `ERTN` 按 PRMD.PPLV 写 CRMD.PLV、按 PRMD.PIE 写 CRMD.IE，
 * 因此「回到 PLV0 且开中断」= PPLV=0 + PIE=1 = **0x4**，不是 0x1。 */
#define LA_PRMD_INIT        (0x4u)

/* ESTAT：IS[12:0]、Ecode[21:16]、EsubCode[30:22] */
#define LA_ESTAT_IS_TIMER   (1u << 11)      /* TI：定时器中断 */
#define LA_ESTAT_IS_IPI     (1u << 12)      /* IPI：核间中断（只有 SMP 档有入口） */
#define LA_ESTAT_ECODE_SYS  (0xBu)          /* SYS：syscall    */
#define LA_ESTAT_ECODE_INT  (0x0u)          /* 中断（Ecode=0，靠 IS 分源） */
#define LA_ESTAT_ECODE_PPI  (0x7u)          /* PPI：页存在但 PLV 不够（App 摸内核页） */
#define LA_ESTAT_ECODE_IPE  (0xEu)          /* IPE：特权指令（App 执行 CSR / idle） */

/* ECFG：LIE[12:0]、VS[15:13]。定时器 = LIE[11]、核间中断 = LIE[12] */
#define LA_ECFG_LIE_TIMER   (1u << 11)
#define LA_ECFG_LIE_IPI     (1u << 12)

/* TCFG：En[0]、Periodic[1]、InitVal[31:2] */
#define LA_TCFG_EN          (1u << 0)
#define LA_TCFG_PERIODIC    (1u << 1)

/* syscall 指令编码：`syscall code` = 0x002B0000 | code(15 位) */
#define LA_INSN_SYSCALL_OP  (0x002B0000u)
#define LA_INSN_SYSCALL_NUM (0x7FFFu)

/* 定时器计数时钟：QEMU virt 实测 TCFG 计数 25 MHz（InitVal=2000000 时
 * 10 s 内 125 次中断，误差 <1%）。换平台由板级头覆盖。 */
#ifndef ARKRTOS_PORT_TIMER_HZ
#define ARKRTOS_PORT_TIMER_HZ   25000000u
#endif

/* rdtime 计数时钟：QEMU virt 实测 100 MHz（rdtime 1e9 ticks ≈ 10.0 s，
 * 与主机时间差 1.9%，含启动开销）。这个时钟给 delay_us 与
 * get_timer_counter 用，与上面的定时器时钟是两个独立的计数源。 */
#ifndef ARKRTOS_PORT_RDTIME_HZ
#define ARKRTOS_PORT_RDTIME_HZ  100000000u
#endif

/* ============================================================
 * trap 帧索引（与 arkrtos_context.S 的 256 字节布局一一对应）
 * ============================================================ */
#define LA_FR_RA            (0u)
#define LA_FR_TP            (1u)
#define LA_FR_SP            (2u)
#define LA_FR_A0            (3u)
#define LA_FR_ERA           (30u)   /* 偏移 240 */
#define LA_FR_PRMD          (31u)   /* 偏移 248 */

/* 帧里的 GPR/ERA/PRMD 部分恒为前 32 个字：打印与清帧都只认这个数。
 * 打开 ARKRTOS_USE_FPU 后帧在其上追加 32 个 FPR（256 + 8*i -> $f{i}），
 * 布局与 arkrtos_context.S 的 LA_FP_SAVE/LA_FP_RESTORE 一一对应。 */
#define LA_FR_GPR_WORDS     (32u)

#if (ARKRTOS_USE_FPU == 1)
#if (ARKRTOS_USE_LASX == 1)
/* 在 LSX 档（1040 字节）之后再加 1024 字节 LASX 槽区（32 x 32 字节，
 * 起点按 32 字节对齐取 1040 或 1056，见 arkrtos_context.S 的宏）。
 * 帧长 2080 = 260 * 8，仍是 16 的倍数（sp 的对齐不变）。 */
#define LA_FR_WORDS         (260u)  /* 2080 字节 = 260 * 8 */
#define LA_FR_SIZE          (2080u)
/* T113：信号快照的 LASX 槽位规范布局。快照（内核缓冲 / 用户栈）换基址后
 * 32 字节相位可能翻转（T112 定性：保存帧基址 mod 32 = 0 → 槽偏移 1056，
 * rt_sigreturn 恢复帧基址 mod 32 = 16 → LA_FP_RESTORE 取偏移 1040 读到
 * 空隙）。导出/导入把 LASX 块统一存到规范位：字 132..259（字节
 * 1056..2079）放 32 x 32 字节块，字 130..131（字节 1040..1055）恒 0；
 * 按各自帧基址相位（与 arkrtos_context.S 的 LA_FP_SAVE/RESTORE 同一算式
 * ((base + 1056) & ~31) - base）取出/放回槽位。 */
#define LA_FR_LASX_GAP_WORD     (130u)  /* 字节 1040 */
#define LA_FR_LASX_CANON_WORD   (132u)  /* 字节 1056 */
#define LA_FR_LASX_WORDS        (128u)  /* 1024 字节 = 32 x 32 */
#elif (ARKRTOS_USE_LSX == 1)
/* 528 字节（32 GPR + ERA/PRMD + 32 FPR + FCSR）+ 512 字节向量区
 * （528 + 16*i -> $vr{i}）。C 侧只用到 SIZE，向量区不进字索引。 */
#define LA_FR_WORDS         (130u)  /* 1040 字节 = 130 * 8 */
#define LA_FR_SIZE          (1040u)
#else
#define LA_FR_WORDS         (66u)   /* 528 字节：32 GPR + ERA/PRMD + 32 FPR */
#define LA_FR_SIZE          (528u)
#endif
#else
#define LA_FR_WORDS         (32u)   /* 256 字节 */
#define LA_FR_SIZE          (256u)
#endif

/* 帧槽是 **8 字节**（LA64 的通用寄存器宽度），所以 C 侧绝不能用 uint32*
 * 去索引：uint32 在 LP64 下是 4 字节，frame[i] 只会走到真实槽位的低半部，
 * 32 个索引只覆盖 128 字节。用这个类型取代原来的 uint32*。 */
typedef unsigned long la_frame_word;

/* ============================================================
 * 内部状态
 * ============================================================ */

/* 是否已经在异常处理程序内部。LoongArch 进异常后没地方读「我在哪一层」，
 * 而内核需要这个判定决定「注册唤醒」还是「就地让出」。 */
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
/* 对称档下两颗核会同时进异常，"在不在异常里"必须按核记。默认档仍是原来
 * 那个全局变量，逐位不变。 */
static volatile uint32 s_in_trap_cpu[ARKRTOS_CPU_NUM];
#define s_in_trap  (s_in_trap_cpu[arkrtos_port_cpu_id()])
#else
static volatile uint32 s_in_trap = 0u;
#endif

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
/* 次核「请求一次 resched」标志：次核在**任务上下文**里要换任务时不能走
 * 就地切换（那条路径的静态栈、窗口状态全是单核形状），改为发一次
 * `syscall 0` 进异常，由 la_smp_trap_c 的 SYS 分支识别后直接换帧。
 * 每核一份：一次 syscall 只可能来自本核。 */
static volatile uint32 s_resched_trap_cpu[ARKRTOS_CPU_NUM];
#endif

/* 异常内部请求的切换：节拍处理与 SVC 处理都可能发起，由异常出口统一结算。
 * 单核 + trap 不嵌套 ⇒ 一个标志就够。 */
static volatile uint32 s_switch_pending = 0u;

/* 任务切换门闩：enter_idle 之前不切（与 M4 / RV32 移植同一语义）。 */
static uint8 s_switch_ready = 0u;

#if (ARKRTOS_USE_PRIV == 1)
/* 下一个要恢复的任务的 PLV（0 = 内核任务，3 = App）。
 * arkrtos_port_set_thread_priv() 只写这里：它被调用时（在
 * arkrtos_sched_activate() 内部）手上没有帧指针，而 ertn 只认帧里的
 * PRMD.PPLV —— 帧由拿到的返回值补写，见 LA_PRIV_APPLY。 */
static uint32 s_next_pplv = 0u;
#endif

/* 异常码短名（定义在异常分发一节，故障打印要用，这里先声明） */
static const char *la_ecode_name(uint32 ecode);

/* App 侧故障计数：只增不减，给「真的拒了几次」一个可核对的数。 */
volatile uint32 la_cnt_ppi = 0u;
volatile uint32 la_cnt_ipe = 0u;
volatile uint32 la_cnt_refill = 0u;
volatile uint32 la_cnt_other = 0u;

/* 外部符号：异常入口与汇编入口 */
extern void eentry(void);
extern void arkrtos_port_resume_task(unsigned long stack_ptr);
static void la_fatal_dump(la_frame_word *frame);
extern void arkrtos_port_enter_idle(unsigned long stack_ptr, uint32 use_priv);

#if (ARKRTOS_USE_PRIV == 1)
/* TLB 重填入口（arkrtos_context.S）。重填时硬件不保存任何通用寄存器，
 * 入口第一件事就是换到静态故障栈，见 la_refill_c()。 */
extern void tlb_refill_entry(void);
/* App 故障的派发入口（同上，换栈后再进 C，见 arkrtos_context.S） */
extern void la_app_fault_switch(la_frame_word *frame, uint32 ecode);
#endif

#if ((ARKRTOS_USE_SMP == 1) && (ARKRTOS_USE_PRIV == 1))
/* 次核的 TLB 重填入口（R2，arkrtos_context.S）：只差第一件事 —— 换到
 * **本核自己的**静态故障栈。两核同时重填时共用一份帧会互相踩掉对方保存的
 * 通用寄存器，所以每核一份。 */
extern void tlb_refill_entry_secondary(void);
#endif

/* 板级可覆盖的故障报告（默认什么都不打，见文件末尾） */
void arkrtos_port_fatal_report(uint32 code);

/* ============================================================
 * CSR 小工具
 * @note csrxchg 的 rd 既是「新值来源」也是「旧值去处」，所以每个小工具
 *       都单独写死 CSR 立即数：csr 必须是汇编期常量，无法用操作数传。
 * ============================================================ */
static uint32 la_crmd_read(void)
{
    uint32 v;

    __asm__ volatile("csrrd %0, 0x0" : "=r"(v) : : "memory");
    return v;
}

static uint32 la_estat_read(void)
{
    uint32 v;

    __asm__ volatile("csrrd %0, 0x5" : "=r"(v) : : "memory");
    return v;
}

static void la_estat_clear(void)
{
    uint32 v = 0u;

    __asm__ volatile("csrwr %0, 0x5" : "+r"(v) : : "memory");
}

static uint32 la_rdtime(void)
{
    uint32 lo;

    __asm__ volatile("rdtime.d %0, $zero" : "=r"(lo) : : "memory");
    return lo;
}

#if (ARKRTOS_USE_RDTIME_MS == 1)
/* T138：guest 毫秒钟用的 64 位 rdtime 读数。上面的 la_rdtime() 只留低 32 位，
 * @100 MHz 每 42.95 s 回绕；毫秒换算要读完整 64 位再做差值。 */
static unsigned long long la_rdtime64(void)
{
    unsigned long long v;

    __asm__ volatile("rdtime.d %0, $zero" : "=r"(v) : : "memory");
    return v;
}
#endif

/**
* @brief 微秒 -> 定时器计数
* @note 定时器时钟是 25 MHz 的整数倍关系，按「先约分再相乘」拆开避免
*       64 位乘除；与 RISC-V 版同一写法（那边是因为工具链没有对应 libgcc）。
*/
static uint32 la_us_to_counts(uint32 us)
{
    uint32 counts;

#if ((ARKRTOS_PORT_TIMER_HZ % 1000000u) == 0u)
    counts = us * (ARKRTOS_PORT_TIMER_HZ / 1000000u);
#elif ((ARKRTOS_PORT_TIMER_HZ % 1000u) == 0u)
    counts = ((us / 1000u) * (ARKRTOS_PORT_TIMER_HZ / 1000u))
           + (((us % 1000u) * (ARKRTOS_PORT_TIMER_HZ / 1000u)) / 1000u);
#else
    counts = (us / 1000u) * (ARKRTOS_PORT_TIMER_HZ / 1000u);
#endif

    if(counts == 0u)
    {
        counts = 1u;
    }

    return counts;
}

/* 写 TCFG：初始化值放 [31:2]，bit1 周期模式、bit0 使能。
 * @note 不能写 TVAL 来装周期：实测写 TVAL 会立刻触发 INE 异常（Ecode=0xD），
 *       硬件不允许用 TVAL 改 InitVal。 */
static void la_tcfg_write(uint32 init_val)
{
    uint32 v = ((init_val & 0x3FFFFFFFu) << 2) | LA_TCFG_PERIODIC | LA_TCFG_EN;

    __asm__ volatile("csrwr %0, 0x41" : "+r"(v) : : "memory");
}

static void la_ticlr_clear(void)
{
    uint32 v = 1u;

    __asm__ volatile("csrwr %0, 0x44" : "+r"(v) : : "memory");
}

/* ============================================================
 * CPU 控制
 * ============================================================ */
void arkrtos_port_wfi(void)  { __asm__ volatile("idle 0" ::: "memory"); }
void arkrtos_port_wfe(void)  { __asm__ volatile("idle 0" ::: "memory"); }   /* 无 WFE，等价于等中断 */
void arkrtos_port_nop(void)  { __asm__ volatile("nop"    ::: "memory"); }
void arkrtos_port_isb(void)  { __asm__ volatile("ibar 0" ::: "memory"); }
void arkrtos_port_dsb(void)  { __asm__ volatile("dbar 0" ::: "memory"); }
void arkrtos_port_dmb(void)  { __asm__ volatile("dbar 0" ::: "memory"); }

/* ============================================================
 * 原子操作与多核支持
 * ============================================================ */

/**
* @brief 比较并交换（LL/SC 实现）
* @details LoongArch 的 `ll.w` / `sc.w` 是真原子指令。单核下关中断也算
*          正确，但这套写法在 SMP 上同样成立，将来换多核不用重写。
* @note 用 `.w` 而不是 `.d` 与内核的 uint32 宽度严格对应：内核的原子量
*       是 32 位，用 64 位原子会读写到相邻字段。
*/
uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect, uint32 new_value)
{
    uint32 old;
    uint32 fail;
    do
    {
        __asm__ volatile("ll.w %0, %1, 0"
                         : "=&r"(old)
                         : "r"(p_addr)
                         : "memory");

        if(old != expect)
        {
            /* 值已被别人改过：直接放弃，不写回。
             * 不要用 "sc.w $zero, addr, 0" 撤销保留——sc.w 若成功会把 0
             * 真的写进 *p_addr（本仓库踩过：在线掩码被静默清零，表现为
             * 次核明明上线却一直读到 mask=0）。ll 的保留由本核下一次
             * ll/sc 或 ertn 自然失效。 */
            return 0u;
        }

        /* sc.w rd, rj, si14：rd 既是"要写的值"也是"成功标志"（0=成功）。
         * 所以必须先用 or 把 new_value 放进 rd，再用 p_addr 当地址。
         * 写成 "sc.w %0, %2, 0"（rd 是输出、rj 是 new_value）会把
         * new_value 当地址、把 rd 里的垃圾当数据写出去——不报错，静默
         * 错答案：CAS 返回成功但目标内存一个字都没改。 */
        __asm__ volatile("or   %0, %2, $zero\n\t"
                         "sc.w %0, %1, 0"
                         : "=&r"(fail)
                         : "r"(p_addr), "r"(new_value)
                         : "memory");
        if(fail == 0u)
        {
            return 1u;                    /* 手册语义：rd=0 表示成功 */
        }
        /* QEMU 的 LoongArch 后端把 SC 的「成功」编码成 rd=1（与手册相反）：
         * 实测 sc.w 明明把 0x123 写进了内存，rd 却读到 1。只看 rd 就会把
         * 「已经写成功」判成失败，重试时 ll 读到自己刚写的值又走
         * old != expect 分支返回 0 —— 锁字被置 1 却没有持有者，单核上直接
         * 死等（表现为整机停摆：lock=1 / owner=0xffffffff / nest=0）。
         * 所以加第二判据：回读内存，值已经是 new_value 就认定成功。
         * 锁字 0->1 这种一次性迁移下该判据不会误判；理论上的 ABA（别人把
         * 同一个 new_value 写回去）要求对手已经赢下这次 CAS，且只影响多核
         * 同时抢同一把锁的场景。 */
        if(*(volatile uint32 *)p_addr == new_value)
        {
            return 1u;
        }
    } while(1);
}

uint32 arkrtos_port_cpu_id(void)
{
#if (ARKRTOS_USE_SMP == 1)
    /* CSR.TID 是只读的"定时器 ID"，其值就是硬件核号：QEMU 在 cpu reset 里
     * 写 env->CSR_TID = cs->cpu_index（target/loongarch/cpu.c:551）。读 CSR
     * 不需要 TLB，也不受 CRMD.DA 影响，所以次核一进 C 就能用。
     *
     * 关档（默认）下仍然返回常量 0：默认镜像的字节不许因为这一条变动。 */
    unsigned long tid;

    /* 不用 LA_CSRR 宏：它定义在本文件后半段（分页那一节），这个函数在它
     * 之前，宏还不存在（症状是链接期报 undefined reference to LA_CSRR）。 */
    __asm__ volatile("csrrd %0, 0x40" : "=r"(tid) : : "memory");
    return (uint32)(tid & 0x3FFu);        /* 规范里 TID 的核号在低 10 位 */
#else
    return 0u;
#endif
}

void arkrtos_port_spin_hint(void)
{
    __asm__ volatile("nop" ::: "memory");
}

#if (ARKRTOS_USE_SMP == 1)
/* ------------------------------------------------------------
 * SMP：次核启动与核间中断（QEMU virt / Loongson IPI）
 *
 * @details 2026-11-19 从 QEMU 9.2.3 源码 + 实跑确认的协议：
 *          -kernel 直启模式下，CPU0 的复位 PC 是内核入口，**其余核**的复位
 *          PC 是 VIRT_FLASH0_BASE，那里烧着 hw/loongarch/boot.c 的
 *          slave_boot_code。这段固件做四件事：把 EENTRY 清零、清 CRMD.IE、
 *          打开 ECFG 的 IPI 位并把本核 CORE_EN 写 0xfff，然后在
 *          `idle 0` 里轮询自己的 IOCSR mailbox(0x1020)；mailbox 非 0 就
 *          读它当入口地址跳过去。所以「启动次核」= 写 mailbox + 发一个 IPI。
 *          **次核根本不经过我们 ELF 的 _start**，它的第一段我方代码是
 *          arkrtos_context.S 里的 arkrtos_smp_secondary_entry。
 *
 *          IOCSR 窗口（include/hw/intc/loongson_ipi_common.h，
 *          SMP_IPI_MAILBOX = 0x1000，不是 0x10000）：
 *            0x1000 STATUS    读：本核挂起的 IPI 向量位图
 *            0x1004 EN        读写：本核使能的向量位图
 *            0x100C CLEAR     写：清挂起（写 1 的位被清）
 *            0x1020 BUF0      次核入口地址（mailbox 槽 0）
 *            0x1040 IPI_SEND  写 32 位：(目标核号 << 16) | 向量号(0..31)
 *            0x1048 MAIL_SEND 写 64 位：(地址 << 32) | (核号 << 16)，只认 8 字节访问
 *
 *          MAIL_SEND 的 bit27..30 是**保留原值的字节掩码**（QEMU 里 mask=0
 *          表示四个字节全用新值；写 0xF 反而一个字节也写不进去），所以这里
 *          只给核号、掩码位保持 0。
 *
 *          入口地址必须是**物理地址**：次核从 pflash 跳过来时 CRMD.DA=1，
 *          不做地址翻译。本镜像链接在 0x00200000 且恒等映射，直接取符号地址。
 *
 *          2026-11-19 范围：② 次核启动 ③ IPI 通路 已跑通；④ 调度分核由
 *          独立模块 arkrtos_smp_sched.c 承担（ARKRTOS_USE_SMP_SCHED，默认
 *          关）。打开后次核有自己的运行队列与节拍，任务由调用方显式迁移；
 *          **全局调度表/就绪位图/延时链仍然只有 CPU0 一份**，所以这不是
 *          对称多核，两件事不能混着说。
 * ------------------------------------------------------------ */
#define LA_IOCSR_IPI_STATUS     0x1000u
#define LA_IOCSR_IPI_EN         0x1004u
#define LA_IOCSR_IPI_CLEAR      0x100Cu
#define LA_IOCSR_IPI_SEND       0x1040u
#define LA_IOCSR_MAIL_SEND      0x1048u

/* 次核入口（arkrtos_context.S）：读 CSR.TID 选自己的栈、装 EENTRY/ECFG/
 * CORE_EN、开 IE，然后进 arkrtos_smp_secondary_main()。 */
extern void arkrtos_smp_secondary_entry(void);

static void la_iocsr_write_w(uint32 addr, uint32 val)
{
    /* GNU as 语法：iocsrwr.w rd, rj —— 把 rd 写进 rj 指向的 IOCSR。 */
    __asm__ volatile("iocsrwr.w %0, %1" : : "r"(val), "r"(addr) : "memory");
}

static void la_iocsr_write_d(uint32 addr, unsigned long val)
{
    __asm__ volatile("iocsrwr.d %0, %1" : : "r"(val), "r"(addr) : "memory");
}

/**
* @brief 清本核挂起的 IPI（读 STATUS 0x1000 → 写 CLEAR 0x100C）
* @note 写 1 的位被清。不清的话 ertn 回去立刻再进一次，变成中断风暴。
*       这段序列原来只存在于「调度分核」那一档的次核路径里；R1 把主核
*       也接上了 IPI 入口，两处因此共用这一份（次核汇编路径仍在汇编里
*       自己清，那是它进 C 之前必须做的事）。
*/
static void la_ipi_clear_pending(void)
{
    uint32 st = 0u;

    __asm__ volatile("iocsrrd.w %0, %1" : "=r"(st) : "r"(LA_IOCSR_IPI_STATUS));
    la_iocsr_write_w(LA_IOCSR_IPI_CLEAR, st);
}

int32 arkrtos_port_cpu_start(uint32 cpu)
{
    unsigned long entry = (unsigned long)&arkrtos_smp_secondary_entry;

    if((cpu == 0u) || (cpu >= (uint32)ARKRTOS_CPU_NUM))
    {
        return -1;
    }

    /* 先放入口地址、再发 IPI：反过来的话次核可能从 mailbox 读到 0 直接跳 0。 */
    la_iocsr_write_d(LA_IOCSR_MAIL_SEND,
                     (entry << 32) | ((unsigned long)cpu << 16));

    la_iocsr_write_w(LA_IOCSR_IPI_SEND, (cpu << 16) | 1u);
    return 0;
}

int32 arkrtos_port_send_ipi(uint32 cpu)
{
    if(cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        return -1;
    }

    /* 核 0 现在也能收（R1，2026-11-23）：la_trap_c 的中断分派里有一条
     * LA_ESTAT_IS_IPI 分支，arkrtos_port_irq_init() 也把 CORE_EN 与
     * ECFG.LIE[12] 打开了。此前这里拒绝核 0，理由是「主核没有 IPI 处理
     * 路径」——那条理由已经不存在，所以这里不再拒绝；越界仍然报 -1。
     * 自投（CPU0 发给 CPU0）也走同一条路径：QEMU 的 loongson-ipi 对目标
     * 核一视同仁，回来时同样落在 la_trap_c 的 IS_IPI 分支上。 */
    la_iocsr_write_w(LA_IOCSR_IPI_SEND, (cpu << 16) | 1u);
    return 0;
}
#endif /* ARKRTOS_USE_SMP == 1 */

/* ============================================================
 * 分页与 TLB（PLV3 用户态隔离）
 * @details LoongArch 上「保护」只有一条路：分页 + TLB 条目里的 PLV。
 *          CRMD.DA=1 时地址直接当物理地址用，**连 PLV 检查都不做** ——
 *          这就是旧版本「只跑 PLV0、没有隔离」的真相。打开 PG 之后每次
 *          访存都要先过条目的 V / PLV / WE / NX 判定，越权变成异常。
 *
 *          这里不用软件页表：QEMU 9.2.3 的 loongarch 目标 cpu->ptw = OFF，
 *          既没有硬件遍历器，也没有 PWCL/PWCH 的配置，所以走「启动时
 *          一次性写死 TLB 条目」的静态映射（四条）：
 *
 *          | 区域                       | VA            | PS | PLV | 权限 |
 *          |----------------------------|---------------|----|-----|------|
 *          | 内核低 20 MB（镜像/数据/栈）| 0x00000000   | 22 |  0  | RWX  |
 *          | 内核 UART                  | 0x1FE00000    | 12 |  0  | RW   |
 *          | App 页（代码/数据/栈）     | APP_BASE      | 20 |  3  | RWX  |
 *          | App 的 UART 别名           | APP_UART 页   | 12 |  3  | RW   |
 *
 *          一条条目管「偶页 + 奇页」两页（LO1 的 PA 恒等于 LO0 + 2^PS），
 *          所以 PS=22 的一条覆盖 8 MB：RAM 8 MB 档低 16 MB 两条就够；
 *          RAM 16 MB 档（T123）内核段到 0x01400000，第三条 PS=22 覆盖
 *          0x01000000~0x017FFFFF（条件编译，见 la_mmu_fill_static）。
 *
 *          PLV3 的页对 PLV0 **也**可访问（RPLV=0 时判 PLV <= 条目 PLV），
 *          于是内核读写 App 页（trap 帧、栈帧重建）不用额外映射，
 *          任务切换也不必重编程 TLB —— 切换只改帧里的 PRMD.PPLV。
 * ============================================================ */

/* App 页几何：板级头可覆盖。默认 2 MB @ 0x02000000（QEMU DRAM 内、
 * 内核镜像与内核 RAM 之外的空地，见 board/qemu_loongarch64 的几何注释）。 */
#ifndef ARKRTOS_QEMU_APP_BASE
#define ARKRTOS_QEMU_APP_BASE       0x02000000u
#endif
#ifndef ARKRTOS_QEMU_APP_SIZE
#define ARKRTOS_QEMU_APP_SIZE       (2u * 1024u * 1024u)
#endif
/* App 能直接写的 UART 别名地址（含页内偏移）。
 * PS=12 的页映射保留页内偏移，所以 0x02200000 页里的 0x1E0 就对应
 * PA 0x1FE001E0 —— App 用的就是这个完整地址，不是页基址。 */
#ifndef ARKRTOS_QEMU_APP_UART
#define ARKRTOS_QEMU_APP_UART       0x022001E0u
#endif
/* T148：LS7A RTC 的寄存器地址（QEMU loongarch virt：rtc@100d0100，
 * compatible "loongson,ls7a-rtc"）。和 UART 一样是 QEMU virt 的固定 MMIO
 * 设备；换板只改这个默认值（或由板级头覆盖）。 */
#ifndef ARKRTOS_QEMU_RTC_BASE
#define ARKRTOS_QEMU_RTC_BASE       0x100D0100u
#endif

/* App 窗口的**虚拟**地址。历史上 APP_BASE 同时当两件事：窗口 VA 和
 * space 0 的物理帧基址。页级窗口（PAGING_PAGES=1）之后帧一律由帧池给出，
 * 两者本来就已经分开 —— 这里把 VA 抽出来单独命名，好让窗口能落到 32 位
 * 以上（真实发行版 LA64 静态二进制按 0x120000000 链接），物理帧仍然留在
 * DRAM 低端。板级不给就退回 APP_BASE ⇒ 默认档编译结果与行为逐字节不变。 */
#ifndef ARKRTOS_ELF_WINDOW_BASE
#define ARKRTOS_ELF_WINDOW_BASE     ARKRTOS_QEMU_APP_BASE
#endif
#define LA_WIN_VA                   ((unsigned long)ARKRTOS_ELF_WINDOW_BASE)

#if ((ARKRTOS_ELF_WINDOW_BASE) != (ARKRTOS_QEMU_APP_BASE)) && (ARKRTOS_USE_PAGING_PAGES != 1)
#error "wide ELF window VA requires ARKRTOS_USE_PAGING_PAGES=1"
#endif

/* 页级窗口（U-3 第二阶）的几何。一条 PS=12 的条目管**相邻两页**
 * （TLBELO0 = vaddr、TLBELO1 = vaddr + 4 KB），所以 2 MB 窗口 = 512 页 =
 * 256 条条目，正好铺满 STLB 的一个路（256 组）：
 *     组号 = (VA >> 13) & 0xFF，窗口基址 0x02000000 的组号是 0
 *     ⇒ 条目号 = way * 256 + i
 * 窗口占 way 0；两条 4 KB 的 UART 页在打开这一档时改走 way 7 / 6，避免与
 * 窗口第一条（同组 0）抢同一路 —— tlbfill 的路号是随机的，撞上一次就
 * 顶掉窗口的映射，症状是 App 第一次取指就 refill。 */
#define LA_PG_WIN_PAGES      ((uint32)(ARKRTOS_QEMU_APP_SIZE / 0x1000u))
#define LA_PG_WIN_ENTRIES    ((uint32)(LA_PG_WIN_PAGES / 2u))
#define LA_PG_WIN_WAY        0u
/* 一条 STLB way 的 256 组恰好铺 256 个 8 KB 对 = 2 MB：
 * 窗口比 2 MB 大就要多占 way（见 LA_PG_PAIR_INDEX）。
 * way 6/7 留给两条 UART 页，所以窗口最大 6 条 way = 12 MB。 */
#define LA_PG_WIN_WAYS_N     (((ARKRTOS_QEMU_APP_SIZE) + 0x1FFFFFu) / 0x200000u)
#define LA_PG_WIN_WAYS       ((uint32)LA_PG_WIN_WAYS_N)
#define LA_PG_KUART_WAY      7u
#define LA_PG_AUART_WAY      6u
#if ((ARKRTOS_QEMU_APP_SIZE % 0x200000u) != 0u)
#error "窗口 VA 大小必须是 2 MB 的整数倍（一条 STLB way 恰好 2 MB）"
#endif
/* 按需档 + 关 ASID 档不走「固定路块」：窗口条目在缺页/重填里用 tlbfill
 * 按 VA 选组、随机选路，驻留对不超过帧池能给的 2048 对 = STLB 全部
 * 2048 条，所以窗口大小不受 6 条 way 的固定上限约束。其它档保留原上限。 */
#if (LA_PG_WIN_WAYS_N > 6u) && \
    !((ARKRTOS_USE_PAGING_DEMAND == 1) && (ARKRTOS_USE_PAGING_ASID == 0))
#error "窗口最多占 6 条 STLB way（way 6/7 留给两条 UART 页）"
#endif

/* 页级窗口的组合合法性：它只能长在「分页 + 帧池」之上，缺一个就直接
 * 编不过 —— 那种档跑起来的表现是「窗口一半映射、一半 refill」，最难查。 */
#if (ARKRTOS_USE_PAGING_PAGES == 1)
#if (ARKRTOS_USE_PAGING != 1)
#error "ARKRTOS_USE_PAGING_PAGES=1 requires ARKRTOS_USE_PAGING=1"
#endif
#if (ARKRTOS_USE_PAGING_FRAMES != 1)
#error "ARKRTOS_USE_PAGING_PAGES=1 requires ARKRTOS_USE_PAGING_FRAMES=1"
#endif
#endif

/* 按需缺页得长在页级窗口上（它改的是「什么时候装那 256 条条目」），
 * 而且它要在 refill 里跑，所以还得有特权级那一档。 */
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
#if (ARKRTOS_USE_PAGING_PAGES != 1)
#error "ARKRTOS_USE_PAGING_DEMAND=1 requires ARKRTOS_USE_PAGING_PAGES=1"
#endif
#if (ARKRTOS_USE_PRIV != 1)
#error "ARKRTOS_USE_PAGING_DEMAND=1 requires ARKRTOS_USE_PRIV=1"
#endif
#endif

/* 页替换长在按需缺页上：只有按需档才有「某一对还没驻留」这个状态可换。
 * 关档时下面整段（账本、交换区、中继缓冲）一个字节都不编进镜像。 */
#if (ARKRTOS_USE_PAGING_SWAP == 1)
#if (ARKRTOS_USE_PAGING_DEMAND != 1)
#error "ARKRTOS_USE_PAGING_SWAP=1 requires ARKRTOS_USE_PAGING_DEMAND=1"
#endif
#if (ARKRTOS_USE_PAGING_FRAMES != 1)
#error "ARKRTOS_USE_PAGING_SWAP=1 requires ARKRTOS_USE_PAGING_FRAMES=1"
#endif
/* 交换槽数：一个槽就是一整对 8 KB。8 个槽 = 64 KB .bss，够「少留几对常驻、
 * 多留几对在盘上」这种实验，又不至于把 QEMU 的镜像撑大。（这里说的「盘上」
 * 就是这个静态区，理由见 arkrtos_features.h 的开关说明。） */
#ifndef ARKRTOS_PAGING_SWAP_SLOTS
#define ARKRTOS_PAGING_SWAP_SLOTS   8u
#endif
#if (ARKRTOS_PAGING_SWAP_SLOTS == 0u) || (ARKRTOS_PAGING_SWAP_SLOTS > 64u)
#error "ARKRTOS_PAGING_SWAP_SLOTS must be 1..64 (one slot holds one 8 KB pair)"
#endif
#endif

/* App 帧合法窗：App 任务的 trap 帧落在 App 页里（PLV3 页，内核可读写）。 */
#define LA_FRAME_IN_APP(sp) \
    ((((unsigned long)(sp)) >= LA_WIN_VA) && \
     (((unsigned long)(sp)) < (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))

#if (ARKRTOS_USE_PRIV == 1)

/* TLBELO 位域（64 位形式）：V/WE/PLV/CCA/G + PPN[12+] + NR/NX/RPLV。
 * PPN 只保留 bit12 以上：QEMU 会把条目里位于 [12, PS-1] 的软件位清掉，
 * 留着只是自找「地址对不上」。 */
#define LA_PTE_V            (1UL << 0)
#define LA_PTE_WE           (1UL << 1)
#define LA_PTE_PLV(n)       ((unsigned long)(n) << 2)
#define LA_PTE_CCA(n)       ((unsigned long)(n) << 4)
#define LA_PTE_G            (1UL << 6)
#define LA_PTE_PPN(pa)      ((unsigned long)(pa) & ~0xFFFUL)

/* 内核 RAM：恒等映射、可缓存（CCA=1）、全局、PLV0 */
#define LA_PTE_KERNEL(pa)   (LA_PTE_V | LA_PTE_WE | LA_PTE_CCA(1u) | LA_PTE_G | \
                             LA_PTE_PLV(0u) | LA_PTE_PPN(pa))
/* MMIO：强序不缓存（CCA=0） */
#define LA_PTE_MMIO(pa)     (LA_PTE_V | LA_PTE_WE | LA_PTE_CCA(0u) | LA_PTE_G | \
                             LA_PTE_PLV(0u) | LA_PTE_PPN(pa))
/* App 普通页：PLV3 ⇒ PLV0..3 都可访问 */
#define LA_PTE_APP(pa)      (LA_PTE_V | LA_PTE_WE | LA_PTE_CCA(1u) | \
                             LA_PTE_PLV(3u) | LA_PTE_PPN(pa))
/* App 的只读页（COW 用）：PLV3 可读写之外的一切不变，只去掉 WE。
 * 写它走通用异常，不是重填 —— 条目 V=1、查找命中、只是 WE=0。码有两种：
 * V=0 是 PIS(2)，V=1 而 WE=0 是 PME(4)，COW 条目正是后者（实测 QEMU 的
 * LA64 报 4）。两种都认：内核 PLV0 经窗口写共享页时落的是同一条。 */
#define LA_PTE_APP_RO(pa)   (LA_PTE_V | LA_PTE_CCA(1u) | \
                             LA_PTE_PLV(3u) | LA_PTE_PPN(pa))
/* App 的 MMIO 别名：同样 PLV3，但不缓存 */
#define LA_PTE_APP_MMIO(pa) (LA_PTE_V | LA_PTE_WE | LA_PTE_CCA(0u) | \
                             LA_PTE_PLV(3u) | LA_PTE_PPN(pa))

/* 表索引：STLB 是 8 路 × 256 组（组号 = (VA >> 13) & 0xFF，路号自己挑），
 * MTLB 是 2048 起的 64 条绝对条目。 */
#define LA_STLB_WAYS        8u
#define LA_MTLB_INDEX       2048u

#if ((ARKRTOS_USE_SMP == 1) && (ARKRTOS_USE_PRIV == 1))
/* ============================================================
 * 静态映射快照（R2：次核开分页）
 * @brief la_mmu_init() 铺的每一条**静态**条目在这里留一份副本
 * @details 次核不能重跑 la_mmu_init()：那一趟会从帧池给 space 0 拿 2 MB、
 *          铺 256 条窗口条目（那是引导核的 App 地址空间，不是次核该继承的
 *          状态；跨核共享 VA 是 R3 的事）。所以这里的口径是「重放已有条目」，
 *          不是「重建映射」—— 次核拿到的必须是引导核真写下去的那几条，
 *          包括 tlbwr 写死的绝对索引。
 *
 *          记录范围由 s_pg_snap_on 门控，只在 la_mmu_init() 铺静态条目的
 *          那一小段打开：之后运行期写的条目（动态 alias、换 App 窗口）
 *          是本核运行期状态，不进快照。
 *
 *          上限 24 条。T123 时用量 7 条；T134 把 RAM 扩到 24 MiB、帧池扩
 *          到 8192 帧（32 MiB）后，默认档用量 10 条：内核 PS=22 四条、
 *          内核 UART、App UART 别名、帧池 PS=22 四条；再开 NET_VIRTIO 还
 *          多 5 条 PCIe 静态映射（ECAM 1 + MMIO 4 页），最坏 15 条。原上限
 *          8 在 T134 后溢出（2026-12-30 全量门禁 smp-sym 红：`[smp] pg cpu1
 *          rc=-2`），提到 16 覆盖当前全部板级配置。T137 帧池扩到 16384 帧
 *          （64 MiB，PS=22 八条）后：默认档 4 + 2 + 8 = 14 条，再开
 *          NET_VIRTIO 加 5 条 PCIe = 19 条 —— 16 不再够，提到 24 条。
 *          溢出**不静默丢条目**：
 *          置 s_pg_snap_overflow，
 *          次核启动时据此返回 -2 而不是带着缺条目的映射开 PG。
 * ============================================================ */
#define LA_PG_SNAP_MAX      24u

typedef struct
{
    unsigned long va;
    unsigned long lo0;
    unsigned long lo1;
    uint32        ps;
    uint32        index;
} la_pg_snap_t;

static la_pg_snap_t s_pg_snap[LA_PG_SNAP_MAX];
static uint32       s_pg_snap_n;
static uint32       s_pg_snap_on;
static uint32       s_pg_snap_overflow;

static void la_pg_snap_add(unsigned long va, uint32 ps, uint32 index,
                           unsigned long lo0, unsigned long lo1)
{
    if(s_pg_snap_on == 0u)
    {
        return;
    }
    if(s_pg_snap_n >= (uint32)LA_PG_SNAP_MAX)
    {
        s_pg_snap_overflow = 1u;
        return;
    }
    s_pg_snap[s_pg_snap_n].va    = va;
    s_pg_snap[s_pg_snap_n].ps    = ps;
    s_pg_snap[s_pg_snap_n].index = index;
    s_pg_snap[s_pg_snap_n].lo0   = lo0;
    s_pg_snap[s_pg_snap_n].lo1   = lo1;
    s_pg_snap_n++;
}
#endif
#define LA_STLB_INDEX(va, way) \
    ((((uint32)(way)) % LA_STLB_WAYS) * 256u + \
     ((((unsigned long)(va)) >> 13) & 0xFFu))

#define LA_STR_(x)          #x
#define LA_STR(x)           LA_STR_(x)

/* CSR 读写。`csrwr` 的 CSR 号必须是汇编期立即数，这里用「先展开再字符串化」
 * 绕开：LA_CSRW(LA_CSR_TLBIDX, v) → csrwr %0, 0x10。 */
#define LA_CSRW(n, v)       do { unsigned long _la_cv = (unsigned long)(v); \
                                 __asm__ volatile("csrwr %0, " LA_STR(n) \
                                                  : "+r"(_la_cv) : : "memory"); \
                            } while(0)
#define LA_CSRR(n, out)     do { unsigned long _la_cv; \
                                 __asm__ volatile("csrrd %0, " LA_STR(n) \
                                                  : "=r"(_la_cv) : : "memory"); \
                                 (out) = _la_cv; \
                            } while(0)

/**
* @brief 填一条 TLB 条目
* @param vaddr 虚拟地址基址（必须按 2^(ps+1) 对齐）
* @param ps    页大小指数（12 = 4 KB，22 = 4 MB）
* @param lo0   偶页 TLBELO（映射 vaddr）
* @param lo1   奇页 TLBELO（映射 vaddr + 2^ps）
* @details 走 `tlbfill` 而不是自己算索引：QEMU 的 tlbfill 按 PS 自动选表 ——
*          PS == STLBPS(12) 进 STLB（8 路 × 256 组），PS != 12 进 MTLB
*          （绝对索引 2048..2111）。而**查找**时 STLB 的每一路都按
*          stlb_ps(12) 去比 VPPN，所以大页条目一旦被塞进 STLB 就永远匹配
*          不上（症状是「地址明明有映射却一直报重填」）。tlbfill 替你
*          选了正确的表，这是用它而不是手工写索引的唯一理由。
*/
static void la_tlb_fill(unsigned long vaddr, uint32 ps, uint32 index,
                        unsigned long lo0, unsigned long lo1)
{
    /* TLBIDX = INDEX[23:0] | PS[29:24] | NE[31]（NE=0 ⇒ 写 INDEX 指定的条目） */
    LA_CSRW(LA_CSR_TLBIDX, ((unsigned long)ps << 24) | (unsigned long)(index & 0xFFFFFFu));
    LA_CSRW(LA_CSR_TLBEHI, vaddr & ~0x1FFFUL);
    LA_CSRW(LA_CSR_TLBELO0, lo0);
    LA_CSRW(LA_CSR_TLBELO1, lo1);

    if(ps == 12u)
    {
        /* 4 KB 页进 STLB：它的组号由 VA 决定、路号随机挑 8 路之一。
         * 本移植的两条 4 KB 条目（内核 UART / App 的 UART 别名）分在不同的
         * 组里，所以随机路号不会互相覆盖，tlbfill 是够用的。 */
        __asm__ volatile("tlbfill" ::: "memory");
    }
    else
    {
        /* 大页进 MTLB：**必须用 tlbwr**。QEMU 9.2.3 的 helper_tlbfill 在
         * PS != STLBPS 时执行 `index = get_random_tlb(LOONGARCH_STLB,
         * LOONGARCH_TLB_MAX - 1)` —— 随机挑一条 MTLB 条目**覆盖掉**。
         * 只写三四条时撞上的概率约 5%，症状是「启动时读得到 App 页、
         * 跑一会儿就报 KERNEL refill」这种飘忽的失败（实测踩到过一次）。
         * tlbwr 认 TLBIDX.INDEX，是确定的。 */
        __asm__ volatile("tlbwr" ::: "memory");
    }

#if ((ARKRTOS_USE_SMP == 1) && (ARKRTOS_USE_PRIV == 1))
    la_pg_snap_add(vaddr, ps, index, lo0, lo1);
#endif
}

/**
* @brief 确定性写一条 TLB 条目（不经过 tlbfill 的随机选路）
* @param vaddr 虚拟地址基址
* @param ps    页大小指数
* @param index 绝对条目号（STLB 用 way*256+组，MTLB 用 2048 起）
* @details `tlbfill` 在 PS == STLBPS 时会替调用方随机挑一路，好处是不用
*          知道 STLB 的索引布局，坏处是运行期反复调用会**随机顶掉同组里
*          已有的条目**（内核 UART 与动态页恰好同组时就踩到过：登记完一条
*          动态映射，紧接着控制台第一次打印就 KERNEL refill）。
*          运行期登记不能用那种「碰运气」的写法，所以这里直接 `tlbwr`，
*          索引由调用方算好。
*
*          4 KB 页刻意写进 **MTLB**（2048 起的绝对条目）而不是 STLB：
*          MTLB 是确定索引、查找时按条目自己的 PS 比 VPPN，不会和内核那几条
*          静态 4 KB 条目抢同一组的 8 路，也不需要知道 STLB 的 way 布局。
*          代价是 MTLB 只有 64 条，所以动态表的上限由它决定（见 LA_PG_DYN_PAIRS）。
*/
static void la_tlb_write(unsigned long vaddr, uint32 ps, uint32 index,
                         unsigned long lo0, unsigned long lo1)
{
    LA_CSRW(LA_CSR_TLBIDX, ((unsigned long)ps << 24) | (unsigned long)(index & 0xFFFFFFu));
    LA_CSRW(LA_CSR_TLBEHI, vaddr & ~0x1FFFUL);
    LA_CSRW(LA_CSR_TLBELO0, lo0);
    LA_CSRW(LA_CSR_TLBELO1, lo1);
    __asm__ volatile("tlbwr" ::: "memory");

#if ((ARKRTOS_USE_SMP == 1) && (ARKRTOS_USE_PRIV == 1))
    la_pg_snap_add(vaddr, ps, index, lo0, lo1);
#endif
}

/* 唯一的调用方 la_pg_win_entry_ok() 在 PAGING_DEMAND=1 档被整段裁掉
 * （按需分页不需要窗口自证），这里跟着它一起裁，否则告警门禁会报
 * 「定义但未使用」。 */
#if ((ARKRTOS_USE_PAGING == 1) && (ARKRTOS_USE_PAGING_PAGES == 1) && \
     (ARKRTOS_USE_PAGING_DEMAND != 1))
/**
* @brief 按**绝对条目号**读回一条 TLB 条目（自证用）
* @param index 绝对条目号，编码与 la_tlb_write() 相同（STLB: way*256+组、
*              MTLB: 2048 起）
* @param ehi   TLBELHI.VPPN（写入时给的那个 VA 基址）
* @param lo0   偶页 TLBELO
* @param lo1   奇页 TLBELO
* @return 1 = 条目有效（TLBIDX.NE == 0）；0 = 条目无效
* @details **为什么不用 tlbsrch**：本载体的 QEMU 9.x 上 `tlbsrch` 不可靠 ——
*          MTLB 条目按 VA 查找一律报未命中（`tlbrd` 也读成 invalid：见
*          [T] idx=2048/2059 全 0x800008xx），STLB 条目同样会报 miss，而
*          同一条窗口条目用**按索引**的 `tlbrd` 读得出来、内容逐位正确。
*          拿 tlbsrch 当映射自证会得到稳定的假阴性（activate 曾因此恒
*          返回 -2、install_space_window 恒 -5）。这里改成「按索引读回刚
*          写下去的那一条」，验证的正是 install 做的事：条目在、内容与
*          期望逐位相同。真机上两种读法都成立，所以这条改动不是降级。
*/
static uint32 la_tlb_read_at(uint32 index, unsigned long *ehi,
                             unsigned long *lo0, unsigned long *lo1)
{
    unsigned long q = ((unsigned long)12u << 24) | (unsigned long)(index & 0xFFFFu);
    unsigned long t = 0ul;

    __asm__ volatile("csrwr %0, 0x10" : "+r"(q));
    __asm__ volatile("tlbrd" ::: "memory");
    LA_CSRR(LA_CSR_TLBIDX, t);
    if(((uint32)t & 0x80000000u) != 0u)
    {
        return 0u;
    }
    if(ehi != 0)
    {
        LA_CSRR(LA_CSR_TLBEHI, q);
        *ehi = q;
    }
    if(lo0 != 0)
    {
        LA_CSRR(LA_CSR_TLBELO0, q);
        *lo0 = q;
    }
    if(lo1 != 0)
    {
        LA_CSRR(LA_CSR_TLBELO1, q);
        *lo1 = q;
    }
    return 1u;
}
#endif

#if (ARKRTOS_USE_PAGING_ASID == 1)
/**
* @brief 读 CSR.ASID（10 位，本 port 只用到 1..ARKRTOS_PAGING_APPS_MAX）
*/
static unsigned long la_asid_get(void)
{
    unsigned long v = 0UL;

    LA_CSRR(LA_CSR_ASID, v);
    return v & 0x3FFUL;
}

/**
* @brief 换 CSR.ASID，返回换之前的值
* @param asid 目标 ASID（只取低 10 位）
* @details `csrwr` 把旧值写回同一个寄存器，所以一次指令就够 —— 切换路径上
*          每一次多余的 CSR 访问都是白花钱。
*/
static unsigned long la_asid_swap(unsigned long asid)
{
    unsigned long v = (unsigned long)(asid & 0x3FFUL);

    __asm__ volatile("csrwr %0, " LA_STR(LA_CSR_ASID) : "+r"(v) : : "memory");
    return v & 0x3FFUL;
}
#endif

#if (ARKRTOS_USE_PAGING_DEMAND == 1)
/**
* @brief 在 TLB 重填上下文里装一条 4 KB 对（只能在 refill 入口里用）
* @param vaddr 页对基址（8 KB 对齐）
* @param lo0   偶页 TLBELO、lo1 奇页 TLBELO
* @details **为什么不能在这里用 la_tlb_write()**：重填异常里 TLBRERA.ISTLBR=1，
*          此刻 `tlbwr` 与 `tlbfill` 取的都不是 TLBEHI/TLBELO0/TLBELO1，而是
*          TLBR* 那一组镜像 CSR。实测（QEMU 9.2.3）：重填处理里写 TLBEHI 再
*          `tlbwr`，条目按硬件填的 TLBREHI（= 出错地址的 VPPN）落进去、
*          TLBELO 取 TLBRELO0/1 的旧值 ⇒ V=0，于是**下一次访问变成
*          TLBRET_INVALID 走 eentry 的 PIS**（不是重填，因为 tlbfill 只对
*          "查不到"置 ISTLBR），直接撞上「PLV0 致命异常」停机。
*          正确形态就是硬件重填处理惯用的那一套：写 TLBREHI/TLBRELO0/
*          TLBRELO1 再 `tlbfill`。TLBREHI 的 PS 字段在 [5:0]，VPPN 从 bit13
*          起 ⇒ 页基址直接或上 12 就是完整值。
*          索引由 tlbfill 按 VA 自己算（PS==STLBPS 时进 STLB，way 0..7 由
*          硬件随机挑）：窗口里每个 8 KB 对占一个 STLB 组、一组 8 路只用 1
*          路，所以随便落哪一路都不会与别的对撞。
*/
static void la_tlb_fill_refill(unsigned long vaddr, unsigned long lo0, unsigned long lo1)
{
    LA_CSRW(LA_CSR_TLBREHI, (vaddr & ~0x1FFFUL) | 12UL);
    LA_CSRW(LA_CSR_TLBRELO0, lo0);
    LA_CSRW(LA_CSR_TLBRELO1, lo1);
    __asm__ volatile("tlbfill" ::: "memory");
}
#endif

/**
* @brief 建立静态映射并打开分页
* @details 必须在开中断之前调用（节拍一进来就要过 TLB），也必须在
*          所有任务注册之后调用不需要 —— 帧内容与映射方式无关，
*          帧所在的地址在 DA 模式下写和分页模式下写是同一块内存。
*/
#if ((ARKRTOS_USE_PAGING_PAGES == 1) && (ARKRTOS_USE_PRIV == 1) && \
     (ARKRTOS_USE_PAGING == 1))
/* 定义在下面的分页后端一节（要用帧池与 la_tlb_write），这里先声明：
 * la_mmu_init() 打开分页之前必须把窗口铺好，否则第一条 App 取指就 refill。 */
static void la_pg_boot_map(void);
#endif

/**
* @brief 铺本核的静态映射条目（不含「打开 PG」这一步）
* @details R2 把 la_mmu_init() 拆成「铺条目」与「开 PG」两半，因为次核需要
*          前者的一种**不同来源**：它不重跑这一趟，而是重放引导核留下的
*          静态条目快照（见 arkrtos_port_paging_enable_secondary）。拆开
*          之后「开 PG」那一刻做什么也就只有一处实现。
* @note 本函数只由引导核调用一次（开中断之前）。次核**不**调它。
*/
static void la_mmu_fill_static(void)
{
    /* ASID 全 0：内核与 App 共用一份映射，切换任务不换页 */
    LA_CSRW(LA_CSR_ASID, 0UL);

    /* STLB 的页大小必须显式写成 4 KB（0xC）。这条不写就有一个只在
     * QEMU 上才现形的坑：STLBPS 实测复位值是 0，而 helper_tlbfill()
     * 是拿 `pagesize == STLBPS` 来判断「写 STLB 还是写 MTLB」的——
     * 我们按 4 KB 填 UART 页时 pagesize=12 与 stlb_ps=0 不等，QEMU 就
     * 当成大页去随机覆盖一条 MTLB 条目（get_random_tlb(2048, 2111)），
     * 于是内核那两条 PS=22 的大页会被陆续打掉，表现为「启动能跑，
     * 跑一会儿 KERNEL refill (plv0) -> fatal」，且 badv/era 每次不同。
     * 真实硬件上 STLBPS 复位即为 0xC，所以这是「QEMU 上必须写、
     * 硬件上写了也无害」的一条。 */
    LA_CSRW(LA_CSR_STLBPS, 12UL);

    /* 复位后 TLB 本来是空的，但「空」不写下来就只能靠记忆：显式清一次 */
    __asm__ volatile("invtlb 0, $zero, $zero" ::: "memory");

    /* 内核低端恒等映射。两条 PS=22 覆盖 0~16 MB（RAM 8 MB 档够用）：
     *   0x00000000 → 覆盖 0x000000~0x7FFFFF（镜像 0x200000~、静态区 0x302000~）
     *   0x00800000 → 覆盖 0x800000~0xFFFFFF（主栈顶 0xC00000 在这里）
     * RAM 16 MB 档（T123）内核段到 0x01400000，再补第三条 PS=22 覆盖
     * 0x01000000~0x017FFFFF（MTLB +15 空闲）。
     * RAM 24 MB 档（T134，MMU 平台资源放开）内核段到 0x01C00000，再补
     * 第四条 PS=22 覆盖 0x01800000~0x01FFFFFF（MTLB +16 空闲）。 */
    /* 大页必须落在 MTLB（绝对索引 2048 起，共 64 条）：STLB 的条目没有自己
     * 的 PS 字段，查找一律按 STLBPS(12) 比，塞进去的大页永远匹配不上。
     * 4 KB 页落 STLB，组号由 tlbfill 按 VA 自己算，index 参数对它们无效。 */
    la_tlb_fill(0x00000000u, 22u, LA_MTLB_INDEX + 0u,
                LA_PTE_KERNEL(0x00000000u), LA_PTE_KERNEL(0x00400000u));
    la_tlb_fill(0x00800000u, 22u, LA_MTLB_INDEX + 1u,
                LA_PTE_KERNEL(0x00800000u), LA_PTE_KERNEL(0x00C00000u));
#if ((CHIP_RAM_BASE + CHIP_RAM_SIZE) > 0x01000000u)
    /* T123：RAM 扩到 16 MB 后内核段越过 16 MB 边界，补第三条。
     * 条件编译：RAM 仍为 8 MB 的档位（或其它 LA 板）不多铺这一条。 */
    la_tlb_fill(0x01000000u, 22u, LA_MTLB_INDEX + 15u,
                LA_PTE_KERNEL(0x01000000u), LA_PTE_KERNEL(0x01400000u));
#endif
#if ((CHIP_RAM_BASE + CHIP_RAM_SIZE) > 0x01800000u)
    /* T134：MMU 平台资源放开，RAM 扩到 24 MB 后内核段越过 24 MB 边界
     * （__ram_end = 0x01C00000），补第四条。0x01800000 是 8 MB 对齐
     * （PS=22 大页要求 2^(22+1) = 8 MB 对齐），MTLB +16 空闲。 */
    la_tlb_fill(0x01800000u, 22u, LA_MTLB_INDEX + 16u,
                LA_PTE_KERNEL(0x01800000u), LA_PTE_KERNEL(0x01C00000u));
#endif

    /* 内核 UART（PLV0、RW）：控制台 */
#if ((ARKRTOS_USE_PAGING_PAGES == 1) && (ARKRTOS_USE_PAGING_DEMAND == 1))
    /* 按需档：窗口条目是在重填入口里用 tlbfill 装的，way 由硬件在那一个
     * 组里**随机挑**（QEMU: get_random_tlb(0,7)），所以「给 UART 指定
     * way 7 让开」这条在按需档不成立 —— 实测 pmap u2 跑到一半控制台那一
     * 页被窗口第 0 对（同在第 0 组）随机顶掉，badv=0x1fe001e5 停机。
     * 窗口永远是 PS=12 ⇒ 永远落 STLB（0..2047），把两条 MMIO 页放进
     * MTLB 就再也不可能与窗口撞。MTLB 槽位分工写死在这里：
     *   +0/+1 内核两条 PS=22 大页、+2 App 整块（非页级档）、
     *   +3..+10 动态 alias（LA_MTLB_DYN_FIRST，8 对）、
     *   +11/+14/+17/+18/+19/+25/+26/+27 页帧池 PS=22（每条 8 MB，
     *   按容量启用；+25..+27 是 T137 补齐 40~64 MB 的三条）、
     *   +12/+13 就是这两条 MMIO 页、
     *   +15 第三条内核 PS=22 大页（RAM 16 MB 档，T123）、
     *   +16 第四条内核 PS=22 大页（RAM 24 MB 档，T134）、
     *   +20 PCIe ECAM、+21..+24 PCIe MMIO 四页 —— +12/+13 必须
     *   避开 +3..+10，否则 pmap test 一登记动态映射就把控制台页顶掉
     *   （实测：badv=0x1fe001e5，同一形态第二次踩到）。 */
    la_tlb_write(ARKRTOS_QEMU_UART_BASE & ~0xFFFu, 12u,
                 LA_MTLB_INDEX + 12u,
                 LA_PTE_MMIO(ARKRTOS_QEMU_UART_BASE & ~0xFFFu),
                 LA_PTE_MMIO((ARKRTOS_QEMU_UART_BASE & ~0xFFFu) + 0x1000u));
#elif (ARKRTOS_USE_PAGING_PAGES == 1)
    /* 页级窗口占了 way 0 的整套组，UART 页必须让开：显式写 way 7。 */
    la_tlb_write(ARKRTOS_QEMU_UART_BASE & ~0xFFFu, 12u,
                 LA_STLB_INDEX(ARKRTOS_QEMU_UART_BASE, LA_PG_KUART_WAY),
                 LA_PTE_MMIO(ARKRTOS_QEMU_UART_BASE & ~0xFFFu),
                 LA_PTE_MMIO((ARKRTOS_QEMU_UART_BASE & ~0xFFFu) + 0x1000u));
#else
    la_tlb_fill(ARKRTOS_QEMU_UART_BASE & ~0xFFFu, 12u,
                LA_STLB_INDEX(ARKRTOS_QEMU_UART_BASE, 0u),
                LA_PTE_MMIO(ARKRTOS_QEMU_UART_BASE & ~0xFFFu),
                LA_PTE_MMIO((ARKRTOS_QEMU_UART_BASE & ~0xFFFu) + 0x1000u));
#endif

    /* T148：LS7A RTC 的 4 KB MMIO 页（PLV0、RW）。和 UART 同一个理由：
     * 设备页要在静态映射里铺好，墙钟（RTC）第一次被读时就能直接取寄存器。
     * 槽位用 MTLB +28：+0..+27 已由内核大页、动态 alias、UART、帧池与
     * PCIe 用掉（满帧池档到 +27），+28..+63 空闲。 */
    la_tlb_write(ARKRTOS_QEMU_RTC_BASE & ~0xFFFu, 12u,
                 LA_MTLB_INDEX + 28u,
                 LA_PTE_MMIO(ARKRTOS_QEMU_RTC_BASE & ~0xFFFu),
                 LA_PTE_MMIO((ARKRTOS_QEMU_RTC_BASE & ~0xFFFu) + 0x1000u));

    /* App 页（PLV3、RWX）：App 的代码、数据、栈全在这 2 MB 里。
     * **必须用 tlbwr 写固定索引**：这是唯一一条会在运行期被换掉的条目
     * （每 App 地址空间切换，见 arkrtos_port_paging_activate），索引必须
     * 已知。走 tlbfill 会被随机塞进某条 MTLB 槽，切换时往 2050 写一条新的，
     * 而旧条目仍留在别的槽里 —— 查找命中旧的那条，切换静默失效（实测：
     * space 1 写入的数据在 space 0 里被读到）。 */
#if (ARKRTOS_USE_PAGING_PAGES == 1)
    /* 页级窗口：从帧池给 space 0 拿一整块 2 MB，再铺 256 条 4 KB 条目。
     * 这 256 条**不进静态快照**：它们超过 LA_PG_SNAP_MAX，而且那是引导核
     * 的 App 地址空间，不是次核该继承的映射。所以铺它们的那一小段把快照
     * 关掉，铺完再打开（后面的 App UART 别名要进快照）。 */
#if ((ARKRTOS_USE_SMP == 1) && (ARKRTOS_USE_PRIV == 1))
    s_pg_snap_on = 0u;
#endif
    la_pg_boot_map();
#if ((ARKRTOS_USE_SMP == 1) && (ARKRTOS_USE_PRIV == 1))
    s_pg_snap_on = 1u;
#endif
#else
    la_tlb_write(ARKRTOS_QEMU_APP_BASE, 20u, LA_MTLB_INDEX + 2u,
                 LA_PTE_APP(ARKRTOS_QEMU_APP_BASE),
                 LA_PTE_APP(ARKRTOS_QEMU_APP_BASE + 0x100000u));
#endif

    /* App 的 UART 别名（PLV3、RW）：同一台 16550，换个 VA。
     * 内核那页是 PLV0，App 碰不到，所以必须单独给一页 —— 这一页同时也是
     * 正对照：App 在自己的页里读写是允许的，被拒的只有内核页与未映射地址。
     * **它必须与内核 UART 落在不同的 STLB 组**：组号是 (VA >> 13) & 0xFF，
     * 内核 UART 在组 0x00，所以这里取 0x02202000（组 0x01）。同组时两条
     * 4 KB 条目会在同一组的 8 路里抢位置，而 tlbfill 的路号是随机的 ⇒
     * 控制台那一页会被顶掉。传进去的 index 对 4 KB 页无效（tlbfill 自己
     * 按 VA 选组），保留它只为让调用点与别的条目读起来对称。 */
#if ((ARKRTOS_USE_PAGING_PAGES == 1) && (ARKRTOS_USE_PAGING_DEMAND == 1))
    /* 同上：按需档的窗口 way 是随机的，App UART 别名也在组 1，干脆也放
     * MTLB +13（与上面 +12 一起避开动态映射的 +3..+10）。
     * （这一页同时是「App 能读自己的页」的正对照，不能丢。） */
    la_tlb_write(ARKRTOS_QEMU_APP_UART & ~0xFFFu, 12u,
                 LA_MTLB_INDEX + 13u,
                 LA_PTE_APP_MMIO(ARKRTOS_QEMU_UART_BASE & ~0xFFFu),
                 LA_PTE_APP_MMIO((ARKRTOS_QEMU_UART_BASE & ~0xFFFu) + 0x1000u));
#elif (ARKRTOS_USE_PAGING_PAGES == 1)
    la_tlb_write(ARKRTOS_QEMU_APP_UART & ~0xFFFu, 12u,
                 LA_STLB_INDEX(ARKRTOS_QEMU_APP_UART, LA_PG_AUART_WAY),
                 LA_PTE_APP_MMIO(ARKRTOS_QEMU_UART_BASE & ~0xFFFu),
                 LA_PTE_APP_MMIO((ARKRTOS_QEMU_UART_BASE & ~0xFFFu) + 0x1000u));
#else
    la_tlb_fill(ARKRTOS_QEMU_APP_UART & ~0xFFFu, 12u,
                LA_STLB_INDEX(ARKRTOS_QEMU_APP_UART, 1u),
                LA_PTE_APP_MMIO(ARKRTOS_QEMU_UART_BASE & ~0xFFFu),
                LA_PTE_APP_MMIO((ARKRTOS_QEMU_UART_BASE & ~0xFFFu) + 0x1000u));
#endif

#if (ARKRTOS_USE_NET_VIRTIO == 1)
    /* PCIe 两段常驻映射（virtio-net）：ECAM 与 MMIO。
     *
     * 为什么必须在开 PG 之前铺好，而不是交给动态 alias：
     * 动态 alias 是给"临时借一块物理页看一眼"的调用方用的（8 对 4 KB
     * 槽位，可登记可撤销）；设备 MMIO 则从驱动 probe 到关机一直在被读写，
     * 是**常驻**映射。早期版本让驱动逐页 alias 了 BAR4 的 16 KB，实测
     * 运行到第二帧 ARP 重发时那条 MTLB 条目已经不在（badv=0x40003004
     * -> KERNEL refill (plv0) fatal）：动态槽位被别的调用方回收，
     * alias 撤掉一对 8 KB 就把它顺手带走了。设备窗口没有"撤"这个语义，
     * 所以它不能住在会被回收的地方。
     *
     * 槽位：+3..+10 是动态 alias，+11 是帧池，+12/+13 在按需档是两条
     * MMIO 页。PCIe 从 +20 起，与既有分工不冲突（MTLB 共 64 条）。
     *
     * ECAM 用 PS=20 覆盖 bus 0 的 1 MB（(bus<<20)|(dev<<15)|(fn<<12)，
     * 32 设备 x 32 KB）；只枚举 bus 0 就只需要这 1 MB，不是 128 MB。
     * MMIO 按 BAR4 实测的 16 KB 逐页 4 KB 铺。两个基址都来自板级
     * （ARKRTOS_QEMU_PCI_*），与驱动写进 BAR 的地址是同一个来源。 */
#if ((ARKRTOS_QEMU_PCI_MMIO_SIZE == 0) || ((ARKRTOS_QEMU_PCI_MMIO_SIZE % 0x1000u) != 0u))
#error "ARKRTOS_QEMU_PCI_MMIO_SIZE must be a positive multiple of 4 KB"
#endif
#if (ARKRTOS_QEMU_PCI_MMIO_SIZE > (8u * 0x1000u))
#error "static PCIe MMIO window is limited to 8 pages (MTLB slots +21..+28)"
#endif
#if ((ARKRTOS_QEMU_PCI_ECAM_BASE & 0x1FFFFFu) != 0u)
#error "ARKRTOS_QEMU_PCI_ECAM_BASE must be 2 MB aligned (PS=20 entry)"
#endif

    la_tlb_write(ARKRTOS_QEMU_PCI_ECAM_BASE, 20u, LA_MTLB_INDEX + 20u,
                 LA_PTE_MMIO(ARKRTOS_QEMU_PCI_ECAM_BASE),
                 LA_PTE_MMIO(ARKRTOS_QEMU_PCI_ECAM_BASE + 0x100000u));

    {
        uint32 pci_off;

        for(pci_off = 0u; pci_off < ARKRTOS_QEMU_PCI_MMIO_SIZE; pci_off += 0x1000u)
        {
            la_tlb_write(ARKRTOS_QEMU_PCI_MMIO_BASE + pci_off, 12u,
                         LA_MTLB_INDEX + 21u + (pci_off >> 12),
                         LA_PTE_MMIO(ARKRTOS_QEMU_PCI_MMIO_BASE + pci_off),
                         LA_PTE_MMIO(ARKRTOS_QEMU_PCI_MMIO_BASE + pci_off + 0x1000u));
        }
    }
#endif

#if (ARKRTOS_USE_PAGING_FRAMES == 1)
    /* 4 KB 页帧池（U-3）：PS=22 恒等映射，让内核在分页模式下按物理
     * 地址直接读写帧本身。没有这一条，帧池就是一块在 PLV0 下也触不到的
     * 黑洞 —— 分配出去的帧只能用、不能被自检写图案再读回。
     * 第一条落在 MTLB 的 2059（= LA_MTLB_INDEX + 11），避开动态映射那 8 个
     * 槽位（2051..2058）。基址 8 MB 对齐、容量与映射条数按下面的容量
     * 门槛逐条补；越界（帧数 > 16384）由帧池一节的编译期 #error 拦。 */
    la_tlb_fill(ARKRTOS_QEMU_FRAME_BASE, 22u, LA_MTLB_INDEX + 11u,
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE),
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x400000u));
#if ((ARKRTOS_QEMU_FRAME_COUNT) > 2048u)
    /* 超过 8 MB 的帧池用第二条 PS=22 接着写（MTLB +14，
     * +3..+10 动态 alias、+12/+13 UART 避开）。 */
    la_tlb_fill(ARKRTOS_QEMU_FRAME_BASE + 0x800000u, 22u, LA_MTLB_INDEX + 14u,
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x800000u),
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0xC00000u));
#endif
#if ((ARKRTOS_QEMU_FRAME_COUNT) > 4096u)
    /* T134：MMU 平台资源放开，池子扩到 32 MB（8192 帧）后补第三、四条
     * PS=22（MTLB +17/+18，+15/+16 内核大页、+20/+21 PCIe 起点避开）。 */
    la_tlb_fill(ARKRTOS_QEMU_FRAME_BASE + 0x1000000u, 22u, LA_MTLB_INDEX + 17u,
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x1000000u),
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x1400000u));
    la_tlb_fill(ARKRTOS_QEMU_FRAME_BASE + 0x1800000u, 22u, LA_MTLB_INDEX + 18u,
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x1800000u),
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x1C00000u));
#endif
#if ((ARKRTOS_QEMU_FRAME_COUNT) > 8192u)
    /* T137（S3）：Boot Q 的 jq（动态链接、1.57 MB JSON 输入）单进程堆 + 库
     * 就超过 32 MB（8192 帧），池子扩到 64 MB（16384 帧）后补第五条
     * PS=22（MTLB +19，+20/+21 起是 PCIe ECAM/MMIO）。 */
    la_tlb_fill(ARKRTOS_QEMU_FRAME_BASE + 0x2000000u, 22u, LA_MTLB_INDEX + 19u,
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x2000000u),
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x2400000u));
#endif
#if ((ARKRTOS_QEMU_FRAME_COUNT) > 10240u)
    /* T137（S3 补全）：池子 64 MB 的后 24 MB（帧 10240..16383）同样要有
     * 恒等映射 —— 只补第五条时只覆盖到 40 MB，分配器一旦发到 40 MB 以上，
     * 访问就 tlb refill 致死。+25/+26/+27 接在 PCIe（+20 ECAM、
     * +21..+24 MMIO 四页）之后，MTLB 64 条里还有 +28..+63 空闲。 */
    la_tlb_fill(ARKRTOS_QEMU_FRAME_BASE + 0x2800000u, 22u, LA_MTLB_INDEX + 25u,
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x2800000u),
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x2C00000u));
#endif
#if ((ARKRTOS_QEMU_FRAME_COUNT) > 12288u)
    la_tlb_fill(ARKRTOS_QEMU_FRAME_BASE + 0x3000000u, 22u, LA_MTLB_INDEX + 26u,
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x3000000u),
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x3400000u));
#endif
#if ((ARKRTOS_QEMU_FRAME_COUNT) > 14336u)
    la_tlb_fill(ARKRTOS_QEMU_FRAME_BASE + 0x3800000u, 22u, LA_MTLB_INDEX + 27u,
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x3800000u),
                LA_PTE_KERNEL(ARKRTOS_QEMU_FRAME_BASE + 0x3C00000u));
#endif
#endif

}

/**
* @brief 打开本核的分页：先关 DA 再开 PG
* @details 两件事必须一起做：只开 PG 不关 DA，取指仍走直译；只关 DA 不开 PG，
*          下一条取指就没有地址翻译。开完之后 `ibar 0` 让流水线里的旧取指
*          全部作废。
* @note 次核走的是同一个函数（见 arkrtos_port_paging_enable_secondary）：
*       「怎么开 PG」只有一处实现，免得两边口径分叉。
*/
static void la_mmu_enable_paging(void)
{
    unsigned long crmd;

    LA_CSRR(LA_CSR_CRMD, crmd);
    crmd &= ~(unsigned long)LA_CRMD_DA;
    crmd |= (unsigned long)LA_CRMD_PG;
    LA_CSRW(LA_CSR_CRMD, crmd);

    __asm__ volatile("ibar 0" ::: "memory");
}

static void la_mmu_init(void)
{
#if ((ARKRTOS_USE_SMP == 1) && (ARKRTOS_USE_PRIV == 1))
    /* R2：从这一刻起记录静态条目（次核靠这份快照重放）。 */
    s_pg_snap_n        = 0u;
    s_pg_snap_overflow = 0u;
    s_pg_snap_on       = 1u;
#endif

    la_mmu_fill_static();

#if ((ARKRTOS_USE_SMP == 1) && (ARKRTOS_USE_PRIV == 1))
    /* 开 PG 之后运行期还会写条目（动态 alias、换 App 窗口），那是本核的
     * 运行期状态，不是「静态映射」，不进快照。 */
    s_pg_snap_on = 0u;
#endif

    /* 未映射地址的入口。硬件从这里进来时 CRMD.DA=1、PG=0、PLV=0、IE=0。 */
    LA_CSRW(LA_CSR_TLBRENTRY, (unsigned long)&tlb_refill_entry);

    la_mmu_enable_paging();
}

#if ((ARKRTOS_USE_SMP == 1) && (ARKRTOS_USE_PRIV == 1) && (ARKRTOS_USE_PAGING == 1))
/**
* @brief 判断读回的条目是否把 va 恒等映射（自证用）
* @param va  查询用的虚拟地址
* @param ppn arkrtos_port_paging_lookup() 读回的 PPN
* @param ps  同一个 lookup 读回的页指数
* @return 1 = 是恒等映射；0 = 不是（或页指数不可信）
* @details 两条容易读错的口径：
*          1) **PPN 是页基址**，不是 va —— 拿 `va & ~0xFFF` 去比在 PS=22 的
*             大页上必然假失败（首轮实测就是这么错的，on=0 rc=-3）；
*          2) lookup() 只读 **TLBELO0（偶页）**。一条条目管一对页：偶页映射
*             [base, base+2^ps)、奇页映射 [base+2^ps, base+2^(ps+1))。所以
*             va 落在奇页时要给 PPN 加上一个页大小再比 —— 内核 .bss 有
*             4.9 MB，跨过了 4 MB 边界，正好落在奇页里（实测第二错）。
*/
static uint32 la_pg_identity_ok(unsigned long va, uint32 ppn, uint32 ps)
{
    unsigned long mask;

    if(ps > 30u)
    {
        return 0u;
    }
    mask = ~((1UL << ps) - 1UL);
    if(((unsigned long)ppn + (va & (1UL << ps))) == (va & mask))
    {
        return 1u;
    }
    return 0u;
}

/**
* @brief 让**当前核**（次核）打开分页：按静态快照重放条目，再置 CRMD.PG
* @return 0  = 已打开，且读回一条恒等映射自证通过
*         -1 = 没有可重放的条目（引导核还没铺 / 快照没开）
*         -2 = 快照溢出（条目数超过 LA_PG_SNAP_MAX），不许带着缺条目的映射开 PG
*         -3 = PG 已置位，但读回的翻译不是恒等映射（「开了但映射不对」）
* @details 顺序是有讲究的：
*          1) 先写本核的 ASID / STLBPS 并清 TLB —— 这两条是**每核 CSR**，
*             引导核写的那份在这里不存在（QEMU 上 STLBPS 复位值是 0，不写
*             就有一个只在 QEMU 上现形的坑，见 la_mmu_init 的注释）；
*          2) 重放条目用 la_tlb_write（tlbwr + 确定的绝对索引），不用
*             tlbfill：后者的路号是随机的，次核不该靠运气和引导核撞同一组；
*          3) 换掉 TLBRENTRY —— 次核必须用自己的静态故障栈，两核同时重填
*             时共用一份帧会互相踩掉对方保存的 GPR；
*          4) 打开 PG；
*          5) **读回自证**：拿一个必然恒等映射的内核地址做 tlbsrch，
*             对不上就返回 -3。这一步不能省 —— 「CRMD.PG 打开了但翻译到了
*             别处」与「没打开」在串口上长得一样，只有读回能把它们分开。
* @note 调用者必须在**中断还没打开**的时候调（写 CSR 与重放条目之间不能被
*       节拍打断），本 port 的次核入口满足这一点。
*/
int32 arkrtos_port_paging_enable_secondary(void)
{
    uint32 i;

    if(s_pg_snap_overflow != 0u)
    {
        return -2;
    }
    if(s_pg_snap_n == 0u)
    {
        return -1;
    }

    LA_CSRW(LA_CSR_ASID, 0UL);
    LA_CSRW(LA_CSR_STLBPS, 12UL);
    __asm__ volatile("invtlb 0, $zero, $zero" ::: "memory");

    for(i = 0u; i < s_pg_snap_n; i++)
    {
        la_tlb_write(s_pg_snap[i].va, s_pg_snap[i].ps, s_pg_snap[i].index,
                     s_pg_snap[i].lo0, s_pg_snap[i].lo1);
    }

    LA_CSRW(LA_CSR_TLBRENTRY, (unsigned long)&tlb_refill_entry_secondary);

    la_mmu_enable_paging();

    {
        unsigned long va = (unsigned long)&s_pg_snap_n;
        uint32 index = 0u;
        uint32 ppn = 0u;
        uint32 ps = 0u;

        if(arkrtos_port_paging_lookup(va, &index, &ppn, &ps) == 0u)
        {
            return -3;
        }
        if(la_pg_identity_ok(va, ppn, ps) == 0u)
        {
            return -3;
        }
    }

    return 0;
}
#endif

/**
* @brief 定一帧的恢复特权级：**意图**（该不该是用户任务）与**地址**取交集
* @param f         即将被 ertn 恢复的帧
* @param want_user 1 = 调度器说这是用户任务；0 = 内核任务
* @details 只改 PRMD.PPLV（低 2 位），PIE/PWE 原样保留：ertn 按
*          PRMD.PPLV 写 CRMD.PLV、按 PRMD.PIE 写 CRMD.IE，所以「回到
*          PLV3 且开中断」= PPLV=3 + PIE=1 = 0x7。
*
*          为什么不能只看 want_user：一个用户任务**卡在系统调用里**被换下时，
*          它的帧是从内核态存下来的（ERA 落在内核镜像里），这时写 PLV3 会让
*          它以内核身份在 PLV3 上继续取指 —— 下一条指令就是取指越权（PPI），
*          而 PPI 不写 ERA、恢复回来又落在同一条指令上，实测表现是整机停住、
*          串口一个字都不再出（2026-11-23 R3，QEMU -d int 抓到
*          pc=0x0024E540 task_shva_chk+0x170 反复 PPI）。
*          判据用**帧自己的返回地址**：ERA 落在 App 窗口 VA 里才是「回用户
*          代码」，写 PLV3；否则一律回内核，写 PLV0。App 窗口 VA 在页级窗口
*          与静态 PS=20 窗口两档里是同一个区间，所以这里只看地址区间
*          （LA_FRAME_IN_APP），不经过 TLB。
* @note 这条不变式对**所有**恢复路径成立：本核 trap 出口、切换路径、
*       次核 prepare，谁写 PRMD 都必须过这里。 */
static void la_frame_priv_auto(la_frame_word *f, uint32 want_user)
{
    uint32 is_priv = 1u;

    if((want_user != 0u) && (LA_FRAME_IN_APP(f[LA_FR_ERA]) != 0))
    {
        is_priv = 0u;
    }

    f[LA_FR_PRMD] = (f[LA_FR_PRMD] & ~3UL) | ((is_priv != 0u) ? 0UL : 3UL);
}

/**
* @brief 把「下一个任务的特权级」写进要恢复的帧
* @param frame 即将被 ertn 恢复的帧
* @details s_next_pplv 由 arkrtos_port_set_thread_priv() 按**任务属性**写入，
*          这里再与帧的 ERA 取交集（见 la_frame_priv_auto）：用户任务卡在
*          系统调用里被换下时，帧的 ERA 在内核镜像里，必须回落 PLV0。
*/
static void la_frame_apply_priv(la_frame_word *frame)
{
    /* s_next_pplv 是 PRMD 值：0 = PLV0（内核），3 = PLV3（用户）。
     * want_user 的语义是「该不该是用户态」，所以是 != 0 而不是 == 0——
     * 这里写反过一次：用户任务全被以 PLV0 恢复，隔离形同虚设，
     * 只有 mprotect 档（要看 PLV 决定杀任务还是停机）才把它暴露出来。 */
    la_frame_priv_auto(frame, (s_next_pplv != 0u) ? 1u : 0u);
}

/* 关掉时退化为空操作：默认档的代码与行为一个字节都不变。 */
#define LA_PRIV_APPLY(f)    la_frame_apply_priv(f)

/**
* @brief 把一个特权级直接写进「任意一份」帧（R3：次核切换用）
* @param frame  指向栈帧的起始（la_frame_word 数组）
* @param is_priv 1 = 恢复成 PLV0，0 = 恢复成 PLV3
* @details 与 la_frame_apply_priv 的差别只有一条：那个读写的是 port 自己
*          记着的 s_next_pplv（只有引导核的切换路径会更新它），次核切换
*          路径不能借用那份全局状态 —— 它要写的是「本次交出去的这一帧」。
*          只改 PRMD 低 2 位，PIE/PWE 原样保留。
* @note 帧地址可能落在 App 窗口里：调用方必须保证此刻装着的窗口就是
*       这一帧所属空间（次核的调用点在装完窗口之后，见
*       arkrtos_smp_sched_prepare）。
*/
void arkrtos_port_frame_apply_priv(void *frame, uint32 is_priv)
{
    la_frame_word *f = (la_frame_word *)frame;

    if(f == 0)
    {
        return;
    }
    f[LA_FR_PRMD] = (f[LA_FR_PRMD] & ~3UL) | ((is_priv != 0u) ? 0UL : 3UL);
}

/**
* @brief 按「帧自己的返回地址」决定恢复特权级，并写进这一帧（R3）
* @param frame     即将被 ertn 恢复的帧
* @param want_user 1 = 这个任务「应该」跑在用户态；0 = 内核任务
* @details 为什么不能只看 want_user：用户任务卡在系统调用里被换下时，它
*          的帧是从**内核态**存下来的（ERA 落在内核镜像里，PRMD.PPLV=0），
*          把 PPLV 硬写成 3 会让它以内核身份回到 PLV3 上取指 —— 恢复序列
*          第一条 ld.d 就 PPI，异常又 ertn 回同一条指令，实测表现是整机
*          在那一刻停住、串口一个字都不再出来（QEMU -d int 抓到的 ERA
*          0x002203C4 = arkrtos_task_wait_internal+0xa4）。
*          判据换成地址：ERA 落在 App 窗口 VA 里才是「回用户代码」，写
*          PLV3；否则一律回内核，写 PLV0。这条对两种窗口都成立 ——
*          页级窗口与静态 PS=20 窗口的 App VA 的是同一个区间，所以这里
*          用纯区间判断（LA_FRAME_IN_APP），不经过 TLB 语义。
* @note 调用方仍须先把这一帧所属的空间铺进本核的窗口（帧本身可能就在
*       窗口页里）。 */
void arkrtos_port_frame_apply_priv_auto(void *frame, uint32 want_user)
{
    if(frame == 0)
    {
        return;
    }

    la_frame_priv_auto((la_frame_word *)frame, want_user);
}

#else  /* ARKRTOS_USE_PRIV == 0 */

#define LA_PRIV_APPLY(f)    do { (void)(f); } while(0)

#endif /* ARKRTOS_USE_PRIV == 1 */

/* ============================================================
 * 分页隔离后端（ARKRTOS_USE_PAGING=1）
 * @brief 给 arkrtos_paging.c 提供四个 port 接口。
 * @details 本 port 的映射是**静态**的：la_mmu_init() 在开中断之前把
 *          内核低端（RAM 8 MB 档 16 MB、16 MB 档 20 MB）、内核 UART、
 *          App 窗口（PLV3）、App UART 别名填进 TLB，此后不再变动。任务切换只换 PLV（帧里的
 *          PRMD.PPLV），不换页表、不改 ASID。所以这里的 check() 是
 *          **审计**：查一段跨度是否落在那几条条目里、权限够不够。
 *          它不能撤销任何东西 —— 撤销需要动态地址空间，登记为欠账。
 * ============================================================ */
#if (ARKRTOS_USE_PAGING == 1)

/* 跨度表：与 la_mmu_init() 里的 la_tlb_fill() 调用一一对应。
 * mem 是允许的属性位掩码（位号 = arkrtos_mpu_mem_t 枚举值）。 */
#define LA_PG_BIT(m)            (1u << (uint32)(m))

typedef struct {
    unsigned long base;
    uint32 size;
    uint32 mem;                 /* allowed arkrtos_mpu_mem_t kinds */
} la_pg_span_t;

static const la_pg_span_t s_pg_spans[] = {
    /* 内核恒等映射 0x00000000~内核段末（CHIP_RAM_BASE + CHIP_RAM_SIZE；
     * RAM 8 MB 档为 16 MB，RAM 16 MB 档（T123）为 20 MB）：
     * PLV0、可读写、可执行 */
    { 0x00000000u, (CHIP_RAM_BASE + CHIP_RAM_SIZE),
      LA_PG_BIT(ARKRTOS_MPU_MEM_ROM) | LA_PG_BIT(ARKRTOS_MPU_MEM_RAM) },

    /* App 窗口 VA + 2 MB：PLV3、RWX，App 的代码/数据/栈都在里面。
     * 基址是**虚拟**地址（可被 -D 挪到 32 位以上），物理帧由帧池另给。 */
    { LA_WIN_VA, ARKRTOS_QEMU_APP_SIZE,
      LA_PG_BIT(ARKRTOS_MPU_MEM_ROM) | LA_PG_BIT(ARKRTOS_MPU_MEM_RAM) |
      LA_PG_BIT(ARKRTOS_MPU_MEM_RAMX) },

    /* 内核 UART（PLV0、不缓存）：只有内核任务用得到它 */
    { (ARKRTOS_QEMU_UART_BASE & ~0xFFFu), 0x1000u,
      LA_PG_BIT(ARKRTOS_MPU_MEM_PERIPH_RO) | LA_PG_BIT(ARKRTOS_MPU_MEM_PERIPH_RW) },

    /* App 的 UART 别名（PLV3、不缓存）：App 唯一的 MMIO 页 */
    { (ARKRTOS_QEMU_APP_UART & ~0xFFFu), 0x1000u,
      LA_PG_BIT(ARKRTOS_MPU_MEM_PERIPH_RO) | LA_PG_BIT(ARKRTOS_MPU_MEM_PERIPH_RW) },

#if (ARKRTOS_USE_NET_VIRTIO == 1)
    /* PCIe：ECAM（bus 0 的 1 MB 配置窗口）与 MMIO（BAR4 的 16 KB）。
     * 两条都是 PLV0 的设备内存：App 看不到 PCI 配置空间，也不该直接
     * 摸设备的 DMA 环。写进跨度表的目的是让动态 alias 拒绝落在这两段上
     * （la_pg_static_hit），免得同一块物理页在两条路子上被登记两次。 */
    { ARKRTOS_QEMU_PCI_ECAM_BASE, 1024u * 1024u,
      LA_PG_BIT(ARKRTOS_MPU_MEM_PERIPH_RO) | LA_PG_BIT(ARKRTOS_MPU_MEM_PERIPH_RW) },

    { ARKRTOS_QEMU_PCI_MMIO_BASE, ARKRTOS_QEMU_PCI_MMIO_SIZE,
      LA_PG_BIT(ARKRTOS_MPU_MEM_PERIPH_RO) | LA_PG_BIT(ARKRTOS_MPU_MEM_PERIPH_RW) },
#endif
};

#define LA_PG_SPAN_COUNT        (sizeof(s_pg_spans) / sizeof(s_pg_spans[0]))

/* 板级给了几个 App 地址空间。缺省 1 = 只有 space 0（PA 0x02000000），
 * 也就是这条机制出现之前的行为；多个空间要板级显式给数。 */
#ifndef ARKRTOS_PAGING_APPS_MAX
#define ARKRTOS_PAGING_APPS_MAX     1u
#endif

#if ((ARKRTOS_USE_SMP == 1) && (ARKRTOS_USE_PRIV == 1))
/* R5（对称调度）：**每核**「当前装进 App 窗口的空间号」。
 * @details TLB 是每核硬件：两颗核可以同时在窗口里跑不同的地址空间。
 *          BKL 只保证同一时刻一个核在内核里，它无法让一个核的视图替另一个
 *          核说话 —— 次核切任务时按自己那本账装窗口，主核的 activate 也
 *          只改自己这一格。用一个数组 + 下面这条宏，既保住所有既有读写的
 *          写法（读出来就是本核的值），也让单核档的变量与语义逐字不变。
 *          读 CSR.TID 不需要 TLB、不受 CRMD.DA 影响（见 arkrtos_port_cpu_id）。 */
static uint32 s_pg_cpu_space[ARKRTOS_CPU_NUM];
#define s_pg_app_space  (s_pg_cpu_space[arkrtos_port_cpu_id()])
#else
static uint32 s_pg_app_space;       /* 当前装进 App 窗口的空间号 */
#endif

/* ------------------------------------------------------------
 * ASID（U-7）：空间标签，切换只剩一次 CSR 写
 * @details 关档时 ASID 恒 0：切空间必须把窗口那 256 条条目整段失效再重铺，
 *          因为所有空间的条目在 TLB 里长得一模一样（同一个 VA、同一个
 *          ASID），留着就一定是别人的帧。
 *          开档时空间 s 对应 ASID s+1（0 留给内核自己的默认视图 = space 0），
 *          每个空间独占一路 STLB（way = s % 8）：
 *            - 条目按 ASID 区分 ⇒ 别的空间那 256 条**留着也无害**，
 *              它们只是「不匹配」；
 *            - 切换就是一次 `csrwr CSR.ASID`，不再 512 次 invtlb +
 *              256 次 tlbwr（关档每切一次都要付这一笔）。
 *          三处配套，缺一条就不成立：
 *            1. 内核自有映射（恒等映射、两条 UART 页、动态 MMIO 别名）
 *               必须是全局条目（TLBELO.G=1），否则换个 ASID 就看不见；
 *            2. 铺条目之前必须先切到该空间的 ASID —— 条目记的是写的那一刻
 *               的 CSR.ASID，不是空间的号码；
 *            3. `invtlb 3` 是**按 VA** 失效、不看 ASID ⇒ 它会连带清掉别的
 *               空间同 VA 的条目，所以撤映射之后要把当前空间补铺回来。
 * ------------------------------------------------------------ */
#if (ARKRTOS_USE_PAGING_ASID == 1)
#if (ARKRTOS_USE_PAGING_PAGES != 1)
#error "ARKRTOS_USE_PAGING_ASID=1 requires ARKRTOS_USE_PAGING_PAGES=1"
#endif
#if (ARKRTOS_USE_PRIV != 1)
#error "ARKRTOS_USE_PAGING_ASID=1 requires ARKRTOS_USE_PRIV=1"
#endif
/* ASID 档下**每个空间占一段连续的 STLB way**，路数就是窗口要的路数
 * （LA_PG_WIN_WAYS，2 MB 一条）。条目号 = way*256 + 组号，与 ASID 无关 ——
 * 两个空间共用一条 way 时后写的会把先写的顶掉，所以路必须切开。
 * way 6/7 留给两条 UART 页（全局条目），窗口只能用 0..5：
 *   APPS_MAX * LA_PG_WIN_WAYS <= 6
 * 窗口 4 MB = 2 条 way、APPS_MAX=3 时正好用满 0..5；T132 起 qemu_loongarch64
 * 板 APPS_MAX=4 只在 ASID 档（默认关）关闭时成立。 */
#if ((ARKRTOS_PAGING_APPS_MAX * LA_PG_WIN_WAYS_N) > (LA_PG_KUART_WAY - 1u))
#error "ASID per-space way block: ARKRTOS_PAGING_APPS_MAX * window ways must be <= 6 (way 6/7 are the UART pages)"
#endif
#define LA_PG_WIN_WAY_OF(space)   (((uint32)(space) * (uint32)LA_PG_WIN_WAYS) % LA_STLB_WAYS)
#define LA_PG_ASID_OF(space)      ((unsigned long)(space) + 1UL)
#define LA_PG_DYN_G               (LA_PTE_G)
#else
#define LA_PG_WIN_WAY_OF(space)   LA_PG_WIN_WAY
#define LA_PG_ASID_OF(space)      0UL
#define LA_PG_DYN_G               (0UL)
#endif

/* 窗口第 i 对的 STLB 路号与条目索引。
 * 一条 way 只能放 256 对： i >> 8 就是跨窗口内的第几条 way。
 * ASID 档把整段 way 切给一个空间（见 LA_PG_WIN_WAY_OF），所以窗口可以是
 * 多条 way（4 MB = 2 条），只要「空间数 × 路数」放得下 0..5。 */
#define LA_PG_PAIR_WAY(space, idx) \
    ((uint32)(LA_PG_WIN_WAY_OF(space)) + ((uint32)(idx) >> 8))
#define LA_PG_PAIR_INDEX(space, va, idx) \
    LA_STLB_INDEX((va), LA_PG_PAIR_WAY((space), (idx)))

#if (ARKRTOS_USE_PAGING_PAGES == 1)
/* 页级窗口下每个空间的帧基址：0 = 还没从帧池分配（池基址至少 0x04000000，
 * 所以 0 不会与任何合法帧冲突）。空间一旦拿到帧就不还 —— 空间回收仍欠，
 * 与第一阶作为取舍登记在案的「没有使用方」变成「有使用方、但只借不还」。 */
static uint32 s_pg_space_base[ARKRTOS_PAGING_APPS_MAX];
#endif

#if (ARKRTOS_USE_PAGING_DEMAND == 1)
/* 按需档的账本：每个空间 256 个 8 KB 对（一条 PS=12 条目管相邻两页），
 * 0 = 这一对还没被摸过、没有帧。s_pg_space_base 在这档恒为 0 —— 空间不再
 * 有一个「整块 2 MB 的基址」，物理页是按对零散拿的。 */
static uint32 s_pg_pair_pa[ARKRTOS_PAGING_APPS_MAX][LA_PG_WIN_ENTRIES];
static uint32 s_pg_demand_faults;   /* 装过条目的次数（诊断用） */

#if (ARKRTOS_USE_PAGING_MPROTECT == 1)
/* mprotect 台账（U-22）：每一对 8 KB 里两个 4 KB 页各一位，bit0 = 低半页、
 * bit1 = 高半页，1 = 只读。按 4 KB 记而不是按对记：条目本来就是两条 4 KB
 * 各一个 WE 位，按对记会把「保护 4 KB」谎报成「保护 8 KB」。
 * 这一位与 COW 的引用计数是两回事：COW 说「这一对共享、写要复制」，这一位
 * 说「这个空间的这一页被 mprotect 要成只读」。两条都为真时条目只读，写故障
 * 先到 mprotect 判据（见 la_pg_mprotect_hit），不会被 COW 静默接管。 */
static uint8  s_pg_page_ro[ARKRTOS_PAGING_APPS_MAX][LA_PG_WIN_ENTRIES];
static uint32 s_pg_mp_calls;
static uint32 s_pg_mp_faults;
#endif
#endif

/* ------------------------------------------------------------
 * 每 App 地址空间（U-1）：同一 VA，不同物理帧
 * @details 本 port 没有硬件页表遍历（QEMU 9.2.3 的 cpu->ptw = OFF），所以
 *          「每进程页表」在这里的落地形态是：**每个 App 一组条目，切换时
 *          用 tlbwr 把 App 窗口那一条换成该 App 的物理帧**。地址空间号就是
 *          帧号，帧从 ARKRTOS_QEMU_APP_BASE 起按 2 MB 步进：
 *
 *            space 0 -> PA 0x02000000（QEMU 把 .appprobe 装到这里，也是
 *                       ELF 装载器一直以来用的那一块，行为不变）
 *            space 1 -> PA 0x04000000
 *            ...
 *
 *          为什么帧不放在内核恒等映射（低 16 MB）里：App 的 2 MB 窗口
 *          本身就在 16 MB 以上，内核是通过**同一个 VA**（PLV0 可以访问
 *          PLV3 条目，LoongArch 的判据是 current PLV <= 条目的 PLV）读写
 *          App 内存的，因此帧只要落在 DRAM 里、由 App 窗口条目指过去就行。
 *          这也顺带把「一个 App 的物理页对另一个 App 不可达」变成结构性
 *          事实：别的 App 的帧没有任何 VA 映射到它。
 *
 *          切换只需要重写一条 MTLB 条目（PS=20，索引 LA_MTLB_INDEX+2），
 *          不需要 invtlb：同一条条目被 tlbwr 覆盖后旧翻译就不存在了。
 *          内核那几条 PS=22 恒等映射（两条或三条，取决于 RAM）与两条
 *          4 KB UART 条目一根手指都不碰。
 *
 *          帧数由板级 ARKRTOS_PAGING_APPS_MAX 决定，**默认 1**（只有 space 0，
 *          与改动前逐字节同义）。这个宏缺省时取 1，别的 LA 板不需要改。
 * ------------------------------------------------------------ */
/** 空间号 -> 物理帧基址（2 MB 对齐，满足 PS=20 条目要求） */
static uint32 la_pg_app_frame(uint32 space)
{
#if (ARKRTOS_USE_PAGING_PAGES == 1)
    /* 页级窗口：帧由帧池按空间整块给出，不再由「空间号 × 2 MB」推出来。 */
    return s_pg_space_base[space];
#else
    return ARKRTOS_QEMU_APP_BASE + (space * ARKRTOS_QEMU_APP_SIZE);
#endif
}

#if (ARKRTOS_USE_PRIV == 1)

/**
* @brief 让某个 VA 的翻译失效（含 QEMU 的地址翻译缓存）
* @details `invtlb` op=3：按 VA 清掉命中的 TLB 条目，并整表 flush 掉 QEMU
*          的 softmmu 缓存。（旧注释写「按 (ASID, VA)」是错的：pmap
*          asidinval 在 QEMU 上量出来的是「不看 ASID」，详见下面的 op 表。）
*          为什么必须显式做：QEMU 的 tlbwr 只清它覆盖到的地址范围，而它算
*          **奇页**地址的那句写错成 `addr & pagesize`（应为 `| pagesize`），
*          于是 PS=20 条目的上半 1 MB 永远留在 softmmu 缓存里 —— 重写条目
*          后经那半页读写仍是旧物理帧，症状正是「切换静默失效」。
*          顺序要紧：先 invtlb 再写新条目（invtlb 会按旧条目的 PS 匹配）。
*
*          U-7b 实测（QEMU 9.2.3，pmap invop 逐 op 取证，别再试一遍）：
 *   op 0 / 1 / 2 / 6 ：一次调用把**整张表**打掉（含内核恒等映射），
 *                      紧接着取指就 KERNEL refill fatal。op 6 不是
 *                      「按 (ASID, VA) 清一条」，别指望它。
 *   op 4 / 5          ：活下来，窗口条目一个都没掉 —— 在本载体上
 *                      等价于空操作。
 *   op 7              ：非法指令（estat ecode=0xd）。
 *   op 3              ：按 VA 失效，只清这个 VA，内核不受影响 ——
 *                      这条是本 port 唯一敢用的失效手段。
 * 于是「只清某个 ASID 的条目」在本载体上**做不到**：想只撤一个空间的
 * 窗口，只能先切到它的 ASID 再按 VA 撤（撤完把当前空间补铺回来），
 * 这就是 activate / space_release 现在走的那条路。 */
static void la_tlb_inval_page(unsigned long va)
{
    __asm__ volatile("invtlb 3, $zero, %0"
                     :: "r"((unsigned long)va) : "memory");
}

#if (ARKRTOS_USE_PAGING_MPROTECT == 1)
/** 这一对里某一页是否被 mprotect 记成只读（bit0 = 低半页 / bit1 = 高半页） */
static uint32 la_pg_page_ro(uint32 space, uint32 idx, uint32 high)
{
    uint32 bits = (uint32)s_pg_page_ro[space][idx];

    return (((bits & (high ? 2u : 1u)) != 0u) ? 1u : 0u);
}
#endif

#if (ARKRTOS_USE_PAGING_MPROTECT == 1)
/** badv 落在窗口内、且那一页被 mprotect 记成只读 ⇒ 1（这是 mprotect 违规写）
 *  @details 判据只看台账，不猜故障码：同一对里「低半页只读、高半页可写」
 *           是合法的（4 KB 粒度），所以必须按页判，不能按对判。 */
static uint32 la_pg_mprotect_hit(unsigned long badv)
{
    unsigned long off;
    uint32 idx;

    if((badv < LA_WIN_VA) ||
       (badv >= (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))
    {
        return 0u;
    }

    off = badv - LA_WIN_VA;
    idx = (uint32)(off / 0x2000u);
    if(idx >= LA_PG_WIN_ENTRIES)
    {
        return 0u;
    }

    return la_pg_page_ro(s_pg_app_space, idx,
                         (((off & 0x1000ul) != 0ul) ? 1u : 0u));
}
#endif /* ARKRTOS_USE_PAGING_MPROTECT == 1 */

#if (ARKRTOS_USE_PAGING_DEMAND == 1)
/** 按「可写意图 + mprotect 台账」算出这一对的两条条目
 *  @param writable 1 = 调用方希望这一对可写（COW 共享对会先被调用方挡成 0）
 *  @details 只有在 writable 为真时才看台账：COW 共享对本来就必须只读，
 *          那时 mprotect 记的是「自己加的一位」，撤掉它不该把共享对放开
 *          （放开就是绕过写时复制，两个进程从此各写各的帧）。
 */
static void la_pg_pair_pte(uint32 space, uint32 idx, uint32 pa, uint32 writable,
                           unsigned long *p_lo0, unsigned long *p_lo1)
{
    unsigned long lo0 = (writable != 0u) ? LA_PTE_APP(pa) : LA_PTE_APP_RO(pa);
    unsigned long lo1 = (writable != 0u) ? LA_PTE_APP(pa + 0x1000u) : LA_PTE_APP_RO(pa + 0x1000u);

#if (ARKRTOS_USE_PAGING_MPROTECT == 1)
    if(writable != 0u)
    {
        if(la_pg_page_ro(space, idx, 0u) != 0u)
        {
            lo0 = LA_PTE_APP_RO(pa);
        }
        if(la_pg_page_ro(space, idx, 1u) != 0u)
        {
            lo1 = LA_PTE_APP_RO(pa + 0x1000u);
        }
    }
#endif

    *p_lo0 = lo0;
    *p_lo1 = lo1;
}

/* 这一对安装函数在 COW 段之外、但整段受 DEMAND==1 保护：按需分页档
 * （DEMAND=1、COW=0）的 arkrtos_port_paging_discard() / 缺页重装都要用它，
 * 而页级窗口档（DEMAND=0）一条调用点都没有——原先它躺在 COW 段里，
 * DEMAND-only 档链接时直接 undefined reference；反过来不加 DEMAND 保护，
 * 页级档就会得到「定义了但没人用」的告警，把真正的手滑埋掉。
 * 依赖的 la_tlb_write / la_tlb_inval_page / LA_STLB_INDEX /
 * LA_PG_WIN_WAY_OF / la_asid_swap 全是无条件定义，这样圈不引入新的条件依赖。 */
/** 把某一对按「可写 / 只读」装进某个空间的窗口
 *  @details 先按 VA 撤旧条目再写新的：旧条目可能落在**别的路上**（按需
 *           缺页是用 tlbfill 由硬件随机选路的），留着就是一条权限相反的
 *           同名条目 —— 查找命中它的时候 COW 整条链就绕过去了。 */
static void la_pg_install_pair(uint32 space, uint32 idx, uint32 pa, uint32 writable)
{
    unsigned long va = LA_WIN_VA + (idx * 0x2000u);
    unsigned long lo0;
    unsigned long lo1;
#if (ARKRTOS_USE_PAGING_ASID == 1)
    unsigned long saved = la_asid_swap(LA_PG_ASID_OF(space));
#endif

    la_pg_pair_pte(space, idx, pa, writable, &lo0, &lo1);

    la_tlb_inval_page(va);
#if ((ARKRTOS_USE_PAGING_DEMAND == 1) && (ARKRTOS_USE_PAGING_ASID == 0))
    /* 按需 + 关 ASID：窗口有 256 MB（16384 对），固定路号会折回撞组；交给
     * tlbfill 按 VA 选组、随机选路。同组旧条目被顶掉后，下一次访问走
     * refill -> la_pg_demand_fault 把它重新装回来。 */
    la_tlb_fill(va, 12u, 0u, lo0, lo1);
#else
    la_tlb_write(va, 12u, LA_PG_PAIR_INDEX(space, va, idx), lo0, lo1);
#endif

#if (ARKRTOS_USE_PAGING_ASID == 1)
    (void)la_asid_swap(saved);
#endif
}

#endif /* ARKRTOS_USE_PAGING_DEMAND == 1 */

#if (ARKRTOS_USE_PAGING_COW == 1)
/* ------------------------------------------------------------
 * 写时复制（U-19b）：fork 只分享，第一次写才复制
 * @details 两个账本 + 一条故障路径：
 *            - s_pg_frame_ref[帧号]：这一帧有几个地址空间指着它。帧号从
 *              ARKRTOS_QEMU_FRAME_BASE 起按 4 KB 算，一张字节表就够
 *              （缺省 2048 帧 = 2 KB .bss）；
 *            - s_pg_pair_pa[space][idx]：truth，与按需档完全一致；
 *            - **共享与否不另存**：ref > 1 就是共享。多一个布尔位就多一处
 *              能和计数对不上的地方。
 *
 *          fork 时把父的每一对直接指给子（ref 1→2），并把父空间那 256 条
 *          条目里共享的那些降成只读（WE=0）——父此刻正站在窗口里执行
 *          clone，条目还是可写的，不降就是「父照写、子看不到」，fork 语义
 *          直接失效。第一次写命中只读条目 ⇒ Ecode=PIS（page-invalid-store）
 *          ⇒ la_pg_cow_fault() 复制那一对、把当前空间的条目换成可写、
 *          ertn 回到出错的那条指令。
 *
 *          为什么按**对**复制而不是按页：一条 PS=12 条目同时给出 lo0/lo1，
 *          WE 位整条共用 —— 这套映射表达不出「一页可写、一页只读」。
 *          粒度是 8 KB，语义仍然正确（多抄 4 KB，不多不少看见任何字节）。
 * ------------------------------------------------------------ */

#define LA_PG_COW_PAIR_WORDS     (2048u)   /* 8 KB / 4 */
#define LA_PG_COW_SLOT_NONE      (0xFFFFFFFFu)

static uint8  s_pg_frame_ref[ARKRTOS_QEMU_FRAME_COUNT];
static uint32 s_pg_cow_copies;      /* 复制过多少对（诊断） */
static uint32 s_pg_cow_faults;      /* 写故障命中多少次（诊断） */
/* 陈旧只读条目被装回可写的次数（ref<=1 却还是只读）：这类事件一次都不该
 * 停机，但也必须留读数 —— 它是「子空间回收」与「父进程共享页降只读」两条
 * 路径交叉处的唯一证据。 */
static uint32 s_pg_cow_reclaims;
static uint32 s_pg_cow_shared;      /* 当前 ref > 1 的对数（诊断） */
#if (ARKRTOS_USE_PAGING_SHM == 1)
/* MAP_SHARED 匿名共享页的「对」标记。ref > 1 只说明「有人在共享」，分不出
 * 「COW 复制出来的共享」与「本来就要共享」——前者第一次写要复制，后者两个
 * 进程必须看到彼此的字。所以共享对必须单独记一位，不能从 ref 推出来。
 * 标记按「空间 + 对号」记：fork 时整份继承，空间回收时清掉。 */
static uint8  s_pg_pair_shr[ARKRTOS_PAGING_APPS_MAX][LA_PG_WIN_ENTRIES];
#endif

/** 物理地址 -> 帧池槽号；不在池里回 LA_PG_COW_SLOT_NONE */
static uint32 la_pg_frame_slot(uint32 pa)
{
    if((pa < (uint32)ARKRTOS_QEMU_FRAME_BASE) ||
       (pa >= ((uint32)ARKRTOS_QEMU_FRAME_BASE +
               ((uint32)ARKRTOS_QEMU_FRAME_COUNT * 0x1000u))))
    {
        return LA_PG_COW_SLOT_NONE;
    }
    return (pa - (uint32)ARKRTOS_QEMU_FRAME_BASE) >> 12;
}

/* 线程（clone(CLONE_THREAD)）没有独立栈底：elf 装载只填 stack_top，
 * stack_size 保持 0。若因此把它判成「非栈对」，COW 兜底会给线程栈装只读
 * 页；而 eentry 把 trap 帧压在 App 自己的栈上，一次 PLV0 写只读页就是
 * PME，帧还没落地就嵌套异常，C 处理器根本没机会救（实测崩溃即此形态：
 * 线程 tid 的栈对 ref=2 / stack=0，被装成 LA_PTE_APP_RO，随后无限嵌套）。
 * 所以线程按「栈顶下方的提示窗口」判类。这是**分类提示**，不是栈底保证：
 * stack_guard、越界检查、栈溢出判定一律不得依赖它。 */
#define LA_PG_THREAD_STACK_HINT  (32u * 1024u)

/** 某一对（8 KB）是否落在**当前任务**的栈范围内
 *  @details 栈页在 COW 下必须私有。本内核的异常入口 eentry 第一件事就是
 *           sp -= 256、把通用寄存器写进 App 自己的栈（见 arkrtos_context.S），
 *           而内核在 PLV0 往只读页写是 PME —— 帧还没落地就嵌套异常，
 *           C 处理器根本没机会救（实测：FATAL ecode=4 era 落在 eentry 里）。
 *           所以 fork 时把栈页复制一份给子进程、父进程保持可写，两边都不
 *           留「共享只读」的时间窗；粒度仍是 8 KB 对，语义不变。
 *  @return 1 = 相交；0 = 不相交 / 当前任务没登记栈 / 下标越界
 */
static int32 la_pg_stack_pair(uint32 idx)
{
    extern arkrtos_task_t arkrtos_task_table[];
    unsigned long plo = LA_WIN_VA + ((unsigned long)idx * 0x2000u);
    unsigned long phi = plo + 0x2000u;
    unsigned long lo;
    unsigned long hi;
    int32 id = arkrtos_current_task_id;

    if((id <= 0) || (id > (int32)ARKRTOS_TASK_MAX_NUM) ||
       (idx >= LA_PG_WIN_ENTRIES))
    {
        return 0;
    }
    /* stack_top == 0 表示「这个任务没有 App 栈」（内核任务），与栈对无关。 */
    if(arkrtos_task_table[id - 1].stack_top == 0ul)
    {
        return 0;
    }
    hi = arkrtos_task_table[id - 1].stack_top;
    if(arkrtos_task_table[id - 1].stack_size != 0u)
    {
        lo = hi - (unsigned long)arkrtos_task_table[id - 1].stack_size;
    }
    else
    {
        /* 线程：只知道栈顶。按提示窗口判类，见 LA_PG_THREAD_STACK_HINT。 */
        lo = (hi > (unsigned long)LA_PG_THREAD_STACK_HINT)
             ? (hi - (unsigned long)LA_PG_THREAD_STACK_HINT) : 0ul;
    }
    if((hi <= plo) || (lo >= phi))
    {
        return 0;
    }
    return 1;
}

static uint32 la_pg_ref_get(uint32 pa)
{
    uint32 s = la_pg_frame_slot(pa);

    return (s == LA_PG_COW_SLOT_NONE) ? 0u : (uint32)s_pg_frame_ref[s];
}

static void la_pg_ref_set(uint32 pa, uint32 n)
{
    uint32 s = la_pg_frame_slot(pa);

    if(s != LA_PG_COW_SLOT_NONE)
    {
        s_pg_frame_ref[s] = (uint8)((n > 255u) ? 255u : n);
    }
}

/** 一对新帧归某个空间所有（分配之后调用一次） */
static void la_pg_pair_own(uint32 pa)
{
    la_pg_ref_set(pa, 1u);
}

/** 又多一个空间指向这一对（fork 共享） */
static void la_pg_pair_ref_up(uint32 pa)
{
    uint32 r = la_pg_ref_get(pa);

    la_pg_ref_set(pa, r + 1u);
    if(r == 1u)
    {
        s_pg_cow_shared++;
    }
}

/** 少一个空间指向这一对；回 1 = 还有别人指着（不许还帧），0 = 现在没人了 */
static uint32 la_pg_pair_ref_down(uint32 pa)
{
    uint32 r = la_pg_ref_get(pa);

    if(r <= 1u)
    {
        la_pg_ref_set(pa, 0u);
        return 0u;
    }
    la_pg_ref_set(pa, r - 1u);
    if((r - 1u) == 1u)
    {
        s_pg_cow_shared--;
    }
    return 1u;
}

#if (ARKRTOS_USE_PAGING_SHM == 1)
/** 某一对是否被标成 MAP_SHARED（越界/非法一律按「不是」处理） */
static int32 la_pg_pair_shr(uint32 space, uint32 idx)
{
    if((space >= (uint32)ARKRTOS_PAGING_APPS_MAX) ||
       (idx >= LA_PG_WIN_ENTRIES))
    {
        return 0;
    }
    return (s_pg_pair_shr[space][idx] != 0u) ? 1 : 0;
}

static void la_pg_pair_shr_set(uint32 space, uint32 idx, uint32 on)
{
    if((space >= (uint32)ARKRTOS_PAGING_APPS_MAX) ||
       (idx >= LA_PG_WIN_ENTRIES))
    {
        return;
    }
    s_pg_pair_shr[space][idx] = (uint8)((on != 0u) ? 1u : 0u);
}
#define la_pg_pair_shr_check(space, idx)   (0)
#else
#define la_pg_pair_shr(space, idx)         (0)
#define la_pg_pair_shr_set(space, idx, on) do { } while(0)
#define la_pg_pair_shr_check(space, idx)   (0)
#endif

/** 8 KB 复制：故障/克隆上下文里没有 libc，也不能睡眠 */
static void la_pg_copy_pair_words(uint32 *dst, const uint32 *src)
{
    uint32 i;

    for(i = 0u; i < LA_PG_COW_PAIR_WORDS; i++)
    {
        dst[i] = src[i];
    }
}

/**
* @brief 把某一对私有化（共享则复制一份，独占则什么都不做）
* @param space 目标空间、@param idx 对号
* @return 0 = 现在这一对归 space 独占（条目还没换）；-1 = 没有帧 / 池空
* @details 只改 PA 账本，不动 TLB：调用者按自己的上下文决定要不要装条目
*          （写故障要装、内核按 PA 写（write_space）不用装）。
*          **引用计数只在这里减** —— 其它任何地方少一个持有者都必须走
*          la_pg_pair_ref_down()，否则帧会被提前还回池子。
*/
static int32 la_pg_cow_break(uint32 space, uint32 idx)
{
    uint32 old = s_pg_pair_pa[space][idx];
    uint32 np  = 0u;
    uint32 r;

    if(old == 0u)
    {
        return -1;
    }
#if (ARKRTOS_USE_PAGING_SHM == 1)
    if(la_pg_pair_shr(space, idx) != 0)
    {
        return 0;                   /* MAP_SHARED：写就该写进共享帧 */
    }
#endif
    r = la_pg_ref_get(old);
    if(r <= 1u)
    {
        return 0;                       /* 独占：写自己的页，不需要复制 */
    }
    if(arkrtos_port_paging_frame_alloc(2u, &np) != 0)
    {
        return -1;                      /* 池空：如实失败，绝不半共享半可写 */
    }

    la_pg_copy_pair_words((uint32 *)(unsigned long)np,
                          (const uint32 *)(unsigned long)old);
    s_pg_pair_pa[space][idx] = np;
    la_pg_pair_own(np);
    (void)la_pg_pair_ref_down(old);
    s_pg_cow_copies++;

#if (ARKRTOS_LA64_COW_TRACE == 1)
    arkrtos_board_puts("[LA64U] pg cow copy idx=");
    arkrtos_board_putu(idx);
    arkrtos_board_puts(" ref=");
    arkrtos_board_putu(r);
    arkrtos_board_puts("\n");
#else
    (void)r;
#endif
    return 0;
}

/** CSR.BADV：通用异常里的出错地址（重填用的是 TLBRBADV，不是这个） */
static unsigned long la_badv_read(void)
{
    unsigned long v = 0ul;

    LA_CSRR(LA_CSR_BADV, v);
    return v;
}

/**
* @brief COW 写故障：把当前空间的那一对复制出来、换成可写
* @param badv 出错地址（CSR.BADV）
* @return 1 = 已复制并装好可写条目，调用方应 ertn 回原指令；
*         0 = 不是 COW 能处理的情形（交给原来的故障路径）
* @details 三条判据缺一不可：
*            1. badv 在窗口里、对号合法；
*            2. 这一对挂着帧，且**引用计数 > 1**（独占页上的写故障是真的
*               权限问题，复制它只会把一个明确的报错变成静默的越权）；
*            3. 帧池还能给出两帧。
*          PLV0 与 PLV3 一视同仁：内核经窗口写（copy_to_user / 装载器）
*          落在共享页上时是**同一条** PIS 故障，不拦就会停机。
*/
static int32 la_pg_cow_fault(unsigned long badv)
{
    uint32 space = s_pg_app_space;
    uint32 idx;
    uint32 pa;

    if((badv < LA_WIN_VA) ||
       (badv >= (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))
    {
        return 0;
    }
    idx = (uint32)((badv - LA_WIN_VA) / 0x2000u);
    if(idx >= LA_PG_WIN_ENTRIES)
    {
        return 0;
    }
    pa = s_pg_pair_pa[space][idx];
    if(pa == 0u)
    {
        return 0;
    }
#if (ARKRTOS_USE_PAGING_SHM == 1)
    if(la_pg_pair_shr(space, idx) != 0)
    {
        /* 共享映射被装成了只读（重填路径的兜底会这么干）：装回可写就够了，
         * 绝不复制 —— 复制出来的页就再也看不到对方了。 */
        la_pg_install_pair(space, idx, pa, 1u);
        return 1;
    }
#endif
#if (ARKRTOS_USE_PAGING_MPROTECT == 1)
    /* mprotect 要的只读不是 COW 要的只读：这里替它复制一份就是「把拒绝变成
     * 成功」，所以这条路必须先被 la_trap_c 的 mprotect 判据截住。留着这道
     * 门是为了让「漏截」的后果是「不复制、交回原路径」，而不是静默放行。 */
    if(la_pg_mprotect_hit(badv) != 0u)
    {
        return 0;
    }
#endif

    if(la_pg_ref_get(pa) <= 1u)
    {
        /* 陈旧只读条目：这一格现在只剩本空间一个持有者，但窗口里那一条
         * 还是 fork 时刻装上的只读（对面空间已经被回收，ref 掉回 1）。
         * 这时**不能复制**（复制等于把一次明确的权限判断变成静默放行，
         * 还白吃两帧），也不能交回原路径 —— 交回去就是把「本空间自己的
         * 私有页」当成越权：PLV0 直接停机、PLV3 把 App 重启掉。
         * 与 MAP_SHARED 那条同理：装回可写就够了。
         * 触发序列：进程 fork 出子进程 -> 子进程退出 -> 进程再 fork 一次
         * （这一刻子空间被回收、ref 2->1）-> 进程写自己那块共享过的页。 */
        s_pg_cow_reclaims++;
        la_pg_install_pair(space, idx, pa, 1u);
        return 1;
    }

    s_pg_cow_faults++;
    if(la_pg_cow_break(space, idx) != 0)
    {
        return 0;                       /* 池空：交回原路径（杀任务） */
    }

    pa = s_pg_pair_pa[space][idx];
    la_pg_install_pair(space, idx, pa, 1u);
    return 1;
}
#endif /* ARKRTOS_USE_PAGING_COW == 1 */

#if (ARKRTOS_USE_PAGING_PAGES == 1)
/* ------------------------------------------------------------
 * 页级窗口（U-3 第二阶）：帧池的第一个真实使用方
 * @details 每个地址空间从帧池里整块拿 LA_PG_WIN_PAGES（512）帧 = 2 MB，
 *          然后把窗口铺成 LA_PG_WIN_ENTRIES（256）条 PS=12 条目，全部落在
 *          STLB 的 way 0。切换空间 = 先把整段窗口 VA 逐页失效（QEMU 的
 *          softmmu 缓存按 VA 记翻译，tlbwr 只清自己那 8 KB 且奇页地址
 *          算错，所以必须显式 invtlb），再重写这 256 条。
 *
 *          三条不猜的规矩：
 *            1. 帧不够就**不装**：ensure 失败时不留下半张窗口（半张窗口
 *               会让 App 一半代码读得到、一半 refill，那种失败最难查）；
 *            2. 装完必须抽查首尾两页的 PPN 与 ps，对不上报 -2 且不改
 *               s_pg_app_space（报错留在原地，比「切换了」这句谎话好）；
 *            3. 拿过的帧不还：空间回收是欠账，说清楚比偷偷还了更安全。
 * ------------------------------------------------------------ */
#if (ARKRTOS_USE_PAGING_FRAMES != 1)
#error "ARKRTOS_USE_PAGING_PAGES=1 requires ARKRTOS_USE_PAGING_FRAMES=1"
#endif
#if ((ARKRTOS_QEMU_APP_SIZE % 0x2000u) != 0u)
#error "page-granular window needs ARKRTOS_QEMU_APP_SIZE to be a multiple of 8 KB"
#endif

/** 给空间从帧池里拿一整块 2 MB；已经拿过就什么都不做 */
static int32 la_pg_space_ensure(uint32 space)
{
    uint32 base = 0u;

    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return -1;
    }
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    /* 按需档不在这里整块取帧：每一对 8 KB 在第一次被访问时才要两帧
     * （见 la_pg_demand_fault），所以「空间帧基址」这个概念在这档不存在。 */
    (void)base;
    return 0;
#endif
    if(s_pg_space_base[space] != 0u)
    {
        return 0;
    }
    if(arkrtos_port_paging_frame_alloc(LA_PG_WIN_PAGES, &base) != 0)
    {
        return -3;
    }

    s_pg_space_base[space] = base;
    return 0;
}

/** 把该空间的 512 页铺进窗口（256 条 PS=12 条目，占该空间自己那一路） */
static void la_pg_install_space(uint32 space)
{
    uint32 i;
#if (ARKRTOS_USE_PAGING_ASID == 1)
    /* 条目记的是**写的那一刻**的 CSR.ASID（TLBWR/TLBFILL 把 CSR.ASID 抄进
     * 表项），不是「空间的号码」。所以铺之前先切过去，铺完换回调用者的值：
     * 切不切到该空间由调用者决定（activate 会切，回收路径只是借用一下）。 */
    unsigned long saved_asid = la_asid_swap(LA_PG_ASID_OF(space));
#endif
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    /* 按需档：只重铺**已经付过费**的那几对（invtlb 之后要补回来，见
     * la_pg_assert_window）；没摸过的对留空，等它自己 fault。 */
    for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
    {
        uint32 pa = s_pg_pair_pa[space][i];

        if(pa != 0u)
        {
            unsigned long va = LA_WIN_VA + (i * 0x2000u);
            unsigned long lo0 = 0ul;
            unsigned long lo1 = 0ul;

            la_pg_pair_pte(space, i, pa, 1u, &lo0, &lo1);

#if (ARKRTOS_USE_PAGING_COW == 1)
            /* 共享的对按只读装：换回这个空间时若装成可写，第一次写就绕过
             * COW 直接写进两个进程共用的那一帧。MAP_SHARED 的对例外：
             * 它本来就是两个人一起写，装只读只会把每次写都变成一次多余的
             * 「复制回来」（那条路径能救回可写，但纯属白跑）。 */
            if((la_pg_ref_get(pa) > 1u)
#if (ARKRTOS_USE_PAGING_SHM == 1)
               && (la_pg_pair_shr(space, i) == 0)
#endif
               )
            {
                lo0 = LA_PTE_APP_RO(pa);
                lo1 = LA_PTE_APP_RO(pa + 0x1000u);
            }
#endif
#if ((ARKRTOS_USE_PAGING_DEMAND == 1) && (ARKRTOS_USE_PAGING_ASID == 0))
            la_tlb_fill(va, 12u, 0u, lo0, lo1);
#else
            la_tlb_write(va, 12u, LA_PG_PAIR_INDEX(space, va, i),
                         lo0, lo1);
#endif
        }
    }
#else
    uint32 base = s_pg_space_base[space];

    for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
    {
        unsigned long va = LA_WIN_VA + (i * 0x2000u);

        la_tlb_write(va, 12u, LA_PG_PAIR_INDEX(space, va, i),
                     LA_PTE_APP(base + (i * 0x2000u)),
                     LA_PTE_APP(base + (i * 0x2000u) + 0x1000u));
    }
#endif
#if (ARKRTOS_USE_PAGING_ASID == 1)
    (void)la_asid_swap(saved_asid);
#endif
}

#if (ARKRTOS_USE_PAGING_DEMAND != 1)
/**
* @brief 窗口首/末那一对条目的读回自证
* @param space 空间号
* @param last  0 = 第 0 对（VA 最低）；1 = 第 255 对（VA 最高）
* @return 1 = 条目在且 TLBELHI/TLBELO0/TLBELO1 与期望逐位相同；0 = 对不上
* @details 这是 install_space_window / activate 的失败判据。与旧的
*          tlbsrch 版本相比只换了一件事实来源：条目号由**我们写了哪一条**
*          决定，而不是由「硬件找到哪一条」决定 —— 在本载体上前者可靠、
*          后者不可靠（见 la_tlb_read_at 的说明）。
*/
static uint32 la_pg_win_entry_ok(uint32 space, uint32 last)
{
    uint32 base = s_pg_space_base[space];
    uint32 idx  = (last != 0u) ? (LA_PG_WIN_ENTRIES - 1u) : 0u;
    unsigned long va  = LA_WIN_VA + ((unsigned long)idx * 0x2000u);
    uint32 win  = LA_PG_PAIR_INDEX(space, va, idx);
    unsigned long ehi = 0ul;
    unsigned long lo0 = 0ul;
    unsigned long lo1 = 0ul;

    if(base == 0u)
    {
        return 0u;
    }
    if(la_tlb_read_at(win, &ehi, &lo0, &lo1) == 0u)
    {
        return 0u;
    }
    if(((ehi & ~0x1FFFUL) != (va & ~0x1FFFUL)) ||
       (lo0 != LA_PTE_APP(base + (idx * 0x2000u))) ||
       (lo1 != LA_PTE_APP(base + (idx * 0x2000u) + 0x1000u)))
    {
        return 0u;
    }
    return 1u;
}
#endif /* DEMAND */

/** 把整段窗口 VA 的旧翻译清掉（逐 4 KB：QEMU 按 (ASID, VA) 匹配条目） */
static void la_pg_drop_window(void)
{
    uint32 i;

#if ((ARKRTOS_USE_PAGING_DEMAND == 1) && (ARKRTOS_USE_PAGING_ASID == 0))
    /* 按需 + 关 ASID：窗口一条 PS=12 条目管一对 8 KB，没驻留的对 TLB 里
     * 本来就没有条目；按 LA_PG_WIN_PAGES 逐 4 KB 失效在 256 MB 窗口下是
     * 65536 次 invtlb，每次扫全 TLB。改成只对当前空间驻留的对各失效两页。 */
    uint32 space = s_pg_app_space;

    for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
    {
        if(s_pg_pair_pa[space][i] != 0u)
        {
            unsigned long va = LA_WIN_VA + (i * 0x2000u);

            la_tlb_inval_page(va);
            la_tlb_inval_page(va + 0x1000u);
        }
    }
#else
    for(i = 0u; i < LA_PG_WIN_PAGES; i++)
    {
        la_tlb_inval_page(LA_WIN_VA + (i * 0x1000u));
    }
#endif
}

/**
* @brief 在**当前核**上把某个地址空间铺进 App 窗口（R3：跨核共享 VA）
* @param space 空间号（0 .. ARKRTOS_PAGING_APPS_MAX-1）
* @return  0 = 已铺好并读回首末两页自证通过
*         -1 = 空间号越界
*         -2 = 这一档没有页级窗口（静态 PS=20 窗口/无帧池）
*         -3 = 帧池拒绝（该空间还没拿到 2 MB；半张窗口不许留）
*         -4 = 按需档不支持（次核缺页路径未验证，不能假装能跑）
*         -5 = 铺完读回对不上（「装上了但映射不对」与「没装」必须分开报）
* @details 与 arkrtos_port_paging_activate() 的分工：那个是通用切换路径，
*          先看命中捷径再重铺；这个是无条件重铺（给「另一个核要装一个它自己
*          从没装过的空间」用）。两个都写**本核**的 TLB 条目、（ASID 档下）
*          CSR.ASID 与 s_pg_app_space —— 后者是每核一份的（s_pg_cpu_space[]），
*          改的永远只是调用核的那一份。以前这里刻意不改缓存，留下的是
*          「硬件装了 A、缓存还写着 B」的不一致窗口（见下方 s_pg_app_space
*          赋值处注释）。
*
*          三条硬口径：
*          1) 先 drop 再铺：上一个任务可能是别的空间（同一段 VA 上残留的
*             旧条目在非 ASID 档下会直接翻译到别人的帧）；
*          2) ASID 档下装完**不还原** CSR.ASID —— 紧接着 ertn 回去的就是
*             这个空间里的代码，还原成内核 ASID 会让它当场 refill；
*          3) 读回校验首尾两页（末页要给偶页基址，见 activate 里那段注释）。
*
*          **边界**：次核装上的是「此刻的条目」。引导核之后再对这个空间做
*          COW / 换空间 / mprotect 重写条目，次核看不到 —— 那正是 R4
*          （失效回执）要解决的事，本函数不假装解决了它。
*/
int32 arkrtos_port_paging_install_space_window(uint32 space)
{
#if (ARKRTOS_USE_PAGING_PAGES != 1)
    (void)space;
    return -2;
#else
    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return -1;
    }

#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    /* 按需档（2026-12-07 R5）：本核切空间 = 丢掉本核窗口里的旧翻译 +
     * 记下本核现在属于哪个空间；条目一条都不铺，等第一次访问在本核的
     * refill 里逐对装（与 arkrtos_port_paging_activate 的按需分支同形）。
     *
     * 为什么必须真的实现、不能像以前那样回 -4：对称档下任何用户任务都
     * 可能被次核选中；拒装窗口 = 次核拿上一个空间残留的条目去翻译同一段
     * VA，读到的是一份「合法但属于别人」的内存，或者 Entry 不在就 refill
     * 到别的空间。实测形态：fork 出来的子进程在次核上写自己的 COW 页，
     * 命中旧空间的只读条目 -> PME(4) -> 次核当时没有 COW 分支 -> 停机。
     *
     * drop 是硬要求：不 drop 的话旧空间那 256 条还匹配同一段 VA（ASID 关档
     * 时条目长得一模一样），下一次访问根本不会 refill。 */
    la_pg_drop_window();
#if (ARKRTOS_USE_PAGING_ASID == 1)
    (void)la_asid_swap(LA_PG_ASID_OF(space));
#endif
    s_pg_app_space = space;
    return 0;
#else
    {
        if(la_pg_space_ensure(space) != 0)
        {
            return -3;
        }

#if (ARKRTOS_USE_PAGING_ASID == 1)
        (void)la_asid_swap(LA_PG_ASID_OF(space));
#endif
        la_pg_drop_window();
        la_pg_install_space(space);

        /* 自证：首末两对条目按索引读回，逐位比对（不依赖 tlbsrch）。 */
        if((la_pg_win_entry_ok(space, 0u) == 0u) ||
           (la_pg_win_entry_ok(space, 1u) == 0u))
        {
            return -5;
        }

        /* 本核硬件窗口现在确实是 space：本核缓存必须跟着改。以前这里
         * 刻意不动 s_pg_app_space（"次核有自己的视图"），结果是**次核的
         * 缓存永远停在旧空间**而硬件已经装好新的：之后 la_switch_prepare
         * 拿 `space == s_pg_app_space` 当短路判据时就会跳过重装，把任务
         * 放进一个入口不存在的窗口。2026-12-08 smp-sym 的 INE(0x0d) 停机
         * 就是这一对不一致贡献的现场。 */
        s_pg_app_space = space;
    }
    return 0;
#endif /* DEMAND */
#endif /* PAGES */
}

#if (ARKRTOS_USE_PAGING_SWAP == 1)
/* ------------------------------------------------------------
 * 页替换（U-16）：帧池满了就换出一对
 * @details 按需档原来的形态是「摸到就付两帧、永不归还」，于是帧池一满就
 *          只能拒绝。这一档把「拒绝」换成「换出别的某一对」：
 *
 *            缺页 -> 要两帧 -> 池空 -> 挑一对换出（内容抄进交换槽、两帧还池）
 *                 -> 再要一次 -> 装上 -> ertn 回原指令
 *
 *          账本用「槽号 + 1」而不是「0xFF = 没有」：静态对象初值只能是 0，
 *          用 0 表示「没有」就不需要任何运行期初始化，也就不存在「忘了初始
 *          化 ⇒ 一堆对指向 0 号槽」这种只在压力下显形的形态。
 *
 *          三条不猜的规矩：
 *            1. 帧一帧都没拿到就返回 0（交回原来的故障路径），绝不装一条
 *               半成品条目 —— 那会让同一条指令无限重填；
 *            2. 换出**先失效 TLB 条目再还帧**。反序会出现「帧已归池、App 仍
 *               能经旧条目读到它」，两个持有者共享一帧而且一声不响；
 *            3. 换入先把内容抄到中继缓冲、放掉自己的槽，再去要帧。否则
 *               死锁：要帧要先换出别人，换出要一个空槽，而唯一可能空着的
 *               槽正是这一对自己占的。
 * ------------------------------------------------------------ */
#define LA_PG_PAIR_WORDS        2048u   /* 8 KB / 4 */

static uint8  s_pg_pair_slot[ARKRTOS_PAGING_APPS_MAX][LA_PG_WIN_ENTRIES];
static uint32 s_pg_swap_area[ARKRTOS_PAGING_SWAP_SLOTS][LA_PG_PAIR_WORDS];
static uint32 s_pg_bounce[LA_PG_PAIR_WORDS];
static uint32 s_pg_swap_bits;       /* 槽占用位图：bit s = 槽 s 有人占 */
static uint32 s_pg_swap_hand;       /* 换出轮转指针（确定性，不取随机数） */
static uint32 s_pg_swap_out;        /* 换出次数 */
static uint32 s_pg_swap_in;         /* 换回次数 */
static uint32 s_pg_swap_fail;       /* 「池空且换不出东西」的次数 */

/** 8 KB 拷贝：重填上下文里没有 libc，也不能取锁/阻塞，只能是裸循环 */
static void la_pg_copy_pair(uint32 *dst, const uint32 *src)
{
    uint32 i;

    for(i = 0u; i < LA_PG_PAIR_WORDS; i++)
    {
        dst[i] = src[i];
    }
}

/** 找一个空交换槽并占住；没有返回 -1 */
static int32 la_pg_swap_slot_alloc(uint32 *p_slot)
{
    uint32 s;

    for(s = 0u; s < (uint32)ARKRTOS_PAGING_SWAP_SLOTS; s++)
    {
        if((s_pg_swap_bits & (1u << s)) == 0u)
        {
            s_pg_swap_bits |= (1u << s);
            *p_slot = s;
            return 0;
        }
    }

    return -1;
}

/** 放掉一个交换槽 */
static void la_pg_swap_slot_free(uint32 slot)
{
    if(slot < (uint32)ARKRTOS_PAGING_SWAP_SLOTS)
    {
        s_pg_swap_bits &= ~(1u << slot);
    }
}

/** 占用的槽数（读数用） */
static uint32 la_pg_swap_slots_used(void)
{
    uint32 s;
    uint32 n = 0u;

    for(s = 0u; s < (uint32)ARKRTOS_PAGING_SWAP_SLOTS; s++)
    {
        if((s_pg_swap_bits & (1u << s)) != 0u)
        {
            n++;
        }
    }

    return n;
}

/** 驻留（有帧）的对数（读数用） */
static uint32 la_pg_pair_resident_count(void)
{
    uint32 space;
    uint32 i;
    uint32 n = 0u;

    for(space = 0u; space < (uint32)ARKRTOS_PAGING_APPS_MAX; space++)
    {
        for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
        {
            if(s_pg_pair_pa[space][i] != 0u)
            {
                n++;
            }
        }
    }

    return n;
}

/**
* @brief 换出一对：内容抄进交换槽、两帧还回池子
* @param skip_space 正在缺页的空间（第一轮避开它）
* @param skip_idx   该空间里绝不换出的对号（正在换入的那一对）
* @return 0 = 换出了；-1 = 没有驻留的对可换；-2 = 交换槽满；-3 = 帧池拒绝
* @details 两轮挑选：第一轮只挑**别的空间**的对 —— 它们此刻一条条目都没装着，
*          换掉不产生额外缺页；本空间的对可能正被这条取指路径用着，第二轮
*          才轮到它们（仍然避开 skip_idx）。轮转指针跨调用保持，免得每次都
*          盯着同一对换（那会退化成「只有一对在挪」）。
*/
static int32 la_pg_swap_out_one(uint32 skip_space, uint32 skip_idx)
{
    uint32 total = (uint32)ARKRTOS_PAGING_APPS_MAX * LA_PG_WIN_ENTRIES;
    uint32 slot = 0u;
    uint32 pass;
    uint32 n;

    if(la_pg_swap_slot_alloc(&slot) != 0)
    {
        return -2;
    }

    for(pass = 0u; pass < 2u; pass++)
    {
        for(n = 0u; n < total; n++)
        {
            uint32 k = (s_pg_swap_hand + n) % total;
            uint32 space = k / LA_PG_WIN_ENTRIES;
            uint32 idx = k % LA_PG_WIN_ENTRIES;
            uint32 pa;

            if((pass == 0u) && (space == skip_space))
            {
                continue;
            }
            if((pass == 1u) && (space != skip_space))
            {
                continue;
            }
            if((space == skip_space) && (idx == skip_idx))
            {
                continue;
            }

            pa = s_pg_pair_pa[space][idx];
            if(pa == 0u)
            {
                continue;
            }

            la_pg_copy_pair(s_pg_swap_area[slot], (const uint32 *)pa);

            if(space == s_pg_app_space)
            {
                unsigned long va = LA_WIN_VA + (idx * 0x2000u);

                la_tlb_inval_page(va);
                la_tlb_inval_page(va + 0x1000u);
            }

            if(arkrtos_port_paging_frame_free(pa, 2u) != 0)
            {
                la_pg_swap_slot_free(slot);
                return -3;
            }

            s_pg_pair_pa[space][idx] = 0u;
            s_pg_pair_slot[space][idx] = (uint8)(slot + 1u);
            s_pg_swap_hand = (k + 1u) % total;
            s_pg_swap_out++;
            return 0;
        }
    }

    la_pg_swap_slot_free(slot);
    return -1;
}

/**
* @brief 给一对 8 KB 要到两帧：池里有就直接拿，没有就先换出一对
* @param space 正在缺页的空间
* @param idx   正在缺页的对号（绝不换出它自己）
* @param p_pa  成功时写回首帧物理基址
* @return 0 = 拿到；-1 = 池空且换不出东西
* @details 换出一对还回的是两帧连续帧，所以正常一次就够；留 8 次循环是给
*          「换出成功但那两帧拼不出一次两帧分配」的碎片情形当余量。
*/
static int32 la_pg_take_pair(uint32 space, uint32 idx, uint32 *p_pa)
{
    uint32 pa = 0u;
    uint32 tries;

    if(arkrtos_port_paging_frame_alloc(2u, &pa) == 0)
    {
        *p_pa = pa;
        return 0;
    }

    for(tries = 0u; tries < 8u; tries++)
    {
        if(la_pg_swap_out_one(space, idx) != 0)
        {
            return -1;
        }

        if(arkrtos_port_paging_frame_alloc(2u, &pa) == 0)
        {
            *p_pa = pa;
            return 0;
        }
    }

    return -1;
}

/**
* @brief 页替换读数（U-16）
* @param which 0 = 换出次数、1 = 换回次数、2 = 占用槽数、3 = 失败次数、
*              4 = 驻留对数、5 = 槽总数
* @return 对应的读数；which 越界返回 0
*/
uint32 arkrtos_port_paging_swap_stat(uint32 which)
{
    switch(which)
    {
    case 0u:
        return s_pg_swap_out;
    case 1u:
        return s_pg_swap_in;
    case 2u:
        return la_pg_swap_slots_used();
    case 3u:
        return s_pg_swap_fail;
    case 4u:
        return la_pg_pair_resident_count();
    case 5u:
        return (uint32)ARKRTOS_PAGING_SWAP_SLOTS;
    default:
        return 0u;
    }
}
#endif /* ARKRTOS_USE_PAGING_SWAP == 1 */

/* 细粒度读数（pmap pairs）不属于页替换档：没有 SWAP 也要能回答
 * 「这个空间挂着哪几对」，所以这三条放在 SWAP 条件块之外。 */
/**
* @brief 窗口由多少对 8 KB 组成（细粒度读数）
* @details 一条 PS=12 条目管相邻两页，所以窗口的记账单位是「对」而不是
*          「页」；对每个空间是同一个数（VA 侧不动）。没有页级窗口的档
*          如实回 0，而不是把「一对 4 KB」这种不存在的粒度编出来。
*/
uint32 arkrtos_port_paging_pair_total(void)
{
#if (ARKRTOS_USE_PAGING_PAGES == 1)
    return (uint32)LA_PG_WIN_ENTRIES;
#else
    return 0u;
#endif
}

/**
* @brief 某个空间现在挂着几对 8 KB
* @return 对数；空间号越界（或这一档没有页级窗口）返回 0
* @details 按需档数的是**真的付过费**（拿了两帧并装了条目）的对；页级档
*          下装过的空间是整块 512 帧铺满窗口，所以等于总对数。
*/
uint32 arkrtos_port_paging_pair_count(uint32 space)
{
#if (ARKRTOS_USE_PAGING_PAGES == 1)
    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return 0u;
    }
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    {
        uint32 i;
        uint32 n = 0u;

        for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
        {
            if(s_pg_pair_pa[space][i] != 0u)
            {
                n++;
            }
        }
        return n;
    }
#else
    return (s_pg_space_base[space] != 0u) ? (uint32)LA_PG_WIN_ENTRIES : 0u;
#endif
#else
    (void)space;
    return 0u;
#endif
}

/**
* @brief 某一对的物理基址；0 = 这一对没挂着
* @param space 空间号
* @param idx   对号（0 .. pair_total()-1）
* @details 只读：按需档下它不会替调用方把这一对缺进来 —— 问「现在挂着
*          什么」不能改变答案。没挂的对如实回 0，不编一个地址。
*/
uint32 arkrtos_port_paging_pair_pa(uint32 space, uint32 idx)
{
#if (ARKRTOS_USE_PAGING_PAGES == 1)
    if((space >= (uint32)ARKRTOS_PAGING_APPS_MAX) || (idx >= LA_PG_WIN_ENTRIES))
    {
        return 0u;
    }
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    return s_pg_pair_pa[space][idx];
#else
    if(s_pg_space_base[space] == 0u)
    {
        return 0u;
    }
    return s_pg_space_base[space] + (idx * 0x2000u);
#endif
#else
    (void)space;
    (void)idx;
    return 0u;
#endif
}


#if (ARKRTOS_USE_LINUX_FORK == 1)
/* ------------------------------------------------------------
 * 地址空间复制（U-19：fork 的落地形态）
 * @details 这一段只做三件**纯搬运**的事：把父空间里挂着的 8 KB 对逐对复制
 *          到子空间、按 PA 往某个空间里写一小段字、把父的 trap 帧复制成
 *          子的初始帧。三件事都**不切空间**——父任务此刻正站在窗口里执行
 *          系统调用，把窗口切到子空间就等于把当前调用栈从翻译里抽掉，
 *          下一条指令就 refill 致死。帧池在 port 初始化时有一条 PS=22 的
 *          恒等映射，内核可以按 PA 直接读写任何一帧，所以这里不需要切空间。
 *
 *          空间号、VA、PA 三者的关系与按需缺页档完全一致：VA 侧固定
 *          （LA_WIN_VA），每对 8 KB 的 PA 记在 s_pg_pair_pa[space][idx]。
 * ------------------------------------------------------------ */

#define LA_FORK_PAIR_WORDS        (2048u)   /* 8 KB / 4，与本档无关地自带一份 */

#if ((ARKRTOS_USE_PAGING_COW == 0) || (ARKRTOS_USE_PAGING_SWAP == 1))
/** 8 KB 对拷贝：fork 档不开 swap 也要能搬，因此单独一份，不借用
 *  la_pg_copy_pair()（那个只在 swap 档定义）。
 *  只在「没有 COW」或「有 swap」的档里才有人调它：COW 档的常驻对只挂引用、
 *  一个字节都不搬，唯一要搬的是换出去的对（那要 SWAP）。不加这层守卫时，
 *  six-flag 档（COW=1、SWAP=0）会报一条 -Wunused-function。 */
static void la_fork_copy_pair(uint32 *dst, const uint32 *src)
{
    uint32 i;

    for(i = 0u; i < LA_FORK_PAIR_WORDS; i++)
    {
        dst[i] = src[i];
    }
}
#endif

/**
* @brief 把 src 空间的整份窗口内容复制到 dst 空间
* @return 0 = 已复制；-1 = 参数非法；-2 = dst 已经有帧（不覆写别人）；
*         -3 = 帧池拒绝，本次已回滚
* @details 只复制**父空间真正挂着**的对（按需档下父也可能只摸了一部分）。
*          父的对若在交换区里（swap 档），子拿到的是该内容的**驻留副本**：
*          fork 的语义是「子看到与父此刻相同的内容」，父的换出状态不是子
*          该继承的东西。失败一律回滚成 dst 空着，绝不留半份地址空间。
*/
int32 arkrtos_port_paging_space_clone(uint32 src, uint32 dst)
{
    uint32 i;

    if((src >= (uint32)ARKRTOS_PAGING_APPS_MAX) ||
       (dst >= (uint32)ARKRTOS_PAGING_APPS_MAX) || (src == dst))
    {
        return -1;
    }

    for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
    {
        if(s_pg_pair_pa[dst][i] != 0u)
        {
            return -2;
        }
#if (ARKRTOS_USE_PAGING_SWAP == 1)
        if(s_pg_pair_slot[dst][i] != 0u)
        {
            return -2;
        }
#endif
    }

#if (ARKRTOS_USE_PAGING_MPROTECT == 1)
    /* mprotect 台账按**页**继承（U-22）：fork 出来的子进程看到的是父进程
     * 那一刻的保护状态，而不是父进程后来的 mprotect。不搬这一张表，子进程
     * 第一次缺页就会按「可写」装条目 —— 父进程设的只读在子进程里静默消失，
     * 这类错只在「子进程写保护页」时暴露，靠读代码看不出来。 */
    for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
    {
        s_pg_page_ro[dst][i] = s_pg_page_ro[src][i];
    }
#endif

#if (ARKRTOS_USE_PAGING_COW == 1)
    /* 写时复制：一个字节都不搬，只把父的每一对指给子并把两边降成只读。
     * 换出去的对例外（内容在属于 src 的交换槽里），照旧实体复制。 */
    {
        uint32 shared = 0u;
        uint32 copied = 0u;
        uint32 stack  = 0u;

        for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
        {
            uint32 spa = s_pg_pair_pa[src][i];

            if(spa != 0u)
            {
                s_pg_pair_pa[dst][i] = spa;
                la_pg_pair_ref_up(spa);
                shared++;
                la_pg_pair_shr_set(dst, i, (uint32)la_pg_pair_shr(src, i));
            }
#if (ARKRTOS_USE_PAGING_SWAP == 1)
            else if(s_pg_pair_slot[src][i] != 0u)
            {
                uint32 slot = (uint32)s_pg_pair_slot[src][i] - 1u;
                uint32 dpa = 0u;

                if(arkrtos_port_paging_frame_alloc(2u, &dpa) != 0)
                {
                    break;
                }
                la_fork_copy_pair((uint32 *)(unsigned long)dpa,
                                  s_pg_swap_area[slot]);
                s_pg_pair_pa[dst][i] = dpa;
                la_pg_pair_own(dpa);
                copied++;
            }
#endif
        }

        if(i == LA_PG_WIN_ENTRIES)
        {
            /* 栈页私有化：本内核把 trap 帧压在 App 自己的栈上（eentry
             * 第一件事就是 sp -= 256 再写帧），栈页若是「共享只读」，
             * 这次 PLV0 写就是 PME，而帧还没落地 ⇒ 嵌套异常救不回来。
             * 所以栈与内核栈一样**不共享**：fork 时给子复制一份，父保持
             * 可写（上面的共享计数随后被拆回 1）。 */
            if(src == s_pg_app_space)
            {
                for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
                {
                    if((s_pg_pair_pa[dst][i] != 0u) &&
                       (la_pg_pair_shr(dst, i) == 0) &&
                       (la_pg_stack_pair(i) != 0))
                    {
                        if(la_pg_cow_break(dst, i) == 0)
                        {
                            stack++;
                        }
                    }
                }
            }
            else
            {
                (void)stack;
            }

            /* 父空间此刻挂着的条目必须立刻降成只读：调用者正站在窗口里
             * 执行 clone，那些条目还是可写的。栈对已不再共享，会被跳过。 */
            for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
            {
                uint32 spa = s_pg_pair_pa[src][i];

                if((spa != 0u) && (la_pg_ref_get(spa) > 1u) &&
                   (la_pg_pair_shr(src, i) == 0) &&
                   (src == s_pg_app_space))
                {
                    la_pg_install_pair(src, i, spa, 0u);
                }
            }

#if (ARKRTOS_LA64_COW_TRACE == 1)
            arkrtos_board_puts("[LA64U] pg cow fork shared=");
            arkrtos_board_putu(shared);
            arkrtos_board_puts(" stack=");
            arkrtos_board_putu(stack);
            arkrtos_board_puts(" copied=");
            arkrtos_board_putu(copied);
            arkrtos_board_puts(" frames=");
            arkrtos_board_putu(arkrtos_port_paging_frame_used());
            arkrtos_board_puts("\n");
#else
            (void)shared;
            (void)stack;
            (void)copied;
#endif
            return 0;
        }

        /* 回滚：共享的减一次引用（还归 src），实体复制的还帧。子空间变回
         * 「什么都没挂」，调用方据此报 ENOMEM，父进程不受影响。 */
        for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
        {
            uint32 dpa = s_pg_pair_pa[dst][i];

            if(dpa != 0u)
            {
                if(la_pg_pair_ref_down(dpa) == 0u)
                {
                    (void)arkrtos_port_paging_frame_free(dpa, 2u);
                }
                s_pg_pair_pa[dst][i] = 0u;
                la_pg_pair_shr_set(dst, i, 0u);
            }
        }
        return -3;
    }
#else
    for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
    {
        uint32 spa = s_pg_pair_pa[src][i];
        uint32 dpa = 0u;

        if(spa != 0u)
        {
            if(arkrtos_port_paging_frame_alloc(2u, &dpa) != 0)
            {
                break;
            }
            la_fork_copy_pair((uint32 *)(unsigned long)dpa,
                              (const uint32 *)(unsigned long)spa);
            s_pg_pair_pa[dst][i] = dpa;
        }
#if (ARKRTOS_USE_PAGING_SWAP == 1)
        else if(s_pg_pair_slot[src][i] != 0u)
        {
            uint32 slot = (uint32)s_pg_pair_slot[src][i] - 1u;

            if(arkrtos_port_paging_frame_alloc(2u, &dpa) != 0)
            {
                break;
            }
            la_fork_copy_pair((uint32 *)(unsigned long)dpa, s_pg_swap_area[slot]);
            s_pg_pair_pa[dst][i] = dpa;
        }
#endif
    }

    if(i < LA_PG_WIN_ENTRIES)
    {
        /* 回滚：本次已经给 dst 拿到的帧全部还回去。子空间变回「什么都没
         * 挂」的状态，调用方据此报 ENOMEM，父进程不受影响。 */
        uint32 k;

        for(k = 0u; k < LA_PG_WIN_ENTRIES; k++)
        {
            if(s_pg_pair_pa[dst][k] != 0u)
            {
                (void)arkrtos_port_paging_frame_free(s_pg_pair_pa[dst][k], 2u);
                s_pg_pair_pa[dst][k] = 0u;
            }
        }
        return -3;
    }

    return 0;
#endif /* ARKRTOS_USE_PAGING_COW */
}

#endif /* ARKRTOS_USE_LINUX_FORK == 1 */
#if ((ARKRTOS_USE_LINUX_FORK == 1) || (ARKRTOS_USE_USHELL_ISO == 1))
/* 两个消费者共用这一段：fork 复制父子栈、upcall 写桩页与初始帧。
 * 放在 FORK 之内就等于「没有 fork 的构建里隔离执行写不进窗口」，所以
 * 它自己的守卫是「有人在用」，不是「fork 开着」。 */
/**
* @brief 按 PA 往某个空间里写一小段字（不切窗口）
* @param space 目标空间号
* @param va    窗口内的虚拟地址（调用方保证 8 字节对齐）
* @param words 源字数组（8 字节 / 字）
* @param n     字数
* @return 0 = 已写；-1 = 参数越界，或目标 VA 所在的那一对没有帧
* @details 这一档**不做按需缺页**：调用方要写的地址必须已经驻留，否则
*          回 -1 让它回滚。在内核路径里临时拿帧会绕开「谁欠谁」的账本，
*          而且 fork 的初始帧本来就落在父任务已经摸过的栈页里。
*
*          两个消费者：fork（强制按需缺页档，PA 记在 s_pg_pair_pa，
*          共享对还要先破 COW）与 SEC-G08 的 upcall（默认档关掉按需缺页、
*          整块 2 MB 连续，PA = 空间帧基址 + 窗口内偏移）。两者的差别
*          只有「PA 从哪来」，边界判据、跨对切分、8 字节对齐完全同形，
*          所以放在同一个函数里按编译开关分叉，而不是抄一份会各自漂移的写法。
*/
int32 arkrtos_port_paging_write_space(uint32 space, unsigned long va,
                                      const unsigned long *words, uint32 n)
{
    uint32 done = 0u;

    if((space >= (uint32)ARKRTOS_PAGING_APPS_MAX) || (words == 0) || (n == 0u))
    {
        return -1;
    }
    if((va < LA_WIN_VA) ||
       ((va + ((unsigned long)n * 8ul)) > (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))
    {
        return -1;
    }

    while(done < n)
    {
        unsigned long addr = va + ((unsigned long)done * 8ul);
        uint32 idx = (uint32)((addr - LA_WIN_VA) / 0x2000u);
        uint32 off = (uint32)((addr - LA_WIN_VA) % 0x2000u);
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
        uint32 pa  = s_pg_pair_pa[space][idx];
#else
        /* 整块连续的窗口：帧基址在 s_pg_space_base，VA 与 PA 只差窗口基址。 */
        uint32 pa  = s_pg_space_base[space];
#endif
        uint32 cnt = (uint32)((0x2000u - off) / 8u);
        unsigned long *dst;
        uint32 k;

        if(pa == 0u)
        {
            return -1;
        }
#if (ARKRTOS_USE_PAGING_DEMAND != 1)
        pa += idx * 0x2000u;
#endif
#if ((ARKRTOS_USE_PAGING_COW == 1) && (ARKRTOS_USE_PAGING_DEMAND == 1))
        /* 共享对：先把自己的那一份复制出来。按 PA 直写绕不过 COW ——
         * 不复制就是往「别人也看得见」的帧里写（子进程的初始 trap 帧
         * 正是走这条路，踩到就是父子的栈互相覆盖）。MAP_SHARED 的对
         * 反过来：写进共享帧才是它的语义，复制会把共享断开。 */
        if((la_pg_pair_shr_check(space, idx) == 0) &&
           (la_pg_cow_break(space, idx) != 0))
        {
            return -1;
        }
        pa = s_pg_pair_pa[space][idx];
#endif
        if(cnt > (n - done))
        {
            cnt = n - done;
        }
        dst = (unsigned long *)(unsigned long)(pa + off);
        for(k = 0u; k < cnt; k++)
        {
            dst[k] = words[done + k];
        }
        done += cnt;
    }

    return 0;
}

#endif /* fork 与 upcall 共用的写窗口 */
#if (ARKRTOS_USE_LINUX_FORK == 1)
/**
* @brief 把父任务的 trap 帧复制成子任务的初始帧（同一 VA）
* @param p_exc_ctx 父任务这次系统调用的 trap 帧（同时是它在子空间里的 VA）
* @param space     子空间
* @return 0 = 已写；-1/-2 透出 write_space / 越界的原因
* @details 只改一格：a0。Linux 的 clone 约定是「父返回 pid、子返回 0」，
*          而子恢复现场时唯一不同的就是返回值寄存器。ERA/sp/tp 与所有
*          通用/浮点/向量寄存器原样继承 —— 包括 fp，于是子的调用栈与父
*          逐字相同（这正是 fork 要的）。
*/
int32 arkrtos_port_paging_clone_frame(void *p_exc_ctx, uint32 space)
{
    static unsigned long s_fork_frame[LA_FR_WORDS];
    const unsigned long *src = (const unsigned long *)p_exc_ctx;
    unsigned long va = (unsigned long)p_exc_ctx;
    uint32 i;

    if((p_exc_ctx == 0) || (va < LA_WIN_VA) ||
       (va > (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE - LA_FR_SIZE)))
    {
        return -1;
    }

    for(i = 0u; i < LA_FR_WORDS; i++)
    {
        s_fork_frame[i] = src[i];
    }
    s_fork_frame[LA_FR_A0] = 0ul;       /* 子进程 fork() 返回 0 */

    return arkrtos_port_paging_write_space(space, va, s_fork_frame, LA_FR_WORDS);
}

#if (ARKRTOS_USE_LASX == 1)
/* 定义在本文件后部（与信号帧路径共用同一选槽算式）；这里先声明。 */
static uint32 la_lasx_slot_word(const void *p_frame);
#endif
/**
* @brief 在子线程自己的用户栈上造它的初始 trap 帧（U-25）
* @param p_exc_ctx 父线程这次系统调用的 trap 帧（模板）
* @param space     子线程绑定的空间（与父线程是**同一份**）
* @param child_sp  子线程的用户栈顶（非 0、16 字节对齐）
* @param child_tls CLONE_SETTLS 时子线程的 $tp，否则无效
* @param p_frame_va 可为 0；成功时回写帧的 VA（child_sp - 帧长），
*                  也就是子任务的 stack_ptr
* @return 0 = 已写；-1 = 参数非法 / 越出 App 窗口 / 帧池拒绝
* @details 与 fork 不同，这一帧**不在父线程的 VA 上**：子线程换了一条栈，
*          所以帧落在 child_sp - LA_FR_SIZE —— 正是 trap 入口那句
*          `sp -= 1040` 会把它放的位置，而帧里的 SP 写 child_sp、A0 写 0、
*          其余寄存器（含 ERA/PRMD/浮点向量区）原样继承父线程。子线程
*          被第一次恢复时，ertn 回到父线程系统调用的下一条指令，返回值 0。
*
*          帧所在的对必须先驻留：内核路径不做按需缺页，拿不到帧就回 -1
*          让上层回滚。这一档和 fork 有一个关键差别 —— fork 的子空间是
*          父空间的副本，帧落的那一对父线程早就摸过；线程的栈是**新页**，
*          所以这里得自己去帧池要，并且**显式清零**：帧池里的对可能是别人
*          刚还回来的，线程不能从一个装着别人内容的窗口上起跑。
*          非 SWAP 档帧池刚起来是干净的，但换出/换入一旦发生这个前提就不
*          成立，所以清零是无条件的。
*  @note 只在 ARKRTOS_USE_LINUX_FORK == 1 时存在（T132 起线程档与
 *        vfork 形态共用它）。 */
int32 arkrtos_port_paging_thread_frame(void *p_exc_ctx, uint32 space,
                                       unsigned long child_sp,
                                       unsigned long child_tls,
                                       unsigned long *p_frame_va)
{
    static unsigned long s_thr_frame[LA_FR_WORDS];
    const unsigned long *src = (const unsigned long *)p_exc_ctx;
    unsigned long va;
    unsigned long end;
    uint32 i;

    if((p_exc_ctx == 0) || (space >= (uint32)ARKRTOS_PAGING_APPS_MAX) ||
       (child_sp == 0ul) || ((child_sp & 15ul) != 0ul))
    {
        return -1;
    }
    if((child_sp > (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)) ||
       (child_sp < (LA_WIN_VA + (unsigned long)LA_FR_SIZE)))
    {
        return -1;
    }

    va  = child_sp - (unsigned long)LA_FR_SIZE;
    end = child_sp;

    /* 帧跨到的每一对都必须有帧。要帧的顺序按 VA 从小到大，失败时把这次
     * 自己拿到的还回去（不能留下没人记账的帧）。 */
    {
        uint32 taken[2];
        uint32 taken_idx[2];
        uint32 ntaken = 0u;

        for(i = 0u; i < 3u; i++)
        {
            unsigned long mark = va + ((unsigned long)i * 0x2000ul);
            uint32 idx;
            uint32 pa;
            uint32 w;

            if(mark >= end)
            {
                break;
            }
            idx = (uint32)((mark - LA_WIN_VA) / 0x2000u);
            if(idx >= LA_PG_WIN_ENTRIES)
            {
                break;
            }
            if(s_pg_pair_pa[space][idx] != 0u)
            {
                continue;
            }

            pa = 0u;
#if (ARKRTOS_USE_PAGING_SWAP == 1)
            if(la_pg_take_pair(space, idx, &pa) != 0)
#else
            if(arkrtos_port_paging_frame_alloc(2u, &pa) != 0)
#endif
            {
                while(ntaken > 0u)
                {
                    ntaken--;
                    s_pg_pair_pa[space][taken_idx[ntaken]] = 0u;
                    (void)arkrtos_port_paging_frame_free(taken[ntaken], 2u);
                }
                return -1;
            }

            s_pg_pair_pa[space][idx] = pa;
#if (ARKRTOS_USE_PAGING_COW == 1)
            /* 帧引用计数只属于 COW 档：关档时 s_pg_frame_ref 表不存在，
             * la_pg_pair_own() 这个符号也不存在。以前这里无条件调用，于是
             * 「分页 + 线程、不开 COW」这个组合在链接期就挂掉（THREAD 只要求
             * FORK，不要求 COW）。没有 COW 就没有「几个实体共享这一对」这回事，
             * 不记账才是对的。 */
            la_pg_pair_own(pa);
#endif
            for(w = 0u; w < (0x2000u / 4u); w++)
            {
                ((uint32 *)(arkrtos_uptr_t)pa)[w] = 0u;
            }
            if(ntaken < 2u)
            {
                taken[ntaken]     = pa;
                taken_idx[ntaken] = idx;
                ntaken++;
            }
        }
    }

#if (ARKRTOS_USE_LASX == 1)
    {
        uint32 slot_src;
        uint32 slot_dst;

        /* T114：父子帧基址可能相差 16 字节（mod 32 相位翻转），LASX 块
         * 不能整帧线性搬。前缀字 0..129（GPR/ERA/PRMD/FPR/FCSR/LSX）
         * 线性，字 130..259 先清 0，再按目标帧 va 的相位把源帧槽位搬
         * 过去。 */
        slot_src = la_lasx_slot_word(p_exc_ctx);
        slot_dst = la_lasx_slot_word((const void *)va);
        for(i = 0u; i < LA_FR_LASX_GAP_WORD; i++)
        {
            s_thr_frame[i] = src[i];
        }
        for(i = LA_FR_LASX_GAP_WORD; i < LA_FR_WORDS; i++)
        {
            s_thr_frame[i] = 0ul;
        }
        for(i = 0u; i < LA_FR_LASX_WORDS; i++)
        {
            s_thr_frame[slot_dst + i] = src[slot_src + i];
        }
    }
#else
    for(i = 0u; i < LA_FR_WORDS; i++)
    {
        s_thr_frame[i] = src[i];
    }
#endif
    s_thr_frame[LA_FR_A0] = 0ul;         /* 子线程 clone() 返回 0 */
    s_thr_frame[LA_FR_SP] = child_sp;    /* 帧里记的是栈顶，不是帧地址 */
    if(child_tls != 0ul)                 /* CLONE_SETTLS：没给就沿父线程的 $tp */
    {
        s_thr_frame[LA_FR_TP] = child_tls;
    }
    /* child_tls == 0 无法表达「把 $tp 设成 0」，按未给处理 */

    if(arkrtos_port_paging_write_space(space, va, s_thr_frame, LA_FR_WORDS) != 0)
    {
        return -1;
    }
    if(p_frame_va != 0)
    {
        *p_frame_va = va;
    }
    return 0;
}
#endif /* ARKRTOS_USE_LINUX_FORK == 1 */

/* ============================================================
 * SEC-G08 隔离执行：port 侧的「写桩 / 建初始帧」契约（M-08-3）
 *
 * 隔离执行只差两样内核不认识的东西：一段能在 PLV3 下跑、又能把控制权交回
 * 内核的指令（桩），以及一条 upcall 线程的初始现场（把 func / argc / argv
 * 放进 a2 / a0 / a1）。两样都在这里，因为只有 port 知道指令编码与 trap 帧
 * 布局。设计见 docs/SEC-G08-隔离执行-设计.md §4.2。
 *
 * 桩（24 字节 = 3 个 8 字节字；写窗口按 8 字节粒度）：
 *   0x00  or    $t0, $a2, $zero     ; move $t0,$a2 —— func 指针挪到 $t0
 *   0x04  jirl  $ra, $t0, 0         ; 跳 func，$ra = 0x08（下一条）
 *   0x08  or    $zero, $zero, $zero ; jirl 的落点（屏障：让落点可读、可断点）
 *   0x0c  syscall 0x23              ; $a0 = func 的返回值；内核在此收回执行权
 *   0x10  nop
 *   0x14  nop                       ; 填充到 24 字节
 * 桩里没有绝对地址、没有全局变量、不读任何内核内存：四个值全在寄存器里，
 * 而寄存器由下面这份初始帧给。
 * ============================================================ */
#if (ARKRTOS_USE_USHELL_ISO == 1)

/* 3R 型：opcode 0x0002A(=or) 占 [31:15]，rk[14:10]、rj[9:5]、rd[4:0]。
 * `move rd, rj` 就是 `or rd, rj, $zero`（帧里 0x00150064 正是 hello 的
 * 第一条 `move $a0,$sp`，与本宏同源）。 */
#define LA_UP_OR(rd, rj)        (0x00150000u | (((uint32)(rj) & 0x1Fu) << 5) | \
                                 ((uint32)(rd) & 0x1Fu))
/* 2RI16 型：jirl 的 opcode 是 0x13，占 [31:26] ⇒ 基址 0x4C000000，
 * 偏移 [25:10]、rj[9:5]、rd[4:0]（`jr $ra` = 0x4C000020 与此一致）。 */
#define LA_UP_JIRL(rd, rj, off) (0x4C000000u | ((((uint32)(off)) & 0xFFFFu) << 10) | \
                                 (((uint32)(rj) & 0x1Fu) << 5) | ((uint32)(rd) & 0x1Fu))
#define LA_UP_NOP               (0x03400000u)          /* andi $r0,$r0,0 */
#define LA_UP_SYSCALL_RET       (LA_INSN_SYSCALL_OP | 0x23u)

#define LA_UP_REGS_T0           (12u)
#define LA_UP_REGS_A2           (6u)
#define LA_UP_REGS_RA           (1u)
#define LA_UP_STUB_WORDS        (3u)

/* 编码自检 —— 不是「按格式推导过就算」。把桩里那 6 条助记符单独汇编一次
 * （同一套工具链：`move $t0,$a2` / `jirl $ra,$t0,0` / `or $zero,$zero,$zero` /
 * `syscall 0x23` / 2×`nop`），objdump 反汇编得到
 *   001500cc 4c000181 00150000 002b0023 03400000 03400000
 * 与下面 LA_UP_* 宏算出来的值必须逐字相等。宏写错时编译期就红，不必等到
 * M-08-4 的端到端才暴露。用 typedef 而不是 _Static_assert：本档只有 GCC 编，
 * 但仓库里没有 C11 静态断言的先例，不新引入语法。 */
typedef char la_up_enc_check_or[
    (LA_UP_OR(LA_UP_REGS_T0, LA_UP_REGS_A2) == 0x001500CCu) ? 1 : -1];
typedef char la_up_enc_check_or_zero[
    (LA_UP_OR(0u, 0u) == 0x00150000u) ? 1 : -1];
typedef char la_up_enc_check_jirl[
    (LA_UP_JIRL(LA_UP_REGS_RA, LA_UP_REGS_T0, 0) == 0x4C000181u) ? 1 : -1];
typedef char la_up_enc_check_syscall[
    (LA_UP_SYSCALL_RET == 0x002B0023u) ? 1 : -1];
typedef char la_up_enc_check_nop[
    (LA_UP_NOP == 0x03400000u) ? 1 : -1];

/* 这一档能写桩吗：默认档是「页级窗口 + 整块 2 MB 连续」，写窗口走
 * s_pg_space_base；静态 PS=20 窗口档（PAGES=0）没有按空间写的通路，如实
 * 回答不行 —— 于是 ready() 恒 0、注册继续 fail-closed。 */
int32 arkrtos_port_ushell_stub_supported(void)
{
    return 1;
}

int32 arkrtos_port_ushell_stub(uint32 space, unsigned long stub_va)
{
    unsigned long w[LA_UP_STUB_WORDS];

    /* 写窗口是 8 字节粒度：桩页 4 KB 对齐，天然满足；这里仍然判一次，
     * 因为「调用方给了个 0x...04」写下去会静默错位半句指令。 */
    if((stub_va & 0x7ul) != 0ul)
    {
        return -1;
    }

    w[0] = (unsigned long)LA_UP_OR(LA_UP_REGS_T0, LA_UP_REGS_A2) |
           ((unsigned long)LA_UP_JIRL(LA_UP_REGS_RA, LA_UP_REGS_T0, 0) << 32);
    w[1] = (unsigned long)LA_UP_OR(0u, 0u) |
           ((unsigned long)LA_UP_SYSCALL_RET << 32);
    w[2] = (unsigned long)LA_UP_NOP |
           ((unsigned long)LA_UP_NOP << 32);

    return arkrtos_port_paging_write_space(space, stub_va, w, LA_UP_STUB_WORDS);
}

unsigned long arkrtos_port_ushell_start(uint32 space, unsigned long stub_va,
                                        unsigned long upcall_sp,
                                        int (*func)(int, char **argv),
                                        int argc, char **argv)
{
    /* 与 fork 的初始帧同一个做法：静态缓冲，写完一次性按 PA 落到空间里。
     * 临界区里调用，同一核上不会有两份同时在用（SMP 并发是 §6 的边界）。 */
    static unsigned long s_up_frame[LA_FR_WORDS];
    unsigned long win_top = (unsigned long)ARKRTOS_ELF_WINDOW_BASE +
                            (unsigned long)ARKRTOS_ELF_WINDOW_SIZE;
    unsigned long frame_va;
    uint32 i;

    if((stub_va == 0ul) || (func == 0) || (argc < 0) ||
       (upcall_sp < (unsigned long)LA_FR_SIZE))
    {
        return 0ul;
    }

    /* 帧落在「栈顶 - 帧长」，正是 trap 入口 `sp -= LA_FR_SIZE` 会把它放的
     * 位置；ertn 恢复的就是这一整块。栈顶 16 字节对齐由 ELF 布局保证。 */
    frame_va = (upcall_sp & ~0xFul) - (unsigned long)LA_FR_SIZE;

    /* 帧必须整块落在桩页之上、窗口之内：写进窗口外就是写别人的帧池，
     * 而「帧跨过桩页」等于桩执行时踩到自己的现场。 */
    if((frame_va < (stub_va + (unsigned long)ARKRTOS_USHELL_UP_PAGE_SIZE)) ||
       ((frame_va + (unsigned long)LA_FR_SIZE) > win_top))
    {
        return 0ul;
    }

    for(i = 0u; i < LA_FR_WORDS; i++)
    {
        s_up_frame[i] = 0ul;
    }

    /* 入口约定（设计 §4.2）：$a0 = argc、$a1 = argv、$a2 = func、$sp =
     * upcall_sp。$ra 留成 upcall_sp 只是「可辨认」——桩的 jirl 会把它覆盖成
     * 桩内的下一条指令，这个值只会出现在栈回溯里。$tp 保持 0：回调不得依赖
     * TLS（边界写进 SDK 文档与 已知限制，M-08-5）。 */
    s_up_frame[LA_FR_RA]        = upcall_sp;
    s_up_frame[LA_FR_SP]        = upcall_sp;
    s_up_frame[LA_FR_A0]        = (unsigned long)(uint32)argc;
    s_up_frame[LA_FR_A0 + 1u]   = (unsigned long)argv;
    s_up_frame[LA_FR_A0 + 2u]   = (unsigned long)func;
    s_up_frame[LA_FR_ERA]       = stub_va;
    s_up_frame[LA_FR_PRMD]      = LA_PRMD_INIT;   /* PPLV 由切换路径按任务改写 */

    if(arkrtos_port_paging_write_space(space, frame_va, s_up_frame,
                                       LA_FR_WORDS) != 0)
    {
        return 0ul;
    }

    return frame_va;
}

unsigned long arkrtos_port_ushell_start_raw(uint32 space, unsigned long stub_va,
                                            unsigned long upcall_sp,
                                            int (*func)(int, void *arg),
                                            uint32 a0, uint32 a1)
{
    /* 与 start() 同构，唯一差别是初始帧里的 $a0/$a1 是两个整数（供寄存器型
     * 入口：App 注册中断的 handler 拿到线号与设备参数），而不是 argc/argv。
     * 静态缓冲、帧落点、窗口边界判据、$a2 = func、$tp = 0 全部一致。 */
    static unsigned long s_up_frame_raw[LA_FR_WORDS];
    unsigned long win_top = (unsigned long)ARKRTOS_ELF_WINDOW_BASE +
                            (unsigned long)ARKRTOS_ELF_WINDOW_SIZE;
    unsigned long frame_va;
    uint32 i;

    if((stub_va == 0ul) || (func == 0) ||
       (upcall_sp < (unsigned long)LA_FR_SIZE))
    {
        return 0ul;
    }

    frame_va = (upcall_sp & ~0xFul) - (unsigned long)LA_FR_SIZE;

    if((frame_va < (stub_va + (unsigned long)ARKRTOS_USHELL_UP_PAGE_SIZE)) ||
       ((frame_va + (unsigned long)LA_FR_SIZE) > win_top))
    {
        return 0ul;
    }

    for(i = 0u; i < LA_FR_WORDS; i++)
    {
        s_up_frame_raw[i] = 0ul;
    }

    s_up_frame_raw[LA_FR_RA]      = upcall_sp;
    s_up_frame_raw[LA_FR_SP]      = upcall_sp;
    s_up_frame_raw[LA_FR_A0]      = (unsigned long)a0;
    s_up_frame_raw[LA_FR_A0 + 1u] = (unsigned long)a1;
    s_up_frame_raw[LA_FR_A0 + 2u] = (unsigned long)func;
    s_up_frame_raw[LA_FR_ERA]     = stub_va;
    s_up_frame_raw[LA_FR_PRMD]    = LA_PRMD_INIT;

    if(arkrtos_port_paging_write_space(space, frame_va, s_up_frame_raw,
                                       LA_FR_WORDS) != 0)
    {
        return 0ul;
    }

    return frame_va;
}

#endif /* ARKRTOS_USE_USHELL_ISO */

#if (ARKRTOS_USE_PAGING_DEMAND == 1)
/**
* @brief 按需缺页：给 badv 所在的那一对 8 KB 拿帧并装条目
* @param badv 触发 refill 的地址（CSR.TLBRBADV）
* @return 1 = 条目已装好，调用方应 ertn 回到出错的那条指令重试；
*         0 = 不归这一档管（不在窗口里 / 帧池空了），交给原来的故障路径
* @details 粒度是**一对**而不是一页：一条 PS=12 条目同时给出两页，所以
*          「装半条」根本表达不出来 —— 要么两帧一起拿，要么一条都不装。
*          这一档刻意不区分 PLV：内核经窗口拷贝（ELF 装载、pmap 自测）
*          与 App 自己访问走的是同一条路，否则装载器第一笔写就死在
*          「KERNEL refill -> fatal」上。
*
*          没有帧就返回 0，让原来的路径去报错/杀任务 —— 这里绝不假装
*          装好了（装一条 V=0 的条目会让 ertn 回到同一条指令上无限重填）。
*/
static int32 la_pg_demand_fault(unsigned long badv)
{
    uint32 space = s_pg_app_space;
    uint32 idx;
    uint32 pa;

    if((badv < LA_WIN_VA) ||
       (badv >= (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))
    {
        arkrtos_board_puts("[DBG] out-of-window badv=");
        arkrtos_board_puthex((uint32)badv);
        arkrtos_board_puts(" faults=");
        arkrtos_board_putu(s_pg_demand_faults);
        arkrtos_board_puts("\n");
        return 0;
    }

    idx = (uint32)((badv - LA_WIN_VA) / 0x2000u);
    if(idx >= LA_PG_WIN_ENTRIES)
    {
        return 0;
    }

    pa = s_pg_pair_pa[space][idx];
    if(pa == 0u)
    {
#if (ARKRTOS_USE_PAGING_SWAP == 1)
        uint32 slot = (uint32)s_pg_pair_slot[space][idx];

        if(slot != 0u)
        {
            /* 换回：先把内容抄到中继缓冲并放掉自己的槽（理由见上面第 3 条
             * 规矩：不放掉会死锁），再去要帧。 */
            la_pg_copy_pair(s_pg_bounce, s_pg_swap_area[slot - 1u]);
            s_pg_pair_slot[space][idx] = 0u;
            la_pg_swap_slot_free(slot - 1u);
        }

        if(la_pg_take_pair(space, idx, &pa) != 0)
        {
            s_pg_swap_fail++;

            if(slot != 0u)
            {
                /* 一帧都没拿到：内容还在中继缓冲里，放回一个槽。把内容吃掉
                 * 比失败更糟 —— 那等于「换回失败顺便把数据丢了」。 */
                uint32 back = 0u;

                if(la_pg_swap_slot_alloc(&back) == 0)
                {
                    la_pg_copy_pair(s_pg_swap_area[back], s_pg_bounce);
                    s_pg_pair_slot[space][idx] = (uint8)(back + 1u);
                }
            }

            return 0;
        }

        s_pg_pair_pa[space][idx] = pa;
#if (ARKRTOS_USE_PAGING_COW == 1)
        la_pg_pair_own(pa);
#endif

        if(slot != 0u)
        {
            la_pg_copy_pair((uint32 *)(arkrtos_uptr_t)pa, s_pg_bounce);
            s_pg_swap_in++;
        }
        else
        {
            /* 第一次摸到这一对，而帧可能刚从别人手里换出来（里面是旧内容）。
             * 必须显式清零：换出/换入让「帧池刚起来是干净的」这个前提不再
             * 成立。关这一档时不做这件事 —— 那时帧确实来自刚清零的 RAM。 */
            uint32 w;

            for(w = 0u; w < LA_PG_PAIR_WORDS; w++)
            {
                ((uint32 *)(arkrtos_uptr_t)pa)[w] = 0u;
            }
        }
#else
        if(arkrtos_port_paging_frame_alloc(2u, &pa) != 0)
        {
            return 0;
        }

        s_pg_pair_pa[space][idx] = pa;
#if (ARKRTOS_USE_PAGING_COW == 1)
        la_pg_pair_own(pa);
#endif
#endif
    }

    {
        unsigned long va = LA_WIN_VA + (idx * 0x2000u);
        unsigned long lo0 = 0ul;
        unsigned long lo1 = 0ul;

        la_pg_pair_pte(space, idx, pa, 1u, &lo0, &lo1);

#if (ARKRTOS_USE_PAGING_COW == 1)
        /* 共享的对必须**按只读**装进来。按需档切空间会把整段窗口的翻译全
         * 丢掉（见 arkrtos_port_paging_activate），之后每一次访问都从这里
         * 重新装条目；这里若一律装可写，COW 就只剩 fork 那一刻的一层只读，
         * 进程切回来第一次写就绕过 COW 写进两个进程共用的帧。
         * 栈对例外：栈页必须可写（trap 帧压在栈上），共享就地拆开。 */
        if((la_pg_ref_get(pa) > 1u)
#if (ARKRTOS_USE_PAGING_SHM == 1)
           && (la_pg_pair_shr(space, idx) == 0)
#endif
           )
        {
            if((la_pg_stack_pair(idx) != 0) &&
               (la_pg_cow_break(space, idx) == 0))
            {
                pa = s_pg_pair_pa[space][idx];
                lo0 = LA_PTE_APP(pa);
                lo1 = LA_PTE_APP(pa + 0x1000u);
            }
            else
            {
                lo0 = LA_PTE_APP_RO(pa);
                lo1 = LA_PTE_APP_RO(pa + 0x1000u);
            }
        }
#endif

        /* 这里处在重填上下文里：必须走 TLBREHI/TLBRELO + tlbfill
         * （tlbwr/tlbfill 在 ISTLBR=1 时只认 TLBR* 那一组镜像 CSR）。 */
        la_tlb_fill_refill(va, lo0, lo1);
    }

    s_pg_demand_faults++;
    return 1;
}

/**
* @brief Discard a window span so the next touch sees zeroes (MAP_FIXED)
* @param va  window VA, 4 KB aligned
* @param len byte count (> 0, 4 KB aligned); (va + len) must not wrap
* @return 0 = the span is "never touched" again; -1 = bad argument / out of the
*         window / would split a shared pair; -2 = frame pool empty (nothing
*         was changed)
* @details Linux MAP_FIXED means "throw away whatever is there and hand me a
*          fresh mapping".  In this port a mapping is a pair of frames plus an
*          8 KB TLB entry, so "throw away" is expressed as:
*
*            1. a pair that is not resident (no frame) is simply forgotten; a
*               swap slot, if any, is freed because its bytes are about to
*               become unreachable;
*            2. an owned pair (ref == 1, not MAP_SHARED) is zeroed **in place**.
*               Zeroing instead of returning the frames keeps the pair address
*               stable and makes the next store a plain store (no second
*               fault, no second allocation);
*            3. a pair shared through COW (ref > 1) is **copied first**: the
*               other space keeps its bytes, ours gets a fresh pair.  Copying
*               the whole pair and then zeroing only the covered 4 KB is what
*               keeps the untouched neighbour page intact - this mapping
*               cannot split a pair, so the neighbour becomes private to us
*               from now on, which is strictly safer than sharing it;
*            4. a MAP_SHARED pair can be discarded only when the **whole pair**
*               falls inside the span.  Replacing half of a shared pair would
*               leave the neighbour page shared while this half is private, a
*               state this page-table format cannot describe, so that case is
*               refused with -1 instead of being silently half-done.
*
*          The mprotect read-only bit is cleared for the discarded pages (a
*          fresh mapping is writable), and the entry is installed writable so
*          the first store after MAP_FIXED does not fault again.
*
*          Nothing here frees frames back to the pool: a space's frames are
*          already only borrowed (see the note above map_span), and a discard
*          that silently shrank the pool would make the next allocation fail
*          somewhere unrelated to this call.
*/
int32 arkrtos_port_paging_discard(unsigned long va, unsigned long len)
{
    uint32 space = s_pg_app_space;
    unsigned long end;
    unsigned long p;

    if((len == 0ul) || ((va & 0xFFFul) != 0ul) || ((len & 0xFFFul) != 0ul))
    {
        return -1;
    }
    if((va < LA_WIN_VA) || ((va + len) < va) ||
       ((va + len) > (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))
    {
        return -1;
    }

    /* The shared-pair rule is checked **before** anything is touched: a span
     * that would split a shared pair must fail with the ledger unchanged. */
#if (ARKRTOS_USE_PAGING_SHM == 1)
    for(p = va; p < (va + len); )
    {
        uint32 idx = (uint32)((p - LA_WIN_VA) / 0x2000u);
        unsigned long pair_va = LA_WIN_VA + (idx * 0x2000u);

        if(la_pg_pair_shr(space, idx) != 0)
        {
            if((va > pair_va) || ((va + len) < (pair_va + 0x2000u)))
            {
                return -1;          /* cannot split a shared pair */
            }
        }
        p = pair_va + 0x2000u;
    }
#endif

    end = va + len;

    for(p = va; p < end; p += 0x1000u)
    {
        uint32 off  = (uint32)(p - LA_WIN_VA);
        uint32 idx  = off / 0x2000u;
        uint32 page = (uint32)((off & 0x1000u) / 0x1000u);
        uint32 pa   = s_pg_pair_pa[space][idx];
        uint32 w;

#if (ARKRTOS_USE_PAGING_SWAP == 1)
        if(s_pg_pair_slot[space][idx] != 0u)
        {
            la_pg_swap_slot_free((uint32)s_pg_pair_slot[space][idx] - 1u);
            s_pg_pair_slot[space][idx] = 0u;
        }
#endif
        if(pa == 0u)
        {
            continue;               /* never touched: it is already zero */
        }

#if (ARKRTOS_USE_PAGING_COW == 1)
        if((la_pg_ref_get(pa) > 1u)
#if (ARKRTOS_USE_PAGING_SHM == 1)
           || (la_pg_pair_shr(space, idx) != 0)
#endif
          )
        {
            uint32 np = 0u;
            uint32 i;

            if(arkrtos_port_paging_frame_alloc(2u, &np) != 0)
            {
                return -2;          /* pool empty: leave the ledger alone */
            }
            for(i = 0u; i < 2048u; i++)
            {
                ((uint32 *)(unsigned long)np)[i] =
                    ((const uint32 *)(unsigned long)pa)[i];
            }
            s_pg_pair_pa[space][idx] = np;
            la_pg_pair_own(np);
            (void)la_pg_pair_ref_down(pa);
            pa = np;
        }
#endif

        /* Zero only the covered 4 KB: the other half of the pair belongs to a
         * mapping nobody asked to replace. */
        for(w = 0u; w < 1024u; w++)
        {
            ((uint32 *)(unsigned long)(pa + (page * 0x1000u)))[w] = 0u;
        }
#if (ARKRTOS_USE_PAGING_SHM == 1)
        la_pg_pair_shr_set(space, idx, 0u);
#endif
#if (ARKRTOS_USE_PAGING_MPROTECT == 1)
        s_pg_page_ro[space][idx] =
            (uint8)((uint32)s_pg_page_ro[space][idx] &
                    ~(uint32)((page == 0u) ? 1u : 2u));
#endif
        la_pg_install_pair(space, idx, pa, 1u);
    }

    return 0;
}

/* ---- execve 原地换镜像：活内核栈页的延迟清零（T132 bison vfork 根因） ----
 *
 * elf_reset_space() 要把可执行区 [win_base, stack_bottom) 的驻留页全部清零，
 * 但 clone/vfork 出来的子任务把 trap 帧与内核 C 栈放在调用方给的 child_stack
 * 上，而那块栈可以落在可执行区里（glibc posix_spawn 就是这样）。当场清零会
 * 把正跑着的内核栈连同 trap 帧抹成 0，返回后跳 0 取指 0x00000000（INE）。
 *
 * 处理：清零时跳过「当前内核栈活区」那几页（sp 下方留一页余量，上界到本次
 * trap 帧顶），其余页立即按原语义 discard；跳过的页登记进延迟表。装载器
 * 每次往窗口落字节/清零（elf_copy_to_window / elf_zero_window）就调用
 * exec_keep() 把命中的延迟页标成 protected——新镜像的数据不许再清。
 * trap 出口（la_switch_prepare）已经站到内核静态栈上、且窗口已装成目标
 * 任务的空间，这时才逐页 discard 未受保护的延迟页；如果待恢复的帧本身
 * 压在要清的页里，先把整帧拷进静态缓冲再把那个指针交回汇编恢复序列。
 */
#define LA_EXEC_DEFER_MAX    (32u)
#define LA_EXEC_DEFER_MARGIN (4096ul)

typedef struct
{
    unsigned long va;
    uint32        prot;
} la_exec_defer_t;

static la_exec_defer_t s_exec_defer[ARKRTOS_CPU_NUM][LA_EXEC_DEFER_MAX];
static uint32 s_exec_defer_n[ARKRTOS_CPU_NUM];
static unsigned long s_la_trap_top[ARKRTOS_CPU_NUM];
static unsigned long s_exec_frame_copy[ARKRTOS_CPU_NUM][LA_FR_WORDS]
    __attribute__((aligned(16)));

static uint32 la_exec_defer_cpu(void)
{
    uint32 cpu = arkrtos_port_cpu_id();

    return (cpu < (uint32)ARKRTOS_CPU_NUM) ? cpu : 0u;
}

/** 记下本次 trap 帧的顶端（= 异常发生时的原始 sp）：延迟清零的上界。
 *  只有最外层 trap 的帧才是 execve 要保护的那一帧：内核里嵌进来的 COW/缺页
 *  trap 帧比它更低，拿嵌套帧当上界会把外层帧留在延迟表之外、被当场清零。 */
static void la_exec_note_trap(void *p_frame)
{
    uint32 cpu = la_exec_defer_cpu();

    if(s_in_trap != 1u)
    {
        return;
    }
    s_la_trap_top[cpu] = (unsigned long)p_frame + (unsigned long)LA_FR_SIZE;
}

int32 arkrtos_port_paging_exec_clear(unsigned long va, unsigned long len)
{
    uint32 cpu = la_exec_defer_cpu();
    unsigned long sp_cur;
    unsigned long top;
    unsigned long end;
    unsigned long skip_lo;
    unsigned long skip_hi;
    unsigned long p;

    s_exec_defer_n[cpu] = 0u;

    if((len == 0ul) || ((va & 0xFFFul) != 0ul) || ((len & 0xFFFul) != 0ul))
    {
        return -1;
    }
    if((va < LA_WIN_VA) || ((va + len) < va) ||
       ((va + len) > (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))
    {
        return -1;
    }

    __asm__ volatile("move %0, $sp" : "=r"(sp_cur));
    top = s_la_trap_top[cpu];
    if((top == 0ul) || (top <= sp_cur))
    {
        top = sp_cur + 0x1000ul;
    }
    skip_lo = (sp_cur > LA_EXEC_DEFER_MARGIN) ?
              ((sp_cur - LA_EXEC_DEFER_MARGIN) & ~0xFFFul) : 0ul;
    skip_hi = (top + 0xFFFul) & ~0xFFFul;
    end = va + len;
    if(skip_lo < va)
    {
        skip_lo = va;
    }
    if(skip_hi > end)
    {
        skip_hi = end;
    }

    if(skip_hi <= skip_lo)
    {
        (void)arkrtos_port_paging_discard(va, len);
        return 0;
    }
    if(skip_lo > va)
    {
        (void)arkrtos_port_paging_discard(va, skip_lo - va);
    }
    if(skip_hi < end)
    {
        (void)arkrtos_port_paging_discard(skip_hi, end - skip_hi);
    }

    for(p = skip_lo; (p < skip_hi) && (p < end); p += 0x1000ul)
    {
        if(s_exec_defer_n[cpu] >= LA_EXEC_DEFER_MAX)
        {
            break;              /* 表满：剩下的页留在原处，不误清新镜像 */
        }
        s_exec_defer[cpu][s_exec_defer_n[cpu]].va   = p;
        s_exec_defer[cpu][s_exec_defer_n[cpu]].prot = 0u;
        s_exec_defer_n[cpu]++;
    }
    return 0;
}

void arkrtos_port_paging_exec_keep(unsigned long va, unsigned long len)
{
    uint32 cpu = la_exec_defer_cpu();
    uint32 n = s_exec_defer_n[cpu];
    unsigned long end = va + len;
    uint32 i;

    for(i = 0u; i < n; i++)
    {
        unsigned long p = s_exec_defer[cpu][i].va;

        if((p < end) && ((p + 0x1000ul) > va))
        {
            s_exec_defer[cpu][i].prot = 1u;
        }
    }
}

/** trap 出口：清掉未受保护的延迟页；帧压在待清页里就先拷进静态缓冲 */
static la_frame_word *la_exec_deferred_finish(la_frame_word *f)
{
    uint32 cpu = la_exec_defer_cpu();
    uint32 n = s_exec_defer_n[cpu];
    uint32 i;
    uint32 copy = 0u;
    unsigned long fa;
    unsigned long fend;

    if(n == 0u)
    {
        return f;
    }
    fa   = (unsigned long)f;
    fend = fa + (unsigned long)LA_FR_SIZE;
    for(i = 0u; i < n; i++)
    {
        unsigned long p;

        if(s_exec_defer[cpu][i].prot != 0u)
        {
            continue;
        }
        p = s_exec_defer[cpu][i].va;
        if((p < fend) && ((p + 0x1000ul) > fa))
        {
            copy = 1u;
            break;
        }
    }
    if(copy != 0u)
    {
        uint32 w;

        for(w = 0u; w < (uint32)LA_FR_WORDS; w++)
        {
            s_exec_frame_copy[cpu][w] = ((const unsigned long *)f)[w];
        }
        f = (la_frame_word *)(unsigned long)s_exec_frame_copy[cpu];
    }
    for(i = 0u; i < n; i++)
    {
        if(s_exec_defer[cpu][i].prot == 0u)
        {
            (void)arkrtos_port_paging_discard(s_exec_defer[cpu][i].va, 0x1000ul);
        }
    }
    s_exec_defer_n[cpu] = 0u;
    return f;
}

#endif /* ARKRTOS_USE_PAGING_DEMAND == 1 */

#if (ARKRTOS_USE_PAGING_SHM == 1)
/**
* @brief 建一段 MAP_SHARED 匿名共享页（整对分配、清零、标记共享）
* @param va  窗口内 VA（4 KB 对齐）
* @param len 字节数（> 0、4 KB 对齐）
* @return 0 = 已建好；-1 = 参数非法 / 越界 / 这一段已经有私有内容 / 帧池空
* @details 与私有 mmap 的差别只有一条：**页在 mmap 那一刻就真的存在**。
*          私有映射靠按需缺页在第一次摸到时拿帧，谁摸到算谁的；共享映射
*          必须在 fork 之前就有实体，否则父进程 fork 时子进程拿到的只是
*          「还没付过费」的状态，第一个写的人拿到一份新帧，两个人从此各看
*          各的 —— 那不是共享，是两次私有的 malloc。
*
*          三条不猜的规矩：
*            1. 一段里只要有一对已经挂着私有内容就**整段拒绝**：半共享半私有
*               的映射没有可命名的语义；
*            2. 分配失败要把本次已经拿到的帧全部还回去、标记清掉，子状态
*               回到调用之前（「建了一半」比「没建」更难查）；
*            3. 帧必须显式清零：帧池在 swap 档之后不再保证干净，共享页交出
*               去带着上一任的字节就是一次静默的数据泄漏。
*
*          粒度仍然是 8 KB 对：一段 4 KB 的共享映射也会独占那一对，后面的
*          私有 mmap 落在同一对里会被拒绝（调用方错开地址即可）。
*/
int32 arkrtos_port_paging_map_shared(unsigned long va, unsigned long len)
{
    uint32 space = s_pg_app_space;
    uint32 first;
    uint32 last;
    uint32 i;

    if((len == 0ul) || ((va & 0xFFFul) != 0ul) || ((len & 0xFFFul) != 0ul))
    {
        return -1;
    }
    if((va < LA_WIN_VA) || ((va + len) < va) ||
       ((va + len) > (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))
    {
        return -1;
    }
    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return -1;
    }

    first = (uint32)((va - LA_WIN_VA) / 0x2000u);
    last  = (uint32)(((va + len) - 1ul - LA_WIN_VA) / 0x2000u);
    if((first >= LA_PG_WIN_ENTRIES) || (last >= LA_PG_WIN_ENTRIES) ||
       (last < first))
    {
        return -1;
    }

    for(i = first; i <= last; i++)
    {
        if(s_pg_pair_pa[space][i] != 0u)
        {
            return -1;
        }
#if (ARKRTOS_USE_PAGING_SWAP == 1)
        if(s_pg_pair_slot[space][i] != 0u)
        {
            return -1;
        }
#endif
    }

    for(i = first; i <= last; i++)
    {
        uint32 pa = 0u;
        uint32 w;

        if(arkrtos_port_paging_frame_alloc(2u, &pa) != 0)
        {
            uint32 k;

            for(k = first; k < i; k++)
            {
                la_pg_pair_shr_set(space, k, 0u);
                (void)arkrtos_port_paging_frame_free(s_pg_pair_pa[space][k], 2u);
                s_pg_pair_pa[space][k] = 0u;
            }
            return -1;
        }

        for(w = 0u; w < LA_PG_COW_PAIR_WORDS; w++)
        {
            ((uint32 *)(unsigned long)pa)[w] = 0u;
        }

        s_pg_pair_pa[space][i] = pa;
        la_pg_pair_own(pa);
        la_pg_pair_shr_set(space, i, 1u);
    }

    /* 条目装成可写：共享页的写本来就该落到共享帧里，不该触发一次复制。 */
    if(space == s_pg_app_space)
    {
        for(i = first; i <= last; i++)
        {
            la_pg_install_pair(space, i, s_pg_pair_pa[space][i], 1u);
        }
    }

    arkrtos_board_puts("[LA64U] pg shm map va=");
    arkrtos_board_puthex((uint32)va);
    arkrtos_board_puts(" pairs=");
    arkrtos_board_putu(last - first + 1u);
    arkrtos_board_puts("\n");
    return 0;
}
#endif /* ARKRTOS_USE_PAGING_SHM == 1 */

#if (ARKRTOS_USE_PAGING_SHM == 1)
/* ------------------------------------------------------------
 * SysV shm 的第一块积木：让「段」持有帧，并把同一批 PA 按同一个物理地址
 * 映射进任意空间的窗口。与 map_shared 的分工：
 *   - map_shared：空间自己拿帧、自己持有，段与空间同一条命；
 *   - 这四个原语：段的帧由 pair_acquire 认领，空间只是**挂载**它
 *     （map_foreign 加一次引用、unmap_foreign 减一次，谁都不还帧）。
 * 这样「IPC_RMID 之后已挂载的进程还能继续用、没人挂载时段仍然存在」才
 * 有地方落地 —— 帧的所有权不在任何一个地址空间上。
 * ------------------------------------------------------------ */

/**
* @brief 让「段」认领一对帧（引用计数从 0 置 1）
* @param pa 段首帧物理地址（4 KB 对齐、落在帧池内、当前没人认领）
* @return 0 = 现在归调用者独占；-1 = 参数非法 / 不在池内 / 已经有人认领
* @details 帧本身必须先由 arkrtos_port_paging_frame_alloc() 拿到（它会清零），
*          这里只登记所有权。引用计数非 0 还来认领，就是双重释放的前半段，
*          必须如实拒绝而不是把计数加到 2。
*/
int32 arkrtos_port_paging_pair_acquire(uint32 pa)
{
    if(((pa & 0xFFFu) != 0u) ||
       (la_pg_frame_slot(pa) == LA_PG_COW_SLOT_NONE) ||
       (la_pg_frame_slot(pa + 0x1000u) == LA_PG_COW_SLOT_NONE))
    {
        return -1;
    }
    if(la_pg_ref_get(pa) != 0u)
    {
        return -1;                  /* 已经有持有者 */
    }

    la_pg_pair_own(pa);
    return 0;
}

/**
* @brief 段放开一对帧（引用计数 -1，归零才还帧）
* @param pa 段首帧物理地址
* @return 0 = 已放开（归零时帧已还回池子）；-1 = 参数非法 / 本来没人认领
* @details 「减到 0 才还帧」是本原语与 unmap_foreign 的共同前提：只要还有
*          空间挂着这段，ref 就不为 0，帧就不会被别的空间拿走。
*/
int32 arkrtos_port_paging_pair_release(uint32 pa)
{
    if(((pa & 0xFFFu) != 0u) ||
       (la_pg_frame_slot(pa) == LA_PG_COW_SLOT_NONE))
    {
        return -1;
    }
    if(la_pg_ref_get(pa) == 0u)
    {
        return -1;                  /* 没人认领：没有可放的东西 */
    }
    if(la_pg_pair_ref_down(pa) != 0u)
    {
        return 0;                   /* 还有空间指着它：帧留在池子里 */
    }
    if(arkrtos_port_paging_frame_free(pa, 2u) != 0)
    {
        return -1;
    }
    return 0;
}

/**
* @brief 把段持有的一段 PA 映射进某个空间的窗口（同 PA 跨 space）
* @param space 目标空间号（0 .. ARKRTOS_PAGING_APPS_MAX-1）
* @param va    窗口内 VA（8 KB 对齐）
* @param len   字节数（> 0、8 KB 的整数倍）
* @param pa    段首帧物理地址（4 KB 对齐、落在帧池内、已 pair_acquire）
* @return 0 = 已映射；-1 = 参数非法 / 越界 / 这一段已经有内容 / 帧不是段持有的
* @details 粒度是 8 KB 对：一条 PS=12 条目同时给出 lo0/lo1，表达不出「一段
*          从 4 KB 偏移开始」。所以 VA 必须 8 KB 对齐、长度必须是 8 KB 的
*          整数倍；4 KB 粒度的段由 ABI 层把长度向上取整。
*
*          整段 all-or-nothing：先把每一对的「空槽 + 帧归属」全部验证完，
*          再改账本。半段装上的映射没有可命名的语义。
*
*          装进去的对标成 MAP_SHARED：写就该写进段的那一帧，不应该触发
*          一次写时复制（复制会把两个空间里的段断开）。当前空间则立即装
*          条目，别的空间等它 activate 之后由缺页路径按账本装。
*/
int32 arkrtos_port_paging_map_foreign(uint32 space, unsigned long va,
                                      unsigned long len, uint32 pa)
{
    uint32 first;
    uint32 last;
    uint32 i;
    uint32 np;

    if((len == 0ul) || ((va & 0x1FFFul) != 0ul) || ((len & 0x1FFFul) != 0ul) ||
       ((pa & 0xFFFu) != 0u))
    {
        return -1;
    }
    if((space >= (uint32)ARKRTOS_PAGING_APPS_MAX) ||
       (va < LA_WIN_VA) || ((va + len) < va) ||
       ((va + len) > (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))
    {
        return -1;
    }
    if(((pa + len) < pa) ||
       (pa < (uint32)ARKRTOS_QEMU_FRAME_BASE) ||
       ((pa + len) > ((uint32)ARKRTOS_QEMU_FRAME_BASE +
                      ((uint32)ARKRTOS_QEMU_FRAME_COUNT * 0x1000u))))
    {
        return -1;
    }

    first = (uint32)((va - LA_WIN_VA) / 0x2000u);
    last  = (uint32)(((va + len) - 1ul - LA_WIN_VA) / 0x2000u);
    if((first >= LA_PG_WIN_ENTRIES) || (last >= LA_PG_WIN_ENTRIES) ||
       (last < first) ||
       ((last - first + 1u) != (uint32)(len / 0x2000u)))
    {
        return -1;
    }

    for(i = first, np = pa; i <= last; i++, np += 0x2000u)
    {
        if((s_pg_pair_pa[space][i] != 0u) ||
           (la_pg_frame_slot(np) == LA_PG_COW_SLOT_NONE) ||
           (la_pg_ref_get(np) == 0u))
        {
            return -1;
        }
#if (ARKRTOS_USE_PAGING_SWAP == 1)
        if(s_pg_pair_slot[space][i] != 0u)
        {
            return -1;
        }
#endif
    }

    for(i = first, np = pa; i <= last; i++, np += 0x2000u)
    {
        s_pg_pair_pa[space][i] = np;
        la_pg_pair_ref_up(np);
        la_pg_pair_shr_set(space, i, 1u);
    }

    if(space == s_pg_app_space)
    {
        for(i = first, np = pa; i <= last; i++, np += 0x2000u)
        {
            la_pg_install_pair(space, i, np, 1u);
        }
    }

    arkrtos_board_puts("[LA64U] pg foreign map space=");
    arkrtos_board_putu(space);
    arkrtos_board_puts(" va=");
    arkrtos_board_puthex((uint32)va);
    arkrtos_board_puts(" pairs=");
    arkrtos_board_putu(last - first + 1u);
    arkrtos_board_puts("\n");
    return 0;
}

/**
* @brief 撤掉一段 map_foreign 建立的映射（只减引用，不还帧）
* @param space 空间号
* @param va    窗口内 VA（8 KB 对齐）
* @param len   字节数（> 0、8 KB 的整数倍）
* @return 0 = 已撤销；-1 = 参数非法 / 越界 / 这一段本来就没装着
* @details 同样 all-or-nothing：有一段没装着就整段拒绝，先验证再改账本。
*          帧不在这里还：段可能还挂在别的空间上，或者根本没人挂载仍在
*          等下一次 shmat —— 归零与还给帧池由 pair_release 负责。
*/
int32 arkrtos_port_paging_unmap_foreign(uint32 space, unsigned long va,
                                        unsigned long len)
{
    uint32 first;
    uint32 last;
    uint32 i;

    if((len == 0ul) || ((va & 0x1FFFul) != 0ul) || ((len & 0x1FFFul) != 0ul))
    {
        return -1;
    }
    if((space >= (uint32)ARKRTOS_PAGING_APPS_MAX) ||
       (va < LA_WIN_VA) || ((va + len) < va) ||
       ((va + len) > (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))
    {
        return -1;
    }

    first = (uint32)((va - LA_WIN_VA) / 0x2000u);
    last  = (uint32)(((va + len) - 1ul - LA_WIN_VA) / 0x2000u);
    if((first >= LA_PG_WIN_ENTRIES) || (last >= LA_PG_WIN_ENTRIES) ||
       (last < first) ||
       ((last - first + 1u) != (uint32)(len / 0x2000u)))
    {
        return -1;
    }

    for(i = first; i <= last; i++)
    {
        if(s_pg_pair_pa[space][i] == 0u)
        {
            return -1;
        }
    }

    for(i = first; i <= last; i++)
    {
        uint32 pa = s_pg_pair_pa[space][i];

        s_pg_pair_pa[space][i] = 0u;
        la_pg_pair_shr_set(space, i, 0u);
        (void)la_pg_pair_ref_down(pa);      /* 段的帧不在这里还 */

#if (ARKRTOS_USE_PAGING_ASID == 1)
        {
            unsigned long saved = la_asid_swap(LA_PG_ASID_OF(space));

            la_tlb_inval_page(LA_WIN_VA + (i * 0x2000u));
            la_tlb_inval_page(LA_WIN_VA + (i * 0x2000u) + 0x1000u);
            (void)la_asid_swap(saved);
        }
#else
        if(space == s_pg_app_space)
        {
            la_tlb_inval_page(LA_WIN_VA + (i * 0x2000u));
            la_tlb_inval_page(LA_WIN_VA + (i * 0x2000u) + 0x1000u);
        }
#endif
    }

    arkrtos_board_puts("[LA64U] pg foreign unmap space=");
    arkrtos_board_putu(space);
    arkrtos_board_puts(" va=");
    arkrtos_board_puthex((uint32)va);
    arkrtos_board_puts(" pairs=");
    arkrtos_board_putu(last - first + 1u);
    arkrtos_board_puts("\n");
    return 0;
}
#endif /* ARKRTOS_USE_PAGING_SHM == 1 */

#if ((ARKRTOS_USE_PAGING_MPROTECT == 1) && (ARKRTOS_USE_PAGING_DEMAND == 1))
/**
* @brief 把一个窗口范围内的 4 KB 页设成只读或可写（U-22）
* @param va       窗口内 VA（4 KB 对齐）
* @param len      字节数（> 0、4 KB 对齐）
* @param writable 1 = 恢复可写，0 = 设成只读
* @return 0 = 已生效；-1 = 参数非法 / 越出窗口
* @details 两遍走：
*            1. 先改台账（**包括还没驻留的对**）。按需档的条目是第一次摸到
*               才装的，只改条目等于「保护一个没人碰过的页 = 什么都没做」，
*               下一次缺页就按可写装回来了；
*            2. 再按台账重装**已经驻留**的对：只有这些才有硬件条目可改。
*          粒度 4 KB：一对里只保护一页时，另一页照旧可写（这正是「按页」
*          与「按对」的差别，夹具里有一条读数专门咬它）。
*
*          三条不猜的规矩：
*            1. 整段落在窗口外就整段拒绝（-1），不做「能保护多少保护多少」
*                —— 半生效的保护是最难查的那一种；
*            2. 重装走 la_pg_install_pair()：它会先按 VA 失效再写条目，旧
*               条目可能落在别的路上（按需档是硬件选路的），留着就是一条
*               权限相反的同名条目；
*            3. COW 共享对（引用计数 > 1）一律按只读装：撤掉 mprotect 那一
*               位不能顺手把共享只读也撤了 —— 那是唯一的写时复制触发点。
*/
int32 arkrtos_port_paging_protect(unsigned long va, unsigned long len, uint32 writable)
{
    uint32 space = s_pg_app_space;
    unsigned long end;
    unsigned long p;

    if((len == 0ul) || ((va & 0xFFFul) != 0ul) || ((len & 0xFFFul) != 0ul))
    {
        return -1;
    }
    if((va < LA_WIN_VA) || ((va + len) < va) ||
       ((va + len) > (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))
    {
        return -1;
    }

    end = va + len;

    for(p = va; p < end; p += 0x1000u)
    {
        uint32 idx = (uint32)((p - LA_WIN_VA) / 0x2000u);
        uint8  bit = (uint8)((((p - LA_WIN_VA) & 0x1000ul) != 0ul) ? 2u : 1u);

        if(writable != 0u)
        {
            s_pg_page_ro[space][idx] = (uint8)((uint32)s_pg_page_ro[space][idx] & ~(uint32)bit);
        }
        else
        {
            s_pg_page_ro[space][idx] = (uint8)((uint32)s_pg_page_ro[space][idx] | (uint32)bit);
        }
    }

    for(p = va; p < end; )
    {
        uint32 idx = (uint32)((p - LA_WIN_VA) / 0x2000u);
        uint32 pa  = s_pg_pair_pa[space][idx];
        uint32 wr  = writable;

        if(pa != 0u)
        {
#if (ARKRTOS_USE_PAGING_COW == 1)
            if((la_pg_ref_get(pa) > 1u)
#if (ARKRTOS_USE_PAGING_SHM == 1)
               && (la_pg_pair_shr(space, idx) == 0)
#endif
               )
            {
                wr = 0u;            /* 共享对：只读是写时复制的触发点 */
            }
#endif
            la_pg_install_pair(space, idx, pa, wr);
        }
        p = LA_WIN_VA + ((idx + 1u) * 0x2000u);
    }

    s_pg_mp_calls++;
    return 0;
}

uint32 arkrtos_port_paging_mprotect_stat(uint32 which)
{
    switch(which)
    {
        case 0u: return s_pg_mp_calls;
        case 1u: return s_pg_mp_faults;
        case 2u:
        {
            uint32 i;
            uint32 space;
            uint32 n = 0u;

            for(space = 0u; space < (uint32)ARKRTOS_PAGING_APPS_MAX; space++)
            {
                for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
                {
                    uint32 bits = (uint32)s_pg_page_ro[space][i];

                    n += ((bits & 1u) != 0u) ? 1u : 0u;
                    n += ((bits & 2u) != 0u) ? 1u : 0u;
                }
            }
            return n;
        }
        default: return 0u;
    }
}
#endif /* ARKRTOS_USE_PAGING_MPROTECT && ARKRTOS_USE_PAGING_DEMAND */

/** 开分页之前的首次铺窗口：只铺 space 0（其它空间等 activate 时再要帧） */
static void la_pg_boot_map(void)
{
    if(la_pg_space_ensure(0u) != 0)
    {
        /* 帧池空 ⇒ 窗口没有任何映射。不假装铺好了：第一次 App 访问会走
         * refill 并被当成保护错误，比「映射到 PA 0」这种错答案安全得多。 */
        return;
    }

    la_pg_install_space(0u);

#if (ARKRTOS_USE_PAGING_ASID == 1)
    /* 内核的默认视图就是 space 0：内核经窗口读写 space 0 的帧时 CSR.ASID
     * 必须是这个空间的 ASID，否则那条非全局的窗口条目匹配不上（内核自己的
     * 恒等映射、UART 页都是全局条目，不受影响）。 */
    (void)la_asid_swap(LA_PG_ASID_OF(0u));
#endif
}
#else  /* ARKRTOS_USE_PAGING_PAGES != 1 */
/* 没有页级窗口就没有「按空间铺一遍」这回事：静态 PS=20 窗口由板级地址决定，
 * 次核重放快照时已经带着它（见 arkrtos_port_paging_enable_secondary）。
 * 返回 -2 而不是 0 —— 「本来就没有」与「装好了」必须分开。 */
int32 arkrtos_port_paging_install_space_window(uint32 space)
{
    (void)space;
    return -2;
}
#endif /* ARKRTOS_USE_PAGING_PAGES == 1 */

/**
* @brief 这段地址是不是落在 App 窗口 VA 里（R3：跨核共享 VA 的前置）
* @param va  起始 VA；len 长度（字节）
* @return 1 = 整段都在窗口里；0 = 不在 / 跨出窗口 / 本档窗口是恒等映射
* @details 判据只有一条：页级窗口档（PAGES=1）下窗口 VA 与物理帧是两套地址，
*          任何经窗口的访问都必须先装对应空间；这之外的地址（内核恒等映射、
*          外设页）都不需要装窗口。所以「要不要装」就是「这段地址在不在窗口里」。
*          静态 PS=20 窗口是恒等映射（VA 就是 PA），装不装都一样，按 0 返回。
*/
int32 arkrtos_port_paging_va_in_window(unsigned long va, uint32 len)
{
#if (ARKRTOS_USE_PAGING_PAGES != 1)
    (void)va;
    (void)len;
    return 0;
#else
    unsigned long win_lo = LA_WIN_VA;
    unsigned long win_hi = LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE;

    if(len == 0u)
    {
        return 0;
    }
    if((va < win_lo) || (va >= win_hi))
    {
        return 0;
    }
    /* 跨出窗口的尾段不算：半截在里面的栈不是「装窗口」能解决的问题，
     * 报 0 让调用方按普通内核栈对待，别在这里替它猜。 */
    if((va + (unsigned long)len) > win_hi)
    {
        return 0;
    }
    return 1;
#endif
}

/**
* @brief 在目标空间里重造一份**未运行过的**任务初始帧（R3：跨核共享 VA 的前置）
* @param space     任务要绑定到的空间号
* @param frame     帧起始（task->stack_ptr；不在 App 窗口里时什么都不做）
* @param stack_top 任务的栈顶（TCB 里的 stack_top）
* @param entry     任务的入口（TCB 里的 entry）
* @return  0 = 已经在对的位置（或不需要动）；+1 = 这不是栈顶那一份初始帧，
*               看过了、一个字都没动（fork 的子进程就是这种）；
*          -1 = 参数/空间号非法；-3 = 帧池拒绝；-5 = 装窗口失败；
*          -6 = 帧重造好了但恢复原窗口失败（必须当失败读数）
* @details 为什么需要它：任务注册时 arkrtos_port_stack_init() 按 stack_top
*          算出帧地址并**直接写**。若这个栈落在 App 窗口 VA 上，而此刻窗口
*          装的不是该任务的空间，这一写就落进了别的物理页 —— 页级档下各空间
*          的 2 MB 是帧池里各自拿的一块，互不相干。之后任务第一次被恢复，
*          ERA/PRMD 是从错的物理页读出来的，ertn 就跳到垃圾地址。
*
*          为什么是「重造」而不是「搬字节」：注册那一写本来就落在错的页上，
*          没有可搬的内容；而 fork 的子进程帧是 clone_frame 拷过来的**活现场**
*          （a0 已经被改成 0），把它重建成初始帧会让子进程从函数头上重跑一遍。
*          所以判据是**形状**：只有「帧地址正好是 stack_top 下面紧贴的一帧」
*          （stack_init 的唯一算法）才重造，否则一个字都不动、返回 +1。
*
*          边界：本函数只在 PRIV=1 且页级窗口（PAGES=1）时才有实际动作；
*          静态 PS=20 窗口是恒等映射，VA 就是 PA，直接返回 0。
*          栈守卫对窗口里的栈不成立（内核在别的窗口下复核栈底字），
*          这类任务由调用方显式关掉 stack_guard_armed，本函数不碰。
*/
int32 arkrtos_port_paging_relocate_frame(uint32 space, void *frame,
                                         unsigned long stack_top, void *entry)
{
#if (ARKRTOS_USE_PAGING_PAGES != 1)
    (void)space;
    (void)frame;
    (void)stack_top;
    (void)entry;
    return 0;
#else
    unsigned long va;
    unsigned long top;
    uint32 state;

    if((frame == 0) || (space >= (uint32)ARKRTOS_PAGING_APPS_MAX))
    {
        return -1;
    }

    va = (unsigned long)frame;

    /* 内核栈在恒等映射里，与窗口无关。 */
    if(arkrtos_port_paging_va_in_window(va, (uint32)LA_FR_SIZE) == 0)
    {
        return 0;
    }

    top = stack_top & ~0xFUL;
    if((entry == 0) || ((va + (unsigned long)LA_FR_SIZE) != top))
    {
        return 1;                       /* 不是初始帧：不动 */
    }

    state = ARKRTOS_ENTER_CRITICAL();

    if(la_pg_space_ensure(space) != 0)
    {
        ARKRTOS_EXIT_CRITICAL(state);
        return -3;
    }

    /* 直接按**帧池物理地址**写这份初始帧。
     *
     * 帧池那一段有 PS=22 的恒等映射（la_mmu_fill_static 里的 MTLB+11），
     * PLV0 可直写，于是这条路：
     *   - 不装窗口、不切 CSR.ASID、不碰 s_pg_app_space；
     *   - 一次 TLB 操作都不做（旧实现在这里要 512 次 invtlb + 256 次 tlbwr，
     *     而注册路径本来就该只是「写 264 字节」这一件事）；
     *   - 不需要读回自证：写下去的就是这一步要写的内容，且写在目标空间里。
     * 窗口 VA 与物理地址的差是常数（窗口整段 1:1 铺成 2 MB 连续帧），
     * 所以 pa = 空间帧基址 + (va - 窗口基址)。 */
    {
        uint32 pa = s_pg_space_base[space] + (uint32)(va - LA_WIN_VA);
        la_frame_word *f = (la_frame_word *)(unsigned long)pa;
        uint32 i;

        for(i = 0u; i < LA_FR_WORDS; i++)
        {
            f[i] = 0u;
        }
        f[LA_FR_RA]   = (unsigned long)arkrtos_task_entry_return;
        f[LA_FR_SP]   = top;
        f[LA_FR_ERA]  = (unsigned long)entry;
        f[LA_FR_PRMD] = LA_PRMD_INIT;
    }

    ARKRTOS_EXIT_CRITICAL(state);
    return 0;
#endif /* ARKRTOS_USE_PAGING_PAGES */
}

/**
* @brief 把一个地址空间装进 App 窗口
* @param space 空间号（0 .. 板级 ARKRTOS_PAGING_APPS_MAX-1）
* @return 0 = 已是该空间或切换成功；-1 = 空间号越界
* @details 只换 App 窗口那一条 PS=20 条目。调用方（调度器切到某个 App）
*          保证此时不会有别的任务正在这个窗口里取指 —— 调用点在切换路径上，
*          当前任务已经不在 App 页里跑。
*/
/**
* @brief 把 App 窗口那一条 PS=20 条目按当前空间重写一遍
* @details 映射内容不变，只是重新落一条有效条目。存在的理由是实测出来的：
*          QEMU 的 `invtlb 3`（按 VA 失效）**会连带打掉这条 PS=20 条目**
*          —— pmap test 末尾撤销动态映射之后再 pmap look 0x02000000 报
*          no entry，紧接着任何一次窗口访问都是 KERNEL refill (plv0)。
*          真机上按 VA 失效不该波及其他页，但这条修复在真机上也只是一次
*          tlbwr，代价可忽略，换来的是「invtlb 之后窗口一定还在」。
*/
static void la_pg_assert_window(void)
{
#if (ARKRTOS_USE_PAGING_ASID == 1)
    /* ASID 档：条目按 ASID 分开，补铺自己这一路就够，不必先失效（tlbwr 覆盖
     * 同一条目）。别的空间若被一次 invtlb 3 连带清掉，下一次 activate 的读回
     * 校验会补回来 —— 这一条只保证「当前空间的窗口一定在」。 */
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    la_pg_install_space(s_pg_app_space);
#else
    if(s_pg_space_base[s_pg_app_space] != 0u)
    {
        la_pg_install_space(s_pg_app_space);
    }
#endif
#elif (ARKRTOS_USE_PAGING_PAGES == 1)
    /* 页级窗口：一次 invtlb 只会打掉命中的那几页，所以这里整段重铺。
     * 代价（512 次 invtlb + 256 次 tlbwr）只在这一条路径上付，换来的是
     * 「撤销动态映射之后窗口一定还在」。 */
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    /* 按需档没有「空间帧基址」可判（恒 0），判据换成「有没有装过任何一对」；
     * 重铺只补已经付过费的那几对，没摸过的继续留空。 */
    la_pg_drop_window();
    la_pg_install_space(s_pg_app_space);
#else
    if(s_pg_space_base[s_pg_app_space] == 0u)
    {
        return;                     /* 还没铺过：没有可补的 */
    }

    la_pg_drop_window();
    la_pg_install_space(s_pg_app_space);
#endif
#else
    uint32 pa = la_pg_app_frame(s_pg_app_space);

    la_tlb_write(ARKRTOS_QEMU_APP_BASE, 20u, LA_MTLB_INDEX + 2u,
                 LA_PTE_APP(pa), LA_PTE_APP(pa + 0x100000u));
#endif
}

#if (ARKRTOS_USE_PAGING_ASID == 1)
/** 这一对 8 KB 在这个空间里「应该」翻译到哪；0 = 这一档说不出该是什么 */
static uint32 la_pg_pair_expect(uint32 space, uint32 idx)
{
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    return s_pg_pair_pa[space][idx];
#else
    return s_pg_space_base[space] + (idx * 0x2000u);
#endif
}

/** 读回校验一对 8 KB：期望值为 0（这一档还没付费）时视为通过 */
static int32 la_pg_pair_check(uint32 space, uint32 idx)
{
    unsigned long va = LA_WIN_VA + (idx * 0x2000u);
    uint32 expect = la_pg_pair_expect(space, idx);
    uint32 ppn = 0u;
    uint32 ps = 0u;

    if(expect == 0u)
    {
        return 0;
    }

    if((arkrtos_port_paging_lookup(va, 0, &ppn, &ps) == 0u) ||
       (ppn != expect) || (ps != 12u))
    {
        return -1;
    }

    return 0;
}
#endif

int32 arkrtos_port_paging_activate(uint32 space)
{
#if (ARKRTOS_USE_PAGING_ASID == 1)
    /* ASID 档：切换 = 一次 CSR 写。别的空间那 256 条一条都不用动 —— 它们的
     * ASID 不匹配，只是未命中，翻译不到别人的帧。
     *
     * 但「不动」不等于「一定还在」：invtlb 3 按 VA 失效、不看 ASID，会连带
     * 清掉别的空间同 VA 的条目（撤销动态映射、空间回收都走它）。所以每次
     * 切换都读回首末两对确认，缺了就补铺这一路。补完还对不上就返回 -2，
     * 且 s_pg_app_space 照样更新 —— CSR.ASID 已经切过去了，说「没切」是
     * 假话；这一档失败的形态是「条目缺了会 refill」，不是「读到别人的帧」。 */
    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return -1;
    }

#if (ARKRTOS_USE_PAGING_DEMAND != 1)
    if(la_pg_space_ensure(space) != 0)
    {
        return -3;
    }
#endif

    (void)la_asid_swap(LA_PG_ASID_OF(space));

    {
        int32 bad = 0;

        if((la_pg_pair_check(space, 0u) != 0) ||
           (la_pg_pair_check(space, LA_PG_WIN_ENTRIES - 1u) != 0))
        {
            la_pg_install_space(space);
            bad = 1;
        }

        s_pg_app_space = space;

        if((bad != 0) &&
           ((la_pg_pair_check(space, 0u) != 0) ||
            (la_pg_pair_check(space, LA_PG_WIN_ENTRIES - 1u) != 0)))
        {
            return -2;
        }
    }

    return 0;
#else
#if (ARKRTOS_USE_PAGING_PAGES == 1)
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    /* 按需档：切空间 = 清掉旧翻译 + 记账，条目一条都不铺（等第一次访问
     * 走 refill）。也不做「已是该空间」短路 —— 这一档的真相是
     * s_pg_pair_pa，短路省不下什么却多一条会骗人的路。 */
    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return -1;
    }

    la_pg_drop_window();
    s_pg_app_space = space;
    return 0;
#else
    /* 页级窗口：先要帧（不够就 -3，窗口一条都不动），再失效旧翻译、重铺
     * 256 条，最后抽查首尾两页。 */
    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return -1;
    }

    if(la_pg_space_ensure(space) != 0)
    {
        return -3;
    }

    if((space == s_pg_app_space) &&
       (la_pg_win_entry_ok(space, 0u) != 0u) &&
       (la_pg_win_entry_ok(space, 1u) != 0u))
    {
        return 0;
    }

    la_pg_drop_window();
    la_pg_install_space(space);

    /* 自证：首末两对条目按索引读回，逐位比对。
     * 末页是某条条目的 TLBELO1（奇页），所以比对的是整条条目的 lo0/lo1，
     * 不再有「期望值该是偶页还是末页基址」这种容易写错的换算。 */
    if((la_pg_win_entry_ok(space, 0u) == 0u) ||
       (la_pg_win_entry_ok(space, 1u) == 0u))
    {
        return -2;
    }

    s_pg_app_space = space;
    return 0;
#endif /* ARKRTOS_USE_PAGING_DEMAND */
#else
    uint32 pa;

    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return -1;
    }

    if(space == s_pg_app_space)
    {
        /* 「同一个空间」不等于「条目还在」：别的路径的一次 invtlb 就可能
         * 把它打掉（见 la_pg_assert_window）。读回来确认，对不上就重写。 */
        uint32 probed = 0u;

        if((arkrtos_port_paging_lookup(LA_WIN_VA, 0, &probed, 0) != 0u) &&
           (probed == la_pg_app_frame(space)))
        {
            return 0;
        }
    }

    pa = la_pg_app_frame(space);

    /* VA 与 PA 都必须 2 MB 对齐（PS=20 的条目要求），帧号与 VA 基址都是
     * 2 MB 的整数倍，这条由构造保证。一条 MTLB 条目覆盖 2 MB（LO0/LO1
     * 各 1 MB）。 */
    la_tlb_inval_page(ARKRTOS_QEMU_APP_BASE);
    la_tlb_write(ARKRTOS_QEMU_APP_BASE, 20u, LA_MTLB_INDEX + 2u,
                 LA_PTE_APP(pa), LA_PTE_APP(pa + 0x100000u));

    /* 写进去不等于生效：tlbwr 认不认这条索引、查找会不会命中另一条陈旧
     * 条目，只有读回来才知道。读回来对不上就报 -2 并**不改** s_pg_app_space
     * —— 报错留在原地，比「切换了」这句谎话好。 */
    {
        uint32 probed_ppn = 0u;

        if((arkrtos_port_paging_lookup(LA_WIN_VA, 0, &probed_ppn, 0) == 0u) ||
           (probed_ppn != pa))
        {
            return -2;
        }
    }

    s_pg_app_space = space;
    return 0;
#endif /* ARKRTOS_USE_PAGING_PAGES == 1 */
#endif /* ARKRTOS_USE_PAGING_ASID == 1 */
}

/* ------------------------------------------------------------ 延迟换窗口 (U-2) */

/* 待装的空间号。0xFFFFFFFF = 没有待装项：0 是合法空间号，不能拿它当空值。 */
#define LA_PG_PENDING_NONE      0xFFFFFFFFu

static volatile uint32 s_pg_pending_space = LA_PG_PENDING_NONE;

/* 这一帧的切换是否真的落地了（目标帧确实要被 ertn 恢复）。
 * 不能用「new_frame == old_frame」判断：fork 出来的子任务与父任务共享同一套
 * 虚拟地址，父子栈帧的 VA 可能完全相同 —— 地址相等并不等于「没切」。
 * 所以由真正做出切换决定的两处（la_trap_c 出口 / la_switch_inline）显式置位，
 * la_switch_prepare 消费后清零。 */
static volatile uint32 s_pg_commit = 0u;

/** 调用者此刻的 sp 是否落在 App 窗口里 */
static uint32 la_sp_in_app_window(void)
{
    unsigned long sp;

    __asm__ volatile("move %0, $sp" : "=r"(sp) : : "memory");

    return ((sp >= LA_WIN_VA) &&
            (sp <  (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE))) ? 1u : 0u;
}

#if (ARKRTOS_USE_LINUX_ABI == 1) && (ARKRTOS_CPU_NUM > 1)
/**
* @brief 真切换之后，把本核核号写回目标任务的 rseq.cpu_id
* @details 只在「窗口已经装成目标任务的」这一刻调用（la_switch_prepare 的
*          窗口安装段之后）。rseq 快路径由 glibc 直接读用户内存，迁移之后
*          不刷新它，per-CPU 变量就会被算到旧的那一核上——这是 Linux 在
*          上下文切换时做 rseq_update_cpu_id 的同一条理由。
*          内核任务（含 idle）不写：它们的窗口不一定是自己的，写用户内存
*          可能落到别人的地址空间里。单核档整段不编（核号恒 0，注册值已对）。
*/
static void la_rseq_cpu_fixup(void)
{
    extern arkrtos_task_t arkrtos_task_table[];
    extern int32 arkrtos_task_count;
    uint32 cur = (uint32)arkrtos_current_task_id;

    if((cur == 0u) || (cur > (uint32)arkrtos_task_count))
    {
        return;
    }
    if(arkrtos_task_table[cur - 1u].is_priv != 0u)
    {
        return;
    }
    arkrtos_linux_abi_rseq_cpu_update((int32)cur);
}
#endif

/**
* @brief 调度器换窗口：调用者自己站在窗口里时必须推迟（U-2）
* @details 详见 arkrtos_hal.h 的声明。判据就是「我此刻的 sp 在不在窗口里」，
*          它精确对应危险条件：恢复现场要用的那一帧（以及本函数的返回地址）
*          正压在同一个窗口 VA 上。推迟不等于不换 —— 换的时机交给
*          arkrtos_context.S：那里已经不再碰被换下任务的栈了。
*/
int32 arkrtos_port_paging_switch_to(uint32 space)
{
    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return -1;
    }

    if(la_sp_in_app_window() != 0u)
    {
        s_pg_pending_space = space;
        return 0;
    }

    return arkrtos_port_paging_activate(space);
}

/** 取指地址闸门拦下的次数（帧内容坏了 = 恢复出去必然 INE，见下面的闸门） */
static uint32 s_prep_era_bad = 0u;

/**
* @brief 本核「当前任务」应有的地址空间与特权级（唯一真源：任务表）
* @param p_space     输出：该任务的地址空间；LA_PG_PENDING_NONE = 内核态/idle
* @param p_want_user 输出：1 = 用户任务，0 = 内核任务/idle
* @details 调度器在 arkrtos_sched_activate() 里已经把 current_task_id 改成目标
*          任务、也已经调过 arkrtos_port_set_thread_priv()，所以「这一次切换
*          到底切给谁、该装哪个空间」读任务表就是权威答案。
*
*          为什么不沿用 s_pg_pending_space 这条侧信道：它只在
*          arkrtos_port_paging_switch_to() 里被写，而
*          arkrtos_mpu_set_app() 对 is_priv 任务直接 return —— 「切到内核任务」
*          这一路上根本没人写它，于是 prepare 会拿一个过期的空间号当真话。
*          五档全开时那几次 odd-ERA 停机就是这条路上读到了错的页。
*/
static void la_target_of_current(uint32 *p_space, uint32 *p_want_user)
{
    extern arkrtos_task_t arkrtos_task_table[];
    extern int32 arkrtos_task_count;
    extern uint32 arkrtos_paging_space_of(arkrtos_task_t *p_task);

    uint32 cur = (uint32)arkrtos_current_task_id;

    *p_space = LA_PG_PENDING_NONE;
    *p_want_user = 0u;

    if((cur == 0u) || (cur > (uint32)arkrtos_task_count))
    {
        return;                     /* idle / 越界：内核身份，窗口不动 */
    }
    if(arkrtos_task_table[cur - 1u].is_priv != 0u)
    {
        /* R3 例外：**栈落在 App 窗口 VA 里的特权任务**要按它绑定的空间装窗口。
         * 判据用地址不用特权级（与次核 sms_plan_prepare 同一口径）。
         * 不装窗口就去恢复它的帧，读出来的是「此刻装着的那个空间」同 VA 的物理页——
         * 页里是零，ERA/sp 都是 0，ertn 直接跳到 0（INE，ecode=0x0D）。
         * 实测：SMP 档把栈在窗口里的演示任务要回 CPU0 后就落在这一条上。 */
        if(arkrtos_port_paging_va_in_window(
               (unsigned long)arkrtos_task_table[cur - 1u].stack_bottom,
               arkrtos_task_table[cur - 1u].stack_size) == 0)
        {
            return;                 /* 栈在恒等映射里：窗口不动 */
        }

        *p_space = arkrtos_paging_space_of(&arkrtos_task_table[cur - 1u]);
        return;                     /* want_user 保持 0：特权级不变 */
    }
    *p_space = arkrtos_paging_space_of(&arkrtos_task_table[cur - 1u]);
    *p_want_user = 1u;
}

/**
* @brief 恢复现场之前：装好目标任务的窗口，再把特权级写进目标帧
* @param new_frame 即将恢复的帧
* @param old_frame 被换下任务的帧（本实现不再需要，保留以对齐汇编调用约定）
* @return 要恢复的帧（本实现在坏帧上直接停机，正常路径原样返回 new_frame）
* @details 本函数由汇编入口在**一块内核静态栈**上调用：进入时 sp 可能还指向
*          App 窗口里的栈，而它自己一落地就要开始写栈 —— 所以汇编侧先把 sp
*          换到 la_switch_stack，再进来。返回之后汇编侧不再碰任何栈，只按
*          $a0 指向的目标帧恢复寄存器。
*
*          顺序是硬的，这就是本函数存在的理由：
*          ① 先装窗口（此刻 sp 在内核静态栈上，换窗口不会撤掉任何人的栈）；
*          ② 再判目标帧的取指地址；
*          ③ 最后写 PRMD —— PRMD 写的是目标帧本身，而目标帧就落在目标空间
*             的页里，窗口没装对的时候写进去的是上一个空间的同 VA 内存。
*          2026-11-26 之前 ②③ 都在 la_switch_inline / la_trap_c 里，
*          也就是**窗口还停在被换下任务时**执行：闸门读到的是别人的页（形同
*          虚设），PRMD 写进别人的栈。这是 fork+cow+shm+futex+filemap+socket
*          十档全开时那次 ecode=0x0D（INE）停机的根因。
*
*          resume 路径（arkrtos_port_resume_task）也走这里：见 .S 的同名注释。
*/
la_frame_word *la_switch_prepare(la_frame_word *new_frame, la_frame_word *old_frame)
{
    uint32 space = LA_PG_PENDING_NONE;
    uint32 want_user = 0u;
    uint32 commit = s_pg_commit;
    uint32 prev_space = s_pg_app_space;

    (void)old_frame;

    /* 每次进这里都把 commit 消费掉：标志只对「紧接着这一次恢复」有效。 */
    s_pg_commit = 0u;
    s_pg_pending_space = LA_PG_PENDING_NONE;

    la_target_of_current(&space, &want_user);

    /* ① 装窗口：先对齐空间，再碰目标帧。这一条也对「没发生切换」的调用
     * （commit == 0）生效 —— 那时如果窗口已经与本任务对不上，说明上一轮
     * 恢复留下了一个错窗口，这里顺手修掉，而不是继续错下去。 */
    /* 判据分两档，理由不同：
     *  - 页级窗口档（DEMAND=0）：判据用「硬件现在是不是这个空间」，而不是
     *    「缓存说是不是」。空间被 release() 撤掉窗口、或本核窗口被
     *    install_space_window() 换过之后，缓存和硬件可以不一致；activate()
     *    的命中捷径本身就是「缓存相符 + 首末两对读回校验」，所以这里每次都
     *    叫它，由它自证（2026-12-08 INE(0x0d) 的修法）。
     *  - 按需档（DEMAND=1 且 ASID=0）：真相就是 s_pg_app_space（activate /
     *    install_space_window / space_release 都同步它），而这一档 activate
     *    的全部动作就是「丢掉窗口 + 记账」。缓存相符时再叫一次，等于每次
     *    系统调用返回都把用户任务刚铺好的翻译全丢掉、让它回来第一条指令
     *    再缺一次页 —— 正确性零收益，只换来一次缺页。
     *    ASID 档不在此列：那一档 activate 还要切 CSR.ASID 并读回自证，两次
     *    查表很便宜，宁可每次都做。 */
    if(space != LA_PG_PENDING_NONE)
    {
#if (ARKRTOS_USE_PAGING_DEMAND == 1) && (ARKRTOS_USE_PAGING_ASID != 1)
        if(space != s_pg_app_space)
#endif
        {
            if(arkrtos_port_paging_activate(space) != 0)
            {
                arkrtos_board_puts("[LA64U] prepare: activate space ");
                arkrtos_board_putu(space);
                arkrtos_board_puts(" failed (cur=");
                arkrtos_board_putu((uint32)arkrtos_current_task_id);
                arkrtos_board_puts(") -> halt\n");
                arkrtos_port_fatal_report(0xFEE3u);
                for(;;)
                {
                    __asm__ volatile("idle 0" ::: "memory");
                }
            }
        }
    }

    if(commit == 0u)
    {
        /* 调度器把帧原样交回来（或栈帧闸门拦下）：这不是切换，帧就是本任务
         * 自己的现场，PRMD 一个字节都不要动。 */
#if (ARKRTOS_USE_PAGING_PAGES == 1) && (ARKRTOS_USE_PAGING_DEMAND == 1)
        /* 只有最外层 trap 才结算延迟清零。内核还在 SVC/装载里跑时，写窗口的
         * COW 故障会嵌进来一层 trap：那层出口若也结算，会把外层 trap 的帧和
         * 仍在使用的内核 C 栈（就在被延迟的页里）当场清零丢弃，外层恢复后
         * 拿着全 0 的局部变量跳到 0（实测 INE ecode=0xD era=0 crmd=0x10）。
         * la_trap_c 在返回前已 s_in_trap--：最外层此刻是 0，嵌套层 >= 1。 */
        if(s_in_trap == 0u)
        {
            new_frame = la_exec_deferred_finish(new_frame);
        }
#endif
        return new_frame;
    }

#if (ARKRTOS_USE_LINUX_ABI == 1) && (ARKRTOS_CPU_NUM > 1)
    /* 真切换并且窗口已装成目标任务的：刷新它的 rseq.cpu_id。
     * 必须在这里（窗口之后）而不是更早——那时窗口还是被换下任务的。 */
    la_rseq_cpu_fixup();
#endif

    /* ② 取指地址闸门：LA64 没有压缩指令，任何一条合法指令都 4 字节对齐，
     * 所以「目标帧的 ERA 不是 4 的倍数」只可能是帧内容坏了。拿这种帧 ertn
     * 出去，第一条指令就是一次 INE（ecode=0x0D），而 INE 的 ERA 是一个
     * 「看着不像地址」的奇数 —— 这正是本次停机现场的形态。
     *
     * 闸门失败不停在原任务上继续跑：调度器的 current_task_id 已经指向新
     * 任务了，拿旧帧继续跑等于让两个任务共用一个身份，比停机难查得多。
     * 先把窗口还原成被换下任务的，再把坏帧打全，然后停。 */
    /* ERA == 0 也判坏帧：合法任务的入口不可能在地址 0。零帧意味着帧本身落在
     * 了错的物理页（窗口没装对），拿它 ertn 出去会先跳到 0 再触发 INE，现场
     * 就变成「INE 的 ERA 是个怪值」而不是「帧坏了」。这里提前拦下，把坏帧
     * 打全，比跑飞到 0 再崩更容易定位。 */
    if(((new_frame[LA_FR_ERA] & 3UL) != 0UL) || (new_frame[LA_FR_ERA] == 0UL))
    {
        s_prep_era_bad++;
        (void)arkrtos_port_paging_activate(prev_space);
        arkrtos_board_puts("[LA64U] prepare: target ERA bad (0 or not 4-aligned) era=");
        arkrtos_board_puthex((uint32)new_frame[LA_FR_ERA]);
        arkrtos_board_puts(" f=");
        arkrtos_board_puthex((uint32)(unsigned long)new_frame);
        arkrtos_board_puts(" sp=");
        arkrtos_board_puthex((uint32)new_frame[LA_FR_SP]);
        arkrtos_board_puts(" cur=");
        arkrtos_board_putu((uint32)arkrtos_current_task_id);
        arkrtos_board_puts(" spc=");
        arkrtos_board_putu(s_pg_app_space);
        arkrtos_board_puts(" bad=");
        arkrtos_board_putu(s_prep_era_bad);
        arkrtos_board_puts(" -> halt\n");
        la_fatal_dump(new_frame);
        for(;;)
        {
            __asm__ volatile("idle 0" ::: "memory");
        }
    }

    /* ③ 窗口已经是目标帧的空间了，这时写 PRMD 才写得到正主。 */
#if (ARKRTOS_USE_PRIV == 1)
    (void)want_user;
    s_next_pplv = (want_user != 0u) ? 3u : 0u;
#endif
    LA_PRIV_APPLY(new_frame);

#if (ARKRTOS_USE_PRIV != 1)
    (void)want_user;
#endif

#if (ARKRTOS_USE_PAGING_PAGES == 1) && (ARKRTOS_USE_PAGING_DEMAND == 1)
    if(s_in_trap == 0u)
    {
        new_frame = la_exec_deferred_finish(new_frame);
    }
#endif

    return new_frame;
}

/* ------------------------------------------------------------ 空间回收 (U-3) */

/**
* @brief 把一个地址空间的物理帧还给帧池
* @param space 空间号
* @return 0 = 已归还（本来就没拿过也算 0，幂等）；-1 = 空间号越界；
*         -2 = 这一档没有帧池可还（PS=20 静态窗口）；-3 = 调用者正站在
*         这个窗口里（调用者自己的栈就在这块窗口里），此时一个字节都不动；-4 = 帧池拒绝
*         （它的 -1/-3 原样透出，账本保持原样）
* @details 归还之前先把窗口里属于这个空间的东西撤掉，理由只有一条但足够：
*          帧还回池子之后会被别的空间拿走，而旧条目仍然指着它 —— 两个空间
*          共享同一块物理页，没有任何报错，只在很久以后显形。
*          撤法按档走：页级窗口整段逐页 invtlb（QEMU 的 softmmu 缓存按 VA
*          记翻译）；按需档没有「整块帧」，逐对 free 并清账本。
*          s_pg_app_space 保持原值：这个空间仍然存在，只是空着；下一次
*          activate() 会重新要帧（ensure 看到基址 0 就再要一块）。这与
*          「sid 不存在」是两件事，压成一个状态会让 activate 的短路判据骗人。
*/
int32 arkrtos_port_paging_space_release(uint32 space)
{
#if (ARKRTOS_USE_PAGING_PAGES != 1)
    /* 静态 PS=20 窗口：帧由板级地址决定，没有从池里拿过东西，也就没有
     * 可归还的。返回 -2 而不是 0 —— 「本来就没有」和「已经还了」分开报。 */
    (void)space;
    return -2;
#else
    uint32 i;
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    int32  rc = 0;
#endif

    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return -1;
    }

    /* 自己就站在这个窗口里时不许动：撤掉条目之后，返回地址与栈都在一个
     * 已经不存在的翻译里，接下来的一次 ret 就是 refill 致命。判据不依赖
     * 调用方是谁（shell / 装载器都在核心里跑）。 */
    if((space == s_pg_app_space) && (la_sp_in_app_window() != 0u))
    {
        return -3;
    }

#if (ARKRTOS_USE_PAGING_ASID == 1)
    {
        /* ASID 档：要撤的是**那个空间**的条目，而 invtlb 3 按 VA 失效、不看
         * ASID ⇒ 先切到它的 ASID 再撤（切不切其实都撤得到，切换是为了让
         * 「撤的是谁」这件事在代码里写得出来），撤完切回原处并把当前空间的
         * 窗口补铺回来 —— 那 512 次失效连它一起打掉了。
         * 不撤的后果只有一个但足够：帧还回池子后被别的空间拿走，旧条目仍
         * 指着它，两个空间共享同一块物理页而且没有任何报错。 */
        unsigned long prev = la_asid_swap(LA_PG_ASID_OF(space));

        la_pg_drop_window();
        (void)la_asid_swap(prev);

        if(space != s_pg_app_space)
        {
            la_pg_install_space(s_pg_app_space);
        }
    }
#else
    if(space == s_pg_app_space)
    {
        /* 旧条目先撤。不撤 = 帧回池后被别人拿走、窗口仍指着它。 */
        la_pg_drop_window();
    }
#endif

#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    /* 按需档：truth 在 s_pg_pair_pa，逐对还（一条 PS=12 条目管两页）。 */
    for(i = 0u; i < LA_PG_WIN_ENTRIES; i++)
    {
        uint32 pa = s_pg_pair_pa[space][i];

#if (ARKRTOS_USE_PAGING_COW == 1)
        /* 共享标记只活在 COW 档（SHM 必须以 COW 为前提），关档这里没有表。 */
        la_pg_pair_shr_set(space, i, 0u);
#endif

        if(pa != 0u)
        {
#if (ARKRTOS_USE_PAGING_COW == 1)
            if(la_pg_pair_ref_down(pa) != 0u)
            {
                /* 还有别的空间指着这一对：只减计数，帧留在池子里。 */
                s_pg_pair_pa[space][i] = 0u;
                continue;
            }
#endif
            if(arkrtos_port_paging_frame_free(pa, 2u) != 0)
            {
                if(rc == 0)
                {
                    rc = -4;    /* 第一处拒绝如实上报，不继续假装 */
                }
            }
            else
            {
                s_pg_pair_pa[space][i] = 0u;
            }
        }
#if (ARKRTOS_USE_PAGING_SWAP == 1)
        else if(s_pg_pair_slot[space][i] != 0u)
        {
            /* 换出去的对没有帧可还，但槽是它占着的：一起放掉，否则「空间
             * 回收」之后槽永远泄漏，跑几轮就再也换不出东西。 */
            la_pg_swap_slot_free((uint32)s_pg_pair_slot[space][i] - 1u);
            s_pg_pair_slot[space][i] = 0u;
        }
#endif
    }

    (void)i;
    return rc;
#else
    /* 页级窗口：整块 512 帧一起还；池子那边是 all-or-nothing，拒绝时账本
     * 一个字不改（下次 activate 仍指向同一块帧，比「以为还了其实没还」安全）。 */
    if(s_pg_space_base[space] != 0u)
    {
        if(arkrtos_port_paging_frame_free(s_pg_space_base[space],
                                          LA_PG_WIN_PAGES) != 0)
        {
            return -4;
        }

        s_pg_space_base[space] = 0u;
    }

    (void)i;
    return 0;
#endif
#endif /* ARKRTOS_USE_PAGING_PAGES */
}

#else  /* ARKRTOS_USE_PRIV == 0：没有 TLB 通路 */

int32 arkrtos_port_paging_activate(uint32 space)
{
    (void)space;
    return -1;
}

/** 没有窗口可换：恢复现场前没有要补做的事 */
la_frame_word *la_switch_prepare(la_frame_word *new_frame, la_frame_word *old_frame)
{
    (void)old_frame;
    return new_frame;
}

int32 arkrtos_port_paging_space_release(uint32 space)
{
    (void)space;

    return -1;                           /* 没有 TLB 通路就没有窗口可撤 */
}

#endif /* ARKRTOS_USE_PRIV == 1 */

/** 当前装进 App 窗口的空间号 */
uint32 arkrtos_port_paging_space(void)
{
    return s_pg_app_space;
}

/** 空间号对应的物理帧基址；越界返回 0（不猜一个地址出去） */
uint32 arkrtos_port_paging_space_frame(uint32 space)
{
    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return 0u;
    }

    return la_pg_app_frame(space);
}

/** 板级给了几个地址空间（>= 1） */
uint32 arkrtos_port_paging_space_count(void)
{
    return (uint32)ARKRTOS_PAGING_APPS_MAX;
}

/** App 窗口的 VA 基址：各空间共用同一个 VA，物理侧才按空间换 */
unsigned long arkrtos_port_paging_window_va(void)
{
    return LA_WIN_VA;
}

#if (ARKRTOS_USE_PAGING_ASID == 1)
/**
* @brief 读当前硬件的 CSR.ASID（U-7）
* @return 0..1023
* @details 只读，不改状态。地址空间切换之后用它回报「现在跑在谁的视图里」，
*          这是 ASID 档下判断「切换到底做了没有」的唯一直接读数。
*/
unsigned long arkrtos_port_paging_asid_current(void)
{
    return la_asid_get();
}

/**
* @brief 空间号对应的 ASID（空间 s -> ASID s+1，0 留给内核默认视图）
* @param space 0 .. arkrtos_port_paging_space_count()-1
* @return ASID 值；空间号越界时返回 0（不猜一个别空间的号）
*/
uint32 arkrtos_port_paging_asid_of(uint32 space)
{
    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return 0u;
    }

    return (uint32)LA_PG_ASID_OF(space);
}

/**
* @brief 空间的窗口条目落在哪一条 STLB way 上
* @param space 0 .. arkrtos_port_paging_space_count()-1
* @return way 号；越界返回 0
* @details ASID 档下每个空间占一条独立 way，所以「两个空间的窗口条目并存」
*          这件事在硬件上是看得见的（不同的 way）；关档时全部挤在 way 0，
*          切换必须重写条目。
*/
uint32 arkrtos_port_paging_window_way(uint32 space)
{
    if(space >= (uint32)ARKRTOS_PAGING_APPS_MAX)
    {
        return 0u;
    }

    return LA_PG_WIN_WAY_OF(space);
}

/**
* @brief 只写一次 CSR.ASID 并返回换之前的值（诊断用，U-7b）
* @param asid 目标 ASID（只取低 10 位）
* @return 换之前的 CSR.ASID
* @details 与 activate() 的差别只有一条但很要紧：activate 会读回校验、缺
*          什么补什么，所以拿它测「条目还在不在」测不出来 —— 它会当场把
*          缺的补上。这个函数只做一次 csrwr：不记账、不补铺、不改
*          s_pg_app_space，调用方负责换回去。生产路径不该用它。
*/
unsigned long arkrtos_port_paging_asid_raw_swap(unsigned long asid)
{
    return la_asid_swap(asid);
}

/**
* @brief 按 VA 让翻译失效：`invtlb` op=3，不看 ASID、global 条目不动
* @param va 要失效的虚拟地址
* @details 这就是 U-7 里那个「会连带打掉别的空间同 VA 条目」的操作。留着
*          它不是给生产路径用的，而是给 pmap asidinval 做对照 —— 「op=6 是
*          定向的」这句话只有跟 op=3 的连带行为摆在一起才算证据。
*/
void arkrtos_port_paging_inval_va(unsigned long va)
{
    la_tlb_inval_page(va);
}

#endif

/**
* @brief 读回一个 VA 当前由哪条 TLB 条目翻译（诊断用）
* @param va     要查的虚拟地址
* @param index  命中条目的绝对号（STLB 0..2047 / MTLB 2048..）
* @param ppn    命中条目的偶页物理基址（TLBELO0 的 PPN）
* @param ps     命中条目的页大小指数（12 = 4 KB，22 = 4 MB）
* @return 1 = 命中；0 = 未命中（此时三个输出参数不被写）
* @details `tlbsrch` 按 TLBEHI.VPPN 查找，命中时把命中条目的 INDEX/PS 写回
*          TLBIDX、把 TLBELO0/1 写回 CSR。未命中时 TLBIDX 的 EHINV 位
*          （bit 31）置 1。这条接口只读，不建映射、不改状态。
*          存在的理由：tlbwr 写完一条条目后，「查找到底命中谁」在 C 层
*          看不见；地址空间切换曾经**静默失效**（写进 space 1 的数据在
*          space 0 里读得到），就是靠它把「写进去了但没生效」和「生效了
*          但命中另一条」分开的。
*/
uint32 arkrtos_port_paging_lookup(unsigned long va, uint32 *index, uint32 *ppn, uint32 *ps)
{
#if (ARKRTOS_USE_PRIV == 1)
    unsigned long idx = 0UL;
    unsigned long lo0 = 0UL;

    LA_CSRW(LA_CSR_TLBEHI, (unsigned long)va);
    __asm__ volatile("tlbsrch" ::: "memory");
    LA_CSRR(LA_CSR_TLBIDX, idx);

    /* TLBSRCH 只写 TLBIDX（INDEX/NE），**不**写 TLBELO；条目内容要用 TLBRD
     * 按 TLBIDX.INDEX 读回。少了这一步，读到的 PPN 会是上一次 tlbwr 留下的
     * 陈旧值 —— 看起来「对上了」，其实什么都没验证。 */
    if(((uint32)idx & 0x80000000u) != 0u)     /* NE：未命中 */
    {
        return 0u;
    }
    __asm__ volatile("tlbrd" ::: "memory");
    LA_CSRR(LA_CSR_TLBIDX, idx);
    LA_CSRR(LA_CSR_TLBELO0, lo0);
    if(((uint32)idx & 0x80000000u) != 0u)     /* 条目无效 */
    {
        return 0u;
    }
    if(((uint32)lo0 & LA_PTE_V) == 0u)
    {
        return 0u;
    }

    if(index != 0)
    {
        *index = (uint32)idx & 0xFFFu;
    }
    if(ppn != 0)
    {
        *ppn = (uint32)(lo0 & ~0xFFFUL);
    }
    if(ps != 0)
    {
        *ps = ((uint32)idx >> 24) & 0x3Fu;
    }
    return 1u;
#else
    (void)va;
    (void)index;
    (void)ppn;
    (void)ps;
    return 0u;
#endif
}

#if (ARKRTOS_USE_PRIV == 1)

/* ------------------------------------------------------------
 * 动态映射（运行期登记，给驱动登记 MMIO 用）
 * @details 静态那四条只顾内核镜像 / App 页 / 两个 UART 页。驱动在板级初始化
 *          时如果要用一个不在那四条里的设备窗口，就必须能往 STLB 里加一条，
 *          这里就是那条路。粒度固定 4 KB：大页要占 MTLB（64 条，靠 tlbwr
 *          确定性写入），那是「每进程页表」那条线的事，不在这条接口里混做。
 *
 *          四条硬约束，全部按「宁可报错」：
 *            1. va/pa 必须 4 KB 对齐，属性只接受 RAM / ROM / PERIPH_RO /
 *               PERIPH_RW。App 页要 ASID 与 PLV3 条目（属 U-1），这里一律
 *               拒绝，而不是拿 PLV0 条目凑一个「看着能跑」的映射。
 *            2. 落在静态跨度里的 VA 一律拒绝：同一 VA 两条条目谁先匹配
 *               取决于表，症状是随机的重填错误。
 *            3. 条目按「偶页 + 奇页」成对写（硬件一条条目管两页）。只登记
 *               一半时另一半保持 V=0 —— 绝不顺手把邻居页也放开。
 *            4. STLB 一组只有 8 路、而 tlbfill 的路号是随机的，所以登记前
 *               先数该组已用条目（静态 4 KB 条目 + 已登记的对），到 8 就
 *               拒绝，而不是等随机覆盖把内核 UART 顶掉。
 * ------------------------------------------------------------ */
/* 动态条目在 MTLB 里的起始偏移：静态三条大页占 2048..2050 */
#define LA_MTLB_DYN_FIRST   3u
#define LA_PG_DYN_PAIRS     8u

typedef struct {
    uint32        used;
    uint32        pair;          /* va 与 va+4 KB 所在的那一对，8 KB 对齐 */
    uint32        pa[2];         /* 每页登记到的物理页基址（冲突判定用） */
    unsigned long lo[2];         /* 0 = 该页不做映射（TLBELO 留 V=0） */
    uint32        mask[2];       /* 该页允许的 mem 位掩码 */
} la_pg_dyn_t;

static la_pg_dyn_t s_pg_dyn[LA_PG_DYN_PAIRS];

/** 这段 VA 是否落在静态跨度里（重叠即算） */
static uint32 la_pg_static_hit(uint32 base, uint32 size)
{
    uint32 i;

    for(i = 0u; i < LA_PG_SPAN_COUNT; i++)
    {
        const la_pg_span_t *p = &s_pg_spans[i];

        if((base < (p->base + p->size)) && (p->base < (base + size)))
        {
            return 1u;
        }
    }

    return 0u;
}

/** mem -> TLBELO；0 表示这条属性不提供动态映射
 *  @note 开 ASID 档时四条都带 G（全局）：动态别名是**内核**的 MMIO 通路
 *        （PLV0），它不属于任何一个 App 空间，绑死在某一个 ASID 上就会出现
 *        「换个空间就 VFS 读不动 / 控制台写不出」这种只在开档后显形的形态。 */
static unsigned long la_pg_dyn_lo(uint32 pa, arkrtos_mpu_mem_t mem)
{
    switch(mem)
    {
    case ARKRTOS_MPU_MEM_RAM:
        return LA_PTE_V | LA_PTE_WE | LA_PTE_CCA(1u) | LA_PTE_PLV(0u) | LA_PG_DYN_G | LA_PTE_PPN(pa);

    case ARKRTOS_MPU_MEM_ROM:
        return LA_PTE_V | LA_PTE_CCA(1u) | LA_PTE_PLV(0u) | LA_PG_DYN_G | LA_PTE_PPN(pa);

    case ARKRTOS_MPU_MEM_PERIPH_RW:
        return LA_PTE_V | LA_PTE_WE | LA_PTE_CCA(0u) | LA_PTE_PLV(0u) | LA_PG_DYN_G | LA_PTE_PPN(pa);

    case ARKRTOS_MPU_MEM_PERIPH_RO:
        return LA_PTE_V | LA_PTE_CCA(0u) | LA_PTE_PLV(0u) | LA_PG_DYN_G | LA_PTE_PPN(pa);

    default:
        return 0UL;
    }
}

/** 属性掩码：RW 的页同时满足 RO 的审计，反过来不行 */
static uint32 la_pg_dyn_mask(arkrtos_mpu_mem_t mem)
{
    if(mem == ARKRTOS_MPU_MEM_PERIPH_RW)
    {
        return LA_PG_BIT(ARKRTOS_MPU_MEM_PERIPH_RO) | LA_PG_BIT(ARKRTOS_MPU_MEM_PERIPH_RW);
    }

    return LA_PG_BIT(mem);
}

/**
* @brief 追加一条动态映射（一页 4 KB）
* @return 0 = 已进 TLB 且可审计（同一页同一属性重复登记也是 0）；
*         -1 = 参数/属性不支持；-2 = 与静态映射重叠；-3 = 动态表满；
*         -5 = 同一 VA 已登记成别的物理页/属性
*/
int32 arkrtos_port_paging_alias(uint32 va, uint32 pa, arkrtos_mpu_mem_t mem)
{
    uint32 pair;
    uint32 half;
    uint32 i;
    uint32 slot = LA_PG_DYN_PAIRS;
    unsigned long lo;

    if(((va & 0xFFFu) != 0u) || ((pa & 0xFFFu) != 0u))
    {
        return -1;                       /* 粒度是 4 KB，不对齐就不猜 */
    }

    lo = la_pg_dyn_lo(pa, mem);
    if(lo == 0UL)
    {
        return -1;                       /* 该属性动态映射不提供 */
    }

    pair = va & ~0x1FFFu;
    half = (va >> 12) & 1u;

    if(la_pg_static_hit(va, 0x1000u) != 0u)
    {
        return -2;
    }

    /* 这一对已经登记过就复用槽位（幂等），否则找一个空槽 */
    for(i = 0u; i < LA_PG_DYN_PAIRS; i++)
    {
        if((s_pg_dyn[i].used != 0u) && (s_pg_dyn[i].pair == pair))
        {
            slot = i;
            break;
        }
    }

    if(slot == LA_PG_DYN_PAIRS)
    {
        for(i = 0u; i < LA_PG_DYN_PAIRS; i++)
        {
            if(s_pg_dyn[i].used == 0u)
            {
                slot = i;
                break;
            }
        }

        if(slot == LA_PG_DYN_PAIRS)
        {
            return -3;
        }

        /* 条目落 MTLB，不与 STLB 抢组；上限就是那 8 个槽位本身 */

        s_pg_dyn[slot].used    = 1u;
        s_pg_dyn[slot].pair    = pair;
        s_pg_dyn[slot].pa[0]   = 0u;
        s_pg_dyn[slot].pa[1]   = 0u;
        s_pg_dyn[slot].lo[0]   = 0UL;
        s_pg_dyn[slot].lo[1]   = 0UL;
        s_pg_dyn[slot].mask[0] = 0u;
        s_pg_dyn[slot].mask[1] = 0u;
    }

    /* 同一 VA 已经登记成别的物理页（或别的属性）时拒绝：静默改绑会让
     * 「我登记过这条」变成一句没有内容的话，也会让已经拿着这个 VA 的
     * 调用方去访问另一块内存 —— 那是错答案，不是重映射。 */
    if(s_pg_dyn[slot].lo[half] != 0UL)
    {
        if((s_pg_dyn[slot].pa[half] != pa) || (s_pg_dyn[slot].lo[half] != lo))
        {
            return -5;
        }

        /* 一字不差的重复登记：幂等 */
        la_tlb_write(pair, 12u, LA_MTLB_INDEX + LA_MTLB_DYN_FIRST + slot,
                     s_pg_dyn[slot].lo[0], s_pg_dyn[slot].lo[1]);
        return 0;
    }

    s_pg_dyn[slot].pa[half]   = pa;
    s_pg_dyn[slot].lo[half]   = lo;
    s_pg_dyn[slot].mask[half] = la_pg_dyn_mask(mem);

    /* 一对页一起写：TLBELO1 的 PA 由硬件推成 LO0 + 2^PS，所以没登记的那
     * 一半必须是 0（V=0、不匹配），绝不能拿「另一页的 PA + 4 KB」凑一条
     * 有效条目把邻居页顺手放开。
     *
     * 用 la_tlb_write（tlbwr）而不是 tlbfill：动态登记是运行期的，走 tlbfill
     * 会随机挑路、有概率把同组的内核 UART 条目顶掉（实测踩到过一次，症状是
     * 登记成功后的下一次控制台输出直接 KERNEL refill）。条目落 MTLB 的
     * 绝对索引，就不会与静态 4 KB 条目抢 STLB 的组。 */
    la_tlb_write(pair, 12u, LA_MTLB_INDEX + LA_MTLB_DYN_FIRST + slot,
                 s_pg_dyn[slot].lo[0], s_pg_dyn[slot].lo[1]);

    return 0;
}

/**
* @brief 撤销一条动态映射（U-15）
* @return 0 = 已撤销；-1 = 未 4 KB 对齐；-2 = 落在静态跨度里；-4 = 没登记过
* @details 动态条目落在 MTLB 的绝对索引上（LA_MTLB_INDEX + LA_MTLB_DYN_FIRST
*          + slot），撤销时按同一个索引 tlbwr 写回一条 V=0 的条目。
*          **但只重写 MTLB 不够**：这个 VA 一旦被访问过，STLB 与 QEMU 的
*          softmmu 缓存里还留着旧翻译，tlbwr 只改 machine TLB，不会回头看
*          STLB（实测症状：look 报 no entry，可经这个 VA 读出来的仍是旧物理
*          页）。所以两半都先 invtlb 再写。静态映射一律拒绝（-2）：那是内核
*          自己的条目，撤掉它下一次取指就 KERNEL refill。
*
*          只清被撤的那一半：一对 8 KB 里另一半还登记着就不能一起丢。两半
*          都空了才把槽位标回空闲，让下一个调用方能用上它 —— 这正是 U-15 缺
*          的那一半能力（「动态映射只增不减」）。 */
int32 arkrtos_port_paging_unalias(uint32 va)
{
    uint32 pair;
    uint32 half;
    uint32 i;
    uint32 slot = LA_PG_DYN_PAIRS;

    if((va & 0xFFFu) != 0u)
    {
        return -1;
    }

    if(la_pg_static_hit(va, 0x1000u) != 0u)
    {
        return -2;
    }

    pair = va & ~0x1FFFu;
    half = (va >> 12) & 1u;

    for(i = 0u; i < LA_PG_DYN_PAIRS; i++)
    {
        if((s_pg_dyn[i].used != 0u) && (s_pg_dyn[i].pair == pair))
        {
            slot = i;
            break;
        }
    }

    if((slot == LA_PG_DYN_PAIRS) || (s_pg_dyn[slot].lo[half] == 0UL))
    {
        return -4;                       /* 本来就没登记过：不猜，报错 */
    }

    s_pg_dyn[slot].pa[half]   = 0u;
    s_pg_dyn[slot].lo[half]   = 0UL;
    s_pg_dyn[slot].mask[half] = 0u;

    if((s_pg_dyn[slot].lo[0] == 0UL) && (s_pg_dyn[slot].lo[1] == 0UL))
    {
        s_pg_dyn[slot].used = 0u;        /* 两半都空了，槽位回收 */
        s_pg_dyn[slot].pair = 0u;
    }

    /* 先让这个 8 KB 对的两半在 STLB / softmmu 里都失效，再写 machine TLB。
     * 顺序不能颠倒：invtlb 是按旧条目的 PS 匹配的，写在后面会查不到旧条目。 */
    la_tlb_inval_page(pair);
    la_tlb_inval_page(pair + 0x1000u);

    /* 剩下的那一半（或 _ ，两半都空时）照原样写回同一条 MTLB 条目：
     * 空的那一半 V=0，不会匹配，也就不会顺手把邻居页放开。 */
    la_tlb_write(pair, 12u, LA_MTLB_INDEX + LA_MTLB_DYN_FIRST + slot,
                 s_pg_dyn[slot].lo[0], s_pg_dyn[slot].lo[1]);

    /* invtlb 在 QEMU 上会连带打掉 App 窗口那条 PS=20 条目（实测：撤销
     * 之后再访问窗口 = KERNEL refill）。窗口内容本来就没变，重写一遍
     * 把它放回原位。 */
    la_pg_assert_window();

    return 0;
}

/**
* @brief 已占用的动态映射槽位数
* @details 只会数 used 标志，不去读 TLB：读回路径（tlbsrch/tlbrd）在
*          撤销之后不一定还能告诉你「槽位空着」，而槽位书是真的。 */
uint32 arkrtos_port_paging_dyn_used(void)
{
    uint32 i;
    uint32 n = 0u;

    for(i = 0u; i < LA_PG_DYN_PAIRS; i++)
    {
        if(s_pg_dyn[i].used != 0u)
        {
            n++;
        }
    }

    return n;
}

#else  /* ARKRTOS_USE_PRIV == 0：没有 TLB 通路，动态映射一律拒绝 */

int32 arkrtos_port_paging_alias(uint32 va, uint32 pa, arkrtos_mpu_mem_t mem)
{
    (void)va;
    (void)pa;
    (void)mem;

    return -1;
}

int32 arkrtos_port_paging_unalias(uint32 va)
{
    (void)va;

    return -1;                           /* 没有 TLB 通路就没有东西可撤 */
}

uint32 arkrtos_port_paging_dyn_used(void)
{
    return 0u;
}

#endif /* ARKRTOS_USE_PRIV == 1 */

/**
* @brief 报告分页通路可用
* @return 0 = 本 port 有分页通路
* @details 本函数**不**建映射：映射由 la_mmu_init() 在 arkrtos_port_irq_init()
*          里建好，而 arkrtos_mpu_module_init() 可能比它更早被调用。在这里
*          读 CRMD.PG 判断「是否已生效」会得到一个与调用时机有关的答案，
*          那不是这条接口要回答的问题。真正建映射失败时 la_mmu_init 之后的
*          首条取指就会 refill 致命，不会静默。
*/
int32 arkrtos_port_paging_init(void)
{
    return (ARKRTOS_USE_PRIV == 1) ? 0 : -1;
}

/**
* @brief 审计一段地址跨度是否被静态映射覆盖
* @param base 起始虚拟地址
* @param size 字节数
* @param mem  期望属性
* @return 0 = 已覆盖且权限满足；-1 = 未覆盖 / 权限不足 / 参数非法
* @details 判定按「整段必须落在单条跨度之内」：跨两条条目的跨度不在这里
*          接受，因为调用方（TCB 窗口）本来就是单块连续内存，跨条目只可能
*          是记录坏了 —— 那种情况下报 -1 才是诚实的。
*/
int32 arkrtos_port_paging_check(unsigned long base, uint32 size, arkrtos_mpu_mem_t mem)
{
    uint32 i;
    unsigned long end;

    if((size == 0u) || (base > (~0UL - (unsigned long)size)))
    {
        return -1;
    }

    end = base + size;

    for(i = 0u; i < LA_PG_SPAN_COUNT; i++)
    {
        const la_pg_span_t *p = &s_pg_spans[i];

        if((base >= p->base) && (end <= (p->base + p->size)))
        {
            return ((p->mem & LA_PG_BIT(mem)) != 0u) ? 0 : -1;
        }
    }

#if (ARKRTOS_USE_PRIV == 1)
    /* 动态登记的页：同一条口径，整段必须落在一页之内 */
    for(i = 0u; i < LA_PG_DYN_PAIRS; i++)
    {
        uint32 h;

        if(s_pg_dyn[i].used == 0u)
        {
            continue;
        }

        for(h = 0u; h < 2u; h++)
        {
            uint32 page = s_pg_dyn[i].pair + (h * 0x1000u);

            if((s_pg_dyn[i].lo[h] != 0UL) && (base >= page) &&
               (end <= (page + 0x1000u)))
            {
                return ((s_pg_dyn[i].mask[h] & LA_PG_BIT(mem)) != 0u) ? 0 : -1;
            }
        }
    }
#endif /* ARKRTOS_USE_PRIV == 1 */

    return -1;
}

/**
* @brief 让一段地址的翻译失效
* @details 静态映射从不撤销：真去 invtlb 会把内核自己的条目打掉，下一次
*          取指就走 TLBRENTRY。所以这里是空操作，而不是「尽力而为」。
*/
void arkrtos_port_paging_flush(uint32 base, uint32 size)
{
    (void)base;
    (void)size;
}

/* ------------------------------------------------------------
 * 4 KB 页帧池（U-3）
 * @details 一块板级给定的物理区间（ARKRTOS_QEMU_FRAME_BASE 起
 *          ARKRTOS_QEMU_FRAME_COUNT 帧），用一张位图记录哪些帧已分配。
 *          这是「帧从哪来」这一层：分配器只管记账与连续区间搜索，
 *          **不**建映射、**不**碰 App 窗口。
 *
 *          三条不猜的规矩：
 *            1. 帧号与地址的换算是 base + i * 4 KB，不做别的解释；
 *            2. 分配必须给出一段**连续**的帧（App 的 2 MB 窗口要一整块），
 *               找不到就返回 -2，不做「只给一部分」；
 *            3. 释放一个没分配过的帧返回 -3 且**一个字节不动** —— 静默
 *               把位图清零会让两个持有者拿到同一帧。
 * ------------------------------------------------------------ */
#if (ARKRTOS_USE_PAGING_FRAMES == 1)

#ifndef ARKRTOS_QEMU_FRAME_BASE
#error "ARKRTOS_USE_PAGING_FRAMES=1 requires ARKRTOS_QEMU_FRAME_BASE from the board"
#endif
#ifndef ARKRTOS_QEMU_FRAME_COUNT
#error "ARKRTOS_USE_PAGING_FRAMES=1 requires ARKRTOS_QEMU_FRAME_COUNT from the board"
#endif
#if ((ARKRTOS_QEMU_FRAME_BASE & 0x7FFFFFu) != 0u)
#error "frame pool base must be 8 MB aligned (the PS=22 identity entry needs it)"
#endif
#if (ARKRTOS_QEMU_FRAME_COUNT == 0u) || (ARKRTOS_QEMU_FRAME_COUNT > 16384u)
#error "frame pool must hold 1..16384 frames (64 MB = eight PS=22 entries)"
#endif

#define LA_FR_BIT_WORDS     ((ARKRTOS_QEMU_FRAME_COUNT + 31u) / 32u)

static uint32 s_fr_bits[LA_FR_BIT_WORDS];
static uint32 s_fr_used;

/** 该帧是否已分配 */
static uint32 la_fr_test(uint32 i)
{
    return (s_fr_bits[i >> 5] >> (i & 31u)) & 1u;
}

/** 标记已分配（调用方保证之前是空闲） */
static void la_fr_mark(uint32 i)
{
    s_fr_bits[i >> 5] |= (1u << (i & 31u));
    s_fr_used++;
}

/** 标记空闲（调用方保证之前是已分配） */
static void la_fr_clear(uint32 i)
{
    s_fr_bits[i >> 5] &= ~(1u << (i & 31u));
    s_fr_used--;
}

/**
* @brief 分配一段连续的 4 KB 页帧
* @param count 需要的帧数（> 0）
* @param p_base 成功时写回首帧的物理基址
* @return 0 = 成功；-1 = 参数非法；-2 = 没有这么长的连续空闲段
* @details 从低帧号往高扫，取第一段满足的 run（first-fit）。不做碎片整理：
*          整理会移动别人正在用的帧，那不是分配器该悄悄做的事。
*/
int32 arkrtos_port_paging_frame_alloc(uint32 count, uint32 *p_base)
{
    uint32 i;
    uint32 run;

    if((count == 0u) || (p_base == 0) || (count > (uint32)ARKRTOS_QEMU_FRAME_COUNT))
    {
        return -1;
    }

    run = 0u;
    for(i = 0u; i < (uint32)ARKRTOS_QEMU_FRAME_COUNT; i++)
    {
        if(la_fr_test(i) == 0u)
        {
            run++;
            if(run == count)
            {
                uint32 first = i + 1u - count;
                uint32 k;

                for(k = first; k <= i; k++)
                {
                    la_fr_mark(k);
                }

                *p_base = ARKRTOS_QEMU_FRAME_BASE + (first * 0x1000u);

                /* 归还（arkrtos_port_paging_frame_free）不擦内容，所以下一次
                 * 从这里拿到的帧可能还带着上一个持有者的数据：按需档第一次
                 * 摸到一对页时依赖「帧是干净的」（见 la_pg_demand_fault），
                 * COW 拆页也会把没写过的部分原样留给新主人 —— 跨进程数据
                 * 泄漏和随机垃圾都是这么来的。
                 * 在唯一的分配出口擦一次，比让每个调用点各自记得可靠。 */
                {
                    uint32 *pz = (uint32 *)(unsigned long)(*p_base);
                    uint32 words = count * (0x1000u / 4u);
                    uint32 w;

                    for(w = 0u; w < words; w++)
                    {
                        pz[w] = 0u;
                    }
                }

                return 0;
            }
        }
        else
        {
            run = 0u;
        }
    }

    return -2;
}

/**
* @brief 归还一段连续 4 KB 页帧
* @param base 首帧物理基址（必须 4 KB 对齐、落在池内）
* @param count 帧数（> 0）
* @return 0 = 已归还；-1 = 不在池内 / 未对齐 / count 越界；
*         -3 = 这段里本来就有没分配过的帧（此时**一帧都不动**）
* @details 「先全部验证再改」：只要有一帧本来空闲，整段拒绝。否则同一个
*          帧会被两个持有者同时以为归自己，那个 bug 只在很久以后显形。
*/
int32 arkrtos_port_paging_frame_free(uint32 base, uint32 count)
{
    uint32 first;
    uint32 k;

    if((count == 0u) || ((base & 0xFFFu) != 0u) ||
       (base < (uint32)ARKRTOS_QEMU_FRAME_BASE))
    {
        return -1;
    }

    first = (base - (uint32)ARKRTOS_QEMU_FRAME_BASE) >> 12;
    if((first >= (uint32)ARKRTOS_QEMU_FRAME_COUNT) ||
       (count > ((uint32)ARKRTOS_QEMU_FRAME_COUNT - first)))
    {
        return -1;
    }

    for(k = first; k < (first + count); k++)
    {
        if(la_fr_test(k) == 0u)
        {
            return -3;
        }
    }

    for(k = first; k < (first + count); k++)
    {
        la_fr_clear(k);
    }

    return 0;
}

/** 帧总数 */
uint32 arkrtos_port_paging_frame_total(void)
{
    return (uint32)ARKRTOS_QEMU_FRAME_COUNT;
}

/** 已分配帧数 */
uint32 arkrtos_port_paging_frame_used(void)
{
    return s_fr_used;
}

#else  /* ARKRTOS_USE_PAGING_FRAMES == 0：没有帧池 */

int32 arkrtos_port_paging_frame_alloc(uint32 count, uint32 *p_base)
{
    (void)count;
    (void)p_base;

    return -1;
}

int32 arkrtos_port_paging_frame_free(uint32 base, uint32 count)
{
    (void)base;
    (void)count;

    return -1;
}

uint32 arkrtos_port_paging_frame_total(void)
{
    return 0u;
}

uint32 arkrtos_port_paging_frame_used(void)
{
    return 0u;
}

#endif /* ARKRTOS_USE_PAGING_FRAMES == 1 */

#endif /* ARKRTOS_USE_PAGING == 1 */

/* ============================================================
 * 中断开关与异常上下文
 * ============================================================ */
uint8 arkrtos_port_in_isr(void)
{
    return (s_in_trap != 0u) ? 1u : 0u;
}

/**
* @brief 从异常帧里取系统调用号
* @details LoongArch 的 `syscall code` 把号码编在指令里（15 位），所以这里
*          从「指令字」解出来，而不是从某个寄存器槽读。
*
*          **注意**: la_trap_c() 在调 SVC_Server() 之前已经把帧里的 ERA 加了 4
*          （syscall 指令占 4 字节），所以此刻 ERA 指向下一条指令，被调用的
*          syscall 在 ERA - 4 处。两条路径（谁先谁后）在文件头注释里写死，
*          改动时两处必须同时改。
*
*          解出的指令若不是 syscall 形式，返回 0xFFFFFFFF：调用方会落到
*          default 分支拒绝这次服务，而不是拿一个看似合法的号去执行。
*/
uint32 arkrtos_port_syscall_num(void *p_exc_ctx)
{
    la_frame_word *frame = (la_frame_word *)p_exc_ctx;
    unsigned long pc;   /* 宽 VA：ERA 可能超过 32 位，截断后按错的地址取指令 */
    uint32 insn;
    uint32 num;

    pc   = frame[LA_FR_ERA];
    insn = *(volatile uint32 *)(unsigned long)(pc - 4u);

    if((insn & 0xFFFF8000u) != LA_INSN_SYSCALL_OP)
    {
        return 0xFFFFFFFFu;
    }

    num = insn & LA_INSN_SYSCALL_NUM;

    return num;
}

unsigned long arkrtos_port_svc_get_arg(void *p_exc_ctx, uint32 idx)
{
    /* Linux ABI 的 mmap 是**六参**（addr/len/prot/flags/fd/offset），而原生
     * SVC 的参数块只有 4 个槽（ARKRTOS_ARCH_SVC_ARG_MAX）。这里在 Linux ABI
     * 档里放宽到 6：trap 帧里 $a0..$a7 本来就在（LA_FR_A0 + 0..7），取第 5/6
     * 个参数不需要改帧布局；原生 SVC 一侧仍然只用 0..3，两侧互不影响。
     * 不放宽的话，开文件映射档时 fd 会读成 0 —— 读成一个"合法但不属于调用方"
     * 的 fd，回 -EBADF 看着像调用方写错，其实是取参被截断（只有上板才看得见）。 */
#if (ARKRTOS_USE_LINUX_ABI == 1)
    if(idx >= 6u)
#else
    if(idx >= ARKRTOS_ARCH_SVC_ARG_MAX)
#endif
    {
        return 0UL;
    }

    return (unsigned long)((la_frame_word *)p_exc_ctx)[LA_FR_A0 + idx];
}

void arkrtos_port_svc_set_ret(void *p_exc_ctx, unsigned long value)
{
    ((la_frame_word *)p_exc_ctx)[LA_FR_A0] = (la_frame_word)value;
}

/**
* @brief 本次 trap 是从哪个特权级进来的（帧里 PRMD 的低两位 = PPLV）
* @details 硬件进异常时把「回到哪个 PLV」写进 PRMD.PPLV，异常处理程序
*          再把它按原样留在 trap 帧里（见 arkrtos_port_swap_frame_bytes 与
*          mprotect 分支对同两位的用法）。所以这里不需要额外记账：帧就是
*          唯一真源。SEC-G08 隔离执行用它证「回调真的在 PLV3 跑过」。
*          帧为空回 0：按内核态报，绝不给一个看起来像用户态的数。
*/
uint32 arkrtos_port_svc_caller_plv(void *p_exc_ctx)
{
    if(p_exc_ctx == 0)
    {
        return 0u;
    }
    return (uint32)(((la_frame_word *)p_exc_ctx)[LA_FR_PRMD] & 3UL);
}

#if (ARKRTOS_USE_LINUX_ABI == 1)
/**
* @brief Linux/LoongArch ABI 的系统调用号（syscall 0 + $a7）
* @details Ark 自己的服务号写在 `syscall` 的 15 位立即数里，Linux 用
*          `syscall 0` 并把号放进 $a7。因此「立即数是否为 0」就是分界，
*          不需要按号段猜，两边也不会撞号。
*/
uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx)
{
    la_frame_word *frame = (la_frame_word *)p_exc_ctx;
    unsigned long pc;   /* 宽 VA：ERA 可能超过 32 位，截断后按错的地址取指令 */
    uint32 insn;

    pc   = frame[LA_FR_ERA];
    insn = *(volatile uint32 *)(unsigned long)(pc - 4u);

    if((insn & 0xFFFF8000u) != LA_INSN_SYSCALL_OP)
    {
        return 0xFFFFFFFFu;
    }
    if((insn & LA_INSN_SYSCALL_NUM) != 0u)
    {
        return 0xFFFFFFFFu;
    }

    return (uint32)frame[LA_FR_A0 + 7u];   /* $a7 = a0 + 7 */
}

void arkrtos_port_svc_set_ret_signed(void *p_exc_ctx, int32 value)
{
    /* 负 errno 必须符号扩展到 64 位：只写低 32 位时程序会把
     * 0x00000000FFFFFFEA 读成一个正数（"成功的假象"）。 */
    ((la_frame_word *)p_exc_ctx)[LA_FR_A0] = (la_frame_word)value;
}

/**
* @brief 把当前系统调用退回重放：ERA 减 4（回到 syscall 指令本身）
* @param p_exc_ctx 系统调用上下文指针
* @return 0 = 已退回；-1 = 参数不可用（一个字节都不动）
* @details 本 port 的阻塞只在异常出口结算：SVC 处理程序内部「置 WAIT +
*          请求切换」之后函数立刻返回，真正的切换发生在 la_trap_c 末尾。
*          于是「睡到事件发生再继续」的系统调用（wait4 阻塞形态）不能靠
*          函数内等待实现，只能让任务醒来后从用户态**重放**同一次调用。
*          帧里的参数寄存器（a0~a3）在内核这一路本来就没被改写，重放读到的
*          就是同一组参数 —— 与 Linux 用 ERESTARTSYS 重启系统调用同一手法。
*/
int32 arkrtos_port_svc_restart(void *p_exc_ctx)
{
    la_frame_word *frame = (la_frame_word *)p_exc_ctx;

    if(frame == 0)
    {
        return -1;
    }
    frame[LA_FR_ERA] -= 4u;     /* syscall 指令占 4 字节；进 SVC 前已经 +4 */
    return 0;
}

/**
* @brief 整份 trap 帧的字节数与整块存取（信号快照用）
* @details 信号不能只存 era/sp/ra/tp：处理函数是普通 C 函数，会把
*          $t0 一类的临时寄存器改成自己的东西，返回后被打断的调用
*          约定就断了（实测症状是恢复后 ld.w 用了一个已经变成 2 的
*          基址）。所以快照必须是整帧。
*          import 唯一不认的是 PRMD 的特权级两位：那一层由当前上下文
*          决定，用户铺的帧不许抬高特权级。
*/
uint32 arkrtos_port_svc_frame_bytes(void)
{
    return (uint32)LA_FR_SIZE;
}

unsigned long arkrtos_port_svc_frame_reserve(void *p_exc_ctx, uint32 bytes)
{
    unsigned long sp_cur;
    unsigned long need = (unsigned long)bytes + 128UL;
    unsigned long fsp;
    unsigned long rstart = 0UL;
    unsigned long rsize_u = 0UL;
    uint32 rsize = 0u;
    unsigned long base;
    unsigned long usp;
    int32 cur;
    int32 on_user = 0;
    la_frame_word *fr = (la_frame_word *)p_exc_ctx;

    /* 任务表是内核全局对象（arkrtos_cfg.h）；本文件在故障转储处已就
     * 地声明过一份，这里同样就地声明，避免为了一个越界检查调整包含层。 */
    extern arkrtos_task_t arkrtos_task_table[];
    extern int32 arkrtos_task_count;

    if(fr == 0)
    {
        return 0UL;
    }

    usp = (unsigned long)fr[LA_FR_SP];
    if((usp == 0UL) || (usp <= (unsigned long)LA_FR_SIZE))
    {
        return 0UL;
    }

    /* 这块内存必须同时让开两样东西：
     *
     *  1) **trap 帧本身**。本 port 的异常入口在换到内核栈之前，就已经在被
     *     打断的那个栈上开了一整帧（LA_FR_SIZE 字节，见 arkrtos_context.S
     *     的 `addi.d $sp, $sp, -LA_FRAME_BYTES`），用户任务的这帧就落在它
     *     自己的用户栈上，即 [usp - LA_FR_SIZE, usp)。信号帧若只按 usp 往下
     *     让，就会和这帧的后半段叠上：snapshot 里被清零的固定区正好盖掉
     *     帧的 FPR 槽，处理函数拿到的浮点寄存器全是 0（实测 -smp 2 上
     *     `[sig] fpu reg seen in handler = 0`，而单核档因为下面的第 2 条
     *     让得更低，从没暴露）。
     *  2) **内核自己的返回链**。没有独立异常栈的核（引导核）跑在用户栈
     *     下面，当前内核 sp 比帧底更低了多少，就得再让多少。判断依据是
     *     「内核 sp 是否落在当前任务的用户数据窗口里」——用任务自己的
     *     ram_start/ram_size，不去猜 stack_bottom：clone 出来的线程把
     *     stack_bottom 记成 0（边界未知），拿它做包含判断会把任意内核 sp
     *     都算成「在任务栈内」。
     *
     * 128 字节是返回链上剩余几次调用还会往下推的余量。 */
    base = usp - (unsigned long)LA_FR_SIZE;

    __asm__ volatile("move %0, $sp" : "=r"(sp_cur));
    cur = arkrtos_current_task_id;
    if((cur > 0) && (cur <= (int32)arkrtos_task_count))
    {
        rstart  = (unsigned long)arkrtos_task_table[cur - 1].ram_start;
        rsize   = (uint32)arkrtos_task_table[cur - 1].ram_size;
        rsize_u = (unsigned long)rsize;
    }

    if((rstart != 0UL) && (rsize != 0u) &&
       (sp_cur >= rstart) && (sp_cur < (rstart + rsize_u)))
    {
        on_user = 1;        /* 内核正跑在用户栈上（没有独立异常栈的核） */
    }

    if((on_user != 0) && (sp_cur != 0UL) && (sp_cur < base))
    {
        base = sp_cur;
    }

    if(base <= need)
    {
        return 0UL;
    }
    fsp = (base - need) & ~15UL;

    /* 不越过用户数据窗口下界：越过去就是踩到窗口外的内存。窗口未知
     * （ram_size == 0）时不额外限制——未知边界不假装知道。 */
    if((rstart != 0UL) && (rsize != 0u) && (fsp < (rstart + 64UL)))
    {
        return 0UL;
    }

    return fsp;
}

/* 帧基址对应的 LASX 槽字偏移：与 arkrtos_context.S 的 ((base+1056)&~31)
 * 同一算式。16 字节对齐的帧基址得 130（mod 32 = 16）或 132（mod 32 = 0）。 */
#if (ARKRTOS_USE_LASX == 1)
static uint32 la_lasx_slot_word(const void *p_frame)
{
    unsigned long base = (unsigned long)p_frame;

    return (uint32)((((base + 1056UL) & ~31UL) - base) >> 3);
}
#endif

void arkrtos_port_svc_frame_export(void *p_exc_ctx, void *p_dst)
{
    la_frame_word *src = (la_frame_word *)p_exc_ctx;
    unsigned long *dst = (unsigned long *)p_dst;
    uint32 i;
#if (ARKRTOS_USE_LASX == 1)
    uint32 slot = la_lasx_slot_word(p_exc_ctx);

    /* 通用/LSX 前缀（字 0..129，字节 0..1039）线性；空隙字 130..131 清 0；
     * LASX 块从源帧槽位搬到快照规范位字 132..259。 */
    for(i = 0u; i < LA_FR_LASX_GAP_WORD; i++)
    {
        dst[i] = (unsigned long)src[i];
    }
    for(i = LA_FR_LASX_GAP_WORD; i < LA_FR_LASX_CANON_WORD; i++)
    {
        dst[i] = 0UL;
    }
    for(i = 0u; i < LA_FR_LASX_WORDS; i++)
    {
        dst[LA_FR_LASX_CANON_WORD + i] = (unsigned long)src[slot + i];
    }
#else
    for(i = 0u; i < LA_FR_WORDS; i++)
    {
        dst[i] = (unsigned long)src[i];
    }
#endif
}

int32 arkrtos_port_svc_frame_import(void *p_exc_ctx, const void *p_src)
{
    la_frame_word *dst = (la_frame_word *)p_exc_ctx;
    const unsigned long *src = (const unsigned long *)p_src;
    la_frame_word keep_plv;
    uint32 i;
#if (ARKRTOS_USE_LASX == 1)
    uint32 slot = la_lasx_slot_word(p_exc_ctx);
#endif

    keep_plv = dst[LA_FR_PRMD] & 3UL;
#if (ARKRTOS_USE_LASX == 1)
    /* 前缀线性；按目标帧基址相位把规范位的 LASX 块写到槽位，其余空隙 /
     * 尾部清 0（目标 mod 32 = 0 时槽占字 132..259，字 130..131 清 0；
     * mod 32 = 16 时槽占字 130..257，字 258..259 清 0）。 */
    for(i = 0u; i < LA_FR_LASX_GAP_WORD; i++)
    {
        dst[i] = (la_frame_word)src[i];
    }
    for(i = LA_FR_LASX_GAP_WORD; i < slot; i++)
    {
        dst[i] = 0UL;
    }
    for(i = 0u; i < LA_FR_LASX_WORDS; i++)
    {
        dst[slot + i] = (la_frame_word)src[LA_FR_LASX_CANON_WORD + i];
    }
    for(i = slot + LA_FR_LASX_WORDS; i < LA_FR_WORDS; i++)
    {
        dst[i] = 0UL;
    }
#else
    for(i = 0u; i < LA_FR_WORDS; i++)
    {
        dst[i] = (la_frame_word)src[i];
    }
#endif
    dst[LA_FR_PRMD] = (dst[LA_FR_PRMD] & ~3UL) | keep_plv;
    return 0;
}

/**
* @brief 读写用户态 trap 帧里的寄存器（信号帧保存/恢复用）
* @details 帧布局见 arkrtos_context.S：era 在 [30]、sp 在 [2]、tp 在 [1]、
*          a0..a7 在 [3..10]；ra 就是 [0] 那格（`.S` 的恢复路径 `ld.d $ra`）。
*          语义编号六个：0 = era、1 = sp、2 = ra、3 = tp、4 = a1、5 = a2
*          （后两个给 SA_SIGINFO 的三参处理函数用）。写 era 不改
*          PRMD：信号处理程序与被打断的代码同处 PLV3，特权级不该被这一层动。
*/
#define LA_UREG_ERA         (0u)
#define LA_UREG_SP          (1u)
#define LA_UREG_RA          (2u)
#define LA_UREG_TP          (3u)
#define LA_UREG_A1          (4u)    /* U-31：SA_SIGINFO 的第二个参数 */
#define LA_UREG_A2          (5u)    /* U-31：SA_SIGINFO 的第三个参数 */

unsigned long arkrtos_port_svc_user_reg(void *p_exc_ctx, uint32 id)
{
    la_frame_word *frame = (la_frame_word *)p_exc_ctx;

    if(frame == 0)
    {
        return 0UL;
    }
    switch(id)
    {
    case LA_UREG_ERA: return (unsigned long)frame[LA_FR_ERA];
    case LA_UREG_SP:  return (unsigned long)frame[LA_FR_SP];
    case LA_UREG_RA:  return (unsigned long)frame[LA_FR_RA];
    case LA_UREG_TP:  return (unsigned long)frame[LA_FR_TP];
    case LA_UREG_A1:  return (unsigned long)frame[LA_FR_A0 + 1u];
    case LA_UREG_A2:  return (unsigned long)frame[LA_FR_A0 + 2u];
    default:          return 0UL;
    }
}

int32 arkrtos_port_svc_set_user_reg(void *p_exc_ctx, uint32 id,
                                    unsigned long value)
{
    la_frame_word *frame = (la_frame_word *)p_exc_ctx;

    if(frame == 0)
    {
        return -1;
    }
    switch(id)
    {
    case LA_UREG_ERA: frame[LA_FR_ERA] = (la_frame_word)value; return 0;
    case LA_UREG_SP:  frame[LA_FR_SP]  = (la_frame_word)value; return 0;
    case LA_UREG_RA:  frame[LA_FR_RA]  = (la_frame_word)value; return 0;
    case LA_UREG_TP:  frame[LA_FR_TP]  = (la_frame_word)value; return 0;
    case LA_UREG_A1:  frame[LA_FR_A0 + 1u] = (la_frame_word)value; return 0;
    case LA_UREG_A2:  frame[LA_FR_A0 + 2u] = (la_frame_word)value; return 0;
    default:          return -1;
    }
}

/**
* @brief 把当前任务的 trap 帧改写成「新镜像的第一条指令」（execve 落地）
* @details 帧布局见 arkrtos_context.S 文件头：ERA 在 [30]、PRMD 在 [31]、
*          sp 在 [2]、tp 在 [1]、a0..a7 在 [3..10]。这张帧就是 la_trap_c
*          返回给 eentry 恢复的那一张，所以改完之后 ertn 直接跳进新镜像，
*          中间不再经过任何用户态代码。
*
*          入口必须在 App 窗口内：窗口外的地址一恢复就会从别处取指，
*          那是「跑起来了但跑的不是这个文件」——宁可拒绝。
*
*          写代码之后必须 dbar + ibar：新镜像的指令刚刚由内核写进同一个
*          VA（execve 是**就地覆盖**，这些地址的旧指令很可能还在 I-cache 里）。
*          QEMU 会按页作废翻译块，看不出差别；真机上省掉这两条就是
*          「跑了旧程序的半截」。
*/
int32 arkrtos_port_svc_exec_frame(void *p_exc_ctx, unsigned long entry,
                                  unsigned long sp, unsigned long tp)
{
    la_frame_word *frame = (la_frame_word *)p_exc_ctx;
    uint32 i;

    if((frame == 0) || (entry == 0UL) || ((entry & 3UL) != 0UL) || (sp == 0UL))
    {
        return -1;
    }
    if((entry < LA_WIN_VA) ||
       (entry >= (LA_WIN_VA + (unsigned long)ARKRTOS_QEMU_APP_SIZE)))
    {
        return -1;
    }

    for(i = LA_FR_A0; i < (LA_FR_A0 + 8u); i++)
    {
        frame[i] = 0UL;
    }
    frame[LA_FR_RA]   = 0UL;
    frame[LA_FR_SP]   = (la_frame_word)sp;
    frame[LA_FR_TP]   = (la_frame_word)tp;
    frame[LA_FR_ERA]  = (la_frame_word)entry;
    frame[LA_FR_PRMD] = (frame[LA_FR_PRMD] & 3UL) | (unsigned long)LA_PRMD_INIT;

    __asm__ volatile("dbar 0" ::: "memory");
    __asm__ volatile("ibar 0" ::: "memory");
    return 0;
}
#endif

void arkrtos_port_disable_irq(void)
{
    uint32 mask = LA_CRMD_IE;

    __asm__ volatile("csrxchg $zero, %0, 0x0" : : "r"(mask) : "memory");
}

void arkrtos_port_enable_irq(void)
{
    uint32 mask = LA_CRMD_IE;

    /* **异常内部不允许开中断。** LoongArch 的 ERA/PRMD 只有一份、没有嵌套
     * 栈：在异常处理程序里把 CRMD.IE 打开，节拍连接进来就成了嵌套异常，
     * 而嵌套异常的出口一旦发生任务切换（s_switch_pending 可能是外层刚刚
     * 置上的），外层处理程序的 C 栈帧就再也回不去了 —— 它那句
     * `s_in_trap--` 永远执行不到，于是 s_in_trap 永久漏 1。之后**所有**
     * 任务上下文的切换请求都被当成「在中断里」而只置 pending：
     * `arkrtos_task_wait_internal()` 会把任务标成 WAIT、挂进延时链，然后
     * 立刻返回（0 拍），要等下一拍节拍在异常出口才真的切走。实测症状是
     * A 任务的等待 0 拍就返回、SVC 读到的毫秒比本地读数大 500 ms。
     *
     * 异常返回时 PRMD.PIE 会按被打断时的状态恢复，所以这里不做事才是对的：
     * 该开的中断由 ertn 负责开。 */
    if(s_in_trap != 0u)
    {
        return;
    }

    __asm__ volatile("csrxchg %0, %0, 0x0" : "+r"(mask) : : "memory");
}

/**
* @brief 进入临界区，返回进入前的 CRMD
* @details 与 RISC-V 版「一次读改写」同一口径：先 csrrd 读旧值，再
*          csrxchg 清 IE。csrxchg 的 rd 同时是新值来源，不能一次搞定两者，
*          所以这里是两条指令 —— 它们之间若来中断也不改变语义：临界区
*          的调用方随后会发现自己拿到的 state 里 IE=1，退出时会重新打开。
*/
uint32 arkrtos_port_enter_critical(void)
{
    uint32 old = la_crmd_read();
    uint32 mask = LA_CRMD_IE;

    __asm__ volatile("csrxchg $zero, %0, 0x0" : : "r"(mask) : "memory");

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

    if((state & LA_CRMD_IE) != 0u)
    {
        arkrtos_port_enable_irq();
    }
}

/**
* @brief 请求一次任务切换
* @details 两种落点：
*          - 在异常处理程序里调用：只置 s_switch_pending，由 la_trap_c()
*            的出口结算（等价于 RISC-V 那次软中断，但不需要真的再进一次
*            trap）——绝不能在 trap 里就地 ertn 换栈，那会把异常处理程序
*            自己丢掉；
*          - 在任务上下文里调用：交给汇编的就地切换路径，构造同格式帧后
*            ertn（见 arkrtos_context.S）。
*          门闩未打开时两种落点都退化为「什么都不做」。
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

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    {
        uint32 cpu = arkrtos_port_cpu_id();

        if(cpu != 0u)
        {
            /* 次核在任务上下文里要求换任务：绝不能用就地切换那条汇编路。
             * 它的静态切换栈是**一份**（la_switch_stack_top）、窗口与
             * s_pg_commit 也是单核状态，两核同时走进去就是互相踩栈。
             * 改发一次 syscall 进本核异常入口，由 la_smp_trap_c 的 SYS
             * 分支识别这个标志后直接换帧。代价是一次异常往返，好处是
             * 从动态栈换到本核静态栈这件事仍然只由那条被验证过的路径做。 */
            s_resched_trap_cpu[cpu] = 1u;
            __asm__ volatile("syscall 0" ::: "memory");
            return;
        }
    }
#endif

    {
        /* 声明在 .S 里，避免 C 侧为它生成 prologue/epilogue。 */
        extern void arkrtos_port_switch_task_inline(void);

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
 * 上下文层
 * ============================================================ */

/* LoongArch 没有 PSP/CONTROL 这组寄存器，这三个接口保留是为了满足 HAL 的
 * 完整声明。线程级特权走下面的 arkrtos_port_set_thread_priv()：它不是
 * CPU 寄存器，而是「下一个帧的 PRMD.PPLV」。 */
void arkrtos_port_set_psp(uint32 val)
{
    (void)val;
}

#if (ARKRTOS_USE_TASK_SWAP == 1)
/* ---- 任务热切换的端口层（LA64） -------------------------------------
 * 帧格式见 la64/arkrtos_context.S 的文件头（256 字节 / 32 个 64 位字），
 * ERA 在 [30]、PRMD 在 [31]，a0..a7 在 [3..10]。恢复路径是
 * 「la_trap_c 的返回值」——没有 PSP 可挪，所以 activate 把新帧记在
 * s_la_swap_frame 里，由 la_trap_c 在 SVC_Server 返回之后取走。
 *
 * 帧里必须改的四个位置：
 *   ERA  <- 新入口
 *   SP   <- 新块里的栈顶（不能留旧值：整块拷贝后 sp 槽里还是旧块地址）
 *   RA   <- 0（新 main 返回即跳 0，与新建任务同一口径）
 *   PRMD <- 保留 PPLV[1:0]（回到哪个特权级），置 PIE[2]（ertn 后 IE=1）
 * a0..a7 清零；tp/fp/s0-s8 保留原值。
 * ------------------------------------------------------------------- */
static la_frame_word *s_la_swap_frame = 0;

uint32 arkrtos_port_swap_frame_bytes(const void *p_exc_ctx, uint32 avail)
{
    const la_frame_word *p_frame = (const la_frame_word *)p_exc_ctx;
    unsigned long era;
    unsigned long plv;

    /* LoongArch 的帧同样是软件造的定长结构，没有第二种形状：avail 只做一次
     * 记录（放不下的情形由内核的边界检查兜住），判据看 ERA 与 PRMD。 */
    (void)avail;
    if(p_frame == 0)
    {
        return 0u;
    }
    era = p_frame[LA_FR_ERA];
    plv = p_frame[LA_FR_PRMD] & 3UL;
    if((era == 0UL) || ((era & 3UL) != 0UL))
    {
        return 0u;
    }
    /* PRMD.PPLV 只能是 0（PLV0 内核）或 3（PLV3 App）：其余值说明这不是一份
     * ertn 能用的帧，拒绝而不是猜。 */
    if((plv != 0UL) && (plv != 3UL))
    {
        return 0u;
    }
    return (uint32)LA_FR_SIZE;
}

void arkrtos_port_swap_rewrite(void *p_exc_ctx, uint32 entry)
{
    la_frame_word *p_frame = (la_frame_word *)p_exc_ctx;
    uint32 i;

    for(i = LA_FR_A0; i < (LA_FR_A0 + 8u); i++)
    {
        p_frame[i] = 0UL;
    }

    p_frame[LA_FR_RA]   = 0UL;
    p_frame[LA_FR_SP]   = (unsigned long)p_frame + (unsigned long)LA_FR_SIZE;
    p_frame[LA_FR_ERA]  = (unsigned long)entry;
    p_frame[LA_FR_PRMD] = (p_frame[LA_FR_PRMD] & 3UL) | (unsigned long)LA_PRMD_INIT;
}

void arkrtos_port_swap_activate(void *p_old_ctx, void *p_new_ctx)
{
    (void)p_old_ctx;
    s_la_swap_frame = (la_frame_word *)p_new_ctx;
}
#endif /* ARKRTOS_USE_TASK_SWAP == 1 */

uint32 arkrtos_port_get_control(void)
{
    return 0u;
}

void arkrtos_port_set_control(uint32 val)
{
    (void)val;
}

/**
* @brief 记录下一个任务的特权级（由 arkrtos_sched_activate 每次切换时调用）
* @param is_priv 1 = 内核任务（PLV0），0 = App（PLV3）
* @details 这里**不能**直接写 CRMD.PLV：本函数在 sched_activate() 内部被
*          调用，此刻还不知道要恢复哪个帧；而 ertn 恢复特权级只认帧里的
*          PRMD.PPLV。所以只记下来，由拿帧的一方用 LA_PRIV_APPLY 补写。
*/
void arkrtos_port_set_thread_priv(uint32 is_priv)
{
#if (ARKRTOS_USE_PRIV == 1)
    s_next_pplv = (is_priv != 0u) ? 0u : 3u;
#else
    (void)is_priv;
#endif
}

/**
* @brief 构造任务初始 trap 帧
* @param stack_top 栈顶（高地址）
* @param entry     任务入口
* @return 帧指针（存入 task->stack_ptr）
* @details 帧格式与 arkrtos_context.S 完全一致。任务第一次被恢复时会走
*          「eentry 的恢复半段」：ERA←entry、PRMD←LA_PRMD_INIT（PIE=1、
*          PPLV=0，值为 0x4）、
*          sp←stack_top，然后 ertn 跳进任务，此时 CRMD.IE 已经打开。
*          ra 置 0：任务函数返回就等于跳到 0 取指，会立刻进致命异常，
*          与 Cortex-M 版（LR=0）同一处理口径。
*/
unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*entry)(void))
{
    la_frame_word *frame;
    uint32 i;
    unsigned long top;

    top   = stack_top & ~0xFUL;
    frame = (la_frame_word *)(unsigned long)(top - LA_FR_SIZE);

    for(i = 0u; i < LA_FR_WORDS; i++)
    {
        frame[i] = 0u;
    }

    /* ra 指向「入口返回」的回收入口：入口函数真的返回时按自我结束收尸，
     * 而不是跳到地址 0 报一个和野指针同形的 INE(era=0)。 */
    frame[LA_FR_RA]   = (unsigned long)arkrtos_task_entry_return;
    frame[LA_FR_SP]   = top;
    frame[LA_FR_ERA]  = (unsigned long)entry;
    frame[LA_FR_PRMD] = LA_PRMD_INIT;

    return (unsigned long)frame;
}

#if (ARKRTOS_USE_ELF_TLS == 1)
/**
* @brief 把初始栈帧里的 TP（$r2）写成给定值
* @param stack_ptr arkrtos_port_stack_init() 返回的帧指针
* @param tp        TLS 块起始地址
* @details 帧偏移 8 就是上下文里保存 $tp 的那一格（见
*          arkrtos_context.S 顶上的帧表）；第一次 ertn 进用户态时由
*          `ld.d $tp, ...` 还原。装载器在 PT_TLS 存在时调用这里，于是
*          程序第一句就可能读到的 __thread 变量已经是真值。
*          关档时本函数整段不编译：默认镜像与符号表逐字节不变。
*/
void arkrtos_port_task_set_tp(unsigned long stack_ptr, unsigned long tp)
{
    la_frame_word *frame = (la_frame_word *)stack_ptr;

    if(frame == 0)
    {
        return;
    }

    frame[LA_FR_TP] = tp;
}
#endif /* ARKRTOS_USE_ELF_TLS */

/* ============================================================
 * 定时器层
 * ============================================================ */
uint32 arkrtos_port_get_system_clock(void)
{
    return ARKRTOS_PORT_RDTIME_HZ;
}

uint32 arkrtos_port_get_timer_counter(void)
{
    return la_rdtime();
}

uint32 arkrtos_port_get_timer_reload(void)
{
    return 0xFFFFFFFFu;
}

#if (ARKRTOS_USE_RDTIME_MS == 1)
/* ============================================================
 * 毫秒钟（T138）
 * ------------------------------------------------------------
 * arkrtos_kernel_get_time() 的 LA64 实现：读自由运行的 64 位 rdtime，
 * 减去 arkrtos_port_irq_init() 抓取的 epoch，再除以每毫秒的计数
 * （ARKRTOS_PORT_RDTIME_HZ / 1000 = 100000）。它不读
 * arkrtos_kernel_tick、不依赖中断或节拍，因此陷入处理与关中断期间
 * 照样前进（旧 tick 换算在这些窗口里停走）。
 * ============================================================ */
static unsigned long long s_rdtime_epoch;
static uint32 s_rdtime_epoch_valid;

#if ((ARKRTOS_PORT_RDTIME_HZ % 1000u) != 0u)
#error "ARKRTOS_PORT_RDTIME_HZ must be a multiple of 1000 to derive 1 ms from rdtime"
#endif

uint32 arkrtos_port_get_time_ms(void)
{
    unsigned long long now;

    if(s_rdtime_epoch_valid == 0u)
    {
        return 0u;
    }
    now = la_rdtime64();
    return (uint32)((now - s_rdtime_epoch) /
                    (unsigned long long)(ARKRTOS_PORT_RDTIME_HZ / 1000u));
}
#endif /* ARKRTOS_USE_RDTIME_MS */

/* ============================================================
 * LS7A RTC（T148）：板载实时时钟 → Unix 纪元毫秒
 * ------------------------------------------------------------
 * QEMU loongarch virt 的 rtc@100d0100（compatible "loongson,ls7a-rtc"）。
 * 寄存器（QEMU hw/rtc/ls7a_rtc.c：4 字节 MMIO、小端；页由
 * la_mmu_fill_static 的 MTLB +28 映射）：
 *   0x40 SYS_RTCCTRL  —— bit13 RTCEN、bit11 TOYEN、bit8 EO
 *   0x2C SYS_TOYREAD0 —— [31:26] 月(1..12) [25:21] 日 [20:16] 时
 *                         [15:10] 分 [9:4] 秒 [3:0] 毫秒（QEMU 不填）
 *   0x30 SYS_TOYREAD1 —— 自 1900 起的年数（2027 → 127）
 * 只读 TOY（墙钟），不碰匹配/闹钟寄存器。TOY 是 UTC（QEMU 默认 base=utc；
 * 这里没有时区库，不做本地时换算 —— 边界记在文档里）。
 * 返回 0 = 读到合法时刻并换算成 Unix 毫秒；-1 = 读数不合法（没开 TOY、
 * 月份/日期越界、年份不合理）—— 调用方据此保持「无 RTC」口径，绝不把
 * 垃圾值当成墙钟。
 * ============================================================ */
#define LA_RTC_OFF_CTRL         (0x40u)
#define LA_RTC_OFF_TOYREAD0     (0x2Cu)
#define LA_RTC_OFF_TOYREAD1     (0x30u)
/* RTCEN(bit13) | TOYEN(bit11) | EO(bit8)：QEMU 里 toy_enabled = TOYEN && EO，
 * 只置 TOYEN 不置 EO 读数恒为 0。 */
#define LA_RTC_CTRL_EN          ((1u << 13) | (1u << 11) | (1u << 8))

static uint32 la_rtc_rd32(unsigned long off)
{
    return *(volatile uint32 *)(unsigned long)(ARKRTOS_QEMU_RTC_BASE + off);
}

static void la_rtc_wr32(unsigned long off, uint32 v)
{
    *(volatile uint32 *)(unsigned long)(ARKRTOS_QEMU_RTC_BASE + off) = v;
}

/* 公历日期 → 自 1970-01-01 起的天数（Howard Hinnant 的 days_from_civil
 * 纯算术版本；内核里没有 libc 的 timegm）。 */
static long long la_days_from_civil(long long y, long long m, long long d)
{
    long long era;
    long long yoe;
    long long doy;
    long long doe;

    y -= (m <= 2) ? 1 : 0;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m + ((m > 2) ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

int32 arkrtos_port_rtc_epoch_ms(unsigned long long *p_utc_ms)
{
    uint32 ctl;
    uint32 r0;
    uint32 r1;
    uint32 mon;
    uint32 day;
    uint32 hour;
    uint32 min;
    uint32 sec;
    long long year;
    long long days;
    unsigned long long ms;

    if(p_utc_ms == 0)
    {
        return -1;
    }
    ctl = la_rtc_rd32(LA_RTC_OFF_CTRL);
    la_rtc_wr32(LA_RTC_OFF_CTRL, ctl | LA_RTC_CTRL_EN);
    r0 = la_rtc_rd32(LA_RTC_OFF_TOYREAD0);
    r1 = la_rtc_rd32(LA_RTC_OFF_TOYREAD1);

    mon  = (r0 >> 26) & 0x3Fu;
    day  = (r0 >> 21) & 0x1Fu;
    hour = (r0 >> 16) & 0x1Fu;
    min  = (r0 >> 10) & 0x3Fu;
    sec  = (r0 >> 4)  & 0x3Fu;

    if((mon == 0u) || (mon > 12u) || (day == 0u) || (day > 31u) ||
       (hour > 23u) || (min > 59u) || (sec > 59u) || (r1 > 1000u))
    {
        return -1;
    }
    year = 1900LL + (long long)r1;
    days = la_days_from_civil(year, (long long)mon, (long long)day);
    if(days < 0)
    {
        return -1;
    }
    ms = (unsigned long long)days * 86400000ull
       + (unsigned long long)(hour * 3600u + min * 60u + sec) * 1000ull;
    *p_utc_ms = ms;
    return 0;
}

/* ============================================================
 * 周期级时间基准（rdtime）
 * ------------------------------------------------------------
 * LoongArch 上「周期计数器」只有一个来源：rdtime（读的就是 CSR 0x40 =
 * TID，稳定计数器低 32 位）。所谓 rdcntvl.w 是它的助记符别名，**不是**另
 * 一条按核频走的 TSC —— 所以这里没有「两条不同源的计数」可校准，频率就是
 * 板级常量 ARKRTOS_PORT_RDTIME_HZ（QEMU virt 实测 100 MHz）。
 *
 * 两个实测踩到的坑，写在这里免得下次重踩：
 *   ① 本工具链的 binutils 不认 rdcntvl.w 助记符（"no match insn"），
 *      只能写 rdtime.d（或用同样编码的 csrrd rd, 0x40）；
 *   ② csrrd rd, 0x40 在 QEMU 上读回来**不动**（实测：两次读之间夹 200 次
 *      加法，值不变），于是 arkrtos_rt_counter_alive() 判「计数器不走」，
 *      rt show 只会报"cycle counter unavailable"。改成 rdtime.d 之后
 *      同一条判活立刻就过了 —— 内核其它地方本来就用 rdtime，保持同源。
 *
 * 所以 cyccnt_init() 不做校准（没有第二个源可对），只把频率置成常量；
 * cycle_clock_measured() 返回 0，读数页据此标 [board constant]。
 * RTSTAT 关闭时本段不产生任何代码。
 * ============================================================ */
#if (ARKRTOS_USE_RTSTAT == 1)

static uint32 s_cycle_hz;              /* 实测的 TSC 频率；0 = 未校准 */

static uint32 la_tsc_read(void)
{
    /* 直接复用内核那一条 rdtime 读数：同一条计数器，同一个 32 位截断口径。
     * 不走 csrrd 0x40 的原因见上面 ① ② 两条实测。 */
    return la_rdtime();
}

int32 arkrtos_port_cyccnt_init(void)
{
    /* LoongArch 只有一条稳定计数器：rdtime 读的就是它（CSR 0x40 = TID），
     * 频率是板级常量 ARKRTOS_PORT_RDTIME_HZ（QEMU virt 实测 100 MHz）。
     * 不存在「核频计数与已知时基不同源」的问题，所以不需要校准，也就
     * 不用在开机时空转 10 ms、不用 64 位除法。 */
    s_cycle_hz = ARKRTOS_PORT_RDTIME_HZ;
    return 0;
}

uint32 arkrtos_port_get_cyccnt(void)
{
    return la_tsc_read();
}

uint32 arkrtos_port_get_cycle_clock(void)
{
    return s_cycle_hz;
}

int32 arkrtos_port_cycle_clock_measured(void)
{
    /* 频率来自板级常量（rdtime 的固定频率），不是量出来的。 */
    return 0;
}

#else  /* RTSTAT == 0：保留原来的「不可用」桩，零体积 */

int32 arkrtos_port_cyccnt_init(void)
{
    return -1;
}

uint32 arkrtos_port_get_cyccnt(void)
{
    return 0u;
}

#endif /* ARKRTOS_USE_RTSTAT */

#if (ARKRTOS_USE_TICKLESS == 1)
/* TCFG 是周期定时器，TVAL 会重载，单看它分不清"睡满"与"刚重载"。
 * 所以编程时留一个 rdtime 快照，按两个时钟的频率比把经过的时间折成
 * TCFG 计数。rdtime 与 TCFG 都是板级常量频率，比值是整数。 */
static uint32 s_sleep_time;

uint32 arkrtos_port_timer_sleep_max(void)
{
    /* TCFG.InitVal 只有 [31:2] 共 30 位可用。 */
    return 0x3FFFFFFFu;
}

uint32 arkrtos_port_timer_elapsed_counts(uint32 programmed)
{
    uint32 dt = (uint32)(la_rdtime() - s_sleep_time);
    unsigned long long c;

    if(dt == 0u)
    {
        return 1u;
    }

    c = ((unsigned long long)dt * (unsigned long long)ARKRTOS_PORT_TIMER_HZ) /
        (unsigned long long)ARKRTOS_PORT_RDTIME_HZ;

    (void)programmed;
    return (c == 0ull) ? 1u : (uint32)c;
}
#endif /* ARKRTOS_USE_TICKLESS */

/**
* @brief 启动节拍定时器
* @param tick_period_us 节拍周期（微秒）
* @details TCFG 是自动重装的周期定时器（Periodic 位），硬件负这个责，
*          异常处理里只需要清 TICLR 并调内核节拍处理。
*          定时器中断的使能位（ECFG.LIE[11]）也在这里才放行 —— 与 RISC-V
*          版同一顺序：irq_init() 只开全局中断，节拍在调度数据结构就绪后
*          才允许进来。
*/
void arkrtos_port_start_timer(uint32 tick_period_us)
{
    la_tcfg_write(la_us_to_counts(tick_period_us));

    {
        uint32 mask = LA_ECFG_LIE_TIMER;

        __asm__ volatile("csrxchg %0, %0, 0x4" : "+r"(mask) : : "memory");
    }
}

/* tickless 用：直接给计数，不做微秒换算（避免 n * TICK_PERIOD_US 丢相位）。 */
void arkrtos_port_start_timer_counts(uint32 counts)
{
    if(counts == 0u)
    {
        counts = 1u;
    }

#if (ARKRTOS_USE_TICKLESS == 1)
    /* 与 la_tcfg_write 紧挨着取快照：两者之间只差几条指令。 */
    s_sleep_time = la_rdtime();
#endif
    la_tcfg_write(counts);

    {
        uint32 mask = LA_ECFG_LIE_TIMER;

        __asm__ volatile("csrxchg %0, %0, 0x4" : "+r"(mask) : : "memory");
    }
}

/* TCFG 没有「计到过 0」这样的粘滞标志：周期定时器只是按 InitVal 重装。
 * 返回 0 让上层按「提前唤醒」处理（结果仍正确，只是少省一次睡）。 */
uint32 arkrtos_port_timer_countflag_take(void)
{
    return 0u;
}

void arkrtos_port_delay_us(uint32 us)
{
    uint32 start = la_rdtime();
    uint32 factor = ARKRTOS_PORT_RDTIME_HZ / 1000000u;
    uint32 wait;

    /* 溢出保护必须按「每微秒多少计数」算，不能写死一个常数：
     * 早先写死 42949（= 2^32/100000），在 RDTIME_HZ=100 MHz 下把
     * 阈值缩小了一千倍 —— 任何超过 42.9 ms 的延时都会被夹成
     * 0xFFFFFFFF 个计数，也就是 42.9 秒（实测 500 ms 的 App 延时
     * 变成 42.9 s，看起来像「任务卡死」）。 */
    if(factor == 0u)
    {
        factor = 1u;
    }

    wait = (us > (0xFFFFFFFFu / factor)) ? 0xFFFFFFFFu : (us * factor);

    while((uint32)(la_rdtime() - start) < wait)
    {
        /* 忙等：这段时间刻意不睡，语义与 ARM 版一致 */
    }
}

/* ============================================================
 * 异常分发
 * ============================================================ */

/* 切换路径环形日志：只在致命异常转储里读，正常路径上只是几条 store，
 * 不打印、不死等，因此不会像打印探针那样把时序搅乱（那会让 bug 躲起来）。 */
extern volatile uint32 arkrtos_ready_heal_cnt;
extern volatile uint32 arkrtos_ready_heal_g;
extern volatile uint32 arkrtos_ready_heal_word;
extern volatile uint32 arkrtos_ready_heal_bit;
extern volatile uint32 arkrtos_ready_heal_head;
extern volatile uint32 arkrtos_ready_heal_total;

/* 每条 8 个字：next / 旧帧 / 新帧 / 切换后 cur_id / 目标切换前 status /
 * 目标切换前 ready_next / 目标帧里的 ERA 槽 / 目标帧里的 SP 槽。
 * 前六个字段是「死任务被重新调度」这类脱钩现场的自证材料；后两个是给
 * 「resume 之后跳到一个非代码地址」这条致命异常准备的：只要目标帧的
 * ERA 槽不是一个代码地址（或者 SP 槽等于该任务的栈顶 —— 那是
 * arkrtos_port_stack_init 才会写的形状），就能当场认出「resume 用的不是
 * 一份真正的保存帧」。 */
#define LA_SWP_FIELDS   8u
uint32 s_swp_log[LA_SWP_FIELDS * 16u];
/* 任务表是内核全局对象（arkrtos_cfg.h），port 层就地声明，
 * 不为一条诊断日志给公共头文件拉依赖。 */
extern arkrtos_task_t arkrtos_task_table[];
extern int32 arkrtos_task_count;
extern volatile uint32 arkrtos_kill_ret_cnt;
uint32 s_swp_pos = 0u;
uint32 s_swp_enter = 0u;
uint32 s_swp_exit = 0u;
uint32 s_swp_bogus = 0u;         /* 被栈帧合法性闸门拦下的次数 */
uint32 s_swp_bogus_next = 0u;    /* 最近一次被拦下的栈指针 */
uint32 s_swp_bogus_cur = 0u;     /* 拦下时的当前任务号 */
uint32 s_swp_bogus_era = 0u;     /* 被取指地址闸门拦下的次数（目标帧 ERA 非 4 对齐） */

/* 内核 RAM 窗（与 example 的链接脚本一致）：所有任务的栈都在这里，
 * 帧指针不可能落在窗外，落在窗外就只可能是越界读出来的垃圾。
 * 上限取 RAM 末端（CHIP_RAM_BASE + CHIP_RAM_SIZE）：T123 把 RAM 从 8 MB
 * 扩到 16 MB 后栈顶到 0x01400000，写死 0x00B00000 会把栈落在其上的任务
 * 帧全判成野指针、切换原地不动（实测：Boot A 起一直停在 idle 的 WFI，
 * 串口只到 paging on 那一行）。 */
#define LA_FRAME_MIN    0x00300000u
#define LA_FRAME_MAX    (CHIP_RAM_BASE + CHIP_RAM_SIZE)

/**
* @brief 就地切换的 C 半段（由 arkrtos_context.S 的立即切换路径调用）
* @param frame 刚构造好的当前帧
* @return 要恢复的帧；不需要切换时原样返回
* @note 这里还有一道栈帧合法性闸门：next_sp 必须落在内核 RAM 窗内且按
*       16 字节对齐，否则拒绝切换并计数（不拿野指针去 ld.d）。
*/
la_frame_word *la_switch_inline(la_frame_word *frame)
{
    int32 next;
    unsigned long next_sp;

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 就地切换是「任务上下文里直接换栈」的唯一路径，它同样会读全局就绪
     * 位图、写任务表，所以必须与 trap 入口那道内核锁互斥——否则两颗核
     * 会在同一个窗口里选出同一个任务。
     *
     * 这一层锁是**路径自己的**，不是任务的内核嵌套深度（任务上下文本来
     * 就不算在内核里）。切走时 arkrtos_smp_sym_switch_out() 会把它一并记到
     * 旧任务名下（switch_out 内部已经减掉了这一层，见 arkrtos_smp_symmetric.c），
     * 所以这里不需要再补偿；恢复任务那一步用 switch_in_task（不加回入口层）。 */
    uint32 sym_bkl_here = 0u;
#endif

#if (ARKRTOS_USE_PRIV == 1)
    /* 本任务的 PLV：activate() 会把 s_next_pplv 改成「目标任务」的值，
     * 而不切换（或切换被闸门拦下）时活在 ARM 上的仍然是本任务本身，
     * 它的帧必须按本任务的特权级回落，否则一个 App 任务会被降成 PLV0。 */
    uint32 self_pplv = s_next_pplv;
#endif

    s_swp_enter++;

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    (void)arkrtos_smp_bkl_enter();
    sym_bkl_here = 1u;
#endif

    next = arkrtos_sched_is_switching();
    if(next < 0)
    {
        s_swp_exit++;
        s_pg_commit = 0u;
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
        if(sym_bkl_here != 0u)
        {
            arkrtos_smp_bkl_leave();
        }
#endif
        return frame;
    }

    {
        /* 切换目标的「切换前」状态，必须在 activate 改它之前取 */
        uint32 i  = (s_swp_pos & 15u) * LA_SWP_FIELDS;
        uint32 st = 0u;
        uint32 rd = 0u;

        if((next > 0) && (next <= (int32)arkrtos_task_count))
        {
            st = (uint32)arkrtos_task_table[next - 1].status;
            rd = (uint32)arkrtos_task_table[next - 1].ready_next;
        }

        next_sp = arkrtos_sched_activate(next, (unsigned long)frame);

        s_swp_log[i + 0u] = (uint32)next;
        s_swp_log[i + 1u] = (uint32)(unsigned long)frame;
        s_swp_log[i + 2u] = (uint32)next_sp;
        s_swp_log[i + 3u] = (uint32)arkrtos_current_task_id;
        s_swp_log[i + 4u] = st;
        s_swp_log[i + 5u] = rd;
        s_swp_pos++;
    }
    s_swp_exit++;

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    if(sym_bkl_here != 0u)
    {
        if(arkrtos_smp_bkl_depth() != 0u)
        {
            /* 没换人：activate 没有走到 switch_out，本路径那一层还拿着 */
            arkrtos_smp_bkl_leave();
        }
        /* 换成了：switch_out 已经放掉全部并把「任务自己的深度」记给旧任务，
         * 本路径临时那一层它已经减掉了，这里不再补偿。 */
    }
#endif

    if(next_sp != 0u)
    {
        /* 栈帧合法性闸门：任务的栈全部落在内核 RAM 窗内、且按 16 字节对齐
         * （arkrtos_port_stack_init 就是按 16 对齐造的帧）。内核侧已经有
         * 任务号越界检查，这里是架构层的最后一道：宁可原地不切，
         * 也不要拿一个野指针去 ld.d —— 那会变成一条没有任何线索的访存异常。 */
        /* 合法窗有两个：内核 RAM 窗，以及 App 页窗（App 任务的帧落在
         * 它自己的 PLV3 页里 —— 内核对那页同样可读写）。 */
        if((((next_sp < LA_FRAME_MIN) || (next_sp >= LA_FRAME_MAX)) &&
            (LA_FRAME_IN_APP(next_sp) == 0)) ||
           ((next_sp & 0xFu) != 0u))
        {
            s_swp_bogus++;
            s_swp_bogus_next = (uint32)next_sp;
            s_swp_bogus_cur  = (uint32)arkrtos_current_task_id;
            s_pg_commit = 0u;
#if (ARKRTOS_USE_PRIV == 1)
            s_next_pplv = self_pplv;       /* 没切走：恢复本任务的特权级 */
#endif
            return frame;
        }
        {
            la_frame_word *next_frame = (la_frame_word *)(unsigned long)next_sp;

            /* 真正的切换点。这里**只置 commit**，不碰目标帧：
             *
             * 目标帧落在它自己空间的页里，而此刻窗口还是被换下任务的 ——
             * 读它的 ERA 会读到别人的页（闸门形同虚设），写它的 PRMD 会写进
             * 别人的栈。两件事都挪到 la_switch_prepare，那里 sp 已经换到
             * 内核静态栈、窗口也已经装好（见那边的 ①②③）。
             * 不切换（next_sp == 0）时不动自己的帧，也不置 commit。 */
            s_pg_commit = 1u;

            return next_frame;
        }
    }

#if (ARKRTOS_USE_PRIV == 1)
    s_next_pplv = self_pplv;           /* next_sp == 0：原地继续本任务 */
#endif
    s_pg_commit = 0u;
    return frame;
}

/**
* @brief 就地切换在 ertn 之前的最后一步（由 arkrtos_context.S 调用）
* @details 就地切换路径的 C 栈在 ertn 之后就被丢弃（ERA 指向
*          arkrtos_port_switch_task_inline 的返回地址），所以新任务头上
*          "把内核锁拿回它被换下时的深度"必须在这里完成，不能等回到 C。
*          只在真的换了帧（s_pg_commit）时调：没换人时本核仍是原任务，
*          它的锁深度没动过。
*/
void la_switch_inline_finish(void)
{
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    if(s_pg_commit != 0u)
    {
        arkrtos_smp_sym_switch_in_task(arkrtos_current_task_id);
    }
#endif
}

/**
* @brief 致命异常时把出错上下文的寄存器打出来
* @details ERA/ESTAT/BADI 只说明「在哪条指令、什么类型的错」，要定位「为什么」
*          还得看出错那一刻的通用寄存器。帧指针由 eentry 传进 la_trap_c，
*          这里直接从帧里取，不必再读硬件寄存器（那几个早被本函数改掉了）。
*          本函数只在致命路径上调用，不影响正常路径的性能与时序。
* @param frame 出错上下文保存的帧
*/
static void la_fatal_dump(la_frame_word *frame)
{
    uint32 i;

    arkrtos_board_puts(" frame@");
    arkrtos_board_puthex((uint32)(unsigned long)frame);
    arkrtos_board_puts("\n");
    for(i = 0u; i < LA_FR_GPR_WORDS; i++)
    {
        if((i & 3u) == 0u)
        {
            arkrtos_board_puts("  [");
            arkrtos_board_puthex(i * 8u);
            arkrtos_board_puts("] ");
        }
        arkrtos_board_puthex((uint32)frame[i]);
        arkrtos_board_puts((i & 3u) == 3u ? "\n" : " ");
    }

    /* 故障帧归属判定：这一帧是不是某个任务的「初始帧槽」（栈顶 - 0x100）？
     * 只有 arkrtos_port_stack_init() 会造出 sp 槽 == 栈顶、ra 槽 == 0 的帧。
     * 命中这两个条件就说明「被 resume 的是一份初始帧 / 被当成初始帧用的
     * 旧内存」，而不是一次真正的现场保存。 */
    {
        int32 t;
        uint32 fa = (uint32)(unsigned long)frame;

        for(t = 0; t < arkrtos_task_count; t++)
        {
            uint32 bot = (uint32)(unsigned long)arkrtos_task_table[t].stack_bottom;
            uint32 top = arkrtos_task_table[t].stack_top;

            if((fa >= bot) && (fa < top))
            {
                arkrtos_board_puts(" frame owner=task ");
                arkrtos_board_putu((uint32)t + 1u);
                arkrtos_board_puts(" bottom=");
                arkrtos_board_puthex(bot);
                arkrtos_board_puts(" top=");
                arkrtos_board_puthex(top);
                arkrtos_board_puts(" is_init_slot=");
                arkrtos_board_puthex((fa == (top - 0x100u)) ? 1u : 0u);
                arkrtos_board_puts(" ra0=");
                arkrtos_board_puthex((frame[LA_FR_RA] == 0u) ? 1u : 0u);
                arkrtos_board_puts(" sp_is_top=");
                arkrtos_board_puthex((frame[LA_FR_SP] == top) ? 1u : 0u);
                arkrtos_board_puts("\n");
                break;
            }
        }
        if(t >= arkrtos_task_count)
        {
            arkrtos_board_puts(" frame owner=none (outside every task stack)\n");
        }
    }

    /* 最近若干次切换：next / 旧帧 / 返回的新帧 / 切换后的当前任务 id。
     * next_sp == 0xffffffff 表示调度器交回一个非法栈指针。 */
    arkrtos_board_puts(" enter=");
    arkrtos_board_puthex(s_swp_enter);
    arkrtos_board_puts(" exit=");
    arkrtos_board_puthex(s_swp_exit);
    arkrtos_board_puts(" pos=");
    arkrtos_board_puthex(s_swp_pos);
    arkrtos_board_puts("\n");
    arkrtos_board_puts(" switch-log (next frame new_sp cur_id st rd target-era target-sp, newest last):\n");
    {
        uint32 k;

        uint32 total = (s_swp_pos < 16u) ? s_swp_pos : 16u;

        for(k = 0u; k < total; k++)
        {
            /* 从最旧的一条开始：写指针前方 total 条就是全部有效记录 */
            uint32 i = ((s_swp_pos - total + k) & 15u) * LA_SWP_FIELDS;

            arkrtos_board_puts("  ");
            arkrtos_board_puthex(s_swp_log[i + 0u]);
            arkrtos_board_puts(" ");
            arkrtos_board_puthex(s_swp_log[i + 1u]);
            arkrtos_board_puts(" ");
            arkrtos_board_puthex(s_swp_log[i + 2u]);
            arkrtos_board_puts(" ");
            arkrtos_board_puthex(s_swp_log[i + 3u]);
            arkrtos_board_puts(" st=");
            arkrtos_board_puthex(s_swp_log[i + 4u]);
            arkrtos_board_puts(" rd=");
            arkrtos_board_puthex(s_swp_log[i + 5u]);
            arkrtos_board_puts(" era=");
            arkrtos_board_puthex(s_swp_log[i + 6u]);
            arkrtos_board_puts(" sp=");
            arkrtos_board_puthex(s_swp_log[i + 7u]);
            arkrtos_board_puts("\n");
        }
    }

    /* 内核就绪位图自愈现场：非 0 说明「位图有位、桶头为空」这类脱钩真的发生过 */
    arkrtos_board_puts(" heal=");
    arkrtos_board_puthex(arkrtos_ready_heal_cnt);
    arkrtos_board_puts(" heal_g=");
    arkrtos_board_puthex(arkrtos_ready_heal_g);
    arkrtos_board_puts(" heal_word=");
    arkrtos_board_puthex(arkrtos_ready_heal_word);
    arkrtos_board_puts(" heal_bit=");
    arkrtos_board_puthex(arkrtos_ready_heal_bit);
    arkrtos_board_puts(" heal_head=");
    arkrtos_board_puthex(arkrtos_ready_heal_head);
    arkrtos_board_puts(" heal_total=");
    arkrtos_board_puthex(arkrtos_ready_heal_total);
    /* 自杀死任务从 SWITCH_TASK 里返回的次数：非 0 说明有一条任务入口
     * 已经 return 到 ra=0（那正是本类致命异常的形状）。 */
    arkrtos_board_puts(" kill_ret=");
    arkrtos_board_puthex(arkrtos_kill_ret_cnt);
    /* 任务表快照：致命异常时真正需要的是「谁还在就绪集里、它的栈指针指向
     * 哪」。status 与 ready_next 分开打，是因为「INVALID 但仍挂在就绪链上」
     * 这种组合本身就是脱钩现场。只在致命路径执行，正常路径零成本。 */
    arkrtos_board_puts("\n task table (id: status prio/base ready_next entry stack_ptr):\n");
    {
        int32 t;

        for(t = 0; t < arkrtos_task_count; t++)
        {
            arkrtos_board_puts("  ");
            arkrtos_board_putu((uint32)t + 1u);
            arkrtos_board_puts(": ");
            arkrtos_board_puthex((uint32)arkrtos_task_table[t].status);
            arkrtos_board_puts(" ");
            arkrtos_board_putu((uint32)arkrtos_task_table[t].priority);
            arkrtos_board_puts("/");
            arkrtos_board_putu((uint32)arkrtos_task_table[t].base_priority);
            arkrtos_board_puts(" ");
            arkrtos_board_puthex((uint32)arkrtos_task_table[t].ready_next);
            arkrtos_board_puts(" ");
            arkrtos_board_puthex((uint32)(unsigned long)arkrtos_task_table[t].entry);
            arkrtos_board_puts(" ");
            arkrtos_board_puthex(arkrtos_task_table[t].stack_ptr);
            /* 栈底守卫字：不是 0xed01 就说明有东西冲到这块栈底以下（或它自己
             * 故意写坏了，比如 stack guard 演示任务）。相邻栈是 .bss 里紧挨着
             * 分配的，所以「谁的守卫坏了」直接指认越界者。 */
            arkrtos_board_puts(" guard=");
            arkrtos_board_puthex((uint32)(unsigned long)
                                 arkrtos_task_table[t].stack_bottom[0]);
            arkrtos_board_puts("\n");
        }
    }

    arkrtos_board_puts("\n bogus=");
    arkrtos_board_puthex(s_swp_bogus);
    arkrtos_board_puts(" bogus_next=");
    arkrtos_board_puthex(s_swp_bogus_next);
    arkrtos_board_puts(" bogus_cur=");
    arkrtos_board_puthex(s_swp_bogus_cur);
    arkrtos_board_puts(" bogus_era=");
    arkrtos_board_puthex(s_swp_bogus_era);
    arkrtos_board_puts("\n");
}

/**
* @brief App（PLV3）故障的统一收尾：记录 → 交内核恢复 → 不返回
* @details 与 RISC-V 的 arkrtos_port_fault_dispatch() 同一语义：
*          内核的 arkrtos_cpu_fault_handler() 负责计数、按崩溃策略
*          决定「重建栈帧重启」还是「禁用该 App」，并返回下一个要跑的
*          帧；本函数只负责把它恢复起来。
*          帧在这里已经是内核态产物（可能是重建后的新帧），不再回到
*          出错的那条指令。
*/
static int32 la_fault_sig_from_ecode(uint32 ecode)
{
    /* Linux 语义（T131）：特权指令 → SIGILL(4)；断点 → SIGTRAP(5)；
     * 其余（PPI/PIL/PIS/PIF/PME/ADEF/ALE/BCE…）→ SIGSEGV(11)。 */
    if(ecode == LA_ESTAT_ECODE_IPE)
    {
        return 4;
    }
    if(ecode == 0xCu)
    {
        return 5;
    }
    return 11;
}

static void la_fault_recover(uint32 ecode)
{
    unsigned long next;
    int32 tid = arkrtos_current_task_id;

#if ((ARKRTOS_USE_PAGING == 1) && (ARKRTOS_USE_ELF == 1))
    /* 用户态（ELF 装载）任务：按 Linux 默认动作终止并记信号号，
     * 不重建栈帧重启（T131：重启会在已重定位的内存上重跑 ld.so 入口）。 */
    if((tid > 0) && (arkrtos_task_table[tid - 1].is_priv == 0u))
    {
        next = arkrtos_cpu_fault_kill_sig(ARKRTOS_FAULT_MEMFAULT,
                                          la_fault_sig_from_ecode(ecode));
    }
    else
#endif
    {
        (void)tid;
        next = arkrtos_cpu_fault_handler(ARKRTOS_FAULT_MEMFAULT);
    }

    if(next != 0u)
    {
        /* 空间与 PRMD 都交给 arkrtos_port_resume_task 里的 la_switch_prepare：
         * 本函数的调用者可能正跑在被换下任务的 App 栈上（故障就是在那里发生的），
         * 在这里换窗口会把调用者自己的栈撤掉。置 commit 就是告诉 prepare
         * 「这次是真的切到别人了」。 */
        s_pg_commit = 1u;
        /* 从这里开始不再算「在异常里」：resume_task 只做换窗口 + 恢复 + ertn */
        s_in_trap = 0u;
        arkrtos_port_resume_task(next);
    }

    /* 连一个可恢复的任务都选不出来：明确停机，不假装恢复过。 */
    arkrtos_board_puts("[LA64U] no recoverable task -> halt\n");
    arkrtos_port_fatal_report(0xFEE1u);
    for(;;)
    {
        __asm__ volatile("idle 0" ::: "memory");
    }
}

static void la_puts_addr64(const char *tag, unsigned long v);

/**
* @brief 从 eentry 抓到的 App 故障（PPI / IPE / 其它）
* @param frame eentry 压好的帧（在 App 自己的栈上）
* @param ecode ESTAT.Ecode
* @note 不返回。调用者（arkrtos_context.S 的 la_app_fault_switch）已经先把
*       sp 换到静态故障栈 la_fault_stack：本函数末尾会走
*       arkrtos_task_recover_pending() -> arkrtos_task_stack_init()，那一步
*       把**整个任务栈**重填一遍，若还跑在 App 栈上，自己的 C 帧就被抹掉
*       （RV32 移植踩过，见 c05f1a6）。帧本身（frame 参数）仍在 App 栈上，
*       所以下面要先把要用的字段取成局部量。
*/
void la_app_fault_c(la_frame_word *frame, uint32 ecode)
{
    unsigned long badv = 0ul;
    /* 先把要打的东西取成局部量：后面 arkrtos_cpu_fault_handler() 会重建
     * 本任务的整个栈（含这个帧所在的位置），事后再读 frame[...] 就是读垃圾。 */
    unsigned long era_val = frame[LA_FR_ERA];
    uint32 pplv_val = (uint32)(frame[LA_FR_PRMD] & 3UL);

    LA_CSRR(LA_CSR_BADV, badv);

    if(ecode == LA_ESTAT_ECODE_PPI)
    {
        la_cnt_ppi++;
    }
    else if(ecode == LA_ESTAT_ECODE_IPE)
    {
        la_cnt_ipe++;
    }
    else
    {
        la_cnt_other++;
    }

    arkrtos_board_puts("[LA64U] app fault ecode=");
    arkrtos_board_putu(ecode);
    arkrtos_board_puts("(");
    arkrtos_board_puts(la_ecode_name(ecode));
    arkrtos_board_puts(") badv=");
    arkrtos_board_puthex((uint32)badv);
    arkrtos_board_puts(" era=");
    arkrtos_board_puthex((uint32)era_val);
    arkrtos_board_puts(" plv=");
    arkrtos_board_putu(pplv_val);
    arkrtos_board_puts("\n");

    /* 宽 VA 诊断：puthex 只吃 uint32；高 32 位为 0 时不打，默认档输出不变。 */
    if((badv >> 32) != 0ul)
    {
        la_puts_addr64("[LA64U]   full badv=", badv);
        arkrtos_board_puts("\n");
    }
    if((era_val >> 32) != 0ul)
    {
        la_puts_addr64("[LA64U]   full era=", era_val);
        arkrtos_board_puts("\n");
    }

    la_fault_recover(ecode);
}

/* 宽 VA 诊断：puthex 只吃 uint32，地址超过 32 位时补一行全宽读数。
 * 高 32 位为 0 时什么都不打 ⇒ 默认档输出与以前逐字符相同。 */
static void la_puts_addr64(const char *tag, unsigned long v)
{
    if((v >> 32) == 0ul)
    {
        return;
    }
    arkrtos_board_puts(tag);
    arkrtos_board_puthex((uint32)(v >> 32));
    arkrtos_board_puts("_");
    arkrtos_board_puthex((uint32)v);
}

/**
* @brief TLB 重填的处理（由 arkrtos_context.S 的 tlb_refill_entry 调入）
* @details 硬件进这条入口时：不保存任何通用寄存器、CRMD.DA=1、PG=0、
*          PLV=0、IE=0，出错的信息只在 TLBRBADV / TLBRERA / TLBRPRMD 里。
*          所以入口第一件事是换到静态故障栈（被打断的 sp 本身就可能是坏的）。
*
*          两种来源必须分开：
*            - TLBRPRMD.PPLV != 0：App 摸了未映射地址 ⇒ 正常保护，记一条并恢复；
*            - PPLV == 0：内核自己摸了未映射地址 ⇒ 移植 bug，直接停机，
*              绝不能拿「重启任务」把它掩掉（那会让 bug 变成随机重启）。
*
*          **恢复时必须写 TLBRERA/TLBRPRMD**：ertn 看到 TLBRERA.ISTLBR=1 就
*          走重填的返回分支，只认这对镜像 CSR，并把 CRMD.DA 清 0、PG 置 1。
*          写错了的症状是「ertn 回到出错的那条指令」——无限重填。
*/
void la_refill_c(void)
{
    unsigned long tlbrera = 0ul;
    unsigned long tlbrprmd = 0ul;
    unsigned long tlbrbadv = 0ul;

    LA_CSRR(LA_CSR_TLBRERA, tlbrera);
    LA_CSRR(LA_CSR_TLBRPRMD, tlbrprmd);
    LA_CSRR(LA_CSR_TLBRBADV, tlbrbadv);

    if((tlbrprmd & 3UL) == 0UL)
    {
        arkrtos_board_puts("[LA64U] KERNEL refill (plv0) badv=");
        arkrtos_board_puthex((uint32)tlbrbadv);
        arkrtos_board_puts(" era=");
        arkrtos_board_puthex((uint32)(tlbrera & ~3UL));
        arkrtos_board_puts(" -> fatal\n");
        la_puts_addr64("[LA64U]   full badv=", tlbrbadv);
        arkrtos_board_puts("\n");
        la_puts_addr64("[LA64U]   full era=", tlbrera & ~3UL);
        arkrtos_board_puts("\n");
        arkrtos_port_fatal_report((uint32)tlbrbadv);
        for(;;)
        {
            __asm__ volatile("idle 0" ::: "memory");
        }
    }

    la_cnt_refill++;
    arkrtos_board_puts("[LA64U] tlb refill badv=");
    arkrtos_board_puthex((uint32)tlbrbadv);
    arkrtos_board_puts(" era=");
    arkrtos_board_puthex((uint32)(tlbrera & ~3UL));
    arkrtos_board_puts(" plv=");
    arkrtos_board_putu((uint32)(tlbrprmd & 3UL));
    arkrtos_board_puts("\n");

    /* 重填也是「在异常里」：开着这个标志，恢复路径里的临界区退出不会真的
     * 把 CRMD.IE 打开（否则节拍会嵌进故障处理里）。 */
    s_in_trap = 1u;
    s_switch_pending = 0u;

    {
        unsigned long next = arkrtos_cpu_fault_handler(ARKRTOS_FAULT_MEMFAULT);

        if(next != 0u)
        {
            la_frame_word *next_frame = (la_frame_word *)(unsigned long)next;

            /* 窗口在 resume_task 里装（见 .S）：这条路径的 sp 就是出事那条
             * 指令的栈，多数时候还在 App 窗口里，这里换窗口等于把调用者的
             * 栈换走。PRMD 由 prepare 在装好窗口之后写。 */
            s_pg_commit = 1u;

            LA_CSRW(LA_CSR_TLBRERA, ((unsigned long)next_frame[LA_FR_ERA] & ~3UL) | 1UL);
            LA_CSRW(LA_CSR_TLBRPRMD, (unsigned long)next_frame[LA_FR_PRMD]);

            s_in_trap = 0u;
            arkrtos_port_resume_task(next);
        }
    }

    arkrtos_board_puts("[LA64U] refill: no recoverable task -> halt\n");
    arkrtos_port_fatal_report(0xFEE2u);
    for(;;)
    {
        __asm__ volatile("idle 0" ::: "memory");
    }
}

#if (ARKRTOS_USE_PAGING_DEMAND == 1)
/**
* @brief refill 入口在按需档下的 C 入口（由 arkrtos_context.S 调入）
* @return 1 = 条目已装好，汇编侧恢复被打断的全部寄存器后 ertn 回原指令；
*         0 = 不是这一档能处理的（调用方落回 la_refill_c，那条不返回）
* @details 与 la_refill_c() 的关键差别：**它要回到出错的那条指令**。
*          la_refill_c() 的出口只有「换到另一个任务」和「停机」两种，
*          所以它不需要、也从来没有保存过通用寄存器；按需缺页必须回到原
*          指令重试，因此保存/恢复放在汇编入口里（见 arkrtos_context.S
*          的 tlb_refill_entry），这里只负责装条目。
*
*          TLBRERA / TLBRPRMD 一个字都不碰：ertn 会按 TLBRERA.ISTLBR=1
*          回到 era 并把 CRMD.DA/PG 恢复成分页态。
*/
int32 la_refill_demand_c(void)
{
    unsigned long tlbrbadv = 0ul;
    int32 rc;
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    uint32 took = 0u;

    /* 两核可以同时缺页，而 s_pg_pair_pa 与帧池是**全局**结构：没有互斥就是
     * 两份 refill 同时改同一张表。内核锁是现成的，且 bkl_depth() 带 owner
     * 判据 —— 内核里（copy_to_user）出缺页时本核已持锁，这里不会再拿一次，
     * 因此不会自死锁。 */
    if(arkrtos_smp_bkl_depth() == 0u)
    {
        (void)arkrtos_smp_bkl_enter();
        took = 1u;
    }
#endif

    LA_CSRR(LA_CSR_TLBRBADV, tlbrbadv);

    rc = la_pg_demand_fault(tlbrbadv);

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 先放锁再走原来的报错/杀任务路径：那条路径会改调度状态、打印、甚至
     * 换帧，不该在锁里做（它自己也可能被别的核要求互斥）。 */
    if(took != 0u)
    {
        arkrtos_smp_bkl_leave();
    }
#endif

    if(rc != 0)
    {
        return 1;
    }

    la_refill_c();                  /* 不返回：原来的报错 / 杀任务路径 */
    return 0;
}
#endif /* ARKRTOS_USE_PAGING_DEMAND == 1 */

/**
* @brief 异常码的短名（只用于打印，不参与判定）
*/
static const char *la_ecode_name(uint32 ecode)
{
    switch(ecode)
    {
        case 1u:  return "PIL:page-invalid-load";
        case 2u:  return "PIS:page-invalid-store";
        case 3u:  return "PIF:page-invalid-fetch";
        case 7u:  return "PPI:privilege";
        case 8u:  return "ADEM:misalign";
        case 9u:  return "ALE:align";
        case 12u: return "BRK:breakpoint";
        case 13u: return "INE:insn-not-exist";
        case 14u: return "IPE:privileged-insn";
        case 15u: return "FPD:fpu-disabled";
        default:  return "other";
    }
}

#if ((ARKRTOS_USE_PAGING_MPROTECT == 1) || (ARKRTOS_USE_PAGING_COW == 1))
/**
* @brief 写类故障（PIS/PME）的统一处置：mprotect 判据在 COW 之前
* @param ecode   异常码（只有 2 = PIS「写无效页」与 4 = PME「写只读页」归这里管）
* @param estat   ESTAT 原值（PLV0 致命路径打印用）
* @param p_frame 入: 当前帧；出: 若已换成别的任务的帧则改写
* @return 0 = 不归这里管（调用方继续走 App 故障/致命路径）
*         1 = 已就地处置（COW 已复制 / 任务已被摘掉但帧未换），出口按原帧结算
*         2 = 任务已被摘掉且帧已换成别的任务
* @details **引导核与次核共用这一份判据**。次核原来没有 COW 分支，后果是
*          fork 出来的子进程在次核上写自己的 COW 页时直接致命停机
*          （2026-12-07 实测 estat=40000 ecode=0x4，badi 解出 st.w）。
*          一处实现、两份入口 —— 两条 trap 路径各写一份必然慢慢分叉，
*          而分叉出来的错误只在「任务恰好被分到另一颗核」时出现。
*
*          顺带纠正一处易误读的地方：LoongArch 把「写只读页」报成两种码，
*          V=0 是 PIS(2)、V=1 且 WE=0 是 PME(4)。COW 条目是后者 ——
*          只认 2 会把它当成越权写打进致命路径。
*
*          mprotect 的违规写**必须排在 COW 前面判**：只读条目上的一次写，若
*          那是 mprotect 要的只读，交给 COW 就等于把一次明确的拒绝变成一次
*          悄悄成功的复制。处置按 Linux 的默认动作：终止该任务（SIGSEGV 语义），
*          **不重启** —— 重启会回到同一条违规指令上，成为无限重启。
*
* @note 本函数**不碰 s_pg_commit**：那是「引导核 la_switch_prepare 的交接
*       暗号」，只有引导核的 la_trap_c 出口会消费它；次核走的是
*       arkrtos_smp_sched_prepare 装窗口。次核若在这里置位，会在自己放锁
*       之后被引导核的下一次出口误读成「我也换了帧」。由调用方按返回值置位。
*/
static int32 la_write_fault_handle(uint32 ecode, uint32 estat, la_frame_word **p_frame)
{
    (void)estat;
    (void)p_frame;

    /* 只认这两种码：PIL/PIF 是取指/读数故障，不归这里。 */
    if((ecode != 2u) && (ecode != 4u))
    {
        return 0;
    }

#if (ARKRTOS_USE_PAGING_MPROTECT == 1)
    if(la_pg_mprotect_hit(la_badv_read()) != 0u)
    {
        if(((*p_frame)[LA_FR_PRMD] & 3UL) != 0UL)
        {
            unsigned long next;

            s_pg_mp_faults++;
            arkrtos_board_puts("[LA64U] mprotect violation badv=");
            arkrtos_board_puthex((uint32)la_badv_read());
            arkrtos_board_puts(" era=");
            arkrtos_board_puthex((uint32)(*p_frame)[LA_FR_ERA]);
            arkrtos_board_puts(" tid=");
            arkrtos_board_putu((uint32)arkrtos_current_task_id);
            arkrtos_board_puts(" -> kill task\n");

            next = arkrtos_cpu_fault_kill(ARKRTOS_FAULT_MEMFAULT);
            if(next != 0u)
            {
                *p_frame = (la_frame_word *)(unsigned long)next;
                return 2;
            }
            return 1;
        }

        /* PLV0（内核经窗口写只读页）不适用「终止任务」：那会把一次内核路径
         * 的越权写变成「用户程序被杀死」。这里明确停机并写清楚，不装作处理过。 */
        arkrtos_board_puts("[LA64U] mprotect violation from PLV0 badv=");
        arkrtos_board_puthex((uint32)la_badv_read());
        arkrtos_board_puts(" -> fatal (kernel wrote a read-only page)\n");
        arkrtos_port_fatal_report(estat);
        la_fatal_dump(*p_frame);
        for(;;)
        {
            __asm__ volatile("idle 0" ::: "memory");
        }
    }
#endif

#if (ARKRTOS_USE_PAGING_COW == 1)
    /* 写时复制：只读条目上的写先交给 COW 复制一次。PLV0 与 PLV3 都走这里 ——
     * 内核经窗口写（copy_to_user）落在共享页上时是同一条故障，不拦就会停机。
     * 处理成功后 ERA 没有前进，ertn 自然回到出错的那条指令。 */
    if(la_pg_cow_fault(la_badv_read()) != 0)
    {
        return 1;
    }
#endif

    return 0;
}
#else
/* 两个开关都关时给一个恒 0 的空实现：调用点（两条 trap）不分档，免得多一层
 * #if 把「谁在什么时候返回 0」的语义拆散在两处。 */
static int32 la_write_fault_handle(uint32 ecode, uint32 estat, la_frame_word **p_frame)
{
    (void)ecode;
    (void)estat;
    (void)p_frame;
    return 0;
}
#endif /* MPROTECT || COW */

/**
* @brief 异常帧的统一 C 入口
* @param frame 当前上下文保存的帧指针（eentry 里由 s0 传入）
* @return 要恢复的帧指针：发生任务切换时换成另一个任务的帧，否则原样返回
* @details 三条路径：
*          - 中断（Ecode = 0）：本移植只用定时器（IS bit11），清 TICLR 后
*            交给内核节拍处理；
*          - syscall（Ecode = 0xB = SYS）：ERA += 4 后进 SVC_Server；
*          - 其余 Ecode 一律按致命异常处理（报 Ecode/ESTAT/ERA 后停机，
*            不做假恢复）。
*          出口处结算 s_switch_pending：这是「没有软中断」的补偿点。
*/
la_frame_word *la_trap_c(la_frame_word *frame)
{
    uint32 estat;
    uint32 ecode;

    s_in_trap++;
#if (ARKRTOS_USE_PAGING == 1) && (ARKRTOS_USE_PRIV == 1) && \
    (ARKRTOS_USE_PAGING_PAGES == 1) && (ARKRTOS_USE_PAGING_DEMAND == 1)
    la_exec_note_trap((void *)frame);
#endif

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 内核入口：先拿全局内核锁。此刻硬件已经清掉 CRMD.IE（进异常时），
     * 所以它是"关中断之上的一把跨核互斥"，不是睡眠锁。另一颗核若正在
     * 内核里，这里自旋等它出去——它的临界区是有限长的（纪律见头文件）。 */
    (void)arkrtos_smp_bkl_enter();
#endif
    #if (ARKRTOS_USE_STACK_GUARD == 1)
    /* 本 port 的 trap 帧直接压在被中断任务的栈上：帧写下去之后立刻查一次
     * 栈底保护字，把「帧把栈吃穿」变成一条带任务号的记录，而不是稍后
     * 某个随机指针崩掉。这里只记录，不改调度状态（还在异常里）。 */
    arkrtos_stack_guard_check_current();
    #endif

    estat = la_estat_read();
    ecode = (estat >> 16) & 0x3Fu;

    if(ecode == LA_ESTAT_ECODE_INT)
    {
        if((estat & LA_ESTAT_IS_TIMER) != 0u)
        {
            la_ticlr_clear();
            arkrtos_kernel_tick_handler();
        }
        #if (ARKRTOS_USE_SMP == 1)
        else if((estat & LA_ESTAT_IS_IPI) != 0u)
        {
            /* 主核的核间中断入口（R1，2026-11-23）。取裁定页 §5.4 的第一
             * 步：先只做「主核能收到并认账」，不做任何「假定对方已失效」
             * 的动作——后者需要一个可读回执，那是 §5.4 第 3 步的事。
             *
             * 顺序是硬的：先清挂起、再调处理函数。反过来的话处理函数里
             * 一旦让出（现在不会），返回时挂起位还在，ertn 立刻再进一次。
             *
             * 这里不碰 s_switch_pending：IPI 本身不请求切换。谁要切换，
             * 在处理函数里登记，由出口结算那条既有路径负责。 */
            la_ipi_clear_pending();
            arkrtos_smp_ipi_handler();
        }
        #endif
        else
        {
            /* 没有别的中断源被使能，来一个就是配置错误：把 IS 打出来停机。 */
            (void)la_estat_clear();
            arkrtos_port_fatal_report(estat);
            for(;;)
            {
                __asm__ volatile("idle 0" ::: "memory");
            }
        }
    }
    else if(ecode == LA_ESTAT_ECODE_SYS)
    {
        /* 硬件不会让 ERA 前进，syscall 指令占 4 字节。
         * 注意顺序：先 +4 再进 SVC_Server，所以 arkrtos_port_syscall_num()
         * 从 ERA - 4 取指令字（两处约定必须同步）。 */
        frame[LA_FR_ERA] += 4u;
        SVC_Server((void *)frame);
        #if (ARKRTOS_USE_TASK_SWAP == 1)
        /* 热切换：端口层把改写好的新帧记在 s_la_swap_frame 里。恢复帧是
         * 本函数的返回值，所以这里必须换掉，否则返回的还是旧块里那一帧。 */
        if(s_la_swap_frame != 0)
        {
            frame = s_la_swap_frame;
            s_la_swap_frame = 0;
        }
        #endif
    }
    else
    {
        int32 h = la_write_fault_handle(ecode, estat, &frame);

        if(h == 2)
        {
            /* 真的换到了别人：必须置 commit，否则 la_switch_prepare 会以为
             * 「调度器把原帧交回来了」而不换窗口 —— fork 出来的父子任务共享
             * 同一套 VA，目标帧与故障帧地址往往完全相同（QEMU 实测都是
             * 0x021fbcb0），于是恢复出来的还是子进程那一帧：同一条写指令再
             * 执行一次，又把父进程杀了。地址相等在这里什么都不说明。 */
            s_pg_commit = 1u;
        }

        if(h == 0)
        {
            #if (ARKRTOS_USE_PRIV == 1)
            /* 从 PLV3 进来的非 syscall 异常 = App 越权或非法指令。
             * 走故障恢复（重启该 App）而不是停机：一个 App 的 bug 打死整个
             * 系统，就不是「隔离」了。PLV0 自己的异常仍然按致命处理。 */
            if((frame[LA_FR_PRMD] & 3UL) != 0UL)
            {
                /* 走换栈入口：故障处理会把整个任务栈重填，处理函数不能跑在
                 * 那个栈上（否则返回地址变成 0xcdcdcdcd）。不返回。 */
                la_app_fault_switch(frame, ecode);
            }
            #endif

            arkrtos_port_fatal_report(estat);
            la_fatal_dump(frame);
            for(;;)
            {
                __asm__ volatile("idle 0" ::: "memory");
            }
        }
    }

    /* 出口结算：异常内部请求的切换在这里落地。与 RISC-V 版同一判定
     * （arkrtos_sched_is_switching() >= 0 才切，0 = 切到 idle）。 */
    if((s_switch_ready != 0u) && (s_switch_pending != 0u))
    {
        int32 next;

        s_switch_pending = 0u;

        next = arkrtos_sched_is_switching();
        if(next >= 0)
        {
            unsigned long next_sp;

            #if (ARKRTOS_USE_LINUX_ABI == 1)
            /* rseq_cs 的中止点之二（另一个在信号投递里）：真要在这一点上把
             * CPU 交给别人了，而且被打断的是用户态（PLV3），就看一眼用户 PC
             * 是否落在可重启序列的临界区里。Linux 的 rseq_ip_fixup 做的也是
             * 这件事；不做就等于告诉用户「临界区没被打断」，而它其实被打断
             * 过——那是查不出根因的一类错。
             *
             * 必须在 arkrtos_sched_activate() **之前**做：那一步会换页表窗口，
             * 换完之后再写用户内存就是往别人的地址空间里写。 */
            if((frame[LA_FR_PRMD] & 3UL) != 0UL)
            {
                (void)arkrtos_linux_abi_rseq_preempt((void *)frame);

                /* 抢占式信号投递：同样是「马上要把 CPU 交给别人、且被打断的是
                 * 用户态」——这时在该任务自己的 trap 帧上铺信号帧，下一次
                 * 被调度回来时先跑信号处理器（Linux 也是在返回用户态前的
                 * 切换点上铺帧，而不是等它自己发系统调用）。 */
                (void)arkrtos_linux_abi_sig_preempt((void *)frame);
            }
            #endif

            next_sp = arkrtos_sched_activate(next, (unsigned long)frame);

            if(next_sp != 0u)
            {
                s_pg_commit = 1u;
                frame = (la_frame_word *)(unsigned long)next_sp;
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
                /* 恢复被换下的那个任务：登记"本核在跑它"并把内核锁拿回到
                 * 它被换下时的嵌套深度（与入口的 bkl_enter 配对）。 */
                arkrtos_smp_sym_switch_in(arkrtos_current_task_id);
#endif
                /* 目标帧的特权级由 la_switch_prepare 补：这里窗口还是被换下
                 * 任务的，此刻写 PRMD 会写进别人的页。 */
            }
        }
    }

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    arkrtos_smp_bkl_leave();
#endif

    s_in_trap--;

    return frame;
}

#if (ARKRTOS_USE_SMP == 1) && (ARKRTOS_USE_SMP_SCHED == 1)
/* 清挂起的序列已提到上面的 la_ipi_clear_pending()：R1 之后主核 trap 也要
 * 用它，而那个函数在 la_trap_c 之前就定义了，这里不再留第二份拷贝。 */

/**
* @brief 次核异常的统一 C 入口（只在调度分核打开时存在）
* @param frame 次核入口在被打断上下文栈上压好的 256 字节帧
* @param cpu   本核号（汇编按 CSR.TID 传入）
* @return 要 ertn 回去的帧指针（定时器路径可能换成另一个任务的帧）
* @details 三条路径，全都只用"本核"状态：
*          - 定时器中断：清 TICLR → 本核计一拍 → 调度器决定下一个帧；
*          - IPI：清挂起 → 默认处理函数（计数，应用可覆盖强符号）；
*          - 其余一律致命：次核不许发 SVC（对象表/文件系统/同步对象都没有
*            跨核保护），也不做 App 故障恢复（那套页表与窗口逻辑属于 CPU0）。
*          绝不把次核的 SYS 静默放行——放过去就是数据竞争，报错停机是唯一
*          诚实的处理。
*/
la_frame_word *la_smp_trap_c(la_frame_word *frame, uint32 cpu)
{
    uint32 estat = la_estat_read();
    uint32 ecode = (estat >> 16) & 0x3Fu;


    /* 与主核 la_trap_c 同形的两件事，缺一不可：
     * 1) s_in_trap 是每核的（对称档下宏已切到数组），不清零的后果是
     *    arkrtos_port_switch_task() 会误判"当前在任务上下文"而走就地切换
     *    那条只属于中断/异常之外的汇编路径；
     * 2) 内核入口先拿全局内核锁——次核一旦能吃 SVC，两个核就会真的同时
     *    想进内核，而内核里的全局结构仍是单核形状（见 arkrtos_smp_symmetric.h）。 */
    s_in_trap++;

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    (void)arkrtos_smp_bkl_enter();
#endif

    if(ecode == LA_ESTAT_ECODE_INT)
    {
        if((estat & LA_ESTAT_IS_TIMER) != 0u)
        {
            la_ticlr_clear();
            arkrtos_smp_sched_tick(cpu);
            frame = (la_frame_word *)(unsigned long)
                    arkrtos_smp_sched_switch(cpu, (uint32)(unsigned long)frame);
            goto la_smp_trap_out;
        }

        la_ipi_clear_pending();
        arkrtos_smp_ipi_handler();
        goto la_smp_trap_out;
    }

    if(ecode == LA_ESTAT_ECODE_SYS)
    {
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
        /* 对称档：次核可以发 SVC。与主核完全同形——ERA 前进 4 字节（硬件
         * 不会替 syscall 指令前进），再进同一份 SVC_Server，最后走同一套
         * 出口结算。之所以能这么做，是因为进内核前后都有全局内核锁：
         * 内核里那几千行单核逻辑面对的仍然是"任何时刻只有一个核在内核"。 */
        frame[LA_FR_ERA] += 4u;

        /* 本核在任务上下文发起的「请给我换一次」syscall（见
         * arkrtos_port_switch_task）：不走 SVC 分派，直接进入出口结算。
         * 标志读后必清——一次 syscall 只对应一次请求。 */
        if(s_resched_trap_cpu[cpu] != 0u)
        {
            s_resched_trap_cpu[cpu] = 0u;
        }
        else
        {
            SVC_Server((void *)frame);
        }

        /* s_switch_pending 是两颗核共用的一份（内核锁保证了同一时刻只有
         * 一个核在内核里，所以共用是安全的）；次核自己结算完必须清掉，
         * 否则主核下一次节拍会把"别人家的待切换"当成自己的。 */
        s_switch_pending = 0u;

        /* SVC_Server 只置 s_switch_pending；真正的换帧在出口结算。这里
         * 直接调用对称档的切换入口：它内部先问 arkrtos_sched_is_switching()，
         * 不需要换人时原样返回本帧。 */
        frame = (la_frame_word *)(unsigned long)
                arkrtos_smp_sched_switch(cpu, (uint32)(unsigned long)frame);
        goto la_smp_trap_out;
#else
        /* 非对称档：次核任务的 SYS = 配置错误（次核不许调内核 API）。 */
        arkrtos_port_fatal_report(estat);
        la_fatal_dump(frame);
        for(;;)
        {
            __asm__ volatile("idle 0" ::: "memory");
        }
#endif
    }

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 写类故障（COW / mprotect）：与引导核**同一份判据**。
     * 次核原来没有这一支 —— fork 的子进程被分到次核、第一次写自己的 COW
     * 页就直接致命停机（ecode=4 PME）。h==2 表示故障任务已被摘掉、帧已经
     * 换成别人，这里只需把「本核记账 + 出口装窗口计划」补齐。 */
    {
        int32 h = la_write_fault_handle(ecode, estat, &frame);

        if(h != 0)
        {
            if(h == 2)
            {
                frame = (la_frame_word *)(unsigned long)
                        arkrtos_smp_sched_resume(cpu, (uint32)(unsigned long)frame);
            }
            goto la_smp_trap_out;
        }
    }
#endif

    arkrtos_port_fatal_report(estat);
    la_fatal_dump(frame);
    for(;;)
    {
        __asm__ volatile("idle 0" ::: "memory");
    }

la_smp_trap_out:
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 出口放掉内核锁。入口拿、出口放，中间所有内核态动作都在锁内；
     * 深度由 bkl_leave 自己按嵌套计数收，这里不理解层数。 */
    arkrtos_smp_bkl_leave();
#endif
    /* **这里不减 s_in_trap。** 本函数返回之后，汇编还要在「本核静态 trap
     * 栈」上再跑一段 arkrtos_smp_sched_prepare()（装窗口 + 补 PRMD），
     * 那一段仍然属于「异常内部」。若在这里减掉，prepare 期间的 s_in_trap
     * 就是 0，于是：
     *   1) arkrtos_port_exit_critical() 会把 CRMD.IE 重新打开 —— 节拍在
     *      trap 栈上重开一帧，把 prepare 的 C 帧整块盖掉；
     *   2) arkrtos_port_switch_task() 会误以为「当前在任务上下文」而走
     *      就地切换那条汇编路径，把 prepare 的返回地址换掉。
     * 实测症状：ertn 跳到 1（ecode=0x0d INE, era=1, ra=1），帧开在本核
     * trap 栈顶端（frame+528 恰是 sp 槽）。与主核 la_trap_c 的纪律对齐：
     * 主核从 s_in_trap++ 到 la_switch_prepare() 返回，全程都在异常内部。
     * 归还动作在 arkrtos_port_smp_trap_leave() 里，由汇编在 prepare 之后、
     * 换 sp 之前调用。 */
    return frame;
}

/**
* @brief 次核异常出口：真正离开本核 trap 栈时归还 s_in_trap
* @details 与 la_smp_trap_c() 入口的 s_in_trap++ 配对。必须由汇编在
*          arkrtos_smp_sched_prepare() 之后、`move $sp, $s1` 之前调用 ——
*          那之前 sp 还在本核静态 trap 栈上，之后 sp 已经是目标任务的帧
*          （可能落在尚未安装的 App 窗口里）。详见 la_smp_trap_c 出口注释。
*/
void arkrtos_port_smp_trap_leave(void)
{
    s_in_trap--;
}
#endif /* ARKRTOS_USE_SMP && ARKRTOS_USE_SMP_SCHED */

/* ============================================================
 * 板级初始化默认实现（board 层可覆盖）
 * ============================================================ */
ARKRTOS_WEAK void arkrtos_port_board_init(void)
{
    /* 无 FPU 需要使能，无时钟树需要配置：QEMU virt 起来就是这个状态。
     * 浮点使能（EUEN.FPE）不在这里做 —— 本板 board.c 覆盖了这个弱实现，
     * 而且它必须早于任何 C 代码，落点是 example 的 start.S。 */
}

/**
* @brief 安装异常入口并打开全局中断
* @details 三件事：
*          1) EENTRY = eentry（异常入口只有这一个，Ecode 全在 ESTAT 里）；
*          2) 清 TICLR，避免复位值留下挂起位；
*          3) CRMD.IE = 1 —— 相当于 Cortex-M 复位后 PRIMASK 为 0。
*          定时器中断使能（ECFG.LIE[11]）**不**在这里开：那时内核的调度
*          数据结构还没初始化，节拍在 trap 里改调度状态是不安全的。
*/
ARKRTOS_WEAK void arkrtos_port_irq_init(void)
{
    uint32 entry = (uint32)(unsigned long)&eentry;

#if (ARKRTOS_USE_RDTIME_MS == 1)
    /* T138：在开中断/建页表之前抓毫秒钟基准；此后 get_time 由 0 起算。 */
    s_rdtime_epoch = la_rdtime64();
    s_rdtime_epoch_valid = 1u;
#endif

    __asm__ volatile("csrwr %0, 0xC" : "+r"(entry) : : "memory");

    la_ticlr_clear();

    #if (ARKRTOS_USE_PRIV == 1)
    /* 分页在开中断之前打开：节拍一进来就要经 TLB 取指/访存。
     * 此时任务已经注册完（帧写在各自的栈上），映射与帧内容无关。 */
    la_mmu_init();
    #endif

    #if (ARKRTOS_USE_SMP == 1)
    /* 主核的核间中断使能（R1）。两件事缺一不可：
     *   1) IOCSR 0x1004 CORE_EN 写 0xfff —— QEMU 的 loongson-ipi 只有
     *      在「本核 CORE_EN 命中该向量」时才真的拉中断，光置挂起位不
     *      会进来。次核入口里写的是同一个值（固件也写 0xfff）。
     *   2) ECFG.LIE[12] —— 中断源的「使能闸门」，与定时器的 LIE[11]
     *      同层，但时机不同：定时器要等调度结构就绪才放行，IPI 的处理
     *      函数只做计数/登记，此刻打开是安全的。 */
    la_iocsr_write_w(LA_IOCSR_IPI_EN, 0xfffu);
    {
        uint32 mask = LA_ECFG_LIE_IPI;

        __asm__ volatile("csrxchg %0, %0, 0x4" : "+r"(mask) : : "memory");
    }
    #endif

    {
        uint32 mask = LA_CRMD_IE;

        __asm__ volatile("csrxchg %0, %0, 0x0" : "+r"(mask) : : "memory");
    }

    __asm__ volatile("ibar 0" ::: "memory");
}

ARKRTOS_WEAK void arkrtos_port_set_idle_mpu(uint32 task_func, uint32 stack_addr, uint32 stack_size)
{
    (void)task_func;
    (void)stack_addr;
    (void)stack_size;
}

/* ============================================================
 * Flash 接口（QEMU 无片内 Flash，Load、App 装载均未启用）
 * ============================================================ */
ARKRTOS_WEAK int32 arkrtos_port_flash_erase(uint32 addr, uint32 size)
{
    (void)addr;
    (void)size;
    return -1;
}

ARKRTOS_WEAK int32 arkrtos_port_flash_write(uint32 addr, const uint8 *data, uint32 len)
{
    (void)addr;
    (void)data;
    (void)len;
    return -1;
}

ARKRTOS_WEAK uint32 arkrtos_port_flash_sector_size(uint32 addr)
{
    (void)addr;
    return 0u;
}

ARKRTOS_WEAK int32 arkrtos_port_flash_protection(arkrtos_flash_prot_t *p_out)
{
    (void)p_out;
    return -1;
}

/* ============================================================
 * 看门狗（QEMU virt 没有 IWDG，明确报「没有」而不是假装喂了）
 * ============================================================ */
ARKRTOS_WEAK int32 arkrtos_port_wdg_init(uint32 timeout_ms)
{
    (void)timeout_ms;
    return -1;
}

ARKRTOS_WEAK void arkrtos_port_wdg_feed(void)
{
}

ARKRTOS_WEAK uint32 arkrtos_port_wdg_timeout_ms(void)
{
    return 0u;
}

/* ============================================================
 * 致命异常报告：默认静默停机，板级覆盖后打到串口
 * ============================================================ */
ARKRTOS_WEAK void arkrtos_port_fatal_report(uint32 code)
{
    (void)code;
}

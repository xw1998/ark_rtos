/* Ark RTOS - ARM Cortex-A7（i.MX6UL / `mcimx6ul-evk`）平台层
 * -----------------------------------------------------------------------------
 * 这一层只做「让内核能跑起来」的四件基础设施，刻意不含任何调度/中断语义：
 *   1. UART1 轮询控制台（i.MX6UL UART，基址 0x02020000，ttymxc0）；
 *   2. 短描述符 MMU（16 KB 一级表，1 MiB 段映射，恒等）；
 *   3. GIC-400（A7 MPCore 内的 GIC，dist 0x00A01000 / cpu 0x00A02000）；
 *   4. i.MX GPT 周期定时器（GPT1，基址 0x02098000，IRQ 55）。
 *
 * 为什么单开一个文件而不是直接写 `arkrtos_port.c`：port 那个文件要实现六十来个
 * HAL 入口（含任务切换、SVC 帧、分页、SMP…），先把平台件单独编出来、单独在 QEMU
 * 上出读数，后面接 port 时才有「地基是对的这一层结论」，不至于把平台 bug 和
 * 调度 bug 混在一次调试里。
 *
 * 所有寄存器操作都按 i.MX6UL 参考手册的位序写，不抄别家 SoC 的地址。
 * ------------------------------------------------------------------------- */

#ifndef ARKRTOS_A7_PLATFORM_H
#define ARKRTOS_A7_PLATFORM_H

#include <stdint.h>

/* SoC 事实（DDR 窗口、UART/GIC/GPT 基址、故障标记）全部来自板级。
 * 本目录的 `.c` 不写死任何地址：换一颗 A7 SoC 只换这一份头，
 * 平台层与 port 层一行都不改。 */
#include "arkrtos_a7_platform_cfg.h"

/* ---- 控制台：板级配置指定的 UART（i.MX6UL 上是 UART1 / ttymxc0） ---- */
void a7_console_init(void);
void a7_putc(char c);
void a7_puts(const char *s);
void a7_putx(uint32_t v);          /* 0x 前缀，小写十六进制，不补零 */
void a7_putu(uint32_t v);

/* ---- MMU：短描述符，一级表 16 KB，4096 条 1 MiB 段 ---- */
void a7_mmu_init(void);
uint32_t a7_mmu_sctlr(void);

/* 一级表只读访问（分页后端 arkrtos_a7_paging.c 用）：每空间页表以内核
 * 恒等映射表为底，再覆盖用户窗口那几条 —— 恒等映射是「换完表下一条
 * 指令还取得到」的唯一保证，所以它只能有一份来源，不能抄第二份。 */
const uint32_t *a7_mmu_kernel_l1(void);

/* ---- MMU 按任务页表（ARKRTOS_USE_MMU_PER_TASK，默认 0）----
 * 关档时下面这组符号不存在（不是空实现）：打开才编进内核。
 *
 * `a7_mmu_per_task_register(tid, page)`：给一个用户任务登记它自己的那一页
 * 4 KB 用户内存（页基址，低 12 位忽略）。表在第一次切到该任务时才建。
 *
 * `a7_mmu_per_task_register_ro(tid, page)`：再登记一页用户只读（用户态
 * 可读、写就 DABT；PL1 仍可写，内核要能在装载时写它）。这一页不参与用户栈
 * 与首入规则，只用于「同一地址空间里两种权限」这条判据（多段权限的第一档）。
 *
 * `a7_mmu_use_task_table(tid)` / `a7_mmu_use_kernel_table()`：由 port 的两条
 * 出口（任务上下文切换、异常出口结算）按「即将恢复的任务」调用。切表 = 写
 * TTBR0 + TLBIALL + DSB/ISB；已经在该表上时是空操作。
 *
 * `a7_mmu_ttbr0()` / `a7_mmu_user_page(tid)` / `a7_mmu_user_ro_page(tid)`：
 * 诊断读数（门禁证明「用户任务跑的是自己的表、各有一页」），不参与调度。 */
/* 本头可能先于 arkrtos_features.h 被包含（platform.c 的包含顺序），
 * 所以默认值在这里再护一次；值仍由 features.h / 板级头唯一决定。 */
#ifndef ARKRTOS_USE_MMU_PER_TASK
#define ARKRTOS_USE_MMU_PER_TASK 0
#endif
#if (ARKRTOS_USE_MMU_PER_TASK == 1)
void a7_mmu_per_task_register(int32_t tid, uint32_t page);
void a7_mmu_per_task_register_ro(int32_t tid, uint32_t page);
uint32_t a7_mmu_user_page(int32_t tid);
uint32_t a7_mmu_user_ro_page(int32_t tid);
uint32_t a7_mmu_user_stack_top(int32_t tid);
uint32_t a7_mmu_use_task_table(int32_t tid);
void a7_mmu_use_kernel_table(void);
uint32_t a7_mmu_ttbr0(void);
#endif

/* ---- 异常向量 ---- */
void a7_vectors_install(void);     /* 写 VBAR = &_vectors */
void a7_fault(uint32_t tag);       /* 未定义/预取/数据异常：打标记后停机 */

/* ---- GIC-400（dist/cpu 基址来自板级配置） ---- */
void a7_gic_init(void);
uint32_t a7_gic_security_extn(void);   /* GICD_TYPER.bit10 */
void a7_gic_enable_irq(uint32_t irq, uint8_t priority);
uint32_t a7_gic_ack(void);
void a7_gic_eoi(uint32_t iar);

/* ---- port 侧诊断读数（只读，不参与调度决策） ----
 * `arkrtos_port_svc_user_count()`：trap 帧 CPSR 模式位 == 0x10 的 SVC 次数。
 * 它是「非特权任务真的在发系统调用」的硬读数（见
 * docs/QEMU模拟器移植与验证.md §17），示例与门禁都读它。
 *
 * `arkrtos_port_svc_user_count_task(tid)`：同一读数的按任务分桶版本。
 * 镜像里有多个用户任务时，总数会被别的任务搅动（例如故障用例 task_f 每秒
 * 一次 task_wait 也是一次用户态 SVC），只有分桶值能证明「某一个任务的每一轮
 * 都发了该发的 SVC」。tid 越界返回 0。 */
uint32_t arkrtos_port_svc_user_count(void);
uint32_t arkrtos_port_svc_user_count_task(int32_t tid);

/* `arkrtos_port_user_fault_count()`：用户任务 UNDEF/ABT 被判为「自身踩雷」
 * 并被 arkrtos_task_recover() 重启的次数。开关 ARKRTOS_USE_A7_USER_FAULT
 * 关闭时恒返回 0。语义与边界见 docs/QEMU模拟器移植与验证.md §18。 */
uint32_t arkrtos_port_user_fault_count(void);

/* ---- 每任务异常栈（SVC/IRQ/ABT/UNDEF 的 C 段运行栈）----
 * `arkrtos_port_trap_stack_base(tid)`：该任务的异常栈顶地址（tid 0/越界
 * = idle 块）。门禁用它证明「每个任务用的是不同的物理栈」，不参与调度。
 *
 * `arkrtos_port_trap_stack_watermark(tid)`：该异常栈的历史最深用量（字节，
 * 0 = 从没用过）。池子在初始化时填图案、异常 C 段写到哪里就破坏到哪里，
 * 所以这是**历史最坏**用量而不是此刻用量；返回 A7_TRAP_STACK_WORDS*4
 * 表示可能已经顶满（门禁据此判红）。见 arkrtos_port.c 的池子注释。 */
uint32_t arkrtos_port_trap_stack_base(int32_t tid);
uint32_t arkrtos_port_trap_stack_watermark(int32_t tid);

/* ---- SoC 周期定时器（本档是 i.MX GPT1；基址与 IRQ 号来自板级配置） ---- */
void a7_gpt_init(uint32_t ocr1, uint32_t irq_enable);
uint32_t a7_gpt_counter(void);
void a7_gpt_irq_clear(void);

/* ---- ARMv7 通用定时器（CP15 CNTP，PPI 29，见下方说明）----
 * A7 的**架构**定时器，不依赖 SoC 的 CCM 时钟树，QEMU 一定实现。M1 的 tick 用它
 * 而不是 i.MX GPT：QEMU 的 imx_gpt 模型寄存器布局是老 i.MX（SWR@15、OM1@20），
 * 不是 i.MX6UL 手册那套（OM@12:10、SWR@31），拿它当第一版 tick 源会让「模型
 * 不对」与「我们配错了」长得一模一样。 */
/* 中断号：**ARMv7 的 CP15 CNTP_* 是按安全状态分组的**。本内核复位后处在
 * 安全态（SCR.NS=0），此时 CNTP_CTL/TVAL 访问的是「安全物理定时器」，其中断
 * 是 PPI 29；非安全态（SCR.NS=1）访问的「物理定时器」才是 PPI 30。实测读数
 * 就是这么打的：写 CNTP_TVAL/CTL 之后 CNTP_CTL.ISTATUS=1、GICD_ISPEND0 的
 * bit29 竖起来、bit30 一直是 0。别照抄 PPI 30——那是 Linux 在非安全态下看到
 * 的号，抄过来会得到「pending 有、ISENABLE 对不上、永不进异常」的假象。
 *
 * 两条都使能、分发器两条都认：没有安全扩展的 GIC 上同一段 CP15 代码对应的
 * 是 PPI 30（没有安全世界就没有「安全物理定时器」这个说法），使能另一条也
 * 不会有信号，代价为零。自检里打印实际用的是哪条。 */
#define A7_TIMER_PPI       29u      /* 安全态：CNTP = 安全物理定时器 */
#define A7_TIMER_PPI_NS    30u      /* 非安全态 / 无安全扩展：物理定时器 */
void a7_timer_init(uint32_t hz);
uint32_t a7_cntfrq(void);
uint64_t a7_cntpct(void);
extern volatile uint32_t a7_tick_reload;
/* tick 周期读数：在**中断里**打 CNTPCT 时间戳，量的是两次中断之间的真实间隔。
 * 主循环采样量不出周期——采样的轮询延迟会把 ±十几 ms 的抖动混进读数里。 */
extern volatile uint32_t a7_tick_irqn;    /* 实际投递的 PPI（29 或 30） */
extern volatile uint32_t a7_tick_dmin;    /* 相邻 tick 的最小/最大间隔（CNTPCT 计） */
extern volatile uint32_t a7_tick_dmax;

/* ---- 统计与主循环用 ---- */
extern volatile uint32_t a7_irq_count;
extern volatile uint32_t a7_last_iar;
extern volatile uint32_t a7_spurious;

#endif /* ARKRTOS_A7_PLATFORM_H */

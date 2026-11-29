/* Ark RTOS - i.MX6ULL 平台层自检（M1）
 * -----------------------------------------------------------------------------
 * 这一段不是「示例程序」，是平台层的**读数**：每件事都打印可核对的数字，最后
 * 一行 `IMX6ULL-BOOT OK` 才是门禁认的判词。
 *
 *   1. MMU：SCTLR.M 必须为 1，且开 MMU 之后控制台仍然可用——能继续打印本身
 *      就是「翻译生效且映射对」的证据（表错了第一条取指就进异常）；
 *   2. GIC-400：每次中断 IAR 读回的中断号必须是定时器那条 PPI（安全态 29）；
 *   3. ARM 通用定时器：CNTFRQ 读回值 + **在中断里**打 CNTPCT 时间戳量出的
 *      相邻周期（min/max 必须落在 reload 附近；为了让这个读数可复现，跑的时候
 *      带 `-icount shift=auto`——实时时钟模式下 QEMU 的虚拟时间按宿主机墙钟走，
 *      间隔会漂到几倍周期，那是载体限制不是内核缺陷）；
 *   4. i.MX GPT：只做「板级计数器会走」这一条 sanity（free-run 读两次 CNT），
 *      不拿它当 tick 源，理由见 arkrtos_a7_platform.h；
 *   5. 统计：中断计数、spurious 计数（必须为 0）。
 *
 * 边界：这里没有 Ark 内核、没有任务切换、没有 SVC 语义。它只证明地基。
 * ----------------------------------------------------------------------------- */

#include "arkrtos_a7_platform.h"

#define TICK_HZ         1000u
#define TARGET_IRQS     20u
/* 周期读数容差：读数在中断入口打 CNTPCT 时间戳（见 a7_irq_dispatch），
 * `-icount shift=auto` 下虚拟时间按指令数确定性推进，实测 1 kHz @ 62.5 MHz
 * 是 62521–62530（误差 < 0.02%）。放宽到 ±64（0.1%）仍然远小于「漏一个
 * tick」的 62500，既能兜住 icount 的指令粒度，又不会放过真错误。 */
#define TICK_TOL        64u

static void line_hex(const char *k, uint32_t v)
{
    a7_puts(k);
    a7_putx(v);
    a7_putc('\n');
}

static void line_dec(const char *k, uint32_t v)
{
    a7_puts(k);
    a7_putu(v);
    a7_putc('\n');
}

int main(void)
{
    uint32_t sctlr;
    uint32_t frq;
    uint32_t gpt_a;
    uint32_t gpt_b;
    uint32_t start = 0u;

    a7_console_init();
    a7_puts("\n[imx6ull] Ark platform bring-up (Cortex-A7, mcimx6ul-evk)\n");

    a7_vectors_install();
    {
        uint32_t vbar;
        __asm__ volatile ("mrc p15, 0, %0, c12, c0, 0" : "=r" (vbar));
        line_hex("[imx6ull] vbar = ", vbar);      /* 必须等于 _vectors 的地址 */
    }

    a7_mmu_init();
    sctlr = a7_mmu_sctlr();
    line_hex("[imx6ull] sctlr = ", sctlr);
    if ((sctlr & 0x1u) == 0u) {
        a7_puts("[imx6ull] mmu: OFF (fatal)\n");
        return 1;
    }
    a7_puts("[imx6ull] mmu: on\n");

    a7_gic_init();
    a7_puts("[imx6ull] gic: dist=");
    a7_putx(A7_GIC_DIST_BASE);
    a7_puts(" cpu=");
    a7_putx(A7_GIC_CPU_BASE);
    a7_puts(" enabled, se=");
    a7_putu(a7_gic_security_extn());
    a7_putc('\n');

    /* GPT：free-run，只看计数器会不会走 */
    a7_gpt_init(0xFFFFFFFFu, 0u);
    gpt_a = a7_gpt_counter();
    {
        volatile uint32_t i;
        for (i = 0u; i < 200000u; i++) {
        }
    }
    gpt_b = a7_gpt_counter();
    line_hex("[imx6ull] gpt: base = ", A7_GPT1_BASE);
    line_hex("[imx6ull] gpt: cnt a = ", gpt_a);
    line_hex("[imx6ull] gpt: cnt b = ", gpt_b);

    /* tick 源：ARM 通用定时器 */
    frq = a7_cntfrq();
    line_dec("[imx6ull] cntfrq = ", frq);
    a7_timer_init(TICK_HZ);
    line_dec("[imx6ull] tick reload = ", a7_tick_reload);

    a7_gic_enable_irq(A7_TIMER_PPI, 0x80u);
    a7_gic_enable_irq(A7_TIMER_PPI_NS, 0x80u);
    /* 开 IRQ 与 FIQ：group0 在真硅上走 nFIQ、在 QEMU 模型上走 nIRQ，
     * 两条向量在 start.S 里共用同一个分发器，所以两个都开。 */
    __asm__ volatile ("cpsie if" ::: "memory");

    start = a7_irq_count;
    while ((a7_irq_count - start) < TARGET_IRQS) {
        /* 周期读数在中断里采（见 a7_irq_dispatch），这里只等够次数 */
    }

    __asm__ volatile ("cpsid if" ::: "memory");

    line_dec("[imx6ull] irq: count = ", a7_irq_count);
    line_hex("[imx6ull] irq: last iar = ", a7_last_iar);
    line_dec("[imx6ull] irq: spurious = ", a7_spurious);
    line_dec("[imx6ull] tick: ppi = ", a7_tick_irqn);
    line_dec("[imx6ull] tick: counts/tick min = ", a7_tick_dmin);
    line_dec("[imx6ull] tick: counts/tick max = ", a7_tick_dmax);

    if (a7_spurious == 0u &&
        ((a7_last_iar & 0x3FFu) == A7_TIMER_PPI ||
         (a7_last_iar & 0x3FFu) == A7_TIMER_PPI_NS) &&
        a7_tick_dmax <= (a7_tick_reload + TICK_TOL) &&
        a7_tick_dmin >= (a7_tick_reload - TICK_TOL) &&
        gpt_b != gpt_a) {
        a7_puts("[imx6ull] IMX6ULL-BOOT OK\n");
    } else {
        a7_puts("[imx6ull] IMX6ULL-BOOT FAIL\n");
    }

    for (;;) {
        __asm__ volatile ("wfi");
    }
}

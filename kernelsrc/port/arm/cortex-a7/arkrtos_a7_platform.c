/* Ark RTOS - ARM Cortex-A7 平台层实现（i.MX6UL / mcimx6ul-evk）
 * -----------------------------------------------------------------------------
 * 顺序上这些函数必须在开中断之前全部做完：控制台 → 向量表 → MMU → GIC → GPT。
 * 倒过来做的后果是「第一条中断进来时向量表还没装」，QEMU 会把 lr 指到 0x4
 * 之类的地方，读起来像是别的问题。
 * ------------------------------------------------------------------------- */

#include "arkrtos_a7_platform.h"

#define REG(addr) (*(volatile uint32_t *)(addr))

/* ============================== 控制台 ============================== */
/* i.MX6UL UART 寄存器偏移：UTXD 0x40 / UCR1 0x80 / UCR2 0x84 / UCR3 0x88 / USR1 0x94
 *
 * 不轮询 USR1.TDRE 的原因写在这里而不是注释掉了：QEMU 的 imx 串口模型不置位
 * 发送就绪位，轮询会永远自旋；写 UTXD 之后给一段空循环对打印足够（实测
 * 20 万字符以内无丢字，见 docs/QEMU模拟器移植与验证.md §14.4）。 */
#define UART_UTXD   (A7_UART1_BASE + 0x40u)
#define UART_UCR1   (A7_UART1_BASE + 0x80u)
#define UART_UCR2   (A7_UART1_BASE + 0x84u)
#define UART_UCR3   (A7_UART1_BASE + 0x88u)

void a7_console_init(void)
{
    REG(UART_UCR1) = 0u;
    /* UCR2 = 0x0027：SRST 位不置；RXE|TXE|IRTS|WS(8 位)|STOP(1 位) */
    REG(UART_UCR2) = 0x0027u;
    /* UCR3 = 0x0700：RXDMUXSEL|ADNIMP|RXDMAEN 之类按参考手册的常见初值 */
    REG(UART_UCR3) = 0x0700u;
}

void a7_putc(char c)
{
    volatile uint32_t i;
    REG(UART_UTXD) = (uint32_t)(uint8_t)c;
    for (i = 0u; i < 2000u; i++) {
        /* 空循环：见上面的说明 */
    }
}

void a7_puts(const char *s)
{
    while (*s != '\0') {
        a7_putc(*s++);
    }
}

void a7_putu(uint32_t v)
{
    char b[11];
    int n = 0;
    if (v == 0u) {
        a7_putc('0');
        return;
    }
    while (v != 0u && n < 10) {
        b[n++] = (char)('0' + (char)(v % 10u));
        v /= 10u;
    }
    while (n != 0) {
        a7_putc(b[--n]);
    }
}

void a7_putx(uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    int shift;
    int started = 0;
    a7_puts("0x");
    for (shift = 28; shift >= 0; shift -= 4) {
        uint32_t d = (v >> (uint32_t)shift) & 0xFu;
        if (d != 0u || started != 0 || shift == 0) {
            a7_putc(hex[d]);
            started = 1;
        }
    }
}

/* ============================== 异常向量 ============================== */
extern void _vectors(void);

void a7_vectors_install(void)
{
    /* VBAR（CP15 c12 c0 0）。A-profile 用汇编指令装，C 里只能内联。 */
    __asm__ volatile ("mcr p15, 0, %0, c12, c0, 0" :: "r" (&_vectors) : "memory");
    __asm__ volatile ("isb" ::: "memory");
}

void a7_fault(uint32_t tag)
{
    a7_puts("\n[imx6ull] FAULT tag=");
    a7_putx(tag);
    a7_puts(" (halt)\n");
    for (;;) {
        __asm__ volatile ("wfi");
    }
}

/* ============================== MMU ============================== */
/* 短描述符一级表：4096 条，每条管 1 MiB。放 .bss，16 KB 对齐（TTBR0 要求
 * [13:0] 为 0，即 16 KB 对齐）。
 *
 * 映射是三段恒等：
 *   0x00000000..0x7FFFFFFF  设备内存（XN、不缓存）—— 向量表、外设都在这一带
 *   0x80000000..0x9FFFFFFF  普通内存（WB-WA、可执行）—— DDR 与本镜像所在
 *   0xA0000000..0xFFFFFFFF  设备内存（XN、不缓存）—— A7 私有区（GIC）
 *
 * 为什么 0x00000000 那一带也叫「设备」：i.MX6UL 的 ROM/OCRAM/外设都在 0..0x7FFFFFFF，
 * 而本镜像被 -kernel 装到 0x80000000，所以在 M1 阶段没有任何可执行代码落在低端。
 */
#define A7_L1_ENTRIES   4096u

static uint32_t s_a7_l1[A7_L1_ENTRIES] __attribute__((aligned(16384)));

/* 短描述符的段条目位：AP[2]@15 / TEX[2:0]@14:12 / AP[1:0]@11:10 / XN@4 / C@3 / B@2 / type@1:0 */
#define SEC_AP_FULL     0x0C00u     /* AP[1:0] = 11：PL1 与 PL0 都可读写 */
#define SEC_XN          0x0010u
#define SEC_C           0x0008u
#define SEC_B           0x0004u
#define SEC_TYPE_SECTION 0x0002u
#define SEC_TEX_WBWA    (1u << 12)

static uint32_t a7_section_desc(uint32_t base, int normal)
{
    uint32_t d = (base & 0xFFF00000u) | SEC_AP_FULL | SEC_TYPE_SECTION;
    if (normal != 0) {
        d |= SEC_TEX_WBWA | SEC_C | SEC_B;
    } else {
        d |= SEC_XN;
    }
    return d;
}

void a7_mmu_init(void)
{
    uint32_t i;

    for (i = 0u; i < A7_L1_ENTRIES; i++) {
        uint32_t base = i << 20;
        int normal = (base >= 0x80000000u && base < 0xA0000000u) ? 1 : 0;
        s_a7_l1[i] = a7_section_desc(base, normal);
    }

    __asm__ volatile ("dsb" ::: "memory");
    /* TTBCR = 0：TTBR0 管整段，短描述符 */
    __asm__ volatile ("mcr p15, 0, %0, c2, c0, 2" :: "r" (0u));
    /* TTBR0 = 一级表物理地址（恒等映射，VA 即 PA） */
    __asm__ volatile ("mcr p15, 0, %0, c2, c0, 0" :: "r" (s_a7_l1));
    /* DACR = 全 client（0b01 每两位）：不用域保护，M1 阶段不引入额外变量 */
    __asm__ volatile ("mcr p15, 0, %0, c3, c0, 0" :: "r" (0x55555555u));
    __asm__ volatile ("isb" ::: "memory");

    /* SCTLR：只置 M（bit0）。I-cache / D-cache / 分支预测全部保持关闭——
     * 开 D-cache 要配 clean+invalidate 与页属性回写，属 M2 的事；M1 只要
     * 「翻译生效」这一个结论，多开一样东西就多一个变量。 */
    {
        uint32_t sctlr;
        __asm__ volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r" (sctlr));
        sctlr |= 0x1u;
        sctlr &= ~0x2u;             /* A：不要求对齐检查 */
        __asm__ volatile ("mcr p15, 0, %0, c1, c0, 0" :: "r" (sctlr) : "memory");
    }
    __asm__ volatile ("isb" ::: "memory");
}

uint32_t a7_mmu_sctlr(void)
{
    uint32_t sctlr;
    __asm__ volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r" (sctlr));
    return sctlr;
}

/* ============================== GIC-400 ============================== */
#define GICD_CTLR       (A7_GIC_DIST_BASE + 0x000u)
#define GICD_TYPER      (A7_GIC_DIST_BASE + 0x004u)
#define GICD_ISENABLER  (A7_GIC_DIST_BASE + 0x100u)
#define GICD_IGROUPR    (A7_GIC_DIST_BASE + 0x080u)
#define GICD_ICFGR      (A7_GIC_DIST_BASE + 0xC00u)
#define GICD_IPRIORITYR (A7_GIC_DIST_BASE + 0x400u)
#define GICD_ITARGETSR  (A7_GIC_DIST_BASE + 0x800u)
#define GICC_CTLR       (A7_GIC_CPU_BASE + 0x000u)
#define GICC_PMR        (A7_GIC_CPU_BASE + 0x004u)
#define GICC_IAR        (A7_GIC_CPU_BASE + 0x00Cu)
#define GICC_EOIR       (A7_GIC_CPU_BASE + 0x010u)

/* GICD_TYPER.bit10 = SecurityExtn：本型号 GIC 是否带安全扩展（决定分组语义） */
uint32_t a7_gic_security_extn(void)
{
    return (REG(GICD_TYPER) >> 10) & 0x1u;
}

void a7_gic_init(void)
{
    /* 关掉再配：QEMU 的 arm_gic 在 CTLR 使能后仍允许改配置，但真硅上
     * 使能态改 PRIMASK/TARGET 未定义，按手册顺序来。 */
    REG(GICD_CTLR) = 0u;
    /* 全部中断优先级的默认值不清（复位值已可用），只设 CPU 接口的
     * 优先级掩码：0xFF ⇒ 允许所有优先级通过。 */
    REG(GICC_PMR) = 0xFFu;
    /* 分组策略：**只用 group0（安全世界的中断）**，两个使能位都开，剩下的交给
     * 向量表——IRQ 与 FIQ 两条向量共用同一个分发器（见 start.S）。
     *
     * 为什么不走 group1（Linux 在非安全世界用的那条）：GICv2 的安全世界
     * CPU 接口按规范是 group0→nFIQ、group1→nIRQ，但 QEMU 的 A7MPCore 模型
     * 对 group1 只回「HPPIR/IAR = 1022」（GICv2 里 1022 = 该中断所属的组本接口
     * 不投递），实测永不进异常；而 group0 在这个模型上直接当 nIRQ 送进来。
     *
     * 本内核自己就是最高特权的一份代码（没有 NS 世界），中断走 group0 是正当
     * 配置；把 IRQ/FIQ 两条向量接到同一处之后，两种载体的行为就一致了：
     *   真硅（安全态、TrustZone 生效）：group0 → nFIQ → FIQ 向量 → 分发器
     *   QEMU（fsl-imx6ul）：           group0 → nIRQ → IRQ 向量 → 分发器
     * 上层只看见「第 N 号中断到了」，不需要知道它从哪条线进来。 */
    REG(GICD_CTLR) = 0x3u;          /* Grp0 | Grp1；Grp1 留着不用也不会有影响 */
    REG(GICC_CTLR) = 0x3u;          /* EnableGrp0 | EnableGrp1 */
    __asm__ volatile ("dsb" ::: "memory");
    __asm__ volatile ("isb" ::: "memory");
}

void a7_gic_enable_irq(uint32_t irq, uint8_t priority)
{
    uint32_t word = irq / 32u;
    uint32_t bit = 1u << (irq % 32u);
    uint32_t sh = (irq % 4u) * 8u;

    /* IPRIORITYR / ITARGETSR 是「每字节管一个中断」的打包寄存器 */
    /* 分组：显式清成 group0（见 a7_gic_init 里那段说明）。无安全扩展的型号
     * IGROUPR 是 RAZ/WI，写 0 无害。 */
    REG(GICD_IGROUPR + ((irq / 32u) * 4u)) &= ~bit;
    /* 触发类型：PPI/SPI 都按电平（QEMU 的复位值是全 1 = 边沿，而通用定时器
     * 是电平保持的——按边沿配会在第一次之后就不再触发）。每中断 2 位，
     * 位于 ICFGR[irq/16] 的 [2*(irq%16)] 起的两位。 */
    {
        uint32_t r = GICD_ICFGR + ((irq / 16u) * 4u);
        uint32_t sh2 = (irq % 16u) * 2u;
        REG(r) = REG(r) & ~(0x3u << sh2);
    }
    REG(GICD_IPRIORITYR + (irq & ~3u)) =
        (REG(GICD_IPRIORITYR + (irq & ~3u)) & ~(0xFFu << sh)) | ((uint32_t)priority << sh);
    /* ITARGETSR 的低 8 位 = CPU 位图，只投给 CPU0 */
    REG(GICD_ITARGETSR + (irq & ~3u)) =
        (REG(GICD_ITARGETSR + (irq & ~3u)) & ~(0xFFu << sh)) | (0x01u << sh);
    REG(GICD_ISENABLER + (word * 4u)) = bit;
    __asm__ volatile ("dsb" ::: "memory");
}

uint32_t a7_gic_ack(void)
{
    return REG(GICC_IAR);
}

void a7_gic_eoi(uint32_t iar)
{
    REG(GICC_EOIR) = iar;
    __asm__ volatile ("dsb" ::: "memory");
}

/* ============================== GPT ============================== */
#define GPT_CR      (A7_GPT1_BASE + 0x00u)
#define GPT_PR      (A7_GPT1_BASE + 0x04u)
#define GPT_SR      (A7_GPT1_BASE + 0x08u)
#define GPT_IR      (A7_GPT1_BASE + 0x0Cu)
#define GPT_OCR1    (A7_GPT1_BASE + 0x10u)
#define GPT_CNT     (A7_GPT1_BASE + 0x24u)

void a7_gpt_init(uint32_t ocr1, uint32_t irq_enable)
{
    /* 先软件复位（SWR 自清）。这里**不许写成无界 while**：QEMU 的 imx_gpt 模型
     * 对 SWR 的回读行为与真砂不一致（实测 SWR 位不会自清），无界等就是一个
     * 「串口停在上一行」的死等。改成有界轮询，超时也继续走——后面的寄存器
     * 写本身就能把计数器放到已知状态。 */
    {
        uint32_t spin;
        REG(GPT_CR) = 0x80000000u;
        for (spin = 0u; spin < 10000u; spin++) {
            if ((REG(GPT_CR) & 0x80000000u) == 0u) {
                break;
            }
        }
        REG(GPT_CR) = 0u;          /* 无论 SWR 清没清，先把 EN 关掉 */
    }
    REG(GPT_IR) = 0u;
    REG(GPT_SR) = 0x3Fu;            /* W1C：清掉所有状态 */
    REG(GPT_PR) = 0u;
    REG(GPT_OCR1) = ocr1;
    if (irq_enable != 0u) {
        REG(GPT_IR) = 0x1u;        /* OF1IE */
    }
    /* CR：ENMOD=1（重新装载）+ CLKSRC=1（外设时钟）+ OM=001（比较后从 0 重计）
     *      + FRR=0（restart 模式）+ EN=1 */
    REG(GPT_CR) = (1u << 1) | (1u << 6) | (1u << 10) | 1u;
}

uint32_t a7_gpt_counter(void)
{
    return REG(GPT_CNT);
}

void a7_gpt_irq_clear(void)
{
    REG(GPT_SR) = 0x1u;             /* W1C：OF1 */
}

/* ========================= ARMv7 通用定时器 ========================= */
/* CNTP（非安全物理定时器）：TVAL 写一次就是一个周期，到期自动减到 0 并置
 * ISTATUS；频率取自 CNTFRQ（QEMU 填的是固定值，真砂由固件填）。
 * 中断号见 arkrtos_a7_platform.h 的 A7_TIMER_PPI：安全态下是 PPI 29。 */
volatile uint32_t a7_tick_reload;
volatile uint32_t a7_tick_irqn;
volatile uint32_t a7_tick_dmin = 0xFFFFFFFFu;
volatile uint32_t a7_tick_dmax;
static   uint64_t s_tick_stamp;
static   uint32_t s_tick_seen;

uint32_t a7_cntfrq(void)
{
    uint32_t v;
    __asm__ volatile ("mrc p15, 0, %0, c14, c0, 0" : "=r" (v));
    return v;
}

uint64_t a7_cntpct(void)
{
    uint32_t lo;
    uint32_t hi;
    __asm__ volatile ("mrrc p15, 0, %0, %1, c14" : "=r" (lo), "=r" (hi));
    return (((uint64_t)hi) << 32) | (uint64_t)lo;
}

void a7_timer_init(uint32_t hz)
{
    uint32_t frq = a7_cntfrq();
    uint32_t reload = (hz == 0u) ? 1000u : (frq / hz);

    if (reload == 0u) {
        reload = 1u;
    }
    a7_tick_reload = reload;

    __asm__ volatile ("mcr p15, 0, %0, c14, c2, 0" :: "r" (reload));  /* CNTP_TVAL */
    __asm__ volatile ("mcr p15, 0, %0, c14, c2, 1" :: "r" (1u));      /* CNTP_CTL: ENABLE */
    __asm__ volatile ("isb" ::: "memory");
}

/* ============================== IRQ 入口 ============================== */
volatile uint32_t a7_irq_count;
volatile uint32_t a7_last_iar;
volatile uint32_t a7_spurious;

/* 由 start.S 的 IRQ 向量调用（SVC 模式下、已保存 r0-r3/r12/lr）。
 * 这一层只认 GPT 一个中断源；其它号一律记 spurious 后 EOI，不静默吞掉。 */
void a7_irq_dispatch(void)
{
    uint32_t iar = a7_gic_ack();
    uint32_t irq = iar & 0x3FFu;

    a7_last_iar = iar;
    if (irq == 1020u || irq == 1023u) {
        /* 1020 spurious / 1023 security：没有可 EOI 的活动中断 */
        a7_spurious++;
        return;
    }
    if (irq == A7_TIMER_PPI || irq == A7_TIMER_PPI_NS) {
        /* 周期读数：先打时间戳再重装 TVAL（重装会让 ISTATUS 立刻清零，顺序
         * 反过来会把「重装开销」混进下一次的间隔里）。 */
        uint64_t now = a7_cntpct();
        if (s_tick_seen != 0u) {
            uint32_t d = (uint32_t)(now - s_tick_stamp);
            if (d < a7_tick_dmin) { a7_tick_dmin = d; }
            if (d > a7_tick_dmax) { a7_tick_dmax = d; }
        }
        s_tick_stamp = now;
        s_tick_seen = 1u;
        a7_tick_irqn = irq;
        /* 重装 TVAL 即完成一次确认（CNTP 没有独立的状态位）。
         * 29/30 两条都认：安全态是 29，无安全扩展的 GIC 上是 30。 */
        __asm__ volatile ("mcr p15, 0, %0, c14, c2, 0" :: "r" (a7_tick_reload));
        a7_irq_count++;
    } else if (irq == A7_GPT1_IRQ) {
        a7_gpt_irq_clear();
        a7_irq_count++;
    } else {
        a7_spurious++;
    }
    a7_gic_eoi(iar);
}

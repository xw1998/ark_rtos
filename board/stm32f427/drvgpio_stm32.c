/**
* @file drvgpio_stm32.c
* @brief STM32F427 GPIO 控制器 + EXTI 中断线（Linux 驱动写法，走同一条 shim）
* @details 这是**第二块板子上的第一份 Linux 写法驱动**，存在的理由只有一个：
*          证明「换平台只改板级」。i.MX6UL 的 gpio-mxc 证明了 shim 能跑通一种
*          控制器；如果只有它一份，任何"shim 其实按 i.MX 的形状写死了"的说法
*          都无法反驳。STM32F4 的 GPIO/EXTI 与 i.MX 的形状差得很远：
*
*            - **一个控制器 16 条线**（i.MX 是 32 条），一颗片子 11 个控制器
*              （A..K）⇒ 176 条线，而 shim 的 chip 表上限 8 个 ⇒ 只能是
*              「一个 bank 一个 gpio_chip」，与 Linux `pinctrl-stm32.c` 同形；
*            - **中断不是每片一个合并线**：16 条 EXTI 线是**全片共享**的，哪一
*              个 bank 的 pin 接到第 n 条线由 `SYSCFG_EXTICR` 的四位字段选，
*              一条线只能有一个来源。i.MX 的「每片两条合并线 + ISR 位图」在
*              这里根本不存在；
*            - **NVIC 向量是 7 条**（EXTI0..4 各一条，5..9 合并，10..15 合并），
*              所以级联是「7 个父线 → 1 个 16 线的子域」，不是「2 个父线」；
*            - **挂起位是写 1 清零**（`EXTI_PR`），且边沿/电平由 `RTSR`/`FTSR`
*              分别表达，而不是「一个 ICR 的两位编码」。
*
*          所以这份驱动的每一行都必须在 shim 的公共接口上表达，不能借用
*          i.MX 的任何假设 —— 它对不对，由 i.MX 完全不同的寄存器布局来证。
*
*          ## 边的划分（写清楚，免得"能编过"被读成"真板跑过"）
*
*          - **已验证**：宿主上用一个寄存器模型（`kernelsrc/tests/
*            test_ldrv_stm32gpio_host.c`）把 11 个 bank + EXTI + SYSCFG 三块
*            窗口做成 RAM，跑真的 `probe()` → `gpiochip_add_data()` →
*            `irq_domain_add_linear()` → `request_irq()` → 级联分发 →
*            `handle_edge_irq` 全链；断言逐条钉住寄存器写入（MODER/BSRR/
*            IMR/RTSR/FTSR/PR/EXTICR）、`gpio_to_irq` 的**拒绝语义**、7 条
*            父线的分组掩码、以及卸载时的回卷。
*          - **只到编译**：`arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb` 按目标
*            ABI 编过（`-Wall -Wextra -Werror`），证明这份代码不是 A7 专属。
*            本板（`board/stm32f427/`）**没有**开 `ARKRTOS_USE_LINUX_DRV`：
*            那个开关要求 `ARKRTOS_USE_IRQ=1`，而该 port 还没有中断控制器的
*            bring-up（NVIC 侧在 `arkrtos_port_*.c` 里只有异常入口）。所以
*            这份驱动的 `probe()` 现在没有任何一条量产路径会调到它 —— 这是
*            事实，不写成"已上板"。
*          - **没做**：电平型触发（`RTSR`/`FTSR` 双双清零的那种）被
*            `irq_set_type` 明确拒掉（`-EINVAL`），因为本层的流处理器在
*            `gpiochip_irqchip_add()` 时一次定死，边沿型用 `handle_edge_irq`
*            是对的那一半；电平型要另一个流处理器 + 出口守卫，属于单独一档。
*            `SWIER`（软件中断）没有接：它是调试手段，不是驱动契约。
*
* @author xw
* @date 2026.12.01
*/

#include "arkrtos_ldrv.h"
#include "drvgpio_stm32.h"

#if (ARKRTOS_USE_LINUX_DRV == 1)

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/gpio.h>
#include <linux/gpio/driver.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/module.h>

#define STM32_GPIO_BANKS       11u     /* GPIOA..GPIOK */
#define STM32_GPIO_PER_BANK    16u
#define STM32_EXTI_LINES       16u
#define STM32_EXTI_PARENTS     7u      /* EXTI0/1/2/3/4, EXTI9_5, EXTI15_10 */

/* 资源顺序（板级 platform_device 必须按这个次序填）：0..10 = GPIOA..GPIOK，
 * 11 = EXTI，12 = SYSCFG。顺序写在这里而不是"按名字找"，是因为 shim 的
 * `platform_get_resource()` 只认索引 —— 板级填错一格，probe 立刻 -ENODEV。 */
#define STM32_RES_GPIO0        0u
#define STM32_RES_EXTI         11u
#define STM32_RES_SYSCFG       12u

/* GPIO 寄存器偏移（RM0090 §8.4.1，每个 bank 0x400 字节） */
#define STM32_GPIO_MODER       0x00u
#define STM32_GPIO_OTYPER      0x04u
#define STM32_GPIO_OSPEEDR     0x08u
#define STM32_GPIO_PUPDR       0x0Cu
#define STM32_GPIO_IDR         0x10u
#define STM32_GPIO_ODR         0x14u
#define STM32_GPIO_BSRR        0x18u
#define STM32_GPIO_LCKR        0x1Cu
#define STM32_GPIO_AFRL        0x20u
#define STM32_GPIO_AFRH        0x24u

/* MODER 每个 pin 两位：00 输入 / 01 输出 / 10 复用 / 11 模拟 */
#define STM32_MODER_INPUT      0x0u
#define STM32_MODER_OUTPUT     0x1u
#define STM32_MODER_AF         0x2u
#define STM32_MODER_ANALOG     0x3u

/* EXTI 寄存器（RM0090 §12.3，基址 0x40013C00） */
#define STM32_EXTI_IMR         0x00u    /* 1 = 该线可以产生事件 */
#define STM32_EXTI_EMR         0x04u
#define STM32_EXTI_RTSR        0x08u    /* 上升沿使能 */
#define STM32_EXTI_FTSR        0x0Cu    /* 下降沿使能 */
#define STM32_EXTI_SWIER       0x10u
#define STM32_EXTI_PR          0x14u    /* 写 1 清零；只置位不清位 */

/* SYSCFG_EXTICR1..4（基址 0x40013800，偏移 0x08 起，每条线 4 位） */
#define STM32_SYSCFG_EXTICR(n) (0x08u + ((n) * 4u))

/* 板级驱动私有数据 */
struct stm32_gpio;

struct stm32_gpio_bank {
    struct gpio_chip     chip;
    void __iomem        *base;
    struct stm32_gpio   *parent;
    unsigned int         index;      /* 0 = GPIOA ... 10 = GPIOK */
};

struct stm32_gpio {
    struct stm32_gpio_bank banks[STM32_GPIO_BANKS];
    void __iomem          *exti;
    void __iomem          *syscfg;
    struct irq_chip        exti_chip;
    struct irq_domain     *domain;
    unsigned int           irq[STM32_EXTI_PARENTS];
    unsigned int           irq_num;
    unsigned int           chips_added;
};

/* chip->label 是静态字符串：`dev_name()` 的生命周期跟着 pdev，而 chip 的
 * label 只做诊断打印，所以这里用常量，不借 pdev 的字符串。 */
static const char *const s_bank_label[STM32_GPIO_BANKS] = {
    "stm32-gpio-a", "stm32-gpio-b", "stm32-gpio-c", "stm32-gpio-d",
    "stm32-gpio-e", "stm32-gpio-f", "stm32-gpio-g", "stm32-gpio-h",
    "stm32-gpio-i", "stm32-gpio-j", "stm32-gpio-k"
};

/* 7 条 NVIC 向量各自覆盖的 EXTI 线区间：前五条一对一，后两条合并。 */
static const unsigned int s_group_lo[STM32_EXTI_PARENTS] = {
    0u, 1u, 2u, 3u, 4u, 5u, 10u
};
static const unsigned int s_group_hi[STM32_EXTI_PARENTS] = {
    0u, 1u, 2u, 3u, 4u, 9u, 15u
};

/* ---------------------------------------------------------------
 * GPIO 侧：bank 的七个回调（Linux pinctrl-stm32 的同一组语义）
 * --------------------------------------------------------------- */

static struct stm32_gpio_bank *stm32_bank_of(struct gpio_chip *chip)
{
    return container_of(chip, struct stm32_gpio_bank, chip);
}

static int stm32_gpio_get_direction(struct gpio_chip *chip, unsigned int offset)
{
    struct stm32_gpio_bank *bank = stm32_bank_of(chip);
    u32 moder;

    if (offset >= STM32_GPIO_PER_BANK) {
        return -EINVAL;
    }
    moder = (readl(bank->base + STM32_GPIO_MODER) >> (offset * 2u)) & 0x3u;
    if (moder == STM32_MODER_INPUT) {
        return 1;                   /* gpio_chip 约定：1 = 输入 */
    }
    if (moder == STM32_MODER_OUTPUT) {
        return 0;
    }
    /* 复用 / 模拟：这一档「问不出来」。不猜成输入或输出 —— 猜错会让上层
     * 的 `gpiod_get_direction()` 静默走错分支。 */
    return -EINVAL;
}

static int stm32_gpio_direction_input(struct gpio_chip *chip, unsigned int offset)
{
    struct stm32_gpio_bank *bank = stm32_bank_of(chip);
    u32 moder;

    if (offset >= STM32_GPIO_PER_BANK) {
        return -EINVAL;
    }
    moder = readl(bank->base + STM32_GPIO_MODER);
    moder &= ~(0x3u << (offset * 2u));
    moder |= (STM32_MODER_INPUT << (offset * 2u));
    writel(moder, bank->base + STM32_GPIO_MODER);
    return 0;
}

static int stm32_gpio_direction_output(struct gpio_chip *chip, unsigned int offset,
                                       int value)
{
    struct stm32_gpio_bank *bank = stm32_bank_of(chip);
    u32 moder;

    if (offset >= STM32_GPIO_PER_BANK) {
        return -EINVAL;
    }
    /* 顺序有讲究：**先**把输出电平写进 ODR，**再**把引脚切成输出。反过来的
     * 话，切模式的那一瞬间引脚会按 ODR 的旧值输出 —— 接在继电器/使能脚上
     * 就是一次窄脉冲。BSRR 的写 1 置位 / 高 16 位写 1 复位，两个方向都不会
     * 读改写，所以对同端口的其它 pin 无副作用。 */
    writel((value != 0) ? BIT(offset) : (BIT(offset) << 16u),
           bank->base + STM32_GPIO_BSRR);
    moder = readl(bank->base + STM32_GPIO_MODER);
    moder &= ~(0x3u << (offset * 2u));
    moder |= (STM32_MODER_OUTPUT << (offset * 2u));
    writel(moder, bank->base + STM32_GPIO_MODER);
    return 0;
}

static int stm32_gpio_get(struct gpio_chip *chip, unsigned int offset)
{
    struct stm32_gpio_bank *bank = stm32_bank_of(chip);

    if (offset >= STM32_GPIO_PER_BANK) {
        return -EINVAL;
    }
    /* 读 IDR 而不是 ODR：IDR 是**引脚**电平（输出时由输出级回灌）。读 ODR
     * 会把「输出被外部拉死」读成「我们想输出 1」—— 诊断就失去意义。 */
    return (readl(bank->base + STM32_GPIO_IDR) & BIT(offset)) ? 1 : 0;
}

static void stm32_gpio_set(struct gpio_chip *chip, unsigned int offset, int value)
{
    struct stm32_gpio_bank *bank = stm32_bank_of(chip);

    if (offset >= STM32_GPIO_PER_BANK) {
        return;
    }
    writel((value != 0) ? BIT(offset) : (BIT(offset) << 16u),
           bank->base + STM32_GPIO_BSRR);
}

/* ---------------------------------------------------------------
 * EXTI 侧：线 → bank 的路由（Linux 里这是 pinctrl 的活）
 * ---------------------------------------------------------------
 * 一条 EXTI 线只能有一个来源。这里把「哪个 bank 的 pin 接到第 n 条线」做成
 * 显式 API，而不是让 `to_irq()` 顺手改寄存器 —— `gpio_to_irq()` 是只读查询
 * 语义，改硬件会让人在 `gpiod_to_irq()` 这种"看一眼"的调用里踩到配置副作用。
 * --------------------------------------------------------------- */
/* 软件侧的归属表：0xFF = 还没分配过。为什么不能只看寄存器：`EXTICR` 的
 * 复位值是 0，读出来永远「像」GPIOA 占着，分不出「GPIOA 真在用」与「没人
 * 配过」。硬件事实（复位值 ⇒ GPIOA）与软件事实（谁显式要过）分开记，两者
 * 都不篡改：`route()` 判归属看这张表，`to_irq()` 判「这个 bank 的针真的接到
 * 这条线上」看寄存器。 */
static uint8 s_exti_owner[STM32_EXTI_LINES] = {
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu
};

static int stm32_exti_route(struct stm32_gpio *ctl, unsigned int index,
                            unsigned int pin)
{
    u32 reg;
    u32 shift;

    if ((pin >= STM32_EXTI_LINES) || (index >= STM32_GPIO_BANKS)) {
        return -EINVAL;
    }
    if ((s_exti_owner[pin] != 0xFFu) && (s_exti_owner[pin] != index)) {
        return -EBUSY;              /* 一条线只能有一个来源 */
    }
    reg = STM32_SYSCFG_EXTICR(pin / 4u);
    shift = (pin % 4u) * 4u;
    writel((readl(ctl->syscfg + reg) & ~(0xFu << shift)) | ((u32)index << shift),
           ctl->syscfg + reg);
    s_exti_owner[pin] = (uint8)index;
    return 0;
}

/* 探测成功的控制器：板级的 `stm32_gpio_route_exti()` 与读数组接口都从
 * "控制器"下手，而平台设备是板级静态表，所以这里记一个指针。
 * 本板只有一颗片子（一块 board 一条总线），一个指针是事实而不是局限。 */
static struct stm32_gpio *s_stm32_ctl;

static int stm32_gpio_to_irq(struct gpio_chip *chip, unsigned int offset)
{
    struct stm32_gpio_bank *bank = stm32_bank_of(chip);
    struct stm32_gpio *ctl = bank->parent;
    u32 cur;
    unsigned int virq;

    if ((ctl == (struct stm32_gpio *)0) ||
        (ctl->domain == (struct irq_domain *)0)) {
        return -ENOSYS;             /* 没有 EXTI 域：不猜编号 */
    }
    if (offset >= STM32_EXTI_LINES) {
        return -EINVAL;
    }
    /* pin 号即线号；只有 EXTICR 确实把这个 bank 接到这条线上，才存在
     * 「这个引脚的中断」这件事。没路由就 -ENXIO —— 与 Linux 的
     * `irq_find_mapping()` 查不到时回 0 是同一类语义：响亮地说"没有"。 */
    cur = (readl(ctl->syscfg + STM32_SYSCFG_EXTICR(offset / 4u)) >>
           ((offset % 4u) * 4u)) & 0xFu;
    if (cur != bank->index) {
        return -ENXIO;
    }
    virq = irq_find_mapping(ctl->domain, (irq_hw_number_t)offset);
    return (virq != 0u) ? (int)virq : -ENXIO;
}

/* ---------------------------------------------------------------
 * EXTI 的 irq_chip：四条回调都落到真寄存器
 * --------------------------------------------------------------- */
static struct stm32_gpio *stm32_exti_of(struct irq_data *d)
{
    return (struct stm32_gpio *)irq_data_get_irq_chip_data(d);
}

static unsigned int stm32_exti_line(struct irq_data *d)
{
    /* e.g. virq 来自本域时 hwirq < 16；越界值在回调里一律"什么都不做"，
     * 不夹到 0 位 —— 夹位会把一条不存在的线变成"线 0 被动了"。 */
    return (unsigned int)irqd_to_hwirq(d);
}

static void stm32_exti_mask(struct irq_data *d)
{
    struct stm32_gpio *ctl = stm32_exti_of(d);
    unsigned int line = stm32_exti_line(d);

    if ((ctl != (struct stm32_gpio *)0) && (line < STM32_EXTI_LINES)) {
        clrbits_le32(ctl->exti + STM32_EXTI_IMR, BIT(line));
    }
}

static void stm32_exti_unmask(struct irq_data *d)
{
    struct stm32_gpio *ctl = stm32_exti_of(d);
    unsigned int line = stm32_exti_line(d);

    if ((ctl != (struct stm32_gpio *)0) && (line < STM32_EXTI_LINES)) {
        setbits_le32(ctl->exti + STM32_EXTI_IMR, BIT(line));
    }
}

static void stm32_exti_ack(struct irq_data *d)
{
    struct stm32_gpio *ctl = stm32_exti_of(d);
    unsigned int line = stm32_exti_line(d);

    if ((ctl != (struct stm32_gpio *)0) && (line < STM32_EXTI_LINES)) {
        /* 写 1 清零：整字写，只有这一位是 1，别的线的挂起位不受影响。 */
        writel(BIT(line), ctl->exti + STM32_EXTI_PR);
    }
}

static int stm32_exti_set_type(struct irq_data *d, unsigned int type)
{
    struct stm32_gpio *ctl = stm32_exti_of(d);
    unsigned int line = stm32_exti_line(d);
    u32 mask;
    u32 rtsr;
    u32 ftsr;

    if ((ctl == (struct stm32_gpio *)0) || (line >= STM32_EXTI_LINES)) {
        return -EINVAL;
    }
    switch (type & (unsigned int)IRQ_TYPE_SENSE_MASK) {
    case IRQ_TYPE_EDGE_RISING:
    case IRQ_TYPE_EDGE_FALLING:
    case IRQ_TYPE_EDGE_BOTH:
        break;
    case IRQ_TYPE_NONE:
        /* 「由驱动后面再设」：不动 RTSR/FTSR，返回 0 让 request_irq 继续。 */
        return 0;
    default:
        /* 电平型：RTSR/FTSR 双双清零才是电平，但本层的流处理器在
         * gpiochip_irqchip_add() 时定死（这一档用 handle_edge_irq）。
         * 用边沿的流处理器去跑电平线就是活锁，所以明确拒绝。 */
        return -EINVAL;
    }
    mask = BIT(line);
    rtsr = readl(ctl->exti + STM32_EXTI_RTSR);
    ftsr = readl(ctl->exti + STM32_EXTI_FTSR);
    rtsr &= ~mask;
    ftsr &= ~mask;
    if ((type & (unsigned int)IRQ_TYPE_EDGE_RISING) != 0u) {
        rtsr |= mask;
    }
    if ((type & (unsigned int)IRQ_TYPE_EDGE_FALLING) != 0u) {
        ftsr |= mask;
    }
    writel(rtsr, ctl->exti + STM32_EXTI_RTSR);
    writel(ftsr, ctl->exti + STM32_EXTI_FTSR);
    return 0;
}

/* 域回调：映射建立时把「谁处理这条线」定下来。Linux 的 irq-stm32-exti 在
 * 自己的 map 里做的也是这两行（chip + 流处理器 + chip_data）。 */
static int stm32_exti_domain_map(struct irq_domain *domain, unsigned int virq,
                                 irq_hw_number_t hwirq)
{
    struct stm32_gpio *ctl = (struct stm32_gpio *)domain->host_data;

    (void)hwirq;
    irq_set_chip_and_handler(virq, &ctl->exti_chip, handle_edge_irq);
    irq_set_chip_data(virq, ctl);
    return 0;
}

static const struct irq_domain_ops stm32_exti_domain_ops = {
    (int (*)(struct irq_domain *, struct device_node *, const u32 *,
             unsigned int, unsigned long *, unsigned int *))0,  /* xlate：没有 phandle */
    stm32_exti_domain_map,
    (void (*)(struct irq_domain *, unsigned int))0            /* unmap：域注销时统一清 */
};

/* ---------------------------------------------------------------
 * 级联：7 条 NVIC 向量，每条只扫自己那一段 EXTI 线
 * ---------------------------------------------------------------
 * 不合并成一个 16 位的扫描，是因为 `EXTI9_5` 与 `EXTI15_10` 两条向量上各有
 * 5/6 条线同时在挂起；一个"扫全部"的处理器会让「线 0 挂起」在 `EXTI0` 向量
 * 里被处理一次、在别的向量里被跳过 —— 行为对，但读数对不上，而且真硅上
 * 处理完 0 号线之后 PR 已清，第二个向量再扫是白扫。按区间扫，读数是硬件事实。
 * --------------------------------------------------------------- */
static void stm32_exti_dispatch(struct irq_desc *desc, unsigned int lo,
                                unsigned int hi)
{
    struct stm32_gpio *ctl = (struct stm32_gpio *)irq_desc_get_handler_data(desc);
    struct irq_chip *parent = irq_desc_get_chip(desc);
    u32 pending;
    u32 range;

    if (ctl == (struct stm32_gpio *)0) {
        return;
    }
    range = 0u;
    {
        unsigned int i;

        for (i = lo; i <= hi; i++) {
            range |= BIT(i);
        }
    }
    chained_irq_enter(parent, desc);
    /* 只认「已使能（IMR）且挂起（PR）」的位：PR 也可能因为 SWIER 或电平残留
     * 置位，而没被 request_irq 的线不该进核心。 */
    pending = readl(ctl->exti + STM32_EXTI_PR) &
              readl(ctl->exti + STM32_EXTI_IMR) & range;
    while (pending != 0u) {
        unsigned int line = (unsigned int)__ffs(pending);
        unsigned int virq = irq_find_mapping(ctl->domain, (irq_hw_number_t)line);

        pending &= pending - 1u;
        if (virq != 0u) {
            /* 挂起位由子线的 `irq_ack()`（写 PR）清，不在处理器里清：
             * 「谁应答」只有一处，重复写 PR 会让「忘记应答」看起来像
             * 「应答过了」。 */
            generic_handle_irq(virq);
        }
    }
    chained_irq_exit(parent, desc);
}

#define STM32_EXTI_GROUP_FN(n)                                               \
    static void stm32_exti_group##n(struct irq_desc *desc)                   \
    {                                                                        \
        stm32_exti_dispatch(desc, s_group_lo[n], s_group_hi[n]);             \
    }

STM32_EXTI_GROUP_FN(0)
STM32_EXTI_GROUP_FN(1)
STM32_EXTI_GROUP_FN(2)
STM32_EXTI_GROUP_FN(3)
STM32_EXTI_GROUP_FN(4)
STM32_EXTI_GROUP_FN(5)
STM32_EXTI_GROUP_FN(6)

static const irq_flow_handler_t s_group_handlers[STM32_EXTI_PARENTS] = {
    stm32_exti_group0, stm32_exti_group1, stm32_exti_group2,
    stm32_exti_group3, stm32_exti_group4, stm32_exti_group5,
    stm32_exti_group6
};

/* ---------------------------------------------------------------
 * probe / remove
 * --------------------------------------------------------------- */
static void stm32_gpio_fill_chip(struct stm32_gpio_bank *bank,
                                struct device *parent)
{
    bank->chip.label           = s_bank_label[bank->index];
    bank->chip.parent          = parent;
    bank->chip.base            = -1;                /* 顺序分配编号 */
    bank->chip.ngpio           = (int)STM32_GPIO_PER_BANK;
    bank->chip.get_direction   = stm32_gpio_get_direction;
    bank->chip.direction_input = stm32_gpio_direction_input;
    bank->chip.direction_output = stm32_gpio_direction_output;
    bank->chip.get             = stm32_gpio_get;
    bank->chip.set             = stm32_gpio_set;
    bank->chip.to_irq          = stm32_gpio_to_irq;
}

static void stm32_gpio_unwind(struct stm32_gpio *ctl)
{
    unsigned int i;

    for (i = ctl->irq_num; i > 0u; i--) {
        (void)irq_set_chained_handler_and_data(ctl->irq[i - 1u],
                                               (irq_flow_handler_t)0, (void *)0);
    }
    ctl->irq_num = 0u;
    if (ctl->domain != (struct irq_domain *)0) {
        (void)irq_domain_remove(ctl->domain);
        ctl->domain = (struct irq_domain *)0;
    }
    while (ctl->chips_added > 0u) {
        ctl->chips_added--;
        gpiochip_remove(&ctl->banks[ctl->chips_added].chip);
    }
}

static int stm32_gpio_probe(struct platform_device *pdev)
{
    struct stm32_gpio *ctl;
    const struct resource *res;
    unsigned long exti_start;
    unsigned int i;
    int ret;

    if (!pdev) {
        return -EINVAL;
    }
    ctl = devm_kzalloc(&pdev->dev, sizeof(*ctl), GFP_KERNEL);
    if (!ctl) {
        dev_err(&pdev->dev, "out of memory for controller\n");
        return -ENOMEM;
    }

    for (i = 0u; i < STM32_GPIO_BANKS; i++) {
        res = platform_get_resource(pdev, IORESOURCE_MEM, STM32_RES_GPIO0 + i);
        if (!res) {
            dev_err(&pdev->dev, "no MEM resource for bank %u\n", i);
            return -ENODEV;
        }
        ctl->banks[i].base = devm_platform_ioremap_resource(pdev,
                                                           STM32_RES_GPIO0 + i);
        if (IS_ERR(ctl->banks[i].base)) {
            dev_err(&pdev->dev, "cannot map bank %u (%d)\n", i,
                    (int)PTR_ERR(ctl->banks[i].base));
            return (int)PTR_ERR(ctl->banks[i].base);
        }
        ctl->banks[i].index = i;
        ctl->banks[i].parent = ctl;
    }
    res = platform_get_resource(pdev, IORESOURCE_MEM, STM32_RES_EXTI);
    if (!res) {
        dev_err(&pdev->dev, "no MEM resource for EXTI\n");
        return -ENODEV;
    }
    exti_start = (unsigned long)res->start;
    ctl->exti = devm_platform_ioremap_resource(pdev, STM32_RES_EXTI);
    if (IS_ERR(ctl->exti)) {
        return (int)PTR_ERR(ctl->exti);
    }
    res = platform_get_resource(pdev, IORESOURCE_MEM, STM32_RES_SYSCFG);
    if (!res) {
        dev_err(&pdev->dev, "no MEM resource for SYSCFG\n");
        return -ENODEV;
    }
    ctl->syscfg = devm_platform_ioremap_resource(pdev, STM32_RES_SYSCFG);
    if (IS_ERR(ctl->syscfg)) {
        return (int)PTR_ERR(ctl->syscfg);
    }

    ctl->irq_num = 0u;
    for (i = 0u; i < STM32_EXTI_PARENTS; i++) {
        int irq = platform_get_irq(pdev, i);

        if (irq <= 0) {
            break;                  /* 板级只给前几条也算数（诊断用） */
        }
        ctl->irq[ctl->irq_num] = (unsigned int)irq;
        ctl->irq_num++;
    }

    for (i = 0u; i < STM32_GPIO_BANKS; i++) {
        stm32_gpio_fill_chip(&ctl->banks[i], &pdev->dev);
        ret = gpiochip_add_data(&ctl->banks[i].chip, &ctl->banks[i]);
        if (ret) {
            dev_err(&pdev->dev, "cannot add gpio chip %u (%d)\n", i, ret);
            stm32_gpio_unwind(ctl);
            return ret;
        }
        ctl->chips_added++;
    }

    ctl->exti_chip.name         = "stm32-exti";
    ctl->exti_chip.irq_mask     = stm32_exti_mask;
    ctl->exti_chip.irq_unmask   = stm32_exti_unmask;
    ctl->exti_chip.irq_ack      = stm32_exti_ack;
    ctl->exti_chip.irq_set_type = stm32_exti_set_type;

    if (ctl->irq_num > 0u) {
        /* `dev.of_node` 在 shim 里是 const（静态表只读），域要的却是可写的
         * 节点指针（Linux 同签名）。这里显式去掉限定符：域只把它当身份用，
         * 不改它。 */
        ctl->domain = irq_domain_add_linear((struct device_node *)pdev->dev.of_node,
                                            STM32_EXTI_LINES,
                                            &stm32_exti_domain_ops, ctl);
        if (ctl->domain == (struct irq_domain *)0) {
            dev_err(&pdev->dev, "cannot create EXTI domain\n");
            stm32_gpio_unwind(ctl);
            return -ENOMEM;
        }
        /* 立刻把 16 条线全建出来：`gpio_to_irq()` 是查询口，不能因为"还没人
         * 用过这条线"就查不到编号（查不到与没路由长得一样，会让调试多走一
         * 圈）。16 条定长账，代价比一条运行期失败路径便宜。 */
        for (i = 0u; i < STM32_EXTI_LINES; i++) {
            if (irq_create_mapping(ctl->domain, (irq_hw_number_t)i) == 0u) {
                dev_err(&pdev->dev, "cannot map EXTI line %u\n", i);
                stm32_gpio_unwind(ctl);
                return -ENOMEM;
            }
        }
        for (i = 0u; i < ctl->irq_num; i++) {
            ret = irq_set_chained_handler_and_data(ctl->irq[i],
                                                   s_group_handlers[i], ctl);
            if (ret) {
                dev_err(&pdev->dev, "cannot chain irq %u (%d)\n", ctl->irq[i], ret);
                stm32_gpio_unwind(ctl);
                return ret;
            }
        }
    }

    dev_set_drvdata(&pdev->dev, ctl);
    s_stm32_ctl = ctl;
    dev_info(&pdev->dev,
             "stm32-gpio banks=%u ngpio=%u exti_base=0x%lx irq=%u "
             "moder_a=0x%08lx exti_imr=0x%08lx\n",
             (unsigned)STM32_GPIO_BANKS,
             (unsigned)(STM32_GPIO_BANKS * STM32_GPIO_PER_BANK),
             exti_start, ctl->irq_num,
             (unsigned long)readl(ctl->banks[0].base + STM32_GPIO_MODER),
             (unsigned long)readl(ctl->exti + STM32_EXTI_IMR));
    return 0;
}

static int stm32_gpio_remove(struct platform_device *pdev)
{
    struct stm32_gpio *ctl = (struct stm32_gpio *)dev_get_drvdata(&pdev->dev);

    if (!ctl) {
        return 0;
    }
    stm32_gpio_unwind(ctl);
    if (s_stm32_ctl == ctl) {
        s_stm32_ctl = (struct stm32_gpio *)0;
    }
    return 0;
}

static const struct of_device_id stm32_gpio_of_match[] = {
    { .compatible = "st,stm32f4-gpio" },
    { /* sentinel */ }
};

static struct platform_driver stm32_gpio_driver = {
    .probe = stm32_gpio_probe,
    .remove = stm32_gpio_remove,
    .name = "stm32f4-gpio",
    .of_match_table = stm32_gpio_of_match,
};

module_platform_driver(stm32_gpio_driver);

MODULE_LICENSE("GPL");   /* 元信息只有名字（见 linux/module.h），没有任何 GPL 代码 */
MODULE_AUTHOR("Ark RTOS");
MODULE_DESCRIPTION("STM32F427 GPIO controller + EXTI (source-level port)");

/**
* @brief 板级登记入口：把一个 GPIO 控制器 + EXTI 的平台设备挂到总线上
* @details 板级（`arkrtos_board.c`）在开 `ARKRTOS_USE_LINUX_DRV` 时调一次。
*          资源表由板级给：11 个 bank、EXTI、SYSCFG 的物理基址都是从数据手册
*          抄的事实，不该写在驱动里（驱动要能搬到 F429/F407 上）。
*/
static const struct resource s_stm32_res[] = {
    { 0x40020000u, 0x400203FFu, "gpioa", IORESOURCE_MEM },
    { 0x40020400u, 0x400207FFu, "gpiob", IORESOURCE_MEM },
    { 0x40020800u, 0x40020BFFu, "gpioc", IORESOURCE_MEM },
    { 0x40020C00u, 0x40020FFFu, "gpiod", IORESOURCE_MEM },
    { 0x40021000u, 0x400213FFu, "gpioe", IORESOURCE_MEM },
    { 0x40021400u, 0x400217FFu, "gpiof", IORESOURCE_MEM },
    { 0x40021800u, 0x40021BFFu, "gpiog", IORESOURCE_MEM },
    { 0x40021C00u, 0x40021FFFu, "gpioh", IORESOURCE_MEM },
    { 0x40022000u, 0x400223FFu, "gpioi", IORESOURCE_MEM },
    { 0x40022400u, 0x400227FFu, "gpioj", IORESOURCE_MEM },
    { 0x40022800u, 0x40022BFFu, "gpiok", IORESOURCE_MEM },
    { 0x40013C00u, 0x40013FFFu, "exti",  IORESOURCE_MEM },
    { 0x40013800u, 0x40013BFFu, "syscfg", IORESOURCE_MEM },
    /* NVIC 向量号来自 RM0090 §10.2 的那张表；这一档里它们是"父线编号"，
     * 由 port 层翻译成 Ark 的内核账本编号（见 arkrtos_port_irq_table）。 */
    { 6u,  6u,  "exti0",     IORESOURCE_IRQ | IORESOURCE_IRQ_HIGHEDGE },
    { 7u,  7u,  "exti1",     IORESOURCE_IRQ | IORESOURCE_IRQ_HIGHEDGE },
    { 8u,  8u,  "exti2",     IORESOURCE_IRQ | IORESOURCE_IRQ_HIGHEDGE },
    { 9u,  9u,  "exti3",     IORESOURCE_IRQ | IORESOURCE_IRQ_HIGHEDGE },
    { 10u, 10u, "exti4",     IORESOURCE_IRQ | IORESOURCE_IRQ_HIGHEDGE },
    { 23u, 23u, "exti9_5",   IORESOURCE_IRQ | IORESOURCE_IRQ_HIGHEDGE },
    { 40u, 40u, "exti15_10", IORESOURCE_IRQ | IORESOURCE_IRQ_HIGHEDGE }
};

static struct platform_device s_stm32_dev = {
    .name = "stm32f4-gpio",
    .id = -1,
    .resource = s_stm32_res,
    .num_resources = (u32)ARRAY_SIZE(s_stm32_res)
};

/**
* @brief 把某个 bank 的第 pin 号引脚接到 EXTI 第 pin 号线
* @return 0 成功；-ENODEV 控制器还没 probe；-EINVAL 越界；-EBUSY 已被别的 bank 占用
*/
int stm32_gpio_route_exti(unsigned int bank, unsigned int pin)
{
    if (s_stm32_ctl == (struct stm32_gpio *)0) {
        return -ENODEV;
    }
    return stm32_exti_route(s_stm32_ctl, bank, pin);
}

/**
* @brief 读一路 bank 的方向/电平/中断使能（演示与门禁对账用）
* @return 0 成功；-ENODEV 控制器还没 probe；-EINVAL 出参为空或 bank 越界
*/
int stm32_gpio_stat(unsigned int bank, uint32 *moder, uint32 *idr, uint32 *odr,
                    uint32 *exti_imr, int32 *virq_base)
{
    struct stm32_gpio_bank *b;

    if ((moder == (uint32 *)0) || (idr == (uint32 *)0) ||
        (odr == (uint32 *)0) || (exti_imr == (uint32 *)0) ||
        (virq_base == (int32 *)0)) {
        return -EINVAL;
    }
    if ((s_stm32_ctl == (struct stm32_gpio *)0) || (bank >= STM32_GPIO_BANKS)) {
        return -ENODEV;
    }
    b = &s_stm32_ctl->banks[bank];
    *moder    = readl(b->base + STM32_GPIO_MODER);
    *idr      = readl(b->base + STM32_GPIO_IDR);
    *odr      = readl(b->base + STM32_GPIO_ODR);
    *exti_imr = readl(s_stm32_ctl->exti + STM32_EXTI_IMR);
    *virq_base = (s_stm32_ctl->domain != (struct irq_domain *)0)
                     ? (int32)s_stm32_ctl->domain->virq_base : -1;
    return 0;
}

/**
* @brief 板级：登记 STM32F4 GPIO/EXTI 的平台设备（失败 = 响亮返回）
* @return 0 成功；负 = 总线拒绝
*/
int stm32_gpio_board_register(void)
{
    return platform_device_register(&s_stm32_dev);
}

void stm32_gpio_board_unregister(void)
{
    platform_device_unregister(&s_stm32_dev);
}

#endif /* ARKRTOS_USE_LINUX_DRV */

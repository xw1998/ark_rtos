/**
* @file drvgpio_mxc.c
* @brief 首个「Linux 驱动源码级移植」驱动：i.MX6UL GPIO 控制器（gpio-mxc）
* @details 这份驱动**按 Linux 驱动的写法**写：`platform_driver` + `probe()` +
*          `gpio_chip` 回调 + `irq_chip` + `irq_domain` + `readl/writel` +
*          `devm_*` + `of_match_table`。它一行都不依赖 Lark 私有 API —— 只有
*          在 `kernelsrc/linuxshim/` 那一层上才编得过，这正是这一层的验收
*          方式：**换一块芯片时，把 Linux 的驱动源码拿过来，编译错误只应该
*          出现在"这层没实现的那个 API"上，而不是"整个驱动都要重写"。**
*
*          寄存器口径（i.MX6UL/6ULL RM 第 32 章，GPIO1 基址 0x0209C000，每路
*          步长 0x4000；以下偏移对 5 路 GPIO 相同，整块寄存器窗口共 0x20 字节）：
*            DR(0x00)        数据寄存器；写 = 驱动输出，读 = 输出时读回写入值、
*                            输入时读回引脚状态（RM 32.5.1）
*            GDIR(0x04)      1 = 输出，0 = 输入
*            PSR(0x08)       引脚采样值（只读）
*            ICR1(0x0C)      低 16 线的中断配置（每线 2 位）
*            ICR2(0x10)      高 16 线的中断配置
*            IMR(0x14)       每线屏蔽（1 = 允许）
*            ISR(0x18)       每线挂起（写 1 清）
*            EDGE_SEL(0x1C)  双边沿覆盖位（1 = 该线检测上下沿，ICR 被忽略）
*
*          ICR 每线两位：00 = 低电平、01 = 高电平、10 = 上升沿、11 = 下降沿
*          （RM 32.6.1）。**注意 QEMU 模型的两处边界，它们决定了本档能验证什么**：
*            1) `imx_gpio_set_all_int_lines()` 只在电平/边沿条件成立时**置** ISR
*               位，**从不自动清**；清只能靠软件写 ISR。所以每次改 ICR 之后
*               必须自己写一次 ISR 把旧挂起抹掉（Linux gpio-mxc 同样这么做），
*               否则"上一次还挂着的位"会被当成新事件。
*            2) 写 GDIR/ICR1/ICR2/ISR/EDGE_SEL 都会立刻按当前 PSR 重新评估，
*               而 PSR 复位为 0。于是**电平低有效在纯软件下就能置起 ISR**：
*               写 ICR=00 的瞬间 0 == PSR[line] 成立，ISR 位立刻置起来，
*               IMR 一开就是一条真中断。前提是这条线是**输入**（GDIR=0）——
*               QEMU 10/11 起方向守卫已按真硅修正，输出引脚不回灌 PSR、
*               也不评估中断（≤9.2 那版守卫写反了，只在输出时才评估）。
*               边沿型在 QEMU 上不可验证（EVK 上没有器件去驱动 GPIO 输入，
*               PSR 永远不变），本档不假装能验。
*            3) QEMU v9.0 的 `fsl-imx6ul.c` 没有给 imx_gpio 打开
*               `has-upper-pin-irq`，所以全部 32 线的 `isr & imr` 都从
*               `irq[0]`（低 16 线那一条合并线）出去，`irq[1]` 永远不拉。
*               真硅上 16..31 线走 HIGH 那条，所以两条都要挂级联处理器 ——
*               处理器扫的是整 32 位 ISR&IMR，两种硬件都对。
*
*          **中断链的形状**（与 Linux 完全同构）：
*            GIC SPI（板级给的扁平号 98/99 …）
*              → `arkrtos_irq_dispatch()`（本内核的中断账本）
*              → `ldrv_irq_chained_adapter` → 本文件的 `mxc_gpio_irq_handler`
*              → `generic_handle_irq(virq)`（域把线偏移翻成 virq）
*              → `handle_level_irq`（屏蔽 → 应答 → 跑 action → 放开）
*              → `request_irq()` 挂上的客户端处理器（drvgpiokey.c）
*          所以 `gpio_to_irq()` 返回的是**域分配的 virq**（160 + 32*bank + 线），
*          不再是"合并中断号 + 偏移"—— 那个旧口径在 bank 之间会重叠
*          （bank0 的 66..97 与 bank1 的 67..98 抢同一个号），域正是为消除
*          这个而存在。
*
*          边界：不实现开漏/上下拉（那在 IOMUXC，不在 GPIO 控制器里）、
*          不做 runtime PM、不实现 EDGE_SEL 之外的唤醒源。
*
*          为什么这个文件在 board/ 而不是 kernelsrc/src/：它是**这颗芯片**的
*          驱动，寄存器偏移、线数、compatible 都是 i.MX6UL 的事实。内核核心
*          （kernelsrc/src）不许出现芯片名，否则换平台时就得动内核。板级目录
*          提供驱动、内核只留一个契约钩子（`arkrtos_ldrv_register_builtin_drivers()`
*          声明在 arkrtos_ldrv.h），结构门禁 `hw-decoupling` 钉住这条边界。
*          换一颗芯片 = 复制这个文件改寄存器口径，内核一行不动。
*/
#include "arkrtos_ldrv.h"

#if (ARKRTOS_USE_LINUX_DRV == 1)

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/gpio.h>
#include <linux/gpio/driver.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/module.h>

#define GPIO_DR         0x00u
#define GPIO_GDIR       0x04u
#define GPIO_PSR        0x08u
#define GPIO_ICR1       0x0Cu
#define GPIO_ICR2       0x10u
#define GPIO_IMR        0x14u
#define GPIO_ISR        0x18u
#define GPIO_EDGE_SEL   0x1Cu
/* 注意：没有 GPIO_DR_SET/CLEAR/TOGGLE —— 这一代 GPIO 的寄存器窗口只到
 * EDGE_SEL(0x1C)，见文件头。 */

#define MXC_GPIO_NR_LINES 32u
/* 板级最多几路 GPIO 控制器（i.MX6UL 是 5 路）。只用于"读数表"的容量，
 * 编译期常量，不参与任何逻辑判断。 */
#define MXC_GPIO_MAX_PORTS 8u

struct mxc_gpio_port {
    void __iomem *base;
    struct gpio_chip chip;
    struct irq_chip irq_chip;
    unsigned int irq[2];        /* 0 = 低 16 线合并线，1 = 高 16 线（真硅上有） */
    unsigned int irq_num;       /* 实际拿到的条数：0/1/2 */
};

/* 读数表：probe 成功的 port 按顺序登记，`mxc_gpio_irq_stat()` 用它给演示
 * 与门禁读寄存器。它是板级私有 API（声明就近放在调用方，与 imx_ecspi_stat
 * 同做法），核心与 shim 一行都不知道它。 */
static struct mxc_gpio_port *s_mxc_ports[MXC_GPIO_MAX_PORTS];

static int mxc_port_register(struct mxc_gpio_port *port)
{
    unsigned int i;

    for(i = 0u; i < MXC_GPIO_MAX_PORTS; i++)
    {
        if(s_mxc_ports[i] == (struct mxc_gpio_port *)0)
        {
            s_mxc_ports[i] = port;
            return (int)i;
        }
    }
    return -ENOMEM;
}

static void mxc_port_unregister(struct mxc_gpio_port *port)
{
    unsigned int i;

    for(i = 0u; i < MXC_GPIO_MAX_PORTS; i++)
    {
        if(s_mxc_ports[i] == port)
        {
            s_mxc_ports[i] = (struct mxc_gpio_port *)0;
        }
    }
}

/**
* @brief 读一路控制器的中断寄存器与域编号（演示/门禁对账用）
* @param bank   probe 顺序（0 = 第一路，即 GPIO1）
* @return 0 成功；-ENODEV 该 bank 未探测成功；-EINVAL 出参为空
*/
int mxc_gpio_irq_stat(unsigned int bank, uint32 *icr1, uint32 *icr2,
                      uint32 *imr, uint32 *isr, int32 *virq_base)
{
    struct mxc_gpio_port *port;

    if((icr1 == (uint32 *)0) || (icr2 == (uint32 *)0) || (imr == (uint32 *)0) ||
       (isr == (uint32 *)0) || (virq_base == (int32 *)0))
    {
        return -EINVAL;
    }
    if(bank >= MXC_GPIO_MAX_PORTS)
    {
        return -ENODEV;
    }
    port = s_mxc_ports[bank];
    if(port == (struct mxc_gpio_port *)0)
    {
        return -ENODEV;
    }
    *icr1     = readl(port->base + GPIO_ICR1);
    *icr2     = readl(port->base + GPIO_ICR2);
    *imr      = readl(port->base + GPIO_IMR);
    *isr      = readl(port->base + GPIO_ISR);
    *virq_base = (int32)port->chip.irq_base;
    return 0;
}

/* ---- irq_chip 回调 ---------------------------------------------------
 * 四个回调都按 RM 的寄存器语义写，没有一行是"为了填满结构体"的空函数。
 * `irq_data_get_irq_chip_data()` 拿回的是 `gpio_chip *`（域建映射时本层
 * 把 chip_data 设成 chip），再过 `gpiochip_get_data()` 就是 port。
 * ------------------------------------------------------------------- */
static struct mxc_gpio_port *mxc_port_of(struct irq_data *d)
{
    struct gpio_chip *gc = (struct gpio_chip *)irq_data_get_irq_chip_data(d);

    if(gc == (struct gpio_chip *)0)
    {
        return (struct mxc_gpio_port *)0;
    }
    return (struct mxc_gpio_port *)gpiochip_get_data(gc);
}

static void mxc_gpio_irq_mask(struct irq_data *d)
{
    struct mxc_gpio_port *port = mxc_port_of(d);

    if(port != (struct mxc_gpio_port *)0)
    {
        clrbits_le32(port->base + GPIO_IMR, BIT(irqd_to_hwirq(d)));
    }
}

static void mxc_gpio_irq_unmask(struct irq_data *d)
{
    struct mxc_gpio_port *port = mxc_port_of(d);

    if(port != (struct mxc_gpio_port *)0)
    {
        setbits_le32(port->base + GPIO_IMR, BIT(irqd_to_hwirq(d)));
    }
}

static void mxc_gpio_irq_ack(struct irq_data *d)
{
    struct mxc_gpio_port *port = mxc_port_of(d);

    if(port != (struct mxc_gpio_port *)0)
    {
        /* ISR 是写 1 清。QEMU 模型在这之后会按当前 ICR/PSR 重新评估一次，
         * 电平仍然成立时这一位会**立刻被重新置起来** —— 这不是模型缺陷：
         * 真硅上也是引脚电平还在、挂起就还在。收敛靠 IMR（先屏蔽再应答），
         * 也就是 `handle_level_irq` 的固定次序。 */
        writel(BIT(irqd_to_hwirq(d)), port->base + GPIO_ISR);
    }
}

static int mxc_gpio_set_irq_type(struct irq_data *d, unsigned int type)
{
    struct mxc_gpio_port *port = mxc_port_of(d);
    unsigned int gpio;
    unsigned int reg;
    unsigned int shift;
    u32 icr;
    u32 val;

    if(port == (struct mxc_gpio_port *)0)
    {
        return -EINVAL;
    }
    gpio  = (unsigned int)irqd_to_hwirq(d);
    reg   = (gpio < 16u) ? GPIO_ICR1 : GPIO_ICR2;
    shift = (gpio % 16u) * 2u;

    switch(type & (unsigned int)IRQ_TYPE_SENSE_MASK)
    {
    case IRQ_TYPE_EDGE_RISING:
        val = 0x2u;
        clrbits_le32(port->base + GPIO_EDGE_SEL, BIT(gpio));
        break;
    case IRQ_TYPE_EDGE_FALLING:
        val = 0x3u;
        clrbits_le32(port->base + GPIO_EDGE_SEL, BIT(gpio));
        break;
    case IRQ_TYPE_EDGE_BOTH:
        /* 双边沿这一代由 EDGE_SEL 的覆盖位实现：置位后 ICR 被忽略，
         * 上下沿都置 ISR（与 Linux gpio-mxc 同做法）。 */
        val = 0x2u;
        setbits_le32(port->base + GPIO_EDGE_SEL, BIT(gpio));
        break;
    case IRQ_TYPE_LEVEL_HIGH:
        val = 0x1u;
        clrbits_le32(port->base + GPIO_EDGE_SEL, BIT(gpio));
        break;
    case IRQ_TYPE_LEVEL_LOW:
        val = 0x0u;
        clrbits_le32(port->base + GPIO_EDGE_SEL, BIT(gpio));
        break;
    default:
        return -EINVAL;
    }

    icr  = readl(port->base + reg);
    icr &= ~(0x3u << shift);
    icr |= (val << shift);
    writel(icr, port->base + reg);

    /* 清旧挂起。次序必须**在 ICR 之后**：QEMU 的 set_all_int_lines() 只置不
     * 清，先清后写 ICR 会把旧电平重新点亮；而对电平型来说这一步同时就是
     * "按新配置武装"（低电平立即置位，高电平立即清掉）。 */
    writel(0xFFFFFFFFu, port->base + GPIO_ISR);
    return 0;
}

static int mxc_gpio_to_irq(struct gpio_chip *chip, unsigned offset)
{
    unsigned int virq;

    if((chip->irqdomain == (struct irq_domain *)0) ||
       ((int)offset >= chip->ngpio))
    {
        return -ENOSYS;     /* 没接中断的控制器：不猜编号 */
    }
    virq = irq_find_mapping(chip->irqdomain, (irq_hw_number_t)offset);
    return (virq != 0u) ? (int)virq : -ENOSYS;
}

/* ---- 级联处理器 -------------------------------------------------------
 * 形状与 Linux gpio-mxc 的 mxc_gpio_irq_handler 相同：进父线上文 → 读
 * `ISR & IMR` → 逐位 `generic_handle_irq(域翻译)` → 退父线上文。
 * 扫的是整 32 位，所以"低 16 线走 irq[0]、高 16 线走 irq[1]"的硬件差异
 * 在处理器这一层不需要体现。
 * ------------------------------------------------------------------- */
static void mxc_gpio_irq_handler(struct irq_desc *desc)
{
    struct gpio_chip *gc = (struct gpio_chip *)irq_desc_get_handler_data(desc);
    struct mxc_gpio_port *port;
    struct irq_chip *parent = irq_desc_get_chip(desc);
    unsigned long pending;

    if(gc == (struct gpio_chip *)0)
    {
        return;
    }
    port = (struct mxc_gpio_port *)gpiochip_get_data(gc);
    if(port == (struct mxc_gpio_port *)0)
    {
        return;
    }

    chained_irq_enter(parent, desc);
    pending = (unsigned long)(readl(port->base + GPIO_ISR) & readl(port->base + GPIO_IMR));
    while(pending != 0ul)
    {
        unsigned int gpio = (unsigned int)__ffs(pending);
        unsigned int virq = irq_find_mapping(gc->irqdomain, (irq_hw_number_t)gpio);

        pending &= pending - 1ul;
        if(virq != 0u)
        {
            generic_handle_irq(virq);
        }
    }
    chained_irq_exit(parent, desc);
}

static void mxc_gpio_set(struct gpio_chip *chip, unsigned offset, int value);

static int mxc_gpio_get_direction(struct gpio_chip *chip, unsigned offset)
{
    struct mxc_gpio_port *port = container_of(chip, struct mxc_gpio_port, chip);

    /* gpio_chip 的约定（与 Linux 文档一致）：**返回 1 = 输入，0 = 输出**。
     * 别按 GDIR 位本身的值直接返回：GDIR 里 1 是输出，正好与返回值反着，
     * 早期版本就踩过这个，`gpio_get_direction()` 会把方向报反。 */
    return (readl(port->base + GPIO_GDIR) & BIT(offset)) ? 0 : 1;
}

static int mxc_gpio_direction_input(struct gpio_chip *chip, unsigned offset)
{
    struct mxc_gpio_port *port = container_of(chip, struct mxc_gpio_port, chip);

    clrbits_le32(port->base + GPIO_GDIR, BIT(offset));
    return 0;
}

static int mxc_gpio_direction_output(struct gpio_chip *chip, unsigned offset, int value)
{
    struct mxc_gpio_port *port = container_of(chip, struct mxc_gpio_port, chip);

    /* 先定电平再切方向：反序会在线上打出一个毛刺（Linux 的 mxc 驱动同样先写 DR）。 */
    mxc_gpio_set(chip, offset, value);
    setbits_le32(port->base + GPIO_GDIR, BIT(offset));
    return 0;
}

/**
* @brief 读引脚电平
* @details **读 DR，不读 PSR**，这是一处有意的、写明的偏离：Linux 的
*          `drivers/gpio/gpio-mxc.c` 读 PSR，但 QEMU 的 imx.gpio 模型只在
*          外部驱动 pad 时更新 PSR，**不把内部输出回灌进 PSR**（实测：
*          GDIR=0x20/DR=0x20 之后 PSR 仍是 0）——照 Linux 读 PSR，输出电平
*          在仿真里永远读回 0，任何"输出后读回"的判据都只能是假绿或假红。
*          而按 RM 32.5.1，DR 的读是**方向相关**的：输出时读回写入值、输入
*          时读回 pad 状态（等于 PSR），所以读 DR 在硅片上与读 PSR 等价，
*          在 QEMU 上又能真的看到输出电平。代价写清楚：DR 看不到外部把线
*          拉反（那正是 PSR 比 DR 强的地方），本档不假装有那个能力。
*/
static int mxc_gpio_get(struct gpio_chip *chip, unsigned offset)
{
    struct mxc_gpio_port *port = container_of(chip, struct mxc_gpio_port, chip);

    return (readl(port->base + GPIO_DR) & BIT(offset)) ? 1 : 0;
}

static void mxc_gpio_set(struct gpio_chip *chip, unsigned offset, int value)
{
    struct mxc_gpio_port *port = container_of(chip, struct mxc_gpio_port, chip);
    u32 dr = readl(port->base + GPIO_DR);

    if(value)
    {
        dr |= BIT(offset);
    }
    else
    {
        dr &= ~BIT(offset);
    }
    writel(dr, port->base + GPIO_DR);
}

static int mxc_gpio_request(struct gpio_chip *chip, unsigned offset)
{
    (void)chip;
    (void)offset;
    return 0;   /* 没有 pinctrl 可争用：申请永不失败 */
}

static const struct of_device_id mxc_gpio_of_match[] = {
    { .compatible = "fsl,imx6ul-gpio" },
    { .compatible = "fsl,imx6ull-gpio" },
    { /* sentinel */ }
};

static int mxc_gpio_probe(struct platform_device *pdev)
{
    struct mxc_gpio_port *port;
    const struct resource *res;
    unsigned int i;
    int ret;

    if(!pdev)
    {
        return -EINVAL;
    }
    res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
    if(!res)
    {
        dev_err(&pdev->dev, "no MEM resource\n");
        return -ENODEV;
    }

    port = devm_kzalloc(&pdev->dev, sizeof(*port), GFP_KERNEL);
    if(!port)
    {
        dev_err(&pdev->dev, "out of memory for port\n");
        return -ENOMEM;
    }

    port->base = devm_platform_ioremap_resource(pdev, 0);
    if(IS_ERR(port->base))
    {
        ret = (int)PTR_ERR(port->base);
        dev_err(&pdev->dev, "cannot map registers (%d)\n", ret);
        return ret;
    }

    /* 两条合并中断：低 16 线与高 16 线。板级给的是**扁平 INTID**（GIC 外部
     * 输入 = 数据手册 SPI 号 + 32），QEMU 的 imx_gpio 在 has_upper_pin_irq 为
     * 假时把全部挂起都从 irq[0] 出去；真硅上高 16 线走 irq[1]。两条都挂
     * 级联处理器，硬件差异到不了这一层。 */
    port->irq_num = 0u;
    for(i = 0u; i < 2u; i++)
    {
        int irq = platform_get_irq(pdev, i);
        if(irq <= 0)
        {
            break;
        }
        port->irq[port->irq_num] = (unsigned int)irq;
        port->irq_num++;
    }

    port->chip.label          = dev_name(&pdev->dev);
    port->chip.parent         = &pdev->dev;
    port->chip.base           = -1;                 /* 顺序分配编号 */
    port->chip.ngpio          = (int)MXC_GPIO_NR_LINES;
    port->chip.request        = mxc_gpio_request;
    port->chip.get_direction  = mxc_gpio_get_direction;
    port->chip.direction_input = mxc_gpio_direction_input;
    port->chip.direction_output = mxc_gpio_direction_output;
    port->chip.get            = mxc_gpio_get;
    port->chip.set            = mxc_gpio_set;
    /* to_irq 总是挂上：没有域时（板级没给 IRQ 资源，`gpiochip_irqchip_add`
     * 没跑）它自己回 -ENOSYS，与"不挂 to_irq"同口径，但少一条分支条件。 */
    port->chip.to_irq         = mxc_gpio_to_irq;

    ret = gpiochip_add_data(&port->chip, port);
    if(ret)
    {
        dev_err(&pdev->dev, "cannot add gpio chip (%d)\n", ret);
        return ret;
    }

    port->irq_chip.name         = "imx6ul-gpio-irq";
    port->irq_chip.irq_mask     = mxc_gpio_irq_mask;
    port->irq_chip.irq_unmask   = mxc_gpio_irq_unmask;
    port->irq_chip.irq_ack      = mxc_gpio_irq_ack;
    port->irq_chip.irq_set_type = mxc_gpio_set_irq_type;

    if(port->irq_num > 0u)
    {
        /* 电平型流处理器：先屏蔽再应答（这条线的 ISR 是电平派生的，不先
         * 屏蔽就会在处理器里重入）。默认类型留 NONE —— 由 request_irq 的
         * IRQF_TRIGGER_* 决定，与 Linux 的分工一致。 */
        ret = gpiochip_irqchip_add(&port->chip, &port->irq_chip, 0u,
                                   handle_level_irq, (unsigned int)IRQ_TYPE_NONE);
        if(ret)
        {
            dev_err(&pdev->dev, "cannot add irqchip (%d)\n", ret);
            gpiochip_remove(&port->chip);
            return ret;
        }
        for(i = 0u; i < port->irq_num; i++)
        {
            ret = gpiochip_set_chained_irqchip(&port->chip, &port->irq_chip,
                                               port->irq[i], mxc_gpio_irq_handler);
            if(ret)
            {
                dev_err(&pdev->dev, "cannot chain irq %u (%d)\n", port->irq[i], ret);
                gpiochip_irqchip_remove(&port->chip);
                gpiochip_remove(&port->chip);
                return ret;
            }
        }
    }

    dev_set_drvdata(&pdev->dev, port);
    (void)mxc_port_register(port);

    /* 探测读数：初始方向/电平/采样值与两条合并线一起打出来。三个寄存器全 0
     * 与"驱动根本没摸到寄存器"长得一样，所以必须把地址也打出来（门禁对账）。
     * 域编号（virq 起址）在这里还没有意义，留给 `[LDRV] to_irq` 与
     * `[GPIOIRQ]` 对账，探测行只报硬件事实。 */
    dev_info(&pdev->dev,
             "imx6ul-gpio base=0x%lx ngpio=%u irq=%d irq_hi=%d gdir=0x%08lx "
             "dr=0x%08lx psr=0x%08lx\n",
             (unsigned long)res->start, (unsigned)port->chip.ngpio,
             (port->irq_num > 0u) ? (int)port->irq[0] : -1,
             (port->irq_num > 1u) ? (int)port->irq[1] : -1,
             (unsigned long)readl(port->base + GPIO_GDIR),
             (unsigned long)readl(port->base + GPIO_DR),
             (unsigned long)readl(port->base + GPIO_PSR));
    return 0;
}

static int mxc_gpio_remove(struct platform_device *pdev)
{
    struct mxc_gpio_port *port = dev_get_drvdata(&pdev->dev);

    if(port)
    {
        mxc_port_unregister(port);
        gpiochip_irqchip_remove(&port->chip);
        gpiochip_remove(&port->chip);
    }
    return 0;
}

static struct platform_driver mxc_gpio_driver = {
    .probe = mxc_gpio_probe,
    .remove = mxc_gpio_remove,
    .name = "imx6ul-gpio",
    .of_match_table = mxc_gpio_of_match,
};

module_platform_driver(mxc_gpio_driver);

MODULE_LICENSE("GPL");   /* 元信息只有名字（见 linux/module.h），没有任何 GPL 代码 */
MODULE_AUTHOR("Ark RTOS");
MODULE_DESCRIPTION("Freescale i.MX6UL/6ULL GPIO controller (source-level port)");

/* ============================================================
 * 负向驱动：probe 必失败，用来证明「探测失败 → devres 逆序回卷」这条路
 * ============================================================ */

static int ldrv_fail_probe(struct platform_device *pdev)
{
    void *p;

    /* 先申请再失败：回卷必须把这块退回去，否则 devres_live 会留下残账。 */
    p = devm_kzalloc(&pdev->dev, 32u, GFP_KERNEL);
    if(!p)
    {
        return -ENOMEM;
    }
    dev_err(&pdev->dev, "intentional failure (negative probe)\n");
    return -EIO;
}

static const struct of_device_id ldrv_fail_of_match[] = {
    { .compatible = "ark,ldrv-probe-fail" },
    { /* sentinel */ }
};

static struct platform_driver ldrv_fail_driver = {
    .probe = ldrv_fail_probe,
    .name = "ark-ldrv-probe-fail",
    .of_match_table = ldrv_fail_of_match,
};

/* 内置驱动总入口：核心只调这一个函数。`module_platform_driver(mxc_gpio_driver)`
 * 已经生成了 `arkrtos_ldrv_module_mxc_gpio_driver()`（宏按变量名拼名字）——
 * 这里调它注册真驱动，再顺手注册"必失败"的负向驱动。负向驱动没有用
 * module_platform_driver：Linux 的惯例一个文件一个驱动，它在这里只是门禁的
 * 反假绿夹具。 */
int arkrtos_ldrv_module_mxc_gpio_driver(void);
/* 板级另外几只驱动（平台控制器 + I2C 客户端 + GPIO 键客户端）在各自文件里
 * 用 module_*_driver() 生成同名入口；同文件多个驱动在 Linux 里不常见，所以
 * 这里显式声明再统一调。 */
int arkrtos_ldrv_module_imx_i2c_driver(void);
int arkrtos_ldrv_module_tmp105_driver(void);
int arkrtos_ldrv_module_imx_ecspi_driver(void);
int arkrtos_ldrv_module_spi_nor_lite_driver(void);
int arkrtos_ldrv_module_gpio_key_driver(void);

int arkrtos_ldrv_register_builtin_drivers(void)
{
    int rc = arkrtos_ldrv_module_mxc_gpio_driver();

    if(rc != 0)
    {
        return rc;
    }
    /* I2C 适配器驱动先注册，tmp105 客户端驱动后注册：顺序反过来也能工作
     * （本层驱动晚于设备会自动认领已有客户端），这里按 Linux 的常识顺序写。 */
    rc = arkrtos_ldrv_module_imx_i2c_driver();
    if(rc != 0)
    {
        return rc;
    }
    rc = arkrtos_ldrv_module_tmp105_driver();
    if(rc != 0)
    {
        return rc;
    }
    /* SPI 同序：控制器驱动先注册（板级平台设备已在 arkrtos_dev_board_init()
     * 登记），nor 客户端驱动后注册；设备由板级/演示用 spi_new_device() 建。 */
    rc = arkrtos_ldrv_module_imx_ecspi_driver();
    if(rc != 0)
    {
        return rc;
    }
    rc = arkrtos_ldrv_module_spi_nor_lite_driver();
    if(rc != 0)
    {
        return rc;
    }
    /* GPIO 键客户端最后：它要 gpio_to_irq() 拿域编号，而域是 gpio-mxc 在
     * probe 里建的 —— 顺序反了只会得到 -ENOSYS，不会崩，但读数会变成假红。 */
    rc = arkrtos_ldrv_module_gpio_key_driver();
    if(rc != 0)
    {
        return rc;
    }
    return platform_driver_register(&ldrv_fail_driver);
}

#endif /* ARKRTOS_USE_LINUX_DRV */

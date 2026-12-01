/**
* @file drvgpio_mxc.c
* @brief 首个「Linux 驱动源码级移植」驱动：i.MX6UL GPIO 控制器（gpio-mxc）
* @details 这份驱动**按 Linux 驱动的写法**写：`platform_driver` + `probe()` +
*          `gpio_chip` 回调 + `readl/writel` + `devm_*` + `of_match_table`。
*          它一行都不依赖 Lark 私有 API —— 只有在 `kernelsrc/linuxshim/` 那一
*          层上才编得过，这正是这一层的验收方式：**换一块芯片时，把 Linux 的
*          驱动源码拿过来，编译错误只应该出现在"这层没实现的那个 API"上，
*          而不是"整个驱动都要重写"。**
*
*          寄存器口径（i.MX6UL/6ULL RM 第 32 章，GPIO1 基址 0x0209C000，每路
*          步长 0x4000；以下偏移对 5 路 GPIO 相同，整块寄存器窗口共 0x20 字节）：
*            DR(0x00)        数据寄存器；写 = 驱动输出，读 = 输出时读回写入值、
*                            输入时读回引脚状态（RM 32.5.1）
*            GDIR(0x04)      1 = 输出，0 = 输入
*            PSR(0x08)       引脚采样值（只读）
*            ICR1(0x0C)/ICR2(0x10)  中断配置（本驱动不编程：QEMU 不实现 GPIO 中断）
*            IMR(0x14)/ISR(0x18)    中断屏蔽/状态（同上）
*            EDGE_SEL(0x1C)         边沿选择（同上）
*
*          **这一代 GPIO 没有 DR_SET / DR_CLEAR / DR_TOGGLE**（0x24/0x28/0x2C
*          是 i.MX8 一类的其它 SoC 才有的位带别名寄存器）。第一版驱动按"写 1
*          生效"的硅片语义写 0x24，在 QEMU 上当场数据中止——`info mtree` 显示
*          imx.gpio 的映射窗口只有 0x20 字节（0x209c000-0x209c01f），越界写就是
*          外部中止；查 RM 32.5 的寄存器表也确实只有上面 8 个寄存器。所以输出
*          按 Linux `drivers/gpio/gpio-mxc.c` 的写法做 DR 的读改写，这是这一代
*          硅片唯一诚实的做法，也是 QEMU 上能跑通的那一种。
*
*          中断：只做**编号映射**（`to_irq` = 合并中断号 + 线偏移），不编程
*          ICR/IMR/ISR，也不挂 `irq_chip`。原因分两层：① 这一代 GPIO 的每线
*          边沿/电平配置在 ICR1/ICR2/EDGE_SEL，真正的使能要经过 GIC 的 SPI
*          66..70，属于"中断控制器 + 引脚复用"的另一条链，驱动源码级移植的
*          下一层才做；② QEMU 的 imx.gpio 模型不实现任何中断线触发，把编号
*          编出来会让"能 request_irq 但永远不触发"看起来像能用。所以这里给
*          出**真实编号**（`gpio_to_irq()` 返回 66..70 + offset，与 Linux 的
*          gpio-mxc 同口径），并在文件头明说触发尚未接通。
*          边界：不实现开漏/上下拉（那在 IOMUXC，不在 GPIO 控制器里）、不做
*          runtime PM。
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
#include <linux/module.h>

#define GPIO_DR         0x00u
#define GPIO_GDIR       0x04u
#define GPIO_PSR        0x08u
#define GPIO_IMR        0x14u
#define GPIO_ISR        0x18u
#define GPIO_EDGE_SEL   0x1Cu
/* 注意：没有 GPIO_DR_SET/CLEAR/TOGGLE —— 这一代 GPIO 的寄存器窗口只到
 * EDGE_SEL(0x1C)，见文件头。 */

#define MXC_GPIO_NR_LINES 32u

struct mxc_gpio_port {
    void __iomem *base;
    struct gpio_chip chip;
    int irq;
};

static void mxc_gpio_set(struct gpio_chip *chip, unsigned offset, int value);

/* 编号映射与 Linux gpio-mxc 同口径：`gpio_to_irq(gpio) = 合并中断号 + 偏移`。
 * 没有中断资源（其它板子/别的 SoC 的组合）时照旧回 -ENOSYS：不猜一个号。 */
static int mxc_gpio_to_irq(struct gpio_chip *chip, unsigned offset)
{
    struct mxc_gpio_port *port = container_of(chip, struct mxc_gpio_port, chip);

    if (port->irq <= 0) {
        return -ENOSYS;
    }
    if ((int)offset >= port->chip.ngpio) {
        return -EINVAL;
    }
    return port->irq + (int)offset;
}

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

    /* 先定电平再切方向：反序会在线上打出一个毛刺（Linux 的 mxc 驱动同样先写 DR）。
     * 写 DR 用读改写（DR 是普通寄存器、没有位带别名），与 Linux gpio-mxc 一致。 */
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

    if (value) {
        dr |= BIT(offset);
    } else {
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
    struct resource *res;
    int ret;

    if (!pdev) {
        return -EINVAL;
    }
    res = (struct resource *)platform_get_resource(pdev, IORESOURCE_MEM, 0);
    if (!res) {
        dev_err(&pdev->dev, "no MEM resource\n");
        return -ENODEV;
    }

    port = devm_kzalloc(&pdev->dev, sizeof(*port), GFP_KERNEL);
    if (!port) {
        dev_err(&pdev->dev, "out of memory for port\n");
        return -ENOMEM;
    }

    port->base = devm_platform_ioremap_resource(pdev, 0);
    if (IS_ERR(port->base)) {
        ret = (int)PTR_ERR(port->base);
        dev_err(&pdev->dev, "cannot map registers (%d)\n", ret);
        return ret;
    }

    port->irq = platform_get_irq(pdev, 0);
    if (port->irq < 0) {
        dev_warn(&pdev->dev, "no interrupt described, GPIO irq disabled\n");
        port->irq = 0;
    }

    port->chip.label = dev_name(&pdev->dev);
    port->chip.parent = &pdev->dev;
    port->chip.base = -1;                 /* 顺序分配编号 */
    port->chip.ngpio = (int)MXC_GPIO_NR_LINES;
    port->chip.request = mxc_gpio_request;
    port->chip.get_direction = mxc_gpio_get_direction;
    port->chip.direction_input = mxc_gpio_direction_input;
    port->chip.direction_output = mxc_gpio_direction_output;
    port->chip.get = mxc_gpio_get;
    port->chip.set = mxc_gpio_set;
    /* 只有真的拿到了中断号才接 to_irq：没资源时保持 NULL，
     * `gpio_to_irq()` 就会响亮地回 -ENOSYS。 */
    port->chip.to_irq = (port->irq > 0) ? mxc_gpio_to_irq : 0;

    ret = gpiochip_add_data(&port->chip, port);
    if (ret) {
        dev_err(&pdev->dev, "cannot add gpio chip (%d)\n", ret);
        return ret;
    }

    dev_set_drvdata(&pdev->dev, port);

    /* 探测读数：初始方向/电平/采样值一起打出来。三个寄存器全 0 与"驱动
     * 根本没摸到寄存器"长得一样，所以必须把地址也打出来（门禁对账）。 */
    dev_info(&pdev->dev,
             "imx6ul-gpio base=0x%lx ngpio=%u irq=%d gdir=0x%08lx dr=0x%08lx "
             "psr=0x%08lx\n",
             (unsigned long)res->start, (unsigned)port->chip.ngpio, port->irq,
             (unsigned long)readl(port->base + GPIO_GDIR),
             (unsigned long)readl(port->base + GPIO_DR),
             (unsigned long)readl(port->base + GPIO_PSR));
    return 0;
}

static int mxc_gpio_remove(struct platform_device *pdev)
{
    struct mxc_gpio_port *port = dev_get_drvdata(&pdev->dev);

    if (port) {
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
    if (!p) {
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
/* 板级另外两只驱动（平台控制器 + I2C 客户端）在各自文件里用 module_*_driver()
 * 生成同名入口；同文件两个驱动在 Linux 里不常见，所以这里显式声明再统一调。 */
int arkrtos_ldrv_module_imx_i2c_driver(void);
int arkrtos_ldrv_module_tmp105_driver(void);
int arkrtos_ldrv_module_imx_ecspi_driver(void);
int arkrtos_ldrv_module_spi_nor_lite_driver(void);

int arkrtos_ldrv_register_builtin_drivers(void)
{
    int rc = arkrtos_ldrv_module_mxc_gpio_driver();

    if (rc != 0) {
        return rc;
    }
    /* I2C 适配器驱动先注册，tmp105 客户端驱动后注册：顺序反过来也能工作
     * （本层驱动晚于设备会自动认领已有客户端），这里按 Linux 的常识顺序写。 */
    rc = arkrtos_ldrv_module_imx_i2c_driver();
    if (rc != 0) {
        return rc;
    }
    rc = arkrtos_ldrv_module_tmp105_driver();
    if (rc != 0) {
        return rc;
    }
    /* SPI 同序：控制器驱动先注册（板级平台设备已在 arkrtos_dev_board_init()
     * 登记），nor 客户端驱动后注册；设备由板级/演示用 spi_new_device() 建。 */
    rc = arkrtos_ldrv_module_imx_ecspi_driver();
    if (rc != 0) {
        return rc;
    }
    rc = arkrtos_ldrv_module_spi_nor_lite_driver();
    if (rc != 0) {
        return rc;
    }
    return platform_driver_register(&ldrv_fail_driver);
}

#endif /* ARKRTOS_USE_LINUX_DRV */

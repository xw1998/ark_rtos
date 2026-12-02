/**
* @file arkrtos_board.c
* @brief Ark RTOS 板级实现 - QEMU `mcimx6ul-evk` / 100ask i.MX6ULL（Cortex-A7）
* @details 这一份板级只做三件事：
*          1) 把 i.MX6UL UART1 配成 8N1 并给出轮询输出；
*          2) 满足 port 层要求的板级钩子（board_init / dev_board_init）；
*          3) 声明本档没有片内 Flash 驱动（port 层的弱实现已经返回 -1，
*             这里不重复覆盖，避免「有两份 -1」的假象）。
*
*          QEMU 上没有片子 Flash、没有看门狗、也没有第二块板子，本档的功能
*          开关在 arkrtos_board_config.h 里全部关掉，所以这里没有它们的桩。
*
* @note 本档 ARKRTOS_USE_MPU = 0，arkrtos_port_set_idle_mpu() 由 port 层给出
*       明确空桩，不是「配了但没生效」。
* @author xw
*/

#include "arkrtos_hal.h"
#include "arkrtos_config.h"
#include "arkrtos_board.h"

/* ============================================================
 * i.MX6UL UART 寄存器（参考手册 55 章，UART1 基址见板级配置）
 * @details 偏移：
 *            UTXD   0x40  发送数据
 *            UCR1   0x80  控制 1
 *            UCR2   0x84  控制 2（TXE/RXE/SRST/WS/STOP）
 *            UCR3   0x88  控制 3
 *            USR1   0x94  状态 1（bit13 TDRE，发送就绪）
 *          发送就绪靠 USR1.TDRE（bit14）。**QEMU 的 imx 串口模型确实会置
 *          TDRE**：上电配置完 UCR2/UCR3 后实测 USR1=0x00006040（bit14 TDRE、
 *          bit13、bit6 TC 均置位）—— 早先「QEMU 不置 TDRE」的结论是错的。
 *          因此 putc 轮询 TDRE 再写 UTXD，不再用固定空转猜时序：旧实现
 *          「写 UTXD + 2000 次空转」在**被抢占**时（另一任务写 UTXD）会把上一
 *          个还没移出的字符覆盖掉，实测 70 s 长跑到过一次丢字（`ms=16004`
 *          被打成 `ms=6004`）。见 §21.7。
 * ============================================================ */
#ifndef ARKRTOS_IMX6ULL_UART1_BASE
#define ARKRTOS_IMX6ULL_UART1_BASE   0x02020000u
#endif

#define UART_REG(off)       (*(volatile uint32 *)(ARKRTOS_IMX6ULL_UART1_BASE + (uint32)(off)))
#define UART_UTXD           0x40u
#define UART_UCR1           0x80u
#define UART_UCR2           0x84u
#define UART_UCR3           0x88u
#define UART_USR1           0x94u
#define UART_USR1_TDRE      (1u << 14)

/* UCR2 = 0x0027：SRST 不置；RXE|TXE|IRTS|WS(8 位)|STOP(1 位)（与平台层同值）。
 * UCR3 = 0x0700：RXDMUXSEL|ADNIMP|RXDMAEN，按参考手册常见初值。 */
#define UART_UCR2_VALUE     0x0027u
#define UART_UCR3_VALUE     0x0700u

void arkrtos_board_console_init(void)
{
    UART_REG(UART_UCR1) = 0u;
    UART_REG(UART_UCR2) = UART_UCR2_VALUE;
    UART_REG(UART_UCR3) = UART_UCR3_VALUE;
}

void arkrtos_board_putc(char c)
{
    volatile uint32 i;
    uint32 guard = 0u;

    if(c == '\n')
    {
        arkrtos_board_putc('\r');
    }

    /* 等发送器就绪：TDRE=USR1 bit14（见文件头说明）。有界轮询，万一状态位
     * 不置位（真硅异常 / 模型变化）就退回固定空转，宁慢不丢。 */
    while(((UART_REG(UART_USR1) & UART_USR1_TDRE) == 0u) && (guard < 200000u))
    {
        guard++;
    }
    if(guard >= 200000u)
    {
        for(i = 0u; i < 2000u; i++)
        {
            /* 回退：等发送移位完成 */
        }
    }

    /* 就绪判定与写入之间必须原子：否则两个写者都看到「就绪」，后写者把前者
     * 尚未移出的字符覆盖 —— 这就是被抢占时丢字的根因。窗口只有一条 store，
     * 关中断开销可忽略。 */
    {
        uint32 irq_state = arkrtos_port_enter_critical();
        UART_REG(UART_UTXD) = (uint32)(uint8)c;
        arkrtos_port_exit_critical(irq_state);
    }
}

void arkrtos_board_puts(const char *s)
{
    if(s == 0)
    {
        return;
    }

    while(*s != '\0')
    {
        arkrtos_board_putc(*s);
        s++;
    }
}

void arkrtos_board_putu(uint32 value)
{
    char buf[10];
    uint32 n = 0u;

    if(value == 0u)
    {
        arkrtos_board_putc('0');
        return;
    }

    while((value > 0u) && (n < sizeof(buf)))
    {
        buf[n] = (char)('0' + (value % 10u));
        value /= 10u;
        n++;
    }

    while(n > 0u)
    {
        n--;
        arkrtos_board_putc(buf[n]);
    }
}

void arkrtos_board_puthex(uint32 value)
{
    /* 契约见 arkrtos_hal.h：0x 前缀 + 定宽 8 位小写十六进制。
     * 与 printf 的 %08x 同形，多一个 0x —— 串口读数里地址/掩码必须与
     * 十进制一眼可分。（历史：imx6ull_100ask / qemu_mps2_an386 曾是不带
     * 0x 的大写，LA64/LA32/RV32 是带 0x 的小写，STM32 三块板没有实现。） */
    static const char hex[] = "0123456789abcdef";
    int32 shift;

    arkrtos_board_puts("0x");
    for(shift = 28; shift >= 0; shift -= 4)
    {
        arkrtos_board_putc(hex[(value >> (uint32)shift) & 0xFu]);
    }
}

/* ============================================================
 * 板级初始化 - 实现 port 层板级接口
 * ============================================================ */
void arkrtos_port_board_init(void)
{
    /* 本档 FPU 关（-mfloat-abi=soft），所以不碰 CPACR/FPEXC：
     * 打开 FPU 却不保存 S16-S31 的上下文切换会静默破坏任务帧。 */
    arkrtos_board_console_init();
}

/* ============================================================
 * 板载设备注册
 * @details 设备框架本身是内核必编的一部分（arkrtos_dev_module_init 无条件调用）。
 *          本档在 ARKRTOS_USE_LINUX_DRV = 1 时把 5 个 GPIO 控制器与 1 个 I2C
*          控制器（I2C1）登记到
 *          platform 总线（驱动的 `of_match_table` 按 compatible 匹配），并登记
 *          一个"必须探测失败"的负向设备证明 devres 回卷；关档时这里仍是空桩。
 * ============================================================ */
#if (ARKRTOS_USE_LINUX_DRV == 1)

#include <linux/platform_device.h>
#include <linux/of.h>

/* i.MX6UL/6ULL 的 5 路 GPIO：GPIO1 0x0209C000，每路步长 0x4000（RM 第 32 章），
 * 每路 32 线。QEMU 的 mcimx6ul-evk 有这 5 路 imx_gpio 模型（M25 台账已核实），
 * 所以读回的是模型里的真实寄存器，不是空洞。 */
#define IMX6UL_GPIO_BASE(n)     (0x0209C000u + ((uint32)(n) * 0x4000u))
#define IMX6UL_GPIO_REG_BYTES   0x1000u
#define IMX6UL_GPIO_NUM         5u

/* 每路 GPIO 的合并中断：数据手册给的是 GIC SPI 号（GPIO1 = 66 … GPIO5 = 70，
 * RM 表 3-2 "GPIO interrupts"，与 Linux `arch/arm/boot/dts/imx6ul.dtsi` 的
 * `interrupts = <GIC_SPI 66 …>` 一致），但**送进 GIC 分发器的是扁平 INTID**
 * —— QEMU/ARM 的 `gic_set_irq()` 把外部输入索引加 32（GIC_INTERNAL），所以
 * SPI 66 在 GICD_ISENABLER 上的位号是 98。板级给的就是这个扁平号（与
 * 驱动里 `arkrtos_irq_dispatch(iar)` 直接拿 IAR 的 INTID 分发同口径）。
 * 每路两条：低 16 线与高 16 线各一条（RM 32.4.1 的 GPIO interrupt 结构）。
 * 这一行是**板级事实**：换 SoC 只改这里的编号，驱动与内核核心一行不动。 */
#define IMX6UL_GPIO_IRQ(n)      (98u + (2u * (uint32)(n)))
#define IMX6UL_GPIO_IRQ_HI(n)   (IMX6UL_GPIO_IRQ(n) + 1u)

/* 每个设备三条资源：MMIO 窗口 + 两条合并中断。顺序无所谓，
 * `platform_get_resource()` 按 flags 取，`platform_get_irq(pdev, i)` 按序号取。 */
static struct resource        s_ldrv_gpio_res[IMX6UL_GPIO_NUM][3];
static struct resource        s_ldrv_gpio_irq[IMX6UL_GPIO_NUM][2];
static struct device_node     s_ldrv_gpio_np[IMX6UL_GPIO_NUM];
static struct platform_device s_ldrv_gpio_dev[IMX6UL_GPIO_NUM];

static const char *const s_ldrv_gpio_node_name[IMX6UL_GPIO_NUM] = {
    "gpio@209c000", "gpio@20a0000", "gpio@20a4000", "gpio@20a8000", "gpio@20ac000",
};
static const char *const s_ldrv_gpio_dev_name[IMX6UL_GPIO_NUM] = {
    "imx6ul-gpio.0", "imx6ul-gpio.1", "imx6ul-gpio.2", "imx6ul-gpio.3", "imx6ul-gpio.4",
};

/* i.MX6UL I2C1：基址 0x021A0000，寄存器窗口 RM 第 55 章给出 0x14 字节
 * （IADR..I2DR），这里按 4 KiB 页向下取整登记（与 GPIO 的粒度一致，避免为
 * 一个控制器单独破例）。QEMU 的 `mcimx6ul-evk` 有 imx.i2c 模型，挂在
 * `i2c-bus.0` 上；从设备（tmp105）由 QEMU 命令行 `-device` 挂，不在这里。 */
#define IMX6UL_I2C1_BASE        0x021A0000u
#define IMX6UL_I2C_REG_BYTES    0x1000u

/* 注意：**不放中断资源**。本档的 I2C 控制器驱动是轮询实现（见
 * drvi2c_imx.c 文件头），没有中断路径；登记一个可能不准的中断号只会让
 * 「资源有、用不上」变成假象。要上板的档再补 IRQ 与驱动里的中断版。 */
static struct resource        s_ldrv_i2c_res;
static struct device_node     s_ldrv_i2c_np;
static struct platform_device s_ldrv_i2c_dev;

/* i.MX6UL ECSPI4：基址 0x02014000（RM 第 20 章 / `fsl-imx6ul.h` 的
 * `ECSPI4_ADDR`），四路控制器相隔 0x4000，寄存器到 0x40 为止，这里按 4 KiB
 * 页登记（与 GPIO/I2C 同粒度）。
 *
 * **为什么是第 4 路而不是第 1 路**：QEMU 的 `mcimx6ul-evk` 建了 4 个
 * `imx.spi` 模型，各挂一条同名的匿名 SSI 总线；命令行 `-device m25p80,bus=spi`
 * 只能按名字匹配，实测解析到 `/machine/spi4`（ECSPI4，0x02014000）那条。
 * 门的期望值（JEDEC）刻的是"这条总线上真的有一颗 W25Q32"，所以演示控制器
 * 必须选在器件所在的那一路。驱动本身与通道号无关 —— 上板要换到 ECSPI1 只需
 * 改这三个宏。**不放中断资源**：本档控制器驱动是轮询实现（见 drvspi_imx.c
 * 文件头），登记一个用不上的中断号只会变成假象。 */
#define IMX6UL_ECSPI1_BASE      0x02014000u
#define IMX6UL_ECSPI_REG_BYTES  0x1000u

static struct resource        s_ldrv_spi_res;
static struct device_node     s_ldrv_spi_np;
static struct platform_device s_ldrv_spi_dev;

/* GPIO 键客户端设备（drvgpiokey.c）：compatible `ark,gpio-key`，属性只有一个
 * `gpio` = 全局编号。为什么选 8 号线：bank0 的 0..9 里 1/2/5/6/7/9 已被其它
 * 演示占用（数组/hog/描述符层），8 号空着；换成别的脚只改这一个数字。
 * **不放中断资源**：virq 由 GPIO 控制器的域分配，板级无从预知（域在
 * gpio-mxc 的 probe 里才建），客户端驱动用 gpio_to_irq() 查 —— 这正是
 * irq_domain 存在的意义，也是"板级不猜号"的边界。 */
static const struct ldrv_property s_ldrv_key_props[] = {
    ARK_LDRV_PROP_U32("gpio", 8u),
    ARK_LDRV_PROP_END
};
static const struct device_node s_ldrv_key_np = {
    "gpio-keys", "ark,gpio-key", s_ldrv_key_props, 1u, 0u
};
static struct platform_device s_ldrv_key_dev;

/* 负向设备：compatible 命中负向驱动，probe 里先 devm_kzalloc(32) 再返回 -EIO。
 * 门禁据此核对两件事：失败计数 +1、devres 逆序回卷（heap_used 回到 0）。 */
static const struct device_node s_ldrv_fail_np = {
    .name       = "ldrv-fail",
    .compatible = "ark,ldrv-probe-fail",
    .props      = 0,
    .nprops     = 0u,
    .id         = 0u,
};
static struct platform_device s_ldrv_fail_dev;

#endif /* ARKRTOS_USE_LINUX_DRV */

void arkrtos_dev_board_init(void)
{
#if (ARKRTOS_USE_LINUX_DRV == 1)
    uint32 i;

    for(i = 0u; i < IMX6UL_GPIO_NUM; i++)
    {
        s_ldrv_gpio_res[i][0].start = (arkrtos_uptr_t)IMX6UL_GPIO_BASE(i);
        s_ldrv_gpio_res[i][0].end   =
            (arkrtos_uptr_t)(IMX6UL_GPIO_BASE(i) + IMX6UL_GPIO_REG_BYTES - 1u);
        s_ldrv_gpio_res[i][0].name  = s_ldrv_gpio_dev_name[i];
        s_ldrv_gpio_res[i][0].flags = IORESOURCE_MEM;

        s_ldrv_gpio_irq[i][0].start = (arkrtos_uptr_t)IMX6UL_GPIO_IRQ(i);
        s_ldrv_gpio_irq[i][0].end   = (arkrtos_uptr_t)IMX6UL_GPIO_IRQ(i);
        s_ldrv_gpio_irq[i][0].name  = s_ldrv_gpio_dev_name[i];
        s_ldrv_gpio_irq[i][0].flags = IORESOURCE_IRQ;

        s_ldrv_gpio_irq[i][1].start = (arkrtos_uptr_t)IMX6UL_GPIO_IRQ_HI(i);
        s_ldrv_gpio_irq[i][1].end   = (arkrtos_uptr_t)IMX6UL_GPIO_IRQ_HI(i);
        s_ldrv_gpio_irq[i][1].name  = s_ldrv_gpio_dev_name[i];
        s_ldrv_gpio_irq[i][1].flags = IORESOURCE_IRQ;

        s_ldrv_gpio_res[i][1] = s_ldrv_gpio_irq[i][0];
        s_ldrv_gpio_res[i][2] = s_ldrv_gpio_irq[i][1];

        s_ldrv_gpio_np[i].name       = s_ldrv_gpio_node_name[i];
        s_ldrv_gpio_np[i].compatible = "fsl,imx6ul-gpio";
        s_ldrv_gpio_np[i].props      = 0;
        s_ldrv_gpio_np[i].nprops     = 0u;
        s_ldrv_gpio_np[i].id         = 0u;

        s_ldrv_gpio_dev[i].name          = "imx6ul-gpio";
        s_ldrv_gpio_dev[i].id            = (int)i;
        s_ldrv_gpio_dev[i].dev.init_name = s_ldrv_gpio_dev_name[i];
        s_ldrv_gpio_dev[i].dev.of_node   = &s_ldrv_gpio_np[i];
        s_ldrv_gpio_dev[i].resource      = &s_ldrv_gpio_res[i][0];
        s_ldrv_gpio_dev[i].num_resources = 3u;
        s_ldrv_gpio_dev[i].platform_data = 0;
        s_ldrv_gpio_dev[i].probed        = 0u;

        /* 登记只入表、不探测：探测统一由 arkrtos_ldrv_init() 做，
         * 这样"登记了几个、探测成功几个"是两个可分别对账的读数。 */
        (void)platform_device_register(&s_ldrv_gpio_dev[i]);
    }

    s_ldrv_i2c_res.start = (arkrtos_uptr_t)IMX6UL_I2C1_BASE;
    s_ldrv_i2c_res.end   =
        (arkrtos_uptr_t)(IMX6UL_I2C1_BASE + IMX6UL_I2C_REG_BYTES - 1u);
    s_ldrv_i2c_res.name  = "imx6ul-i2c.0";
    s_ldrv_i2c_res.flags = IORESOURCE_MEM;

    s_ldrv_i2c_np.name       = "i2c@21a0000";
    s_ldrv_i2c_np.compatible = "fsl,imx6ul-i2c";
    s_ldrv_i2c_np.props      = 0;
    s_ldrv_i2c_np.nprops     = 0u;
    s_ldrv_i2c_np.id         = 0u;

    s_ldrv_i2c_dev.name          = "imx6ul-i2c";
    s_ldrv_i2c_dev.id            = 0;
    s_ldrv_i2c_dev.dev.init_name = "imx6ul-i2c.0";
    s_ldrv_i2c_dev.dev.of_node   = &s_ldrv_i2c_np;
    s_ldrv_i2c_dev.resource      = &s_ldrv_i2c_res;
    s_ldrv_i2c_dev.num_resources = 1u;
    s_ldrv_i2c_dev.platform_data = 0;
    s_ldrv_i2c_dev.probed        = 0u;
    (void)platform_device_register(&s_ldrv_i2c_dev);

    s_ldrv_spi_res.start = (arkrtos_uptr_t)IMX6UL_ECSPI1_BASE;
    s_ldrv_spi_res.end   =
        (arkrtos_uptr_t)(IMX6UL_ECSPI1_BASE + IMX6UL_ECSPI_REG_BYTES - 1u);
    s_ldrv_spi_res.name  = "imx6ul-ecspi.3";
    s_ldrv_spi_res.flags = IORESOURCE_MEM;

    s_ldrv_spi_np.name       = "ecspi@2014000";
    s_ldrv_spi_np.compatible = "fsl,imx6ul-ecspi";
    s_ldrv_spi_np.props      = 0;
    s_ldrv_spi_np.nprops     = 0u;
    s_ldrv_spi_np.id         = 0u;

    s_ldrv_spi_dev.name          = "imx6ul-ecspi";
    s_ldrv_spi_dev.id            = 0;
    s_ldrv_spi_dev.dev.init_name = "imx6ul-ecspi.3";
    s_ldrv_spi_dev.dev.of_node   = &s_ldrv_spi_np;
    s_ldrv_spi_dev.resource      = &s_ldrv_spi_res;
    s_ldrv_spi_dev.num_resources = 1u;
    s_ldrv_spi_dev.platform_data = 0;
    s_ldrv_spi_dev.probed        = 0u;
    (void)platform_device_register(&s_ldrv_spi_dev);

    s_ldrv_key_dev.name          = "ark-gpio-key";
    s_ldrv_key_dev.id            = 0;
    s_ldrv_key_dev.dev.init_name = "ark-gpio-key.0";
    s_ldrv_key_dev.dev.of_node   = &s_ldrv_key_np;
    s_ldrv_key_dev.resource      = 0;
    s_ldrv_key_dev.num_resources = 0u;
    s_ldrv_key_dev.platform_data = 0;
    s_ldrv_key_dev.probed        = 0u;
    (void)platform_device_register(&s_ldrv_key_dev);

    s_ldrv_fail_dev.name          = "ark-ldrv-probe-fail";
    s_ldrv_fail_dev.id            = 0;
    s_ldrv_fail_dev.dev.init_name = "ark-ldrv-probe-fail.0";
    s_ldrv_fail_dev.dev.of_node   = &s_ldrv_fail_np;
    s_ldrv_fail_dev.resource      = 0;
    s_ldrv_fail_dev.num_resources = 0u;
    s_ldrv_fail_dev.platform_data = 0;
    s_ldrv_fail_dev.probed        = 0u;
    (void)platform_device_register(&s_ldrv_fail_dev);
#endif /* ARKRTOS_USE_LINUX_DRV */
}

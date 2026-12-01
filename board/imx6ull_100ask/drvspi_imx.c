/**
* @file drvspi_imx.c
* @brief Linux 驱动源码级移植：i.MX6UL/6ULL ECSPI 控制器（spi-imx 的轮询子集）
* @details 这份驱动按 Linux `drivers/spi/spi-imx.c` 的写法组织：
*          `platform_driver` + `probe()` + `struct spi_controller` +
*          `transfer_one()` + `set_cs()` + `readl/writel` + `devm_*` +
*          `of_match_table`。寄存器口径（RM 第 20 章，ECSPI1 基址 0x02008000，
*          每路步长 0x4000）：
*
*            RXDATA   0x00  接收数据（读一次弹一个 32 位字，低字节有效）
*            TXDATA   0x04  发送数据（写一个 32 位字，低字节有效）
*            CONREG   0x08  EN/HT/XCH/SMC | CHANNEL_MODE[4..7] |
*                           PREDIV[12..15] | POSTDIV[8..11] |
*                           CHANNEL_SELECT[18..19] | BURST_LENGTH[20..31]
*            CONFIGREG 0x0C SCLKPHA(cs) / SCLKPOL(cs) / SSBPOL(cs) / SCLKCTL(cs)
*            STATREG  0x18  TE/TDR/TF/RR/RDR/RF/RO/TC（TC 写 1 清）
*            PERIODREG 0x1C 片选之间的等待周期（本驱动不用）
*
*          **本移植只做轮询**：Linux 的 spi-imx 在 TC 中断里推进状态机，本驱动
*          把同一段状态机写成「等 STATREG.TC」的自旋（次数上限，超时回
*          -ETIMEDOUT）。理由与 `drvi2c_imx.c` 相同：本档要证明的是**寄存器
*          序列与总线时序**能跑通，不是吞吐；中断版留给真正要上板的档。
*
*          **与 Linux 的差异（有意 + 仿真边界）**：
*            - `set_cs()` 只记账不发 MMIO。i.MX6UL 的片选由 CONREG 的
*              CHANNEL_SELECT 在每笔突发里驱动，QEMU 的 `imx.spi` 模型也只在
*              CONREG 写时按通道置 CS 线、**没有独立的 CS 控制寄存器**，所以
*              这里"翻转片选"没有可写的寄存器。真机上 CS 由突发自动驱动，
*              这笔账（`cs_asserts`）用来证明总线真的在调 set_cs。
*            - 没有 DMA（`spi_imx->usedma`）、没有 SDMA 脚本、没有 runtime PM、
*              没有多主（`is_slave`）、没有 `prepare_message`。
*            - 位宽只支持 8：QEMU 的模型按「突发长度向上取整到 8 的倍数」逐字节
*              推进（见 `imx_spi_burst_length()`），16/32 位字在模型上会让
*              `burst_length` 停在 8 的倍数之外；真机上 BL 可以是 1..512 位，
*              但那是待上板才验得清的口径。
*            - 分频（PREDIV/POSTDIV）按 RM 算进 CONREG，但 QEMU 的模型**不实现**
*              分频，所以串口读数里的 `sclk` 是"驱动算出来的值"，不是测出来的。
*
*          为什么在 board/ 而不是 kernelsrc/src/：基址、时钟根、compatible 都是
*          这颗芯片的事实；内核核心不许出现芯片名（结构门禁 hw-decoupling 钉）。
*/
#include "arkrtos_ldrv.h"

#if (ARKRTOS_USE_LINUX_DRV == 1)

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/spi.h>
#include <linux/module.h>

#define IMX_ECSPI_RXDATA     0x00u
#define IMX_ECSPI_TXDATA     0x04u
#define IMX_ECSPI_CONREG     0x08u
#define IMX_ECSPI_CONFIGREG  0x0Cu
#define IMX_ECSPI_STATREG    0x18u

#define CONREG_EN            (1u << 0)
#define CONREG_XCH           (1u << 2)
#define CONREG_CHMODE(cs)    (1u << (4u + (cs)))     /* 该通道是主机 */
#define CONREG_PREDIV(v)     (((v) & 0xFu) << 12)
#define CONREG_POSTDIV(v)    (((v) & 0xFu) << 8)
#define CONREG_CS(cs)        (((cs) & 0x3u) << 18)
#define CONREG_BL(bits)      ((((bits) - 1u) & 0xFFFu) << 20)

#define CONFIGREG_SCLKPHA(cs) (1u << (cs))
#define CONFIGREG_SCLKPOL(cs) (1u << (4u + (cs)))
#define CONFIGREG_SSBPOL(cs)  (1u << (12u + (cs)))

#define STATREG_TC           (1u << 7)

/* i.MX6UL 的 ECSPI 时钟根（RM 第 18 章 CCM）：默认 60 MHz。分频只影响真机，
 * QEMU 不实现；写在这里是为了"寄存器序列在真机上也是对的"。 */
#define IMX_ECSPI_CLK_HZ     60000000u
#define IMX_ECSPI_SPIN       200000u

/* ECSPI 每路 4 个硬件片选（RM 第 20 章：CONREG.CHANNEL_SELECT 两位）。 */
#define IMX_ECSPI_CS_NUM     4u

struct imx_ecspi {
    void __iomem          *base;
    struct spi_controller  ctlr;
    u32                    conreg_base;   /* EN|CHMODE|CS|BL|分频：每笔突发复用 */
    u32                    sclk_hz;       /* 当前分频算出来的时钟 */
    u32                    cs_asserts;    /* set_cs 调用次数（模型没有 CS 寄存器） */
    u32                    bytes;         /* 真的换过多少字节（驱动自己的账） */
};

static struct imx_ecspi s_imx_ecspi;

/* 分频：sclk = clk / (2^POSTDIV)，PREDIV 只在需要更慢时用。取"不超过
 * 请求速率的最大可用速率"——SPI 的语义是"设备能跑到多少就给多少"。 */
static u32 imx_ecspi_divider(u32 hz, u32 *sclk)
{
    u32 post = 0u;

    while ((post < 15u) && ((IMX_ECSPI_CLK_HZ >> post) > hz)) {
        post++;
    }
    *sclk = IMX_ECSPI_CLK_HZ >> post;
    if (*sclk > hz) {
        *sclk = hz;     /* 请求比根时钟还快：不谎报，按请求值记账 */
    }
    return post;
}

static int imx_ecspi_setup(struct spi_device *spi)
{
    struct imx_ecspi *p = &s_imx_ecspi;
    u32 cfg;
    u32 cs = (u32)spi->chip_select;
    u32 sclk = 0u;

    if (cs >= IMX_ECSPI_CS_NUM) {
        return -EINVAL;
    }
    /* 相位/极性/片选极性是 CONFIGREG 的按通道位。 */
    cfg = readl(p->base + IMX_ECSPI_CONFIGREG);
    cfg &= ~(CONFIGREG_SCLKPHA(cs) | CONFIGREG_SCLKPOL(cs) | CONFIGREG_SSBPOL(cs));
    if (spi->mode & SPI_CPHA) {
        cfg |= CONFIGREG_SCLKPHA(cs);
    }
    if (spi->mode & SPI_CPOL) {
        cfg |= CONFIGREG_SCLKPOL(cs);
    }
    if (spi->mode & SPI_CS_HIGH) {
        cfg |= CONFIGREG_SSBPOL(cs);
    }
    writel(cfg, p->base + IMX_ECSPI_CONFIGREG);

    p->conreg_base = CONREG_EN | CONREG_CHMODE(cs) | CONREG_CS(cs)
                     | CONREG_POSTDIV(imx_ecspi_divider(spi->max_speed_hz, &sclk));
    p->sclk_hz = sclk;
    /* 必须先写 CONREG 把控制器**使能**：模型（与 RM 的寄存器访问门一样）
     * 在 EN=0 时丢弃一切非 CONREG 写 —— 包括 TXDATA。旧实现「先写 TXDATA
     * 再写 CONREG」在第一次传输时把命令字节丢了，QEMU 的 m25p80 收到的
     * 第一条命令是 0xFF（读数据），JEDEC 读回全 0。实测由 `-trace
     * enable=m25p80*` 定位（见 docs 的 §4.20）。 */
    writel(p->conreg_base, p->base + IMX_ECSPI_CONREG);
    return 0;
}

/* 一个字节的全双工交换：先入 TX FIFO，再用 CONREG 的 XCH 0→1 请求突发，
 * 然后等 TC。顺序与 Linux 的 PIO 路径一致（`writel(tx, TXDATA)` 在
 * `writel(ctrl, CONREG)` 之前）。 */
static int imx_ecspi_xfer_byte(struct imx_ecspi *p, u8 tx, u8 *rx)
{
    u32 spin;
    u32 stat;

    writel((u32)tx, p->base + IMX_ECSPI_TXDATA);
    writel(p->conreg_base | CONREG_XCH, p->base + IMX_ECSPI_CONREG);
    stat = 0u;
    for (spin = 0u; spin < IMX_ECSPI_SPIN; spin++) {
        stat = readl(p->base + IMX_ECSPI_STATREG);
        if (stat & STATREG_TC) {
            break;
        }
    }
    if ((stat & STATREG_TC) == 0u) {
        return -ETIMEDOUT;
    }
    writel(STATREG_TC, p->base + IMX_ECSPI_STATREG);    /* 写 1 清 */
    if (rx) {
        u32 v = readl(p->base + IMX_ECSPI_RXDATA);

        *rx = (u8)(v & 0xFFu);
    }
    p->bytes++;
    return 0;
}

static int imx_ecspi_transfer_one(struct spi_controller *ctlr,
                                  struct spi_device *spi,
                                  struct spi_transfer *xfer)
{
    struct imx_ecspi *p = (struct imx_ecspi *)ctlr->controller_data;
    const u8 *tx = (const u8 *)xfer->tx_buf;
    u8 *rx = (u8 *)xfer->rx_buf;
    unsigned i;
    int rc = 0;

    if (!p) {
        return -EINVAL;
    }
    (void)spi;
    /* 8 位字是这一档的全部能力（见文件头）：其它位宽在 spi_setup() 里就被
     * 控制器能力挡掉了，这里再兜一次，防的是有人改 mask。 */
    if ((xfer->bits_per_word != 0u) && (xfer->bits_per_word != 8u)) {
        return -EOPNOTSUPP;
    }
    for (i = 0u; i < xfer->len; i++) {
        u8 out = tx ? tx[i] : 0xFFu;   /* 只读时发 0xFF（SPI 惯例） */
        u8 in = 0u;

        /* **每个字节都要把 RXDATA 读掉**，即使这一段只发不收：SPI 是全双工的，
         * 命令阶段同样会收到一个字节（m25p80 回 0x00）。不排它，RX FIFO 会
         * 领先一格 —— 实测就是这么错的：JEDEC 读成 0x00 2020（真值 20 20 14），
         * 状态寄存器读成 0x14。见 docs §4.20。 */
        rc = imx_ecspi_xfer_byte(p, out, &in);
        if (rc != 0) {
            return rc;
        }
        if (rx) {
            rx[i] = in;
        }
    }
    return 0;
}

/* 片选：见文件头的仿真边界。这里只证明"总线真的在调它"，不发 MMIO。 */
static int imx_ecspi_set_cs(struct spi_device *spi, bool enable)
{
    struct imx_ecspi *p = &s_imx_ecspi;

    (void)spi;
    if (enable) {
        p->cs_asserts++;
    }
    return 0;
}

int imx_ecspi_stat(uint32 *conreg, uint32 *statreg, u32 *cs_asserts, u32 *bytes)
{
    struct imx_ecspi *p = &s_imx_ecspi;

    if (!p->base) {
        return -ENODEV;
    }
    if (conreg) {
        *conreg = readl(p->base + IMX_ECSPI_CONREG);
    }
    if (statreg) {
        *statreg = readl(p->base + IMX_ECSPI_STATREG);
    }
    if (cs_asserts) {
        *cs_asserts = p->cs_asserts;
    }
    if (bytes) {
        *bytes = p->bytes;
    }
    return 0;
}

static int imx_ecspi_probe(struct platform_device *pdev)
{
    struct imx_ecspi *p = &s_imx_ecspi;
    int rc;

    *p = (struct imx_ecspi){ 0 };
    p->base = devm_platform_ioremap_resource(pdev, 0u);
    if ((void *)0 == (void *)p->base) {
        return -ENOMEM;
    }
    p->ctlr.name = pdev->dev.init_name ? pdev->dev.init_name : "imx-ecspi";
    p->ctlr.dev.init_name = p->ctlr.name;
    p->ctlr.dev.of_node = pdev->dev.of_node;
    p->ctlr.bus_num = 0u;                 /* ECSPI1 = 总线 0（板级事实） */
    p->ctlr.num_chipselect = IMX_ECSPI_CS_NUM;
    /* 只声明模型真能做的：相位/极性。CS 高有效与 LSB-first 没有寄存器路径
     * （前者靠 SSBPOL 但片选不由驱动翻，后者模型不分位序）。 */
    p->ctlr.mode_bits = SPI_MODE_X_MASK;
    p->ctlr.bits_per_word_mask = SPI_BPW_MASK(8u);
    p->ctlr.min_speed_hz = 0u;
    p->ctlr.max_speed_hz = IMX_ECSPI_CLK_HZ;
    p->ctlr.setup = imx_ecspi_setup;
    p->ctlr.set_cs = imx_ecspi_set_cs;
    p->ctlr.transfer_one = imx_ecspi_transfer_one;
    p->ctlr.controller_data = p;
    rc = spi_register_controller(&p->ctlr);
    if (rc != 0) {
        dev_err(&pdev->dev, "spi_register_controller failed rc=%d\n", rc);
        return rc;
    }
    dev_info(&pdev->dev, "imx ecspi at %08lx cs=%u max_hz=%u\n",
             (unsigned long)(arkrtos_uptr_t)p->base,
             (unsigned)p->ctlr.num_chipselect,
             (unsigned)p->ctlr.max_speed_hz);
    return 0;
}

static int imx_ecspi_remove(struct platform_device *pdev)
{
    struct imx_ecspi *p = &s_imx_ecspi;

    (void)pdev;
    (void)spi_unregister_controller(&p->ctlr);
    return 0;
}

static const struct of_device_id imx_ecspi_of_match[] = {
    { .compatible = "fsl,imx6ul-ecspi" },
    { /* sentinel */ }
};

static struct platform_driver imx_ecspi_driver = {
    .probe = imx_ecspi_probe,
    .remove = imx_ecspi_remove,
    .name = "imx6ul-ecspi",
    .of_match_table = imx_ecspi_of_match,
};

module_platform_driver(imx_ecspi_driver);

MODULE_LICENSE("GPL");   /* 元信息只有名字（见 linux/module.h），没有任何 GPL 代码 */
MODULE_AUTHOR("Ark RTOS");
MODULE_DESCRIPTION("Freescale i.MX6UL/6ULL ECSPI controller (source-level port, polling)");

#endif /* ARKRTOS_USE_LINUX_DRV */

/**
* @file drvi2c_imx.c
* @brief Linux 驱动源码级移植：i.MX6UL/6ULL I2C 控制器（i2c-imx 的轮询子集）
* @details 这份驱动按 Linux `drivers/i2c/busses/i2c-imx.c` 的写法组织：
*          `platform_driver` + `probe()` + `struct i2c_adapter` +
*          `struct i2c_algorithm.master_xfer()` + `readb/writeb` + `devm_*` +
*          `of_match_table`。寄存器口径（RM 第 55 章，I2C1 基址 0x021A0000，
*          每路步长 0x4000）：
*
*            IADR(0x00)  从机地址（bit0 是 R/W，本驱动写 addr << 1）
*            IFDR(0x04)  分频（本驱动写 0x0F ≈ 66 MHz / 640 ≈ 100 kHz 档）
*            I2CR(0x08)  IEN/IIEN/MSTA/MTX/TXAK/RSTA
*            I2SR(0x0C)  ICF/IAAS/IBB/IAL/SRW/IIF/RXAK
*            I2DR(0x10)  数据
*
*          **本移植只做轮询**：Linux 的 i2c-imx 在 ICF 中断里推进状态机，
*          本驱动把同一段状态机写成 `while (!(I2SR & ICF))` 的自旋（次数有
*          上限，超时回 -ETIMEDOUT）。原因两层：① 本档 RTOS 的中断链路与
*          GIC 分发还没接到"驱动注册 ISR 就能收到 I2C 事件"的程度（irq 层
*          已经有了，但这一档没有把 I2C 的中断号接进板级表）；② 轮询与中断
*          对总线语义是等价的，差别只在 CPU 占用，而这里要证明的是**寄存器
*          序列与总线时序**能跑通，不是吞吐。中断版留给真正要上板的档。
*
*          不做：DMA 传输、多主仲裁（IAL 只上报不重试）、总线恢复
*          （`i2c_recover_bus`）、runtime PM、时钟树（把 `clk_get` 换成 IFDR
*          常量，见文件末的边界说明）。
*
*          为什么在 board/ 而不是 kernelsrc/src/：基址、分频、compatible 都是
*          这颗芯片的事实；内核核心不许出现芯片名（结构门禁 hw-decoupling 钉）。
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
#include <linux/i2c.h>

#define IMX_I2C_IADR    0x00u
#define IMX_I2C_IFDR    0x04u
#define IMX_I2C_I2CR    0x08u
#define IMX_I2C_I2SR    0x0Cu
#define IMX_I2C_I2DR    0x10u

#define I2SR_ICF        (1u << 7)   /* 一次字节传输完成 */
#define I2SR_IAAS       (1u << 6)   /* 被寻址为从机（本驱动不用） */
#define I2SR_IBB        (1u << 5)   /* 总线忙 */
#define I2SR_IAL        (1u << 4)   /* 仲裁丢失 */
#define I2SR_SRW        (1u << 2)
#define I2SR_IIF        (1u << 1)
#define I2SR_RXAK       (1u << 0)   /* 0 = 收到 ACK */

#define I2CR_IEN        (1u << 7)
#define I2CR_IIEN       (1u << 6)
#define I2CR_MSTA       (1u << 5)
#define I2CR_MTX        (1u << 4)
#define I2CR_TXAK       (1u << 3)
#define I2CR_RSTA       (1u << 2)

/* 自旋上限：QEMU 的模型每条字节几步就完成；真片上 100 kHz 一个字节 ~90 µs，
 * 这里的轮次按"比最慢的真片还宽"取，超时说明控制器真的卡住了。 */
#define IMX_I2C_SPIN    200000u

/* IFDR = 0x0F：i.MX6UL 的 I2C 时钟源 66 MHz 下的 ~100 kHz 档（RM 表 55-4
 * 里 0x0F 对应分频 640）。板级若换了主频，这里必须跟着改 —— 它是这颗芯片的
 * 事实，不是通用常数。 */
#define IMX_I2C_IFDR_100K   0x0Fu

struct imx_i2c_port {
    void __iomem      *base;
    struct i2c_adapter adap;
    const char        *dev_name;
};

static struct imx_i2c_port s_imx_i2c_port;

static uint8 imx_i2c_sr(struct imx_i2c_port *p)
{
    return readb(p->base + IMX_I2C_I2SR);
}

static void imx_i2c_cr(struct imx_i2c_port *p, uint8 v)
{
    writeb(v, p->base + IMX_I2C_I2CR);
}

/* 等一次字节完成。ICF 由"读 I2SR"清（RM 55.4.1），所以这里读一次就是清一次。 */
static int imx_i2c_wait_icf(struct imx_i2c_port *p)
{
    uint32 n;

    for (n = 0u; n < IMX_I2C_SPIN; n++) {
        if ((imx_i2c_sr(p) & I2SR_ICF) != 0u) {
            return 0;
        }
    }
    return -ETIMEDOUT;
}

static int imx_i2c_start(struct imx_i2c_port *p, uint16 addr, int rd)
{
    /* 使能控制器，再进主机发送态。地址字节在下面写进 I2DR —— i.MX 的
     * IADR 只用于从机模式（RM 55.4.1；QEMU 的 imx.i2c 模型同样在"主机模式下
     * 第一次写 I2DR"时发起 start_transfer，并把 I2DR 的 bit7..1 当从机地址）。
     * 早先按"写 IADR 自动发地址"实现，在 QEMU 上地址阶段根本没发生，第一
     * 个数据字节被当成地址，从机 NAK。 */
    writeb(IMX_I2C_IFDR_100K, p->base + IMX_I2C_IFDR);
    imx_i2c_cr(p, I2CR_IEN);
    imx_i2c_cr(p, (uint8)(I2CR_IEN | I2CR_MSTA | I2CR_MTX));
    writeb((uint8)(((addr & 0x7Fu) << 1) | (rd ? 1u : 0u)),
           p->base + IMX_I2C_I2DR);
    if (imx_i2c_wait_icf(p) != 0) {
        return -ETIMEDOUT;
    }
    if ((imx_i2c_sr(p) & I2SR_RXAK) != 0u) {
        return -ENXIO;          /* 地址阶段没应答：总线上没这个从机 */
    }
    return 0;
}

static void imx_i2c_stop(struct imx_i2c_port *p)
{
    uint32 n;

    imx_i2c_cr(p, I2CR_IEN);
    /* 等总线真的空下来再返回：stop 是同步契约（arkrtos_ldrv.h 里同一条）。 */
    for (n = 0u; n < IMX_I2C_SPIN; n++) {
        if ((imx_i2c_sr(p) & I2SR_IBB) == 0u) {
            break;
        }
    }
}

/* 写一段：返回 0 或负 errno。 */
static int imx_i2c_write_bytes(struct imx_i2c_port *p, const uint8 *buf, int len)
{
    int i;

    for (i = 0; i < len; i++) {
        writeb(buf[i], p->base + IMX_I2C_I2DR);
        if (imx_i2c_wait_icf(p) != 0) {
            return -ETIMEDOUT;
        }
        if ((imx_i2c_sr(p) & I2SR_RXAK) != 0u) {
            return -ENXIO;      /* 从机没应答：设备不在/被拔掉 */
        }
    }
    return 0;
}

/* 读一段：切到接收态（清 MTX）后逐字节读 I2DR；最后一字节前置 TXAK=1
 * 让主机回 NAK（RM 55.4.1，真片上必须这样收尾）。
 *
 * **第一次 I2DR 读是"哑读"**，必须丢掉：i.MX 的接收是"读一次、取上一个
 * 字节、同时启动下一次接收"，所以每次读 I2DR 返回的是**上一次**已经收完
 * 的字节，读动作本身才去搬下一个字节（RM 55.4.1；QEMU 的 imx.i2c 模型里
 * 也是先返回 `i2dr_read` 再 `i2c_recv()`）。不丢这一下，整串数据会右移
 * 一个字节，最后一个字节变成 0xff。 */
static int imx_i2c_read_bytes(struct imx_i2c_port *p, uint8 *buf, int len)
{
    int i;
    uint8 cr = (uint8)(I2CR_IEN | I2CR_MSTA);

    /* 切到接收：清 MTX。 */
    imx_i2c_cr(p, cr);

    /* 哑读：返回的是地址阶段残留，丢弃；这一次读启动第一个字节的接收。 */
    (void)readb(p->base + IMX_I2C_I2DR);

    for (i = 0; i < len; i++) {
        if (i == (len - 1)) {
            imx_i2c_cr(p, (uint8)(cr | I2CR_TXAK));
        } else {
            imx_i2c_cr(p, cr);
        }
        if (imx_i2c_wait_icf(p) != 0) {
            return -ETIMEDOUT;
        }
        buf[i] = readb(p->base + IMX_I2C_I2DR);
    }
    return 0;
}

/* 重复起始：RSTA 与 MSTA 同写（RM 55.4.1）。控制器在这里结束上一段传输，
 * 地址回到"未设定"，所以接下来还要再写一次 I2DR 地址字节。 */
static int imx_i2c_restart(struct imx_i2c_port *p, uint16 addr, int rd)
{
    imx_i2c_cr(p, (uint8)(I2CR_IEN | I2CR_MSTA | I2CR_RSTA | I2CR_MTX));
    writeb((uint8)(((addr & 0x7Fu) << 1) | (rd ? 1u : 0u)),
           p->base + IMX_I2C_I2DR);
    if (imx_i2c_wait_icf(p) != 0) {
        return -ETIMEDOUT;
    }
    if ((imx_i2c_sr(p) & I2SR_RXAK) != 0u) {
        return -ENXIO;
    }
    return 0;
}

/* master_xfer：按消息序列推进。`msgs[i].flags & I2C_M_RD` 决定方向；
 * 每一帧重新发起始（组合传输的"重复起始"就是 RSTA）。 */
static int imx_i2c_xfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
    struct imx_i2c_port *p = (struct imx_i2c_port *)adap->algo_data;
    int i;
    int rc = 0;

    if (!p) {
        return -ENODEV;
    }
    for (i = 0; i < num; i++) {
        struct i2c_msg *m = &msgs[i];
        int rd = (m->flags & I2C_M_RD) ? 1 : 0;

        if (i == 0) {
            rc = imx_i2c_start(p, m->addr, rd);
        } else {
            rc = imx_i2c_restart(p, m->addr, rd);
        }
        if (rc != 0) {
            break;
        }
        if (rd) {
            rc = imx_i2c_read_bytes(p, m->buf, (int)m->len);
        } else {
            rc = imx_i2c_write_bytes(p, m->buf, (int)m->len);
        }
        if (rc != 0) {
            break;
        }
    }
    imx_i2c_stop(p);
    if (rc != 0) {
        dev_err(&adap->dev, "xfer failed rc=%d at msg %d\n", rc, i);
        return rc;
    }
    return num;
}

static u32 imx_i2c_functionality(struct i2c_adapter *adap)
{
    (void)adap;
    return I2C_FUNC_I2C | I2C_FUNC_SMBUS_BYTE | I2C_FUNC_SMBUS_BYTE_DATA |
           I2C_FUNC_SMBUS_WORD_DATA;
}

static const struct i2c_algorithm s_imx_i2c_algo = {
    .master_xfer = imx_i2c_xfer,
    .functionality = imx_i2c_functionality,
};

static int imx_i2c_probe(struct platform_device *pdev)
{
    struct imx_i2c_port *p = &s_imx_i2c_port;
    int rc;

    /* 不用 memset：目标侧 -nostdlib，shim 头里没有 libc 的声明；
     * 复合字面量给整块清零，语义完全等价。 */
    *p = (struct imx_i2c_port){ 0 };
    p->base = devm_platform_ioremap_resource(pdev, 0u);
    if ((void *)0 == (void *)p->base) {
        return -ENOMEM;
    }
    p->dev_name = pdev->dev.init_name ? pdev->dev.init_name : "i2c-imx";
    p->adap.name = p->dev_name;
    p->adap.dev.init_name = p->dev_name;
    p->adap.algo = &s_imx_i2c_algo;
    p->adap.algo_data = p;
    p->adap.nr = 0u;        /* i.MX6UL 的第一路 = I2C1 = 总线 0（板级事实） */
    rc = i2c_add_adapter(&p->adap);
    if (rc != 0) {
        dev_err(&pdev->dev, "i2c_add_adapter failed rc=%d\n", rc);
        return rc;
    }
    dev_info(&pdev->dev, "imx i2c at %08lx\n",
             (unsigned long)(arkrtos_uptr_t)p->base);
    return 0;
}

static int imx_i2c_remove(struct platform_device *pdev)
{
    struct imx_i2c_port *p = &s_imx_i2c_port;

    (void)pdev;
    i2c_del_adapter(&p->adap);
    return 0;
}

static const struct of_device_id imx_i2c_dt_ids[] = {
    { .compatible = "fsl,imx6ul-i2c" },
    { /* sentinel */ }
};

static struct platform_driver imx_i2c_driver = {
    .probe = imx_i2c_probe,
    .remove = imx_i2c_remove,
    .name = "imx6ul-i2c",
    .of_match_table = imx_i2c_dt_ids,
};

module_platform_driver(imx_i2c_driver);

#endif /* ARKRTOS_USE_LINUX_DRV */

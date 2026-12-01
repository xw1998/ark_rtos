/**
* @file drvspiflash.c
* @brief Linux 驱动源码级移植：SPI NOR 闪存的**最小客户端**（spi-nor-lite）
* @details 这份驱动按 Linux `drivers/mtd/spi-nor/core.c` 的读路径写法组织——
*          只保留"能把身份读出来"的那一段：`spi_driver` + `probe()` +
*          `spi_write_then_read()` + sysfs 属性 + `module_spi_driver()`。
*          命令口径（JEDEC JESD216 / 各家 NOR 数据手册一致）：
*
*            RDID  0x9F  读识别：3 字节（厂商、存储类型、容量码）
*            RDSR  0x05  读状态寄存器：1 字节（bit0 WIP、bit1 WEL、
*                        bit2..6 BP、bit7 SRWD）
*
*          典型读数（QEMU `m25p80` 器件模型 / 常见 W25Q 系列）：
*            0xEF 0x40 0x16  → Winbond W25Q32（4 MiB）
*            0x20 0x20 0x13  → Micron M25P40（512 KiB）
*
*          **与 Linux 的差异（有意）**：
*            - 不是 mtd 设备：本档没有 MTD 核心、没有 mtdblock、没有
*              `spi_nor_scan()` 的 SFDP 解析与 4 字节地址模式协商。接入
*              MTD 属于另一笔账（见 docs/欠账盘点.md），这里证明的是
*              "SPI 客户端经总线框架真的和器件交换了字节"。
*            - 不做写/擦除：写需要 WEL + 页对齐 + 等待 WIP 轮询，擦除要
*              扇区命令；本档的 QEMU 器件是只读镜像（没有命令行给的后备
*              文件），写路径无法验证，所以不写假的成功。
*            - 没有锁定/保护位管理（`BP`/`SRWD` 只读出来给用户态看）。
*            - 属性名不是 sysfs 的 mtd 名字（`jedec_id` / `status` 是本档
*              自定的），Linux 用户态看到的是 /sys/class/mtd 那一套。
*
*          为什么在 board/ 而不是 kernelsrc/src/：SPI NOR 是挂在 SPI 上的
*          器件类型，器件命令集属于板级事实；换一颗 Flash 就换这份文件。
*
*          **仿真边界（QEMU m25p80 器件模型）**：m25p80 的 RDSR(0x05) 进入
*          `data_read_loop` 连续读状态，**只有片选撤销 `m25p80_cs(false)` 才
*          退得出来**；QEMU 的 `fsl-imx6ul.c` 没有把 imx_spi 的 cs gpio 连到
*          器件，CS 永远处于选中，`imx_spi` 也没有可撤销 CS 的寄存器 ——
*          因此**每条 RDSR 都是"最后一次"**：读完之后同一器件上的任何命令
*          字节都会被当成连续读的数据吞掉，RDID 也会读回全 0。
*          处置：**probe 只读 RDID（6 字节，可重复）**，状态寄存器留给
*          `status` 属性现读，调用方必须把它当成"本次驱动生命期内最后一次
*          总线操作"。真机有真实 CS，不存在这条限制（见 docs §4.20）。
*/
#include "arkrtos_ldrv.h"

#if (ARKRTOS_USE_LINUX_DRV == 1)

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/device.h>
#include <linux/spi.h>
#include <linux/sysfs.h>
#include <linux/module.h>

#define SPI_NOR_CMD_RDID    0x9Fu   /* 读识别（前 3 字节是 JEDEC，后 3 字节是 EID） */
#define SPI_NOR_CMD_RDSR    0x05u   /* 读状态寄存器（1 字节） */
/* Linux 的 `spi_nor_read_id()` 读数就是 `SPI_NOR_MAX_ID_LEN = 6`：3 字节
 * JEDEC + 3 字节扩展 ID。**必须读满 6 字节**：SPI NOR 的命令状态机是"按
 * 命令长度继续吐字节"，少读的字节会在下一条命令时被当成数据 —— 实测
 * 少读 3 字节后，紧接着的 RDSR(0x05) 被器件当成 ID 流的第 4 个数据字节
 * 吃掉了（JEDEC 读成 0x00 2020、状态读成 0x14 就是这样来的）。见 docs §4.20。 */
#define SPI_NOR_ID_LEN      6u

#define SPI_NOR_SR_WIP      0x01u   /* 写/擦除进行中 */
#define SPI_NOR_SR_WEL      0x02u   /* 写使能锁存 */
#define SPI_NOR_SR_BP_MASK  0x7Cu   /* 块保护位 2..6 */
#define SPI_NOR_SR_SRWD     0x80u   /* 状态寄存器写保护 */

struct spi_nor_lite {
    struct spi_device *spi;
    u32  jedec;         /* 24 位：厂商 << 16 | 类型 << 8 | 容量码 */
    u8   status;
    u32  reads;         /* 这份驱动自己发起的消息条数（与总线账本互校） */
};

/* 驱动私有数据放静态池：SPI 设备本身来自静态池（见 linux/spi.h 与
 * arkrtos_ldrv.c 的 s_spi_dev_pool），这里同样不用堆。 */
static struct spi_nor_lite s_nor_pool[ARK_LDRV_SPI_DEVICE_MAX];
static u32 s_nor_used;

static struct spi_nor_lite *nor_alloc(struct spi_device *spi)
{
    u32 i;

    for (i = 0u; i < ARK_LDRV_SPI_DEVICE_MAX; i++) {
        if (s_nor_pool[i].spi == (struct spi_device *)0) {
            s_nor_pool[i].spi = spi;
            s_nor_pool[i].jedec = 0u;
            s_nor_pool[i].status = 0u;
            s_nor_pool[i].reads = 0u;
            if ((i + 1u) > s_nor_used) {
                s_nor_used = i + 1u;
            }
            return &s_nor_pool[i];
        }
    }
    return (struct spi_nor_lite *)0;
}

static void nor_free(struct spi_nor_lite *d)
{
    if (d) {
        d->spi = (struct spi_device *)0;
    }
}

/* 读 6 字节识别码（前 3 字节为 JEDEC）。`spi_write_then_read()` 是两段消息
 * （命令 + 数据），与 Linux 的 `spi_nor_read_id()` 同路径，不复制缓冲区。 */
static int nor_read_jedec(struct spi_nor_lite *d, u32 *out)
{
    u8 cmd = SPI_NOR_CMD_RDID;
    u8 id[SPI_NOR_ID_LEN];
    int rc;

    id[0] = 0u;
    id[1] = 0u;
    id[2] = 0u;
    id[3] = 0u;
    id[4] = 0u;
    id[5] = 0u;
    rc = spi_write_then_read(d->spi, &cmd, 1u, id, SPI_NOR_ID_LEN);
    if (rc != 0) {
        return rc;
    }
    d->reads++;
    /* 全 0x00 / 全 0xFF 是 MISO 没接或器件没上电的典型读数：**报错而不是
     * 报一个"看起来像 ID 的 ID"**。这条和 Linux `spi_nor_read_id()` 里
     * "JEDEC 全 0/全 FF 视为无器件"同一口径。 */
    if (((id[0] == 0x00u) && (id[1] == 0x00u) && (id[2] == 0x00u))
        || ((id[0] == 0xFFu) && (id[1] == 0xFFu) && (id[2] == 0xFFu))) {
        dev_err(&d->spi->dev, "rdid returned %02x %02x %02x: no device?\n",
                (unsigned)id[0], (unsigned)id[1], (unsigned)id[2]);
        return -ENODEV;
    }
    d->jedec = ((u32)id[0] << 16) | ((u32)id[1] << 8) | (u32)id[2];
    *out = d->jedec;
    return 0;
}

static int nor_read_status(struct spi_nor_lite *d, u8 *out)
{
    int v = spi_w8r8(d->spi, SPI_NOR_CMD_RDSR);

    if (v < 0) {
        return v;
    }
    d->reads++;
    d->status = (u8)(v & 0xFF);
    *out = d->status;
    return 0;
}

/* `jedec_id` **现读**而不是回缓存：缓存只能证明 probe 那一刻读过，现读才能
 * 证明"用户态 cat 一次就真的走了一次总线"。读失败回负 errno，缓存保持原值
 * （同 tmp105："读失败就不更新"）。
 *
 * `status` 也是现读，但它是 QEMU 上的**一次性**操作：RDSR 进连续读循环且
 * CS 撤不掉（见文件头「仿真边界」），读完这条命令之后同器件的后续命令都
 * 会被当数据吞掉。因此 demo 把它安排在最后一步，驱动层面不做缓存假象。 */
static ssize_t jedec_id_show(struct device *dev, struct device_attribute *attr,
                             char *buf)
{
    struct spi_nor_lite *d = (struct spi_nor_lite *)dev_get_drvdata(dev);
    u32 id;
    int rc;

    (void)attr;
    if (!d) {
        return -ENODEV;
    }
    rc = nor_read_jedec(d, &id);
    if (rc != 0) {
        return (ssize_t)rc;
    }
    return (ssize_t)sysfs_emit(buf, "%06x\n", (unsigned)id);
}

static ssize_t status_show(struct device *dev, struct device_attribute *attr,
                           char *buf)
{
    struct spi_nor_lite *d = (struct spi_nor_lite *)dev_get_drvdata(dev);
    u8 st;
    int rc;

    (void)attr;
    if (!d) {
        return -ENODEV;
    }
    rc = nor_read_status(d, &st);
    if (rc != 0) {
        return (ssize_t)rc;
    }
    return (ssize_t)sysfs_emit(buf, "%02x\n", (unsigned)st);
}

/* 器件型号：把 24 位 ID 翻译成人能读的名字（表里只放本档与 QEMU 会出现的
 * 几颗；没收录的回 "unknown" —— 不猜）。 */
static ssize_t partname_show(struct device *dev, struct device_attribute *attr,
                             char *buf)
{
    static const struct {
        u32 id;
        const char *name;
    } known[] = {
        { 0xEF4016u, "w25q32" },
        { 0xEF4017u, "w25q64" },
        { 0xEF4018u, "w25q128" },
        { 0x202013u, "m25p40" },
        { 0x202014u, "m25p80" },
        { 0x20BA17u, "n25q64" },
    };
    struct spi_nor_lite *d = (struct spi_nor_lite *)dev_get_drvdata(dev);
    u32 i;

    (void)attr;
    if (!d) {
        return -ENODEV;
    }
    for (i = 0u; i < (u32)(sizeof(known) / sizeof(known[0])); i++) {
        if (known[i].id == d->jedec) {
            return (ssize_t)sysfs_emit(buf, "%s\n", known[i].name);
        }
    }
    return (ssize_t)sysfs_emit(buf, "unknown\n");
}

static DEVICE_ATTR_RO(jedec_id);
static DEVICE_ATTR_RO(status);
static DEVICE_ATTR_RO(partname);

static struct attribute *spi_nor_attrs[] = {
    &dev_attr_jedec_id.attr,
    &dev_attr_status.attr,
    &dev_attr_partname.attr,
    (struct attribute *)0,
};

static const struct attribute_group spi_nor_group = {
    .attrs = spi_nor_attrs,
};

static int spi_nor_lite_probe(struct spi_device *spi)
{
    struct spi_nor_lite *d;
    u32 id = 0u;
    int rc;

    d = nor_alloc(spi);
    if (!d) {
        dev_err(&spi->dev, "no free spi-nor slot\n");
        return -ENOSPC;
    }
    spi_set_drvdata(spi, d);
    /* probe 只读 RDID：它在任何 SPI NOR 上都是幂等的、可重复的命令。状态
     * 寄存器**不在 probe 里读** —— 见文件头「仿真边界」，RDSR 在 QEMU 上是
     * 一次性操作，probe 读掉之后用户态就再也读不到（真机上 probe 读状态
     * 判 WIP 是常规做法，这里为了两端读数一致把它挪到属性里按需读）。 */
    rc = nor_read_jedec(d, &id);
    if (rc != 0) {
        spi_set_drvdata(spi, (void *)0);
        nor_free(d);
        return rc;
    }
    rc = sysfs_create_group(&spi->dev, &spi_nor_group);
    if (rc != 0) {
        dev_err(&spi->dev, "sysfs_create_group failed rc=%d\n", rc);
        spi_set_drvdata(spi, (void *)0);
        nor_free(d);
        return rc;
    }
    dev_info(&spi->dev, "jedec %06x\n", (unsigned)id);
    return 0;
}

static int spi_nor_lite_remove(struct spi_device *spi)
{
    struct spi_nor_lite *d = (struct spi_nor_lite *)spi_get_drvdata(spi);

    sysfs_remove_group(&spi->dev, &spi_nor_group);
    if (d) {
        spi_set_drvdata(spi, (void *)0);
        nor_free(d);
    }
    return 0;
}

static const struct spi_device_id spi_nor_lite_id[] = {
    { "spi-nor-lite", 0 },
    { /* sentinel */ }
};
MODULE_DEVICE_TABLE(spi, spi_nor_lite_id);

static const struct of_device_id spi_nor_lite_dt_ids[] = {
    { .compatible = "ark,spi-nor-lite" },
    { /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, spi_nor_lite_dt_ids);

static struct spi_driver spi_nor_lite_driver = {
    .probe = spi_nor_lite_probe,
    .remove = spi_nor_lite_remove,
    .name = "spi-nor-lite",
    .of_match_table = spi_nor_lite_dt_ids,
    .id_table = spi_nor_lite_id,
};

module_spi_driver(spi_nor_lite_driver);

MODULE_LICENSE("GPL");   /* 元信息只有名字（见 linux/module.h），没有任何 GPL 代码 */
MODULE_AUTHOR("Ark RTOS");
MODULE_DESCRIPTION("Minimal SPI NOR client: JEDEC ID + status register (source-level port)");

#endif /* ARKRTOS_USE_LINUX_DRV */

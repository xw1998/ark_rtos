/**
* @file linux/regmap.h
* @brief Linux 驱动 shim：MMIO 寄存器映射（自研，regmap 的最小子集）
* @details Linux 4.5+ 的驱动普遍用 `regmap` 访问寄存器：驱动的读/写只描述
*          「哪个寄存器、什么值」，字节序、位宽、跨总线细节交给 regmap。
*          这里只实现 **MMIO 总线**，因为 Ark 的驱动是内存映射设备：
*
*            regmap = 基址 + 寄存器地址策略 + 值位宽
*
*          基址由驱动从 `platform_get_resource()` / `devm_ioremap_resource()`
*          拿到后传进来 —— 本层不认识任何芯片、任何寄存器偏移，换一颗 SoC
*          驱动一行不改。
*
*          语义与边界（都是显式选择，不是"还没做"）：
*            - `reg_bits` 只支持 32：MMIO 的寄存器地址是字节偏移，不是 8/16 位
*              地址总线；别的值 `-EINVAL`，不假装能编址；
*            - `val_bits` 支持 8 / 16 / 32，分别走 `readb/readw/readl`；
*            - `reg_stride`：地址 = reg * stride（stride 0 视为 1）；
*            - `max_register`：非 0 时越界 `-EIO`（Linux 同为 -EIO）；
*            - `read_flag_mask` / `write_flag_mask`：按 Linux MMIO 语义**或进
*              寄存器地址**（用于把 R/W 位编码在地址里的器件）；
*            - `readable_reg` / `writeable_reg`：返回 false 时 `-EIO`；
*            - **没有寄存器缓存**：每次 `regmap_read` 都真的读硬件。Linux 的
*              `regcache` 是性能设施，没有它语义仍然正确（读到的是当前值），
*              只是慢；`volatile_reg`/`precious_reg` 因此只接受、不使用；
*            - 没有 `regmap_field` / `regmap_irq` / `regmap_bus` / I2C/SPI
*              总线 / `regmap_read_poll_timeout`（后者要延时原语，见
*              `arkrtos_ldrv.h` 的边界）；驱动要轮询就自己 `regmap_read` 循环。
*
*          `devm_regmap_init_mmio()` 的释放走 `struct device` 的 `res[]`：
*          `regmap_exit()` 就是 `kfree(map)`，与那张表的卸载动作一致，因此
*          不需要第四张表。
*/
#ifndef _LINUX_REGMAP_H
#define _LINUX_REGMAP_H

#include <linux/types.h>
#include <linux/device.h>

struct regmap;

struct regmap_config {
    const char   *name;
    int           reg_bits;          /* 必须 32 */
    int           val_bits;          /* 8 / 16 / 32 */
    unsigned int  reg_stride;        /* 0 = 1 */
    unsigned int  max_register;      /* 0 = 不检查 */
    unsigned int  read_flag_mask;    /* 或进寄存器地址 */
    unsigned int  write_flag_mask;
    bool        (*readable_reg)(struct device *dev, unsigned int reg);
    bool        (*writeable_reg)(struct device *dev, unsigned int reg);
    bool        (*volatile_reg)(struct device *dev, unsigned int reg);
    bool        (*precious_reg)(struct device *dev, unsigned int reg);
};

struct regmap *regmap_init_mmio(struct device *dev, void __iomem *base,
                                const struct regmap_config *config);
struct regmap *devm_regmap_init_mmio(struct device *dev, void __iomem *base,
                                     const struct regmap_config *config);
void regmap_exit(struct regmap *map);

int regmap_read(struct regmap *map, unsigned int reg, unsigned int *val);
int regmap_write(struct regmap *map, unsigned int reg, unsigned int val);
/* (old & ~mask) | (val & mask)；值没变就不写（省一次 MMIO）。 */
int regmap_update_bits(struct regmap *map, unsigned int reg,
                       unsigned int mask, unsigned int val);
/* 连续寄存器批量读写：val_count 个 **值**（按 val_bits 宽度紧排）。 */
int regmap_bulk_read(struct regmap *map, unsigned int reg, void *val,
                     arkrtos_uptr_t val_count);
int regmap_bulk_write(struct regmap *map, unsigned int reg, const void *val,
                      arkrtos_uptr_t val_count);

#endif /* _LINUX_REGMAP_H */

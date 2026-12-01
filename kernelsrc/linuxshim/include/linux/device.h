/**
* @file linux/device.h
* @brief Linux 驱动 shim：设备模型（自研）
* @details `struct device` 只保留驱动真正用到的字段：名字、driver_data、
*          设备树节点、所属 platform_device 的反向指针。`devm_kzalloc()` 的
*          登记表也挂在 device 上（8 条定长），由总线在探测失败/卸载时统一
*          逆序释放 —— 这条 unwind 是 Linux 驱动"probe 里随手分配、失败不用
*          手写 goto 清理"的前提，不能省。
*/
#ifndef _LINUX_DEVICE_H
#define _LINUX_DEVICE_H

#include <linux/types.h>
#include <linux/slab.h>
/* dev_err()/dev_info() 这一族在 Linux 里由 device.h 带出来（dev_printk.h），
 * 驱动只 include <linux/device.h> 就能用；这里照做，避免驱动多写一行 include。 */
#include <linux/printk.h>

struct device_node;
struct platform_device;

/* devres 登记表深度。Linux 的 devres 是链表、深度无上限；这里是定长表，
 * 所以按"最贪的驱动"来定：一颗片子 11 个 GPIO bank 的控制器要
 * 13 次 `devm_ioremap_resource()`（11 bank + EXTI + SYSCFG）+ 控制器私有
 * 结构 1 次 `devm_kzalloc()`。旧值 8 让第 9 次 mapping 以 -ENOMEM 失败，
 * 症状是"probe 在第 8 块窗口上莫名其妙失败"（不是寄存器、不是设备树）。
 * 16 覆盖这个形状并留 2 格余量；每条 4 字节，代价是每个 `struct device`
 * 多 32 字节 —— 吃紧的板子可用 `-DARK_LDRV_DEVRES_MAX=` 按构建裁剪。 */
#ifndef ARK_LDRV_DEVRES_MAX
#define ARK_LDRV_DEVRES_MAX 16
#endif

struct ldrv_devres {
    void *ptr;
};

/* devm_request_irq() 的登记项。它单独一张表、不并进 res[]：res[] 里的东西
 * 卸载时是 kfree（堆内存），而中断要用 free_irq(irq, dev_id) 摘处理器 ——
 * 混在一张表里就得给每项加"类型"字段，那等于把一个 8 项的定长表做成半个
 * devres 框架。两张表各自 4 项，够用且读得懂。 */
#define ARK_LDRV_DEVRES_IRQ_MAX 4

struct ldrv_devres_irq {
    u32   irq;
    void *dev_id;
};

/* devm_gpiod_get() 的登记项：卸载时 gpiod_put()。与上面两张表同理分开：
 * 释放动作不同（gpiod_put → gpio_free），混表就要加类型字段。 */
#define ARK_LDRV_DEVRES_GPIOD_MAX 4

struct gpio_desc;

struct ldrv_devres_gpiod {
    struct gpio_desc *desc;
};

/* dmam_alloc_coherent() 的登记项：卸载时 dma_free_coherent()（要板级 DMA ops）。
 * 与上面三张表同理分开：释放动作是「交给板级分配器」，不是 kfree/free_irq。 */
/* devm_gpiod_get_array() 的登记项：卸载时 gpiod_put_array()（整组描述符
 * 一起退回）。与单描述符那张表分开，理由同上：释放动作不同。 */
#define ARK_LDRV_DEVRES_GPIOD_ARR_MAX 2

struct gpio_descs;

struct ldrv_devres_gpiod_arr {
    struct gpio_descs *descs;
};

/* devm_clk_get() 的登记项：卸载时 clk_put()。与上面几张表同理分开：释放动作是
 * 「退回时钟句柄的引用」，不是 kfree/free_irq/gpiod_put。 */
#define ARK_LDRV_DEVRES_CLK_MAX 2

struct clk;

struct ldrv_devres_clk {
    struct clk *clk;
};

#define ARK_LDRV_DEVRES_DMA_MAX 2

struct ldrv_devres_dma {
    void           *cpu;
    arkrtos_uptr_t  size;
    dma_addr_t      handle;
};

/* dmam_pool_create() 的登记项：卸载时 dma_pool_destroy()（池自己再把每块
 * 交回板级分配器）。与 res_dma 分开：释放动作是「整池退回」，不是单块 free。 */
#define ARK_LDRV_DEVRES_POOL_MAX 2

struct dma_pool;

struct ldrv_devres_pool {
    struct dma_pool *pool;
};

/* sysfs 属性登记表：属性对象是驱动里静态定义的，这里只记「哪个设备上叫什么
 * 名字」——分组会把组名前缀拼进来，所以名字要单独存一份（定长 32 字节，含
 * NUL；更长的名字建组时显式失败，不截断）。 */
#define ARK_LDRV_SYSFS_MAX      8
#define ARK_LDRV_SYSFS_NAME_MAX 32

struct attribute;

struct ldrv_sysfs_entry {
    const struct attribute *attr;   /* 驱动静态表里的那份，不复制回调 */
    char                    name[ARK_LDRV_SYSFS_NAME_MAX];
};

/* devm_device_add_group() 的登记项：卸载时 sysfs_remove_group()。与上面各表
 * 同理分开：释放动作是「摘掉用户态入口」，不是 kfree/free_irq。 */
#define ARK_LDRV_DEVRES_SYSFS_MAX 2

struct attribute_group;

struct ldrv_devres_sysfs {
    const struct attribute_group *grp;
};

struct device {
    const char          *init_name;
    void                *driver_data;
    const struct device_node *of_node;
    struct platform_device   *pdev;      /* 由总线填；不属于 platform 设备时为 NULL */
    struct ldrv_devres   res[ARK_LDRV_DEVRES_MAX];
    u32                  res_used;
    struct ldrv_devres_irq res_irq[ARK_LDRV_DEVRES_IRQ_MAX];
    u32                  res_irq_used;
    struct ldrv_devres_gpiod res_gpiod[ARK_LDRV_DEVRES_GPIOD_MAX];
    u32                  res_gpiod_used;
    struct ldrv_devres_dma res_dma[ARK_LDRV_DEVRES_DMA_MAX];
    u32                  res_dma_used;
    struct ldrv_devres_gpiod_arr res_gpiod_arr[ARK_LDRV_DEVRES_GPIOD_ARR_MAX];
    u32                  res_gpiod_arr_used;
    struct ldrv_devres_clk res_clk[ARK_LDRV_DEVRES_CLK_MAX];
    u32                  res_clk_used;
    struct ldrv_devres_pool res_pool[ARK_LDRV_DEVRES_POOL_MAX];
    u32                  res_pool_used;
    struct ldrv_sysfs_entry sysfs[ARK_LDRV_SYSFS_MAX];
    u32                  sysfs_used;
    struct ldrv_devres_sysfs res_sysfs[ARK_LDRV_DEVRES_SYSFS_MAX];
    u32                  res_sysfs_used;
    /* DMA 掩码：Linux 是 `u64 *dma_mask` + `u64 coherent_dma_mask`，驱动既会
     * 经 dma_set_mask() 设置，也会直接写 `*dev->dma_mask`。两个字段都保留：
     * 指针为空时按 Linux 语义「没有专门设置」，读数走 coherent 那一份。 */
    u64                 *dma_mask;
    u64                  dma_mask_store;
    u64                  coherent_dma_mask;
};

static inline const char *dev_name(const struct device *dev)
{
    return (dev && dev->init_name) ? dev->init_name : "(unnamed)";
}

static inline void *dev_get_drvdata(const struct device *dev)
{
    return dev ? dev->driver_data : (void *)0;
}

static inline void dev_set_drvdata(struct device *dev, void *data)
{
    if (dev) {
        dev->driver_data = data;
    }
}

void *devm_kzalloc(struct device *dev, arkrtos_uptr_t size, u32 flags);
void  devm_kfree(struct device *dev, void *ptr);
void  arkrtos_ldrv_devres_release_all(struct device *dev);
u32   arkrtos_ldrv_devres_used(const struct device *dev);
u32   arkrtos_ldrv_devres_dma_used(const struct device *dev);

#endif /* _LINUX_DEVICE_H */

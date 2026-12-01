/**
* @file linux/platform_device.h
* @brief Linux 驱动 shim：platform 总线（自研）
* @details 板级注册 `struct platform_device`（名字 + 资源数组 + 可选静态
*          设备树节点），驱动注册 `struct platform_driver`（probe/remove +
*          `of_match_table`）；总线按「compatible 先、名字后」匹配，匹配成功
*          调 `probe()`，失败调用 devres unwind 并把设备标成"探测失败"。
*
*          资源访问口与 Linux 同名：`platform_get_resource()` /
*          `platform_get_irq()` / `devm_platform_ioremap_resource()`。最后这个在
*          Linux 里把 phys 映射成 virt；Ark 上内核态就是物理地址直访（A7 的
*          MMIO 恒等映射），所以它做三件事：校验资源在半天/设备窗口内、返回
*          基址、把整段登记进 devres（无 munmap 语义，登记只为统一记账）。
*/
#ifndef _LINUX_PLATFORM_DEVICE_H
#define _LINUX_PLATFORM_DEVICE_H

#include <linux/types.h>
#include <linux/device.h>
#include <linux/of.h>
#include <linux/errno.h>

#define IORESOURCE_MEM  0x00000200u
#define IORESOURCE_IRQ  0x00000400u
#define IORESOURCE_IO   0x00000100u

/* IRQ 资源的触发类型位（与 Linux 同值）。板级在资源上声明「这条线是低电平
 * 触发」；`request_irq()` 上使能前会把它翻成 IRQ_TYPE_* 交给控制器的
 * `irq_set_type`。没有这些位 = 触发类型由控制器/DT 决定，驱动不改。 */
#define IORESOURCE_IRQ_HIGHEDGE   0x00000001u
#define IORESOURCE_IRQ_LOWEDGE    0x00000008u
#define IORESOURCE_IRQ_HIGHLEVEL  0x00000002u
#define IORESOURCE_IRQ_LOWLEVEL   0x00000004u

#define PLATFORM_DEVID_NONE (-1)
#define PLATFORM_DEVID_AUTO (-2)

struct resource {
    arkrtos_uptr_t start;
    arkrtos_uptr_t end;
    const char    *name;
    u32            flags;
};

struct platform_device {
    const char               *name;
    int                       id;
    struct device             dev;
    const struct resource    *resource;
    u32                       num_resources;
    void                     *platform_data;
    u32                       probed;      /* 0 = 未探测，1 = 成功，2 = 失败 */
};

struct platform_driver {
    int  (*probe)(struct platform_device *pdev);
    int  (*remove)(struct platform_device *pdev);
    const char                *name;
    const struct of_device_id *of_match_table;
};

int  platform_driver_register(struct platform_driver *drv);
void platform_driver_unregister(struct platform_driver *drv);

/* 板级登记/注销一个 platform 设备（Linux 同名接口）。登记只入表，不立即
 * 探测：探测统一在 `arkrtos_ldrv_probe_all()` 里做，这样"登记了几个设备、
 * 探测成功几个"是两个可分别对账的读数。 */
int  platform_device_register(struct platform_device *pdev);
void platform_device_unregister(struct platform_device *pdev);

struct platform_device *to_platform_device(struct device *dev);
const struct resource *platform_get_resource(struct platform_device *pdev,
                                             u32 type, u32 num);
int platform_get_irq(struct platform_device *pdev, u32 num);
void __iomem *devm_platform_ioremap_resource(struct platform_device *pdev, u32 index);
void __iomem *devm_ioremap_resource(struct device *dev, const struct resource *res);

/* 驱动文件末尾这一行在 Linux 里代替 module_init/module_exit。Ark 没有可加载
 * 模块，宏展开成一个具名注册函数，由 `arkrtos_ldrv_init()` 的登记表显式调用
 * （见 kernelsrc/src/arkrtos_ldrv.c）。这样"写了 module_platform_driver 就会被
 * 注册"这一条在源码层面仍然成立，只是登记点从链接段变成了一张显式表。 */
#define module_platform_driver(__drv) \
    int arkrtos_ldrv_module_##__drv(void) { return platform_driver_register(&(__drv)); }

#endif /* _LINUX_PLATFORM_DEVICE_H */

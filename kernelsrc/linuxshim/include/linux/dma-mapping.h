/**
* @file linux/dma-mapping.h
* @brief Linux 驱动 shim：DMA 映射（自研；只做 API 表面与派发，地址/缓存维护交板级）
* @details Linux 的 DMA API 承担两项责任：

*            1) 分配「设备能直接访问」的内存（coherent），给回 CPU 指针 + 总线地址；
*            2) 把普通内存临时映射成总线地址，并在 CPU/设备交接所有权时做 cache
*               维护（clean 让设备看到 CPU 的写、invalidate 让 CPU 看到设备的写）。

*          这两项都强依赖体系结构：是否开 cache、是否恒等映射、总线地址怎么换算、
*          行宽多少。Ark 这一层**不做任何假设**：内核核心只提供 API 表面、参数/
*          方向校验、devm 记账与统一派发，真正的分配与 cache 维护由板级注册的
*          `struct arkrtos_ldrv_dma_ops` 完成（`arkrtos_ldrv_dma_set_ops()`，见
*          `arkrtos_ldrv.h`）。换 SoC 只换板级 ops，内核核心一行不改。

*          **为什么不像 Linux 那样默认恒等映射 + 按需 flush**：本层拿不到「这块
*          内存到底可不可缓存」的事实，猜错就是**静默数据损坏**（设备读到脏行、
*          CPU 读到旧值）。航空级系统不能容忍这种失败，所以没注册板级 ops 时：
*            - `dma_alloc_coherent()` 返回 NULL，`*dma_handle = DMA_MAPPING_ERROR`；
*            - `dma_map_single()` 返回 `DMA_MAPPING_ERROR`，`dma_mapping_error()` 为真。
*          两者都是**响亮的失败**，能驱动 `if (!buf) return -ENOMEM;` 按 Linux 写法
*          退出，而不是让它以为内存已经可用于 DMA。

*          边界（明确不做）：scatterlist / `dma_map_sg`、`dma_pool`、dmaengine、
*          IOMMU、`dma_get_required_mask` 一族；`dma_set_mask/_coherent_mask` 只
*          做「接受并记下宽掩码」的语义（本层地址是 uptr 宽），不做真正的掩码协
*          商。`dmam_*` 只支持 `alloc/free` 一对（走设备自己的 DMA 登记表）。
*/
#ifndef _LINUX_DMA_MAPPING_H
#define _LINUX_DMA_MAPPING_H

#include <linux/types.h>
#include <linux/device.h>

struct device;

/* 与 Linux 同名同值：`DMA_NONE` 只用于「非 DMA」占位，不传给映射函数。 */
enum dma_data_direction {
    DMA_NONE         = -1,
    DMA_TO_DEVICE    = 0,
    DMA_FROM_DEVICE  = 1,
    DMA_BIDIRECTIONAL = 2
};

/* 映射失败哨兵：Linux 同为全 1。用 `dma_mapping_error()` 判，不要直接比。 */
#define DMA_MAPPING_ERROR ((dma_addr_t)~(dma_addr_t)0)

/* `dma_set_mask(DMA_BIT_MASK(32))` 这类写法要能编过。 */
#define DMA_BIT_MASK(n)                                                       \
    ((((n) < 1) || ((n) > 64)) ? (u64)0                                       \
     : (((n) == 64) ? (u64)~(u64)0 : (((u64)1 << (n)) - (u64)1)))

/* 一致性内存：板级 ops 提供 `alloc_coherent`，没有就返回 NULL（+handle 置
 * `DMA_MAPPING_ERROR`）。`gfp` 被忽略（本层没有可睡眠分配器语义）。 */
void *dma_alloc_coherent(struct device *dev, arkrtos_uptr_t size,
                         dma_addr_t *dma_handle, u32 gfp);
void  dma_free_coherent(struct device *dev, arkrtos_uptr_t size,
                        void *cpu_addr, dma_addr_t dma_handle);

/* 流式映射：`map_single` 必须由板级提供（要 clean 缓存）；没有就返回
 * `DMA_MAPPING_ERROR`。`size == 0`、`cpu_addr == NULL`、`dir` 非法都算失败。
 * `unmap_single` / `sync_*` 是 void：只有 map 成功过的地址才该调它们，没有 ops
 * 时它们是空操作（正确驱动走不到这里）。 */
dma_addr_t dma_map_single(struct device *dev, void *cpu_addr,
                          arkrtos_uptr_t size, enum dma_data_direction dir);
void  dma_unmap_single(struct device *dev, dma_addr_t dma_addr,
                       arkrtos_uptr_t size, enum dma_data_direction dir);
void  dma_sync_single_for_cpu(struct device *dev, dma_addr_t dma_addr,
                              arkrtos_uptr_t size, enum dma_data_direction dir);
void  dma_sync_single_for_device(struct device *dev, dma_addr_t dma_addr,
                                 arkrtos_uptr_t size, enum dma_data_direction dir);

/* 返回非 0 表示 addr 不是有效映射（只认 `DMA_MAPPING_ERROR`）。 */
int dma_mapping_error(struct device *dev, dma_addr_t dma_addr);

/* devm 版一致性内存：登记进设备自己的 DMA 表（`ARK_LDRV_DEVRES_DMA_MAX` 项），
 * 卸载时按逆序 `dma_free_coherent`。显式 `dmam_free_coherent()` 会摘掉自己的
 * 登记，防二次释放。表满 → 释放刚分配的块并返回 NULL。 */
void *dmam_alloc_coherent(struct device *dev, arkrtos_uptr_t size,
                          dma_addr_t *dma_handle, u32 gfp);
void  dmam_free_coherent(struct device *dev, arkrtos_uptr_t size,
                         void *cpu_addr, dma_addr_t dma_handle);

/* 掩码协商：本层不做真正的地址宽协商，接受 64 位以内的掩码并返回 0；
 * 传 0 或超过 64 位 → `-EINVAL`（写错掩码应当当场暴露）。 */
int dma_set_mask(struct device *dev, u64 mask);
int dma_set_coherent_mask(struct device *dev, u64 mask);

#endif /* _LINUX_DMA_MAPPING_H */

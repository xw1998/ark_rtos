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

*          边界（明确不做）：dmaengine（传输引擎框架）、IOMMU（设备地址转换）；**没有 `struct page`，所以不提供 `sg_page`/`sg_set_page`/
*          `sg_phys`**（要物理地址走 `dma_map_sg` 的交出值，别拿虚拟地址凑）；
*          多段映射不做相邻段合并（Linux 会合并，本层如实返回 nents）；
*          `dma_set_mask/_coherent_mask` 只
*          做「接受并**记下**宽掩码」的语义（本层地址是 uptr 宽，没有 32 位
*          设备的寄存器行为），不做真正的掩码协商；记下的值就是
*          `dma_get_required_mask()` 的读数来源。`dmam_*` 支持
*          `alloc/free` 一对与 `dmam_pool_create/destroy`（都走设备自己的
*          登记表）。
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

/* 掩码协商：本层不做真正的地址宽协商，接受 64 位以内的掩码并**记到设备上**
 * （`dma_mask`/`coherent_dma_mask`），传 0 → `-EINVAL`（写错掩码应当当场
 * 暴露）。`dma_set_mask_and_coherent()` 两个掩码一起设（Linux 3.13+ 的写法，
 * 驱动里很常见）。 */
int dma_set_mask(struct device *dev, u64 mask);
int dma_set_coherent_mask(struct device *dev, u64 mask);
int dma_set_mask_and_coherent(struct device *dev, u64 mask);

/* 设备「够得着」的地址范围（Linux 同口径）：没有设过掩码回 0（= 未知，驱动
 * 不该据此做分频/分段）；否则取设备掩码，且**至少 32 位**（Linux 里这不是
 * 优化而是语义：即便设备只挂了 24 位地址，DMA API 的返回值也按 32 位给，
 * 因为分配器最少按 32 位对齐返回）。 */
u64 dma_get_required_mask(struct device *dev);

/* 单次映射/单段长度上限：本层不了解 IOMMU 与设备窗口，回「没有已知上限」
 * （全 1）。Linux 在没有受限总线时也是这个值。 */
arkrtos_uptr_t dma_max_mapping_size(struct device *dev);
unsigned int   dma_get_max_seg_size(struct device *dev);

/* ============================================================
 * scatterlist：多段（scatter-gather）映射
 *
 * Linux 的 `struct scatterlist` 建在 `struct page` 上（`page_link` 低两位是
 * END/CHAIN 标记），本层没有 `struct page`（物理页由板级 DMA ops 自己管），
 * 所以这里直接持**CPU 虚拟地址 + 段内偏移**，并把 Linux 的 END 标记落成显式
 * 的 `flags` 位。形状不同，语义相同：
 *
 *   - 表必须由 `sg_init_table()` 建立（它把末项打上 `SG_FLAG_LAST`）。
 *     手工填表而不打标记，`sg_next()`/`sg_nents()` 会走飞 —— 本层不做魔数
 *     探测（猜错就是越界读），这是**调用方契约**。
 *   - `sg_set_buf()` 不模拟 Linux 的 `ARCH_KMALLOC_MINALIGN` 对齐（本层没有
 *     cache 行概念，对齐由板级 ops 处理）。
 *   - `dma_map_sg()` 逐段调板级 `map_single`（同一份 ops，不新增接口）；
 *     任一段失败则**把已映射的段全部解映射**并返回 0（Linux 同口径），
 *     不留半张表给设备。`length == 0` 的段不调板级、记 `dma_length = 0`。
 *   - `dma_unmap_sg()` / `dma_sync_sg_for_*()` 只动 `dma_length > 0` 的段，
 *     与本层「没成功映射过的地址不谈解映射」一致。
 * ============================================================ */
struct scatterlist {
    void      *buf;         /* 本段起始的 CPU 虚拟地址（段内偏移另计） */
    u32        offset;      /* 段内偏移，字节 */
    u32        length;      /* 本段有效字节 */
    dma_addr_t dma_address; /* `dma_map_sg()` 交出：设备侧地址 */
    u32        dma_length;  /* `dma_map_sg()` 交出：设备侧长度（0 = 未映射） */
    u32        flags;       /* bit0 = 表尾（对应 Linux 的 SG_END） */
};

#define SG_FLAG_LAST 0x1u

#define sg_is_last(sg)       (((sg)->flags & SG_FLAG_LAST) != 0u)
#define sg_dma_address(sg)   ((sg)->dma_address)
#define sg_dma_len(sg)       ((sg)->dma_length)

/* 表尾标记必须由 `sg_init_table()` 打；nents 为 0 的表非法（不打标记）。 */
void sg_init_table(struct scatterlist *sg, unsigned int nents);
void sg_set_buf(struct scatterlist *sg, const void *buf, unsigned int buflen);
void sg_init_one(struct scatterlist *sg, const void *buf, unsigned int buflen);
struct scatterlist *sg_next(struct scatterlist *sg);
void *sg_virt(struct scatterlist *sg);
unsigned int sg_nents(struct scatterlist *sg);

/* `sg` 为 NULL 或表尾即终止；`nr` 是段数（`dma_map_sg` 的返回值）。 */
#define for_each_sg(sglist, sg, nr, __i)                                      \
    for ((__i) = 0, (sg) = (sglist); ((__i) < (nr)) && ((sg) != (void *)0);    \
         (__i)++, (sg) = sg_next(sg))

/* 返回成功映射的段数（Linux 同口径，失败返回 0 且整表回卷）。 */
int  dma_map_sg(struct device *dev, struct scatterlist *sg, int nents,
                enum dma_data_direction dir);
void dma_unmap_sg(struct device *dev, struct scatterlist *sg, int nents,
                  enum dma_data_direction dir);
void dma_sync_sg_for_cpu(struct device *dev, struct scatterlist *sg, int nents,
                         enum dma_data_direction dir);
void dma_sync_sg_for_device(struct device *dev, struct scatterlist *sg,
                            int nents, enum dma_data_direction dir);

/* ============================================================
 * dma_pool：定长块的池（块仍来自板级 `alloc_coherent`）
 *
 * 与 Linux 语义相同的地方：`create` 只记参数、`alloc` 复用空闲块而不回到
 * 分配器、`boundary` 表示块不得跨越的窗口（0 = 不约束）、`align` 必须是 2 的
 * 幂、`boundary` 必须是 2 的幂且不小于块长。
 *
 * 与 Linux **有意不同**的两点，写在这里免得驱动按 Linux 的直觉读：
 *   1) `dma_pool_create()` 在参数合法时**必然成功**、不预分配：失败只有「池表
 *      用满」或「参数错」两种，驱动不必区分"内存不够"。
 *   2) `dma_pool_destroy()` 返回 int：还有活跃块时回 `-EBUSY` 且一块都不释放
 *      （设备可能还攥着这些地址）。忽略返回值也照样编过，但正确驱动会看。
 * ============================================================ */
struct dma_pool;

struct dma_pool *dma_pool_create(const char *name, struct device *dev,
                                 arkrtos_uptr_t size, arkrtos_uptr_t align,
                                 arkrtos_uptr_t boundary);
void *dma_pool_alloc(struct dma_pool *pool, u32 gfp, dma_addr_t *handle);
void  dma_pool_free(struct dma_pool *pool, void *vaddr, dma_addr_t dma);
int   dma_pool_destroy(struct dma_pool *pool);

/* 池的 devm 版：登记进设备的池表（`ARK_LDRV_DEVRES_POOL_MAX` 项），卸载时
 * `dmam_pool_destroy()`。与 Linux 的差别只在「销毁有活跃块时整池强制退回」：
 * 设备都要没了，块已经无主，留着只会泄漏板级内存（计数见下面的读数）。 */
struct dma_pool *dmam_pool_create(const char *name, struct device *dev,
                                  arkrtos_uptr_t size, arkrtos_uptr_t align,
                                  arkrtos_uptr_t boundary);
void dmam_pool_destroy(struct dma_pool *pool);

/* 读数/断言用（不是 Linux API）：池名、在用块数、已向板级要过的块数、卸载
 * 时被强制退回的活跃块数。 */
const char *arkrtos_ldrv_dma_pool_name(const struct dma_pool *pool);
u32 arkrtos_ldrv_dma_pool_live(const struct dma_pool *pool);
u32 arkrtos_ldrv_dma_pool_total(const struct dma_pool *pool);
u32 arkrtos_ldrv_dma_pool_forced(void);

#endif /* _LINUX_DMA_MAPPING_H */

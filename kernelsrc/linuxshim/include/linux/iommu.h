/**
* @file linux/iommu.h
* @brief Linux 驱动 shim：IOMMU 框架（自研）
* @details 让**按 Linux 写的、要做设备地址转换的驱动**（`iommu_domain_alloc()`
*          + `iommu_map()` / `iommu_unmap()` + `iommu_attach_device()`）能在
*          Ark 上原样编译。分工与 Linux 一致：**域/设备绑定/映射账本/参数与
*          对齐校验/IOVA 窗口边界/缺页上报**在本层；**页表、TLB、权限寄存器**
*          是板级 —— 本层只通过 `struct arkrtos_ldrv_iommu_ops` 派发。
*
*          为什么不在内核核心里给一个「恒等映射」的默认实现：本层拿不到
*          「设备看到的是哪个地址空间」的事实（i.MX6UL 这类 SoC 根本没有
*          IOMMU），猜错就是**静默数据损坏** —— 设备按一个 CPU 不知道的地址
*          访问内存，读到的要么是别人，要么什么都没有。所以没装板级 ops 时
*          `iommu_domain_alloc()` 直接回 NULL、`iommu_map()` 回 `-ENODEV`：
*          响亮地不支持，而不是假装有隔离。
*
*          有意差异（全部是"本层没有这个机制"，不是语义偷懒）：
*            1) `iommu_domain_alloc()` 的签名是 `(int type)`（Linux 是
*               `struct bus_type *bus`）：本层没有总线-IOMMU 绑定表，全局只有
*               一份板级 ops；`type` 只做语义区分与记录；
*            2) 粒度固定 **4 KiB**（Linux 有 `pgsize_bitmap` 按域协商）：申请、
*               映射、撤销的 `iova`/`paddr`/`size` 必须都是 4096 的倍数，否则
*               `-EINVAL`；更细的粒度要在板级 domain ops 里做，本层不假装支持；
*            3) `iommu_unmap()` 只认**整条撤销**：撤销范围必须精确命中一条已映射
*               条目，否则返回 0（未撤销任何字节）并记 `unmap_misses`。为什么
*               不做部分撤销：半撤会要求先拆页表再重拼，撤多了是"少映射"、
*               撤少了是"多映射"，两种都是静默错数据；宁可让调用方把映射切成
*               自己要撤的形状；
*            4) 没有 `iommu_map_sg()` / `iommu_map_pages()` / 批量映射、
*               `iommu_domain_window_enable()`、`iommu_enable_nesting()`；
*            5) 没有 IOMMU 组的默认域（`iommu_group` / `iommu_def_domain_type`）
*               与 DMA-IOMMU 的 `iova_alloc`：地址由调用方自己挑，本层只校验
*               窗口与重叠；
*            6) `iommu_unmap()` 不会因为"还有别的地方在用"而拒绝：上报冲突是
*               调用方的责任（Linux 的分段映射同理）。
*
*          映射语义：`iommu_map()` 成功返回 0，失败返回负 errno（`-EINVAL` 参数/
*          对齐、`-ENODEV` 没 ops、`-EEXIST` 与已有条目重叠、`-ENOSPC` 条目录
*          满、`-EIO` 板级 map 失败）；`iommu_unmap()` 返回**实际撤销的字节数**
*          （精确命中 = size，否则 0）；`iommu_iova_to_phys()` 未映射回 0
*          （Linux 同口径，0 既不是合法物理地址也不是"没映射"的强烈信号 ——
*          所以本层另有 `arkrtos_ldrv_iommu_stats()` 的 `mappings` 账本）。查询
*          以本层账本为准；装了板级 `iova_to_phys` 时顺手交叉核对一次，不一致
*          记 `phys_mismatch`（页表被改坏/漏 flush 的证据）。
*
*          缺页：板级在硬件缺页中断里调 `arkrtos_ldrv_iommu_report_fault()`，
*          本层找到该设备的域并调 `iommu_set_fault_handler()` 装的处理函数。
*          **不自动解绑设备**（Linux 的默认处理是解绑，本层交调用方决定：解绑
*          一次之后所有传输都失败，这个决定不该由框架替驱动做）。
*/
#ifndef _LINUX_IOMMU_H
#define _LINUX_IOMMU_H

#include <linux/types.h>
#include <linux/device.h>
#include <linux/errno.h>

/* 域类型：Linux 同名。本层只用它记录语义（`IDENTITY` 不建立映射，`DMA` 与
 * `UNMANAGED` 都走同一套映射账本 —— 差别在 Linux 里是"谁来分配 IOVA"）。 */
#define IOMMU_DOMAIN_UNMANAGED 0
#define IOMMU_DOMAIN_DMA       1
#define IOMMU_DOMAIN_IDENTITY  2

/* 保护位：只认读/写两个方向位，别的位一律 `-EINVAL`（宁可拒绝也不悄悄忽略：
 * 忽略了 `IOMMU_CACHE` 就是把"不缓存"当"缓存"用，属静默降级）。 */
#define IOMMU_READ     (1u << 0)
#define IOMMU_WRITE    (1u << 1)

/* 每域可撤销的映射条目数 / 可同时挂的设备数（定长表，不动态分配）。 */
#ifndef ARK_LDRV_IOMMU_MAP_MAX
#define ARK_LDRV_IOMMU_MAP_MAX  8
#endif
#ifndef ARK_LDRV_IOMMU_DEV_MAX
#define ARK_LDRV_IOMMU_DEV_MAX  4
#endif

struct device;

/* 一条已生效的映射。字段是**本层账本**（板级不需要看它）。 */
struct iommu_map_entry {
    unsigned long iova;
    unsigned long paddr;
    unsigned long size;
    int           prot;
};

struct iommu_domain {
    unsigned int  type;        /* IOMMU_DOMAIN_* */
    void         *priv;        /* 板级页表根（ops->domain_alloc 给的，本层不看） */
    unsigned int  used;        /* 由 iommu_domain_alloc() 置位 */
    unsigned long window;      /* IOVA 窗口字节数（板级 ops 报的，2 的幂） */
    unsigned int  nent;        /* 已映射条目数 */
    struct iommu_map_entry ent[ARK_LDRV_IOMMU_MAP_MAX];
    int (*fault_handler)(struct iommu_domain *domain, struct device *dev,
                         unsigned long iova, int flags, void *token);
    void         *fault_token;
};

/* 分配/释放域。没装板级 ops、或 ops->domain_alloc 失败时回 NULL；表满也回
 * NULL（Linux 同样不承诺"一定能分配"，驱动必须判）。释放时把该域上所有映射
 * 逐个交给板级 unmap，再释放页表根 —— 不然下次分配到的域会带着旧映射。 */
struct iommu_domain *iommu_domain_alloc(int type);
void iommu_domain_free(struct iommu_domain *domain);

/* 映射/撤销/查询（语义见文件头）。`size == 0` 是参数错误，不是"无操作"。 */
int           iommu_map(struct iommu_domain *domain, unsigned long iova,
                        phys_addr_t paddr, unsigned long size, int prot);
unsigned long iommu_unmap(struct iommu_domain *domain, unsigned long iova,
                          unsigned long size);
phys_addr_t   iommu_iova_to_phys(struct iommu_domain *domain, unsigned long iova);

/* 设备与域的绑定：一个设备同一时刻只能挂在一个域（再挂回 `-EBUSY`，Linux 的
 * 语义是"先 detach 再 attach"）。`iommu_attach_device()` 要求域已分配且板级
 * ops 存在；`iommu_detach_device()` 不匹配时什么也不做（Linux 是 void）。 */
int  iommu_attach_device(struct iommu_domain *domain, struct device *dev);
void iommu_detach_device(struct iommu_domain *domain, struct device *dev);
struct iommu_domain *iommu_get_domain_for_dev(struct device *dev);

/* 装缺页处理函数。返回 0；域为空 `-EINVAL`。 */
int iommu_set_fault_handler(struct iommu_domain *domain,
                            int (*handler)(struct iommu_domain *domain,
                                           struct device *dev,
                                           unsigned long iova, int flags,
                                           void *token),
                            void *token);

#endif /* _LINUX_IOMMU_H */

/**
* @file linux/dmaengine.h
* @brief Linux 驱动 shim：DMA 传输引擎（自研；描述符/提交/完成回调在本层，引擎在板级）
* @details Linux 的 dmaengine 有两层：**框架**（描述符、cookie、提交队列、
*          完成回调、terminate）与**引擎驱动**（真正编程传输控制器）。这一层
*          只做框架，引擎按芯片不同由板级实现（`arkrtos_ldrv_dmaengine_ops`，
*          见 `arkrtos_ldrv.h`）。换 SoC 只换引擎，驱动源码一行不改。

*          形状与 Linux 对齐的部分（驱动按 Linux 写法能直接编）：
*            - `dma_request_chan()` 取通道（返回 `ERR_PTR(-ENODEV)` 表示本板
*              没有该通道；调用方按 `IS_ERR()` 判）；
*            - `dmaengine_slave_config()` 从设备配置（方向/地址/位宽/突发）；
*            - `dmaengine_prep_dma_memcpy()` / `dmaengine_prep_slave_sg()`
*              造描述符，`dmaengine_submit()` 入队拿 cookie，
*              `dma_async_issue_pending()` 才真正启动；
*            - 完成由引擎调 `arkrtos_ldrv_dmaengine_complete()` 回报，本层按
*              `DMA_PREP_INTERRUPT` 决定是否调 `tx->callback`；
*            - `dmaengine_tx_status()` 按 cookie 回 `DMA_COMPLETE` /
*              `DMA_IN_PROGRESS` / `DMA_ERROR`；
*            - `dmaengine_terminate_sync()` 停掉在途传输并丢弃排队描述符。

*          **与 Linux 有意不同的地方**（写在这里，不让驱动按 Linux 的直觉读）：
*            1. **只有一个引擎、名字匹配才给通道**：`dma_request_chan(dev, name)`
*               的 `name` 为空或等于注册名（如 `"dma0"`）时分配第一个空闲通道，
*               否则 `-ENODEV`。本层没有设备树 `dmas`/`dma-names` 解析，不做
*               多引擎路由。
*            2. **通道是独占的**：同一通道不会被发给两个调用方；`release` 前
*               必须先停掉在途工作（`release` 会替调用方 terminate 并计数）。
*            3. **队列是定长的**（每通道 4 个描述符、全表 16 个）：满时
*               `dmaengine_submit()` 回 0（`DMA_TRANS_NONE`），不替调用方等待。
*            4. **`slave_sg` 的段地址不替调用方映射**：段表原样交给引擎，
*               引擎按自己设备的口径取（`sg_dma_address()` 或 `sg_virt()`）。
*               本层不认识任何总线/IOMMU，猜一次错就是静默数据损坏。
*            5. **`terminate_async` 与 `terminate_sync` 同义**：引擎的 `stop`
*               是同步的（本层没有等待队列/完成量），`dmaengine_synchronize()`
*               是空操作。被 terminate 的 cookie 在 `tx_status()` 里回
*               `DMA_ERROR` —— 它们永远不会完成，如实报告。
*            6. **在途残留量只报请求长度**：本层不知道引擎做到哪一步（引擎可以
*               通过 `complete(chan, cookie, residue)` 只在完成那一刻报残留），
*               `tx_status()` 在途时 `residue` 等于请求长度（"还没完成"），完成
*               后等于引擎报的值（正常为 0）。

*          不做的（不是"还没做"，是这一层不做）：`dma_slave_caps`、
*          cyclic 传输（`prep_dma_cyclic`）、`dmaengine_get/put`、
*          `dma_request_channel` 的过滤函数、`dmaengine_unmap` 池、中断合并
*          （`dma_set_residue`）、`dma_get_slave_caps`。
*/
#ifndef _LINUX_DMAENGINE_H
#define _LINUX_DMAENGINE_H

#include <linux/types.h>
#include <linux/errno.h>

struct device;
struct scatterlist;
struct dma_chan;

/* 与 Linux 同宽（int）：0 保留给 `DMA_TRANS_NONE`，从 1 开始发号。 */
typedef int32 dma_cookie_t;

#define DMA_TRANS_NONE ((dma_cookie_t)0)

/* 传输方向：驱动在 `dma_slave_config.direction` 与 `prep_slave_sg()` 里给。 */
enum dma_transfer_direction {
    DMA_MEM_TO_MEM = 0,
    DMA_MEM_TO_DEV = 1,
    DMA_DEV_TO_MEM = 2,
    DMA_DEV_TO_DEV = 3
};

/* 总线位宽，值就是字节数（Linux 同值）；`UNDEFINED` 表示"保持引擎当前设置"。 */
enum dma_slave_buswidth {
    DMA_SLAVE_BUSWIDTH_UNDEFINED = 0,
    DMA_SLAVE_BUSWIDTH_1_BYTE    = 1,
    DMA_SLAVE_BUSWIDTH_2_BYTES   = 2,
    DMA_SLAVE_BUSWIDTH_3_BYTES   = 3,
    DMA_SLAVE_BUSWIDTH_4_BYTES   = 4,
    DMA_SLAVE_BUSWIDTH_8_BYTES   = 8,
    DMA_SLAVE_BUSWIDTH_16_BYTES  = 16,
    DMA_SLAVE_BUSWIDTH_32_BYTES  = 32,
    DMA_SLAVE_BUSWIDTH_64_BYTES  = 64
};

/* 状态值同 Linux（0/1/2/3），`dmaengine_tx_status()` 的返回值。 */
enum dma_status {
    DMA_COMPLETE    = 0,
    DMA_IN_PROGRESS = 1,
    DMA_PAUSED      = 2,
    DMA_ERROR       = 3
};

/* 残留量粒度：本层只按描述符报（引擎在完成时给一个残留值）。 */
enum dma_residue_granularity {
    DMA_RESIDUE_GRANULARITY_DESCRIPTOR = 0,
    DMA_RESIDUE_GRANULARITY_SEGMENT    = 1,
    DMA_RESIDUE_GRANULARITY_BURST      = 2
};

/* `dmaengine_prep_*()` 的 flags：只有 `DMA_PREP_INTERRUPT` 才保证回调； */
/* `DMA_CTRL_ACK` 在本层只被记下（没有描述符复用）。                         */
#define DMA_PREP_INTERRUPT ((unsigned long)(1ul << 0))
#define DMA_CTRL_ACK       ((unsigned long)(1ul << 1))

/* 从设备配置：字段与 Linux 同名同序（驱动常按指定初始化器写，顺序不敏感，
 * 但别名 `slave_id` 与 `dst_maxburst` 这类在老驱动里很常见）。 */
struct dma_slave_config {
    enum dma_transfer_direction direction;
    dma_addr_t src_addr;
    dma_addr_t dst_addr;
    enum dma_slave_buswidth src_addr_width;
    enum dma_slave_buswidth dst_addr_width;
    u32 src_maxburst;
    u32 dst_maxburst;
    u32 slave_id;
};

/* 回调签名与 Linux 相同：`callback(callback_param)`。 */
typedef void (*dma_async_tx_callback)(void *param);

/* 描述符：本层实现里的私有字段排在 `struct dma_async_tx_descriptor` 之后，
 * 驱动只按 Linux 字段读（`cookie`/`callback`/`callback_param`/`flags`）。 */
struct dma_async_tx_descriptor {
    struct dma_chan            *chan;
    dma_cookie_t                cookie;
    dma_async_tx_callback       callback;
    void                       *callback_param;
    unsigned long               flags;
};


/* `dmaengine_tx_status()` 的第三参：`last` = 最近完成，`used` = 最近提交。 */
struct dma_tx_state {
    enum dma_residue_granularity residue_granularity;
    dma_cookie_t                 last;
    dma_cookie_t                 used;
    u32                          residue;
};

/* 取/还通道。没有引擎或名字对不上时返回 `ERR_PTR(-ENODEV)`；
 * `dma_request_slave_channel()` 是同一个东西的老名字。 */
struct dma_chan *dma_request_chan(struct device *dev, const char *name);
struct dma_chan *dma_request_slave_channel(struct device *dev, const char *name);
void dma_release_channel(struct dma_chan *chan);

/* 从设备配置：`cfg` 为空、方向/位宽非法回 `-EINVAL`；引擎没提供 `config`
 * 回调回 `-ENOTSUP`（不假装配置成功）。 */
int dmaengine_slave_config(struct dma_chan *chan,
                           struct dma_slave_config *cfg);

/* 造描述符（不入队）。`sgl` 为空、`sg_len == 0`、`len == 0`、方向非法回 NULL。 */
struct dma_async_tx_descriptor *dmaengine_prep_slave_sg(
    struct dma_chan *chan, struct scatterlist *sgl, unsigned int sg_len,
    enum dma_transfer_direction dir, unsigned long flags);
struct dma_async_tx_descriptor *dmaengine_prep_dma_memcpy(
    struct dma_chan *chan, dma_addr_t dest, dma_addr_t src,
    arkrtos_uptr_t len, unsigned long flags);

/* 入队：成功返回本次 cookie（≥1），队列满/描述符没 prep 回 `DMA_TRANS_NONE`。 */
dma_cookie_t dmaengine_submit(struct dma_async_tx_descriptor *tx);

/* 启动：把该通道排队的描述符按序交给引擎。可重入（完成回调里再提交也能跑完）。 */
void dma_async_issue_pending(struct dma_chan *chan);

/* 查状态：见文件头第 6 条（在途残留 = 请求长度）。 */
enum dma_status dmaengine_tx_status(struct dma_chan *chan, dma_cookie_t cookie,
                                    struct dma_tx_state *state);

/* 停止：同步等引擎停住，丢弃排队描述符，返回 0；引擎没有 `stop` 回调而
 * 还有在途工作时回 `-ENOTSUP`（不丢描述符，让调用方知道它没被停）。 */
int dmaengine_terminate_sync(struct dma_chan *chan);
int dmaengine_terminate_all(struct dma_chan *chan);
int dmaengine_terminate_async(struct dma_chan *chan);
void dmaengine_synchronize(struct dma_chan *chan);

#endif /* _LINUX_DMAENGINE_H */

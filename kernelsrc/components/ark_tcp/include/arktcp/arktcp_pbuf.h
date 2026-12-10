/**
* @file arktcp_pbuf.h
* @brief 报文缓冲（pbuf）。支持链式组合、头部预留空间、两种内存来源：
*        - POOL：固定大小块池，用于收发一帧/一个 TCP 段，O(1) 分配；
*        - RAM ：变长内存堆，用于重组、应用层大块数据。
*
* 约定：
*   - pbuf 不持有任何协议状态，只描述「一段字节」；
*   - 任何 alloc 失败返回 NULL，协议层必须把它变成 ERR_MEM 背压；
*   - free 一个链会释放整条链。
*/
#ifndef ARKTCP_PBUF_H
#define ARKTCP_PBUF_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ARKTCP_PBUF_POOL = 0,  /**< 固定池块 */
    ARKTCP_PBUF_RAM  = 1   /**< 变长堆块 */
} arktcp_pbuf_type_t;

typedef struct arktcp_pbuf {
    struct arktcp_pbuf *next;   /**< 链中下一块 */
    uint8_t *payload;           /**< 本块有效数据起始 */
    uint8_t *base;              /**< 底层块载荷区首地址（头部预留边界） */
    uint16_t len;               /**< 本块有效数据长度 */
    uint16_t tot_len;           /**< 从本块到链尾的总长度 */
    uint16_t size;              /**< 本块 payload 容量 */
    uint8_t  type;              /**< arktcp_pbuf_type_t */
    uint8_t  flags;             /**< 保留 */
} arktcp_pbuf_t;

/** 初始化内存子系统（幂等）。arktcp_init() 会自动调用。 */
arktcp_err_t arktcp_pbuf_init(void);

/** 从池中分配一块（len=0，payload 指向块首）。 */
arktcp_pbuf_t *arktcp_pbuf_alloc_pool(void);

/** 从池中分配一块并预留 headroom 字节头部空间（len=0）。 */
arktcp_pbuf_t *arktcp_pbuf_alloc_pool_hdr(uint16_t headroom);

/** 从 RAM 堆分配 len 字节载荷的 pbuf。 */
arktcp_pbuf_t *arktcp_pbuf_alloc_ram(uint16_t len);

/** 从 RAM 堆分配，载荷区预留 headroom 字节。 */
arktcp_pbuf_t *arktcp_pbuf_alloc_ram_hdr(uint16_t len, uint16_t headroom);

/** 释放整条链。NULL 安全。 */
void arktcp_pbuf_free(arktcp_pbuf_t *p);

/** 链总长度（p 的 tot_len）。 */
uint16_t arktcp_pbuf_totlen(const arktcp_pbuf_t *p);

/** 把 q 链追加到 p 链尾，返回链头。 */
arktcp_pbuf_t *arktcp_pbuf_cat(arktcp_pbuf_t *p, arktcp_pbuf_t *q);

/** 在 p 链尾追加一块新分配的池 pbuf，返回新块；失败返回 NULL。
 *  （不修改 p 时也不会断开原链） */
arktcp_pbuf_t *arktcp_pbuf_chain_alloc(arktcp_pbuf_t *p);

/** 从链中拷出 len 字节到 dst（offset 为链内偏移），返回实际拷贝字节。 */
uint16_t arktcp_pbuf_copy_partial(const arktcp_pbuf_t *p, void *dst,
                                  uint16_t len, uint16_t offset);

/** 向链内 offset 处拷入 len 字节，返回实际写入字节。 */
uint16_t arktcp_pbuf_copy_to(arktcp_pbuf_t *p, uint16_t offset,
                             const void *src, uint16_t len);

/** 调整 payload 指针（与 lwIP 一致的语义）：
 *  increment > 0：payload 前移，相当于剥掉头部（len/tot_len 减少，size 不变）；
 *  increment < 0：payload 后移，相当于预留头部空间（len/tot_len 增加，size 不变，
 *  新增区域内容未初始化）。越界返回 ERR_BUF。 */
arktcp_err_t arktcp_pbuf_header(arktcp_pbuf_t *p, int16_t increment);

/** 从 payload 尾部追加数据，返回实际写入字节（受容量限制）。 */
uint16_t arktcp_pbuf_append(arktcp_pbuf_t *p, const void *src, uint16_t len);

/** 把链裁剪到 new_len 字节（超出部分释放）。new_len > tot_len 时不做扩展。 */
void arktcp_pbuf_realloc(arktcp_pbuf_t *p, uint16_t new_len);

/** 取链内 offset 处连续可读的指针与可用长度（用于零拷贝解析头）。 */
const uint8_t *arktcp_pbuf_get_contiguous(const arktcp_pbuf_t *p,
                                          uint16_t offset, uint16_t *avail);

/** 拷贝一条链（深拷贝，用于重传缓存）。失败返回 NULL。 */
arktcp_pbuf_t *arktcp_pbuf_clone(const arktcp_pbuf_t *p);

/** 统计 */
typedef struct {
    uint32_t pool_used;
    uint32_t pool_peak;
    uint32_t pool_fail;
    uint32_t ram_used;
    uint32_t ram_peak;
    uint32_t ram_fail;
} arktcp_pbuf_stats_t;

void arktcp_pbuf_stats(arktcp_pbuf_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_PBUF_H */

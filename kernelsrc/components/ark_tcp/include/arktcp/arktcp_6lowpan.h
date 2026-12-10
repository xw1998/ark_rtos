/**
* @file arktcp_6lowpan.h
* @brief 6LoWPAN：IPv6 报文在 IEEE 802.15.4 上的封装/解封装。
*
* 覆盖：
*   - RFC 4944 分发（IPv6 / HC1 / BC0 / MESH / FRAG1 / FRAGN）；
*   - RFC 6282 IPHC 头压缩（TF/NH/HLIM/CID/SAC/SAM/M/DAC/DAM）；
*   - RFC 6282 NHC：UDP 压缩（端口 16/8/4 位、校验和省略与恢复）与
*     扩展头压缩（HBH/Routing/Fragment/DestOpts/Mobility）；
*   - RFC 4944 分片与重组（11 位 datagram_size、8 位 tag、多槽并发）。
*
* 约定：本模块只处理 802.15.4 的 MAC 载荷（MAC 头之后、FCS 之前），
* MAC 帧字节流由 arktcp_ieee802154 负责。所有状态和缓冲由调用方静态
* 提供，不使用堆内存。
*/
#ifndef ARKTCP_6LOWPAN_H
#define ARKTCP_6LOWPAN_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 分发值（首字节）。 */
#define ARKTCP_6LOWPAN_DISPATCH_IPV6  0x41u  /**< 未压缩 IPv6 */
#define ARKTCP_6LOWPAN_DISPATCH_HC1   0x42u  /**< RFC 4944 HC1 */
#define ARKTCP_6LOWPAN_DISPATCH_BC0   0x50u  /**< 网状广播（后跟 1 字节序号） */
#define ARKTCP_6LOWPAN_DISPATCH_ESC   0x7Fu  /**< 扩展分发值 */
#define ARKTCP_6LOWPAN_DISPATCH_MESH  0x80u  /**< 10xxxxxx（V/F 位在此字节） */
#define ARKTCP_6LOWPAN_DISPATCH_FRAG1 0xC0u  /**< 11000xxx 首片 */
#define ARKTCP_6LOWPAN_DISPATCH_FRAGN 0xE0u  /**< 11100xxx 后续片 */

/** IPHC 判定掩码与基值（011xxxxx）。 */
#define ARKTCP_6LOWPAN_IPHC_MASK      0xE0u
#define ARKTCP_6LOWPAN_IPHC_BASE      0x60u

/** NHC 类型。 */
#define ARKTCP_6LOWPAN_NHC_EXT        0xE0u  /**< 1110 EID NH */
#define ARKTCP_6LOWPAN_NHC_UDP        0xF0u  /**< 11110C PP */

/** 4/8 位端口压缩基准端口。 */
#define ARKTCP_6LOWPAN_PORT_4BIT      0xF0B0u
#define ARKTCP_6LOWPAN_PORT_8BIT      0xF000u

/** 分片相关：首片头 4 字节，后续片头 5 字节。 */
#define ARKTCP_6LOWPAN_FRAG1_HDR_LEN  4u
#define ARKTCP_6LOWPAN_FRAGN_HDR_LEN  5u
/** IPv6 基本头长度。 */
#define ARKTCP_6LOWPAN_IPV6_HDR_LEN   40u
/** 分片偏移粒度（8 字节）。 */
#define ARKTCP_6LOWPAN_FRAG_UNIT      8u

/** 802.15.4 链路地址（短 2 字节或扩展 8 字节，线上字节序）。 */
typedef struct {
    uint8_t len;            /**< 0 = 无，2 = 短地址，8 = 扩展地址 */
    uint8_t addr[8];
} arktcp_lowpan_lladdr_t;

/** 一帧的链路层收发地址。 */
typedef struct {
    arktcp_lowpan_lladdr_t src;
    arktcp_lowpan_lladdr_t dst;
} arktcp_lowpan_link_t;

/** 上下文（6LoWPAN 压缩前缀），按 CID 0..15 索引。 */
typedef struct {
    uint8_t used;
    uint8_t prefix_len;     /**< 被上下文覆盖的前缀位数（0..128） */
    uint8_t prefix[16];
} arktcp_lowpan_ctx_t;

/** 一个分片重组槽。 */
typedef struct {
    uint8_t used;
    uint8_t src[8];         /**< 源扩展地址（分片标识的一部分） */
    uint8_t src_len;
    uint16_t tag;
    uint16_t size;          /**< datagram_size（6LoWPAN 负载总长） */
    uint16_t received;      /**< 已收到的最高连续字节数 */
    uint32_t ts_ms;
    uint8_t buf[ARKTCP_CFG_6LOWPAN_MAX_LEN];
} arktcp_lowpan_reasm_t;

#define ARKTCP_6LOWPAN_CTX_NUM   ARKTCP_CFG_6LOWPAN_CTX
#define ARKTCP_6LOWPAN_REASM_NUM ARKTCP_CFG_6LOWPAN_REASM

/** 6LoWPAN 实例（静态分配，可多实例）。 */
typedef struct arktcp_lowpan {
    arktcp_lowpan_ctx_t  ctx[ARKTCP_6LOWPAN_CTX_NUM];
    arktcp_lowpan_reasm_t reasm[ARKTCP_6LOWPAN_REASM_NUM];
    uint16_t next_tag;
    uint32_t rx_frames;
    uint32_t rx_completed;
    uint32_t rx_dropped;
    uint32_t rx_reasm_timeout;
    /** 解压输出/压缩中间缓冲（避免在收发路径上占用大块栈空间）。 */
    uint8_t txbuf[ARKTCP_CFG_6LOWPAN_MAX_LEN];
} arktcp_lowpan_t;

/** 输出一片压缩帧的回调；返回非 OK 时终止发送。 */
typedef arktcp_err_t (*arktcp_lowpan_emit_fn)(void *arg, const uint8_t *frame,
                                              uint16_t len);

/** 初始化实例（清空上下文与重组槽）。 */
void arktcp_lowpan_init(arktcp_lowpan_t *lp);

/** 设置上下文（cid 0..15）。prefix_len 会被夹到 0..128 并按字节取整使用。 */
arktcp_err_t arktcp_lowpan_set_context(arktcp_lowpan_t *lp, uint8_t cid,
                                       const uint8_t prefix[16],
                                       uint8_t prefix_len);
/** 清除上下文。 */
arktcp_err_t arktcp_lowpan_clear_context(arktcp_lowpan_t *lp, uint8_t cid);
/** 读取上下文；未使用返回 ERR_NOTFOUND。 */
arktcp_err_t arktcp_lowpan_get_context(const arktcp_lowpan_t *lp, uint8_t cid,
                                       uint8_t prefix[16], uint8_t *prefix_len);

/** 清理超时未完成的重组槽（由 arktcp_tmr 调用）。 */
void arktcp_lowpan_tmr(arktcp_lowpan_t *lp);

/**
* 解压一个完整的 6LoWPAN 负载（无分片，已剥离 MESH/BC0）。
* @return 写入 out 的 IPv6 报文长度，或负错误码。
*/
int arktcp_lowpan_decompress(arktcp_lowpan_t *lp, const uint8_t *in,
                             uint16_t len, uint8_t *out, uint16_t cap,
                             const arktcp_lowpan_link_t *link);

/**
* 输入一片 802.15.4 MAC 载荷：处理 MESH/BC0/分片，重组完成后解压并通过
* emit 交付完整 IPv6 报文。
*/
arktcp_err_t arktcp_lowpan_input(arktcp_lowpan_t *lp, const uint8_t *in,
                                 uint16_t len, const arktcp_lowpan_link_t *link,
                                 arktcp_lowpan_emit_fn emit, void *arg);

/**
* 压缩一个完整 IPv6 报文并输出 1..N 片。
* @param psdu_max 单片 6LoWPAN 负载上限（通常 802.15.4 PSDU_MAX - 省下的 MAC 头 - FCS）
* @param tag      分片 tag；0 表示自动递增。
*/
arktcp_err_t arktcp_lowpan_output(arktcp_lowpan_t *lp, const uint8_t *ipv6,
                                  uint16_t len, const arktcp_lowpan_link_t *link,
                                  uint16_t psdu_max, uint16_t tag,
                                  arktcp_lowpan_emit_fn emit, void *arg);

/** 输入并直接交付给协议栈（解压结果交给 arktcp_ip6_input）。 */
arktcp_err_t arktcp_lowpan_deliver(arktcp_netif_t *netif, arktcp_lowpan_t *lp,
                                   const uint8_t *in, uint16_t len,
                                   const arktcp_lowpan_link_t *link);

/** 取下一个分片 tag（自动递增）。 */
uint16_t arktcp_lowpan_next_tag(arktcp_lowpan_t *lp);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_6LOWPAN_H */

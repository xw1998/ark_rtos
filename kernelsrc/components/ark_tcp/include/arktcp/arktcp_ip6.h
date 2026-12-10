/**
* @file arktcp_ip6.h
* @brief IPv6 基本报头、地址工具与输入/输出入口（RFC 8200）。
*
* 覆盖范围：
*   - 40 字节基本报头解析/构造，跳过 Hop-by-Hop / Routing / Destination
*     Options / AH 扩展头；不做分片重组（收到分片直接丢弃，见 DEBTS）。
*   - 地址嗅探工具、链路本地地址（EUI-64）生成、被请求节点组播映射。
*   - 上下层分发：ICMPv6（58）、UDP（17）、TCP（6）。
*
* 约定：调用 arktcp_ip6_output() 时，p 的 payload 必须指向 IPv6 报头位置
* （即 40 字节报头空间已在 p 内），p->tot_len 为「报头 + 载荷」总长。
*/
#ifndef ARKTCP_IP6_H
#define ARKTCP_IP6_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_IP6_HDR_LEN        40u
#define ARKTCP_IP6_FRAG_HDR_LEN   8u

#define ARKTCP_IP6_NEXT_HOPBY_HOP 0u
#define ARKTCP_IP6_NEXT_TCP       6u
#define ARKTCP_IP6_NEXT_UDP       17u
#define ARKTCP_IP6_NEXT_ROUTING   43u
#define ARKTCP_IP6_NEXT_FRAG      44u
#define ARKTCP_IP6_NEXT_AH        51u
#define ARKTCP_IP6_NEXT_ICMP6     58u
#define ARKTCP_IP6_NEXT_NONE      59u
#define ARKTCP_IP6_NEXT_DESTOPT   60u

#if ARKTCP_CFG_IP6

arktcp_err_t arktcp_ip6_init(void);

/** 输入：p 的 payload 指向 IPv6 报头。 */
arktcp_err_t arktcp_ip6_input(arktcp_netif_t *netif, arktcp_pbuf_t *p);

#if ARKTCP_CFG_IP6_REASS
/** 分片输入：p->payload 指向 IPv6 报头，frag_off 为载荷字节偏移，
 *  unfrag_len 为"不可分片部分"（40 + 之前扩展头）长度，
 *  nh_off 为该部分中存放"下一个首部"值的字节偏移。 */
arktcp_err_t arktcp_ip6_reass_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                    const arktcp_ip6_addr_t *src,
                                    const arktcp_ip6_addr_t *dst,
                                    uint8_t next_hdr, uint32_t id,
                                    uint16_t frag_off, int more,
                                    uint16_t unfrag_len, uint16_t nh_off);

/** 重组超时清理（由 arktcp_tmr 调用） */
void arktcp_ip6_reass_tmr(uint32_t now_ms);

/** 清空重组上下文（初始化/复位时调用） */
void arktcp_ip6_reass_init(void);
#endif

/** 分配一个已预留以太网头 + IPv6 报头空间的 pbuf，tot_len = 40 + payload_len。
 *  载荷写在 p->payload + 40。失败返回 NULL。 */
arktcp_pbuf_t *arktcp_ip6_pbuf_alloc(uint16_t payload_len);

/** 按目的地址选路：返回出口网卡，并把建议源地址写入 *src（可为 NULL）。
 *  目的在链路本地时选链路本地源；否则优先选全局地址。无路由返回 NULL。 */
arktcp_netif_t *arktcp_ip6_route(const arktcp_ip6_addr_t *dst,
                                 const arktcp_ip6_addr_t **src);

/** 输出：p 的 payload 指向 IPv6 报头位置，40 字节报头由函数填写。
 *  src 为 NULL 时自动选择源地址；非 NULL 时原样使用（允许 :: ，供 DAD 使用）。 */
arktcp_err_t arktcp_ip6_output(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip6_addr_t *src,
                               const arktcp_ip6_addr_t *dst,
                               uint8_t nexthdr, uint8_t hoplimit);

/** 同上，另指定流量类别（Traffic Class 8 位，含 DSCP + ECN），0 = 默认。
 *  ECN 用低 2 位：0=非 ECT、1=ECT(1)、2=ECT(0)、3=CE（RFC 3168/RFC 8311）。 */
arktcp_err_t arktcp_ip6_output_tc(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                  const arktcp_ip6_addr_t *src,
                                  const arktcp_ip6_addr_t *dst,
                                  uint8_t nexthdr, uint8_t hoplimit,
                                  uint8_t tclass);

/* ---------------- 地址工具 ---------------- */

void arktcp_ip6_addr_set(arktcp_ip6_addr_t *dst, const uint8_t *raw);
int arktcp_ip6_addr_eq(const arktcp_ip6_addr_t *a,
                       const arktcp_ip6_addr_t *b);
int arktcp_ip6_addr_is_unspecified(const arktcp_ip6_addr_t *a);
int arktcp_ip6_addr_is_loopback(const arktcp_ip6_addr_t *a);
int arktcp_ip6_addr_is_multicast(const arktcp_ip6_addr_t *a);
int arktcp_ip6_addr_is_linklocal(const arktcp_ip6_addr_t *a);

/** 全节点组播地址 ff02::1 */
void arktcp_ip6_addr_all_nodes(arktcp_ip6_addr_t *out);

/** 由单播/组播地址生成被请求节点组播地址 ff02::1:ffXX:XXXX */
void arktcp_ip6_addr_solicited_node(const arktcp_ip6_addr_t *addr,
                                    arktcp_ip6_addr_t *out);

/** 解析 IPv6 文本（支持 "::" 压缩与末尾内嵌 IPv4）；成功返回 ARKTCP_ERR_OK。 */
arktcp_err_t arktcp_ip6_addr_from_str(const char *str,
                                      arktcp_ip6_addr_t *out);

/** 由 MAC 生成链路本地地址 fe80::(EUI-64) */
void arktcp_ip6_addr_from_mac(const uint8_t *mac, arktcp_ip6_addr_t *out);

/** 组播 IPv6 -> 以太网 MAC 33:33:XX:XX:XX:XX（取低 32 位） */
void arktcp_ip6_multicast_mac(const arktcp_ip6_addr_t *addr, uint8_t *mac);

/** 前缀匹配：前 prefix_len 位相同返回 1 */
int arktcp_ip6_prefix_match(const arktcp_ip6_addr_t *a,
                            const arktcp_ip6_addr_t *b, uint8_t prefix_len);

/** 伪首部校验和（供 UDP/ICMPv6 使用），返回 32 位累加和的高位进位折叠项 */
uint32_t arktcp_ip6_pseudo_sum(const arktcp_ip6_addr_t *src,
                               const arktcp_ip6_addr_t *dst,
                               uint32_t len, uint8_t nexthdr);

#else /* !ARKTCP_CFG_IP6 */

static inline arktcp_err_t arktcp_ip6_init(void) { return ARKTCP_ERR_OK; }

static inline arktcp_err_t arktcp_ip6_input(arktcp_netif_t *netif,
                                            arktcp_pbuf_t *p)
{
    ARKTCP_UNUSED(netif);
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_OK;
}

static inline arktcp_err_t arktcp_ip6_output(arktcp_netif_t *netif,
                                             arktcp_pbuf_t *p,
                                             const arktcp_ip6_addr_t *src,
                                             const arktcp_ip6_addr_t *dst,
                                             uint8_t nexthdr,
                                             uint8_t hoplimit)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(nexthdr);
    ARKTCP_UNUSED(hoplimit);
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_ip6_output_tc(arktcp_netif_t *netif,
                                                arktcp_pbuf_t *p,
                                                const arktcp_ip6_addr_t *src,
                                                const arktcp_ip6_addr_t *dst,
                                                uint8_t nexthdr,
                                                uint8_t hoplimit,
                                                uint8_t tclass)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(nexthdr);
    ARKTCP_UNUSED(hoplimit);
    ARKTCP_UNUSED(tclass);
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_AFNOSUPPORT;
}

#endif /* ARKTCP_CFG_IP6 */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_IP6_H */

/**
* @file arktcp_ip4.h
* @brief IPv4 收发、校验、分片与重组、路由。
*
* 所有权约定：所有 arktcp_*_input/arktcp_*_output 函数都「消费」传入的
* pbuf——无论成功失败，返回后调用方不得再访问 p。
*/
#ifndef ARKTCP_IP4_H
#define ARKTCP_IP4_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_IP4_HDR_LEN 20

/** 输入一个 IPv4 报文（payload 从 IP 头开始，已跳过以太网头）。 */
arktcp_err_t arktcp_ip4_input(arktcp_netif_t *netif, arktcp_pbuf_t *p);

/**
* @brief 发送一个 IPv4 报文。
* @param netif 出口网卡，NULL 表示自动路由
* @param p     payload 已指向 IP 头位置（预留了 20 字节），
*              函数填写 IP 头；payload 数据从 p->payload+20 开始。
* @param src   源地址，NULL/0 表示用出口网卡地址
* @param dst   目的地址
* @param proto 上层协议号
* @param ttl   0 表示默认值
* @note 会按出口 MTU 自动分片（UDP 大包）或返回 ERR_BUF（分片失败）。
*/
arktcp_err_t arktcp_ip4_output(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip4_addr_t *src,
                               const arktcp_ip4_addr_t *dst,
                               uint8_t proto, uint8_t ttl);

/** 同上，另指定 IP 头 TOS（DSCP+ECN）字节，0 = 默认。
 *  ECN 用低 2 位：0=非 ECT、1=ECT(1)、2=ECT(0)、3=CE（RFC 3168）。 */
arktcp_err_t arktcp_ip4_output_tos(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                   const arktcp_ip4_addr_t *src,
                                   const arktcp_ip4_addr_t *dst,
                                   uint8_t proto, uint8_t ttl,
                                   uint8_t tos);

/** 以上层数据视角发送：p 的 payload 就是上层数据（无预留头）。
 *  内部会尝试在 pbuf 头部腾出空间；腾不出时拷贝一份。成功后 p 被释放。 */
arktcp_err_t arktcp_ip4_output_data(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                    const arktcp_ip4_addr_t *src,
                                    const arktcp_ip4_addr_t *dst,
                                    uint8_t proto, uint8_t ttl);

/** 路由选择：dst 直连则出口为对应网卡、nexthop=dst；
 *  否则走默认网关。返回 NULL 表示不可达。 */
arktcp_netif_t *arktcp_ip4_route(const arktcp_ip4_addr_t *src,
                                 const arktcp_ip4_addr_t *dst,
                                 arktcp_ip4_addr_t *nexthop);

#if ARKTCP_CFG_PMTU
/** 通往 dst 的路径 MTU（字节）。netif 为 NULL 时自动路由。
 *  未学习到更小 MTU 时等于出口网卡 MTU。 */
uint16_t arktcp_ip4_path_mtu(arktcp_netif_t *netif,
                             const arktcp_ip4_addr_t *dst);

/** 通往 dst 的路径 MSS（路径 MTU - 40）；不可达时返回 0。 */
uint16_t arktcp_ip4_path_mss(const arktcp_ip4_addr_t *dst);
#endif

/** 是否为本地地址（任一 up 网卡或 127.0.0.1） */
int arktcp_ip4_is_local(const arktcp_ip4_addr_t *addr);

/** 处理 ICMP 错误：把差错交给对应传输层（内部使用）。 */
void arktcp_ip4_icmp_error(const arktcp_ip4_addr_t *src,
                           const arktcp_ip4_addr_t *dst,
                           uint8_t proto, uint32_t seq_lo,
                           int err);

/** 分片重组表清理（超时项） */
void arktcp_ip4_reass_tmr(uint32_t now_ms);

/** 分片重组统计 */
typedef struct {
    uint32_t reass_ok;
    uint32_t reass_drop;
    uint32_t frag_sent;
    uint32_t forwarded;    /**< 成功转发的报文数 */
    uint32_t fwd_drop;     /**< 转发失败/被丢弃的报文数 */
} arktcp_ip4_stats_t;

void arktcp_ip4_stats(arktcp_ip4_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_IP4_H */

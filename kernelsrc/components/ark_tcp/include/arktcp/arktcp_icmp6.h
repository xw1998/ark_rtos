/**
* @file arktcp_icmp6.h
* @brief ICMPv6（RFC 4443）：回显请求/应答、差错报文（目的不可达、
*        报文过大、超时、参数问题）的最小处理。
*/
#ifndef ARKTCP_ICMP6_H
#define ARKTCP_ICMP6_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_ICMP6_DEST_UNREACH   1u
#define ARKTCP_ICMP6_PKT_TOO_BIG    2u
#define ARKTCP_ICMP6_TIME_EXCEEDED  3u
#define ARKTCP_ICMP6_PARAM_PROBLEM  4u
#define ARKTCP_ICMP6_ECHO_REQUEST   128u
#define ARKTCP_ICMP6_ECHO_REPLY     129u

#if ARKTCP_CFG_ICMP6

/** 输入：p 的 payload 指向 ICMPv6 报头 */
arktcp_err_t arktcp_icmp6_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                const arktcp_ip6_addr_t *src,
                                const arktcp_ip6_addr_t *dst);

/** 发送 ICMPv6 Echo Request（ping6）。id/seq 原样回显，data 可为 NULL。 */
arktcp_err_t arktcp_icmp6_echo_request(arktcp_netif_t *netif,
                                       const arktcp_ip6_addr_t *dst,
                                       const arktcp_ip6_addr_t *src,
                                       uint16_t id, uint16_t seq,
                                       const void *data, uint16_t len);

/** 发送 ICMPv6 目的不可达（code 4 = 端口不可达） */
arktcp_err_t arktcp_icmp6_dest_unreach(arktcp_netif_t *netif,
                                       const arktcp_ip6_addr_t *src,
                                       const arktcp_ip6_addr_t *dst,
                                       uint8_t code,
                                       const arktcp_pbuf_t *orig);

/** 发送 ICMPv6 超时（type 3；转发时 Hop Limit 减为 0）。orig 为原报文，
 *  只复制前 1232 字节。 */
arktcp_err_t arktcp_icmp6_time_exceeded(arktcp_netif_t *netif,
                                        const arktcp_ip6_addr_t *src,
                                        const arktcp_ip6_addr_t *dst,
                                        uint8_t code,
                                        const arktcp_pbuf_t *orig);

/** 回显应答回调：src 为应答源地址，id/seq 为回显字段（用于区分探测包） */
typedef void (*arktcp_icmp6_echo_reply_fn)(const arktcp_ip6_addr_t *src,
                                           uint16_t id, uint16_t seq);

/** 注册回显应答回调（NULL 取消）。协议栈不持有回调，由调用方生命周期管理。 */
void arktcp_icmp6_set_echo_reply_cb(arktcp_icmp6_echo_reply_fn fn);

#else /* !ARKTCP_CFG_ICMP6 */

static inline arktcp_err_t arktcp_icmp6_input(arktcp_netif_t *netif,
                                              arktcp_pbuf_t *p,
                                              const arktcp_ip6_addr_t *src,
                                              const arktcp_ip6_addr_t *dst)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_OK;
}

static inline arktcp_err_t arktcp_icmp6_echo_request(
    arktcp_netif_t *netif, const arktcp_ip6_addr_t *dst,
    const arktcp_ip6_addr_t *src, uint16_t id, uint16_t seq,
    const void *data, uint16_t len)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(id);
    ARKTCP_UNUSED(seq);
    ARKTCP_UNUSED(data);
    ARKTCP_UNUSED(len);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_icmp6_dest_unreach(
    arktcp_netif_t *netif, const arktcp_ip6_addr_t *src,
    const arktcp_ip6_addr_t *dst, uint8_t code, const arktcp_pbuf_t *orig)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(code);
    ARKTCP_UNUSED(orig);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_icmp6_time_exceeded(
    arktcp_netif_t *netif, const arktcp_ip6_addr_t *src,
    const arktcp_ip6_addr_t *dst, uint8_t code, const arktcp_pbuf_t *orig)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(code);
    ARKTCP_UNUSED(orig);
    return ARKTCP_ERR_AFNOSUPPORT;
}

typedef void (*arktcp_icmp6_echo_reply_fn)(const arktcp_ip6_addr_t *src,
                                           uint16_t id, uint16_t seq);

static inline void arktcp_icmp6_set_echo_reply_cb(arktcp_icmp6_echo_reply_fn fn)
{
    ARKTCP_UNUSED(fn);
}

#endif /* ARKTCP_CFG_ICMP6 */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_ICMP6_H */

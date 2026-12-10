/**
* @file arktcp_udp6.h
* @brief UDP over IPv6（RFC 8200 + RFC 768）：静态 PCB 表、强制校验和。
*
* 与 IPv4 版本相互独立，便于只开 IPv4 的裁剪配置。
*/
#ifndef ARKTCP_UDP6_H
#define ARKTCP_UDP6_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#if ARKTCP_CFG_IP6

typedef struct arktcp_udp6_pcb arktcp_udp6_pcb_t;

typedef void (*arktcp_udp6_recv_fn)(void *arg, arktcp_udp6_pcb_t *pcb,
                                    arktcp_pbuf_t *p,
                                    const arktcp_ip6_addr_t *addr,
                                    uint16_t port);

struct arktcp_udp6_pcb {
    struct arktcp_udp6_pcb *next;
    arktcp_ip6_addr_t local_ip;    /**< 全零表示任意本地地址 */
    uint16_t local_port;           /**< 主机序 */
    uint8_t used;
    uint8_t tos;                   /**< 出站 IPv6 Traffic Class（0 = 默认） */
    arktcp_udp6_recv_fn recv;
    void *recv_arg;
};

arktcp_err_t arktcp_udp6_init(void);

arktcp_udp6_pcb_t *arktcp_udp6_new(void);
void arktcp_udp6_remove(arktcp_udp6_pcb_t *pcb);

/** 遍历活动 PCB：prev=NULL 起，返回下一个，遍历结束返回 NULL。 */
arktcp_udp6_pcb_t *arktcp_udp6_pcb_next(const arktcp_udp6_pcb_t *prev);

/** 绑定本地地址（NULL 或全零表示任意）与端口（0 = 自动分配）。 */
arktcp_err_t arktcp_udp6_bind(arktcp_udp6_pcb_t *pcb,
                              const arktcp_ip6_addr_t *ip, uint16_t port);

void arktcp_udp6_recv(arktcp_udp6_pcb_t *pcb, arktcp_udp6_recv_fn recv,
                      void *arg);

/** 发送：数据被拷入新 pbuf；成功返回 OK。 */
arktcp_err_t arktcp_udp6_sendto(arktcp_udp6_pcb_t *pcb, const void *data,
                                uint16_t len, const arktcp_ip6_addr_t *dst,
                                uint16_t dport,
                                const arktcp_ip6_addr_t *src);

/** 同上，但显式指定 IPv6 跳数（0 = 使用默认值）。 */
arktcp_err_t arktcp_udp6_sendto_hoplimit(arktcp_udp6_pcb_t *pcb,
                                         const void *data, uint16_t len,
                                         const arktcp_ip6_addr_t *dst,
                                         uint16_t dport,
                                         const arktcp_ip6_addr_t *src,
                                         uint8_t hoplimit);

/** 输入：p 的 payload 指向 UDP 报头 */
arktcp_err_t arktcp_udp6_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip6_addr_t *src,
                               const arktcp_ip6_addr_t *dst);

#else /* !ARKTCP_CFG_IP6 */

typedef struct arktcp_udp6_pcb { int unused; } arktcp_udp6_pcb_t;
typedef void (*arktcp_udp6_recv_fn)(void *arg, arktcp_udp6_pcb_t *pcb,
                                    arktcp_pbuf_t *p,
                                    const arktcp_ip6_addr_t *addr,
                                    uint16_t port);

static inline arktcp_err_t arktcp_udp6_init(void) { return ARKTCP_ERR_OK; }
static inline arktcp_udp6_pcb_t *arktcp_udp6_new(void) { return NULL; }
static inline void arktcp_udp6_remove(arktcp_udp6_pcb_t *pcb)
{
    ARKTCP_UNUSED(pcb);
}
static inline arktcp_udp6_pcb_t *arktcp_udp6_pcb_next(
    const arktcp_udp6_pcb_t *prev)
{
    ARKTCP_UNUSED(prev);
    return NULL;
}
static inline arktcp_err_t arktcp_udp6_bind(arktcp_udp6_pcb_t *pcb,
                                            const arktcp_ip6_addr_t *ip,
                                            uint16_t port)
{
    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(ip);
    ARKTCP_UNUSED(port);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline void arktcp_udp6_recv(arktcp_udp6_pcb_t *pcb,
                                    arktcp_udp6_recv_fn recv, void *arg)
{
    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(recv);
    ARKTCP_UNUSED(arg);
}
static inline arktcp_err_t arktcp_udp6_sendto(arktcp_udp6_pcb_t *pcb,
                                              const void *data, uint16_t len,
                                              const arktcp_ip6_addr_t *dst,
                                              uint16_t dport,
                                              const arktcp_ip6_addr_t *src)
{
    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(data);
    ARKTCP_UNUSED(len);
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(dport);
    ARKTCP_UNUSED(src);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_err_t arktcp_udp6_sendto_hoplimit(
    arktcp_udp6_pcb_t *pcb, const void *data, uint16_t len,
    const arktcp_ip6_addr_t *dst, uint16_t dport,
    const arktcp_ip6_addr_t *src, uint8_t hoplimit)
{
    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(data);
    ARKTCP_UNUSED(len);
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(dport);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(hoplimit);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_err_t arktcp_udp6_input(arktcp_netif_t *netif,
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

#endif /* ARKTCP_CFG_IP6 */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_UDP6_H */

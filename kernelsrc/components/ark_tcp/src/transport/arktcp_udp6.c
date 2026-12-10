/**
* @file arktcp_udp6.c
* @brief UDP over IPv6：静态 PCB 表、强制校验和、收发路径。
*/
#include "arktcp_priv.h"
#include "arktcp_ip6.h"
#include "arktcp_udp6.h"
#include "arktcp_icmp6.h"
#include "arktcp_util.h"

#include <string.h>

#if ARKTCP_CFG_IP6

static arktcp_udp6_pcb_t g_udp6[ARKTCP_CFG_UDP6_MAX_PCBS];
static uint16_t g_udp6_next_port = 49152u;

arktcp_err_t arktcp_udp6_init(void)
{
    memset(g_udp6, 0, sizeof(g_udp6));
    return ARKTCP_ERR_OK;
}

arktcp_udp6_pcb_t *arktcp_udp6_new(void)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_UDP6_MAX_PCBS; i++) {
        if (!g_udp6[i].used) {
            memset(&g_udp6[i], 0, sizeof(g_udp6[i]));
            g_udp6[i].used = 1u;
            return &g_udp6[i];
        }
    }
    return NULL;
}

void arktcp_udp6_remove(arktcp_udp6_pcb_t *pcb)
{
    if (pcb == NULL) {
        return;
    }
    memset(pcb, 0, sizeof(*pcb));
}

arktcp_udp6_pcb_t *arktcp_udp6_pcb_next(const arktcp_udp6_pcb_t *prev)
{
    uint16_t i;

    i = 0u;
    if (prev != NULL) {
        for (i = 0u; i < ARKTCP_CFG_UDP6_MAX_PCBS; i++) {
            if (&g_udp6[i] == prev) {
                break;
            }
        }
        if (i >= ARKTCP_CFG_UDP6_MAX_PCBS) {
            return NULL;
        }
        i++;
    }
    for (; i < ARKTCP_CFG_UDP6_MAX_PCBS; i++) {
        if (g_udp6[i].used != 0u) {
            return &g_udp6[i];
        }
    }
    return NULL;
}

static int udp6_port_used(uint16_t port)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_UDP6_MAX_PCBS; i++) {
        if (g_udp6[i].used && g_udp6[i].local_port == port) {
            return 1;
        }
    }
    return 0;
}

arktcp_err_t arktcp_udp6_bind(arktcp_udp6_pcb_t *pcb,
                              const arktcp_ip6_addr_t *ip, uint16_t port)
{
    if (pcb == NULL || !pcb->used) {
        return ARKTCP_ERR_VAL;
    }
    if (ip == NULL || arktcp_ip6_addr_is_unspecified(ip)) {
        memset(&pcb->local_ip, 0, sizeof(pcb->local_ip));
    } else {
        pcb->local_ip = *ip;
    }
    if (port == 0u) {
        uint16_t guard = 0u;
        do {
            port = g_udp6_next_port++;
            if (g_udp6_next_port == 0u) {
                g_udp6_next_port = 49152u;
            }
            if (++guard > (uint16_t)ARKTCP_CFG_UDP6_MAX_PCBS * 2u) {
                return ARKTCP_ERR_USE;
            }
        } while (udp6_port_used(port));
    } else if (udp6_port_used(port) &&
               pcb->local_port != port) {
        /* 允许同一 PCB 重复绑定同一端口 */
        uint8_t i;
        for (i = 0; i < ARKTCP_CFG_UDP6_MAX_PCBS; i++) {
            if (&g_udp6[i] != pcb && g_udp6[i].used &&
                g_udp6[i].local_port == port) {
                return ARKTCP_ERR_USE;
            }
        }
    }
    pcb->local_port = port;
    return ARKTCP_ERR_OK;
}

void arktcp_udp6_recv(arktcp_udp6_pcb_t *pcb, arktcp_udp6_recv_fn recv,
                      void *arg)
{
    if (pcb != NULL) {
        pcb->recv = recv;
        pcb->recv_arg = arg;
    }
}

/* 选择一个出口网卡：优先 on-link，其次有 IPv6 默认路由 */
/* 路由交给公共的 arktcp_ip6_route()，此处仅保留薄封装。 */
static arktcp_netif_t *udp6_route(const arktcp_ip6_addr_t *dst,
                                  const arktcp_ip6_addr_t **src)
{
    return arktcp_ip6_route(dst, src);
}

static arktcp_err_t udp6_sendto_hl(arktcp_udp6_pcb_t *pcb, const void *data,
                                   uint16_t len, const arktcp_ip6_addr_t *dst,
                                   uint16_t dport,
                                   const arktcp_ip6_addr_t *src,
                                   uint8_t hoplimit)
{
    arktcp_pbuf_t *p;
    arktcp_netif_t *netif;
    const arktcp_ip6_addr_t *chosen;
    uint8_t *u;
    uint32_t sum;
    uint16_t csum;
    uint16_t udp_len;

    if (pcb == NULL || !pcb->used || dst == NULL || dport == 0u) {
        return ARKTCP_ERR_VAL;
    }
    netif = udp6_route(dst, &chosen);
    if (netif == NULL) {
        return ARKTCP_ERR_RTE;
    }
    if (src != NULL && !arktcp_ip6_addr_is_unspecified(src)) {
        chosen = src;
    }
    if (pcb->local_port == 0u) {
        arktcp_err_t err = arktcp_udp6_bind(pcb, NULL, 0u);
        if (err != ARKTCP_ERR_OK) {
            return err;
        }
    }
    udp_len = (uint16_t)(8u + len);
    p = arktcp_ip6_pbuf_alloc(udp_len);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    u = p->payload + ARKTCP_IP6_HDR_LEN;
    u[0] = (uint8_t)(pcb->local_port >> 8);
    u[1] = (uint8_t)(pcb->local_port & 0xFFu);
    u[2] = (uint8_t)(dport >> 8);
    u[3] = (uint8_t)(dport & 0xFFu);
    u[4] = (uint8_t)(udp_len >> 8);
    u[5] = (uint8_t)(udp_len & 0xFFu);
    u[6] = 0u;
    u[7] = 0u;
    if (data != NULL && len > 0u) {
        memcpy(&u[8], data, len);
    }
    sum = arktcp_ip6_pseudo_sum(chosen, dst, udp_len, ARKTCP_IP6_NEXT_UDP);
    csum = arktcp_csum(u, udp_len, sum);
    if (csum == 0u) {
        csum = 0xFFFFu;
    }
    u[6] = (uint8_t)(csum >> 8);
    u[7] = (uint8_t)(csum & 0xFFu);
    if (pcb->tos != 0u) {
        return arktcp_ip6_output_tc(netif, p, chosen, dst,
                                    ARKTCP_IP6_NEXT_UDP, hoplimit, pcb->tos);
    }
    return arktcp_ip6_output(netif, p, chosen, dst, ARKTCP_IP6_NEXT_UDP,
                             hoplimit);
}

arktcp_err_t arktcp_udp6_sendto(arktcp_udp6_pcb_t *pcb, const void *data,
                                uint16_t len, const arktcp_ip6_addr_t *dst,
                                uint16_t dport,
                                const arktcp_ip6_addr_t *src)
{
    return udp6_sendto_hl(pcb, data, len, dst, dport, src, 0u);
}

arktcp_err_t arktcp_udp6_sendto_hoplimit(arktcp_udp6_pcb_t *pcb,
                                         const void *data, uint16_t len,
                                         const arktcp_ip6_addr_t *dst,
                                         uint16_t dport,
                                         const arktcp_ip6_addr_t *src,
                                         uint8_t hoplimit)
{
    return udp6_sendto_hl(pcb, data, len, dst, dport, src, hoplimit);
}

arktcp_err_t arktcp_udp6_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip6_addr_t *src,
                               const arktcp_ip6_addr_t *dst)
{
    uint8_t hdr[8];
    uint16_t sport;
    uint16_t dport;
    uint16_t ulen;
    uint32_t sum;
    uint8_t i;

    if (netif == NULL || p == NULL || src == NULL || dst == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < 8u || arktcp_pbuf_copy_partial(p, hdr, 8, 0) != 8u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    sport = (uint16_t)(((uint16_t)hdr[0] << 8) | hdr[1]);
    dport = (uint16_t)(((uint16_t)hdr[2] << 8) | hdr[3]);
    ulen = (uint16_t)(((uint16_t)hdr[4] << 8) | hdr[5]);
    if (ulen < 8u || ulen > p->tot_len) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    arktcp_pbuf_realloc(p, ulen);
    sum = arktcp_ip6_pseudo_sum(src, dst, ulen, ARKTCP_IP6_NEXT_UDP);
    if (arktcp_csum_pbuf(p, sum) != 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }

    for (i = 0; i < ARKTCP_CFG_UDP6_MAX_PCBS; i++) {
        arktcp_udp6_pcb_t *pcb = &g_udp6[i];
        if (!pcb->used || pcb->local_port != dport) {
            continue;
        }
        if (!arktcp_ip6_addr_is_unspecified(&pcb->local_ip) &&
            !arktcp_ip6_addr_eq(&pcb->local_ip, dst)) {
            continue;
        }
        if (pcb->recv == NULL) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_OK;
        }
        if (arktcp_pbuf_header(p, 8) != ARKTCP_ERR_OK) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
        pcb->recv(pcb->recv_arg, pcb, p, src, sport);
        return ARKTCP_ERR_OK;
    }
#if ARKTCP_CFG_ICMP6
    (void)arktcp_icmp6_dest_unreach(netif, dst, src, 4u, p);
#endif
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_OK;
}

#else /* !ARKTCP_CFG_IP6 */

typedef int arktcp_udp6_disabled_t;

#endif

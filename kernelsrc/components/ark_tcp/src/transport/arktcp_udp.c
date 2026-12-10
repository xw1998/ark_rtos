/**
* @file arktcp_udp.c
* @brief UDP 协议实现。
*/
#include "arktcp_priv.h"
#include "arktcp_udp.h"
#include "arktcp_ip4.h"
#include "arktcp_icmp.h"

#include <string.h>

static arktcp_udp_pcb_t g_udp_pcbs[ARKTCP_CFG_UDP_MAX_PCBS];
static uint16_t g_udp_next_port = 49152;
static arktcp_udp_stats_t g_stats;

arktcp_err_t arktcp_udp_init(void)
{
    memset(g_udp_pcbs, 0, sizeof(g_udp_pcbs));
    memset(&g_stats, 0, sizeof(g_stats));
    return ARKTCP_ERR_OK;
}

void arktcp_udp_tmr(uint32_t now_ms)
{
    /* UDP 本身无定时状态；如需扩展端口老化可在此实现。 */
    ARKTCP_UNUSED(now_ms);
}

void arktcp_udp_stats(arktcp_udp_stats_t *out)
{
    if (out != NULL) {
        *out = g_stats;
    }
}

arktcp_udp_pcb_t *arktcp_udp_new(void)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_UDP_MAX_PCBS; i++) {
        if (g_udp_pcbs[i].flags == 0u && g_udp_pcbs[i].local_port == 0u &&
            g_udp_pcbs[i].remote_port == 0u &&
            g_udp_pcbs[i].recv == NULL) {
            memset(&g_udp_pcbs[i], 0, sizeof(g_udp_pcbs[i]));
            g_udp_pcbs[i].flags = 1; /* used */
            return &g_udp_pcbs[i];
        }
    }
    return NULL;
}

void arktcp_udp_remove(arktcp_udp_pcb_t *pcb)
{
    if (pcb == NULL) {
        return;
    }
    memset(pcb, 0, sizeof(*pcb));
}

arktcp_udp_pcb_t *arktcp_udp_pcb_next(const arktcp_udp_pcb_t *prev)
{
    uint16_t i;

    i = 0u;
    if (prev != NULL) {
        for (i = 0u; i < ARKTCP_CFG_UDP_MAX_PCBS; i++) {
            if (&g_udp_pcbs[i] == prev) {
                break;
            }
        }
        if (i >= ARKTCP_CFG_UDP_MAX_PCBS) {
            return NULL;
        }
        i++;
    }
    for (; i < ARKTCP_CFG_UDP_MAX_PCBS; i++) {
        if (g_udp_pcbs[i].flags != 0u) {
            return &g_udp_pcbs[i];
        }
    }
    return NULL;
}

static int udp_port_in_use(uint16_t port)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_UDP_MAX_PCBS; i++) {
        if (g_udp_pcbs[i].flags != 0u && g_udp_pcbs[i].local_port == port) {
            return 1;
        }
    }
    return 0;
}

static uint16_t udp_alloc_port(void)
{
    uint16_t tries;
    for (tries = 0; tries < 16384u; tries++) {
        uint16_t p = g_udp_next_port++;
        if (g_udp_next_port == 0u) {
            g_udp_next_port = 49152u;
        }
        if (p >= 49152u && !udp_port_in_use(p)) {
            return p;
        }
    }
    return 0;
}

arktcp_err_t arktcp_udp_bind(arktcp_udp_pcb_t *pcb,
                             const arktcp_ip4_addr_t *ip, uint16_t port)
{
    if (pcb == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (port == 0u) {
        port = udp_alloc_port();
        if (port == 0u) {
            return ARKTCP_ERR_MEM;
        }
    } else if (udp_port_in_use(port)) {
        /* 同一 pcb 重复 bind 视为幂等 */
        if (pcb->local_port != port) {
            return ARKTCP_ERR_USE;
        }
    }
    pcb->local_port = port;
    if (ip != NULL) {
        pcb->local_ip = *ip;
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_udp_connect(arktcp_udp_pcb_t *pcb,
                                const arktcp_ip4_addr_t *ip, uint16_t port)
{
    if (pcb == NULL || ip == NULL || port == 0u) {
        return ARKTCP_ERR_VAL;
    }
    pcb->remote_ip = *ip;
    pcb->remote_port = port;
    if (pcb->local_port == 0u) {
        return arktcp_udp_bind(pcb, NULL, 0);
    }
    return ARKTCP_ERR_OK;
}

void arktcp_udp_disconnect(arktcp_udp_pcb_t *pcb)
{
    if (pcb != NULL) {
        pcb->remote_ip.addr = 0;
        pcb->remote_port = 0;
    }
}

void arktcp_udp_recv(arktcp_udp_pcb_t *pcb, arktcp_udp_recv_fn recv, void *arg)
{
    if (pcb != NULL) {
        pcb->recv = recv;
        pcb->recv_arg = arg;
    }
}

static arktcp_err_t udp_output(arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                               const arktcp_ip4_addr_t *dst, uint16_t dport)
{
    arktcp_ip4_addr_t src;
    uint16_t udp_len;
    uint16_t csum;
    const arktcp_ip4_addr_t *srcp = NULL;
    arktcp_pbuf_t *q;

    if (pcb == NULL || p == NULL || dst == NULL || dport == 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (pcb->local_port == 0u) {
        if (arktcp_udp_bind(pcb, &pcb->local_ip, 0) != ARKTCP_ERR_OK) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_MEM;
        }
    }
    if (p->tot_len > 65535u - 8u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    udp_len = (uint16_t)(p->tot_len + 8u);

    /* 保证 UDP 头与 IP 头空间 */
    if (p->payload < p->base + 28u) {
        q = arktcp_pbuf_alloc_pool_hdr(20);
        if (q == NULL || p->tot_len > (uint16_t)(q->size - 8u)) {
            arktcp_pbuf_free(q);
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_MEM;
        }
        if (arktcp_pbuf_copy_partial(p, q->payload + 8, p->tot_len, 0) !=
            p->tot_len) {
            arktcp_pbuf_free(q);
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
        q->len = (uint16_t)(8u + p->tot_len);
        q->tot_len = q->len;
        arktcp_pbuf_free(p);
        p = q;
    } else {
        if (arktcp_pbuf_header(p, -8) != ARKTCP_ERR_OK) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
    }

    /* 填 UDP 头（此时 payload 指向 UDP 头） */
    p->payload[0] = (uint8_t)(pcb->local_port >> 8);
    p->payload[1] = (uint8_t)(pcb->local_port & 0xFFu);
    p->payload[2] = (uint8_t)(dport >> 8);
    p->payload[3] = (uint8_t)(dport & 0xFFu);
    p->payload[4] = (uint8_t)(udp_len >> 8);
    p->payload[5] = (uint8_t)(udp_len & 0xFFu);
    p->payload[6] = 0;
    p->payload[7] = 0;

    if (pcb->local_ip.addr != 0u) {
        src = pcb->local_ip;
        srcp = &src;
    } else {
        arktcp_netif_t *n = arktcp_ip4_route(NULL, dst, NULL);
        if (n == NULL) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_RTE;
        }
        src = n->ip;
        srcp = &src;
    }

    csum = arktcp_csum_pbuf(p, arktcp_csum_pseudo(srcp, dst,
                                                  ARKTCP_IP_PROTO_UDP,
                                                  udp_len));
    if (csum == 0u) {
        csum = 0xFFFFu; /* 0 表示未计算，实际校验和 0 需填全 1 */
    }
    p->payload[6] = (uint8_t)(csum >> 8);
    p->payload[7] = (uint8_t)(csum & 0xFFu);

    if (arktcp_pbuf_header(p, -ARKTCP_IP4_HDR_LEN) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    g_stats.sent++;
    if (pcb->tos != 0u) {
        return arktcp_ip4_output_tos(NULL, p, srcp, dst, ARKTCP_IP_PROTO_UDP,
                                     0, pcb->tos);
    }
    return arktcp_ip4_output(NULL, p, srcp, dst, ARKTCP_IP_PROTO_UDP, 0);
}

arktcp_err_t arktcp_udp_sendto(arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                               const arktcp_ip4_addr_t *dst, uint16_t port)
{
    return udp_output(pcb, p, dst, port);
}

arktcp_err_t arktcp_udp_send(arktcp_udp_pcb_t *pcb,
                             const void *data, uint16_t len)
{
    arktcp_pbuf_t *p;

    if (pcb == NULL || pcb->remote_port == 0u) {
        return ARKTCP_ERR_CONN;
    }
    p = arktcp_pbuf_alloc_pool_hdr(28);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    if (len > p->size) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_MEM;
    }
    if (len > 0u && data != NULL) {
        memcpy(p->payload, data, len);
        p->len = len;
        p->tot_len = len;
    }
    return udp_output(pcb, p, &pcb->remote_ip, pcb->remote_port);
}

static arktcp_udp_pcb_t *udp_find(uint16_t lport,
                                  const arktcp_ip4_addr_t *dst,
                                  uint16_t rport,
                                  const arktcp_ip4_addr_t *src)
{
    uint8_t i;
    arktcp_udp_pcb_t *best = NULL;

    for (i = 0; i < ARKTCP_CFG_UDP_MAX_PCBS; i++) {
        arktcp_udp_pcb_t *pcb = &g_udp_pcbs[i];
        if (pcb->flags == 0u || pcb->local_port != lport) {
            continue;
        }
        if (pcb->local_ip.addr != 0u && pcb->local_ip.addr != dst->addr) {
            continue;
        }
        if (pcb->remote_port != 0u) {
            if (pcb->remote_port != rport || pcb->remote_ip.addr != src->addr) {
                continue;
            }
            return pcb;
        }
        if (best == NULL) {
            best = pcb;
        }
    }
    return best;
}

arktcp_err_t arktcp_udp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                              const arktcp_ip4_addr_t *src,
                              const arktcp_ip4_addr_t *dst)
{
    uint16_t udp_len;
    uint16_t lport;
    uint16_t rport;
    uint32_t pseudo;
    uint16_t csum;
    arktcp_udp_pcb_t *pcb;

    ARKTCP_UNUSED(netif);
    if (p == NULL || src == NULL || dst == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < 8u) {
        arktcp_pbuf_free(p);
        g_stats.drop++;
        return ARKTCP_ERR_BUF;
    }
    udp_len = (uint16_t)(((uint16_t)p->payload[4] << 8) | p->payload[5]);
    if (udp_len < 8u || udp_len > p->tot_len) {
        arktcp_pbuf_free(p);
        g_stats.drop++;
        return ARKTCP_ERR_BUF;
    }
    arktcp_pbuf_realloc(p, udp_len);

    lport = (uint16_t)(((uint16_t)p->payload[0] << 8) | p->payload[1]);
    rport = (uint16_t)(((uint16_t)p->payload[2] << 8) | p->payload[3]);
    csum = (uint16_t)(((uint16_t)p->payload[6] << 8) | p->payload[7]);

    if (csum != 0u) {
        pseudo = arktcp_csum_pseudo(src, dst, ARKTCP_IP_PROTO_UDP, udp_len);
        if (arktcp_csum_pbuf(p, pseudo) != 0u) {
            arktcp_pbuf_free(p);
            g_stats.chkerr++;
            g_stats.drop++;
            return ARKTCP_ERR_BUF;
        }
    }

    pcb = udp_find(rport, dst, lport, src);
    if (pcb == NULL) {
        g_stats.no_pcb++;
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
    if (pcb->recv == NULL) {
        arktcp_pbuf_free(p);
        g_stats.drop++;
        return ARKTCP_ERR_OK;
    }
    if (arktcp_pbuf_header(p, 8) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    g_stats.recv++;
    pcb->recv(pcb->recv_arg, pcb, p, src, lport);
    return ARKTCP_ERR_OK;
}

void arktcp_udp_icmp_error(const arktcp_ip4_addr_t *src,
                           const arktcp_ip4_addr_t *dst,
                           uint16_t src_port, uint16_t dst_port, int err)
{
    uint8_t i;
    ARKTCP_UNUSED(src_port);
    ARKTCP_UNUSED(err);
    for (i = 0; i < ARKTCP_CFG_UDP_MAX_PCBS; i++) {
        arktcp_udp_pcb_t *pcb = &g_udp_pcbs[i];
        if (pcb->flags != 0u && pcb->remote_port == dst_port &&
            (pcb->remote_ip.addr == 0u || pcb->remote_ip.addr == src->addr) &&
            (pcb->local_ip.addr == 0u || pcb->local_ip.addr == dst->addr)) {
            /* 通知应用：UDP 无连接，用回调置空并让应用感知 */
            g_stats.drop++;
            return;
        }
    }
}

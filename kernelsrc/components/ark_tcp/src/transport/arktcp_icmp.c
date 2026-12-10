/**
* @file arktcp_icmp.c
* @brief ICMPv4：echo、差错分发。
*/
#include "arktcp_priv.h"
#include "arktcp_icmp.h"
#include "arktcp_ip4.h"
#include "arktcp_udp.h"
#include "arktcp_tcp.h"

#include <string.h>

static arktcp_icmp_echo_reply_fn g_echo_reply_cb;

void arktcp_icmp_set_echo_reply_cb(arktcp_icmp_echo_reply_fn cb)
{
    g_echo_reply_cb = cb;
}

static uint16_t icmp_checksum_pbuf(arktcp_pbuf_t *p)
{
    return arktcp_csum_pbuf(p, 0);
}

arktcp_err_t arktcp_icmp_echo_request(arktcp_netif_t *netif,
                                      const arktcp_ip4_addr_t *dst,
                                      uint16_t id, uint16_t seq,
                                      const void *data, uint16_t len)
{
    arktcp_pbuf_t *p;
    uint16_t csum;
    uint8_t hdr[8];

    if (dst == NULL) {
        return ARKTCP_ERR_VAL;
    }
    p = arktcp_pbuf_alloc_pool_hdr(ARKTCP_IP4_HDR_LEN);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    hdr[0] = ARKTCP_ICMP_TYPE_ECHO_REQUEST;
    hdr[1] = 0;
    hdr[2] = 0; hdr[3] = 0;
    hdr[4] = (uint8_t)(id >> 8); hdr[5] = (uint8_t)(id & 0xFFu);
    hdr[6] = (uint8_t)(seq >> 8); hdr[7] = (uint8_t)(seq & 0xFFu);
    arktcp_pbuf_append(p, hdr, 8);
    if (len > 0u && data != NULL) {
        if (arktcp_pbuf_append(p, data, len) != len) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_MEM;
        }
    }
    csum = icmp_checksum_pbuf(p);
    p->payload[2] = (uint8_t)(csum >> 8);
    p->payload[3] = (uint8_t)(csum & 0xFFu);

    if (arktcp_pbuf_header(p, -ARKTCP_IP4_HDR_LEN) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    return arktcp_ip4_output(netif, p, NULL, dst, ARKTCP_IP_PROTO_ICMP, 0);
}

arktcp_err_t arktcp_icmp_send_error(arktcp_netif_t *netif,
                                    const arktcp_ip4_addr_t *dst,
                                    uint8_t type, uint8_t code,
                                    uint16_t mtu,
                                    const arktcp_pbuf_t *orig)
{
    arktcp_pbuf_t *p;
    uint8_t hdr[8];
    uint8_t tmp[60 + 8];
    uint16_t ihl;
    uint16_t need;
    uint16_t csum;

    if (dst == NULL || orig == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (orig->tot_len < ARKTCP_IP4_HDR_LEN) {
        return ARKTCP_ERR_BUF;
    }
    /* RFC 1122 4.2.3.2：不对 0/广播/组播目标发差错，不对 ICMP 再发差错 */
    if (dst->addr == 0u || dst->addr == ARKTCP_IP4_ADDR_BROADCAST ||
        arktcp_ip4_addr_is_multicast(dst) ||
        orig->payload[9] == ARKTCP_IP_PROTO_ICMP) {
        return ARKTCP_ERR_OK;
    }
    ihl = (uint16_t)((orig->payload[0] & 0x0Fu) * 4u);
    if (ihl < ARKTCP_IP4_HDR_LEN || ihl > 60u) {
        ihl = ARKTCP_IP4_HDR_LEN;
    }
    need = (uint16_t)(ihl + 8u);
    if (orig->tot_len < need) {
        need = orig->tot_len;
    }
    if (arktcp_pbuf_copy_partial(orig, tmp, need, 0) != need) {
        return ARKTCP_ERR_BUF;
    }
    p = arktcp_pbuf_alloc_pool_hdr(ARKTCP_IP4_HDR_LEN);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    hdr[0] = type;
    hdr[1] = code;
    hdr[2] = 0; hdr[3] = 0;
    hdr[4] = 0; hdr[5] = 0;
    hdr[6] = (uint8_t)(mtu >> 8);
    hdr[7] = (uint8_t)(mtu & 0xFFu);
    if (arktcp_pbuf_append(p, hdr, 8u) != 8u ||
        arktcp_pbuf_append(p, tmp, need) != need) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_MEM;
    }
    csum = icmp_checksum_pbuf(p);
    p->payload[2] = (uint8_t)(csum >> 8);
    p->payload[3] = (uint8_t)(csum & 0xFFu);
    if (arktcp_pbuf_header(p, -ARKTCP_IP4_HDR_LEN) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    return arktcp_ip4_output(netif, p, NULL, dst, ARKTCP_IP_PROTO_ICMP, 0);
}

arktcp_err_t arktcp_icmp_time_exceeded(arktcp_netif_t *netif,
                                      const arktcp_ip4_addr_t *dst,
                                      const arktcp_pbuf_t *orig)
{
    return arktcp_icmp_send_error(netif, dst, ARKTCP_ICMP_TYPE_TIME_EXCEED,
                                  0u, 0u, orig);
}

arktcp_err_t arktcp_icmp_frag_needed(arktcp_netif_t *netif,
                                     const arktcp_ip4_addr_t *dst,
                                     uint16_t mtu,
                                     const arktcp_pbuf_t *orig)
{
    return arktcp_icmp_send_error(netif, dst, ARKTCP_ICMP_TYPE_DEST_UNREACH,
                                  4u, mtu, orig);
}

static void icmp_dispatch_error(arktcp_pbuf_t *p, int err)
{
    uint8_t buf[8 + 20 + 8];
    uint16_t ihl;
    uint8_t proto;
    arktcp_ip4_addr_t inner_src;
    arktcp_ip4_addr_t inner_dst;
    uint16_t sport;
    uint16_t dport;
    uint16_t need;

    if (p->tot_len < 8u + 20u + 8u ||
        arktcp_pbuf_copy_partial(p, buf, sizeof(buf), 0) != sizeof(buf)) {
        return;
    }
    if ((buf[8] >> 4) != 4u) {
        return;
    }
    ihl = (uint16_t)((buf[8] & 0x0Fu) * 4u);
    if (ihl < 20u || 8u + ihl + 8u > sizeof(buf)) {
        return;
    }
    need = (uint16_t)(8u + ihl + 8u);
    if (p->tot_len < need ||
        arktcp_pbuf_copy_partial(p, buf, need, 0) != need) {
        return;
    }
    proto = buf[8 + 9];
    inner_src.addr = ((uint32_t)buf[8 + 12] << 24) |
                     ((uint32_t)buf[8 + 13] << 16) |
                     ((uint32_t)buf[8 + 14] << 8) | buf[8 + 15];
    inner_dst.addr = ((uint32_t)buf[8 + 16] << 24) |
                     ((uint32_t)buf[8 + 17] << 16) |
                     ((uint32_t)buf[8 + 18] << 8) | buf[8 + 19];
    sport = (uint16_t)(((uint16_t)buf[8 + ihl] << 8) | buf[8 + ihl + 1]);
    dport = (uint16_t)(((uint16_t)buf[8 + ihl + 2] << 8) | buf[8 + ihl + 3]);

    if (proto == ARKTCP_IP_PROTO_UDP) {
        arktcp_udp_icmp_error(&inner_src, &inner_dst, sport, dport, err);
    } else if (proto == ARKTCP_IP_PROTO_TCP) {
        arktcp_tcp_icmp_error(&inner_src, &inner_dst, sport, dport, err);
    }
}

#if ARKTCP_CFG_PMTU && (ARKTCP_CFG_PMTU_CACHE > 0)
/* ICMP「需要分片」(type 3 code 4)：从 6-7 字节取下一跳 MTU，
 * 用内层 IP 头的目的地址作为缓存键（那是我们对端的地址）。 */
static void icmp_learn_pmtu(arktcp_netif_t *netif, arktcp_pbuf_t *p)
{
    uint8_t b[8u + ARKTCP_IP4_HDR_LEN];
    uint16_t mtu;
    arktcp_ip4_addr_t dst;
    arktcp_netif_t *n = netif;

    if (netif == NULL || p->tot_len < sizeof(b)) {
        return;
    }
    if (arktcp_pbuf_copy_partial(p, b, sizeof(b), 0) != sizeof(b)) {
        return;
    }
    if ((b[8] >> 4) != 4u || (b[8] & 0x0Fu) < 5u) {
        return;
    }
    mtu = (uint16_t)(((uint16_t)b[6] << 8) | b[7]);
    if (mtu == 0u) {
        /* 旧式路由器不回填 MTU：按 RFC 1191 退化到 576 */
        mtu = (uint16_t)ARKTCP_CFG_PMTU_MIN;
    }
    dst.addr = ((uint32_t)b[8 + 16] << 24) |
               ((uint32_t)b[8 + 17] << 16) |
               ((uint32_t)b[8 + 18] << 8) | b[8 + 19];
    {
        arktcp_ip4_addr_t nexthop;
        arktcp_netif_t *r = arktcp_netif_route(&dst, &nexthop);
        if (r != NULL) {
            n = r;
        }
    }
    (void)arktcp_netif_pmtu_set(n, &dst, mtu);
}
#endif

arktcp_err_t arktcp_icmp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip4_addr_t *src,
                               const arktcp_ip4_addr_t *dst)
{
    uint8_t type;
    uint8_t code;
    uint16_t csum;

    if (p == NULL || src == NULL || dst == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < 8u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    if (icmp_checksum_pbuf(p) != 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    type = p->payload[0];
    code = p->payload[1];

    if (type == ARKTCP_ICMP_TYPE_ECHO_REQUEST) {
#if ARKTCP_CFG_ICMP_ECHO_REPLY
        uint16_t id = (uint16_t)(((uint16_t)p->payload[4] << 8) | p->payload[5]);
        uint16_t seq = (uint16_t)(((uint16_t)p->payload[6] << 8) | p->payload[7]);
        p->payload[0] = ARKTCP_ICMP_TYPE_ECHO_REPLY;
        p->payload[1] = 0;
        p->payload[2] = 0;
        p->payload[3] = 0;
        csum = icmp_checksum_pbuf(p);
        p->payload[2] = (uint8_t)(csum >> 8);
        p->payload[3] = (uint8_t)(csum & 0xFFu);
        ARKTCP_UNUSED(id);
        ARKTCP_UNUSED(seq);
        return arktcp_ip4_output_data(netif, p, dst, src,
                                      ARKTCP_IP_PROTO_ICMP, 0);
#else
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
#endif
    }
    if (type == ARKTCP_ICMP_TYPE_ECHO_REPLY) {
        if (g_echo_reply_cb != NULL && p->tot_len >= 8u) {
            uint16_t id = (uint16_t)(((uint16_t)p->payload[4] << 8) | p->payload[5]);
            uint16_t seq = (uint16_t)(((uint16_t)p->payload[6] << 8) | p->payload[7]);
            g_echo_reply_cb(src, id, seq, p->payload + 8,
                            (uint16_t)(p->tot_len - 8u));
        }
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
    if (type == ARKTCP_ICMP_TYPE_DEST_UNREACH && code == 4u) {
#if ARKTCP_CFG_PMTU && (ARKTCP_CFG_PMTU_CACHE > 0)
        icmp_learn_pmtu(netif, p);
#endif
        icmp_dispatch_error(p, ARKTCP_ERR_RTE);
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
    if (type == ARKTCP_ICMP_TYPE_DEST_UNREACH ||
        type == ARKTCP_ICMP_TYPE_TIME_EXCEED ||
        type == ARKTCP_ICMP_TYPE_PARAM_PROB) {
        icmp_dispatch_error(p, type == ARKTCP_ICMP_TYPE_DEST_UNREACH ?
                               ARKTCP_ERR_RTE : ARKTCP_ERR_TIMEOUT);
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_OK;
}

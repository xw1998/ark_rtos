/**
* @file arktcp_eth.c
* @brief 以太网 II 帧收发。
*/
#include "arktcp_priv.h"
#include "arktcp_eth.h"
#if ARKTCP_CFG_IP6
#include "arktcp_ip6.h"
#endif
#include "arktcp_arp.h"
#include "arktcp_ip4.h"

#include <string.h>

typedef struct {
    uint16_t type;
    arktcp_eth_type_handler_t fn;
    void *arg;
} eth_handler_t;

static eth_handler_t g_eth_handlers[ARKTCP_CFG_ETH_HANDLERS];

arktcp_err_t arktcp_eth_init(void)
{
    memset(g_eth_handlers, 0, sizeof(g_eth_handlers));
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_eth_set_handler(uint16_t type,
                                    arktcp_eth_type_handler_t fn, void *arg)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_ETH_HANDLERS; i++) {
        if (g_eth_handlers[i].type == type && g_eth_handlers[i].fn != NULL) {
            if (fn == NULL) {
                memset(&g_eth_handlers[i], 0, sizeof(g_eth_handlers[i]));
            } else {
                g_eth_handlers[i].fn = fn;
                g_eth_handlers[i].arg = arg;
            }
            return ARKTCP_ERR_OK;
        }
    }
    if (fn == NULL) {
        return ARKTCP_ERR_OK;
    }
    for (i = 0; i < ARKTCP_CFG_ETH_HANDLERS; i++) {
        if (g_eth_handlers[i].fn == NULL) {
            g_eth_handlers[i].type = type;
            g_eth_handlers[i].fn = fn;
            g_eth_handlers[i].arg = arg;
            return ARKTCP_ERR_OK;
        }
    }
    return ARKTCP_ERR_MEM;
}

/* 返回 1 表示已交给钩子 */
static int eth_dispatch(uint16_t type, arktcp_netif_t *netif,
                        arktcp_pbuf_t *p)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_ETH_HANDLERS; i++) {
        if (g_eth_handlers[i].fn != NULL && g_eth_handlers[i].type == type) {
            g_eth_handlers[i].fn(netif, p, g_eth_handlers[i].arg);
            return 1;
        }
    }
    return 0;
}

int arktcp_eth_addr_eq(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, ARKTCP_ETH_ADDR_LEN) == 0 ? 1 : 0;
}

int arktcp_eth_addr_is_broadcast(const uint8_t *a)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_ETH_ADDR_LEN; i++) {
        if (a[i] != 0xFFu) {
            return 0;
        }
    }
    return 1;
}

int arktcp_eth_addr_is_group(const uint8_t *a)
{
    return (a[0] & 0x01u) ? 1 : 0;
}

/** 目的 MAC 是否应该上送协议栈 */
static int arktcp_eth_accept_dst(const arktcp_netif_t *netif,
                                 const uint8_t *dst)
{
    if (arktcp_eth_addr_eq(dst, netif->hwaddr) ||
        arktcp_eth_addr_is_broadcast(dst)) {
        return 1;
    }
#if ARKTCP_CFG_ETH_PROMISC
    if (netif->promisc != 0u) {
        return 1;
    }
#endif
    if (!arktcp_eth_addr_is_group(dst)) {
        /* 单播发往别的 MAC：不是本机的帧 */
        return 0;
    }
#if ARKTCP_CFG_ETH_MCAST_MAC
    if (netif->mcast_filter != 0u) {
        /* IPv6 组播 MAC（33:33:xx）软件层一律放行，交由硬件过滤 */
        if (dst[0] == 0x33u && dst[1] == 0x33u) {
            return 1;
        }
        return arktcp_netif_mcast_mac_has(netif, dst);
    }
#endif
    return 1;
}

arktcp_err_t arktcp_eth_input(arktcp_netif_t *netif, arktcp_pbuf_t *p)
{
    const uint8_t *hdr;
    uint16_t type;
    uint16_t hdr_len = ARKTCP_ETH_HDR_LEN;

    if (netif == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    hdr = arktcp_pbuf_get_contiguous(p, 0, NULL);
    if (hdr == NULL || p->len < ARKTCP_ETH_HDR_LEN) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    /* 目的 MAC 过滤：本机 / 广播 / 组播；混杂模式一律放行。
     * 组播启用过滤表时，IPv4 组播 MAC 需在表内，IPv6 的 33:33 前缀
     * 交给硬件过滤细化（软件不丢）。 */
    if (!arktcp_eth_accept_dst(netif, hdr)) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
    type = (uint16_t)(((uint16_t)hdr[12] << 8) | hdr[13]);

    if (type == ARKTCP_ETH_TYPE_VLAN) {
        const uint8_t *v;
        uint16_t vid;
        if (p->len < ARKTCP_ETH_HDR_LEN + 4u) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
        v = arktcp_pbuf_get_contiguous(p, ARKTCP_ETH_HDR_LEN, NULL);
        if (v == NULL) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
        vid = (uint16_t)((((uint16_t)v[0] & 0x0Fu) << 8) | v[1]);
#if ARKTCP_CFG_ETH_VLAN
        if (netif->vlan_id != 0u && vid != netif->vlan_id) {
            /* 不是本网卡配置的 VLAN：丢弃（VLAN 隔离） */
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_OK;
        }
#else
        ARKTCP_UNUSED(vid);
#endif
        type = (uint16_t)(((uint16_t)v[2] << 8) | v[3]);
        hdr_len = (uint16_t)(ARKTCP_ETH_HDR_LEN + 4u);
    }
#if ARKTCP_CFG_ETH_VLAN
    else if (netif->vlan_id != 0u) {
        /* 网卡配了 VLAN：未打标签的帧不属于该 VLAN，丢弃 */
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
#endif

    if (p->tot_len < hdr_len) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    if (arktcp_pbuf_header(p, (int16_t)hdr_len) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }

    switch (type) {
    case ARKTCP_ETH_TYPE_IP:
        return arktcp_ip4_input(netif, p);
    case ARKTCP_ETH_TYPE_ARP:
        return arktcp_arp_input(netif, p);
#if ARKTCP_CFG_IP6
    case ARKTCP_ETH_TYPE_IPV6:
        return arktcp_ip6_input(netif, p);
#endif
    default:
        if (eth_dispatch(type, netif, p)) {
            return ARKTCP_ERR_OK;
        }
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
}

arktcp_err_t arktcp_eth_output(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const uint8_t *dst_mac, uint16_t type)
{
    uint8_t *hdr;

    if (netif == NULL || p == NULL || dst_mac == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    /* 调用方可能已经预留 14 字节以太网头空间（如 ARP），也可能直接从
     * 网络层头开始（如 UDP/TCP 构建的 pbuf）。没有预留时在此复制一份，
     * 保证以太网头永远写在上层头之前而不是覆盖它。 */
    {
#if ARKTCP_CFG_ETH_VLAN
        uint16_t vlan = netif->vlan_id;
        uint8_t prio = (uint8_t)(netif->vlan_prio & 0x07u);
#else
        uint16_t vlan = 0u;
        uint8_t prio = 0u;
#endif
        uint16_t need = (uint16_t)(ARKTCP_ETH_HDR_LEN +
                                   (vlan != 0u ? 4u : 0u));

        if (p->payload < p->base + need) {
            arktcp_pbuf_t *q = arktcp_pbuf_alloc_pool_hdr(need);
            if (q == NULL || q->size < p->tot_len) {
                arktcp_pbuf_free(q);
                arktcp_pbuf_free(p);
                return ARKTCP_ERR_MEM;
            }
            if (p->tot_len > 0u &&
                arktcp_pbuf_copy_partial(p, q->payload, p->tot_len, 0) !=
                    p->tot_len) {
                arktcp_pbuf_free(q);
                arktcp_pbuf_free(p);
                return ARKTCP_ERR_BUF;
            }
            q->len = p->tot_len;
            q->tot_len = p->tot_len;
            arktcp_pbuf_free(p);
            p = q;
            if (arktcp_pbuf_header(p, -(int16_t)need) != ARKTCP_ERR_OK) {
                arktcp_pbuf_free(p);
                return ARKTCP_ERR_BUF;
            }
        } else {
            if (arktcp_pbuf_header(p, -(int16_t)need) != ARKTCP_ERR_OK) {
                arktcp_pbuf_free(p);
                return ARKTCP_ERR_BUF;
            }
        }
        hdr = p->payload;
        memcpy(hdr, dst_mac, ARKTCP_ETH_ADDR_LEN);
        memcpy(hdr + 6, netif->hwaddr, ARKTCP_ETH_ADDR_LEN);
        if (vlan != 0u) {
            /* 802.1Q：TPID 0x8100 + TCI(prio|DEI=0|VID) + 内层类型 */
            hdr[12] = (uint8_t)(ARKTCP_ETH_TYPE_VLAN >> 8);
            hdr[13] = (uint8_t)(ARKTCP_ETH_TYPE_VLAN & 0xFFu);
            hdr[14] = (uint8_t)((prio << 5) | (uint8_t)((vlan >> 8) & 0x0Fu));
            hdr[15] = (uint8_t)(vlan & 0xFFu);
            hdr[16] = (uint8_t)(type >> 8);
            hdr[17] = (uint8_t)(type & 0xFFu);
        } else {
            hdr[12] = (uint8_t)(type >> 8);
            hdr[13] = (uint8_t)(type & 0xFFu);
        }
    }
    return arktcp_netif_link_output(netif, p);
}

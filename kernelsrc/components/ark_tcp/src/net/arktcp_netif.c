/**
* @file arktcp_netif.c
* @brief 网络接口管理与路由。
*/
#include "arktcp_priv.h"
#include "arktcp_netif.h"
#include "arktcp_eth.h"
#include "arktcp_filter.h"
#include "arktcp_route.h"
#include "arktcp_arp.h"
#include "arktcp_ip4.h"
#if ARKTCP_CFG_IP6
#include "arktcp_ip6.h"
#include "arktcp_ndp.h"
#endif

#include <string.h>

static arktcp_netif_t *g_netif_list = NULL;
static uint8_t g_netif_count = 0;
static uint8_t g_netif_next_num = 0;

#if ARKTCP_CFG_NETIF_EVENTS
void arktcp_netif_emit(arktcp_netif_t *netif, uint32_t ev)
{
    if (netif != NULL && netif->event_cb != NULL) {
        netif->event_cb(netif, ev, netif->event_arg);
    }
}
#else
void arktcp_netif_emit(arktcp_netif_t *netif, uint32_t ev)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(ev);
}
#endif

static void netif_default_name(arktcp_netif_t *netif, uint8_t num)
{
    char *d = netif->name;
    uint8_t cap = (uint8_t)ARKTCP_CFG_NETIF_NAME_MAX;
    uint8_t n = 0u;
    char digits[3];
    uint8_t nd = 0u;
    uint8_t v = num;

    if (cap == 0u) {
        return;
    }
    d[n++] = 'e';
    if (n + 1u < cap) { d[n++] = 't'; }
    if (n + 1u < cap) { d[n++] = 'h'; }
    do {
        digits[nd++] = (char)('0' + (v % 10u));
        v = (uint8_t)(v / 10u);
    } while (v != 0u && nd < (uint8_t)sizeof(digits));
    while (nd > 0u && n + 1u < cap) {
        d[n++] = digits[--nd];
    }
    d[n] = '\0';
}

arktcp_netif_t *arktcp_netif_list(void)
{
    return g_netif_list;
}

uint8_t arktcp_netif_count(void)
{
    return g_netif_count;
}

arktcp_netif_t *arktcp_netif_add(arktcp_netif_t *netif,
                                 const uint8_t *mac, uint8_t mac_len,
                                 arktcp_netif_linkoutput_fn linkoutput,
                                 void *state)
{
    arktcp_netif_t *tail;

    if (netif == NULL || linkoutput == NULL || mac == NULL ||
        mac_len > ARKTCP_HWADDR_MAX_LEN) {
        return NULL;
    }
    memset(netif, 0, sizeof(*netif));
    memcpy(netif->hwaddr, mac, mac_len);
    netif->hwaddr_len = mac_len;
    netif->mtu = ARKTCP_CFG_ETH_MTU;
    netif->linkoutput = linkoutput;
    netif->state = state;
    netif->flags = ARKTCP_NETIF_FLAG_ETHARP;
    netif->num = g_netif_next_num++;
    netif_default_name(netif, netif->num);

    if (g_netif_list == NULL) {
        g_netif_list = netif;
    } else {
        tail = g_netif_list;
        while (tail->next != NULL) {
            tail = tail->next;
        }
        tail->next = netif;
    }
    g_netif_count++;
    return netif;
}

void arktcp_netif_remove(arktcp_netif_t *netif)
{
    arktcp_netif_t **pp;
    if (netif == NULL) {
        return;
    }
    for (pp = &g_netif_list; *pp != NULL; pp = &(*pp)->next) {
        if (*pp == netif) {
            *pp = netif->next;
            arktcp_arp_netif_flush(netif);
            netif->next = NULL;
            netif->flags = 0;
            if (g_netif_count > 0u) {
                g_netif_count--;
            }
            return;
        }
    }
}

void arktcp_netif_set_addr(arktcp_netif_t *netif,
                           const arktcp_ip4_addr_t *ip,
                           const arktcp_ip4_addr_t *netmask,
                           const arktcp_ip4_addr_t *gw)
{
    if (netif == NULL) {
        return;
    }
    {
        uint8_t changed = 0u;
        if (ip != NULL && netif->ip.addr != ip->addr) { changed = 1u; }
        if (netmask != NULL && netif->netmask.addr != netmask->addr) { changed = 1u; }
        if (gw != NULL && netif->gw.addr != gw->addr) { changed = 1u; }
        if (ip != NULL) {
            netif->ip = *ip;
        }
        if (netmask != NULL) {
            netif->netmask = *netmask;
        }
        if (gw != NULL) {
            netif->gw = *gw;
        }
        if (changed) {
            arktcp_netif_emit(netif, ARKTCP_NETIF_EV_ADDR);
        }
    }
}

arktcp_err_t arktcp_netif_set_up(arktcp_netif_t *netif)
{
    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (netif->linkoutput == NULL) {
        return ARKTCP_ERR_VAL;
    }
    netif->flags |= ARKTCP_NETIF_FLAG_UP;
    if (netif->link_up != NULL && netif->link_up(netif)) {
        netif->flags |= ARKTCP_NETIF_FLAG_LINK_UP;
    }
#if ARKTCP_CFG_IP6
    if (netif->ip6_mtu == 0u) {
        netif->ip6_mtu = (netif->mtu >= ARKTCP_CFG_IP6_MTU_MIN)
                             ? netif->mtu : ARKTCP_CFG_IP6_MTU_MIN;
    }
    if (netif->hwaddr_len == 6u && arktcp_netif_ip6_get(netif) == NULL) {
        (void)arktcp_netif_ip6_add(netif, NULL, 64u);   /* 自动链路本地 */
    }
#endif
    arktcp_netif_emit(netif, ARKTCP_NETIF_EV_UP);
    return ARKTCP_ERR_OK;
}

void arktcp_netif_set_down(arktcp_netif_t *netif)
{
    if (netif == NULL) {
        return;
    }
    netif->flags &= (uint8_t)~(ARKTCP_NETIF_FLAG_UP | ARKTCP_NETIF_FLAG_LINK_UP);
    arktcp_arp_netif_flush(netif);
#if ARKTCP_CFG_IP6
    arktcp_ndp_flush(netif);
#endif
    arktcp_netif_emit(netif, ARKTCP_NETIF_EV_DOWN);
}

void arktcp_netif_set_link_up(arktcp_netif_t *netif, int up)
{
    if (netif == NULL) {
        return;
    }
    if (up) {
        uint8_t was = (uint8_t)((netif->flags & ARKTCP_NETIF_FLAG_LINK_UP) != 0u);
        if (!was) {
            ARKTCP_LOGI("netif%u: link up", (unsigned)netif->num);
        }
        netif->flags |= ARKTCP_NETIF_FLAG_LINK_UP;
#if ARKTCP_CFG_IP6
        if ((netif->flags & ARKTCP_NETIF_FLAG_UP) != 0u) {
            arktcp_ndp_send_rs(netif);
        }
#endif
        if (!was) {
            arktcp_netif_emit(netif, ARKTCP_NETIF_EV_LINK_UP);
        }
    } else {
        uint8_t was = (uint8_t)((netif->flags & ARKTCP_NETIF_FLAG_LINK_UP) != 0u);
        if (was) {
            ARKTCP_LOGW("netif%u: link down", (unsigned)netif->num);
        }
        netif->flags &= (uint8_t)~ARKTCP_NETIF_FLAG_LINK_UP;
        if (was) {
            arktcp_netif_emit(netif, ARKTCP_NETIF_EV_LINK_DOWN);
        }
    }
}

arktcp_err_t arktcp_netif_input(arktcp_netif_t *netif, arktcp_pbuf_t *p)
{
    arktcp_err_t err;

    if (netif == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if ((netif->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
        netif->stats.rx_drop++;
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_IF;
    }
    netif->stats.rx_packets++;
    netif->stats.rx_bytes += p->tot_len;

#if ARKTCP_CFG_PACKET_SOCKET
    arktcp_packet_input(netif, p);
#endif
#if ARKTCP_CFG_ETH_PROMISC
    /* 抓包：在目的 MAC 过滤与协议分发之前，看到的是完整帧 */
    if (netif->capture != NULL) {
        netif->capture(netif, p, netif->capture_arg);
    }
#endif
    /* 过滤钩子：入站在协议分发前，看到的是完整帧（含以太网头） */
    if (!arktcp_filter_run(netif, p, ARKTCP_FILTER_IN)) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
    err = arktcp_eth_input(netif, p);
    if (err != ARKTCP_ERR_OK) {
        netif->stats.rx_errors++;
    }
    return err;
}

arktcp_err_t arktcp_netif_link_output(arktcp_netif_t *netif, arktcp_pbuf_t *p)
{
    arktcp_err_t err;

    if (netif == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if ((netif->flags & ARKTCP_NETIF_FLAG_UP) == 0u ||
        netif->linkoutput == NULL) {
        netif->stats.tx_drop++;
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_IF;
    }
    /* 过滤钩子：出站在入队/驱动之前 */
    if (!arktcp_filter_run(netif, p, ARKTCP_FILTER_OUT)) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
#if ARKTCP_CFG_TX_QUEUE_LEN > 0
    /* 队列非空时必须保序：直接追加，不再尝试发送 */
    if (netif->txq_len > 0u) {
        if (netif->txq_len < ARKTCP_CFG_TX_QUEUE_LEN) {
            netif->txq[netif->txq_len++] = p;
            return ARKTCP_ERR_OK;
        }
        netif->stats.tx_drop++;
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_MEM;
    }
#endif
    err = netif->linkoutput(netif, p);
    if (err == ARKTCP_ERR_OK) {
        netif->stats.tx_packets++;
        netif->stats.tx_bytes += p->tot_len;
        /* 驱动约定：成功后 p 已被驱动消费或由驱动释放 */
    }
#if ARKTCP_CFG_TX_QUEUE_LEN > 0
    else if (err == ARKTCP_ERR_MEM || err == ARKTCP_ERR_WOULDBLOCK ||
             err == ARKTCP_ERR_IF) {
        /* 驱动未消费 p（忙/暂时失败）：暂存到队列，等 arktcp_poll 重试。
         * 约定：返回这些错误码时驱动不得释放 p。 */
        netif->txq[netif->txq_len++] = p;
        netif->tx_busy++;
        return ARKTCP_ERR_OK;
    }
#endif
    else {
        netif->stats.tx_drop++;
        arktcp_pbuf_free(p);
    }
    return err;
}

arktcp_err_t arktcp_netif_tx_poll(arktcp_netif_t *netif)
{
#if ARKTCP_CFG_TX_QUEUE_LEN > 0
    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    while (netif->txq_len > 0u) {
        arktcp_pbuf_t *p;
        arktcp_err_t err;
        uint8_t i;

        p = (arktcp_pbuf_t *)netif->txq[0];
        if (netif->linkoutput == NULL) {
            break;
        }
        err = netif->linkoutput(netif, p);
        if (err != ARKTCP_ERR_OK) {
            if (err == ARKTCP_ERR_MEM || err == ARKTCP_ERR_WOULDBLOCK ||
                err == ARKTCP_ERR_IF) {
                netif->tx_busy++;
            } else {
                /* 硬错误：丢弃该帧并继续尝试后面的帧 */
                netif->stats.tx_drop++;
                arktcp_pbuf_free(p);
                for (i = 0; i + 1u < netif->txq_len; i++) {
                    netif->txq[i] = netif->txq[i + 1u];
                }
                netif->txq_len--;
                continue;
            }
            return err;
        }
        netif->stats.tx_packets++;
        netif->stats.tx_bytes += p->tot_len;
        for (i = 0; i + 1u < netif->txq_len; i++) {
            netif->txq[i] = netif->txq[i + 1u];
        }
        netif->txq_len--;
    }
    return ARKTCP_ERR_OK;
#else
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_OK;
#endif
}

arktcp_err_t arktcp_netif_output_ip(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                    const arktcp_ip4_addr_t *nexthop)
{
    if (netif == NULL || p == NULL || nexthop == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    return arktcp_arp_output(netif, nexthop, p);
}

arktcp_netif_t *arktcp_netif_find_by_ip(const arktcp_ip4_addr_t *addr)
{
    arktcp_netif_t *n;
    for (n = g_netif_list; n != NULL; n = n->next) {
        if ((n->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
            continue;
        }
        if (addr == NULL || n->ip.addr == addr->addr) {
            return n;
        }
    }
    return NULL;
}

arktcp_netif_t *arktcp_netif_route(const arktcp_ip4_addr_t *dst,
                                   arktcp_ip4_addr_t *nexthop)
{
    arktcp_netif_t *n;
    arktcp_netif_t *fallback = NULL;

    if (dst == NULL) {
        return NULL;
    }
    if (dst->addr == ARKTCP_IP4_ADDR_BROADCAST) {
        /* 有限广播：任一 up 的网卡（优先非回环），下一跳即广播地址 */
        for (n = g_netif_list; n != NULL; n = n->next) {
            if ((n->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
                continue;
            }
            if (fallback == NULL) {
                fallback = n;
            }
            if ((n->flags & ARKTCP_NETIF_FLAG_LOOPBACK) != 0u) {
                continue;
            }
            if (nexthop != NULL) {
                *nexthop = *dst;
            }
            return n;
        }
        if (fallback != NULL) {
            if (nexthop != NULL) {
                *nexthop = *dst;
            }
            return fallback;
        }
        return NULL;
    }
    if (arktcp_ip4_addr_is_multicast(dst)) {
        /* 组播：返回第一个 up 且非回环的网卡，下一跳即组播地址本身。
         * 回环网卡不参与组播，否则 mDNS/IGMP 等组播会被发到本机而不出网。 */
        for (n = g_netif_list; n != NULL; n = n->next) {
            if ((n->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
                continue;
            }
            if (fallback == NULL) {
                fallback = n;
            }
            if ((n->flags & ARKTCP_NETIF_FLAG_LOOPBACK) != 0u) {
                continue;
            }
            if (nexthop != NULL) {
                *nexthop = *dst;
            }
            return n;
        }
        if (fallback != NULL) {
            if (nexthop != NULL) {
                *nexthop = *dst;
            }
            return fallback;
        }
        return NULL;
    }
#if ARKTCP_CFG_ROUTE
    {
        arktcp_ip4_addr_t hop;
        arktcp_netif_t *rn = arktcp_route4_lookup(dst, &hop);

        if (rn != NULL) {
            if (nexthop != NULL) {
                *nexthop = hop;
            }
            return rn;
        }
    }
#endif
    for (n = g_netif_list; n != NULL; n = n->next) {
        if ((n->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
            continue;
        }
        if (arktcp_ip4_addr_on_link(dst, &n->ip, &n->netmask)) {
            if (nexthop != NULL) {
                *nexthop = *dst;
            }
            return n;
        }
        if (fallback == NULL && n->gw.addr != 0u) {
            fallback = n;
        }
    }
    if (fallback != NULL) {
        if (nexthop != NULL) {
            *nexthop = fallback->gw;
        }
        return fallback;
    }
    return NULL;
}

/* ---------------------------------------------------------------- */
/* 路径 MTU 缓存（RFC 1191）                                          */
/* ---------------------------------------------------------------- */
#if ARKTCP_CFG_PMTU

static uint16_t pmtu_clamp(const arktcp_netif_t *netif, uint16_t mtu)
{
    if (mtu < (uint16_t)ARKTCP_CFG_PMTU_MIN) {
        mtu = (uint16_t)ARKTCP_CFG_PMTU_MIN;
    }
    if (netif != NULL && netif->mtu != 0u && mtu > netif->mtu) {
        mtu = netif->mtu;
    }
    return mtu;
}

uint16_t arktcp_netif_pmtu_get(const arktcp_netif_t *netif,
                               const arktcp_ip4_addr_t *dst)
{
    if (netif == NULL) {
        arktcp_netif_t *n;
        arktcp_ip4_addr_t nexthop;
        n = arktcp_netif_route(dst, &nexthop);
        if (n == NULL) {
            return (uint16_t)ARKTCP_CFG_PMTU_MIN;
        }
        return arktcp_netif_pmtu_get(n, dst);
    }
    if (dst == NULL) {
        return netif->mtu;
    }
#if ARKTCP_CFG_PMTU_CACHE > 0
    {
        uint8_t i;
        uint32_t now = arktcp_port_now_ms();
        for (i = 0; i < ARKTCP_CFG_PMTU_CACHE; i++) {
            const arktcp_netif_pmtu_t *e = &netif->pmtu[i];
            if (!e->used || e->dst.addr != dst->addr) {
                continue;
            }
            /* 过期条目不再采信：回到接口 MTU，等新的 ICMP 提示 */
            if ((uint32_t)(now - e->ts_ms) > (uint32_t)ARKTCP_CFG_PMTU_MAXAGE_MS) {
                return netif->mtu;
            }
            return e->mtu;
        }
    }
#endif
    return netif->mtu;
}

void arktcp_netif_pmtu_clear(arktcp_netif_t *netif,
                             const arktcp_ip4_addr_t *dst)
{
    uint8_t i;

    if (netif == NULL) {
        return;
    }
#if ARKTCP_CFG_PMTU_CACHE > 0
    for (i = 0; i < ARKTCP_CFG_PMTU_CACHE; i++) {
        if (netif->pmtu[i].used &&
            (dst == NULL || netif->pmtu[i].dst.addr == dst->addr)) {
            netif->pmtu[i].used = 0;
        }
    }
#else
    ARKTCP_UNUSED(i);
    ARKTCP_UNUSED(dst);
#endif
}

arktcp_err_t arktcp_netif_pmtu_set(arktcp_netif_t *netif,
                                   const arktcp_ip4_addr_t *dst,
                                   uint16_t mtu)
{
    if (netif == NULL || dst == NULL || netif->mtu == 0u) {
        return ARKTCP_ERR_VAL;
    }
    /* 不小于接口 MTU 的提示没有意义：清掉旧条目、恢复默认 */
    if (mtu >= netif->mtu) {
        arktcp_netif_pmtu_clear(netif, dst);
        return ARKTCP_ERR_OK;
    }
    mtu = pmtu_clamp(netif, mtu);
#if ARKTCP_CFG_PMTU_CACHE > 0
    {
        uint8_t i;
        uint8_t slot = ARKTCP_CFG_PMTU_CACHE;
        uint8_t oldest_slot = ARKTCP_CFG_PMTU_CACHE;
        uint32_t now = arktcp_port_now_ms();
        uint32_t oldest_age = 0;

        /* 1) 已有同目的地址条目：原地更新 */
        for (i = 0; i < ARKTCP_CFG_PMTU_CACHE; i++) {
            if (netif->pmtu[i].used &&
                netif->pmtu[i].dst.addr == dst->addr) {
                slot = i;
                break;
            }
        }
        /* 2) 空槽 */
        if (slot == ARKTCP_CFG_PMTU_CACHE) {
            for (i = 0; i < ARKTCP_CFG_PMTU_CACHE; i++) {
                if (!netif->pmtu[i].used) {
                    slot = i;
                    break;
                }
            }
        }
        /* 3) 全满：替换最久未更新的条目 */
        if (slot == ARKTCP_CFG_PMTU_CACHE) {
            for (i = 0; i < ARKTCP_CFG_PMTU_CACHE; i++) {
                uint32_t age = (uint32_t)(now - netif->pmtu[i].ts_ms);
                if (oldest_slot == ARKTCP_CFG_PMTU_CACHE || age > oldest_age) {
                    oldest_slot = i;
                    oldest_age = age;
                }
            }
            slot = oldest_slot;
        }
        if (slot == ARKTCP_CFG_PMTU_CACHE) {
            return ARKTCP_ERR_MEM;
        }
        netif->pmtu[slot].used = 1;
        netif->pmtu[slot].dst = *dst;
        netif->pmtu[slot].mtu = mtu;
        netif->pmtu[slot].ts_ms = now;
    }
#else
    ARKTCP_UNUSED(mtu);
#endif
    return ARKTCP_ERR_OK;
}

#endif /* ARKTCP_CFG_PMTU */

/* ------------------------------------------------------------------ */
/* 链路层扩展：VLAN / 混杂与抓包 / 组播 MAC 过滤                       */
/* ------------------------------------------------------------------ */
#if ARKTCP_CFG_ETH_VLAN
arktcp_err_t arktcp_netif_set_vlan(arktcp_netif_t *netif, uint16_t vid,
                                  uint8_t prio)
{
    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (vid > 0xFFEu) {                        /* 12 位 VID，4095 保留 */
        return ARKTCP_ERR_VAL;
    }
    netif->vlan_id = vid;
    netif->vlan_prio = (uint8_t)(prio > 7u ? 7u : prio);
    return ARKTCP_ERR_OK;
}

void arktcp_netif_get_vlan(const arktcp_netif_t *netif, uint16_t *vid,
                           uint8_t *prio)
{
    if (vid != NULL) {
        *vid = netif != NULL ? netif->vlan_id : 0u;
    }
    if (prio != NULL) {
        *prio = netif != NULL ? netif->vlan_prio : 0u;
    }
}
#endif /* ARKTCP_CFG_ETH_VLAN */

#if ARKTCP_CFG_ETH_PROMISC
void arktcp_netif_set_promisc(arktcp_netif_t *netif, int on)
{
    if (netif == NULL) {
        return;
    }
    if (on) {
        netif->promisc = 1u;
        netif->flags |= ARKTCP_NETIF_FLAG_PROMISC;
    } else {
        netif->promisc = 0u;
        netif->flags &= (uint8_t)~ARKTCP_NETIF_FLAG_PROMISC;
    }
}

int arktcp_netif_get_promisc(const arktcp_netif_t *netif)
{
    return (netif != NULL && netif->promisc != 0u) ? 1 : 0;
}

void arktcp_netif_set_capture(arktcp_netif_t *netif,
                              arktcp_netif_capture_fn fn, void *arg)
{
    if (netif == NULL) {
        return;
    }
    netif->capture = fn;
    netif->capture_arg = arg;
}
#endif /* ARKTCP_CFG_ETH_PROMISC */

#if ARKTCP_CFG_ETH_MCAST_MAC
static int mcast_mac_find(const arktcp_netif_t *netif, const uint8_t *mac)
{
    uint8_t i;
    for (i = 0; i < netif->mcast_mac_count; i++) {
        if (memcmp(netif->mcast_mac[i], mac, 6) == 0) {
            return (int)i;
        }
    }
    return -1;
}

arktcp_err_t arktcp_netif_mcast_mac_add(arktcp_netif_t *netif,
                                        const uint8_t *mac)
{
    if (netif == NULL || mac == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if ((mac[0] & 0x01u) == 0u) {              /* 只收组播 MAC */
        return ARKTCP_ERR_VAL;
    }
    if (mcast_mac_find(netif, mac) >= 0) {
        return ARKTCP_ERR_OK;
    }
    if (netif->mcast_mac_count >= (uint8_t)ARKTCP_CFG_ETH_MCAST_MAC) {
        return ARKTCP_ERR_MEM;
    }
    memcpy(netif->mcast_mac[netif->mcast_mac_count], mac, 6);
    netif->mcast_mac_count++;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_netif_mcast_mac_del(arktcp_netif_t *netif,
                                        const uint8_t *mac)
{
    int idx;
    if (netif == NULL || mac == NULL) {
        return ARKTCP_ERR_VAL;
    }
    idx = mcast_mac_find(netif, mac);
    if (idx < 0) {
        return ARKTCP_ERR_NOTFOUND;
    }
    netif->mcast_mac_count--;
    if ((uint8_t)idx != netif->mcast_mac_count) {
        memcpy(netif->mcast_mac[idx],
               netif->mcast_mac[netif->mcast_mac_count], 6);
    }
    return ARKTCP_ERR_OK;
}

void arktcp_netif_mcast_mac_clear(arktcp_netif_t *netif)
{
    if (netif != NULL) {
        netif->mcast_mac_count = 0u;
    }
}

int arktcp_netif_mcast_mac_has(const arktcp_netif_t *netif,
                               const uint8_t *mac)
{
    if (netif == NULL || mac == NULL) {
        return 0;
    }
    return mcast_mac_find(netif, mac) >= 0 ? 1 : 0;
}

uint8_t arktcp_netif_mcast_mac_count(const arktcp_netif_t *netif)
{
    return netif != NULL ? netif->mcast_mac_count : 0u;
}

void arktcp_netif_set_mcast_filter(arktcp_netif_t *netif, int on)
{
    if (netif != NULL) {
        netif->mcast_filter = on ? 1u : 0u;
    }
}
#endif /* ARKTCP_CFG_ETH_MCAST_MAC */
/* ------------------------------------------------------------------ */
/* 接口名 / 查找 / MTU / 事件回调                                      */
/* ------------------------------------------------------------------ */
void arktcp_netif_set_name(arktcp_netif_t *netif, const char *name)
{
    if (netif == NULL) {
        return;
    }
    if (name == NULL || name[0] == '\0') {
        netif_default_name(netif, netif->num);
        return;
    }
    {
        uint8_t i = 0u;
        while (name[i] != '\0' && i + 1u < (uint8_t)ARKTCP_CFG_NETIF_NAME_MAX) {
            netif->name[i] = name[i];
            i++;
        }
        netif->name[i] = '\0';
    }
}

arktcp_netif_t *arktcp_netif_find_by_name(const char *name)
{
    arktcp_netif_t *n;

    if (name == NULL) {
        return NULL;
    }
    for (n = g_netif_list; n != NULL; n = n->next) {
        const char *a = n->name;
        const char *b = name;
        while (*a != '\0' && *a == *b) {
            a++;
            b++;
        }
        if (*a == '\0' && *b == '\0') {
            return n;
        }
    }
    return NULL;
}

arktcp_netif_t *arktcp_netif_find_by_index(uint8_t index)
{
    arktcp_netif_t *n;

    for (n = g_netif_list; n != NULL; n = n->next) {
        if (n->num == index) {
            return n;
        }
    }
    return NULL;
}

arktcp_err_t arktcp_netif_set_mtu(arktcp_netif_t *netif, uint16_t mtu)
{
    uint16_t lo = (uint16_t)ARKTCP_CFG_PMTU_MIN;

    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (mtu < lo) {
        mtu = lo;
    }
#if ARKTCP_CFG_IP6
    if (mtu < ARKTCP_CFG_IP6_MTU_MIN) {
        mtu = (uint16_t)ARKTCP_CFG_IP6_MTU_MIN;
    }
#endif
    if (netif->mtu == mtu) {
        return ARKTCP_ERR_OK;
    }
    netif->mtu = mtu;
#if ARKTCP_CFG_IP6
    if (netif->mtu >= ARKTCP_CFG_IP6_MTU_MIN) {
        netif->ip6_mtu = netif->mtu;
    }
#endif
    arktcp_netif_emit(netif, ARKTCP_NETIF_EV_MTU);
    return ARKTCP_ERR_OK;
}

#if ARKTCP_CFG_NETIF_EVENTS
void arktcp_netif_set_event_cb(arktcp_netif_t *netif,
                               arktcp_netif_event_fn fn, void *arg)
{
    if (netif == NULL) {
        return;
    }
    netif->event_cb = fn;
    netif->event_arg = arg;
}
#endif


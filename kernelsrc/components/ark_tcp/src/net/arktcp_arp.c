/**
* @file arktcp_arp.c
* @brief ARP 缓存、请求/应答与挂起队列。
*
* 资源规则：
*   - 表项满时优先淘汰最老的 STABLE 表项；没有可淘汰项则返回 ERR_MEM，
*     由 IP 层把错误交还调用方，绝不静默丢包；
*   - 每个表项最多挂 ARKTCP_CFG_ARP_MAX_PENDING 个待发报文，超出即失败；
*   - PENDING 表项每 1 秒重试一次，共 4 次，失败后释放所有挂起报文。
*/
#include "arktcp_priv.h"
#include "arktcp_arp.h"
#include "arktcp_autoip.h"
#include "arktcp_eth.h"

#include <string.h>

#define ARP_HW_ETHERNET 1
#define ARP_OP_REQUEST  1
#define ARP_OP_REPLY    2

#define ARP_PKT_LEN 28

typedef struct {
    uint8_t state;
    arktcp_netif_t *netif;
    arktcp_ip4_addr_t ip;
    uint8_t mac[ARKTCP_ETH_ADDR_LEN];
    uint32_t ts_ms;       /* 最近一次确认/请求时间 */
    uint8_t retries;
    uint8_t pending_count;
    arktcp_pbuf_t *pending[ARKTCP_CFG_ARP_MAX_PENDING];
} arp_entry_t;

static arp_entry_t g_arp[ARKTCP_CFG_ARP_TABLE_SIZE];
static uint32_t g_arp_last_tmr = 0;
static int g_arp_inited = 0;

arktcp_err_t arktcp_arp_init(void)
{
    if (!g_arp_inited) {
        memset(g_arp, 0, sizeof(g_arp));
        g_arp_last_tmr = arktcp_port_now_ms();
        g_arp_inited = 1;
    }
    return ARKTCP_ERR_OK;
}

static void arp_entry_clear(arp_entry_t *e)
{
    uint8_t i;
    for (i = 0; i < e->pending_count; i++) {
        arktcp_pbuf_free(e->pending[i]);
        e->pending[i] = NULL;
    }
    memset(e, 0, sizeof(*e));
}

static arktcp_err_t arp_send_from(arktcp_netif_t *netif, uint16_t op,
                                  const uint8_t *dst_mac,
                                  const uint8_t *target_mac,
                                  const arktcp_ip4_addr_t *sender_ip,
                                  const arktcp_ip4_addr_t *target_ip)
{
    arktcp_pbuf_t *p;
    uint8_t buf[ARP_PKT_LEN];

    p = arktcp_pbuf_alloc_pool_hdr(ARKTCP_ETH_HDR_LEN);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    memset(buf, 0, sizeof(buf));
    buf[0] = 0x00; buf[1] = ARP_HW_ETHERNET;
    buf[2] = 0x08; buf[3] = 0x00;           /* IPv4 */
    buf[4] = 6;
    buf[5] = 4;
    buf[6] = 0; buf[7] = (uint8_t)op;
    memcpy(&buf[8], netif->hwaddr, ARKTCP_ETH_ADDR_LEN);
    buf[14] = (uint8_t)(sender_ip->addr >> 24);
    buf[15] = (uint8_t)(sender_ip->addr >> 16);
    buf[16] = (uint8_t)(sender_ip->addr >> 8);
    buf[17] = (uint8_t)(sender_ip->addr);
    if (target_mac != NULL) {
        memcpy(&buf[18], target_mac, ARKTCP_ETH_ADDR_LEN);
    }
    buf[24] = (uint8_t)(target_ip->addr >> 24);
    buf[25] = (uint8_t)(target_ip->addr >> 16);
    buf[26] = (uint8_t)(target_ip->addr >> 8);
    buf[27] = (uint8_t)(target_ip->addr);
    arktcp_pbuf_append(p, buf, ARP_PKT_LEN);
    return arktcp_eth_output(netif, p, dst_mac, ARKTCP_ETH_TYPE_ARP);
}

/* 以本机地址作为发送方（常规请求/应答） */
static arktcp_err_t arp_send(arktcp_netif_t *netif, uint16_t op,
                             const uint8_t *dst_mac,
                             const uint8_t *target_mac,
                             const arktcp_ip4_addr_t *target_ip)
{
    return arp_send_from(netif, op, dst_mac, target_mac, &netif->ip, target_ip);
}

arktcp_err_t arktcp_arp_probe(arktcp_netif_t *netif,
                              const arktcp_ip4_addr_t *ip)
{
    static const uint8_t bcast[ARKTCP_ETH_ADDR_LEN] = ARKTCP_ETH_BROADCAST;
    arktcp_ip4_addr_t any;

    if (netif == NULL || ip == NULL) {
        return ARKTCP_ERR_VAL;
    }
    /* RFC 3927：探测报文的发送方地址必须是 0.0.0.0，避免污染对端 ARP 缓存 */
    any.addr = 0u;
    return arp_send_from(netif, ARP_OP_REQUEST, bcast, NULL, &any, ip);
}

static arp_entry_t *arp_find(arktcp_netif_t *netif,
                             const arktcp_ip4_addr_t *ip)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_ARP_TABLE_SIZE; i++) {
        if (g_arp[i].state != ARKTCP_ARP_EMPTY &&
            g_arp[i].netif == netif &&
            g_arp[i].ip.addr == ip->addr) {
            return &g_arp[i];
        }
    }
    return NULL;
}

static arp_entry_t *arp_alloc(void)
{
    uint8_t i;
    arp_entry_t *victim = NULL;

    for (i = 0; i < ARKTCP_CFG_ARP_TABLE_SIZE; i++) {
        if (g_arp[i].state == ARKTCP_ARP_EMPTY) {
            return &g_arp[i];
        }
    }
    /* 淘汰最老的 STABLE 表项 */
    for (i = 0; i < ARKTCP_CFG_ARP_TABLE_SIZE; i++) {
        if (g_arp[i].state != ARKTCP_ARP_STABLE) {
            continue;
        }
        if (victim == NULL || arktcp_seq_lt(g_arp[i].ts_ms, victim->ts_ms)) {
            victim = &g_arp[i];
        }
    }
    if (victim != NULL) {
        arp_entry_clear(victim);
        return victim;
    }
    return NULL;
}

arktcp_err_t arktcp_arp_lookup(arktcp_netif_t *netif,
                               const arktcp_ip4_addr_t *ip, uint8_t *mac)
{
    arp_entry_t *e;
    if (netif == NULL || ip == NULL || mac == NULL) {
        return ARKTCP_ERR_VAL;
    }
    e = arp_find(netif, ip);
    if (e != NULL && e->state == ARKTCP_ARP_STABLE) {
        memcpy(mac, e->mac, ARKTCP_ETH_ADDR_LEN);
        return ARKTCP_ERR_OK;
    }
    return ARKTCP_ERR_NOTFOUND;
}

static void arp_flush_pending(arp_entry_t *e)
{
    uint8_t i;
    for (i = 0; i < e->pending_count; i++) {
        arktcp_pbuf_t *p = e->pending[i];
        if (p != NULL) {
            if (arktcp_eth_output(e->netif, p, e->mac, ARKTCP_ETH_TYPE_IP) !=
                ARKTCP_ERR_OK) {
                ARKTCP_STAT_INC(arktcp_stat_tx_drop);
            }
            e->pending[i] = NULL;
        }
    }
    e->pending_count = 0;
}

arktcp_err_t arktcp_arp_add_static(arktcp_netif_t *netif,
                                      const arktcp_ip4_addr_t *ip,
                                      const uint8_t *mac)
{
    arp_entry_t *e;

    if (netif == NULL || ip == NULL || mac == NULL || ip->addr == 0u) {
        return ARKTCP_ERR_VAL;
    }
    e = arp_find(netif, ip);
    if (e == NULL) {
        e = arp_alloc();
        if (e == NULL) {
            return ARKTCP_ERR_MEM;
        }
    }
    e->state = ARKTCP_ARP_STABLE;
    e->netif = netif;
    e->ip = *ip;
    memcpy(e->mac, mac, ARKTCP_ETH_ADDR_LEN);
    e->ts_ms = arktcp_port_now_ms();
    e->retries = 0;
    if (e->pending_count > 0u) {
        arp_flush_pending(e);
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_arp_remove_static(arktcp_netif_t *netif,
                                      const arktcp_ip4_addr_t *ip)
{
    arp_entry_t *e;

    if (netif == NULL || ip == NULL) {
        return ARKTCP_ERR_VAL;
    }
    e = arp_find(netif, ip);
    if (e == NULL) {
        return ARKTCP_ERR_NOTFOUND;
    }
    arp_entry_clear(e);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_arp_announce(arktcp_netif_t *netif)
{
    static const uint8_t bcast[ARKTCP_ETH_ADDR_LEN] = ARKTCP_ETH_BROADCAST;

    if (netif == NULL || netif->ip.addr == 0u) {
        return ARKTCP_ERR_VAL;
    }
    /* 免费 ARP 请求：sender = target = 本机地址，目的 MAC 为广播，
     * target MAC 字段填 0，对端收到后会用其 ARP 缓存覆盖旧映射。 */
    return arp_send(netif, ARP_OP_REQUEST, bcast, NULL, &netif->ip);
}

void arktcp_arp_clear_conflict(arktcp_netif_t *netif)
{
    if (netif != NULL) {
        netif->flags &= (uint8_t)~ARKTCP_NETIF_FLAG_ADDR_CONFLICT;
    }
}

arktcp_err_t arktcp_arp_output(arktcp_netif_t *netif,
                               const arktcp_ip4_addr_t *ip, arktcp_pbuf_t *p)
{
    uint8_t mac[ARKTCP_ETH_ADDR_LEN];
    arp_entry_t *e;
    static const uint8_t bcast[ARKTCP_ETH_ADDR_LEN] = ARKTCP_ETH_BROADCAST;

    if (netif == NULL || ip == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
#if ARKTCP_CFG_PPP
    /* 点对点链路没有链路层地址，也不做 ARP：直接交给驱动 */
    if ((netif->flags & ARKTCP_NETIF_FLAG_PPP) != 0u) {
        return netif->linkoutput(netif, p);
    }
#endif
    /* 本机地址：直接用自己的 MAC（回环场景） */
    if (ip->addr == netif->ip.addr) {
        memcpy(mac, netif->hwaddr, ARKTCP_ETH_ADDR_LEN);
        return arktcp_eth_output(netif, p, mac, ARKTCP_ETH_TYPE_IP);
    }
    /* 广播 */
    if (arktcp_ip4_addr_is_broadcast(ip, &netif->ip, &netif->netmask)) {
        return arktcp_eth_output(netif, p, bcast, ARKTCP_ETH_TYPE_IP);
    }
    /* 组播：224.0.0.0/4 -> 01:00:5e:xx:xx:xx，无需 ARP */
    if (arktcp_ip4_addr_is_multicast(ip)) {
        arktcp_ip4_multicast_mac(ip, mac);
        return arktcp_eth_output(netif, p, mac, ARKTCP_ETH_TYPE_IP);
    }
    if (arktcp_arp_lookup(netif, ip, mac) == ARKTCP_ERR_OK) {
        return arktcp_eth_output(netif, p, mac, ARKTCP_ETH_TYPE_IP);
    }

    e = arp_find(netif, ip);
    if (e == NULL) {
        e = arp_alloc();
        if (e == NULL) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_MEM;
        }
        memset(e, 0, sizeof(*e));
        e->state = ARKTCP_ARP_PENDING;
        e->netif = netif;
        e->ip = *ip;
        e->ts_ms = arktcp_port_now_ms();
        e->retries = 1;
        e->pending_count = 0;
        if (arp_send(netif, ARP_OP_REQUEST, bcast, NULL, ip) != ARKTCP_ERR_OK) {
            arp_entry_clear(e);
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_IF;
        }
    }
    if (e->pending_count >= ARKTCP_CFG_ARP_MAX_PENDING) {
        netif->stats.arp_drop++;
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_MEM;
    }
    e->pending[e->pending_count++] = p;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_arp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p)
{
    uint8_t buf[ARP_PKT_LEN];
    uint16_t op;
    arktcp_ip4_addr_t sender_ip;
    arktcp_ip4_addr_t target_ip;
    uint8_t sender_mac[ARKTCP_ETH_ADDR_LEN];
    uint8_t target_mac[ARKTCP_ETH_ADDR_LEN];
    arp_entry_t *e;
    static const uint8_t bcast[ARKTCP_ETH_ADDR_LEN] = ARKTCP_ETH_BROADCAST;

    if (netif == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < ARP_PKT_LEN ||
        arktcp_pbuf_copy_partial(p, buf, ARP_PKT_LEN, 0) != ARP_PKT_LEN) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    arktcp_pbuf_free(p);

    if (buf[0] != 0x00 || buf[1] != ARP_HW_ETHERNET ||
        buf[2] != 0x08 || buf[3] != 0x00 || buf[4] != 6 || buf[5] != 4) {
        return ARKTCP_ERR_BUF;
    }
    op = (uint16_t)(((uint16_t)buf[6] << 8) | buf[7]);
    memcpy(sender_mac, &buf[8], ARKTCP_ETH_ADDR_LEN);
    sender_ip.addr = ((uint32_t)buf[14] << 24) | ((uint32_t)buf[15] << 16) |
                     ((uint32_t)buf[16] << 8) | (uint32_t)buf[17];
    memcpy(target_mac, &buf[18], ARKTCP_ETH_ADDR_LEN);
    target_ip.addr = ((uint32_t)buf[24] << 24) | ((uint32_t)buf[25] << 16) |
                     ((uint32_t)buf[26] << 8) | (uint32_t)buf[27];

#if ARKTCP_CFG_AUTOIP
    /* AutoIP 冲突检测：探测期间本机地址为 0，通用冲突判定看不到 */
    arktcp_autoip_arp_seen(netif, op, &sender_ip, sender_mac, &target_ip);
#endif

    /* 地址冲突：别人声称自己是本机地址 */
    if (sender_ip.addr != 0u && sender_ip.addr == netif->ip.addr &&
        memcmp(sender_mac, netif->hwaddr, ARKTCP_ETH_ADDR_LEN) != 0) {
        netif->stats.arp_conflict++;
        netif->flags |= ARKTCP_NETIF_FLAG_ADDR_CONFLICT;
        ARKTCP_LOGW("arp: %u.%u.%u.%u claimed local address (conflict)",
                        (unsigned)ARKTCP_IP4_OCTET1(sender_ip.addr),
                        (unsigned)ARKTCP_IP4_OCTET2(sender_ip.addr),
                        (unsigned)ARKTCP_IP4_OCTET3(sender_ip.addr),
                        (unsigned)ARKTCP_IP4_OCTET4(sender_ip.addr));
        /* 不把冒用者学进 ARP 表 */
        return ARKTCP_ERR_OK;
    }

    /* 学习发送方：任何 ARP 报文都携带可信的 (ip, mac) 映射。
     * 只在本网段内学习，避免把网关另一侧的伪造条目塞进表。 */
    if (sender_ip.addr != 0u &&
        arktcp_ip4_addr_on_link(&sender_ip, &netif->ip, &netif->netmask)) {
        e = arp_find(netif, &sender_ip);
        if (e == NULL) {
            e = arp_alloc();
        }
        if (e != NULL) {
            uint8_t had_pending = e->state == ARKTCP_ARP_PENDING;
            e->state = ARKTCP_ARP_STABLE;
            e->netif = netif;
            e->ip = sender_ip;
            memcpy(e->mac, sender_mac, ARKTCP_ETH_ADDR_LEN);
            e->ts_ms = arktcp_port_now_ms();
            e->retries = 0;
            if (had_pending) {
                arp_flush_pending(e);
            }
        }
    }

    if (op == ARP_OP_REQUEST && target_ip.addr == netif->ip.addr) {
        return arp_send(netif, ARP_OP_REPLY, sender_mac, sender_mac, &sender_ip);
    }
    (void)target_mac;
    (void)bcast;
    return ARKTCP_ERR_OK;
}

void arktcp_arp_tmr(uint32_t now_ms)
{
    uint8_t i;

    if (!g_arp_inited) {
        return;
    }
    if (arktcp_seq_lt(now_ms, g_arp_last_tmr)) {
        g_arp_last_tmr = now_ms;
        return;
    }
    if ((uint32_t)(now_ms - g_arp_last_tmr) < 1000u) {
        return;
    }
    g_arp_last_tmr = now_ms;

    for (i = 0; i < ARKTCP_CFG_ARP_TABLE_SIZE; i++) {
        arp_entry_t *e = &g_arp[i];
        if (e->state == ARKTCP_ARP_EMPTY) {
            continue;
        }
        if (e->state == ARKTCP_ARP_STABLE) {
            if ((uint32_t)(now_ms - e->ts_ms) > ARKTCP_CFG_ARP_MAXAGE_MS) {
                arp_entry_clear(e);
            }
            continue;
        }
        /* PENDING：重试 */
        if ((uint32_t)(now_ms - e->ts_ms) >= 1000u) {
            static const uint8_t bcast[ARKTCP_ETH_ADDR_LEN] = ARKTCP_ETH_BROADCAST;
            if (e->retries >= 4u) {
                e->netif->stats.arp_drop += e->pending_count;
                arp_entry_clear(e);
                continue;
            }
            e->ts_ms = now_ms;
            e->retries++;
            if (arp_send(e->netif, ARP_OP_REQUEST, bcast, NULL, &e->ip) !=
                ARKTCP_ERR_OK) {
                e->netif->stats.arp_drop += e->pending_count;
                arp_entry_clear(e);
            }
        }
    }
}

void arktcp_arp_netif_flush(arktcp_netif_t *netif)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_ARP_TABLE_SIZE; i++) {
        if (g_arp[i].state != ARKTCP_ARP_EMPTY && g_arp[i].netif == netif) {
            arp_entry_clear(&g_arp[i]);
        }
    }
}

void arktcp_arp_flush_all(void)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_ARP_TABLE_SIZE; i++) {
        arp_entry_clear(&g_arp[i]);
    }
}

int arktcp_arp_entry_get(uint8_t index, arktcp_arp_entry_info_t *out)
{
    if (index >= ARKTCP_CFG_ARP_TABLE_SIZE || out == NULL) {
        return 0;
    }
    if (g_arp[index].state == ARKTCP_ARP_EMPTY) {
        return 0;
    }
    out->ip = g_arp[index].ip;
    memcpy(out->mac, g_arp[index].mac, ARKTCP_ETH_ADDR_LEN);
    out->state = g_arp[index].state;
    out->pending = g_arp[index].pending_count;
    out->age_ms = arktcp_port_now_ms() - g_arp[index].ts_ms;
    return 1;
}

/**
* @file arktcp_plpmtud.c
* @brief IPv6 主动路径 MTU 探测（PLPMTUD）：逐跳向上探测 + 黑洞退避。
*/
#include "arktcp_priv.h"
#include "arktcp_ip6.h"
#include "arktcp_icmp6.h"
#include "arktcp_plpmtud.h"

#include <string.h>

#if ARKTCP_CFG_IP6_PLPMTUD && ARKTCP_CFG_IP6

#if (ARKTCP_CFG_IP6_PLPMTUD_ENTRIES) < 1
#error "ARKTCP_CFG_IP6_PLPMTUD_ENTRIES must be >= 1"
#endif

typedef struct {
    uint8_t used;
    uint8_t probing;
    uint8_t tries;
    arktcp_ip6_addr_t dst;
    arktcp_netif_t *netif;
    uint16_t confirmed;        /* 已确认可通的路径 MTU */
    uint16_t probe;            /* 当前/下一次探测尺寸 */
    uint32_t next_ms;          /* 下一次动作时间 */
    uint32_t black_until_ms;   /* 黑洞退避结束时间，0 = 无 */
} pt_entry_t;

static pt_entry_t g_pt[ARKTCP_CFG_IP6_PLPMTUD_ENTRIES];

static int pt_find(const arktcp_ip6_addr_t *dst)
{
    int i;

    if (dst == NULL) {
        return -1;
    }
    for (i = 0; i < (int)ARKTCP_CFG_IP6_PLPMTUD_ENTRIES; i++) {
        if (g_pt[i].used &&
            arktcp_ip6_addr_eq(&g_pt[i].dst, dst)) {
            return i;
        }
    }
    return -1;
}

static int pt_alloc(const arktcp_ip6_addr_t *dst, arktcp_netif_t *netif)
{
    int i;
    int slot = -1;

    for (i = 0; i < (int)ARKTCP_CFG_IP6_PLPMTUD_ENTRIES; i++) {
        if (!g_pt[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return -1;
    }
    memset(&g_pt[slot], 0, sizeof(g_pt[slot]));
    g_pt[slot].used = 1;
    g_pt[slot].dst = *dst;
    g_pt[slot].netif = netif;
    return slot;
}

/* 路径 MTU 上限：物理链路 MTU 与配置上限取小 */
static uint16_t pt_ceiling(const arktcp_netif_t *netif)
{
    uint16_t cap = (uint16_t)ARKTCP_CFG_IP6_PLPMTUD_MAX;

    if (netif != NULL && netif->mtu > 0u && netif->mtu < cap) {
        cap = netif->mtu;
    }
    if (cap < (uint16_t)ARKTCP_CFG_IP6_MTU_MIN) {
        cap = (uint16_t)ARKTCP_CFG_IP6_MTU_MIN;
    }
    return cap;
}

/* 下一个探测尺寸：已确认 + 步长，不超过上限；无法再增大返回已确认值 */
static uint16_t pt_next_size(const pt_entry_t *e, uint16_t confirmed)
{
    uint16_t cap = pt_ceiling(e->netif);
    uint32_t next = (uint32_t)confirmed + (uint32_t)ARKTCP_CFG_IP6_PLPMTUD_STEP;

    if (confirmed >= cap) {
        return confirmed;
    }
    if (next > (uint32_t)cap) {
        next = cap;
    }
    return (uint16_t)next;
}

/* 发送一个探测包：载荷长度 = 探测尺寸 - IPv6 头 - ICMPv6 头。
 * 期间临时抬高接口 MTU，避免探测包被 IP 输出层分片。 */
static void pt_send_probe(pt_entry_t *e, uint32_t now)
{
    uint16_t payload;
    uint16_t saved;

    if (e->netif == NULL) {
        e->probing = 0;
        return;
    }
    payload = (uint16_t)(e->probe - ARKTCP_IP6_HDR_LEN - 8u);
    saved = e->netif->ip6_mtu;
    e->netif->ip6_mtu = e->probe;
    (void)arktcp_icmp6_echo_request(e->netif, &e->dst, NULL,
                                    (uint16_t)ARKTCP_PLPMTUD_ICMP_ID,
                                    e->probe, NULL, payload);
    e->netif->ip6_mtu = saved;
    e->tries++;
    e->next_ms = now + (uint32_t)ARKTCP_CFG_IP6_PLPMTUD_TIMEOUT_MS;
}

arktcp_err_t arktcp_plpmtud_init(void)
{
    memset(g_pt, 0, sizeof(g_pt));
    arktcp_icmp6_set_echo_reply_cb(arktcp_plpmtud_echo_reply);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_plpmtud_start(arktcp_netif_t *netif,
                                  const arktcp_ip6_addr_t *dst)
{
    pt_entry_t *e;
    int idx;
    uint16_t base;
    uint16_t cap;

    if (netif == NULL || dst == NULL) {
        return ARKTCP_ERR_VAL;
    }
    idx = pt_find(dst);
    if (idx < 0) {
        idx = pt_alloc(dst, netif);
        if (idx < 0) {
            return ARKTCP_ERR_MEM;
        }
    }
    e = &g_pt[idx];
    e->netif = netif;
    cap = pt_ceiling(netif);
    base = (netif->ip6_mtu >= (uint16_t)ARKTCP_CFG_IP6_MTU_MIN)
               ? netif->ip6_mtu
               : (uint16_t)ARKTCP_CFG_IP6_MTU_MIN;
    if (base > cap) {
        base = cap;
    }
    e->confirmed = base;
    e->probe = pt_next_size(e, base);
    e->tries = 0;
    e->black_until_ms = 0;
    e->probing = (e->probe > e->confirmed) ? 1u : 0u;
    e->next_ms = arktcp_port_now_ms();
    return ARKTCP_ERR_OK;
}

void arktcp_plpmtud_stop(const arktcp_ip6_addr_t *dst)
{
    int idx = pt_find(dst);

    if (idx >= 0) {
        memset(&g_pt[idx], 0, sizeof(g_pt[idx]));
    }
}

uint16_t arktcp_plpmtud_path_mtu(const arktcp_netif_t *netif,
                                 const arktcp_ip6_addr_t *dst)
{
    int idx = pt_find(dst);
    uint16_t mtu;

    if (idx >= 0 && g_pt[idx].confirmed >= (uint16_t)ARKTCP_CFG_IP6_MTU_MIN) {
        return g_pt[idx].confirmed;
    }
    mtu = (netif != NULL) ? netif->ip6_mtu : (uint16_t)ARKTCP_CFG_IP6_MTU_MIN;
    if (mtu < (uint16_t)ARKTCP_CFG_IP6_MTU_MIN) {
        mtu = (uint16_t)ARKTCP_CFG_IP6_MTU_MIN;
    }
    return mtu;
}

int arktcp_plpmtud_probing(const arktcp_ip6_addr_t *dst)
{
    int idx = pt_find(dst);

    return (idx >= 0) ? (int)g_pt[idx].probing : 0;
}

void arktcp_plpmtud_tmr(uint32_t now_ms)
{
    int i;

    for (i = 0; i < (int)ARKTCP_CFG_IP6_PLPMTUD_ENTRIES; i++) {
        pt_entry_t *e = &g_pt[i];

        if (!e->used) {
            continue;
        }
        if (!e->probing) {
            /* 黑洞退避结束：从已确认 MTU 重新向上探测 */
            if (e->black_until_ms != 0u &&
                (int32_t)(now_ms - e->black_until_ms) >= 0) {
                e->black_until_ms = 0;
                e->tries = 0;
                e->probe = pt_next_size(e, e->confirmed);
                if (e->probe > e->confirmed) {
                    e->probing = 1u;
                    e->next_ms = now_ms;
                }
            }
            continue;
        }
        if ((int32_t)(now_ms - e->next_ms) < 0) {
            continue;
        }
        if (e->tries >= (uint8_t)ARKTCP_CFG_IP6_PLPMTUD_PROBES) {
            /* 连续无应答：判定为黑洞，保持已确认 MTU 并退避 */
            e->probing = 0;
            e->black_until_ms = now_ms +
                                (uint32_t)ARKTCP_CFG_IP6_PLPMTUD_BACKOFF_MS;
            continue;
        }
        pt_send_probe(e, now_ms);
    }
}

void arktcp_plpmtud_ptb(const arktcp_ip6_addr_t *dst, uint16_t mtu)
{
    pt_entry_t *e;
    int idx;
    uint16_t cap;

    if (dst == NULL) {
        return;
    }
    idx = pt_find(dst);
    if (idx < 0) {
        return;
    }
    e = &g_pt[idx];
    cap = pt_ceiling(e->netif);
    if (mtu < (uint16_t)ARKTCP_CFG_IP6_MTU_MIN) {
        mtu = (uint16_t)ARKTCP_CFG_IP6_MTU_MIN;
    }
    if (mtu > cap) {
        mtu = cap;
    }
    if (mtu >= e->confirmed && e->probing) {
        /* 通告值不低于当前假设，与本表无关 */
        return;
    }
    e->confirmed = mtu;
    e->tries = 0;
    e->black_until_ms = 0;
    e->probe = pt_next_size(e, mtu);
    e->probing = (e->probe > e->confirmed) ? 1u : 0u;
    e->next_ms = arktcp_port_now_ms();
}

void arktcp_plpmtud_echo_reply(const arktcp_ip6_addr_t *src, uint16_t id,
                               uint16_t seq)
{
    pt_entry_t *e;
    int idx;

    if (src == NULL || id != (uint16_t)ARKTCP_PLPMTUD_ICMP_ID) {
        return;
    }
    idx = pt_find(src);
    if (idx < 0) {
        return;
    }
    e = &g_pt[idx];
    if (!e->probing || seq != e->probe) {
        return;
    }
    /* 该尺寸可通：提升已确认 MTU，继续向上探测 */
    e->confirmed = e->probe;
    e->tries = 0;
    e->probe = pt_next_size(e, e->confirmed);
    if (e->probe > e->confirmed) {
        e->next_ms = arktcp_port_now_ms();
    } else {
        e->probing = 0;
    }
}

#else /* 关闭 */

typedef int arktcp_plpmtud_disabled_t;

#endif

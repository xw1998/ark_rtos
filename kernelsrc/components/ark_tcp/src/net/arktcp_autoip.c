/**
* @file arktcp_autoip.c
* @brief IPv4 链路本地地址自动配置（RFC 3927）。
*
* 状态机：
*   PROBE（选地址 → 发 N 次 ARP 探测）→ ANNOUNCE（写地址 + 广播 N 次免费
*   ARP）→ BOUND。任一阶段检出冲突则回到 PROBE 重新选地址；BOUND 阶段在
*   守备窗口内先通告一次，窗口外直接重选。
*
* 资源规则：
*   - 表项定长（ARKTCP_CFG_AUTOIP_MAX），无动态内存；每个网卡一个表项；
*   - 所有动作由 arktcp_tmr() 驱动，时间统一用「毫秒时戳 + 有符号差值」
*     判断，时钟回拨时不会卡死；
*   - 冲突限速：RATE_LIMIT_MS 内超过 MAX_CONFLICTS 次后退避一个窗口。
*/
#include "arktcp_priv.h"
#include "arktcp_autoip.h"
#include "arktcp_arp.h"
#include "arktcp_eth.h"

#include <string.h>

#if ARKTCP_CFG_AUTOIP

#if (ARKTCP_CFG_AUTOIP_PROBES) < 1
#error "ARKTCP_CFG_AUTOIP_PROBES 必须 >= 1"
#endif
#if (ARKTCP_CFG_AUTOIP_ANNOUNCE_NUM) < 1
#error "ARKTCP_CFG_AUTOIP_ANNOUNCE_NUM 必须 >= 1"
#endif
#if (ARKTCP_CFG_AUTOIP_MAX) < 1
#error "ARKTCP_CFG_AUTOIP_MAX 必须 >= 1"
#endif

#define AI_STATE_IDLE     0u
#define AI_STATE_PROBE    1u
#define AI_STATE_ANNOUNCE 2u
#define AI_STATE_BOUND    3u

/** 169.254.0.0/16 的链路本地前缀（网络序整数） */
#define AI_LINKLOCAL 0xA9FE0000u
#define AI_MASK      0xFFFF0000u

typedef struct {
    arktcp_netif_t *netif;
    arktcp_ip4_addr_t addr;      /**< 候选/已绑定地址；0 表示还没选 */
    uint8_t state;
    uint8_t used;
    uint8_t probes;              /**< 本轮已发探测数 */
    uint8_t announces;           /**< 本轮已发通告数 */
    uint8_t conflicts;           /**< 限速窗口内冲突次数 */
    uint8_t defended;            /**< BOUND 后是否已守备通告过 */
    uint32_t ts;                 /**< 下一次动作时刻 */
    uint32_t rate_ts;            /**< 限速窗口起点 */
    uint32_t bound_ts;           /**< 绑定时刻（守备窗口起点） */
} ai_entry_t;

static ai_entry_t g_ai[ARKTCP_CFG_AUTOIP_MAX];
static arktcp_autoip_cb g_ai_cb;
static uint32_t g_ai_rng = 0x9E3779B9u;

static uint32_t ai_rand(void)
{
    /* xorshift32：确定性、无乘法依赖，种子来自时戳与 MAC */
    g_ai_rng ^= g_ai_rng << 13;
    g_ai_rng ^= g_ai_rng >> 17;
    g_ai_rng ^= g_ai_rng << 5;
    return g_ai_rng;
}

static uint32_t ai_rand_range(uint32_t lo, uint32_t hi)
{
    if (hi <= lo) {
        return lo;
    }
    return lo + (ai_rand() % (hi - lo));
}

static ai_entry_t *ai_find(arktcp_netif_t *netif)
{
    uint8_t i;

    if (netif == NULL) {
        return NULL;
    }
    for (i = 0; i < ARKTCP_CFG_AUTOIP_MAX; i++) {
        if (g_ai[i].used && g_ai[i].netif == netif) {
            return &g_ai[i];
        }
    }
    return NULL;
}

static ai_entry_t *ai_alloc(arktcp_netif_t *netif)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_AUTOIP_MAX; i++) {
        if (!g_ai[i].used) {
            memset(&g_ai[i], 0, sizeof(g_ai[i]));
            g_ai[i].used = 1;
            g_ai[i].netif = netif;
            g_ai[i].state = AI_STATE_PROBE;
            return &g_ai[i];
        }
    }
    return NULL;
}

/** 选一个 169.254.1.0 ~ 169.254.254.255 的地址（RFC 3927 规定首末 /24 不可用） */
static void ai_pick(ai_entry_t *e)
{
    uint32_t host;
    uint32_t host_hi;

    do {
        host = ai_rand() & 0xFFFFu;
        /* 第 2 字节取 1..254，第 4 字节任意 */
        host_hi = (host >> 8) & 0xFFu;
        if (host_hi == 0u || host_hi == 255u) {
            host = (host & 0xFFu) | 0x100u;
        }
        e->addr.addr = AI_LINKLOCAL | (host & 0xFFFFu);
    } while (e->addr.addr == AI_LINKLOCAL || e->addr.addr == 0u);
}

static void ai_notify(ai_entry_t *e, uint8_t event)
{
    if (g_ai_cb != NULL) {
        g_ai_cb(e->netif, &e->addr, event);
    }
}

/** 进入探测：清候选地址，随机等待后发第一个探测 */
static void ai_enter_probe(ai_entry_t *e, uint32_t now)
{
    e->addr.addr = 0u;
    e->state = AI_STATE_PROBE;
    e->probes = 0u;
    e->announces = 0u;
    e->defended = 0u;
    e->ts = now + ai_rand_range(0u, ARKTCP_CFG_AUTOIP_PROBE_WAIT_MS);
}

/** 冲突：按限速窗口决定立即重选还是退避 */
static void ai_on_conflict(ai_entry_t *e, uint32_t now)
{
    ai_notify(e, ARKTCP_AUTOIP_EVENT_CONFLICT);

    if ((int32_t)(now - e->rate_ts) >= (int32_t)ARKTCP_CFG_AUTOIP_RATE_LIMIT_MS) {
        e->conflicts = 0u;
        e->rate_ts = now;
    }
    e->conflicts++;
    if (e->conflicts > ARKTCP_CFG_AUTOIP_MAX_CONFLICTS) {
        /* 限速：一个窗口内不再探测 */
        e->conflicts = 0u;
        e->rate_ts = now;
        e->addr.addr = 0u;
        e->state = AI_STATE_PROBE;
        e->probes = 0u;
        e->announces = 0u;
        e->ts = now + ARKTCP_CFG_AUTOIP_RATE_LIMIT_MS;
        return;
    }
    ai_enter_probe(e, now);
}

arktcp_err_t arktcp_autoip_start(arktcp_netif_t *netif)
{
    ai_entry_t *e;

    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    e = ai_find(netif);
    if (e != NULL) {
        return ARKTCP_ERR_OK;
    }
    e = ai_alloc(netif);
    if (e == NULL) {
        return ARKTCP_ERR_MEM;
    }
    g_ai_rng ^= arktcp_port_now_ms();
    g_ai_rng ^= (uint32_t)netif->hwaddr[2] << 16;
    g_ai_rng ^= (uint32_t)netif->hwaddr[5] << 8;
    if (g_ai_rng == 0u) {
        g_ai_rng = 0x9E3779B9u;
    }
    e->rate_ts = arktcp_port_now_ms();
    ai_enter_probe(e, arktcp_port_now_ms());
    return ARKTCP_ERR_OK;
}

void arktcp_autoip_stop(arktcp_netif_t *netif)
{
    ai_entry_t *e = ai_find(netif);

    if (e == NULL) {
        return;
    }
    /* 只清掉自己分配的地址，避免误清应用配置的静态地址 */
    if (e->state == AI_STATE_BOUND && netif->ip.addr == e->addr.addr) {
        arktcp_ip4_addr_t any;
        any.addr = 0u;
        arktcp_netif_set_addr(netif, &any, NULL, &any);
    }
    memset(e, 0, sizeof(*e));
}

const arktcp_ip4_addr_t *arktcp_autoip_addr(arktcp_netif_t *netif)
{
    ai_entry_t *e = ai_find(netif);

    if (e == NULL || e->addr.addr == 0u) {
        return NULL;
    }
    return &e->addr;
}

void arktcp_autoip_set_cb(arktcp_autoip_cb cb)
{
    g_ai_cb = cb;
}

void arktcp_autoip_reset(void)
{
    memset(g_ai, 0, sizeof(g_ai));
}

void arktcp_autoip_arp_seen(arktcp_netif_t *netif, uint16_t op,
                            const arktcp_ip4_addr_t *sender,
                            const uint8_t *sender_mac,
                            const arktcp_ip4_addr_t *target)
{
    ai_entry_t *e = ai_find(netif);
    uint32_t now;

    (void)op;
    if (e == NULL || sender == NULL || sender_mac == NULL ||
        e->addr.addr == 0u) {
        return;
    }
    /* 自己发的报文（回环/假网线） */
    if (memcmp(sender_mac, netif->hwaddr, ARKTCP_ETH_ADDR_LEN) == 0) {
        return;
    }
    now = arktcp_port_now_ms();

    /* 别人声称自己是候选地址：冲突 */
    if (sender->addr == e->addr.addr) {
        if (e->state == AI_STATE_BOUND) {
            /* 守备窗口内先通告一次，窗口外重选地址 */
            if (!e->defended &&
                (int32_t)(now - e->bound_ts) <
                    (int32_t)ARKTCP_CFG_AUTOIP_DEFEND_MS) {
                e->defended = 1u;
                (void)arktcp_arp_announce(netif);
                return;
            }
            ai_on_conflict(e, now);
            return;
        }
        ai_on_conflict(e, now);
        return;
    }
    /* 别人用 0.0.0.0 探测我们的候选地址：也在抢同一个地址 */
    if (target != NULL && target->addr == e->addr.addr &&
        sender->addr == 0u) {
        ai_on_conflict(e, now);
    }
}

void arktcp_autoip_tmr(uint32_t now_ms)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_AUTOIP_MAX; i++) {
        ai_entry_t *e = &g_ai[i];
        arktcp_ip4_addr_t mask;
        arktcp_ip4_addr_t gw;

        if (!e->used) {
            continue;
        }
        if ((int32_t)(now_ms - e->ts) < 0) {
            continue;
        }
        switch (e->state) {
        case AI_STATE_PROBE:
            if (e->addr.addr == 0u) {
                ai_pick(e);
                e->ts = now_ms + ai_rand_range(0u, 100u);
                break;
            }
            (void)arktcp_arp_probe(e->netif, &e->addr);
            e->probes++;
            if (e->probes >= (uint8_t)ARKTCP_CFG_AUTOIP_PROBES) {
                e->state = AI_STATE_ANNOUNCE;
                e->announces = 0u;
                e->ts = now_ms + ARKTCP_CFG_AUTOIP_ANNOUNCE_WAIT_MS;
            } else {
                e->ts = now_ms + ai_rand_range(ARKTCP_CFG_AUTOIP_PROBE_MIN_MS,
                                               ARKTCP_CFG_AUTOIP_PROBE_MAX_MS + 1u);
            }
            break;
        case AI_STATE_ANNOUNCE:
            if (e->announces == 0u) {
                /* 探测通过：写地址（169.254/16，无网关） */
                mask.addr = AI_MASK;
                gw.addr = 0u;
                arktcp_netif_set_addr(e->netif, &e->addr, &mask, &gw);
            }
            (void)arktcp_arp_announce(e->netif);
            e->announces++;
            if (e->announces >= (uint8_t)ARKTCP_CFG_AUTOIP_ANNOUNCE_NUM) {
                e->state = AI_STATE_BOUND;
                e->bound_ts = now_ms;
                e->defended = 0u;
                e->ts = now_ms;
                ai_notify(e, ARKTCP_AUTOIP_EVENT_BOUND);
            } else {
                e->ts = now_ms + ARKTCP_CFG_AUTOIP_ANNOUNCE_INTERVAL_MS;
            }
            break;
        case AI_STATE_BOUND:
        default:
            /* 已绑定：只等冲突事件驱动，不再周期发包 */
            break;
        }
    }
}

#endif /* ARKTCP_CFG_AUTOIP */

/**
* @file arktcp_rip.c
* @brief RIP v2（RFC 2453）与 RIPng（RFC 2080）距离向量路由。
*
* 结构：
*   - 接口表：参与 RIP 的网卡、水平分割模式、RIP v2 明文认证密码；
*   - 路由表：从邻居学到的 IPv4/IPv6 路由（直连网段不占表项，通告时由
*     接口地址即时生成）；
*   - 定时器：周期更新、触发更新、180 s 超时、120 s 垃圾回收；
*   - 发送：自建 UDP 头后直接交给 ip4_output/ip6_output，以便在组播目的
*     地址下仍然精确指定出口网卡（UDP PCB 的发送路径按目的地址选路，
*     多网卡场景无法区分）。
*/
#include "arktcp_priv.h"
#include "arktcp_rip.h"
#include "arktcp_ip4.h"
#include "arktcp_udp.h"
#include "arktcp_route.h"
#if ARKTCP_CFG_IGMP
#include "arktcp_igmp.h"
#endif
#if ARKTCP_CFG_IP6
#include "arktcp_udp6.h"
#include "arktcp_ip6.h"
#if ARKTCP_CFG_MLD
#include "arktcp_mld.h"
#endif
#endif

#include <string.h>

#if ARKTCP_CFG_RIP

/* ---------------------------------------------------------------- */
/* 常量                                                              */
/* ---------------------------------------------------------------- */
#define RIP_CMD_REQUEST    1u
#define RIP_CMD_RESPONSE   2u

#define RIP_VERSION        2u
#define RIPNG_VERSION      1u

#define RIP_AFI_IP         2u
#define RIP_AFI_AUTH       0xFFFFu
#define RIP_AUTH_SIMPLE    2u

#define RIP_HDR_LEN        4u
#define RIP_ENTRY_LEN      20u
#define RIP_MAX_PKT        512u
#define RIP_MAX_ENTRIES    25u

#define RIP_INFINITY       16u
#define RIP_METRIC_MAX     15u
#define RIP_PORT_SRC       520u
#define RIPNG_PORT_SRC     521u

#define RIP_TTL            1u
#define RIPNG_HOPLIMIT     255u

static const uint8_t rip_mcast4[4] = { 224, 0, 0, 9 };
/* ff02::9 */
static const uint8_t rip_mcast6_raw[16] = {
    0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x09
};

/* ---------------------------------------------------------------- */
/* 类型                                                              */
/* ---------------------------------------------------------------- */
typedef struct {
    uint8_t used;
    uint8_t split;                 /**< ARKTCP_RIP_SPLIT_xxx */
    arktcp_netif_t *netif;
    char auth[16];
    uint8_t auth_len;
} rip_if_t;

typedef struct {
    uint8_t used;
    uint8_t garbage;               /**< 1 = 已超时，仍在通告 metric 16 */
    arktcp_ip4_addr_t dst;
    arktcp_ip4_addr_t mask;
    arktcp_ip4_addr_t gw;
    arktcp_netif_t *netif;
    uint16_t tag;
    uint8_t metric;
    uint32_t updated_ms;
    uint32_t garbage_ms;
} rip4_route_t;

#if ARKTCP_CFG_IP6
typedef struct {
    uint8_t used;
    uint8_t garbage;
    arktcp_ip6_addr_t dst;
    arktcp_ip6_addr_t gw;
    uint8_t plen;
    uint8_t metric;
    uint16_t tag;
    arktcp_netif_t *netif;
    uint32_t updated_ms;
    uint32_t garbage_ms;
} rip6_route_t;
#endif

/* ---------------------------------------------------------------- */
/* 状态                                                              */
/* ---------------------------------------------------------------- */
static rip_if_t g_rif[ARKTCP_CFG_RIP_MAX_IF];
static rip4_route_t g_r4[ARKTCP_CFG_RIP_ROUTES];
#if ARKTCP_CFG_IP6
static rip6_route_t g_r6[ARKTCP_CFG_RIP_ROUTES];
#endif

static arktcp_udp_pcb_t *g_pcb4;
#if ARKTCP_CFG_IP6
static arktcp_udp6_pcb_t *g_pcb6;
#endif
static uint8_t g_started;
static uint8_t g_trigger;
static uint32_t g_last_send_ms;
static uint32_t g_next_periodic_ms;
static arktcp_rip_stats_t g_stats;

/* 发送缓冲：单执行上下文，静态复用，避免占运行栈 */
static uint8_t g_tx_buf[RIP_MAX_PKT + 8u];

/* ---------------------------------------------------------------- */
/* 小工具                                                            */
/* ---------------------------------------------------------------- */
static uint32_t rd32(const uint8_t *b)
{
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static void wr32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
}

static int mask_ok(uint32_t m)
{
    uint32_t inv = ~m;

    return (((inv + 1u) & inv) == 0u) ? 1 : 0;
}

#if ARKTCP_CFG_IP6
static void ip6_mask(arktcp_ip6_addr_t *a, uint8_t plen)
{
    uint8_t i;

    if (plen > 128u) {
        plen = 128u;
    }
    for (i = 0u; i < 16u; i++) {
        uint8_t bits = (uint8_t)((plen > (uint8_t)(i * 8u))
                                     ? (uint8_t)(plen - (uint8_t)(i * 8u))
                                     : 0u);
        if (bits >= 8u) {
            continue;
        }
        if (bits == 0u) {
            a->b[i] = 0u;
        } else {
            a->b[i] = (uint8_t)(a->b[i] & (uint8_t)(0xFFu << (8u - bits)));
        }
    }
}
#endif

/* ---------------------------------------------------------------- */
/* 接口表                                                            */
/* ---------------------------------------------------------------- */
static rip_if_t *rif_find(const arktcp_netif_t *netif)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_MAX_IF; i++) {
        if (g_rif[i].used && g_rif[i].netif == netif) {
            return &g_rif[i];
        }
    }
    return NULL;
}

static rip_if_t *rif_for_src4(const arktcp_ip4_addr_t *src)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_MAX_IF; i++) {
        rip_if_t *ri = &g_rif[i];
        arktcp_netif_t *n = ri->netif;

        if (!ri->used || n == NULL || n->ip.addr == 0u ||
            n->netmask.addr == 0u) {
            continue;
        }
        if ((src->addr & n->netmask.addr) == (n->ip.addr & n->netmask.addr)) {
            return ri;
        }
    }
    return NULL;
}

#if ARKTCP_CFG_IP6
static rip_if_t *rif_for_src6(const arktcp_ip6_addr_t *src)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_MAX_IF; i++) {
        rip_if_t *ri = &g_rif[i];

        if (!ri->used || ri->netif == NULL) {
            continue;
        }
        if (arktcp_ip6_addr_is_linklocal(src) &&
            arktcp_netif_ip6_has(ri->netif, src)) {
            return ri;
        }
        if (arktcp_netif_ip6_on_link(ri->netif, src)) {
            return ri;
        }
    }
    return NULL;
}

/* 取接口上可用的链路本地地址（RIPng 必须用链路本地源） */
static const arktcp_ip6_addr_t *rif_linklocal(const arktcp_netif_t *netif)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_IP6_ADDRS; i++) {
        const arktcp_netif_ip6_t *e = &netif->ip6[i];

        if (e->state == ARKTCP_NETIF_IP6_PREFERRED &&
            arktcp_ip6_addr_is_linklocal(&e->addr)) {
            return &e->addr;
        }
    }
    return NULL;
}
#endif

/* 目标网段是否为本机某个 RIP 接口的直连网段 */
static int r4_is_connected(const arktcp_ip4_addr_t *dst,
                           const arktcp_ip4_addr_t *mask)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_MAX_IF; i++) {
        rip_if_t *ri = &g_rif[i];
        arktcp_netif_t *n = ri->netif;

        if (!ri->used || n == NULL) {
            continue;
        }
        if (n->ip.addr != 0u && n->netmask.addr == mask->addr &&
            (n->ip.addr & mask->addr) == dst->addr) {
            return 1;
        }
    }
    return 0;
}

#if ARKTCP_CFG_IP6
static int r6_is_connected(const arktcp_ip6_addr_t *dst, uint8_t plen)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_MAX_IF; i++) {
        rip_if_t *ri = &g_rif[i];
        arktcp_netif_t *n = ri->netif;
        uint8_t j;

        if (!ri->used || n == NULL) {
            continue;
        }
        for (j = 0u; j < (uint8_t)ARKTCP_CFG_IP6_ADDRS; j++) {
            const arktcp_netif_ip6_t *e = &n->ip6[j];

            if (e->state != ARKTCP_NETIF_IP6_PREFERRED ||
                arktcp_ip6_addr_is_linklocal(&e->addr) ||
                e->prefix_len != plen || plen == 0u) {
                continue;
            }
            if (arktcp_ip6_prefix_match(&e->addr, dst, plen)) {
                return 1;
            }
        }
    }
    return 0;
}
#endif

/* ---------------------------------------------------------------- */
/* IPv4 路由表                                                       */
/* ---------------------------------------------------------------- */
static rip4_route_t *r4_find(const arktcp_ip4_addr_t *dst,
                             const arktcp_ip4_addr_t *mask)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        if (g_r4[i].used && g_r4[i].mask.addr == mask->addr &&
            g_r4[i].dst.addr == (dst->addr & mask->addr)) {
            return &g_r4[i];
        }
    }
    return NULL;
}

static rip4_route_t *r4_alloc(void)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        if (!g_r4[i].used) {
            memset(&g_r4[i], 0, sizeof(g_r4[i]));
            g_r4[i].used = 1u;
            return &g_r4[i];
        }
    }
    return NULL;
}

static void r4_install(rip4_route_t *e)
{
    (void)arktcp_route4_add(&e->dst, &e->mask, &e->gw, e->netif);
}

static void r4_uninstall(rip4_route_t *e)
{
    (void)arktcp_route4_del(&e->dst, &e->mask);
}

static void r4_learn(const arktcp_ip4_addr_t *dst,
                     const arktcp_ip4_addr_t *mask,
                     const arktcp_ip4_addr_t *gw, uint16_t tag,
                     uint8_t metric, rip_if_t *ri, uint32_t now)
{
    arktcp_ip4_addr_t net;
    rip4_route_t *e;
    uint8_t newm;

    net.addr = dst->addr & mask->addr;
    if (r4_is_connected(&net, mask)) {
        return;
    }
    newm = (uint8_t)((metric >= RIP_INFINITY) ? RIP_INFINITY
                                              : (uint8_t)(metric + 1u));

    e = r4_find(&net, mask);
    if (e != NULL) {
        if (newm >= RIP_INFINITY) {
            if (!e->garbage) {
                e->garbage = 1u;
                e->metric = RIP_INFINITY;
                e->garbage_ms = now;
                r4_uninstall(e);
                g_stats.routes_expired++;
                g_trigger = 1u;
            }
            return;
        }
        if (e->garbage || e->metric != newm ||
            e->gw.addr != gw->addr || e->netif != ri->netif) {
            e->garbage = 0u;
            e->metric = newm;
            e->gw = *gw;
            e->tag = tag;
            e->netif = ri->netif;
            e->updated_ms = now;
            r4_install(e);
            g_stats.routes_learned++;
            g_trigger = 1u;
        } else {
            e->updated_ms = now;
        }
        return;
    }
    if (newm >= RIP_INFINITY) {
        return;
    }
    e = r4_alloc();
    if (e == NULL) {
        g_stats.routes_dropped++;
        return;
    }
    e->garbage = 0u;
    e->dst = net;
    e->mask = *mask;
    e->gw = *gw;
    e->netif = ri->netif;
    e->tag = tag;
    e->metric = newm;
    e->updated_ms = now;
    r4_install(e);
    g_stats.routes_learned++;
    g_trigger = 1u;
}

#if ARKTCP_CFG_IP6
/* ---------------------------------------------------------------- */
/* IPv6 路由表                                                       */
/* ---------------------------------------------------------------- */
static rip6_route_t *r6_find(const arktcp_ip6_addr_t *dst, uint8_t plen)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        if (g_r6[i].used && g_r6[i].plen == plen &&
            arktcp_ip6_addr_eq(&g_r6[i].dst, dst)) {
            return &g_r6[i];
        }
    }
    return NULL;
}

static rip6_route_t *r6_alloc(void)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        if (!g_r6[i].used) {
            memset(&g_r6[i], 0, sizeof(g_r6[i]));
            g_r6[i].used = 1u;
            return &g_r6[i];
        }
    }
    return NULL;
}

static void r6_install(rip6_route_t *e)
{
    (void)arktcp_route6_add(&e->dst, e->plen, &e->gw, e->netif);
}

static void r6_uninstall(rip6_route_t *e)
{
    (void)arktcp_route6_del(&e->dst, e->plen);
}

static void r6_learn(const arktcp_ip6_addr_t *prefix, uint8_t plen,
                     const arktcp_ip6_addr_t *gw, uint16_t tag,
                     uint8_t metric, rip_if_t *ri, uint32_t now)
{
    arktcp_ip6_addr_t net;
    rip6_route_t *e;
    uint8_t newm;

    net = *prefix;
    ip6_mask(&net, plen);
    if (r6_is_connected(&net, plen)) {
        return;
    }
    newm = (uint8_t)((metric >= RIP_INFINITY) ? RIP_INFINITY
                                              : (uint8_t)(metric + 1u));

    e = r6_find(&net, plen);
    if (e != NULL) {
        if (newm >= RIP_INFINITY) {
            if (!e->garbage) {
                e->garbage = 1u;
                e->metric = RIP_INFINITY;
                e->garbage_ms = now;
                r6_uninstall(e);
                g_stats.routes_expired++;
                g_trigger = 1u;
            }
            return;
        }
        if (e->garbage || e->metric != newm || !arktcp_ip6_addr_eq(&e->gw, gw) ||
            e->netif != ri->netif) {
            e->garbage = 0u;
            e->metric = newm;
            e->gw = *gw;
            e->tag = tag;
            e->netif = ri->netif;
            e->updated_ms = now;
            r6_install(e);
            g_stats.routes_learned++;
            g_trigger = 1u;
        } else {
            e->updated_ms = now;
        }
        return;
    }
    if (newm >= RIP_INFINITY) {
        return;
    }
    e = r6_alloc();
    if (e == NULL) {
        g_stats.routes_dropped++;
        return;
    }
    e->garbage = 0u;
    e->dst = net;
    e->plen = plen;
    e->gw = *gw;
    e->tag = tag;
    e->metric = newm;
    e->netif = ri->netif;
    e->updated_ms = now;
    r6_install(e);
    g_stats.routes_learned++;
    g_trigger = 1u;
}
#endif /* ARKTCP_CFG_IP6 */

/* ---------------------------------------------------------------- */
/* 报文构造                                                          */
/* ---------------------------------------------------------------- */
static uint16_t r4_put_entry(uint8_t *b, const arktcp_ip4_addr_t *dst,
                             const arktcp_ip4_addr_t *mask,
                             const arktcp_ip4_addr_t *gw, uint16_t tag,
                             uint32_t metric)
{
    b[0] = (uint8_t)(RIP_AFI_IP >> 8);
    b[1] = (uint8_t)RIP_AFI_IP;
    b[2] = (uint8_t)(tag >> 8);
    b[3] = (uint8_t)tag;
    wr32(&b[4], dst->addr);
    wr32(&b[8], mask->addr);
    wr32(&b[12], (gw != NULL) ? gw->addr : 0u);
    wr32(&b[16], metric);
    return (uint16_t)RIP_ENTRY_LEN;
}

static uint16_t r4_put_auth(uint8_t *b, const rip_if_t *ri)
{
    uint8_t i;

    b[0] = (uint8_t)(RIP_AFI_AUTH >> 8);
    b[1] = (uint8_t)RIP_AFI_AUTH;
    b[2] = 0u;
    b[3] = (uint8_t)RIP_AUTH_SIMPLE;
    for (i = 0u; i < 16u; i++) {
        b[4u + i] = (uint8_t)((i < ri->auth_len) ? (uint8_t)ri->auth[i]
                                                : (uint8_t)0u);
    }
    return (uint16_t)RIP_ENTRY_LEN;
}

/* 构造一份完整 IPv4 Response，返回字节数 */
static uint16_t r4_build(rip_if_t *out_if, uint8_t *b, uint16_t cap,
                         const arktcp_ip4_addr_t *from)
{
    uint16_t len = 0u;
    uint8_t entries = 0u;
    uint8_t i;

    ARKTCP_UNUSED(from);
    if (cap < RIP_HDR_LEN + RIP_ENTRY_LEN) {
        return 0u;
    }
    b[0] = (uint8_t)RIP_CMD_RESPONSE;
    b[1] = (uint8_t)RIP_VERSION;
    b[2] = 0u;
    b[3] = 0u;
    len = (uint16_t)RIP_HDR_LEN;

    if (out_if->auth_len > 0u) {
        len = (uint16_t)(len + r4_put_auth(&b[len], out_if));
        entries++;
    }

    /* 直连网段：metric 1；若出口就是该接口，按配置做水平分割/毒性逆转 */
    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_MAX_IF; i++) {
        rip_if_t *ri = &g_rif[i];
        arktcp_netif_t *n = ri->netif;
        arktcp_ip4_addr_t net;
        uint32_t metric = 1u;

        if (!ri->used || n == NULL || n->ip.addr == 0u ||
            n->netmask.addr == 0u) {
            continue;
        }
        if (ri == out_if && out_if->split == ARKTCP_RIP_SPLIT_HORIZON) {
            continue;
        }
        if (ri == out_if && out_if->split == ARKTCP_RIP_SPLIT_POISON) {
            metric = RIP_INFINITY;
        }
        if (entries >= RIP_MAX_ENTRIES ||
            (uint16_t)(len + RIP_ENTRY_LEN) > cap) {
            break;
        }
        net.addr = n->ip.addr & n->netmask.addr;
        len = (uint16_t)(len + r4_put_entry(&b[len], &net, &n->netmask,
                                            NULL, 0u, metric));
        entries++;
    }

    /* 学习到的路由 */
    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        rip4_route_t *e = &g_r4[i];
        uint32_t metric;

        if (!e->used) {
            continue;
        }
        if (entries >= RIP_MAX_ENTRIES ||
            (uint16_t)(len + RIP_ENTRY_LEN) > cap) {
            break;
        }
        if (e->garbage) {
            metric = RIP_INFINITY;
        } else if (e->netif == out_if->netif) {
            if (out_if->split == ARKTCP_RIP_SPLIT_HORIZON) {
                continue;
            }
            metric = (out_if->split == ARKTCP_RIP_SPLIT_POISON)
                         ? RIP_INFINITY
                         : e->metric;
        } else {
            metric = e->metric;
        }
        len = (uint16_t)(len + r4_put_entry(&b[len], &e->dst, &e->mask,
                                            NULL, e->tag, metric));
        entries++;
    }
    return len;
}

#if ARKTCP_CFG_IP6
static uint16_t r6_put_entry(uint8_t *b, const arktcp_ip6_addr_t *prefix,
                             uint8_t plen, uint16_t tag, uint8_t metric)
{
    memcpy(b, prefix->b, 16u);
    b[16] = (uint8_t)(tag >> 8);
    b[17] = (uint8_t)tag;
    b[18] = plen;
    b[19] = metric;
    return (uint16_t)RIP_ENTRY_LEN;
}

static uint16_t r6_build(rip_if_t *out_if, uint8_t *b, uint16_t cap)
{
    uint16_t len;
    uint8_t entries = 0u;
    uint8_t i;

    if (cap < RIP_HDR_LEN + RIP_ENTRY_LEN) {
        return 0u;
    }
    b[0] = (uint8_t)RIP_CMD_RESPONSE;
    b[1] = (uint8_t)RIPNG_VERSION;
    b[2] = 0u;
    b[3] = 0u;
    len = (uint16_t)RIP_HDR_LEN;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_MAX_IF; i++) {
        rip_if_t *ri = &g_rif[i];
        arktcp_netif_t *n = ri->netif;
        uint8_t j;

        if (!ri->used || n == NULL) {
            continue;
        }
        for (j = 0u; j < (uint8_t)ARKTCP_CFG_IP6_ADDRS; j++) {
            const arktcp_netif_ip6_t *e = &n->ip6[j];
            arktcp_ip6_addr_t net;
            uint8_t metric = 1u;

            if (e->state != ARKTCP_NETIF_IP6_PREFERRED ||
                arktcp_ip6_addr_is_linklocal(&e->addr) ||
                e->prefix_len == 0u) {
                continue;
            }
            if (ri == out_if && out_if->split == ARKTCP_RIP_SPLIT_HORIZON) {
                continue;
            }
            if (ri == out_if && out_if->split == ARKTCP_RIP_SPLIT_POISON) {
                metric = RIP_INFINITY;
            }
            if (entries >= RIP_MAX_ENTRIES ||
                (uint16_t)(len + RIP_ENTRY_LEN) > cap) {
                return len;
            }
            net = e->addr;
            ip6_mask(&net, e->prefix_len);
            len = (uint16_t)(len + r6_put_entry(&b[len], &net, e->prefix_len,
                                                0u, metric));
            entries++;
        }
    }

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        rip6_route_t *e = &g_r6[i];
        uint8_t metric;

        if (!e->used) {
            continue;
        }
        if (entries >= RIP_MAX_ENTRIES ||
            (uint16_t)(len + RIP_ENTRY_LEN) > cap) {
            break;
        }
        if (e->garbage) {
            metric = (uint8_t)RIP_INFINITY;
        } else if (e->netif == out_if->netif) {
            if (out_if->split == ARKTCP_RIP_SPLIT_HORIZON) {
                continue;
            }
            metric = (out_if->split == ARKTCP_RIP_SPLIT_POISON)
                         ? (uint8_t)RIP_INFINITY
                         : e->metric;
        } else {
            metric = e->metric;
        }
        len = (uint16_t)(len + r6_put_entry(&b[len], &e->dst, e->plen,
                                            e->tag, metric));
        entries++;
    }
    return len;
}
#endif /* ARKTCP_CFG_IP6 */

/* ---------------------------------------------------------------- */
/* 发送                                                              */
/* ---------------------------------------------------------------- */
static void r4_send(rip_if_t *ri, const arktcp_ip4_addr_t *dst,
                    uint16_t dport)
{
    arktcp_pbuf_t *p;
    uint16_t plen;
    uint16_t ulen;
    uint32_t sum;
    uint16_t csum;
    arktcp_ip4_addr_t src;

    if (!g_started || ri == NULL || ri->netif == NULL || dst == NULL ||
        dport == 0u || ri->netif->ip.addr == 0u) {
        return;
    }
    plen = r4_build(ri, &g_tx_buf[8], (uint16_t)(RIP_MAX_PKT - 8u), dst);
    if (plen == 0u) {
        return;
    }
    ulen = (uint16_t)(plen + 8u);
    src = ri->netif->ip;
    g_tx_buf[0] = (uint8_t)(RIP_PORT_SRC >> 8);
    g_tx_buf[1] = (uint8_t)RIP_PORT_SRC;
    g_tx_buf[2] = (uint8_t)(dport >> 8);
    g_tx_buf[3] = (uint8_t)dport;
    g_tx_buf[4] = (uint8_t)(ulen >> 8);
    g_tx_buf[5] = (uint8_t)ulen;
    g_tx_buf[6] = 0u;
    g_tx_buf[7] = 0u;
    sum = arktcp_csum_pseudo(&src, dst, ARKTCP_IP_PROTO_UDP, ulen);
    csum = arktcp_csum(g_tx_buf, ulen, sum);
    if (csum == 0u) {
        csum = 0xFFFFu;
    }
    g_tx_buf[6] = (uint8_t)(csum >> 8);
    g_tx_buf[7] = (uint8_t)csum;

    p = arktcp_pbuf_alloc_pool_hdr(ARKTCP_IP4_HDR_LEN);
    if (p == NULL) {
        return;
    }
    if (arktcp_pbuf_append(p, g_tx_buf, ulen) != ulen) {
        arktcp_pbuf_free(p);
        return;
    }
    if (arktcp_pbuf_header(p, -ARKTCP_IP4_HDR_LEN) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return;
    }
    if (arktcp_ip4_output(ri->netif, p, &src, dst, ARKTCP_IP_PROTO_UDP,
                          RIP_TTL) == ARKTCP_ERR_OK) {
        g_stats.updates_sent++;
    }
}

#if ARKTCP_CFG_IP6
static void r6_send(rip_if_t *ri, const arktcp_ip6_addr_t *dst,
                    uint16_t dport)
{
    arktcp_pbuf_t *p;
    const arktcp_ip6_addr_t *src;
    uint16_t plen;
    uint16_t ulen;
    uint32_t sum;
    uint16_t csum;

    if (!g_started || ri == NULL || ri->netif == NULL || dst == NULL ||
        dport == 0u) {
        return;
    }
    src = rif_linklocal(ri->netif);
    if (src == NULL) {
        return;
    }
    plen = r6_build(ri, &g_tx_buf[8], (uint16_t)(RIP_MAX_PKT - 8u));
    if (plen == 0u) {
        return;
    }
    ulen = (uint16_t)(plen + 8u);
    g_tx_buf[0] = (uint8_t)(RIPNG_PORT_SRC >> 8);
    g_tx_buf[1] = (uint8_t)RIPNG_PORT_SRC;
    g_tx_buf[2] = (uint8_t)(dport >> 8);
    g_tx_buf[3] = (uint8_t)dport;
    g_tx_buf[4] = (uint8_t)(ulen >> 8);
    g_tx_buf[5] = (uint8_t)ulen;
    g_tx_buf[6] = 0u;
    g_tx_buf[7] = 0u;
    sum = arktcp_ip6_pseudo_sum(src, dst, ulen, ARKTCP_IP6_NEXT_UDP);
    csum = arktcp_csum(g_tx_buf, ulen, sum);
    if (csum == 0u) {
        csum = 0xFFFFu;
    }
    g_tx_buf[6] = (uint8_t)(csum >> 8);
    g_tx_buf[7] = (uint8_t)csum;

    p = arktcp_ip6_pbuf_alloc(ulen);
    if (p == NULL) {
        return;
    }
    memcpy(p->payload + ARKTCP_IP6_HDR_LEN, g_tx_buf, ulen);
    if (arktcp_ip6_output(ri->netif, p, src, dst, ARKTCP_IP6_NEXT_UDP,
                          RIPNG_HOPLIMIT) == ARKTCP_ERR_OK) {
        g_stats.updates_sent++;
    }
}
#endif /* ARKTCP_CFG_IP6 */

static void rip_send_all(void)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_MAX_IF; i++) {
        rip_if_t *ri = &g_rif[i];
        arktcp_ip4_addr_t dst4;

        if (!ri->used) {
            continue;
        }
        dst4.addr = ((uint32_t)rip_mcast4[0] << 24) |
                    ((uint32_t)rip_mcast4[1] << 16) |
                    ((uint32_t)rip_mcast4[2] << 8) | rip_mcast4[3];
        r4_send(ri, &dst4, (uint16_t)ARKTCP_RIP_PORT);
#if ARKTCP_CFG_IP6
        {
            arktcp_ip6_addr_t dst6;
            memcpy(dst6.b, rip_mcast6_raw, 16u);
            r6_send(ri, &dst6, (uint16_t)ARKTCP_RIPNG_PORT);
        }
#endif
    }
    g_last_send_ms = arktcp_port_now_ms();
    g_trigger = 0u;
}

/* ---------------------------------------------------------------- */
/* 接收：IPv4                                                        */
/* ---------------------------------------------------------------- */
static void rip4_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                      const arktcp_ip4_addr_t *addr, uint16_t port)
{
    uint8_t buf[RIP_MAX_PKT];
    uint16_t len;
    uint8_t cmd;
    uint8_t ver;
    uint16_t off;
    rip_if_t *ri;
    uint32_t now;
    int auth_ok;

    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(pcb);

    if (p == NULL) {
        return;
    }
    len = p->tot_len;
    if (len < RIP_HDR_LEN || len > RIP_MAX_PKT) {
        g_stats.bad_packets++;
        arktcp_pbuf_free(p);
        return;
    }
    if (arktcp_pbuf_copy_partial(p, buf, len, 0u) != len) {
        g_stats.bad_packets++;
        arktcp_pbuf_free(p);
        return;
    }
    arktcp_pbuf_free(p);

    cmd = buf[0];
    ver = buf[1];
    if ((cmd != RIP_CMD_REQUEST && cmd != RIP_CMD_RESPONSE) ||
        (ver != RIP_VERSION && ver != 1u)) {
        g_stats.bad_packets++;
        return;
    }
    ri = rif_for_src4(addr);
    if (ri == NULL) {
        g_stats.bad_packets++;
        return;
    }

    if (cmd == RIP_CMD_REQUEST) {
        uint8_t rbuf[RIP_MAX_PKT];
        uint16_t rlen;
        arktcp_pbuf_t *q;
        uint16_t dport = (port == 0u) ? (uint16_t)ARKTCP_RIP_PORT : port;
        uint32_t sum;
        uint16_t csum;
        arktcp_ip4_addr_t dst = *addr;

        g_stats.requests_recv++;
        rlen = r4_build(ri, rbuf, (uint16_t)(sizeof(rbuf) - 8u), addr);
        if (rlen == 0u) {
            return;
        }
        /* 应答必须发往请求方端口；复用 r4_send 的组播格式，这里改为单播 */
        {
            uint16_t ulen = (uint16_t)(rlen + 8u);
            arktcp_ip4_addr_t src = ri->netif->ip;

            if ((uint32_t)ulen + 8u > sizeof(g_tx_buf)) {
                return;
            }
            memcpy(&g_tx_buf[8], rbuf, rlen);
            g_tx_buf[0] = (uint8_t)(RIP_PORT_SRC >> 8);
            g_tx_buf[1] = (uint8_t)RIP_PORT_SRC;
            g_tx_buf[2] = (uint8_t)(dport >> 8);
            g_tx_buf[3] = (uint8_t)dport;
            g_tx_buf[4] = (uint8_t)(ulen >> 8);
            g_tx_buf[5] = (uint8_t)ulen;
            g_tx_buf[6] = 0u;
            g_tx_buf[7] = 0u;
            sum = arktcp_csum_pseudo(&src, &dst, ARKTCP_IP_PROTO_UDP, ulen);
            csum = arktcp_csum(g_tx_buf, ulen, sum);
            if (csum == 0u) {
                csum = 0xFFFFu;
            }
            g_tx_buf[6] = (uint8_t)(csum >> 8);
            g_tx_buf[7] = (uint8_t)csum;
            q = arktcp_pbuf_alloc_pool_hdr(ARKTCP_IP4_HDR_LEN);
            if (q == NULL) {
                return;
            }
            if (arktcp_pbuf_append(q, g_tx_buf, ulen) != ulen ||
                arktcp_pbuf_header(q, -ARKTCP_IP4_HDR_LEN) != ARKTCP_ERR_OK) {
                arktcp_pbuf_free(q);
                return;
            }
            if (arktcp_ip4_output(ri->netif, q, &src, &dst,
                                  ARKTCP_IP_PROTO_UDP, RIP_TTL) ==
                ARKTCP_ERR_OK) {
                g_stats.updates_sent++;
            }
        }
        return;
    }

    /* Response：先处理认证条目（必须是第一条），再逐条学习 */
    g_stats.updates_recv++;
    now = arktcp_port_now_ms();
    off = (uint16_t)RIP_HDR_LEN;
    auth_ok = (ri->auth_len == 0u) ? 1 : 0;
    if (off + RIP_ENTRY_LEN <= len) {
        const uint8_t *b = &buf[off];
        uint16_t afi = (uint16_t)(((uint16_t)b[0] << 8) | b[1]);

        if (afi == RIP_AFI_AUTH) {
            uint16_t type = (uint16_t)(((uint16_t)b[2] << 8) | b[3]);

            if (ri->auth_len > 0u && type == RIP_AUTH_SIMPLE) {
                uint8_t i;
                int ok = 1;
                for (i = 0u; i < 16u; i++) {
                    uint8_t want = (uint8_t)((i < ri->auth_len)
                                              ? (uint8_t)ri->auth[i]
                                              : (uint8_t)0u);
                    if (b[4u + i] != want) {
                        ok = 0;
                        break;
                    }
                }
                auth_ok = ok;
            }
            off = (uint16_t)(off + RIP_ENTRY_LEN);
        }
    }
    if (!auth_ok) {
        g_stats.bad_packets++;
        return;
    }

    while (off + RIP_ENTRY_LEN <= len) {
        const uint8_t *b = &buf[off];
        uint16_t afi = (uint16_t)(((uint16_t)b[0] << 8) | b[1]);
        arktcp_ip4_addr_t dst;
        arktcp_ip4_addr_t mask;
        arktcp_ip4_addr_t gw;
        uint16_t tag;
        uint32_t metric;

        off = (uint16_t)(off + RIP_ENTRY_LEN);
        if (afi == RIP_AFI_AUTH) {
            continue;
        }
        if (afi != RIP_AFI_IP) {
            g_stats.bad_packets++;
            continue;
        }
        tag = (uint16_t)(((uint16_t)b[2] << 8) | b[3]);
        dst.addr = rd32(&b[4]);
        mask.addr = rd32(&b[8]);
        gw.addr = rd32(&b[12]);
        metric = rd32(&b[16]);

        if (metric > RIP_INFINITY) {
            g_stats.bad_packets++;
            continue;
        }
        if (!mask_ok(mask.addr)) {
            g_stats.bad_packets++;
            continue;
        }
        if (gw.addr == 0u) {
            gw = *addr;
        }
        r4_learn(&dst, &mask, &gw, tag, (uint8_t)metric, ri, now);
    }
}

#if ARKTCP_CFG_IP6
/* ---------------------------------------------------------------- */
/* 接收：IPv6                                                        */
/* ---------------------------------------------------------------- */
static void rip6_recv(void *arg, arktcp_udp6_pcb_t *pcb, arktcp_pbuf_t *p,
                      const arktcp_ip6_addr_t *addr, uint16_t port)
{
    uint8_t buf[RIP_MAX_PKT];
    uint16_t len;
    uint8_t cmd;
    uint8_t ver;
    uint16_t off;
    rip_if_t *ri;
    uint32_t now;
    arktcp_ip6_addr_t nexthop;

    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(pcb);

    if (p == NULL) {
        return;
    }
    len = p->tot_len;
    if (len < RIP_HDR_LEN || len > RIP_MAX_PKT) {
        g_stats.bad_packets++;
        arktcp_pbuf_free(p);
        return;
    }
    if (arktcp_pbuf_copy_partial(p, buf, len, 0u) != len) {
        g_stats.bad_packets++;
        arktcp_pbuf_free(p);
        return;
    }
    arktcp_pbuf_free(p);

    cmd = buf[0];
    ver = buf[1];
    if ((cmd != RIP_CMD_REQUEST && cmd != RIP_CMD_RESPONSE) ||
        ver != RIPNG_VERSION) {
        g_stats.bad_packets++;
        return;
    }
    ri = rif_for_src6(addr);
    if (ri == NULL) {
        g_stats.bad_packets++;
        return;
    }

    if (cmd == RIP_CMD_REQUEST) {
        uint8_t rbuf[RIP_MAX_PKT];
        uint16_t rlen;
        uint16_t dport = (port == 0u) ? (uint16_t)ARKTCP_RIPNG_PORT : port;
        const arktcp_ip6_addr_t *src = rif_linklocal(ri->netif);
        arktcp_pbuf_t *q;
        uint16_t ulen;
        uint32_t sum;
        uint16_t csum;
        arktcp_ip6_addr_t dst = *addr;

        g_stats.requests_recv++;
        if (src == NULL) {
            return;
        }
        rlen = r6_build(ri, rbuf, (uint16_t)(sizeof(rbuf) - 8u));
        if (rlen == 0u) {
            return;
        }
        ulen = (uint16_t)(rlen + 8u);
        if ((uint32_t)ulen + 8u > sizeof(g_tx_buf)) {
            return;
        }
        memcpy(&g_tx_buf[8], rbuf, rlen);
        g_tx_buf[0] = (uint8_t)(RIPNG_PORT_SRC >> 8);
        g_tx_buf[1] = (uint8_t)RIPNG_PORT_SRC;
        g_tx_buf[2] = (uint8_t)(dport >> 8);
        g_tx_buf[3] = (uint8_t)dport;
        g_tx_buf[4] = (uint8_t)(ulen >> 8);
        g_tx_buf[5] = (uint8_t)ulen;
        g_tx_buf[6] = 0u;
        g_tx_buf[7] = 0u;
        sum = arktcp_ip6_pseudo_sum(src, &dst, ulen, ARKTCP_IP6_NEXT_UDP);
        csum = arktcp_csum(g_tx_buf, ulen, sum);
        if (csum == 0u) {
            csum = 0xFFFFu;
        }
        g_tx_buf[6] = (uint8_t)(csum >> 8);
        g_tx_buf[7] = (uint8_t)csum;
        q = arktcp_ip6_pbuf_alloc(ulen);
        if (q == NULL) {
            return;
        }
        memcpy(q->payload + ARKTCP_IP6_HDR_LEN, g_tx_buf, ulen);
        if (arktcp_ip6_output(ri->netif, q, src, &dst, ARKTCP_IP6_NEXT_UDP,
                              RIPNG_HOPLIMIT) == ARKTCP_ERR_OK) {
            g_stats.updates_sent++;
        }
        return;
    }

    g_stats.updates_recv++;
    now = arktcp_port_now_ms();
    off = (uint16_t)RIP_HDR_LEN;
    nexthop = *addr;
    while (off + RIP_ENTRY_LEN <= len) {
        const uint8_t *b = &buf[off];
        arktcp_ip6_addr_t prefix;
        uint8_t plen;
        uint8_t metric;
        uint16_t tag;

        off = (uint16_t)(off + RIP_ENTRY_LEN);
        memcpy(prefix.b, b, 16u);
        tag = (uint16_t)(((uint16_t)b[16] << 8) | b[17]);
        plen = b[18];
        metric = b[19];

        if (plen == 0u && metric == 0xFFu) {
            /* 下一跳 RTE */
            if (arktcp_ip6_addr_is_linklocal(&prefix) &&
                !arktcp_ip6_addr_is_unspecified(&prefix)) {
                nexthop = prefix;
            }
            continue;
        }
        if (plen > 128u || metric > RIP_INFINITY) {
            g_stats.bad_packets++;
            continue;
        }
        if (arktcp_ip6_addr_is_linklocal(&prefix) ||
            arktcp_ip6_addr_is_multicast(&prefix)) {
            continue;
        }
        ip6_mask(&prefix, plen);
        r6_learn(&prefix, plen, &nexthop, tag, metric, ri, now);
    }
}
#endif /* ARKTCP_CFG_IP6 */

/* ---------------------------------------------------------------- */
/* 公共接口                                                          */
/* ---------------------------------------------------------------- */
static void rip_clear_routes(void)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        if (g_r4[i].used) {
            r4_uninstall(&g_r4[i]);
        }
    }
    memset(g_r4, 0, sizeof(g_r4));
#if ARKTCP_CFG_IP6
    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        if (g_r6[i].used) {
            r6_uninstall(&g_r6[i]);
        }
    }
    memset(g_r6, 0, sizeof(g_r6));
#endif
}

arktcp_err_t arktcp_rip_init(void)
{
    memset(g_rif, 0, sizeof(g_rif));
    memset(g_r4, 0, sizeof(g_r4));
#if ARKTCP_CFG_IP6
    memset(g_r6, 0, sizeof(g_r6));
#endif
    memset(&g_stats, 0, sizeof(g_stats));
    g_pcb4 = NULL;
#if ARKTCP_CFG_IP6
    g_pcb6 = NULL;
#endif
    g_started = 0u;
    g_trigger = 0u;
    g_last_send_ms = 0u;
    g_next_periodic_ms = 0u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_rip_if_add(arktcp_netif_t *netif, uint8_t split)
{
    rip_if_t *ri;
    uint8_t i;

    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (split == ARKTCP_RIP_SPLIT_DEFAULT || split > ARKTCP_RIP_SPLIT_POISON) {
        split = (uint8_t)ARKTCP_CFG_RIP_SPLIT;
    }
    if (split > ARKTCP_RIP_SPLIT_POISON) {
        split = ARKTCP_RIP_SPLIT_POISON;
    }
    ri = rif_find(netif);
    if (ri == NULL) {
        for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_MAX_IF; i++) {
            if (!g_rif[i].used) {
                ri = &g_rif[i];
                memset(ri, 0, sizeof(*ri));
                ri->used = 1u;
                ri->netif = netif;
                break;
            }
        }
        if (ri == NULL) {
            return ARKTCP_ERR_FULL;
        }
#if ARKTCP_CFG_IGMP
        {
            arktcp_ip4_addr_t g;
            g.addr = ((uint32_t)rip_mcast4[0] << 24) |
                     ((uint32_t)rip_mcast4[1] << 16) |
                     ((uint32_t)rip_mcast4[2] << 8) | rip_mcast4[3];
            (void)arktcp_igmp_join(netif, &g);
        }
#endif
#if ARKTCP_CFG_IP6 && ARKTCP_CFG_MLD
        {
            arktcp_ip6_addr_t g;
            memcpy(g.b, rip_mcast6_raw, 16u);
            (void)arktcp_mld_join(netif, &g);
        }
#endif
    }
    ri->split = split;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_rip_if_del(arktcp_netif_t *netif)
{
    rip_if_t *ri;
    uint8_t i;

    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    ri = rif_find(netif);
    if (ri == NULL) {
        return ARKTCP_ERR_NOTFOUND;
    }
#if ARKTCP_CFG_IGMP
    {
        arktcp_ip4_addr_t g;
        g.addr = ((uint32_t)rip_mcast4[0] << 24) |
                 ((uint32_t)rip_mcast4[1] << 16) |
                 ((uint32_t)rip_mcast4[2] << 8) | rip_mcast4[3];
        (void)arktcp_igmp_leave(netif, &g);
    }
#endif
#if ARKTCP_CFG_IP6 && ARKTCP_CFG_MLD
    {
        arktcp_ip6_addr_t g;
        memcpy(g.b, rip_mcast6_raw, 16u);
        (void)arktcp_mld_leave(netif, &g);
    }
#endif

    /* 撤销经由该网卡学到的路由 */
    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        if (g_r4[i].used && g_r4[i].netif == netif) {
            r4_uninstall(&g_r4[i]);
            memset(&g_r4[i], 0, sizeof(g_r4[i]));
        }
    }
#if ARKTCP_CFG_IP6
    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        if (g_r6[i].used && g_r6[i].netif == netif) {
            r6_uninstall(&g_r6[i]);
            memset(&g_r6[i], 0, sizeof(g_r6[i]));
        }
    }
#endif

    memset(ri, 0, sizeof(*ri));
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_rip_if_set_auth(arktcp_netif_t *netif,
                                    const char *password)
{
    rip_if_t *ri = rif_find(netif);
    uint8_t n = 0u;

    if (ri == NULL) {
        return ARKTCP_ERR_NOTFOUND;
    }
    memset(ri->auth, 0, sizeof(ri->auth));
    ri->auth_len = 0u;
    if (password == NULL || password[0] == '\0') {
        return ARKTCP_ERR_OK;
    }
    while (password[n] != '\0' && n < 16u) {
        ri->auth[n] = password[n];
        n++;
    }
    ri->auth_len = n;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_rip_start(void)
{
    if (g_started) {
        return ARKTCP_ERR_OK;
    }
    if (g_pcb4 == NULL) {
        g_pcb4 = arktcp_udp_new();
        if (g_pcb4 == NULL) {
            return ARKTCP_ERR_MEM;
        }
        if (arktcp_udp_bind(g_pcb4, NULL, (uint16_t)ARKTCP_RIP_PORT) !=
            ARKTCP_ERR_OK) {
            arktcp_udp_remove(g_pcb4);
            g_pcb4 = NULL;
            return ARKTCP_ERR_USE;
        }
        arktcp_udp_recv(g_pcb4, rip4_recv, NULL);
    }
#if ARKTCP_CFG_IP6
    if (g_pcb6 == NULL) {
        g_pcb6 = arktcp_udp6_new();
        if (g_pcb6 != NULL &&
            arktcp_udp6_bind(g_pcb6, NULL, (uint16_t)ARKTCP_RIPNG_PORT) ==
                ARKTCP_ERR_OK) {
            arktcp_udp6_recv(g_pcb6, rip6_recv, NULL);
        } else {
            if (g_pcb6 != NULL) {
                arktcp_udp6_remove(g_pcb6);
            }
            g_pcb6 = NULL;
        }
    }
#endif
    g_started = 1u;
    g_trigger = 0u;
    g_last_send_ms = (uint32_t)(arktcp_port_now_ms() -
                                ARKTCP_CFG_RIP_TRIGGER_MS);
    g_next_periodic_ms = (uint32_t)(arktcp_port_now_ms() + 5000u);
    return ARKTCP_ERR_OK;
}

void arktcp_rip_stop(void)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_MAX_IF; i++) {
        if (!g_rif[i].used) {
            continue;
        }
#if ARKTCP_CFG_IGMP
        {
            arktcp_ip4_addr_t g;
            g.addr = ((uint32_t)rip_mcast4[0] << 24) |
                     ((uint32_t)rip_mcast4[1] << 16) |
                     ((uint32_t)rip_mcast4[2] << 8) | rip_mcast4[3];
            (void)arktcp_igmp_leave(g_rif[i].netif, &g);
        }
#endif
#if ARKTCP_CFG_IP6 && ARKTCP_CFG_MLD
        {
            arktcp_ip6_addr_t g;
            memcpy(g.b, rip_mcast6_raw, 16u);
            (void)arktcp_mld_leave(g_rif[i].netif, &g);
        }
#endif
        memset(&g_rif[i], 0, sizeof(g_rif[i]));
    }
    rip_clear_routes();
    if (g_pcb4 != NULL) {
        arktcp_udp_remove(g_pcb4);
        g_pcb4 = NULL;
    }
#if ARKTCP_CFG_IP6
    if (g_pcb6 != NULL) {
        arktcp_udp6_remove(g_pcb6);
        g_pcb6 = NULL;
    }
#endif
    g_started = 0u;
    g_trigger = 0u;
}

int arktcp_rip_running(void)
{
    return g_started ? 1 : 0;
}

void arktcp_rip_trigger(void)
{
    g_trigger = 1u;
}

void arktcp_rip_tmr(uint32_t now_ms)
{
    uint8_t i;
    int changed = 0;

    if (!g_started) {
        return;
    }

    /* 1) 路由超时与垃圾回收 */
    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        rip4_route_t *e = &g_r4[i];

        if (!e->used) {
            continue;
        }
        if (!e->garbage &&
            (int32_t)(now_ms - e->updated_ms) >=
                (int32_t)ARKTCP_CFG_RIP_TIMEOUT_MS) {
            e->garbage = 1u;
            e->metric = RIP_INFINITY;
            e->garbage_ms = now_ms;
            r4_uninstall(e);
            g_stats.routes_expired++;
            changed = 1;
        } else if (e->garbage &&
                   (int32_t)(now_ms - e->garbage_ms) >=
                       (int32_t)ARKTCP_CFG_RIP_GARBAGE_MS) {
            memset(e, 0, sizeof(*e));
            changed = 1;
        }
    }
#if ARKTCP_CFG_IP6
    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        rip6_route_t *e = &g_r6[i];

        if (!e->used) {
            continue;
        }
        if (!e->garbage &&
            (int32_t)(now_ms - e->updated_ms) >=
                (int32_t)ARKTCP_CFG_RIP_TIMEOUT_MS) {
            e->garbage = 1u;
            e->metric = RIP_INFINITY;
            e->garbage_ms = now_ms;
            r6_uninstall(e);
            g_stats.routes_expired++;
            changed = 1;
        } else if (e->garbage &&
                   (int32_t)(now_ms - e->garbage_ms) >=
                       (int32_t)ARKTCP_CFG_RIP_GARBAGE_MS) {
            memset(e, 0, sizeof(*e));
            changed = 1;
        }
    }
#endif
    if (changed) {
        g_trigger = 1u;
    }

    /* 2) 周期更新 */
    if ((int32_t)(now_ms - g_next_periodic_ms) >= 0) {
        g_next_periodic_ms = (uint32_t)(now_ms + ARKTCP_CFG_RIP_UPDATE_MS);
        rip_send_all();
    }

    /* 3) 触发更新（受最小间隔限制） */
    if (g_trigger &&
        (int32_t)(now_ms - g_last_send_ms) >=
            (int32_t)ARKTCP_CFG_RIP_TRIGGER_MS) {
        rip_send_all();
    }
}

uint8_t arktcp_rip_route_count(void)
{
    uint8_t i;
    uint8_t n = 0u;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        if (g_r4[i].used) {
            n++;
        }
    }
#if ARKTCP_CFG_IP6
    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_ROUTES; i++) {
        if (g_r6[i].used) {
            n++;
        }
    }
#endif
    return n;
}

uint8_t arktcp_rip_if_count(void)
{
    uint8_t i;
    uint8_t n = 0u;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_RIP_MAX_IF; i++) {
        if (g_rif[i].used) {
            n++;
        }
    }
    return n;
}

void arktcp_rip_stats(arktcp_rip_stats_t *out)
{
    if (out != NULL) {
        *out = g_stats;
    }
}

void arktcp_rip_reset_stats(void)
{
    memset(&g_stats, 0, sizeof(g_stats));
}

#endif /* ARKTCP_CFG_RIP */

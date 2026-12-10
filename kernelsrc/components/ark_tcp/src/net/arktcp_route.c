/**
* @file arktcp_route.c
* @brief 静态路由表（IPv4 / IPv6），最长前缀匹配。
*/
#include "arktcp_priv.h"
#include "arktcp_route.h"
#include "arktcp_ip4.h"
#if ARKTCP_CFG_IP6
#include "arktcp_ip6.h"
#endif

#include <string.h>

#if ARKTCP_CFG_ROUTE

#if (ARKTCP_CFG_ROUTE4_MAX) < 1
#error "ARKTCP_CFG_ROUTE4_MAX must be >= 1"
#endif

typedef struct {
    arktcp_ip4_addr_t dst;
    arktcp_ip4_addr_t mask;
    arktcp_ip4_addr_t gw;      /**< 0 = 直连（下一跳即目的地址） */
    arktcp_netif_t *netif;
    uint8_t used;
} route4_entry_t;

static route4_entry_t g_r4[ARKTCP_CFG_ROUTE4_MAX];

/* 掩码必须是「高 n 位全 1、其余全 0」的连续前缀 */
static int r4_mask_ok(uint32_t m)
{
    uint32_t inv = ~m;

    return ((inv + 1u) & inv) == 0u ? 1 : 0;
}

static int r4_prefix_len(uint32_t m)
{
    int n = 0;

    while (n < 32 && (m & 0x80000000u) != 0u) {
        n++;
        m <<= 1;
    }
    return n;
}

arktcp_err_t arktcp_route4_add(const arktcp_ip4_addr_t *dst,
                               const arktcp_ip4_addr_t *mask,
                               const arktcp_ip4_addr_t *gw,
                               arktcp_netif_t *netif)
{
    uint32_t gwa;
    int i;
    int slot = -1;

    if (dst == NULL || mask == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (!r4_mask_ok(mask->addr)) {
        return ARKTCP_ERR_VAL;
    }
    gwa = (gw != NULL) ? gw->addr : 0u;
    if (netif == NULL) {
        arktcp_ip4_addr_t hop;
        if (gwa == 0u) {
            return ARKTCP_ERR_VAL;   /* 网关和网卡至少给一个 */
        }
        hop.addr = gwa;
        netif = arktcp_netif_route(&hop, NULL);
        if (netif == NULL) {
            return ARKTCP_ERR_RTE;
        }
    }
    for (i = 0; i < (int)ARKTCP_CFG_ROUTE4_MAX; i++) {
        if (g_r4[i].used && g_r4[i].dst.addr == (dst->addr & mask->addr) &&
            g_r4[i].mask.addr == mask->addr) {
            slot = i;
            break;
        }
        if (!g_r4[i].used && slot < 0) {
            slot = i;
        }
    }
    if (slot < 0) {
        return ARKTCP_ERR_MEM;
    }
    g_r4[slot].dst.addr = dst->addr & mask->addr;
    g_r4[slot].mask = *mask;
    g_r4[slot].gw.addr = gwa;
    g_r4[slot].netif = netif;
    g_r4[slot].used = 1;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_route4_del(const arktcp_ip4_addr_t *dst,
                               const arktcp_ip4_addr_t *mask)
{
    int i;

    if (dst == NULL || mask == NULL) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < (int)ARKTCP_CFG_ROUTE4_MAX; i++) {
        if (g_r4[i].used && g_r4[i].mask.addr == mask->addr &&
            g_r4[i].dst.addr == (dst->addr & mask->addr)) {
            memset(&g_r4[i], 0, sizeof(g_r4[i]));
            return ARKTCP_ERR_OK;
        }
    }
    return ARKTCP_ERR_NOTFOUND;
}

void arktcp_route4_clear(void)
{
    memset(g_r4, 0, sizeof(g_r4));
}

uint8_t arktcp_route4_count(void)
{
    uint8_t i;
    uint8_t n = 0;

    for (i = 0; i < (uint8_t)ARKTCP_CFG_ROUTE4_MAX; i++) {
        if (g_r4[i].used) {
            n++;
        }
    }
    return n;
}

arktcp_netif_t *arktcp_route4_lookup(const arktcp_ip4_addr_t *dst,
                                     arktcp_ip4_addr_t *nexthop)
{
    int best = -1;
    int best_len = -1;
    int i;

    if (dst == NULL) {
        return NULL;
    }
    for (i = 0; i < (int)ARKTCP_CFG_ROUTE4_MAX; i++) {
        int len;

        if (!g_r4[i].used) {
            continue;
        }
        if ((dst->addr & g_r4[i].mask.addr) != g_r4[i].dst.addr) {
            continue;
        }
        len = r4_prefix_len(g_r4[i].mask.addr);
        if (len > best_len) {
            best_len = len;
            best = i;
        }
    }
    if (best < 0) {
        return NULL;
    }
    if (nexthop != NULL) {
        nexthop->addr = (g_r4[best].gw.addr != 0u) ? g_r4[best].gw.addr
                                                   : dst->addr;
    }
    return g_r4[best].netif;
}

#if ARKTCP_CFG_IP6

#if (ARKTCP_CFG_ROUTE6_MAX) < 1
#error "ARKTCP_CFG_ROUTE6_MAX must be >= 1"
#endif

typedef struct {
    arktcp_ip6_addr_t dst;
    arktcp_ip6_addr_t gw;      /**< 未指定地址 = 直连 */
    uint8_t prefix_len;
    arktcp_netif_t *netif;
    uint8_t used;
} route6_entry_t;

static route6_entry_t g_r6[ARKTCP_CFG_ROUTE6_MAX];

arktcp_err_t arktcp_route6_add(const arktcp_ip6_addr_t *dst,
                               uint8_t prefix_len,
                               const arktcp_ip6_addr_t *gw,
                               arktcp_netif_t *netif)
{
    int i;
    int slot = -1;

    if (dst == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (prefix_len > 128u) {
        return ARKTCP_ERR_VAL;
    }
    if (netif == NULL) {
        if (gw == NULL || arktcp_ip6_addr_is_unspecified(gw)) {
            return ARKTCP_ERR_VAL;
        }
        netif = arktcp_ip6_route(gw, NULL);
        if (netif == NULL) {
            return ARKTCP_ERR_RTE;
        }
    }
    for (i = 0; i < (int)ARKTCP_CFG_ROUTE6_MAX; i++) {
        if (g_r6[i].used && g_r6[i].prefix_len == prefix_len &&
            arktcp_ip6_prefix_match(&g_r6[i].dst, dst, prefix_len)) {
            slot = i;
            break;
        }
        if (!g_r6[i].used && slot < 0) {
            slot = i;
        }
    }
    if (slot < 0) {
        return ARKTCP_ERR_MEM;
    }
    /* 保存时按前缀清零，保证同一前缀的键唯一 */
    {
        uint8_t b;
        arktcp_ip6_addr_t norm = *dst;
        uint8_t full = (uint8_t)(prefix_len / 8u);
        uint8_t rem = (uint8_t)(prefix_len % 8u);
        for (b = full; b < 16u; b++) {
            norm.b[b] = 0u;
        }
        if (rem != 0u && full < 16u) {
            norm.b[full] &= (uint8_t)(0xFFu << (8u - rem));
        }
        g_r6[slot].dst = norm;
    }
    g_r6[slot].prefix_len = prefix_len;
    if (gw != NULL) {
        g_r6[slot].gw = *gw;
    } else {
        memset(&g_r6[slot].gw, 0, sizeof(g_r6[slot].gw));
    }
    g_r6[slot].netif = netif;
    g_r6[slot].used = 1;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_route6_del(const arktcp_ip6_addr_t *dst,
                               uint8_t prefix_len)
{
    int i;

    if (dst == NULL || prefix_len > 128u) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < (int)ARKTCP_CFG_ROUTE6_MAX; i++) {
        if (g_r6[i].used && g_r6[i].prefix_len == prefix_len &&
            arktcp_ip6_prefix_match(&g_r6[i].dst, dst, prefix_len)) {
            memset(&g_r6[i], 0, sizeof(g_r6[i]));
            return ARKTCP_ERR_OK;
        }
    }
    return ARKTCP_ERR_NOTFOUND;
}

void arktcp_route6_clear(void)
{
    memset(g_r6, 0, sizeof(g_r6));
}

uint8_t arktcp_route6_count(void)
{
    uint8_t i;
    uint8_t n = 0;

    for (i = 0; i < (uint8_t)ARKTCP_CFG_ROUTE6_MAX; i++) {
        if (g_r6[i].used) {
            n++;
        }
    }
    return n;
}

arktcp_netif_t *arktcp_route6_lookup(const arktcp_ip6_addr_t *dst,
                                     arktcp_ip6_addr_t *gw)
{
    int best = -1;
    int best_len = -1;
    int i;

    if (dst == NULL) {
        return NULL;
    }
    for (i = 0; i < (int)ARKTCP_CFG_ROUTE6_MAX; i++) {
        if (!g_r6[i].used) {
            continue;
        }
        if (!arktcp_ip6_prefix_match(&g_r6[i].dst, dst, g_r6[i].prefix_len)) {
            continue;
        }
        if ((int)g_r6[i].prefix_len > best_len) {
            best_len = (int)g_r6[i].prefix_len;
            best = i;
        }
    }
    if (best < 0) {
        return NULL;
    }
    if (gw != NULL) {
        *gw = arktcp_ip6_addr_is_unspecified(&g_r6[best].gw) ? *dst
                                                             : g_r6[best].gw;
    }
    return g_r6[best].netif;
}

#endif /* ARKTCP_CFG_IP6 */

#else /* !ARKTCP_CFG_ROUTE */

typedef int arktcp_route_disabled_t;

#endif /* ARKTCP_CFG_ROUTE */

/**
* @file arktcp_mroute6.c
* @brief IPv6 静态组播路由表（(S,G) / (*,G)）。
*/
#include "arktcp_priv.h"
#include "arktcp_ip6.h"
#include "arktcp_mroute6.h"

#include <string.h>

#if ARKTCP_CFG_IP6 && ARKTCP_CFG_MROUTE6

#if (ARKTCP_CFG_MROUTE6_MAX) < 1
#error "ARKTCP_CFG_MROUTE6_MAX must be >= 1"
#endif

typedef struct {
    arktcp_ip6_addr_t group;
    arktcp_ip6_addr_t source;   /**< 全零 = 任意源 (*,G) */
    arktcp_netif_t *iif;        /**< NULL = 任意入接口 */
    uint8_t used;
} mroute6_entry_t;

static mroute6_entry_t g_mr6[ARKTCP_CFG_MROUTE6_MAX];

static const arktcp_ip6_addr_t g_src_any;

static int mr6_src_match(const arktcp_ip6_addr_t *a,
                         const arktcp_ip6_addr_t *b)
{
    return arktcp_ip6_addr_eq(a, b);
}

arktcp_err_t arktcp_mroute6_add(const arktcp_ip6_addr_t *group,
                                const arktcp_ip6_addr_t *source,
                                arktcp_netif_t *iif)
{
    uint8_t i;
    int slot = -1;

    if (group == NULL || !arktcp_ip6_addr_is_multicast(group)) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_MROUTE6_MAX; i++) {
        if (!g_mr6[i].used) {
            if (slot < 0) {
                slot = (int)i;
            }
            continue;
        }
        if (arktcp_ip6_addr_eq(&g_mr6[i].group, group) &&
            mr6_src_match(&g_mr6[i].source,
                          source != NULL ? source : &g_src_any) &&
            g_mr6[i].iif == iif) {
            return ARKTCP_ERR_USE;
        }
    }
    if (slot < 0) {
        return ARKTCP_ERR_MEM;
    }
    g_mr6[slot].group = *group;
    if (source != NULL) {
        g_mr6[slot].source = *source;
    } else {
        memset(&g_mr6[slot].source, 0, sizeof(g_mr6[slot].source));
    }
    g_mr6[slot].iif = iif;
    g_mr6[slot].used = 1u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_mroute6_del(const arktcp_ip6_addr_t *group,
                                const arktcp_ip6_addr_t *source)
{
    const arktcp_ip6_addr_t *want;
    uint8_t i;
    int removed = 0;

    if (group == NULL) {
        return ARKTCP_ERR_VAL;
    }
    want = source != NULL ? source : &g_src_any;
    for (i = 0; i < ARKTCP_CFG_MROUTE6_MAX; i++) {
        if (g_mr6[i].used && arktcp_ip6_addr_eq(&g_mr6[i].group, group) &&
            mr6_src_match(&g_mr6[i].source, want)) {
            g_mr6[i].used = 0u;
            removed = 1;
        }
    }
    return removed ? ARKTCP_ERR_OK : ARKTCP_ERR_VAL;
}

void arktcp_mroute6_clear(void)
{
    memset(g_mr6, 0, sizeof(g_mr6));
}

uint8_t arktcp_mroute6_count(void)
{
    uint8_t i;
    uint8_t n = 0u;

    for (i = 0; i < ARKTCP_CFG_MROUTE6_MAX; i++) {
        if (g_mr6[i].used) {
            n++;
        }
    }
    return n;
}

int arktcp_mroute6_accept(const arktcp_ip6_addr_t *group,
                          const arktcp_ip6_addr_t *source,
                          const arktcp_netif_t *ingress)
{
    const arktcp_ip6_addr_t *s = source != NULL ? source : &g_src_any;
    int any_src = 0;    /* (*,G) 命中兜底 */
    uint8_t i;

    if (group == NULL) {
        return 0;
    }
    for (i = 0; i < ARKTCP_CFG_MROUTE6_MAX; i++) {
        if (!g_mr6[i].used || !arktcp_ip6_addr_eq(&g_mr6[i].group, group)) {
            continue;
        }
        if (g_mr6[i].iif != NULL && g_mr6[i].iif != ingress) {
            continue;   /* 入接口不匹配 */
        }
        if (!arktcp_ip6_addr_eq(&g_mr6[i].source, &g_src_any) &&
            mr6_src_match(&g_mr6[i].source, s)) {
            return 1;   /* 精确 (S,G) */
        }
        if (arktcp_ip6_addr_eq(&g_mr6[i].source, &g_src_any)) {
            any_src = 1;
        }
    }
    return any_src;
}

#endif /* IP6 && MROUTE6 */

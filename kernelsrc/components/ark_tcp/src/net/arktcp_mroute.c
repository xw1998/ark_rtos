/**
* @file arktcp_mroute.c
* @brief IPv4 静态组播路由表（(S,G) / (*,G)）。
*/
#include "arktcp_priv.h"
#include "arktcp_mroute.h"

#include <string.h>

#if ARKTCP_CFG_MROUTE

#if (ARKTCP_CFG_MROUTE_MAX) < 1
#error "ARKTCP_CFG_MROUTE_MAX must be >= 1"
#endif

typedef struct {
    arktcp_ip4_addr_t group;
    arktcp_ip4_addr_t source;   /**< 0 = 任意源 (*,G) */
    arktcp_netif_t *iif;        /**< NULL = 任意入接口 */
    uint8_t used;
} mroute4_entry_t;

static mroute4_entry_t g_mr[ARKTCP_CFG_MROUTE_MAX];

static uint32_t mr_src(const arktcp_ip4_addr_t *source)
{
    return (source != NULL) ? source->addr : 0u;
}

arktcp_err_t arktcp_mroute4_add(const arktcp_ip4_addr_t *group,
                                const arktcp_ip4_addr_t *source,
                                arktcp_netif_t *iif)
{
    uint32_t sa;
    uint8_t i;
    int slot = -1;

    if (group == NULL || !arktcp_ip4_addr_is_multicast(group)) {
        return ARKTCP_ERR_VAL;
    }
    sa = mr_src(source);
    for (i = 0; i < ARKTCP_CFG_MROUTE_MAX; i++) {
        if (!g_mr[i].used) {
            if (slot < 0) {
                slot = (int)i;
            }
            continue;
        }
        if (g_mr[i].group.addr == group->addr &&
            g_mr[i].source.addr == sa && g_mr[i].iif == iif) {
            return ARKTCP_ERR_USE;
        }
    }
    if (slot < 0) {
        return ARKTCP_ERR_MEM;
    }
    g_mr[slot].group = *group;
    g_mr[slot].source.addr = sa;
    g_mr[slot].iif = iif;
    g_mr[slot].used = 1u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_mroute4_del(const arktcp_ip4_addr_t *group,
                                const arktcp_ip4_addr_t *source)
{
    uint32_t sa;
    uint8_t i;
    int removed = 0;

    if (group == NULL) {
        return ARKTCP_ERR_VAL;
    }
    sa = mr_src(source);
    for (i = 0; i < ARKTCP_CFG_MROUTE_MAX; i++) {
        if (g_mr[i].used && g_mr[i].group.addr == group->addr &&
            g_mr[i].source.addr == sa) {
            g_mr[i].used = 0u;
            removed = 1;
        }
    }
    return removed ? ARKTCP_ERR_OK : ARKTCP_ERR_VAL;
}

void arktcp_mroute4_clear(void)
{
    memset(g_mr, 0, sizeof(g_mr));
}

uint8_t arktcp_mroute4_count(void)
{
    uint8_t i;
    uint8_t n = 0u;

    for (i = 0; i < ARKTCP_CFG_MROUTE_MAX; i++) {
        if (g_mr[i].used) {
            n++;
        }
    }
    return n;
}

int arktcp_mroute4_accept(const arktcp_ip4_addr_t *group,
                          const arktcp_ip4_addr_t *source,
                          const arktcp_netif_t *ingress)
{
    uint32_t sa = mr_src(source);
    int any_src = 0;    /* (*,G) 命中兜底 */
    uint8_t i;

    if (group == NULL) {
        return 0;
    }
    for (i = 0; i < ARKTCP_CFG_MROUTE_MAX; i++) {
        if (!g_mr[i].used || g_mr[i].group.addr != group->addr) {
            continue;
        }
        if (g_mr[i].iif != NULL && g_mr[i].iif != ingress) {
            continue;   /* 入接口不匹配 */
        }
        if (g_mr[i].source.addr == sa && sa != 0u) {
            return 1;   /* 精确 (S,G) */
        }
        if (g_mr[i].source.addr == 0u) {
            any_src = 1;
        }
    }
    return any_src;
}

#endif /* ARKTCP_CFG_MROUTE */

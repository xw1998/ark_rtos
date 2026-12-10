/**
* @file arktcp_filter.c
* @brief 入口/出口报文过滤钩子（ACL 挂载点）。
*/
#include "arktcp_priv.h"
#include "arktcp_filter.h"

#if ARKTCP_CFG_FILTER

#if (ARKTCP_CFG_FILTER_HOOKS) < 1
#error "ARKTCP_CFG_FILTER_HOOKS must be >= 1"
#endif

typedef struct {
    arktcp_filter_fn fn;
    void *arg;
} filter_hook_t;

static filter_hook_t g_hooks[ARKTCP_CFG_FILTER_HOOKS];
static uint8_t g_hook_count;

arktcp_err_t arktcp_filter_add(arktcp_filter_fn fn, void *arg)
{
    if (fn == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (g_hook_count >= (uint8_t)ARKTCP_CFG_FILTER_HOOKS) {
        return ARKTCP_ERR_MEM;
    }
    g_hooks[g_hook_count].fn = fn;
    g_hooks[g_hook_count].arg = arg;
    g_hook_count++;
    return ARKTCP_ERR_OK;
}

void arktcp_filter_clear(void)
{
    uint8_t i;

    for (i = 0; i < (uint8_t)ARKTCP_CFG_FILTER_HOOKS; i++) {
        g_hooks[i].fn = NULL;
        g_hooks[i].arg = NULL;
    }
    g_hook_count = 0;
}

uint8_t arktcp_filter_count(void)
{
    return g_hook_count;
}

int arktcp_filter_run(arktcp_netif_t *netif, arktcp_pbuf_t *p, uint8_t dir)
{
    uint8_t i;

    if (netif == NULL || p == NULL || g_hook_count == 0u) {
        return 1;
    }
    for (i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].fn == NULL) {
            continue;
        }
        if (g_hooks[i].fn(g_hooks[i].arg, netif, p, dir) == 0) {
            if (dir == ARKTCP_FILTER_IN) {
                netif->stats.rx_filtered++;
            } else {
                netif->stats.tx_filtered++;
            }
            return 0;
        }
    }
    return 1;
}

#endif /* ARKTCP_CFG_FILTER */

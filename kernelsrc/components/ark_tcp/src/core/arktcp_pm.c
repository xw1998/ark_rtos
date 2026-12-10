/**
* @file arktcp_pm.c
* @brief 低功耗辅助实现。
*/
#include "arktcp.h"
#include "arktcp_pm.h"
#include "arktcp_netif.h"
#include "arktcp_cfg.h"

#if ARKTCP_CFG_PM

/* 由 arktcp_init.c 提供：距下一次节拍边界的时间。 */
extern uint32_t arktcp_tmr_remaining_ms(void);

static arktcp_pm_idle_fn g_idle_fn;
static void *g_idle_arg;
static uint32_t g_idle_count;

int arktcp_pm_pending(void)
{
    arktcp_netif_t *n;

    for (n = arktcp_netif_list(); n != NULL; n = n->next) {
#if ARKTCP_CFG_TX_QUEUE_LEN > 0
        if (n->txq_len > 0u) {
            return 1;
        }
#endif
    }
    return 0;
}

uint32_t arktcp_pm_next_timeout_ms(void)
{
    if (arktcp_pm_pending()) {
        return 0u;
    }
    return arktcp_tmr_remaining_ms();
}

void arktcp_pm_set_idle_cb(arktcp_pm_idle_fn fn, void *arg)
{
    g_idle_fn = fn;
    g_idle_arg = arg;
}

uint32_t arktcp_pm_idle(void)
{
    uint32_t ms = arktcp_pm_next_timeout_ms();

    g_idle_count++;
    if (g_idle_fn != NULL) {
        g_idle_fn(ms, g_idle_arg);
    }
    return ms;
}

uint32_t arktcp_pm_idle_count(void)
{
    return g_idle_count;
}

#endif /* ARKTCP_CFG_PM */

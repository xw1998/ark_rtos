/**
* @file arktcp_autoip.h
* @brief IPv4 链路本地地址自动配置（AutoIP，RFC 3927，169.254.0.0/16）。
*
* 设计要点：
*   - 选地址与地址冲突检测全部基于 ARP 探测：探测报文的发送方地址为
*     0.0.0.0（RFC 3927 要求），目标是候选地址；收到「别人声称自己是这个
*     候选地址」或「别人也在探测这个候选地址」的 ARP 即判定冲突并重选。
*   - 只有静态表项（`ARKTCP_CFG_AUTOIP_MAX`），无动态内存、无锁；
*     所有动作由 `arktcp_tmr()` 驱动，不需要额外任务。
*   - 绑定成功后把地址写进 netif（掩码 255.255.0.0、网关 0.0.0.0），并广播
*     `ARKTCP_CFG_AUTOIP_ANNOUNCE_NUM` 次免费 ARP 做上线通告。
*   - 冲突次数按 RFC 3927 限速：`RATE_LIMIT_INTERVAL` 内超过
*     `MAX_CONFLICTS` 次则退避一个 `RATE_LIMIT_INTERVAL` 再继续。
*   - 开关 `ARKTCP_CFG_AUTOIP`（默认 1）；关闭后接口退化为空实现。
*/
#ifndef ARKTCP_AUTOIP_H
#define ARKTCP_AUTOIP_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 回调事件 */
#define ARKTCP_AUTOIP_EVENT_BOUND    1u  /**< 地址已分配并通告完毕 */
#define ARKTCP_AUTOIP_EVENT_CONFLICT 2u  /**< 检测到冲突，正在重新选地址 */

/** 事件回调。addr 为当前候选/已绑定地址（CONFLICT 时为被抢占的地址）。 */
typedef void (*arktcp_autoip_cb)(arktcp_netif_t *netif,
                                 const arktcp_ip4_addr_t *addr,
                                 uint8_t event);

#if ARKTCP_CFG_AUTOIP

/** 启动 AutoIP：异步选地址（探测 → 通告 → 绑定）。重复调用保持原状态。 */
arktcp_err_t arktcp_autoip_start(arktcp_netif_t *netif);

/** 停止并释放：清掉表项；若 netif 当前地址是 AutoIP 分配的，则同时清地址。 */
void arktcp_autoip_stop(arktcp_netif_t *netif);

/** 当前候选/已绑定地址；未启动或尚未选中返回 NULL。 */
const arktcp_ip4_addr_t *arktcp_autoip_addr(arktcp_netif_t *netif);

/** 注册全局事件回调（NULL 取消）。 */
void arktcp_autoip_set_cb(arktcp_autoip_cb cb);

/** 周期处理（由 arktcp_tmr() 调用）。 */
void arktcp_autoip_tmr(uint32_t now_ms);

/** ARP 输入钩子（由 ARP 层调用）：用于冲突检测。 */
void arktcp_autoip_arp_seen(arktcp_netif_t *netif, uint16_t op,
                            const arktcp_ip4_addr_t *sender,
                            const uint8_t *sender_mac,
                            const arktcp_ip4_addr_t *target);

/** 清空所有表项（测试/重置用）。 */
void arktcp_autoip_reset(void);

#else /* !ARKTCP_CFG_AUTOIP */

static inline arktcp_err_t arktcp_autoip_start(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline void arktcp_autoip_stop(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
}

static inline const arktcp_ip4_addr_t *arktcp_autoip_addr(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return NULL;
}

static inline void arktcp_autoip_set_cb(arktcp_autoip_cb cb)
{
    ARKTCP_UNUSED(cb);
}

static inline void arktcp_autoip_tmr(uint32_t now_ms)
{
    ARKTCP_UNUSED(now_ms);
}

static inline void arktcp_autoip_arp_seen(arktcp_netif_t *netif, uint16_t op,
                                          const arktcp_ip4_addr_t *sender,
                                          const uint8_t *sender_mac,
                                          const arktcp_ip4_addr_t *target)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(op);
    ARKTCP_UNUSED(sender);
    ARKTCP_UNUSED(sender_mac);
    ARKTCP_UNUSED(target);
}

static inline void arktcp_autoip_reset(void)
{
}

#endif /* ARKTCP_CFG_AUTOIP */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_AUTOIP_H */

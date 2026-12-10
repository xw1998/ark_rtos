/**
* @file arktcp_route.h
* @brief 静态路由表（IPv4 / IPv6），按最长前缀匹配选择出口网卡与下一跳。
*
* 设计要点：
*   - 表项在编译期定长（`ARKTCP_CFG_ROUTE4_MAX` / `ARKTCP_CFG_ROUTE6_MAX`），
*     无动态内存；添加时即绑定出口网卡，查表不依赖网卡状态，行为可预期。
*   - 查找顺序：静态表最长前缀 → 直连网段 → 默认网关（原行为）。静态表因此
*     可以覆盖“多网卡各自一个默认网关”这种粗粒度选路。
*   - 同一 `(目的, 掩码/前缀长度)` 重复添加视为替换；掩码/前缀必须合法。
*   - 路由表不会自动老化，必须显式 add/del；`arktcp_route_clear()` 清空全部。
*   - 开关 `ARKTCP_CFG_ROUTE`（默认 1）；关闭后所有接口退化为「直连 + 默认
*     网关」，与原行为一致。
*/
#ifndef ARKTCP_ROUTE_H
#define ARKTCP_ROUTE_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#if ARKTCP_CFG_ROUTE

arktcp_err_t arktcp_route4_add(const arktcp_ip4_addr_t *dst,
                               const arktcp_ip4_addr_t *mask,
                               const arktcp_ip4_addr_t *gw,
                               arktcp_netif_t *netif);
arktcp_err_t arktcp_route4_del(const arktcp_ip4_addr_t *dst,
                               const arktcp_ip4_addr_t *mask);
void arktcp_route4_clear(void);
uint8_t arktcp_route4_count(void);

/** 按目的地址查表（最长前缀）。命中返回出口网卡并把下一跳写入 nexthop
 *  （无网关的直连路由返回目的地址本身），未命中返回 NULL。 */
arktcp_netif_t *arktcp_route4_lookup(const arktcp_ip4_addr_t *dst,
                                     arktcp_ip4_addr_t *nexthop);

#if ARKTCP_CFG_IP6
arktcp_err_t arktcp_route6_add(const arktcp_ip6_addr_t *dst,
                               uint8_t prefix_len,
                               const arktcp_ip6_addr_t *gw,
                               arktcp_netif_t *netif);
arktcp_err_t arktcp_route6_del(const arktcp_ip6_addr_t *dst,
                               uint8_t prefix_len);
void arktcp_route6_clear(void);
uint8_t arktcp_route6_count(void);

/** 按目的地址查表。命中返回出口网卡并把下一跳写入 gw（无网关时为目的地址）。 */
arktcp_netif_t *arktcp_route6_lookup(const arktcp_ip6_addr_t *dst,
                                     arktcp_ip6_addr_t *gw);
#endif /* ARKTCP_CFG_IP6 */

#else /* !ARKTCP_CFG_ROUTE */

static inline arktcp_err_t arktcp_route4_add(const arktcp_ip4_addr_t *dst,
                                             const arktcp_ip4_addr_t *mask,
                                             const arktcp_ip4_addr_t *gw,
                                             arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(mask);
    ARKTCP_UNUSED(gw);
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_route4_del(const arktcp_ip4_addr_t *dst,
                                             const arktcp_ip4_addr_t *mask)
{
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(mask);
    return ARKTCP_ERR_VAL;
}

static inline void arktcp_route4_clear(void)
{
}

static inline uint8_t arktcp_route4_count(void)
{
    return 0;
}

static inline arktcp_netif_t *arktcp_route4_lookup(const arktcp_ip4_addr_t *dst,
                                                   arktcp_ip4_addr_t *nexthop)
{
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(nexthop);
    return NULL;
}

#if ARKTCP_CFG_IP6
static inline arktcp_err_t arktcp_route6_add(const arktcp_ip6_addr_t *dst,
                                             uint8_t prefix_len,
                                             const arktcp_ip6_addr_t *gw,
                                             arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(prefix_len);
    ARKTCP_UNUSED(gw);
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_route6_del(const arktcp_ip6_addr_t *dst,
                                             uint8_t prefix_len)
{
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(prefix_len);
    return ARKTCP_ERR_VAL;
}

static inline void arktcp_route6_clear(void)
{
}

static inline uint8_t arktcp_route6_count(void)
{
    return 0;
}

static inline arktcp_netif_t *arktcp_route6_lookup(const arktcp_ip6_addr_t *dst,
                                                   arktcp_ip6_addr_t *gw)
{
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(gw);
    return NULL;
}
#endif /* ARKTCP_CFG_IP6 */

#endif /* ARKTCP_CFG_ROUTE */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_ROUTE_H */

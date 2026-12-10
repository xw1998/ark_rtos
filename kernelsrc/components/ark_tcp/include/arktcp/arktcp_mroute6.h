/**
* @file arktcp_mroute6.h
* @brief IPv6 静态组播路由（(S,G) 与 (*,G)），把收到的组播报文转发到其他接口。
*
* 定位：最小可用的 IPv6 静态组播转发表，用于网关/中继/实验场景（不实现
* PIMv6 等组播路由协议）。
*   - 表项 = 组地址 + 可选源地址 + 可选入接口；未匹配的组播报文不转发。
*   - 命中后以「泛洪到除入接口以外所有 UP 接口」的方式转发。
*   - 转发前做跳数检查：Hop Limit<=1 静默丢弃（组播不回 ICMPv6）；
*     链路本地范围组播（ff01::/16、ff02::/16）不转发。
*   - 开关 `ARKTCP_CFG_MROUTE6`（默认 1）；需 `ARKTCP_CFG_IP6_FORWARD` 打开。
*
* 使用：
*   arktcp_ip6_addr_t g;
*   arktcp_ip6_addr_from_str("ff3e::1:1", &g);
*   arktcp_mroute6_add(&g, NULL, in_netif);   // (*,G)，来自 in_netif
*/
#ifndef ARKTCP_MROUTE6_H
#define ARKTCP_MROUTE6_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#if ARKTCP_CFG_IP6 && ARKTCP_CFG_MROUTE6

/**
* 添加一条静态 IPv6 组播路由。
* @param group   组播组地址（必须是 ff00::/8）。
* @param source  源地址过滤；NULL 表示「任意源」(*,G)。
* @param iif     允许的入接口；NULL 表示任意接口。
* @return OK / VAL（参数非法）/ AFNOSUPPORT（IPv6 关闭）/ MEM（表满）/
*         USE（已存在同 (S,G,iif)）。
*/
arktcp_err_t arktcp_mroute6_add(const arktcp_ip6_addr_t *group,
                                const arktcp_ip6_addr_t *source,
                                arktcp_netif_t *iif);

/** 删除匹配 (group, source) 的表项；source 为 NULL 时删 (*,G)。 */
arktcp_err_t arktcp_mroute6_del(const arktcp_ip6_addr_t *group,
                                const arktcp_ip6_addr_t *source);

void arktcp_mroute6_clear(void);
uint8_t arktcp_mroute6_count(void);

/**
* 判断某个 (S,G) 报文能否从 ingress 转发。
* @return 1 = 命中表项、允许转发；0 = 不转发。
*/
int arktcp_mroute6_accept(const arktcp_ip6_addr_t *group,
                          const arktcp_ip6_addr_t *source,
                          const arktcp_netif_t *ingress);

#else /* !(IP6 && MROUTE6) */

static inline arktcp_err_t arktcp_mroute6_add(const arktcp_ip6_addr_t *group,
                                              const arktcp_ip6_addr_t *source,
                                              arktcp_netif_t *iif)
{
    ARKTCP_UNUSED(group);
    ARKTCP_UNUSED(source);
    ARKTCP_UNUSED(iif);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_mroute6_del(const arktcp_ip6_addr_t *group,
                                              const arktcp_ip6_addr_t *source)
{
    ARKTCP_UNUSED(group);
    ARKTCP_UNUSED(source);
    return ARKTCP_ERR_VAL;
}

static inline void arktcp_mroute6_clear(void)
{
}

static inline uint8_t arktcp_mroute6_count(void)
{
    return 0;
}

static inline int arktcp_mroute6_accept(const arktcp_ip6_addr_t *group,
                                        const arktcp_ip6_addr_t *source,
                                        const arktcp_netif_t *ingress)
{
    ARKTCP_UNUSED(group);
    ARKTCP_UNUSED(source);
    ARKTCP_UNUSED(ingress);
    return 0;
}

#endif /* IP6 && MROUTE6 */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_MROUTE6_H */

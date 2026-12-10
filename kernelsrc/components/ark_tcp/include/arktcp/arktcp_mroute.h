/**
* @file arktcp_mroute.h
* @brief IPv4 静态组播路由（(S,G) 与 (*,G)），把收到的组播报文转发到其他接口。
*
* 定位：最小可用的静态组播转发表，用于网关/中继/实验场景（不实现 PIM 等组播
* 路由协议，也不做组播成员查询器）。
*   - 表项 = 组地址 + 可选源地址 + 可选入接口；未匹配的组播报文不转发。
*   - 命中后以「泛洪到除入接口以外所有 UP 接口」的方式转发（不复制到入接口），
*     这符合「静态 mroute + 出接口集合」的常见最小实现。
*   - 转发前做 TTL 检查：TTL<=1 静默丢弃（组播不回 ICMP，RFC 1112）；同时
*     224.0.0.0/24 链路本地组不转发（RFC 4541 建议）。
*   - 开关 `ARKTCP_CFG_MROUTE`（默认 1）；需 `ARKTCP_CFG_IP_FORWARD` 打开，
*     关闭时所有接口退化为「不转发组播」。
*
* 使用：
*   arktcp_ip4_addr_t g;  ARKTCP_IP4_ADDR(&g, 239, 1, 1, 1);
*   arktcp_mroute4_add(&g, NULL, in_netif);   // (*,G)，来自 in_netif
*/
#ifndef ARKTCP_MROUTE_H
#define ARKTCP_MROUTE_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#if ARKTCP_CFG_MROUTE

/**
* 添加一条静态组播路由。
* @param group   组播组地址（必须是 224.0.0.0/4）。
* @param source  源地址过滤；NULL 或 0 表示「任意源」(*,G)。
* @param iif     允许的入接口；NULL 表示任意接口。
* @return OK / VAL（参数非法）/ MEM（表满）/ USE（已存在同 (S,G,iif)）。
*/
arktcp_err_t arktcp_mroute4_add(const arktcp_ip4_addr_t *group,
                                const arktcp_ip4_addr_t *source,
                                arktcp_netif_t *iif);

/** 删除匹配 (group, source) 的表项；source 为 NULL/0 时删 (*,G)。 */
arktcp_err_t arktcp_mroute4_del(const arktcp_ip4_addr_t *group,
                                const arktcp_ip4_addr_t *source);

void arktcp_mroute4_clear(void);
uint8_t arktcp_mroute4_count(void);

/**
* 判断某个 (S,G) 报文能否从 ingress 转发。
* @return 1 = 命中表项、允许转发；0 = 不转发。
*/
int arktcp_mroute4_accept(const arktcp_ip4_addr_t *group,
                          const arktcp_ip4_addr_t *source,
                          const arktcp_netif_t *ingress);

#else /* !ARKTCP_CFG_MROUTE */

static inline arktcp_err_t arktcp_mroute4_add(const arktcp_ip4_addr_t *group,
                                              const arktcp_ip4_addr_t *source,
                                              arktcp_netif_t *iif)
{
    ARKTCP_UNUSED(group);
    ARKTCP_UNUSED(source);
    ARKTCP_UNUSED(iif);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_mroute4_del(const arktcp_ip4_addr_t *group,
                                              const arktcp_ip4_addr_t *source)
{
    ARKTCP_UNUSED(group);
    ARKTCP_UNUSED(source);
    return ARKTCP_ERR_VAL;
}

static inline void arktcp_mroute4_clear(void)
{
}

static inline uint8_t arktcp_mroute4_count(void)
{
    return 0;
}

static inline int arktcp_mroute4_accept(const arktcp_ip4_addr_t *group,
                                        const arktcp_ip4_addr_t *source,
                                        const arktcp_netif_t *ingress)
{
    ARKTCP_UNUSED(group);
    ARKTCP_UNUSED(source);
    ARKTCP_UNUSED(ingress);
    return 0;
}

#endif /* ARKTCP_CFG_MROUTE */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_MROUTE_H */

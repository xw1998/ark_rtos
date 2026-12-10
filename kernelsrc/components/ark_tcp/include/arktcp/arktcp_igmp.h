/**
* @file arktcp_igmp.h
* @brief IGMP 主机侧（RFC 2236 / RFC 3376）与路由器侧查询器。
*
* 主机侧：加入/离开组播组、源过滤（INCLUDE/EXCLUDE）、SSM（232.0.0.0/8）、
*         响应 IGMPv1/v2/v3 查询、发送 v2 报告或 v3 成员报告。
* 路由器侧（可选，ARKTCP_CFG_IGMP_QUERIER）：发送通用/特定组查询、
*         维护组员状态与老化，供「路由器/网关」角色使用。
*
* 表项是静态的：加入失败返回 ERR_MEM，由调用方处理，绝不动态分配。
* 组播地址范围 224.0.0.0/4；收发走以太网组播 MAC（01:00:5e + 低 23 位）。
* 报告报文按规范携带 Router Alert IP 选项（0x94 0x04 0x00 0x00）。
*/
#ifndef ARKTCP_IGMP_H
#define ARKTCP_IGMP_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#if ARKTCP_CFG_IGMP

/** 源过滤模式：INCLUDE 表示只接收列出的源，EXCLUDE 表示只排除列出的源 */
#define ARKTCP_IGMP_MODE_INCLUDE 1u
#define ARKTCP_IGMP_MODE_EXCLUDE 2u

/** IGMPv3 组记录类型（RFC 3376 4.2.12），供上层构造/校验成员报告使用 */
#define ARKTCP_IGMP_MODE_IS_INCLUDE 1u
#define ARKTCP_IGMP_MODE_IS_EXCLUDE 2u
#define ARKTCP_IGMP_MODE_CHANGE_TO_INCLUDE 3u
#define ARKTCP_IGMP_MODE_CHANGE_TO_EXCLUDE 4u
#define ARKTCP_IGMP_MODE_ALLOW_NEW_SOURCES 5u
#define ARKTCP_IGMP_MODE_BLOCK_OLD_SOURCES 6u

arktcp_err_t arktcp_igmp_init(void);

/** 加入组播组（ASM，等价于 EXCLUDE 空源）：立即发送一次成员报告。重复加入幂等。 */
arktcp_err_t arktcp_igmp_join(arktcp_netif_t *netif,
                              const arktcp_ip4_addr_t *group);

/** 离开组播组：发送离开/状态变更报告并删除表项。 */
arktcp_err_t arktcp_igmp_leave(arktcp_netif_t *netif,
                               const arktcp_ip4_addr_t *group);

/** 是否已加入某组播组（不含源过滤语义，仅判断表项存在） */
int arktcp_igmp_is_member(const arktcp_netif_t *netif,
                          const arktcp_ip4_addr_t *group);

/** 带源过滤地加入/修改成员关系（IGMPv3 / SSM）。
 *  mode 为 ARKTCP_IGMP_MODE_INCLUDE/EXCLUDE，srcs 为源地址数组（可为 NULL），
 *  nsrc 为源个数（≤ ARKTCP_CFG_IGMP_SOURCES）。首次加入发送 MODE_IS_*，
 *  之后的状态变化发送 CHANGE_TO_*，与 RFC 3376 的兼容退化一致。 */
arktcp_err_t arktcp_igmp_join_filter(arktcp_netif_t *netif,
                                     const arktcp_ip4_addr_t *group,
                                     uint8_t mode,
                                     const arktcp_ip4_addr_t *srcs,
                                     uint8_t nsrc);

/** 删除/修改源过滤：INCLUDE + 空源 等价于完全离开；
 *  INCLUDE + 非空源 从 INCLUDE 列表移除该源（BLOCK_OLD_SOURCES），
 *  EXCLUDE 视为完全离开。 */
arktcp_err_t arktcp_igmp_leave_filter(arktcp_netif_t *netif,
                                      const arktcp_ip4_addr_t *group,
                                      uint8_t mode,
                                      const arktcp_ip4_addr_t *srcs,
                                      uint8_t nsrc);

/** 查询当前成员关系：返回 1 表示在组内，并填充 mode/srcs/nsrc。
 *  srcs 可传 NULL 只查个数；max_src 为 srcs 容量。 */
int arktcp_igmp_get_filter(const arktcp_netif_t *netif,
                           const arktcp_ip4_addr_t *group,
                           uint8_t *mode,
                           arktcp_ip4_addr_t *srcs,
                           uint8_t max_src,
                           uint8_t *nsrc);

/** 是否属于 SSM 源特定组播范围（默认 232.0.0.0/8，可配置） */
int arktcp_igmp_is_ssm(const arktcp_ip4_addr_t *group);

/** 输入一个 IGMP 报文（payload 从 IGMP 头开始）。 */
arktcp_err_t arktcp_igmp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip4_addr_t *src,
                               const arktcp_ip4_addr_t *dst);

/** 定时入口：发送到期的查询响应/离开重传/周期查询 */
void arktcp_igmp_tmr(uint32_t now_ms);

#if ARKTCP_CFG_IGMP_QUERIER
/** 以路由器（查询器）角色启动：立即发送一次通用查询，之后周期发送。
 *  重复启动幂等。 */
arktcp_err_t arktcp_igmp_querier_start(arktcp_netif_t *netif);

/** 停止查询器并清理该接口的组员表。 */
void arktcp_igmp_querier_stop(arktcp_netif_t *netif);

/** 路由器视角：某组在该接口上是否仍有组员（未老化）。 */
int arktcp_igmp_router_membership(const arktcp_netif_t *netif,
                                  const arktcp_ip4_addr_t *group);

/** 路由器视角：当前记录的组员条目数。 */
uint8_t arktcp_igmp_router_group_count(const arktcp_netif_t *netif);
#endif /* ARKTCP_CFG_IGMP_QUERIER */

#else /* !ARKTCP_CFG_IGMP */

static inline arktcp_err_t arktcp_igmp_init(void) { return ARKTCP_ERR_OK; }

static inline arktcp_err_t arktcp_igmp_join(arktcp_netif_t *netif,
                                            const arktcp_ip4_addr_t *group)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_igmp_leave(arktcp_netif_t *netif,
                                             const arktcp_ip4_addr_t *group)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline int arktcp_igmp_is_member(const arktcp_netif_t *netif,
                                        const arktcp_ip4_addr_t *group)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    return 0;
}

static inline arktcp_err_t arktcp_igmp_join_filter(arktcp_netif_t *netif,
                                                   const arktcp_ip4_addr_t *group,
                                                   uint8_t mode,
                                                   const arktcp_ip4_addr_t *srcs,
                                                   uint8_t nsrc)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    ARKTCP_UNUSED(mode);
    ARKTCP_UNUSED(srcs);
    ARKTCP_UNUSED(nsrc);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_igmp_leave_filter(arktcp_netif_t *netif,
                                                    const arktcp_ip4_addr_t *group,
                                                    uint8_t mode,
                                                    const arktcp_ip4_addr_t *srcs,
                                                    uint8_t nsrc)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    ARKTCP_UNUSED(mode);
    ARKTCP_UNUSED(srcs);
    ARKTCP_UNUSED(nsrc);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline int arktcp_igmp_get_filter(const arktcp_netif_t *netif,
                                         const arktcp_ip4_addr_t *group,
                                         uint8_t *mode,
                                         arktcp_ip4_addr_t *srcs,
                                         uint8_t max_src,
                                         uint8_t *nsrc)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    ARKTCP_UNUSED(mode);
    ARKTCP_UNUSED(srcs);
    ARKTCP_UNUSED(max_src);
    ARKTCP_UNUSED(nsrc);
    return 0;
}

static inline int arktcp_igmp_is_ssm(const arktcp_ip4_addr_t *group)
{
    ARKTCP_UNUSED(group);
    return 0;
}

static inline arktcp_err_t arktcp_igmp_input(arktcp_netif_t *netif,
                                             arktcp_pbuf_t *p,
                                             const arktcp_ip4_addr_t *src,
                                             const arktcp_ip4_addr_t *dst)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_OK;
}

static inline void arktcp_igmp_tmr(uint32_t now_ms) { ARKTCP_UNUSED(now_ms); }

#if ARKTCP_CFG_IGMP_QUERIER
static inline arktcp_err_t arktcp_igmp_querier_start(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline void arktcp_igmp_querier_stop(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
}

static inline int arktcp_igmp_router_membership(const arktcp_netif_t *netif,
                                                const arktcp_ip4_addr_t *group)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    return 0;
}

static inline uint8_t arktcp_igmp_router_group_count(const arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return 0;
}
#endif /* ARKTCP_CFG_IGMP_QUERIER */

#endif /* ARKTCP_CFG_IGMP */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_IGMP_H */

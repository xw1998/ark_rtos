/**
* @file arktcp_mld.h
* @brief MLD（Multicast Listener Discovery，RFC 2710 / RFC 3810）：
*        主机侧加入/离开组播组、源过滤（SSM）、响应查询；
*        可选路由器侧查询器（发送通用/特定组查询、维护组员表并老化）。
*
* 主机报文：MLDv1 报告 131 / 离开 132；MLDv2 报告 143（含组记录与源列表）。
* 查询器报文：MLDv2 查询 130（28 字节 + 源列表），兼容 v1 查询格式。
* 所有报文带 Hop-by-Hop Router Alert 选项、跳数 1；
* 组播帧目的 MAC 为 33:33 + 组地址低 32 位。
* MLDv2 报告发往 ff02::16（所有 MLDv2 路由器），MLDv1 离开发往 ff02::2。
*/
#ifndef ARKTCP_MLD_H
#define ARKTCP_MLD_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_ICMP6_MLD_QUERY    130u
#define ARKTCP_ICMP6_MLD_REPORT   131u
#define ARKTCP_ICMP6_MLD_DONE     132u
#define ARKTCP_ICMP6_MLD2_REPORT  143u

/* 主机过滤模式 */
#define ARKTCP_MLD_MODE_INCLUDE   1u
#define ARKTCP_MLD_MODE_EXCLUDE   2u

/* MLDv2 组记录类型（RFC 3810 5.2.12，与 IGMPv3 相同编号） */
#define ARKTCP_MLD_REC_MODE_IS_INCLUDE    1u
#define ARKTCP_MLD_REC_MODE_IS_EXCLUDE    2u
#define ARKTCP_MLD_REC_CHANGE_TO_INCLUDE  3u
#define ARKTCP_MLD_REC_CHANGE_TO_EXCLUDE  4u
#define ARKTCP_MLD_REC_ALLOW_NEW_SOURCES  5u
#define ARKTCP_MLD_REC_BLOCK_OLD_SOURCES  6u

#if ARKTCP_CFG_MLD && ARKTCP_CFG_IP6

arktcp_err_t arktcp_mld_init(void);

/** 加入 IPv6 组播组（默认 EXCLUDE 模式，接收全部源）：立即发送一次成员报告。幂等。 */
arktcp_err_t arktcp_mld_join(arktcp_netif_t *netif,
                             const arktcp_ip6_addr_t *group);

/** 离开组播组：发送离开/模式变更并删除表项。 */
arktcp_err_t arktcp_mld_leave(arktcp_netif_t *netif,
                              const arktcp_ip6_addr_t *group);

/** 是否已加入某组播组（ff02::1 本链路所有节点恒为成员）。 */
int arktcp_mld_is_member(const arktcp_netif_t *netif,
                         const arktcp_ip6_addr_t *group);

/** 按源过滤模式加入/更新组：mode 为 INCLUDE（仅接收 srcs）或 EXCLUDE（除 srcs 外全部）。
 *  首次加入按 MODE_IS_* 报告；更新按 CHANGE_TO_* / BLOCK_OLD 报告。 */
arktcp_err_t arktcp_mld_join_filter(arktcp_netif_t *netif,
                                    const arktcp_ip6_addr_t *group,
                                    uint8_t mode,
                                    const arktcp_ip6_addr_t *srcs,
                                    uint8_t nsrc);

/** 按源过滤模式离开：INCLUDE 且给出 srcs 时仅移除这些源；否则完全离开。 */
arktcp_err_t arktcp_mld_leave_filter(arktcp_netif_t *netif,
                                     const arktcp_ip6_addr_t *group,
                                     uint8_t mode,
                                     const arktcp_ip6_addr_t *srcs,
                                     uint8_t nsrc);

/** 读取当前过滤状态；返回 1 表示是成员，0 表示不是。 */
int arktcp_mld_get_filter(const arktcp_netif_t *netif,
                          const arktcp_ip6_addr_t *group,
                          uint8_t *mode,
                          arktcp_ip6_addr_t *srcs,
                          uint8_t max_src,
                          uint8_t *nsrc);

/** 是否属于 SSM 范围（ff3x::/32，RFC 4607）。 */
int arktcp_mld_is_ssm(const arktcp_ip6_addr_t *group);

/** 输入一个 MLD 报文（payload 从 ICMPv6 头开始，校验和已由 ICMPv6 校验）。 */
arktcp_err_t arktcp_mld_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                              const arktcp_ip6_addr_t *src,
                              const arktcp_ip6_addr_t *dst);

/** 定时入口：发送到期的查询响应、查询器周期查询与组员老化。 */
void arktcp_mld_tmr(uint32_t now_ms);

#if ARKTCP_CFG_MLD_QUERIER
/** 启动路由器侧查询器（该网卡作为 IGMP/MLD 查询器）：立即发一次通用查询。幂等。 */
arktcp_err_t arktcp_mld_querier_start(arktcp_netif_t *netif);

/** 停止查询器并清空该网卡的组员表。 */
void arktcp_mld_querier_stop(arktcp_netif_t *netif);

/** 该网卡当前是否作为 MLD 查询器运行。 */
int arktcp_mld_querier_active(const arktcp_netif_t *netif);

/** 路由器侧：该网卡上某组是否存在组员。 */
int arktcp_mld_router_membership(const arktcp_netif_t *netif,
                                 const arktcp_ip6_addr_t *group);

/** 路由器侧：该网卡上跟踪的组员组数。 */
uint8_t arktcp_mld_router_group_count(const arktcp_netif_t *netif);
#else
static inline arktcp_err_t arktcp_mld_querier_start(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline void arktcp_mld_querier_stop(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
}
static inline int arktcp_mld_querier_active(const arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return 0;
}
static inline int arktcp_mld_router_membership(const arktcp_netif_t *netif,
                                               const arktcp_ip6_addr_t *group)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    return 0;
}
static inline uint8_t arktcp_mld_router_group_count(const arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return 0;
}
#endif /* ARKTCP_CFG_MLD_QUERIER */

#else /* !(ARKTCP_CFG_MLD && ARKTCP_CFG_IP6) */

static inline arktcp_err_t arktcp_mld_init(void) { return ARKTCP_ERR_OK; }

static inline arktcp_err_t arktcp_mld_join(arktcp_netif_t *netif,
                                           const arktcp_ip6_addr_t *group)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_mld_leave(arktcp_netif_t *netif,
                                            const arktcp_ip6_addr_t *group)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline int arktcp_mld_is_member(const arktcp_netif_t *netif,
                                       const arktcp_ip6_addr_t *group)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    return 0;
}

static inline arktcp_err_t arktcp_mld_join_filter(arktcp_netif_t *netif,
                                                  const arktcp_ip6_addr_t *group,
                                                  uint8_t mode,
                                                  const arktcp_ip6_addr_t *srcs,
                                                  uint8_t nsrc)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    ARKTCP_UNUSED(mode);
    ARKTCP_UNUSED(srcs);
    ARKTCP_UNUSED(nsrc);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_mld_leave_filter(arktcp_netif_t *netif,
                                                   const arktcp_ip6_addr_t *group,
                                                   uint8_t mode,
                                                   const arktcp_ip6_addr_t *srcs,
                                                   uint8_t nsrc)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    ARKTCP_UNUSED(mode);
    ARKTCP_UNUSED(srcs);
    ARKTCP_UNUSED(nsrc);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline int arktcp_mld_get_filter(const arktcp_netif_t *netif,
                                        const arktcp_ip6_addr_t *group,
                                        uint8_t *mode,
                                        arktcp_ip6_addr_t *srcs,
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

static inline int arktcp_mld_is_ssm(const arktcp_ip6_addr_t *group)
{
    ARKTCP_UNUSED(group);
    return 0;
}

static inline arktcp_err_t arktcp_mld_input(arktcp_netif_t *netif,
                                            arktcp_pbuf_t *p,
                                            const arktcp_ip6_addr_t *src,
                                            const arktcp_ip6_addr_t *dst)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_OK;
}

static inline void arktcp_mld_tmr(uint32_t now_ms) { ARKTCP_UNUSED(now_ms); }

static inline arktcp_err_t arktcp_mld_querier_start(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline void arktcp_mld_querier_stop(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
}
static inline int arktcp_mld_querier_active(const arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return 0;
}
static inline int arktcp_mld_router_membership(const arktcp_netif_t *netif,
                                               const arktcp_ip6_addr_t *group)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(group);
    return 0;
}
static inline uint8_t arktcp_mld_router_group_count(const arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return 0;
}

#endif /* ARKTCP_CFG_MLD && ARKTCP_CFG_IP6 */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_MLD_H */

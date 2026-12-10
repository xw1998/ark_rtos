/**
* @file arktcp_ndp.h
* @brief IPv6 邻居发现（RFC 4861）主机侧：NS/NA 地址解析、RS/RA
*        前缀与默认路由学习。
*
* 做：地址解析（NS/NA）、RA 前缀与默认路由、重复地址检测（DAD）、
*     邻居不可达检测（NUD，RFC 4861 7.3 的 REACHABLE/STALE/DELAY/PROBE）、
*     每个地址一个待发报文的排队。
* 不做：重定向。静态表项（`arktcp_ndp_add_static`）不老化、不探测。
*/
#ifndef ARKTCP_NDP_H
#define ARKTCP_NDP_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ICMPv6 类型 */
#define ARKTCP_ICMP6_RS   133u
#define ARKTCP_ICMP6_RA   134u
#define ARKTCP_ICMP6_NS   135u
#define ARKTCP_ICMP6_NA   136u

/* 邻居表状态（arktcp_ndp_state 返回值） */
#define ARKTCP_NDP_STATE_UNUSED     0
#define ARKTCP_NDP_STATE_INCOMPLETE 1
#define ARKTCP_NDP_STATE_REACHABLE  2
#define ARKTCP_NDP_STATE_STALE      3
#define ARKTCP_NDP_STATE_DELAY      4
#define ARKTCP_NDP_STATE_PROBE      5

#if ARKTCP_CFG_IP6

arktcp_err_t arktcp_ndp_init(void);
void arktcp_ndp_tmr(uint32_t now_ms);

/** 解析并发送：p 的 payload 指向 IPv6 报头。命中缓存直接发，否则挂起并
 *  发送邻居请求（返回 OK 表示已接收该报文）。 */
arktcp_err_t arktcp_ndp_output(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip6_addr_t *dst);

/** 输入：p 的 payload 指向 ICMPv6 报头（type 133..136） */
arktcp_err_t arktcp_ndp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                              const arktcp_ip6_addr_t *src,
                              const arktcp_ip6_addr_t *dst);

/** 手动注入静态邻居（应用已知对端 MAC 时使用） */
arktcp_err_t arktcp_ndp_add_static(arktcp_netif_t *netif,
                                   const arktcp_ip6_addr_t *addr,
                                   const uint8_t *mac);

/** 用于测试/诊断：查询缓存 MAC */
arktcp_err_t arktcp_ndp_lookup(arktcp_netif_t *netif,
                               const arktcp_ip6_addr_t *addr, uint8_t *mac);

/** 查询邻居表状态（ARKTCP_NDP_STATE_xxx）；无表项返回 UNUSED。 */
int arktcp_ndp_state(const arktcp_netif_t *netif,
                     const arktcp_ip6_addr_t *addr);

/** 上层确认可达（收到邻居的应答报文时调用）：DELAY/STALE/PROBE -> REACHABLE。 */
void arktcp_ndp_confirm(arktcp_netif_t *netif,
                        const arktcp_ip6_addr_t *addr);

/** 清空某网卡的邻居表项 */
void arktcp_ndp_flush(arktcp_netif_t *netif);

/** 网卡上线后发送路由器请求（RS） */
void arktcp_ndp_send_rs(arktcp_netif_t *netif);

#if ARKTCP_CFG_NDP_RA
/** 路由器广告（RA）发送参数。字段为 0 时由 arktcp_ndp_ra_start 填默认值：
 *  前缀取网卡上第一个带前缀的全局地址，寿命/间隔取 ARKTCP_CFG_NDP_RA_*。 */
typedef struct arktcp_ra_cfg {
    arktcp_ip6_addr_t prefix;    /**< PIO 前缀；prefix_len=0 时不发 PIO */
    arktcp_ip6_addr_t dns;       /**< RDNSS 地址（send_rdnss 时有效） */
    uint16_t router_lifetime_s;  /**< 默认路由寿命（秒），0 = 不当默认路由 */
    uint32_t valid_s;            /**< PIO valid lifetime */
    uint32_t preferred_s;        /**< PIO preferred lifetime */
    uint32_t interval_ms;        /**< 周期发送间隔（毫秒） */
    uint8_t prefix_len;          /**< PIO 前缀长度，0 = 不发 PIO */
    uint8_t managed;             /**< 置位则 RA 的 M 标志为 1（有状态 DHCPv6） */
    uint8_t other;               /**< 置位则 RA 的 O 标志为 1（其他配置） */
    uint8_t send_mtu;            /**< 是否携带 MTU 选项 */
    uint8_t send_rdnss;          /**< 是否携带 RDNSS 选项 */
} arktcp_ra_cfg_t;

/** 开始周期性发送 RA（cfg 为 NULL 时按网卡地址与默认配置推导）。
 *  启动时立即发送一次，之后每 interval_ms 一次。 */
arktcp_err_t arktcp_ndp_ra_start(arktcp_netif_t *netif,
                                 const arktcp_ra_cfg_t *cfg);

/** 更新 RA 参数（未启动时等同 start） */
arktcp_err_t arktcp_ndp_ra_update(arktcp_netif_t *netif,
                                  const arktcp_ra_cfg_t *cfg);

/** 立即发送一次 RA（不影响周期定时） */
void arktcp_ndp_ra_send(arktcp_netif_t *netif);

/** 停止周期发送 */
void arktcp_ndp_ra_stop(arktcp_netif_t *netif);

/** 是否正在周期性发送 RA */
int arktcp_ndp_ra_active(const arktcp_netif_t *netif);
#endif /* ARKTCP_CFG_NDP_RA */

#if ARKTCP_CFG_IP6_DAD
/** 启动某地址的重复地址检测（DAD）：立即发送一个源为 :: 的 NS 探测，
 *  一个 DAD 周期后若未收到冲突则由 arktcp_ndp_tmr 转 PREFERRED。
 *  idx 为该地址在 netif->ip6[] 中的下标（由 arktcp_netif_ip6_add_dad 调用）。 */
void arktcp_ndp_dad_start(arktcp_netif_t *netif, uint8_t idx);
#endif

#else /* !ARKTCP_CFG_IP6 */

static inline arktcp_err_t arktcp_ndp_init(void) { return ARKTCP_ERR_OK; }
static inline void arktcp_ndp_tmr(uint32_t now_ms) { ARKTCP_UNUSED(now_ms); }

static inline arktcp_err_t arktcp_ndp_output(arktcp_netif_t *netif,
                                             arktcp_pbuf_t *p,
                                             const arktcp_ip6_addr_t *dst)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(dst);
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_RTE;
}

static inline arktcp_err_t arktcp_ndp_input(arktcp_netif_t *netif,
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

static inline arktcp_err_t arktcp_ndp_add_static(arktcp_netif_t *netif,
                                                 const arktcp_ip6_addr_t *addr,
                                                 const uint8_t *mac)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(addr);
    ARKTCP_UNUSED(mac);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_ndp_lookup(arktcp_netif_t *netif,
                                             const arktcp_ip6_addr_t *addr,
                                             uint8_t *mac)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(addr);
    ARKTCP_UNUSED(mac);
    return ARKTCP_ERR_NOTFOUND;
}

static inline int arktcp_ndp_state(const arktcp_netif_t *netif,
                                   const arktcp_ip6_addr_t *addr)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(addr);
    return 0;
}

static inline void arktcp_ndp_confirm(arktcp_netif_t *netif,
                                      const arktcp_ip6_addr_t *addr)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(addr);
}

static inline void arktcp_ndp_flush(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
}

static inline void arktcp_ndp_send_rs(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
}

#if ARKTCP_CFG_IP6_DAD
static inline void arktcp_ndp_dad_start(arktcp_netif_t *netif, uint8_t idx)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(idx);
}
#endif

#endif /* ARKTCP_CFG_IP6 */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_NDP_H */

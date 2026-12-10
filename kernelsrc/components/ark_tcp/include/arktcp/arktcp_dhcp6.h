/**
* @file arktcp_dhcp6.h
* @brief DHCPv6 客户端（RFC 8415）。
*
* 只实现客户端：SOLICIT/ADVERTISE/REQUEST/REPLY、RENEW/REBIND、
* RELEASE/DECLINE 与 INFORMATION-REQUEST；DUID-LL、IA_NA（含 IAADDR）、
* IA_PD（前缀委派，含 IAPREFIX，可配）、ORO、Rapid Commit（可配）、
* STATUS_CODE、DNS_SERVERS、SOL/INF_MAX_RT。
* 多播目的地址 ff02::1:2（All_DHCP_Relay_Agents_and_Servers），客户端 UDP
* 546、服务端 547，跳数 1。不做服务端与中继。
*
* 使用：
*   arktcp_dhcp6_set_cb(&netif, on_dhcp6, NULL);
*   arktcp_dhcp6_start(&netif);
*   state==BOUND 时 netif 上已添加该地址（DAD 开启时先为 TENTATIVE）。
*
* 内存：每个 netif 一个静态上下文，无 malloc。
*/
#ifndef ARKTCP_DHCP6_H
#define ARKTCP_DHCP6_H

#include "arktcp_types.h"
#include "arktcp_netif.h"
#include "arktcp_pbuf.h"

#ifdef __cplusplus
extern "C" {
#endif

#if ARKTCP_CFG_DHCP6 && ARKTCP_CFG_IP6

/** DHCPv6 客户端状态。 */
typedef enum {
    ARKTCP_DHCP6_OFF = 0,
    ARKTCP_DHCP6_INIT,
    ARKTCP_DHCP6_SOLICITING,
    ARKTCP_DHCP6_REQUESTING,
    ARKTCP_DHCP6_BOUND,
    ARKTCP_DHCP6_RENEWING,
    ARKTCP_DHCP6_REBINDING,
    ARKTCP_DHCP6_INFORMING,
    ARKTCP_DHCP6_RELEASING
} arktcp_dhcp6_state_t;

/** 状态变化回调（state=BOUND 时地址已下发到 netif）。 */
typedef void (*arktcp_dhcp6_cb_t)(arktcp_netif_t *netif,
                                  arktcp_dhcp6_state_t state, void *arg);

arktcp_err_t arktcp_dhcp6_init(void);

/** 注册状态回调（每个 netif 一个）。 */
void arktcp_dhcp6_set_cb(arktcp_netif_t *netif, arktcp_dhcp6_cb_t cb,
                         void *arg);

/** 启动：发送 SOLICIT（需要 netif 已有链路本地地址）。 */
arktcp_err_t arktcp_dhcp6_start(arktcp_netif_t *netif);

/** 停止并释放上下文（不发 RELEASE；需要时先调 arktcp_dhcp6_release）。 */
void arktcp_dhcp6_stop(arktcp_netif_t *netif);

/** T1 到期主动续租（单播 RENEW）。 */
arktcp_err_t arktcp_dhcp6_renew(arktcp_netif_t *netif);

/** T2 到期重绑定（多播 REBIND，不带 Server ID）。 */
arktcp_err_t arktcp_dhcp6_rebind(arktcp_netif_t *netif);

/** 释放租约：单播 RELEASE 并删除 netif 上的地址，状态回 OFF。 */
void arktcp_dhcp6_release(arktcp_netif_t *netif);

/**
* INFORMATION-REQUEST：已有地址（如 SLAAC）时只索取 DNS 等配置，
* 不请求/不改变 IA_NA 地址。
*/
arktcp_err_t arktcp_dhcp6_inform(arktcp_netif_t *netif);

arktcp_dhcp6_state_t arktcp_dhcp6_state(const arktcp_netif_t *netif);

/** 委派前缀（IA_PD）。 */
typedef struct {
    uint32_t iaid;                  /**< IA_PD 的 IAID */
    arktcp_ip6_addr_t prefix;       /**< 委派的网络前缀（主机位为 0） */
    uint8_t has_prefix;
    uint8_t prefix_len;             /**< 委派前缀长度 */
    uint32_t preferred_s;           /**< 首选寿命 */
    uint32_t valid_s;               /**< 有效寿命 */
    uint32_t t1_s;                  /**< 续租时刻 */
    uint32_t t2_s;                  /**< 重绑定时刻 */
} arktcp_dhcp6_pd_t;

/** 租约信息（绑定后有效）。 */
typedef struct {
    uint32_t iaid;                  /**< IA_NA 的 IAID */
    arktcp_ip6_addr_t addr;         /**< IAADDR 下发的地址 */
    uint8_t has_addr;
    uint8_t prefix_len;             /**< IA_NA 固定 128 */
    uint32_t preferred_s;           /**< IAADDR 首选寿命 */
    uint32_t valid_s;               /**< IAADDR 有效寿命 */
    uint32_t t1_s;                  /**< 续租时刻 */
    uint32_t t2_s;                  /**< 重绑定时刻 */
    arktcp_ip6_addr_t dns[ARKTCP_CFG_DNS_MAX_SERVERS];
    uint8_t dns_count;
    uint8_t has_server_duid;
    uint8_t server_duid[32];
    uint8_t server_duid_len;
    arktcp_dhcp6_pd_t pd;           /**< IA_PD 委派前缀（PD 关闭时全 0） */
} arktcp_dhcp6_lease_t;

arktcp_err_t arktcp_dhcp6_get_lease(const arktcp_netif_t *netif,
                                    arktcp_dhcp6_lease_t *out);

/** UDP 546 收到报文后由应用层转交（或由内部 UDP6 PCB 自动对接）。 */
arktcp_err_t arktcp_dhcp6_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                const arktcp_ip6_addr_t *src,
                                const arktcp_ip6_addr_t *dst);

/** 定时器（内部已挂到 arktcp_tmr，一般无需直接调用）。 */
void arktcp_dhcp6_tmr(uint32_t now_ms);

#else /* !(ARKTCP_CFG_DHCP6 && ARKTCP_CFG_IP6) */

typedef enum {
    ARKTCP_DHCP6_OFF = 0
} arktcp_dhcp6_state_t;
typedef void (*arktcp_dhcp6_cb_t)(arktcp_netif_t *netif,
                                  arktcp_dhcp6_state_t state, void *arg);

static inline arktcp_err_t arktcp_dhcp6_init(void) { return ARKTCP_ERR_OK; }
static inline void arktcp_dhcp6_set_cb(arktcp_netif_t *netif,
                                       arktcp_dhcp6_cb_t cb, void *arg)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(cb);
    ARKTCP_UNUSED(arg);
}
static inline arktcp_err_t arktcp_dhcp6_start(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline void arktcp_dhcp6_stop(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
}
static inline arktcp_err_t arktcp_dhcp6_renew(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_err_t arktcp_dhcp6_rebind(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline void arktcp_dhcp6_release(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
}
static inline arktcp_err_t arktcp_dhcp6_inform(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_dhcp6_state_t
arktcp_dhcp6_state(const arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return ARKTCP_DHCP6_OFF;
}
typedef struct {
    uint32_t iaid;
    arktcp_ip6_addr_t addr;
    uint8_t has_addr;
} arktcp_dhcp6_lease_t;
static inline arktcp_err_t arktcp_dhcp6_get_lease(
    const arktcp_netif_t *netif, arktcp_dhcp6_lease_t *out)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(out);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_err_t arktcp_dhcp6_input(arktcp_netif_t *netif,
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
static inline void arktcp_dhcp6_tmr(uint32_t now_ms)
{
    ARKTCP_UNUSED(now_ms);
}

#endif /* ARKTCP_CFG_DHCP6 && ARKTCP_CFG_IP6 */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_DHCP6_H */

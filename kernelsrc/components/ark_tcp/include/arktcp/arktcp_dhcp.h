/**
* @file arktcp_dhcp.h
* @brief DHCP 客户端（RFC 2131/2132 子集）。
*
* 只实现客户端：DISCOVER/OFFER/REQUEST/ACK/NAK，支持续租（RENEW/REBIND）
* 与地址冲突检测（ARP 探测，可选）。不实现服务端与中继。
*
* 使用：
*   arktcp_dhcp_set_cb(&netif, on_dhcp, NULL);
*   arktcp_dhcp_start(&netif);
*   回调中 state==BOUND 时 netif 的 ip/netmask/gw 已自动写好。
*
* 内存：每个 netif 一个客户端上下文，静态数组保存，无 malloc。
*/
#ifndef ARKTCP_DHCP_H
#define ARKTCP_DHCP_H

#include "arktcp_types.h"
#include "arktcp_netif.h"
#include "arktcp_pbuf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ARKTCP_DHCP_OFF = 0,
    ARKTCP_DHCP_INIT,
    ARKTCP_DHCP_SELECTING,
    ARKTCP_DHCP_REQUESTING,
    ARKTCP_DHCP_BOUND,
    ARKTCP_DHCP_RENEWING,
    ARKTCP_DHCP_REBINDING,
    ARKTCP_DHCP_INFORMING
} arktcp_dhcp_state_t;

/** 状态变化回调。state=BOUND 时 netif 地址已生效。 */
typedef void (*arktcp_dhcp_cb_t)(arktcp_netif_t *netif,
                                 arktcp_dhcp_state_t state, void *arg);

arktcp_err_t arktcp_dhcp_init(void);

/** 注册状态回调（每个 netif 一个）。 */
void arktcp_dhcp_set_cb(arktcp_netif_t *netif, arktcp_dhcp_cb_t cb, void *arg);

/** 启动/停止 DHCP。启动后 netif 地址会被清零，由 offer 填充。 */
arktcp_err_t arktcp_dhcp_start(arktcp_netif_t *netif);
void arktcp_dhcp_stop(arktcp_netif_t *netif);

/** 续租/释放（可选）。release 会尽力发送 DHCPRELEASE。 */
arktcp_err_t arktcp_dhcp_renew(arktcp_netif_t *netif);
void arktcp_dhcp_release(arktcp_netif_t *netif);

/**
* 发送 DHCPINFORM（RFC 2131 4.4.3）：netif 已有静态地址时，向服务器
* 索取 netmask/gw/dns 等附加配置。不建立租约，结束后状态回到 OFF。
* 结果通过 arktcp_dhcp_get_lease() 读取（ip 为原地址，lease_s=0）。
*/
arktcp_err_t arktcp_dhcp_inform(arktcp_netif_t *netif);

arktcp_dhcp_state_t arktcp_dhcp_state(const arktcp_netif_t *netif);

/** 租约信息（秒/地址均为最终值；未绑定时返回错误）。 */
typedef struct {
    arktcp_ip4_addr_t ip;
    arktcp_ip4_addr_t netmask;
    arktcp_ip4_addr_t gw;
    arktcp_ip4_addr_t dns[ARKTCP_CFG_DNS_MAX_SERVERS];
    uint32_t lease_s;
    uint32_t t1_s;
    uint32_t t2_s;
} arktcp_dhcp_lease_t;
arktcp_err_t arktcp_dhcp_get_lease(const arktcp_netif_t *netif,
                                   arktcp_dhcp_lease_t *out);

/** UDP 端口 68 收到报文后由应用层转交（或由内部 UDP PCB 自动对接）。 */
arktcp_err_t arktcp_dhcp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip4_addr_t *src,
                               const arktcp_ip4_addr_t *dst);

/** 定时器（内部已挂到 arktcp_tmr，一般无需直接调用）。 */
void arktcp_dhcp_tmr(uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_DHCP_H */

/**
* @file arktcp_dhcp6s.h
* @brief DHCPv6 服务端（RFC 8415），与 dhcp6 客户端对称。
*
* 设计：
*   - 一个 UDP/547 PCB，绑定 ::（同时接收链路本地单播与 ff02::1:2 组播）；
*   - IA_NA 地址池由「前缀 + 主机号」静态生成，槽位数
*     `ARKTCP_CFG_DHCP6S_LEASES`，无动态内存；
*   - IA_PD 前缀池由「委派前缀 + 序号」生成，槽位数
*     `ARKTCP_CFG_DHCP6S_PD_LEASES`；
*   - 服务端 DUID 为 DUID-LL（类型 3，硬件类型 1，取网卡 MAC）；
*   - 支持 SOLICIT/ADVERTISE（可选 Rapid Commit）、REQUEST/REPLY、
*     RENEW/REBIND、CONFIRM、RELEASE、DECLINE、INFORMATION-REQUEST；
*   - 应答单播回请求的源地址（客户端端口 546），跳数 1；
*   - 无状态模式（`stateless=1`，或未配置地址池）只回配置（DNS）不下发地址。
*
* 使用：
*   arktcp_dhcp6s_init();                  // arktcp_init() 已调用
*   arktcp_dhcp6s_cfg_t cfg = {0};
*   cfg.pool_prefix = <2001:db8:1::>;      // 主机位为 0
*   cfg.pool_len    = 64;
*   cfg.pool_size   = 32;
*   arktcp_dhcp6s_start(netif, &cfg);
*
* 限制：不做中继（Relay-Forward/Relay-Reply）、不做 Reconfigure、
*      不做静态 oui/DUID 绑定表与 DDNS 更新。
*/
#ifndef ARKTCP_DHCP6S_H
#define ARKTCP_DHCP6S_H

#include "arktcp_types.h"
#include "arktcp_netif.h"
#include "arktcp_pbuf.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_DHCP6S_PORT        547u
#define ARKTCP_DHCP6S_CLIENT_PORT 546u

/** 服务端配置。成员为 0 时取默认值（见注释）。 */
typedef struct arktcp_dhcp6s_cfg {
    arktcp_ip6_addr_t pool_prefix;  /**< IA_NA 地址池前缀（主机位须为 0） */
    uint8_t pool_len;               /**< 池前缀长度 1..127；0 = 64 */
    uint8_t pool_size;              /**< 可分配地址数；0 = CFG_LEASES */
    arktcp_ip6_addr_t pd_prefix;    /**< IA_PD 委派池基前缀 */
    uint8_t pd_len;                 /**< 委派前缀长度 1..127；0 = 56 */
    uint8_t pd_size;                /**< 委派前缀数；0 = CFG_PD_LEASES */
    arktcp_ip6_addr_t dns[ARKTCP_CFG_DNS_MAX_SERVERS];
    uint8_t dns_count;              /**< 下发的 DNS 数量 */
    uint32_t preferred_s;           /**< 首选寿命；0 = 3600 */
    uint32_t valid_s;               /**< 有效寿命；0 = 7200 */
    uint8_t rapid_commit;           /**< 1 = 接受 Rapid Commit 直接 REPLY */
    uint8_t stateless;              /**< 1 = 只回配置，不分配地址 */
} arktcp_dhcp6s_cfg_t;

/** 租约快照（只读）。 */
typedef struct arktcp_dhcp6s_lease {
    uint8_t used;
    uint8_t bound;                  /**< 1 = 已 REPLY；0 = 仅 ADVERTISE 占位 */
    uint8_t declined;               /**< 1 = 客户端报告冲突，保留期不分配 */
    uint8_t duid[ARKTCP_CFG_DHCP6S_DUID_MAX];
    uint8_t duid_len;
    uint32_t iaid;                  /**< IA_NA 的 IAID */
    uint8_t has_addr;
    arktcp_ip6_addr_t addr;
    uint8_t has_pd;
    arktcp_ip6_addr_t prefix;
    uint8_t prefix_len;
    uint32_t expires_ms;
} arktcp_dhcp6s_lease_t;

/** 统计计数（只增不清）。 */
typedef struct arktcp_dhcp6s_stats {
    uint32_t solicits;
    uint32_t advertises;
    uint32_t requests;
    uint32_t renews;
    uint32_t rebinds;
    uint32_t confirms;
    uint32_t releases;
    uint32_t declines;
    uint32_t informs;
    uint32_t replies;
    uint32_t drops;
} arktcp_dhcp6s_stats_t;

arktcp_err_t arktcp_dhcp6s_init(void);

/** 在网卡上启动服务端；重复调用先停止旧实例。 */
arktcp_err_t arktcp_dhcp6s_start(arktcp_netif_t *netif,
                                 const arktcp_dhcp6s_cfg_t *cfg);

void arktcp_dhcp6s_stop(void);
int arktcp_dhcp6s_running(void);

void arktcp_dhcp6s_stats(arktcp_dhcp6s_stats_t *out);
int arktcp_dhcp6s_leases(arktcp_dhcp6s_lease_t *entries, int max_entries);

/** 手动投递一条 DHCPv6 报文（UDP 载荷，不含 UDP 头）。 */
arktcp_err_t arktcp_dhcp6s_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                 const arktcp_ip6_addr_t *src);

/** 定时器：清理过期租约。由 arktcp_tmr() 调用。 */
void arktcp_dhcp6s_tmr(uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_DHCP6S_H */

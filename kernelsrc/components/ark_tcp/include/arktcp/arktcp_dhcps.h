/**
* @file arktcp_dhcps.h
* @brief DHCP 服务端（RFC 2131 / RFC 2132），与 lwIP dhcps 能力对齐。
*
* 设计：
*   - 一个 UDP/67 PCB，绑定 0.0.0.0:67，接收客户端广播与中继单播；
*   - 地址池为静态槽位（`ARKTCP_CFG_DHCPS_LEASES`），无动态内存；
*   - 租约表记录 MAC / IP / 到期时间，OFFER 阶段即占位（防重复分配），
*     ACK 后转为 BOUND；DECLINE 的地址在 `ARKTCP_CFG_DHCPS_DECLINE_HOLD_MS`
*     内不再分配；
*   - 静态绑定表（`ARKTCP_CFG_DHCPS_STATIC`）按 MAC 固定分配，优先于池内
*     动态分配；
*   - 支持 DISCOVER / REQUEST / DECLINE / RELEASE / INFORM，以及 BOOTP
*     中继（giaddr 非 0 时回给中继端口 67）；
*   - 广播位（flags 0x8000）置位或 ciaddr 为 0 时广播应答，否则单播到
*     ciaddr；NAK 一律广播（RFC 2131 §4.3.2）。
*
* 使用：
*   arktcp_dhcps_init();                       // arktcp_init() 已调用
*   arktcp_dhcps_cfg_t cfg = {0};
*   cfg.pool_start = ARKTCP_IP4_MAKE(192,168,1,100);
*   cfg.pool_size  = 32;
*   cfg.dns        = ARKTCP_IP4_MAKE(192,168,1,1);
*   arktcp_dhcps_start(netif, &cfg);
*
* 限制：只做 IPv4（DHCPv6 服务端不在本模块范围，DHCPv6 仍为客户端）；
*      不做 BOOTP 兼容应答（无 DHCP 选项的纯 BOOTP 请求丢弃并计数）、
*      不做 DDNS 更新、不做 Option 82 中继信息回显。
*/
#ifndef ARKTCP_DHCPS_H
#define ARKTCP_DHCPS_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_DHCPS_PORT        67u
#define ARKTCP_DHCPS_CLIENT_PORT 68u

/** 启动参数。成员为 0 时取默认值（见各字段注释）。 */
typedef struct arktcp_dhcps_cfg {
    arktcp_ip4_addr_t pool_start;  /**< 地址池首地址（必填） */
    uint8_t pool_size;             /**< 池大小；0 = `ARKTCP_CFG_DHCPS_LEASES` */
    arktcp_ip4_addr_t netmask;     /**< 0 时用 netif->netmask */
    arktcp_ip4_addr_t gateway;     /**< 0 时用 netif->gw */
    arktcp_ip4_addr_t dns;         /**< 0 时不下发 DNS 选项 */
    uint32_t lease_s;              /**< 租期秒；0 = `ARKTCP_CFG_DHCPS_LEASE_S` */
} arktcp_dhcps_cfg_t;

/** 租约条目快照（只读，用于 `arktcp_dhcps_leases()`）。 */
typedef struct arktcp_dhcps_lease {
    uint8_t used;                 /**< 1 = 槽位占用 */
    uint8_t bound;                /**< 1 = 已 ACK；0 = 仅 OFFER 占位 */
    uint8_t declined;             /**< 1 = 客户端报告地址冲突，保留期不分配 */
    uint8_t mac[6];
    arktcp_ip4_addr_t ip;
    uint32_t xid;                 /**< 最近一次分配的事务号 */
    uint32_t expires_ms;          /**< 绝对到期时刻（ms） */
} arktcp_dhcps_lease_t;

/** 统计计数（只增不清，可周期性读取差值） */
typedef struct arktcp_dhcps_stats {
    uint32_t discovers;
    uint32_t offers;
    uint32_t requests;
    uint32_t acks;
    uint32_t naks;
    uint32_t declines;
    uint32_t releases;
    uint32_t informs;
    uint32_t drops;      /**< 结构损坏 / 非 DHCP / 非本服务器请求 */
} arktcp_dhcps_stats_t;

/** 初始化（幂等）。arktcp_init() 已调用。 */
arktcp_err_t arktcp_dhcps_init(void);

/** 在指定网卡上启动服务端。重复调用会先停止旧实例。 */
arktcp_err_t arktcp_dhcps_start(arktcp_netif_t *netif,
                                const arktcp_dhcps_cfg_t *cfg);

/** 停止并释放 PCB（租约表一并清空）。 */
void arktcp_dhcps_stop(void);

/** 是否正在运行。 */
int arktcp_dhcps_running(void);

/** 添加静态绑定（MAC -> 固定地址）。返回 ERR_MEM 表示槽位已满。 */
arktcp_err_t arktcp_dhcps_add_static(const uint8_t mac[6],
                                     const arktcp_ip4_addr_t *ip);

/** 读取统计。 */
void arktcp_dhcps_stats(arktcp_dhcps_stats_t *out);

/** 租约表快照：返回有效条目数；entries 可为 NULL 只取数量。 */
int arktcp_dhcps_leases(arktcp_dhcps_lease_t *entries, int max_entries);

/** 定时器：清理过期租约。由 arktcp_tmr() 调用。 */
void arktcp_dhcps_tmr(uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_DHCPS_H */

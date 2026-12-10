/**
* @file arktcp_netstat.h
* @brief 可观测性导出：连接表、网卡表与文本快照（netstat 风格）。
*
* 用途：现场没有调试器时，通过串口/日志一次性导出协议栈当前状态：
*   - 每个活动 TCP 连接（含 LISTEN）的五元组、状态、拥塞窗口、队列；
*   - 每个 UDP PCB 的绑定地址与端口；
*   - 每块网卡的地址、MTU、链路标志与收发/丢弃计数。
*
* 设计约定：
*   - 只读、无副作用；不分配内存，不调用 malloc，可在协议栈上下文外调用
*     （但仍需与协议栈同一执行上下文，避免读到半更新状态）；
*   - 快照函数采用「调用方提供缓冲」模式，缓冲不足时截断并保证 NUL 结尾，
*     返回值仍为「实际需要的字节数（不含 NUL）」，便于调用方判断是否被截断；
*   - 全部为可选功能，ARKTCP_CFG_NETSTAT=0 时不编译实现。
*/
#ifndef ARKTCP_NETSTAT_H
#define ARKTCP_NETSTAT_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 协议号（与 IP 头一致） */
#define ARKTCP_NETSTAT_PROTO_TCP 6u
#define ARKTCP_NETSTAT_PROTO_UDP 17u

/** 地址族 */
#define ARKTCP_NETSTAT_AF_INET  4u
#define ARKTCP_NETSTAT_AF_INET6 6u

/** 一条连接/绑定记录。 */
typedef struct arktcp_netstat_entry {
    uint8_t family;             /**< ARKTCP_NETSTAT_AF_xxx */
    uint8_t proto;              /**< ARKTCP_NETSTAT_PROTO_xxx */
    uint8_t state;              /**< TCP 状态（arktcp_tcp_state_t）；UDP 恒 0 */
    uint16_t local_port;        /**< 主机序 */
    uint16_t remote_port;       /**< 主机序；0 表示未连接 */
    arktcp_ip4_addr_t local_ip;
    arktcp_ip4_addr_t remote_ip;
#if ARKTCP_CFG_IP6
    arktcp_ip6_addr_t local_ip6;
    arktcp_ip6_addr_t remote_ip6;
#endif
    uint32_t snd_queued;        /**< TCP 未确认/未发送字节数 */
    uint32_t cwnd;              /**< TCP 拥塞窗口（字节） */
    uint32_t ssthresh;          /**< TCP 慢启动门限（字节） */
    uint16_t mss;               /**< TCP 最大段长（字节） */
    uint16_t rcv_avail;         /**< TCP 接收缓冲中未读字节数 */
} arktcp_netstat_entry_t;

/** 一块网卡的快照。 */
typedef struct arktcp_netstat_netif {
    uint8_t num;
    uint16_t flags;             /**< ARKTCP_NETIF_FLAG_xxx */
    uint8_t hwaddr_len;
    uint8_t hwaddr[ARKTCP_HWADDR_MAX_LEN];
    uint16_t mtu;
    arktcp_ip4_addr_t ip;
    arktcp_ip4_addr_t netmask;
    arktcp_ip4_addr_t gw;
    arktcp_netif_stats_t stats;
} arktcp_netstat_netif_t;

/** 导出连接表。返回「实际存在的记录总数」；out 中最多写入 max 条，
 *  out 为 NULL 或 max<=0 时只计数。 */
int arktcp_netstat_entries(arktcp_netstat_entry_t *out, int max);

/** 导出网卡表。语义同上。 */
int arktcp_netstat_netifs(arktcp_netstat_netif_t *out, int max);

/** 生成文本快照（每个连接/网卡一行，'\n' 分隔）。
 *  @return 需要的字节数（不含结尾 NUL）；len>0 时 buf 总以 NUL 结尾。 */
int arktcp_netstat_format(char *buf, uint32_t len);

/** 协议名（"TCP"/"UDP"）与 TCP 状态名（"LISTEN" 等），用于打印。 */
const char *arktcp_netstat_proto_name(uint8_t proto);
const char *arktcp_netstat_state_name(uint8_t state);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_NETSTAT_H */

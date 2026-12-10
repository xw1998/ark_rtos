/**
* @file arktcp_arp.h
* @brief ARP 表与地址解析。解析期间报文挂在表项等待队列上，
*        超时/表满时按明确规则丢弃并计数，绝不静默泄漏。
*/
#ifndef ARKTCP_ARP_H
#define ARKTCP_ARP_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/** ARP 表项状态 */
#define ARKTCP_ARP_EMPTY   0
#define ARKTCP_ARP_PENDING 1
#define ARKTCP_ARP_STABLE  2

/** 初始化（幂等） */
arktcp_err_t arktcp_arp_init(void);

/** 处理 ARP 帧（payload 从 ARP 头开始，已跳过以太网头） */
arktcp_err_t arktcp_arp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p);

/** 查询 IP 对应 MAC。成功返回 OK 并写 mac；否则 ERR_NOTFOUND。 */
arktcp_err_t arktcp_arp_lookup(arktcp_netif_t *netif,
                               const arktcp_ip4_addr_t *ip, uint8_t *mac);

/** 注入静态 ARP 表项（直连对端/固定拓扑）。成功后可立即发送。 */
arktcp_err_t arktcp_arp_add_static(arktcp_netif_t *netif,
                                   const arktcp_ip4_addr_t *ip,
                                   const uint8_t *mac);

/** 免费 ARP（gratuitous）：广播宣告本机地址，用于上线通告与冲突检测。
 *  对端收到后会刷新其 ARP 缓存；若网络中存在冒用同一地址的主机，
 *  其回应会在本机 arp_input 中置 ARKTCP_NETIF_FLAG_ADDR_CONFLICT。 */
arktcp_err_t arktcp_arp_announce(arktcp_netif_t *netif);

/** ARP 探测（RFC 3927 AutoIP）：发送方地址填 0.0.0.0、目的为广播，
 *  目标地址为 ip。用于在占用地址前确认链路内没有其他主机使用它。 */
arktcp_err_t arktcp_arp_probe(arktcp_netif_t *netif,
                              const arktcp_ip4_addr_t *ip);

/** 清除地址冲突标志（应用确认冲突已处理/属误报时调用）。 */
void arktcp_arp_clear_conflict(arktcp_netif_t *netif);

/** 删除某 IP 的 ARP 表项（含挂起报文）。不存在返回 ERR_NOTFOUND。 */
arktcp_err_t arktcp_arp_remove_static(arktcp_netif_t *netif,
                                      const arktcp_ip4_addr_t *ip);

/** 解析并发送：p 的 payload 从以太网头开始（已预留 14 字节），
 *  若地址未知则挂起该报文并发 ARP 请求。成功后 p 所有权转移。 */
arktcp_err_t arktcp_arp_output(arktcp_netif_t *netif,
                               const arktcp_ip4_addr_t *ip, arktcp_pbuf_t *p);

/** 周期处理（建议 1s 调用一次；内部按时间判断老化/重试）。 */
void arktcp_arp_tmr(uint32_t now_ms);

/** 清空某网卡的 ARP 表项与挂起报文（网卡下线时调用）。 */
void arktcp_arp_netif_flush(arktcp_netif_t *netif);

/** 删除所有表项（测试/重置用） */
void arktcp_arp_flush_all(void);

/** 表项快照（调试/测试） */
typedef struct {
    arktcp_ip4_addr_t ip;
    uint8_t mac[ARKTCP_HWADDR_MAX_LEN];
    uint8_t state;
    uint8_t pending;
    uint32_t age_ms;
} arktcp_arp_entry_info_t;

int arktcp_arp_entry_get(uint8_t index, arktcp_arp_entry_info_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_ARP_H */

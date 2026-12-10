/**
* @file arktcp_udp.h
* @brief UDP 协议与 raw PCB 接口。
*
* 回调约定：recv 回调拥有 pbuf 所有权，必须调用 arktcp_pbuf_free(p)；
* 回调在协议栈上下文中执行，不得阻塞。
*/
#ifndef ARKTCP_UDP_H
#define ARKTCP_UDP_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct arktcp_udp_pcb arktcp_udp_pcb_t;

typedef void (*arktcp_udp_recv_fn)(void *arg, arktcp_udp_pcb_t *pcb,
                                   arktcp_pbuf_t *p,
                                   const arktcp_ip4_addr_t *addr,
                                   uint16_t port);

struct arktcp_udp_pcb {
    struct arktcp_udp_pcb *next;
    arktcp_ip4_addr_t local_ip;
    arktcp_ip4_addr_t remote_ip;
    uint16_t local_port;   /**< 主机序 */
    uint16_t remote_port;  /**< 主机序 */
    uint8_t flags;
    uint8_t tos;           /**< 出站 IP TOS/DSCP 字节（0 = 默认） */
    arktcp_udp_recv_fn recv;
    void *recv_arg;
};

/** 初始化（幂等） */
arktcp_err_t arktcp_udp_init(void);

/** 新建 PCB（从静态表取一项），失败 NULL。 */
arktcp_udp_pcb_t *arktcp_udp_new(void);

/** 释放 PCB。 */
void arktcp_udp_remove(arktcp_udp_pcb_t *pcb);

/** 遍历活动 PCB：prev=NULL 起，返回下一个，遍历结束返回 NULL。 */
arktcp_udp_pcb_t *arktcp_udp_pcb_next(const arktcp_udp_pcb_t *prev);

/** 绑定本地地址/端口。端口 0 表示自动分配。 */
arktcp_err_t arktcp_udp_bind(arktcp_udp_pcb_t *pcb,
                             const arktcp_ip4_addr_t *ip, uint16_t port);

/** 设置默认对端。 */
arktcp_err_t arktcp_udp_connect(arktcp_udp_pcb_t *pcb,
                                const arktcp_ip4_addr_t *ip, uint16_t port);

/** 取消默认对端。 */
void arktcp_udp_disconnect(arktcp_udp_pcb_t *pcb);

/** 设置接收回调。 */
void arktcp_udp_recv(arktcp_udp_pcb_t *pcb, arktcp_udp_recv_fn recv,
                     void *arg);

/** 发送：p 的 payload 即 UDP 载荷，函数消费 p。 */
arktcp_err_t arktcp_udp_sendto(arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                               const arktcp_ip4_addr_t *dst, uint16_t port);

/** 便捷发送：内部把 data 拷进 pbuf。 */
arktcp_err_t arktcp_udp_send(arktcp_udp_pcb_t *pcb,
                             const void *data, uint16_t len);

/** 输入（由 IP 层调用，payload 从 UDP 头开始） */
arktcp_err_t arktcp_udp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                              const arktcp_ip4_addr_t *src,
                              const arktcp_ip4_addr_t *dst);

/** ICMP 差错通知（内部使用） */
void arktcp_udp_icmp_error(const arktcp_ip4_addr_t *src,
                           const arktcp_ip4_addr_t *dst,
                           uint16_t src_port, uint16_t dst_port, int err);

/** 统计 */
typedef struct {
    uint32_t sent;
    uint32_t recv;
    uint32_t drop;
    uint32_t chkerr;
    uint32_t no_pcb;
} arktcp_udp_stats_t;
void arktcp_udp_stats(arktcp_udp_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_UDP_H */

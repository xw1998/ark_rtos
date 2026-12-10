/**
* @file arktcp_tcp.h
* @brief TCP 协议与 raw PCB 接口。
*
* 使用模型（监听端）：
*   pcb = arktcp_tcp_new();
*   arktcp_tcp_bind(pcb, NULL, 80);
*   arktcp_tcp_accept(pcb, on_accept, arg);
*   arktcp_tcp_listen(pcb);
* 在 on_accept 里拿到新 pcb，注册 recv/err 回调，之后用 arktcp_tcp_read()
* 取数据、arktcp_tcp_write() 发数据。
*
* 使用模型（客户端）：
*   pcb = arktcp_tcp_new();
*   arktcp_tcp_connect(pcb, &ip, port);   // 返回 INPROGRESS
*   等 err 回调（ERR_OK=已连接）或轮询 state==ESTABLISHED。
*
* 回调都在协议栈上下文执行，不得阻塞、不得递归调用协议栈。
* 内存：pcb、段控制块、接收缓冲全部来自静态池/RAM 堆，耗尽时返回 ERR_MEM。
*/
#ifndef ARKTCP_TCP_H
#define ARKTCP_TCP_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ARKTCP_TCP_CLOSED = 0,
    ARKTCP_TCP_LISTEN,
    ARKTCP_TCP_SYN_SENT,
    ARKTCP_TCP_SYN_RCVD,
    ARKTCP_TCP_ESTABLISHED,
    ARKTCP_TCP_FIN_WAIT_1,
    ARKTCP_TCP_FIN_WAIT_2,
    ARKTCP_TCP_CLOSE_WAIT,
    ARKTCP_TCP_CLOSING,
    ARKTCP_TCP_LAST_ACK,
    ARKTCP_TCP_TIME_WAIT
} arktcp_tcp_state_t;

/* TCP 头标志 */
#define ARKTCP_TCP_FIN 0x01u
#define ARKTCP_TCP_SYN 0x02u
#define ARKTCP_TCP_RST 0x04u
#define ARKTCP_TCP_PSH 0x08u
#define ARKTCP_TCP_ACK 0x10u
#define ARKTCP_TCP_URG 0x20u
#define ARKTCP_TCP_ECE 0x40u
#define ARKTCP_TCP_CWR 0x80u

/* write flags */
#define ARKTCP_TCP_WRITE_FLAG_COPY    0x01u
#define ARKTCP_TCP_WRITE_FLAG_MORE    0x02u  /* 后续还有数据，暂不推 PSH */

/* 回调返回码 */
#define ARKTCP_TCP_CB_OK    ARKTCP_ERR_OK
#define ARKTCP_TCP_CB_ABRT  ARKTCP_ERR_ABRT

typedef struct arktcp_tcp_pcb arktcp_tcp_pcb_t;

typedef arktcp_err_t (*arktcp_tcp_accept_fn)(void *arg,
                                             arktcp_tcp_pcb_t *newpcb,
                                             arktcp_err_t err);
typedef arktcp_err_t (*arktcp_tcp_recv_fn)(void *arg, arktcp_tcp_pcb_t *pcb,
                                           arktcp_err_t err);
typedef arktcp_err_t (*arktcp_tcp_sent_fn)(void *arg, arktcp_tcp_pcb_t *pcb,
                                           uint16_t space);
typedef void (*arktcp_tcp_err_fn)(void *arg, arktcp_err_t err);
typedef arktcp_err_t (*arktcp_tcp_poll_fn)(void *arg, arktcp_tcp_pcb_t *pcb);

/** 初始化（幂等） */
arktcp_err_t arktcp_tcp_init(void);

/** 新建 pcb。失败返回 NULL。 */
arktcp_tcp_pcb_t *arktcp_tcp_new(void);

/** 绑定本地地址（可为 NULL）与端口（0=自动）。 */
arktcp_err_t arktcp_tcp_bind(arktcp_tcp_pcb_t *pcb,
                             const arktcp_ip4_addr_t *ip, uint16_t port);

/** 主动连接。成功发出 SYN 返回 ERR_INPROGRESS；立即失败返回错误。 */
arktcp_err_t arktcp_tcp_connect(arktcp_tcp_pcb_t *pcb,
                                const arktcp_ip4_addr_t *ip, uint16_t port);

#if ARKTCP_CFG_IP6
/** 绑定到 IPv6 本地地址（NULL = 任意），端口 0 = 自动分配。 */
arktcp_err_t arktcp_tcp_bind6(arktcp_tcp_pcb_t *pcb,
                              const arktcp_ip6_addr_t *ip, uint16_t port);

/** 主动发起 IPv6 TCP 连接。语义同 arktcp_tcp_connect。 */
arktcp_err_t arktcp_tcp_connect6(arktcp_tcp_pcb_t *pcb,
                                 const arktcp_ip6_addr_t *ip, uint16_t port);

/** 是否为 IPv6 连接（1）或 IPv4（0）。 */
int arktcp_tcp_is_ip6(const arktcp_tcp_pcb_t *pcb);

/** 查询 IPv6 本地/对端地址；非 IPv6 连接返回 NULL。 */
const arktcp_ip6_addr_t *arktcp_tcp_local_ip6(const arktcp_tcp_pcb_t *pcb);
const arktcp_ip6_addr_t *arktcp_tcp_remote_ip6(const arktcp_tcp_pcb_t *pcb);

/** IPv6 输入（由 IPv6 层调用）。 */
arktcp_err_t arktcp_tcp6_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip6_addr_t *src,
                               const arktcp_ip6_addr_t *dst);

#if ARKTCP_CFG_TCP_ECN
/** 同上，另带 IPv6 流量类别低 2 位的 ECN 位。 */
arktcp_err_t arktcp_tcp6_input_ecn(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                   const arktcp_ip6_addr_t *src,
                                   const arktcp_ip6_addr_t *dst,
                                   uint8_t ecn_bits);
#endif
#endif

/** 进入监听（pcb 必须已 bind）。 */
arktcp_err_t arktcp_tcp_listen(arktcp_tcp_pcb_t *pcb);

/** 注册 accept 回调。 */
void arktcp_tcp_accept(arktcp_tcp_pcb_t *pcb, arktcp_tcp_accept_fn cb,
                       void *arg);

/** 注册数据可读回调。收到新数据或连接状态变化时调用。 */
void arktcp_tcp_recv_cb(arktcp_tcp_pcb_t *pcb, arktcp_tcp_recv_fn cb,
                        void *arg);

/** 注册发送缓冲腾空回调。 */
void arktcp_tcp_sent_cb(arktcp_tcp_pcb_t *pcb, arktcp_tcp_sent_fn cb,
                        void *arg);

/** 注册致命错误回调（连接被复位/超时/释放时调用）。 */
void arktcp_tcp_err_cb(arktcp_tcp_pcb_t *pcb, arktcp_tcp_err_fn cb, void *arg);

/** 注册周期回调（每 500ms 一次，可用于应用层超时）。 */
void arktcp_tcp_poll_cb(arktcp_tcp_pcb_t *pcb, arktcp_tcp_poll_fn cb,
                        void *arg);

/**
* @brief 写数据。
* @return >=0 实际接受的字节数（可能小于 len，此时调用方应稍后重试剩余部分）；
*         负值为错误（ERR_MEM=发送缓冲满，ERR_CLSD=未连接）。
* @note flags=0 时内部会保留数据副本，调用返回后 data 可复用。
*/
int arktcp_tcp_write(arktcp_tcp_pcb_t *pcb, const void *data, uint16_t len,
                     uint8_t flags);

/** 立即推送已排队数据（清 PSH 延迟）。 */
void arktcp_tcp_output(arktcp_tcp_pcb_t *pcb);

/** 读取接收数据，返回字节数；0 表示暂无数据。 */
int arktcp_tcp_read(arktcp_tcp_pcb_t *pcb, void *buf, uint16_t len);

/** 预读：复制最多 len 字节但不从接收缓冲移除（MSG_PEEK 语义）。 */
int arktcp_tcp_peek(arktcp_tcp_pcb_t *pcb, void *buf, uint16_t len);

/** 应用消费了 len 字节后调用，打开接收窗口。 */
void arktcp_tcp_recved(arktcp_tcp_pcb_t *pcb, uint16_t len);

/** 关闭连接。返回 pcb 表示关闭流程进行中（仍会收到回调）；
 *  返回 NULL 表示 pcb 已被释放。 */
arktcp_tcp_pcb_t *arktcp_tcp_close(arktcp_tcp_pcb_t *pcb);

/** 单向关闭（shutdown 语义）：只发 FIN 不释放 pcb。
 *  how: 0 = SHUT_RD，1 = SHUT_WR，2 = SHUT_RDWR。 */
arktcp_err_t arktcp_tcp_shutdown(arktcp_tcp_pcb_t *pcb, int how);

/** 强制中止（发送 RST），释放 pcb，返回 NULL。 */
arktcp_tcp_pcb_t *arktcp_tcp_abort(arktcp_tcp_pcb_t *pcb);

/** 设置 Nagle 算法（默认开启；关闭 = TCP_NODELAY）。 */
void arktcp_tcp_set_nodelay(arktcp_tcp_pcb_t *pcb, int nodelay);

/** 设置出站 IP TOS/DSCP 字节（ECN 位由协议栈自行覆盖）。 */
void arktcp_tcp_set_tos(arktcp_tcp_pcb_t *pcb, uint8_t tos);

/** 读取当前 TOS/DSCP 字节。 */
uint8_t arktcp_tcp_get_tos(const arktcp_tcp_pcb_t *pcb);

/** 设置保活参数（秒）。idle=0 关闭保活。 */
arktcp_err_t arktcp_tcp_set_keepalive(arktcp_tcp_pcb_t *pcb,
                                      uint16_t idle_s, uint16_t intvl_s,
                                      uint8_t cnt);

/** 查询状态/地址/端口。端口为主机序。 */
arktcp_tcp_state_t arktcp_tcp_state(const arktcp_tcp_pcb_t *pcb);
uint16_t arktcp_tcp_local_port(const arktcp_tcp_pcb_t *pcb);
uint16_t arktcp_tcp_remote_port(const arktcp_tcp_pcb_t *pcb);
const arktcp_ip4_addr_t *arktcp_tcp_local_ip(const arktcp_tcp_pcb_t *pcb);
const arktcp_ip4_addr_t *arktcp_tcp_remote_ip(const arktcp_tcp_pcb_t *pcb);

/** 发送队列中尚未被对端确认的字节数。 */
uint32_t arktcp_tcp_snd_queued(const arktcp_tcp_pcb_t *pcb);

/** 接收缓冲中可用（未读）字节数。 */
uint16_t arktcp_tcp_rcv_avail(const arktcp_tcp_pcb_t *pcb);

/** 当前拥塞窗口 / 慢启动门限（字节），用于诊断与 netstat 导出。 */
uint32_t arktcp_tcp_cwnd(const arktcp_tcp_pcb_t *pcb);
uint32_t arktcp_tcp_ssthresh(const arktcp_tcp_pcb_t *pcb);
uint16_t arktcp_tcp_mss(const arktcp_tcp_pcb_t *pcb);

/** 遍历活动 PCB：prev=NULL 从头开始，返回下一个未关闭的 PCB，遍历结束
 *  返回 NULL。只供观测/诊断使用，遍历期间不得释放 pcb。 */
arktcp_tcp_pcb_t *arktcp_tcp_pcb_next(const arktcp_tcp_pcb_t *prev);

/** 输入（由 IP 层调用，payload 从 TCP 头开始）。 */
arktcp_err_t arktcp_tcp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                              const arktcp_ip4_addr_t *src,
                              const arktcp_ip4_addr_t *dst);

#if ARKTCP_CFG_TCP_ECN
/** 同上，另带 IP 头的 ECN 位（TOS 低 2 位：0=非 ECT，1=ECT(1)，2=ECT(0)，3=CE）。
 *  由 IPv4 层调用，供显式拥塞通知（RFC 3168）判定 CE 标记。 */
arktcp_err_t arktcp_tcp_input_ecn(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                  const arktcp_ip4_addr_t *src,
                                  const arktcp_ip4_addr_t *dst,
                                  uint8_t ecn_bits);
#endif

/** 定时器，建议每 250ms 调用。 */
void arktcp_tcp_tmr(uint32_t now_ms);

/** ICMP 差错通知 */
void arktcp_tcp_icmp_error(const arktcp_ip4_addr_t *src,
                           const arktcp_ip4_addr_t *dst,
                           uint16_t src_port, uint16_t dst_port, int err);

/** 统计 */
typedef struct {
    uint32_t active_opened;
    uint32_t passive_opened;
    uint32_t closed;
    uint32_t retrans;
    uint32_t in_errors;
    uint32_t out_segs;
    uint32_t ecn_negotiated;   /* 握手时成功协商 ECN 的连接数 */
    uint32_t ecn_ce;           /* 收到的 CE 标记段数 */
    uint32_t ecn_ece;          /* 收到的 ECE 确认数 */
    uint32_t syn_dropped;      /* 因 backlog/SYN 配额被拒的 SYN 数 */
    uint32_t syn_timeout;      /* 半开连接超时回收数 */
} arktcp_tcp_stats_t;
void arktcp_tcp_stats(arktcp_tcp_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_TCP_H */

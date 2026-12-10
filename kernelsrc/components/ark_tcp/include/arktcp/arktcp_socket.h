/**
* @file arktcp_socket.h
* @brief BSD 风格非阻塞 socket 兼容层（建立在 TCP/UDP raw API 之上）。
*
* 特性：
*  - 非阻塞语义，调用失败返回负的 arktcp_err_t（没有全局 errno）；
*  - 一个 socket 描述符为小整数句柄（0..ARKTCP_CFG_SOCKET_MAX-1）；
*  - select() 用位图实现，可同时等待多个句柄的可读/可写；
*  - 所有调用都必须在协议栈同一上下文执行（与核心一致）。
*
* 注意：本层不提供 fork/多线程安全，也不做按字节流的超时重传之外的
* 任何可靠性补强——可靠性由 TCP 层负责。
*/
#ifndef ARKTCP_SOCKET_H
#define ARKTCP_SOCKET_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_AF_UNSPEC    0
#define ARKTCP_AF_INET      2
#define ARKTCP_AF_INET6     10
#define ARKTCP_AF_PACKET    17
#define ARKTCP_SOCK_STREAM  1
#define ARKTCP_SOCK_DGRAM   2
#define ARKTCP_SOCK_RAW     3

/** 地址族/类型不匹配等错误统一返回 ARKTCP_ERR_AFNOSUPPORT 等负值 */

/** socket 句柄，-1 表示无效 */
typedef int arktcp_sock_t;

#define ARKTCP_SOCKET_INVALID (-1)

/** 读/写等待位图 */
typedef struct {
    uint32_t rd;  /**< bit i = 句柄 i 可读 */
    uint32_t wr;
    uint32_t er;
} arktcp_fd_set_t;

arktcp_err_t arktcp_socket_init(void);

/** 创建 socket。type: ARKTCP_SOCK_STREAM/DGRAM。 */
arktcp_sock_t arktcp_socket(int domain, int type, int proto);

/** 绑定。ip 可为 NULL（任意地址）；port=0 表示自动分配。 */
arktcp_err_t arktcp_bind(arktcp_sock_t s, const arktcp_ip4_addr_t *ip,
                         uint16_t port);

/** 监听（仅 STREAM）。 */
arktcp_err_t arktcp_listen(arktcp_sock_t s, int backlog);

/** 接受连接（仅 STREAM）。返回新句柄；无连接返回 ERR_WOULDBLOCK。 */
arktcp_sock_t arktcp_accept(arktcp_sock_t s, arktcp_ip4_addr_t *ip,
                            uint16_t *port);

/** 连接。立即成功返回 OK；非阻塞进行中返回 ERR_INPROGRESS。 */
arktcp_err_t arktcp_connect(arktcp_sock_t s, const arktcp_ip4_addr_t *ip,
                            uint16_t port);

/** 发送。返回发送字节数或负错误；ERR_WOULDBLOCK 表示缓冲满。 */
int arktcp_send(arktcp_sock_t s, const void *buf, uint16_t len);

/** 接收。返回字节数；0 表示对端已关闭；ERR_WOULDBLOCK 表示暂无数据。 */
int arktcp_recv(arktcp_sock_t s, void *buf, uint16_t len);

/** 关闭。 */
arktcp_err_t arktcp_close(arktcp_sock_t s);

/** 查询可读/可写/异常，timeout_ms=0 表示不等待。返回就绪句柄数。 */
int arktcp_select(arktcp_fd_set_t *rd, arktcp_fd_set_t *wr,
                  arktcp_fd_set_t *er, uint32_t timeout_ms);

/** 设置 SO_REUSEADDR 语义（UDP 允许同端口绑定到不同本地地址）。 */
arktcp_err_t arktcp_setsockopt_reuseaddr(arktcp_sock_t s, int on);

/** 查询 socket 当前是否已连接（STREAM）。 */
int arktcp_socket_connected(arktcp_sock_t s);

/** 取本地/对端地址端口（主机序端口）。 */
arktcp_err_t arktcp_getpeername(arktcp_sock_t s, arktcp_ip4_addr_t *ip,
                                uint16_t *port);
arktcp_err_t arktcp_getsockname(arktcp_sock_t s, arktcp_ip4_addr_t *ip,
                                uint16_t *port);

/* ---------------- BSD 兼容常量 ---------------- */
/*
 * 数值与 Linux 保持一致，便于应用代码直接迁移（#include <sys/socket.h>
 * 的代码把名字换成 ARKTCP_ 前缀即可）。
 */
#define ARKTCP_SOL_SOCKET       1
#define ARKTCP_IPPROTO_IP       0
#define ARKTCP_IPPROTO_TCP      6
#define ARKTCP_IPPROTO_UDP      17

#define ARKTCP_SO_REUSEADDR     2
#define ARKTCP_SO_ERROR         4
#define ARKTCP_SO_BROADCAST     6
#define ARKTCP_SO_SNDBUF        7
#define ARKTCP_SO_RCVBUF        8
#define ARKTCP_SO_KEEPALIVE     9
#define ARKTCP_SO_LINGER        13
#define ARKTCP_SO_RCVTIMEO      20
#define ARKTCP_SO_SNDTIMEO      21

#define ARKTCP_TCP_NODELAY      1
#define ARKTCP_TCP_KEEPIDLE     4
#define ARKTCP_TCP_KEEPINTVL    5
#define ARKTCP_TCP_KEEPCNT      6

#define ARKTCP_IP_MULTICAST_IF  32
#define ARKTCP_IP_MULTICAST_TTL 33
#define ARKTCP_IP_MULTICAST_LOOP 34
#define ARKTCP_IP_ADD_MEMBERSHIP 35
#define ARKTCP_IP_DROP_MEMBERSHIP 36

#define ARKTCP_SO_TYPE          3
#define ARKTCP_SO_PRIORITY      12
#define ARKTCP_SO_RCVLOWAT      18
#define ARKTCP_SO_SNDLOWAT      19
#define ARKTCP_SO_ACCEPTCONN    30
#define ARKTCP_SO_PROTOCOL      38
#define ARKTCP_SO_DOMAIN        39
#define ARKTCP_SO_TOS           1

#define ARKTCP_IP_TOS           1
#define ARKTCP_IP_TTL           2

#define ARKTCP_MSG_OOB          0x0001
#define ARKTCP_MSG_PEEK         0x0002
#define ARKTCP_MSG_DONTROUTE    0x0004
#define ARKTCP_MSG_DONTWAIT     0x0040
#define ARKTCP_MSG_NOSIGNAL     0x4000
#define ARKTCP_MSG_MORE         0x8000

#define ARKTCP_SHUT_RD          0
#define ARKTCP_SHUT_WR          1
#define ARKTCP_SHUT_RDWR        2

#define ARKTCP_F_GETFL          3
#define ARKTCP_F_SETFL          4
#define ARKTCP_O_NONBLOCK       0x0008

#define ARKTCP_POLLIN           0x0001
#define ARKTCP_POLLOUT          0x0004
#define ARKTCP_POLLERR          0x0008
#define ARKTCP_POLLHUP          0x0010
#define ARKTCP_POLLNVAL         0x0020

#define ARKTCP_AI_PASSIVE       0x0001
#define ARKTCP_AI_NUMERICHOST   0x0004
#define ARKTCP_AI_NUMERICSERV   0x0400

/** 分散/聚集 I/O 片段 */
typedef struct arktcp_iovec {
    void *base;
    uint16_t len;
} arktcp_iovec_t;

/** poll 事件（fd 为 arktcp_sock_t） */
typedef struct arktcp_pollfd {
    arktcp_sock_t fd;
    int16_t events;
    int16_t revents;
} arktcp_pollfd_t;

/** struct timeval 兼容 */
typedef struct arktcp_timeval {
    int32_t tv_sec;
    int32_t tv_usec;
} arktcp_timeval_t;

/** struct linger 兼容 */
typedef struct arktcp_linger {
    int32_t l_onoff;
    int32_t l_linger;
} arktcp_linger_t;

/** struct ip_mreq 兼容（interface 为 0 表示任意接口） */
typedef struct arktcp_ip_mreq {
    arktcp_ip4_addr_t imr_multiaddr;
    arktcp_ip4_addr_t imr_interface;
} arktcp_ip_mreq_t;

/** getaddrinfo 结果（静态池，最多 ARKTCP_CFG_ADDRINFO_MAX 条） */
typedef struct arktcp_addrinfo {
    int32_t ai_flags;
    int32_t ai_family;
    int32_t ai_socktype;
    int32_t ai_protocol;
    uint16_t ai_port;                 /**< 主机序端口 */
    struct arktcp_addrinfo *ai_next;
    union {
        arktcp_ip4_addr_t v4;
        arktcp_ip6_addr_t v6;
    } ai_addr;
} arktcp_addrinfo_t;

/** 无连接发送（DGRAM 专用；STREAM 忽略 addr 等价 send）。 */
int arktcp_sendto(arktcp_sock_t s, const void *buf, uint16_t len,
                  const void *addr, uint16_t port);

/** 接收并取回源地址（DGRAM 取回本报文源；STREAM 取对端地址）。 */
int arktcp_recvfrom(arktcp_sock_t s, void *buf, uint16_t len,
                    void *addr, uint16_t *port);

/** 带 flags 的接收：支持 ARKTCP_MSG_PEEK（DGRAM 预读不消费；
 *  STREAM 复制但不推进读指针）与 ARKTCP_MSG_DONTWAIT（本层恒非阻塞）。 */
int arktcp_recv_ex(arktcp_sock_t s, void *buf, uint16_t len, int flags);

/** 分散发送：iov 依次串接，返回已消费字节数。 */
int arktcp_sendmsg(arktcp_sock_t s, const arktcp_iovec_t *iov, int iovcnt);

/** 聚集接收：依次填满 iov，返回总字节数（DGRAM 超出部分截断）。 */
int arktcp_recvmsg(arktcp_sock_t s, arktcp_iovec_t *iov, int iovcnt);

/** 单向关闭：SHUT_WR 发 FIN，SHUT_RD 后 recv 返回 0。 */
arktcp_err_t arktcp_shutdown(arktcp_sock_t s, int how);

/** poll 语义（timeout_ms 仅作记录：本层不阻塞，由调用方决定等待节奏）。
 *  @return 就绪条目数；0 表示无就绪；负值为错误。 */
int arktcp_socket_poll(arktcp_pollfd_t *fds, int nfds, uint32_t timeout_ms);

/** 通用选项设置。level/optname 见上文 ARKTCP_SO_* / ARKTCP_TCP_* /
 *  ARKTCP_IP_*。返回 0 成功，负值为 arktcp_err_t。 */
int arktcp_setsockopt(arktcp_sock_t s, int level, int optname,
                      const void *optval, uint32_t optlen);

/** 通用选项读取；*optlen 传入缓冲大小，返回实际长度（int32_t）。 */
int arktcp_getsockopt(arktcp_sock_t s, int level, int optname,
                      void *optval, uint32_t *optlen);

/** fcntl 兼容：只支持 F_GETFL / F_SETFL 的 O_NONBLOCK 位。
 *  Ark TCP 本身始终非阻塞，这里只记录应用设置以便 F_GETFL 回读。 */
int arktcp_fcntl(arktcp_sock_t s, int cmd, int arg);

/** 阻塞式地址解析（内部用 arktcp_port_idle 让出 CPU，需要 port 实现）。
 *  node 可为字面量或域名；service 为十进制端口字符串。 */
int arktcp_getaddrinfo(const char *node, const char *service,
                       const arktcp_addrinfo_t *hints,
                       arktcp_addrinfo_t **res);

/** 释放 getaddrinfo 结果。 */
void arktcp_freeaddrinfo(arktcp_addrinfo_t *res);

/* ---------------- ioctl（BSD 兼容，需 ARKTCP_CFG_IOCTL） ------------- */
/*
 * 提供 SIOCGIFxx / SIOCSIFxx 子集，用于配置/查询网卡。ifreq 名字容量 8 字节
 * （含 NUL），与 ARKTCP_CFG_NETIF_NAME_MAX 一致；名字为空时按 socket 的
 * 本地地址反查网卡。
 */
#define ARKTCP_IFNAMSIZ          8

#define ARKTCP_SIOCGIFNAME       0x8910
#define ARKTCP_SIOCGIFINDEX      0x8933
#define ARKTCP_SIOCGIFFLAGS      0x8913
#define ARKTCP_SIOCSIFFLAGS      0x8914
#define ARKTCP_SIOCGIFADDR       0x8915
#define ARKTCP_SIOCSIFADDR       0x8916
#define ARKTCP_SIOCGIFBRDADDR    0x8919
#define ARKTCP_SIOCGIFNETMASK    0x891B
#define ARKTCP_SIOCSIFNETMASK    0x891C
#define ARKTCP_SIOCGIFMTU        0x8921
#define ARKTCP_SIOCSIFMTU        0x8922
#define ARKTCP_SIOCGIFHWADDR     0x8927

#define ARKTCP_IFF_UP            0x0001
#define ARKTCP_IFF_BROADCAST     0x0002
#define ARKTCP_IFF_LOOPBACK      0x0008
#define ARKTCP_IFF_RUNNING       0x0040
#define ARKTCP_IFF_PROMISC       0x0100

typedef struct arktcp_ifreq {
    char ifr_name[ARKTCP_IFNAMSIZ];
    union {
        arktcp_ip4_addr_t addr;      /**< SIOCGIFADDR / SIOCGIFNETMASK */
        uint32_t flags;              /**< SIOCGIFFLAGS */
        int32_t mtu;                 /**< SIOCGIFMTU / SIOCSIFMTU */
        int32_t index;               /**< SIOCGIFINDEX */
        struct {
            uint8_t len;
            uint8_t mac[ARKTCP_HWADDR_MAX_LEN]; /**< SIOCGIFHWADDR */
        } hwaddr;
    } ifr_ifru;
} arktcp_ifreq_t;

/** BSD ioctl 子集。成功返回 0，失败返回负的 arktcp_err_t。 */
int arktcp_ioctl(arktcp_sock_t s, uint32_t req, void *arg);

/* ---------------- AF_PACKET 原始帧 socket（需 ARKTCP_CFG_PACKET_SOCKET） - */
/*
 * arktcp_socket(ARKTCP_AF_PACKET, ARKTCP_SOCK_RAW, 0) 创建；用
 * arktcp_packet_bind() 指定接口（0xFF = 所有接口），arktcp_recv() 取整帧，
 * arktcp_packet_send() 发整帧（含链路头）。单帧缓冲：未取走时后续帧丢弃。
 */
arktcp_err_t arktcp_packet_bind(arktcp_sock_t s, uint8_t ifindex);

/** 发送完整链路帧。ifindex=0xFF 时用 bind 指定的接口（未指定则错误）。 */
int arktcp_packet_send(arktcp_sock_t s, uint8_t ifindex, const void *frame,
                       uint16_t len);

/* ---------------- IPv6（双栈，需 ARKTCP_CFG_IP6） ---------------- */
/*
 * IPv6 socket 用 arktcp_socket(ARKTCP_AF_INET6, type, 0) 创建；其上调用
 * bind6/connect6/accept6/get*name6。把 IPv4 socket 传给 *6 接口，或把 IPv6
 * socket 传给 IPv4 接口，均返回 ARKTCP_ERR_AFNOSUPPORT。
 */

#if ARKTCP_CFG_IP6

arktcp_err_t arktcp_bind6(arktcp_sock_t s, const arktcp_ip6_addr_t *ip,
                          uint16_t port);
arktcp_err_t arktcp_connect6(arktcp_sock_t s, const arktcp_ip6_addr_t *ip,
                             uint16_t port);
arktcp_sock_t arktcp_accept6(arktcp_sock_t s, arktcp_ip6_addr_t *ip,
                             uint16_t *port);
arktcp_err_t arktcp_getpeername6(arktcp_sock_t s, arktcp_ip6_addr_t *ip,
                                 uint16_t *port);
arktcp_err_t arktcp_getsockname6(arktcp_sock_t s, arktcp_ip6_addr_t *ip,
                                 uint16_t *port);

#else /* !ARKTCP_CFG_IP6 */

static inline arktcp_err_t arktcp_bind6(arktcp_sock_t s,
                                        const arktcp_ip6_addr_t *ip,
                                        uint16_t port)
{
    ARKTCP_UNUSED(s);
    ARKTCP_UNUSED(ip);
    ARKTCP_UNUSED(port);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_err_t arktcp_connect6(arktcp_sock_t s,
                                           const arktcp_ip6_addr_t *ip,
                                           uint16_t port)
{
    ARKTCP_UNUSED(s);
    ARKTCP_UNUSED(ip);
    ARKTCP_UNUSED(port);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_sock_t arktcp_accept6(arktcp_sock_t s,
                                           arktcp_ip6_addr_t *ip,
                                           uint16_t *port)
{
    ARKTCP_UNUSED(s);
    ARKTCP_UNUSED(ip);
    ARKTCP_UNUSED(port);
    return ARKTCP_SOCKET_INVALID;
}
static inline arktcp_err_t arktcp_getpeername6(arktcp_sock_t s,
                                               arktcp_ip6_addr_t *ip,
                                               uint16_t *port)
{
    ARKTCP_UNUSED(s);
    ARKTCP_UNUSED(ip);
    ARKTCP_UNUSED(port);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_err_t arktcp_getsockname6(arktcp_sock_t s,
                                               arktcp_ip6_addr_t *ip,
                                               uint16_t *port)
{
    ARKTCP_UNUSED(s);
    ARKTCP_UNUSED(ip);
    ARKTCP_UNUSED(port);
    return ARKTCP_ERR_AFNOSUPPORT;
}

#endif /* ARKTCP_CFG_IP6 */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_SOCKET_H */

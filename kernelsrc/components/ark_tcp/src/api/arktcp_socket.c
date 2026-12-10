/**
* @file arktcp_socket.c
* @brief BSD 风格非阻塞 socket 封装。
*
* 说明：
*   - 句柄是小整数，直接索引静态表，没有动态分配；
*   - TCP 数据仍保存在 TCP 层接收缓冲里，recv() 读走后再调 recved 打开窗口；
*   - UDP 每个 socket 只缓存一个报文（超过缓冲则丢弃并计数），这是
*     嵌入式场景下最可预测的语义：应用必须及时 recv；
*   - 所有函数都在协议栈上下文调用，不做任何加锁。
*/
#include "arktcp.h"
#include "arktcp_socket.h"
#include "arktcp_tcp.h"
#include "arktcp_udp.h"
#include "arktcp_udp6.h"

#include <string.h>

#define SOCK_UDP_BUF 1472u
#define SOCK_ACCEPT_QUEUE 4u

typedef struct {
    uint8_t used;
    uint8_t type;
    uint8_t family;          /**< ARKTCP_AF_INET / ARKTCP_AF_INET6 */
    uint8_t readable;
    uint8_t writable;
    uint8_t err;
    uint8_t closing;
    uint8_t nonblock;        /**< fcntl O_NONBLOCK（本层始终非阻塞，仅回读） */
    uint8_t reuseaddr;       /**< SO_REUSEADDR */
    uint8_t broadcast;       /**< SO_BROADCAST */
    uint8_t read_shut;       /**< shutdown(SHUT_RD) 后 recv 返回 0 */
    uint8_t write_shut;      /**< shutdown(SHUT_WR) 已发 FIN */
    uint8_t keepalive;       /**< SO_KEEPALIVE */
    uint8_t nodelay;         /**< TCP_NODELAY */
    uint8_t mcast_ttl;       /**< IP_MULTICAST_TTL */
    uint8_t mcast_loop;      /**< IP_MULTICAST_LOOP */
    uint8_t linger_on;       /**< SO_LINGER */
    uint8_t tos;             /**< SO_TOS / IP_TOS（出站 DSCP，ECN 由传输层合成） */
    uint16_t rcvlowat;       /**< SO_RCVLOWAT（仅记录，select 语义未强制） */
    uint8_t priority;        /**< SO_PRIORITY（仅记录） */
    int32_t linger_s;
    uint32_t rcvtimeo_ms;    /**< SO_RCVTIMEO（毫秒） */
    uint32_t sndtimeo_ms;    /**< SO_SNDTIMEO（毫秒） */
    uint16_t keep_idle;      /**< TCP_KEEPIDLE（秒，0 = 用默认） */
    uint16_t keep_intvl;     /**< TCP_KEEPINTVL */
    uint8_t keep_cnt;        /**< TCP_KEEPCNT */
    arktcp_ip4_addr_t mcast_if;  /**< IP_MULTICAST_IF */
    arktcp_err_t last_err;

    arktcp_tcp_pcb_t *tcp;
    arktcp_udp_pcb_t *udp;
    arktcp_udp6_pcb_t *udp6;

    arktcp_ip4_addr_t rip;
    arktcp_ip4_addr_t lip;
    arktcp_ip6_addr_t rip6;
    arktcp_ip6_addr_t lip6;
    uint16_t rport;
    uint16_t lport;

    uint16_t udp_len;
    uint8_t udp_buf[SOCK_UDP_BUF];

    uint8_t accept_head;
    uint8_t accept_count;
    int8_t accept_queue[SOCK_ACCEPT_QUEUE];

#if ARKTCP_CFG_PACKET_SOCKET
    int16_t pkt_ifindex;     /**< AF_PACKET 绑定接口序号；-1 = 所有接口 */
    uint16_t pkt_len;        /**< 当前缓存的原始帧长度 */
    arktcp_netif_t *pkt_netif; /**< 缓存帧来源网卡 */
#endif
} sock_t;

static sock_t g_socks[ARKTCP_CFG_SOCKET_MAX];

#if ARKTCP_CFG_PACKET_SOCKET
/* 原始帧单缓冲：同一时刻只保留一帧，未取走则后续帧丢弃（可预测语义）。 */
static uint8_t g_pkt_buf[ARKTCP_CFG_PACKET_SOCKET_BUF];
static uint8_t g_pkt_used;

void arktcp_packet_input(arktcp_netif_t *netif, arktcp_pbuf_t *p)
{
    uint8_t i;

    if (g_pkt_used || netif == NULL || p == NULL) {
        return;
    }
    for (i = 0; i < ARKTCP_CFG_SOCKET_MAX; i++) {
        sock_t *so = &g_socks[i];
        if (!so->used || so->family != ARKTCP_AF_PACKET) {
            continue;
        }
        if (so->pkt_ifindex >= 0 && so->pkt_ifindex != (int16_t)netif->num) {
            continue;
        }
        {
            uint16_t n = arktcp_pbuf_totlen(p);
            if (n > (uint16_t)sizeof(g_pkt_buf)) {
                n = (uint16_t)sizeof(g_pkt_buf);
            }
            (void)arktcp_pbuf_copy_partial(p, g_pkt_buf, n, 0u);
            so->pkt_netif = netif;
            so->pkt_len = n;
            so->readable = 1;
            g_pkt_used = 1u;
        }
        return;
    }
}
#endif

arktcp_err_t arktcp_socket_init(void)
{
    memset(g_socks, 0, sizeof(g_socks));
    return ARKTCP_ERR_OK;
}

static sock_t *sock_get(arktcp_sock_t s)
{
    if (s < 0 || s >= ARKTCP_CFG_SOCKET_MAX) {
        return NULL;
    }
    if (!g_socks[s].used) {
        return NULL;
    }
    return &g_socks[s];
}

static sock_t *sock_alloc(void)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_SOCKET_MAX; i++) {
        if (!g_socks[i].used) {
            memset(&g_socks[i], 0, sizeof(g_socks[i]));
            g_socks[i].used = 1;
            g_socks[i].writable = 1;
            return &g_socks[i];
        }
    }
    return NULL;
}

static int sock_index(const sock_t *s)
{
    return (int)(s - g_socks);
}

/* ---------------------------------------------------------------- */
/* TCP 回调                                                          */
/* ---------------------------------------------------------------- */
static arktcp_err_t sock_tcp_recv_cb(void *arg, arktcp_tcp_pcb_t *pcb,
                                     arktcp_err_t err)
{
    sock_t *s = (sock_t *)arg;
    ARKTCP_UNUSED(pcb);
    if (s == NULL) {
        return ARKTCP_ERR_ABRT;
    }
    if (err == ARKTCP_ERR_OK) {
        s->readable = 1;
        s->writable = 1;
    } else {
        s->last_err = err;
        s->err = 1;
        s->readable = 1;
    }
    return ARKTCP_ERR_OK;
}

static arktcp_err_t sock_tcp_sent_cb(void *arg, arktcp_tcp_pcb_t *pcb,
                                     uint16_t space)
{
    sock_t *s = (sock_t *)arg;
    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(space);
    if (s != NULL) {
        s->writable = 1;
    }
    return ARKTCP_ERR_OK;
}

static void sock_tcp_err_cb(void *arg, arktcp_err_t err)
{
    sock_t *s = (sock_t *)arg;
    if (s == NULL) {
        return;
    }
    s->last_err = err;
    s->err = 1;
    s->readable = 1;
    s->tcp = NULL;
}

static arktcp_err_t sock_tcp_accept_cb(void *arg, arktcp_tcp_pcb_t *newpcb,
                                       arktcp_err_t err)
{
    sock_t *listener = (sock_t *)arg;
    sock_t *ns;

    if (err != ARKTCP_ERR_OK || newpcb == NULL) {
        return ARKTCP_ERR_OK;
    }
    if (listener == NULL || listener->accept_count >= SOCK_ACCEPT_QUEUE) {
        arktcp_tcp_abort(newpcb);
        return ARKTCP_ERR_OK;
    }
    ns = sock_alloc();
    if (ns == NULL) {
        arktcp_tcp_abort(newpcb);
        return ARKTCP_ERR_OK;
    }
    ns->type = ARKTCP_SOCK_STREAM;
    ns->tcp = newpcb;
    ns->rport = arktcp_tcp_remote_port(newpcb);
    ns->lport = arktcp_tcp_local_port(newpcb);
#if ARKTCP_CFG_IP6
    if (arktcp_tcp_is_ip6(newpcb)) {
        const arktcp_ip6_addr_t *rip6 = arktcp_tcp_remote_ip6(newpcb);
        const arktcp_ip6_addr_t *lip6 = arktcp_tcp_local_ip6(newpcb);
        ns->family = ARKTCP_AF_INET6;
        if (rip6 != NULL) {
            ns->rip6 = *rip6;
        }
        if (lip6 != NULL) {
            ns->lip6 = *lip6;
        }
    } else
#endif
    {
        ns->family = ARKTCP_AF_INET;
        ns->rip = *arktcp_tcp_remote_ip(newpcb);
        ns->lip = *arktcp_tcp_local_ip(newpcb);
    }
    ns->readable = 1;
    arktcp_tcp_recv_cb(newpcb, sock_tcp_recv_cb, ns);
    arktcp_tcp_sent_cb(newpcb, sock_tcp_sent_cb, ns);
    arktcp_tcp_err_cb(newpcb, sock_tcp_err_cb, ns);
    listener->accept_queue[(listener->accept_head + listener->accept_count) %
                           SOCK_ACCEPT_QUEUE] = (int8_t)sock_index(ns);
    listener->accept_count++;
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* UDP 回调                                                          */
/* ---------------------------------------------------------------- */
static void sock_udp_recv_cb(void *arg, arktcp_udp_pcb_t *pcb,
                             arktcp_pbuf_t *p,
                             const arktcp_ip4_addr_t *addr, uint16_t port)
{
    sock_t *s = (sock_t *)arg;
    ARKTCP_UNUSED(pcb);
    if (s == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return;
    }
    if (p->tot_len > SOCK_UDP_BUF) {
        arktcp_pbuf_free(p);
        return;
    }
    if (p->tot_len > 0u &&
        arktcp_pbuf_copy_partial(p, s->udp_buf, p->tot_len, 0) != p->tot_len) {
        arktcp_pbuf_free(p);
        return;
    }
    s->udp_len = p->tot_len;
    s->rip = *addr;
    s->rport = port;
    s->readable = 1;
    arktcp_pbuf_free(p);
}

#if ARKTCP_CFG_IP6
static void sock_udp6_recv_cb(void *arg, arktcp_udp6_pcb_t *pcb,
                              arktcp_pbuf_t *p,
                              const arktcp_ip6_addr_t *addr, uint16_t port)
{
    sock_t *s = (sock_t *)arg;
    ARKTCP_UNUSED(pcb);
    if (s == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return;
    }
    if (p->tot_len > SOCK_UDP_BUF) {
        arktcp_pbuf_free(p);
        return;
    }
    if (p->tot_len > 0u &&
        arktcp_pbuf_copy_partial(p, s->udp_buf, p->tot_len, 0) != p->tot_len) {
        arktcp_pbuf_free(p);
        return;
    }
    s->udp_len = p->tot_len;
    s->rip6 = *addr;
    s->rport = port;
    s->readable = 1;
    arktcp_pbuf_free(p);
}
#endif /* ARKTCP_CFG_IP6 */

/* ---------------------------------------------------------------- */
/* 公共 API                                                          */
/* ---------------------------------------------------------------- */
arktcp_sock_t arktcp_socket(int domain, int type, int proto)
{
    sock_t *s;

    ARKTCP_UNUSED(proto);
#if ARKTCP_CFG_PACKET_SOCKET
    if (domain == ARKTCP_AF_PACKET) {
        if (type != ARKTCP_SOCK_RAW) {
            return ARKTCP_SOCKET_INVALID;
        }
        s = sock_alloc();
        if (s == NULL) {
            return ARKTCP_SOCKET_INVALID;
        }
        s->type = (uint8_t)type;
        s->family = (uint8_t)domain;
        s->pkt_ifindex = -1;
        s->pkt_len = 0u;
        return (arktcp_sock_t)sock_index(s);
    }
#endif
    if (domain != ARKTCP_AF_INET && domain != ARKTCP_AF_INET6) {
        return ARKTCP_SOCKET_INVALID;
    }
    if (type != ARKTCP_SOCK_STREAM && type != ARKTCP_SOCK_DGRAM) {
        return ARKTCP_SOCKET_INVALID;
    }
    if (domain == ARKTCP_AF_INET6 && !ARKTCP_CFG_IP6) {
        return ARKTCP_SOCKET_INVALID;
    }
    s = sock_alloc();
    if (s == NULL) {
        return ARKTCP_SOCKET_INVALID;
    }
    s->type = (uint8_t)type;
    s->family = (uint8_t)domain;
    if (type == ARKTCP_SOCK_STREAM) {
        s->tcp = arktcp_tcp_new();
        if (s->tcp == NULL) {
            s->used = 0;
            return ARKTCP_SOCKET_INVALID;
        }
        s->writable = 0;
        arktcp_tcp_recv_cb(s->tcp, sock_tcp_recv_cb, s);
        arktcp_tcp_sent_cb(s->tcp, sock_tcp_sent_cb, s);
        arktcp_tcp_err_cb(s->tcp, sock_tcp_err_cb, s);
    } else if (domain == ARKTCP_AF_INET6) {
#if ARKTCP_CFG_IP6
        s->udp6 = arktcp_udp6_new();
        if (s->udp6 == NULL) {
            s->used = 0;
            return ARKTCP_SOCKET_INVALID;
        }
        arktcp_udp6_recv(s->udp6, sock_udp6_recv_cb, s);
#else
        s->used = 0;
        return ARKTCP_SOCKET_INVALID;
#endif
    } else {
        s->udp = arktcp_udp_new();
        if (s->udp == NULL) {
            s->used = 0;
            return ARKTCP_SOCKET_INVALID;
        }
        arktcp_udp_recv(s->udp, sock_udp_recv_cb, s);
    }
    return (arktcp_sock_t)sock_index(s);
}

arktcp_err_t arktcp_bind(arktcp_sock_t s, const arktcp_ip4_addr_t *ip,
                         uint16_t port)
{
    sock_t *so = sock_get(s);
    if (so == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (so->family != ARKTCP_AF_INET) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    if (so->type == ARKTCP_SOCK_STREAM) {
        arktcp_err_t err = arktcp_tcp_bind(so->tcp, ip, port);
        if (err == ARKTCP_ERR_OK) {
            so->lport = arktcp_tcp_local_port(so->tcp);
            if (ip != NULL) {
                so->lip = *ip;
            }
        }
        return err;
    }
    {
        arktcp_err_t err = arktcp_udp_bind(so->udp, ip, port);
        if (err == ARKTCP_ERR_OK) {
            so->lport = so->udp->local_port;
            if (ip != NULL) {
                so->lip = *ip;
            }
        }
        return err;
    }
}

arktcp_err_t arktcp_listen(arktcp_sock_t s, int backlog)
{
    sock_t *so = sock_get(s);
    if (so == NULL || so->type != ARKTCP_SOCK_STREAM) {
        return ARKTCP_ERR_VAL;
    }
    ARKTCP_UNUSED(backlog);
    arktcp_tcp_accept(so->tcp, sock_tcp_accept_cb, so);
    return arktcp_tcp_listen(so->tcp);
}

arktcp_sock_t arktcp_accept(arktcp_sock_t s, arktcp_ip4_addr_t *ip,
                            uint16_t *port)
{
    sock_t *so = sock_get(s);
    sock_t *ns;
    int8_t idx;

    if (so == NULL || so->type != ARKTCP_SOCK_STREAM) {
        return ARKTCP_SOCKET_INVALID;
    }
    if (so->family != ARKTCP_AF_INET) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    if (so->accept_count == 0u) {
        return ARKTCP_SOCKET_INVALID;
    }
    idx = so->accept_queue[so->accept_head];
    so->accept_head = (uint8_t)((so->accept_head + 1u) % SOCK_ACCEPT_QUEUE);
    so->accept_count--;
    ns = sock_get(idx);
    if (ns == NULL) {
        return ARKTCP_SOCKET_INVALID;
    }
    if (ip != NULL) {
        *ip = ns->rip;
    }
    if (port != NULL) {
        *port = ns->rport;
    }
    return idx;
}

arktcp_err_t arktcp_connect(arktcp_sock_t s, const arktcp_ip4_addr_t *ip,
                            uint16_t port)
{
    sock_t *so = sock_get(s);
    if (so == NULL || ip == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (so->family != ARKTCP_AF_INET) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    if (so->type == ARKTCP_SOCK_STREAM) {
        so->rip = *ip;
        so->rport = port;
        so->writable = 0;
        so->readable = 0;
        return arktcp_tcp_connect(so->tcp, ip, port);
    }
    so->rip = *ip;
    so->rport = port;
    return arktcp_udp_connect(so->udp, ip, port);
}

int arktcp_send(arktcp_sock_t s, const void *buf, uint16_t len)
{
    sock_t *so = sock_get(s);
    if (so == NULL || (buf == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    if (so->type == ARKTCP_SOCK_STREAM) {
        int n;
        if (so->tcp == NULL) {
            return ARKTCP_ERR_CLSD;
        }
        if (!so->writable && arktcp_tcp_snd_queued(so->tcp) >=
            ARKTCP_CFG_TCP_SND_BUF) {
            return ARKTCP_ERR_WOULDBLOCK;
        }
        n = arktcp_tcp_write(so->tcp, buf, len, 0);
        if (n >= 0 && (uint16_t)n == len) {
            so->writable = 0;
        }
        return n;
    }
    if (so->family == ARKTCP_AF_INET6) {
#if ARKTCP_CFG_IP6
        if (so->udp6 == NULL || so->rport == 0u) {
            return ARKTCP_ERR_CONN;
        }
        return arktcp_udp6_sendto(so->udp6, buf, len, &so->rip6, so->rport,
                                  NULL) == ARKTCP_ERR_OK ?
               (int)len : ARKTCP_ERR_MEM;
#else
        return ARKTCP_ERR_AFNOSUPPORT;
#endif
    }
    if (so->udp == NULL || so->rport == 0u) {
        return ARKTCP_ERR_CONN;
    }
    return arktcp_udp_send(so->udp, buf, len) == ARKTCP_ERR_OK ?
           (int)len : ARKTCP_ERR_MEM;
}

int arktcp_recv(arktcp_sock_t s, void *buf, uint16_t len)
{
    sock_t *so = sock_get(s);
    if (so == NULL || buf == NULL) {
        return ARKTCP_ERR_VAL;
    }
#if ARKTCP_CFG_PACKET_SOCKET
    if (so->family == ARKTCP_AF_PACKET) {
        uint16_t n;
        if (so->pkt_len == 0u) {
            return so->readable ? 0 : ARKTCP_ERR_WOULDBLOCK;
        }
        n = (so->pkt_len < len) ? so->pkt_len : len;
        memcpy(buf, g_pkt_buf, n);
        so->pkt_len = 0u;
        so->pkt_netif = NULL;
        so->readable = 0;
        g_pkt_used = 0u;
        return (int)n;
    }
#endif
    if (so->type == ARKTCP_SOCK_STREAM) {
        int n;
        if (so->tcp == NULL) {
            return 0;             /* 已被对端关闭 */
        }
        if (so->read_shut) {
            return 0;             /* shutdown(SHUT_RD) 后不再交付数据 */
        }
        n = arktcp_tcp_read(so->tcp, buf, len);
        if (n > 0) {
            arktcp_tcp_recved(so->tcp, (uint16_t)n);
        }
        if (n < (int)len) {
            so->readable = 0;
        }
        return n;
    }
    if (so->udp_len == 0u) {
        if (!so->readable) {
            return ARKTCP_ERR_WOULDBLOCK;
        }
        return 0;
    }
    {
        uint16_t n = (so->udp_len < len) ? so->udp_len : len;
        memcpy(buf, so->udp_buf, n);
        so->udp_len = 0;
        so->readable = 0;
        return (int)n;
    }
}

int arktcp_recv_ex(arktcp_sock_t s, void *buf, uint16_t len, int flags)
{
    sock_t *so = sock_get(s);

    if (so == NULL || buf == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if ((flags & ARKTCP_MSG_PEEK) != 0) {
#if ARKTCP_CFG_PACKET_SOCKET
        if (so->family == ARKTCP_AF_PACKET) {
            uint16_t n;
            if (so->pkt_len == 0u) {
                return so->readable ? 0 : ARKTCP_ERR_WOULDBLOCK;
            }
            n = (so->pkt_len < len) ? so->pkt_len : len;
            memcpy(buf, g_pkt_buf, n);
            return (int)n;
        }
#endif
        if (so->type == ARKTCP_SOCK_STREAM) {
            if (so->tcp == NULL || so->read_shut) {
                return 0;
            }
            return arktcp_tcp_peek(so->tcp, buf, len);
        }
        if (so->udp_len == 0u) {
            return so->readable ? 0 : ARKTCP_ERR_WOULDBLOCK;
        }
        {
            uint16_t n = (so->udp_len < len) ? so->udp_len : len;
            memcpy(buf, so->udp_buf, n);
            return (int)n;
        }
    }
    return arktcp_recv(s, buf, len);
}

arktcp_err_t arktcp_close(arktcp_sock_t s)
{
    sock_t *so = sock_get(s);
    if (so == NULL) {
        return ARKTCP_ERR_VAL;
    }
#if ARKTCP_CFG_PACKET_SOCKET
    if (so->family == ARKTCP_AF_PACKET) {
        if (so->pkt_len > 0u) {
            so->pkt_len = 0u;
            g_pkt_used = 0u;
        }
        so->used = 0;
        return ARKTCP_ERR_OK;
    }
#endif
    if (so->type == ARKTCP_SOCK_STREAM) {
        if (so->tcp != NULL) {
            so->tcp = arktcp_tcp_close(so->tcp);
        }
    } else if (so->udp != NULL) {
        arktcp_udp_remove(so->udp);
        so->udp = NULL;
    } else if (so->udp6 != NULL) {
#if ARKTCP_CFG_IP6
        arktcp_udp6_remove(so->udp6);
#endif
        so->udp6 = NULL;
    }
    if (so->tcp == NULL) {
        so->used = 0;
    } else {
        so->closing = 1;
    }
    return ARKTCP_ERR_OK;
}

int arktcp_select(arktcp_fd_set_t *rd, arktcp_fd_set_t *wr,
                  arktcp_fd_set_t *er, uint32_t timeout_ms)
{
    uint8_t i;
    int count = 0;
    uint32_t start = arktcp_port_now_ms();

    (void)timeout_ms; /* 查询式实现：不阻塞，由调用方决定等待节奏 */
    if (rd != NULL) rd->rd = 0;
    if (wr != NULL) wr->wr = 0;
    if (er != NULL) er->er = 0;

    for (i = 0; i < ARKTCP_CFG_SOCKET_MAX; i++) {
        sock_t *so = &g_socks[i];
        uint32_t bit = (uint32_t)1u << i;
        if (!so->used) {
            continue;
        }
        if (rd != NULL) {
            int ready = so->readable;
            if (so->type == ARKTCP_SOCK_STREAM && so->tcp != NULL) {
                if (arktcp_tcp_state(so->tcp) == ARKTCP_TCP_CLOSE_WAIT) {
                    ready = 1;
                }
                if (arktcp_tcp_rcv_avail(so->tcp) > 0u) {
                    ready = 1;
                }
            }
            if (ready) {
                rd->rd |= bit;
                count++;
            }
        }
        if (wr != NULL) {
            int ready = so->writable;
            if (so->type == ARKTCP_SOCK_STREAM && so->tcp == NULL) {
                ready = 0;
            }
            if (ready) {
                wr->wr |= bit;
                count++;
            }
        }
        if (er != NULL && so->err) {
            er->er |= bit;
            count++;
        }
    }
    ARKTCP_UNUSED(start);
    return count;
}

arktcp_err_t arktcp_setsockopt_reuseaddr(arktcp_sock_t s, int on)
{
    ARKTCP_UNUSED(on);
    return sock_get(s) == NULL ? ARKTCP_ERR_VAL : ARKTCP_ERR_OK;
}

int arktcp_socket_connected(arktcp_sock_t s)
{
    sock_t *so = sock_get(s);
    if (so == NULL || so->type != ARKTCP_SOCK_STREAM || so->tcp == NULL) {
        return 0;
    }
    return arktcp_tcp_state(so->tcp) == ARKTCP_TCP_ESTABLISHED ? 1 : 0;
}

arktcp_err_t arktcp_getpeername(arktcp_sock_t s, arktcp_ip4_addr_t *ip,
                                uint16_t *port)
{
    sock_t *so = sock_get(s);
    if (so == NULL || ip == NULL || port == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (so->family != ARKTCP_AF_INET) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    *ip = so->rip;
    *port = so->rport;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_getsockname(arktcp_sock_t s, arktcp_ip4_addr_t *ip,
                                uint16_t *port)
{
    sock_t *so = sock_get(s);
    if (so == NULL || ip == NULL || port == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (so->family != ARKTCP_AF_INET) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    *ip = so->lip;
    *port = so->lport;
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* IPv6 接口                                                         */
/* ---------------------------------------------------------------- */
#if ARKTCP_CFG_IP6

arktcp_err_t arktcp_bind6(arktcp_sock_t s, const arktcp_ip6_addr_t *ip,
                          uint16_t port)
{
    sock_t *so = sock_get(s);
    if (so == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (so->family != ARKTCP_AF_INET6) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    if (so->type == ARKTCP_SOCK_STREAM) {
        arktcp_err_t err = arktcp_tcp_bind6(so->tcp, ip, port);
        if (err == ARKTCP_ERR_OK) {
            so->lport = arktcp_tcp_local_port(so->tcp);
            if (ip != NULL) {
                so->lip6 = *ip;
            }
        }
        return err;
    }
    {
        arktcp_err_t err = arktcp_udp6_bind(so->udp6, ip, port);
        if (err == ARKTCP_ERR_OK) {
            so->lport = so->udp6->local_port;
            if (ip != NULL) {
                so->lip6 = *ip;
            } else {
                memset(&so->lip6, 0, sizeof(so->lip6));
            }
        }
        return err;
    }
}

arktcp_err_t arktcp_connect6(arktcp_sock_t s, const arktcp_ip6_addr_t *ip,
                             uint16_t port)
{
    sock_t *so = sock_get(s);
    if (so == NULL || ip == NULL || port == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (so->family != ARKTCP_AF_INET6) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    if (so->type == ARKTCP_SOCK_STREAM) {
        so->rip6 = *ip;
        so->rport = port;
        so->writable = 0;
        so->readable = 0;
        return arktcp_tcp_connect6(so->tcp, ip, port);
    }
    /* UDP6 无连接状态：记录对端，供 send 使用 */
    so->rip6 = *ip;
    so->rport = port;
    return ARKTCP_ERR_OK;
}

arktcp_sock_t arktcp_accept6(arktcp_sock_t s, arktcp_ip6_addr_t *ip,
                             uint16_t *port)
{
    sock_t *so = sock_get(s);
    sock_t *ns;
    int8_t idx;

    if (so == NULL || so->type != ARKTCP_SOCK_STREAM) {
        return ARKTCP_SOCKET_INVALID;
    }
    if (so->family != ARKTCP_AF_INET6) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    if (so->accept_count == 0u) {
        return ARKTCP_SOCKET_INVALID;
    }
    idx = so->accept_queue[so->accept_head];
    so->accept_head = (uint8_t)((so->accept_head + 1u) % SOCK_ACCEPT_QUEUE);
    so->accept_count--;
    ns = sock_get(idx);
    if (ns == NULL) {
        return ARKTCP_SOCKET_INVALID;
    }
    if (ip != NULL) {
        *ip = ns->rip6;
    }
    if (port != NULL) {
        *port = ns->rport;
    }
    return idx;
}

arktcp_err_t arktcp_getpeername6(arktcp_sock_t s, arktcp_ip6_addr_t *ip,
                                 uint16_t *port)
{
    sock_t *so = sock_get(s);
    if (so == NULL || ip == NULL || port == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (so->family != ARKTCP_AF_INET6) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    *ip = so->rip6;
    *port = so->rport;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_getsockname6(arktcp_sock_t s, arktcp_ip6_addr_t *ip,
                                 uint16_t *port)
{
    sock_t *so = sock_get(s);
    if (so == NULL || ip == NULL || port == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (so->family != ARKTCP_AF_INET6) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    *ip = so->lip6;
    *port = so->lport;
    return ARKTCP_ERR_OK;
}

#endif /* ARKTCP_CFG_IP6 */

/* ================================================================ */
/* BSD 兼容扩展 API                                                  */
/* ================================================================ */

static arktcp_pbuf_t *sock_pbuf_from(const void *buf, uint16_t len)
{
    arktcp_pbuf_t *p;

    p = arktcp_pbuf_alloc_pool_hdr(0);
    if (p == NULL) {
        return NULL;
    }
    if (len > 0u && arktcp_pbuf_append(p, buf, len) != len) {
        arktcp_pbuf_free(p);
        return NULL;
    }
    return p;
}

int arktcp_sendto(arktcp_sock_t s, const void *buf, uint16_t len,
                  const void *addr, uint16_t port)
{
    sock_t *so = sock_get(s);

    if (so == NULL || (buf == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    if (so->type != ARKTCP_SOCK_DGRAM || addr == NULL) {
        return arktcp_send(s, buf, len);
    }
    if (so->family == ARKTCP_AF_INET6) {
#if ARKTCP_CFG_IP6
        if (so->udp6 == NULL) {
            return ARKTCP_ERR_CLSD;
        }
        return arktcp_udp6_sendto(so->udp6, buf, len,
                                  (const arktcp_ip6_addr_t *)addr, port,
                                  NULL) == ARKTCP_ERR_OK ?
               (int)len : ARKTCP_ERR_MEM;
#else
        return ARKTCP_ERR_AFNOSUPPORT;
#endif
    }
    {
        const arktcp_ip4_addr_t *dst = (const arktcp_ip4_addr_t *)addr;
        arktcp_pbuf_t *p;

        if (so->udp == NULL) {
            return ARKTCP_ERR_CLSD;
        }
        if (dst->addr == ARKTCP_IP4_ADDR_BROADCAST && !so->broadcast) {
            return ARKTCP_ERR_VAL;   /* 未设 SO_BROADCAST */
        }
        p = sock_pbuf_from(buf, len);
        if (p == NULL) {
            return ARKTCP_ERR_MEM;
        }
        return arktcp_udp_sendto(so->udp, p, dst, port) == ARKTCP_ERR_OK ?
               (int)len : ARKTCP_ERR_MEM;
    }
}

int arktcp_recvfrom(arktcp_sock_t s, void *buf, uint16_t len,
                    void *addr, uint16_t *port)
{
    sock_t *so = sock_get(s);
    int n;

    if (so == NULL || buf == NULL) {
        return ARKTCP_ERR_VAL;
    }
    n = arktcp_recv(s, buf, len);
    if (n < 0) {
        return n;
    }
    if (so->family == ARKTCP_AF_INET6) {
        if (addr != NULL) {
            *(arktcp_ip6_addr_t *)addr = so->rip6;
        }
    } else {
        if (addr != NULL) {
            *(arktcp_ip4_addr_t *)addr = so->rip;
        }
    }
    if (port != NULL) {
        *port = so->rport;
    }
    return n;
}

int arktcp_sendmsg(arktcp_sock_t s, const arktcp_iovec_t *iov, int iovcnt)
{
    sock_t *so = sock_get(s);
    uint32_t total = 0;
    int i;

    if (so == NULL || iov == NULL || iovcnt <= 0) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < iovcnt; i++) {
        if (iov[i].len > 0u && iov[i].base == NULL) {
            return ARKTCP_ERR_VAL;
        }
        total += iov[i].len;
    }
    if (total > 0xFFFFu) {
        return ARKTCP_ERR_VAL;
    }
    if (total == 0u) {
        return 0;
    }
    if (so->type == ARKTCP_SOCK_STREAM) {
        int sent = 0;
        for (i = 0; i < iovcnt; i++) {
            int n;
            if (iov[i].len == 0u) {
                continue;
            }
            n = arktcp_send(s, iov[i].base, iov[i].len);
            if (n < 0) {
                return (sent > 0) ? sent : n;
            }
            sent += n;
            if ((uint16_t)n < iov[i].len) {
                break;   /* 发送缓冲满，返回已消费部分 */
            }
        }
        return sent;
    }
    {
        arktcp_pbuf_t *p;

        if (so->rport == 0u) {
            return ARKTCP_ERR_CONN;   /* DGRAM 需先 connect 记录对端 */
        }
        p = arktcp_pbuf_alloc_pool_hdr(0);
        if (p == NULL) {
            return ARKTCP_ERR_MEM;
        }
        for (i = 0; i < iovcnt; i++) {
            if (iov[i].len == 0u) {
                continue;
            }
            if (arktcp_pbuf_append(p, iov[i].base, iov[i].len) !=
                iov[i].len) {
                arktcp_pbuf_free(p);
                return ARKTCP_ERR_MEM;
            }
        }
        if (so->family == ARKTCP_AF_INET6) {
#if ARKTCP_CFG_IP6
            arktcp_err_t err = arktcp_udp6_sendto(so->udp6, p->payload,
                                                  p->tot_len, &so->rip6,
                                                  so->rport, NULL);
            arktcp_pbuf_free(p);
            return err == ARKTCP_ERR_OK ? (int)total : ARKTCP_ERR_MEM;
#else
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_AFNOSUPPORT;
#endif
        }
        {
            arktcp_err_t err = arktcp_udp_sendto(so->udp, p, &so->rip,
                                                 so->rport);
            return err == ARKTCP_ERR_OK ? (int)total : ARKTCP_ERR_MEM;
        }
    }
}

int arktcp_recvmsg(arktcp_sock_t s, arktcp_iovec_t *iov, int iovcnt)
{
    sock_t *so = sock_get(s);
    int i;

    if (so == NULL || iov == NULL || iovcnt <= 0) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < iovcnt; i++) {
        if (iov[i].len > 0u && iov[i].base == NULL) {
            return ARKTCP_ERR_VAL;
        }
    }
    if (so->type == ARKTCP_SOCK_STREAM) {
        int got = 0;
        for (i = 0; i < iovcnt; i++) {
            int n;
            if (iov[i].len == 0u) {
                continue;
            }
            n = arktcp_recv(s, iov[i].base, iov[i].len);
            if (n < 0) {
                return (got > 0) ? got : n;
            }
            got += n;
            if ((uint16_t)n < iov[i].len) {
                break;
            }
        }
        return got;
    }
    if (so->udp_len == 0u) {
        if (!so->readable) {
            return ARKTCP_ERR_WOULDBLOCK;
        }
        return 0;   /* 零长度报文 */
    }
    {
        uint16_t off = 0;
        for (i = 0; i < iovcnt && off < so->udp_len; i++) {
            uint16_t n = (uint16_t)(so->udp_len - off);
            if (n > iov[i].len) {
                n = iov[i].len;
            }
            if (n > 0u) {
                memcpy(iov[i].base, so->udp_buf + off, n);
                off = (uint16_t)(off + n);
            }
        }
        so->udp_len = 0;
        so->readable = 0;
        return (int)off;
    }
}

arktcp_err_t arktcp_shutdown(arktcp_sock_t s, int how)
{
    sock_t *so = sock_get(s);

    if (so == NULL || how < 0 || how > 2) {
        return ARKTCP_ERR_VAL;
    }
    if (so->type != ARKTCP_SOCK_STREAM) {
        return ARKTCP_ERR_OK;   /* DGRAM 无连接状态，shutdown 为空操作 */
    }
    if (how == ARKTCP_SHUT_RD || how == ARKTCP_SHUT_RDWR) {
        so->read_shut = 1;
    }
    if (how == ARKTCP_SHUT_WR || how == ARKTCP_SHUT_RDWR) {
        so->write_shut = 1;
        if (so->tcp != NULL) {
            return arktcp_tcp_shutdown(so->tcp, how);
        }
    }
    return ARKTCP_ERR_OK;
}

int arktcp_socket_poll(arktcp_pollfd_t *fds, int nfds, uint32_t timeout_ms)
{
    int i;
    int count = 0;

    ARKTCP_UNUSED(timeout_ms);
    if (fds == NULL || nfds <= 0) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < nfds; i++) {
        sock_t *so;
        int16_t rev = 0;

        fds[i].revents = 0;
        so = sock_get(fds[i].fd);
        if (so == NULL) {
            fds[i].revents = ARKTCP_POLLNVAL;
            count++;
            continue;
        }
        if ((fds[i].events & ARKTCP_POLLIN) != 0) {
            int ready = so->readable;
            if (so->type == ARKTCP_SOCK_STREAM && so->tcp != NULL) {
                if (arktcp_tcp_rcv_avail(so->tcp) > 0u) {
                    ready = 1;
                }
                if (arktcp_tcp_state(so->tcp) == ARKTCP_TCP_CLOSE_WAIT) {
                    ready = 1;
                }
            }
            if (ready) {
                rev |= ARKTCP_POLLIN;
            }
        }
        if ((fds[i].events & ARKTCP_POLLOUT) != 0) {
            int ready = so->writable;
            if (so->type == ARKTCP_SOCK_STREAM && so->tcp == NULL) {
                ready = 0;
            }
            if (ready) {
                rev |= ARKTCP_POLLOUT;
            }
        }
        if (so->err) {
            rev |= ARKTCP_POLLERR;
        }
        if (so->type == ARKTCP_SOCK_STREAM && so->tcp == NULL) {
            rev |= ARKTCP_POLLHUP;
        }
        fds[i].revents = rev;
        if (rev != 0) {
            count++;
        }
    }
    return count;
}

static int32_t sock_opt_get32(const void *optval, uint32_t optlen)
{
    if (optlen >= sizeof(int32_t)) {
        return *(const int32_t *)optval;
    }
    if (optlen >= sizeof(int16_t)) {
        return (int32_t) * (const int16_t *)optval;
    }
    if (optlen >= 1u) {
        return (int32_t) * (const uint8_t *)optval;
    }
    return 0;
}

static int arktcp_socket_apply_tos(sock_t *so, uint8_t tos)
{
    so->tos = (uint8_t)(tos & 0xFCu);   /* 低 2 位为 ECN，由传输层合成 */
    if (so->type == ARKTCP_SOCK_STREAM && so->tcp != NULL) {
        arktcp_tcp_set_tos(so->tcp, so->tos);
    } else if (so->udp != NULL) {
        so->udp->tos = so->tos;
    }
#if ARKTCP_CFG_IP6
    else if (so->udp6 != NULL) {
        so->udp6->tos = so->tos;
    }
#endif
    return 0;
}

int arktcp_setsockopt(arktcp_sock_t s, int level, int optname,
                      const void *optval, uint32_t optlen)
{
    sock_t *so = sock_get(s);
    int32_t v;

    if (so == NULL || optval == NULL) {
        return ARKTCP_ERR_VAL;
    }
    v = sock_opt_get32(optval, optlen);

    if (level == ARKTCP_SOL_SOCKET) {
        switch (optname) {
        case ARKTCP_SO_REUSEADDR:
            so->reuseaddr = v ? 1u : 0u;
            return 0;
        case ARKTCP_SO_BROADCAST:
            so->broadcast = v ? 1u : 0u;
            return 0;
        case ARKTCP_SO_KEEPALIVE:
            so->keepalive = v ? 1u : 0u;
            if (so->type == ARKTCP_SOCK_STREAM && so->tcp != NULL) {
                return (int)arktcp_tcp_set_keepalive(
                           so->tcp, v ? 7200u : 0u, 75u, 9u);
            }
            return 0;
        case ARKTCP_SO_RCVTIMEO:
            if (optlen < sizeof(arktcp_timeval_t)) {
                return ARKTCP_ERR_VAL;
            }
            so->rcvtimeo_ms =
                (uint32_t)((const arktcp_timeval_t *)optval)->tv_sec * 1000u +
                (uint32_t)((const arktcp_timeval_t *)optval)->tv_usec / 1000u;
            return 0;
        case ARKTCP_SO_SNDTIMEO:
            if (optlen < sizeof(arktcp_timeval_t)) {
                return ARKTCP_ERR_VAL;
            }
            so->sndtimeo_ms =
                (uint32_t)((const arktcp_timeval_t *)optval)->tv_sec * 1000u +
                (uint32_t)((const arktcp_timeval_t *)optval)->tv_usec / 1000u;
            return 0;
        case ARKTCP_SO_LINGER:
            if (optlen < sizeof(arktcp_linger_t)) {
                return ARKTCP_ERR_VAL;
            }
            so->linger_on =
                ((const arktcp_linger_t *)optval)->l_onoff ? 1u : 0u;
            so->linger_s = ((const arktcp_linger_t *)optval)->l_linger;
            return 0;
        case ARKTCP_SO_SNDBUF:
        case ARKTCP_SO_RCVBUF:
            return 0;   /* 缓冲固定，接受但忽略 */
        case ARKTCP_SO_RCVLOWAT:
            so->rcvlowat = (uint16_t)((v < 0) ? 0 : v);
            return 0;
        case ARKTCP_SO_PRIORITY:
            so->priority = (uint8_t)((v < 0) ? 0 : (v > 255 ? 255 : v));
            return 0;
        case ARKTCP_SO_TOS:
            return arktcp_socket_apply_tos(so, (uint8_t)(v & 0xFF));
        default:
            return ARKTCP_ERR_AFNOSUPPORT;
        }
    }
    if (level == ARKTCP_IPPROTO_TCP) {
        if (so->type != ARKTCP_SOCK_STREAM || so->tcp == NULL) {
            return ARKTCP_ERR_AFNOSUPPORT;
        }
        switch (optname) {
        case ARKTCP_TCP_NODELAY:
            so->nodelay = v ? 1u : 0u;
            arktcp_tcp_set_nodelay(so->tcp, (int)v);
            return 0;
        case ARKTCP_TCP_KEEPIDLE:
            so->keep_idle = (uint16_t)v;
            return 0;
        case ARKTCP_TCP_KEEPINTVL:
            so->keep_intvl = (uint16_t)v;
            return 0;
        case ARKTCP_TCP_KEEPCNT:
            so->keep_cnt = (uint8_t)v;
            return 0;
        default:
            return ARKTCP_ERR_AFNOSUPPORT;
        }
    }
    if (level == ARKTCP_IPPROTO_IP) {
        switch (optname) {
        case ARKTCP_IP_TOS:
            return arktcp_socket_apply_tos(so, (uint8_t)(v & 0xFF));
        case ARKTCP_IP_MULTICAST_TTL:
            so->mcast_ttl = (uint8_t)v;
            return 0;
        case ARKTCP_IP_MULTICAST_LOOP:
            so->mcast_loop = v ? 1u : 0u;
            return 0;
        case ARKTCP_IP_MULTICAST_IF:
            if (optlen < sizeof(arktcp_ip4_addr_t)) {
                return ARKTCP_ERR_VAL;
            }
            so->mcast_if = *(const arktcp_ip4_addr_t *)optval;
            return 0;
        case ARKTCP_IP_ADD_MEMBERSHIP:
        case ARKTCP_IP_DROP_MEMBERSHIP: {
            const arktcp_ip_mreq_t *mr = (const arktcp_ip_mreq_t *)optval;
            arktcp_netif_t *n;

            if (optlen < sizeof(arktcp_ip_mreq_t)) {
                return ARKTCP_ERR_VAL;
            }
            n = (mr->imr_interface.addr != 0u) ?
                arktcp_netif_find_by_ip(&mr->imr_interface) :
                arktcp_netif_list();
            if (n == NULL) {
                return ARKTCP_ERR_RTE;
            }
            if (optname == ARKTCP_IP_ADD_MEMBERSHIP) {
                return (int)arktcp_igmp_join(n, &mr->imr_multiaddr);
            }
            return (int)arktcp_igmp_leave(n, &mr->imr_multiaddr);
        }
        default:
            return ARKTCP_ERR_AFNOSUPPORT;
        }
    }
    return ARKTCP_ERR_AFNOSUPPORT;
}

int arktcp_getsockopt(arktcp_sock_t s, int level, int optname,
                      void *optval, uint32_t *optlen)
{
    sock_t *so = sock_get(s);
    int32_t v;

    if (so == NULL || optval == NULL || optlen == NULL ||
        *optlen < sizeof(int32_t)) {
        return ARKTCP_ERR_VAL;
    }
    if (level == ARKTCP_SOL_SOCKET) {
        switch (optname) {
        case ARKTCP_SO_ERROR:
            v = (int32_t)so->last_err;
            so->last_err = ARKTCP_ERR_OK;
            so->err = 0;
            break;
        case ARKTCP_SO_REUSEADDR:
            v = so->reuseaddr;
            break;
        case ARKTCP_SO_BROADCAST:
            v = so->broadcast;
            break;
        case ARKTCP_SO_KEEPALIVE:
            v = so->keepalive;
            break;
        case ARKTCP_SO_RCVBUF:
            v = (int32_t)SOCK_UDP_BUF;
            break;
        case ARKTCP_SO_SNDBUF:
            v = (int32_t)ARKTCP_CFG_TCP_SND_BUF;
            break;
        case ARKTCP_SO_RCVTIMEO:
            v = (int32_t)so->rcvtimeo_ms;
            break;
        case ARKTCP_SO_SNDTIMEO:
            v = (int32_t)so->sndtimeo_ms;
            break;
        case ARKTCP_SO_LINGER:
            v = (int32_t)so->linger_on;
            break;
        case ARKTCP_SO_TYPE:
            v = (int32_t)so->type;
            break;
        case ARKTCP_SO_DOMAIN:
            v = (int32_t)so->family;
            break;
        case ARKTCP_SO_PROTOCOL:
            v = (so->type == ARKTCP_SOCK_STREAM) ? ARKTCP_IPPROTO_TCP
                : (so->family == ARKTCP_AF_PACKET) ? 0
                : ARKTCP_IPPROTO_UDP;
            break;
        case ARKTCP_SO_ACCEPTCONN:
            v = (so->type == ARKTCP_SOCK_STREAM && so->tcp != NULL &&
                 arktcp_tcp_state(so->tcp) == ARKTCP_TCP_LISTEN) ? 1 : 0;
            break;
        case ARKTCP_SO_RCVLOWAT:
            v = (int32_t)so->rcvlowat;
            break;
        case ARKTCP_SO_PRIORITY:
            v = (int32_t)so->priority;
            break;
        case ARKTCP_SO_TOS:
            v = (int32_t)so->tos;
            break;
        default:
            return ARKTCP_ERR_AFNOSUPPORT;
        }
    } else if (level == ARKTCP_IPPROTO_TCP) {
        switch (optname) {
        case ARKTCP_TCP_NODELAY:
            v = (int32_t)so->nodelay;
            break;
        case ARKTCP_TCP_KEEPIDLE:
            v = (int32_t)so->keep_idle;
            break;
        case ARKTCP_TCP_KEEPINTVL:
            v = (int32_t)so->keep_intvl;
            break;
        case ARKTCP_TCP_KEEPCNT:
            v = (int32_t)so->keep_cnt;
            break;
        default:
            return ARKTCP_ERR_AFNOSUPPORT;
        }
    } else if (level == ARKTCP_IPPROTO_IP) {
        if (optname == ARKTCP_IP_TOS) {
            v = (int32_t)so->tos;
        } else {
            return ARKTCP_ERR_AFNOSUPPORT;
        }
    } else {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    *(int32_t *)optval = v;
    *optlen = (uint32_t)sizeof(int32_t);
    return 0;
}

#if ARKTCP_CFG_IOCTL
static arktcp_netif_t *ifreq_resolve(sock_t *so, const arktcp_ifreq_t *r)
{
    if (r->ifr_name[0] != '\0') {
        return arktcp_netif_find_by_name(r->ifr_name);
    }
    if (so != NULL && so->lip.addr != 0u) {
        return arktcp_netif_find_by_ip(&so->lip);
    }
    return NULL;
}

int arktcp_ioctl(arktcp_sock_t s, uint32_t req, void *arg)
{
    sock_t *so = sock_get(s);
    arktcp_ifreq_t *r = (arktcp_ifreq_t *)arg;
    arktcp_netif_t *n;

    if (s != ARKTCP_SOCKET_INVALID && so == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (r == NULL) {
        return ARKTCP_ERR_VAL;
    }
    /* SIOCGIFNAME 以索引查找，无需先按名字解析 */
    if (req == ARKTCP_SIOCGIFNAME) {
        n = arktcp_netif_find_by_index((uint8_t)r->ifr_ifru.index);
        if (n == NULL) {
            return ARKTCP_ERR_NOTFOUND;
        }
        {
            uint8_t i = 0u;
            while (n->name[i] != '\0' && i + 1u < ARKTCP_IFNAMSIZ) {
                r->ifr_name[i] = n->name[i];
                i++;
            }
            r->ifr_name[i] = '\0';
        }
        return 0;
    }
    n = ifreq_resolve(so, r);
    if (n == NULL) {
        return ARKTCP_ERR_NOTFOUND;
    }
    switch (req) {
    case ARKTCP_SIOCGIFINDEX:
        r->ifr_ifru.index = (int32_t)n->num;
        return 0;
    case ARKTCP_SIOCGIFFLAGS:
        r->ifr_ifru.flags = 0u;
        if ((n->flags & ARKTCP_NETIF_FLAG_UP) != 0u) {
            r->ifr_ifru.flags |= ARKTCP_IFF_UP;
        }
        if ((n->flags & ARKTCP_NETIF_FLAG_LINK_UP) != 0u) {
            r->ifr_ifru.flags |= ARKTCP_IFF_RUNNING;
        }
        if ((n->flags & ARKTCP_NETIF_FLAG_BROADCAST) != 0u) {
            r->ifr_ifru.flags |= ARKTCP_IFF_BROADCAST;
        }
        if ((n->flags & ARKTCP_NETIF_FLAG_LOOPBACK) != 0u) {
            r->ifr_ifru.flags |= ARKTCP_IFF_LOOPBACK;
        }
#if ARKTCP_CFG_ETH_PROMISC
        if (n->promisc) {
            r->ifr_ifru.flags |= ARKTCP_IFF_PROMISC;
        }
#endif
        return 0;
    case ARKTCP_SIOCSIFFLAGS:
        if (r->ifr_ifru.flags & ARKTCP_IFF_UP) {
            (void)arktcp_netif_set_up(n);
        } else {
            arktcp_netif_set_down(n);
        }
#if ARKTCP_CFG_ETH_PROMISC
        arktcp_netif_set_promisc(
            n, (r->ifr_ifru.flags & ARKTCP_IFF_PROMISC) ? 1 : 0);
#endif
        return 0;
    case ARKTCP_SIOCGIFADDR:
        r->ifr_ifru.addr = n->ip;
        return 0;
    case ARKTCP_SIOCSIFADDR:
        arktcp_netif_set_addr(n, &r->ifr_ifru.addr, NULL, NULL);
        return 0;
    case ARKTCP_SIOCGIFNETMASK:
        r->ifr_ifru.addr = n->netmask;
        return 0;
    case ARKTCP_SIOCSIFNETMASK:
        arktcp_netif_set_addr(n, NULL, &r->ifr_ifru.addr, NULL);
        return 0;
    case ARKTCP_SIOCGIFBRDADDR: {
        arktcp_ip4_addr_t b;
        b.addr = n->ip.addr | (uint32_t)(~n->netmask.addr);
        r->ifr_ifru.addr = b;
        return 0;
    }
    case ARKTCP_SIOCGIFMTU:
        r->ifr_ifru.mtu = (int32_t)n->mtu;
        return 0;
    case ARKTCP_SIOCSIFMTU:
        if (r->ifr_ifru.mtu <= 0) {
            return ARKTCP_ERR_VAL;
        }
        return (int)arktcp_netif_set_mtu(n, (uint16_t)r->ifr_ifru.mtu);
    case ARKTCP_SIOCGIFHWADDR:
        r->ifr_ifru.hwaddr.len = n->hwaddr_len;
        memcpy(r->ifr_ifru.hwaddr.mac, n->hwaddr, n->hwaddr_len);
        return 0;
    default:
        return ARKTCP_ERR_AFNOSUPPORT;
    }
}
#else
int arktcp_ioctl(arktcp_sock_t s, uint32_t req, void *arg)
{
    ARKTCP_UNUSED(s); ARKTCP_UNUSED(req); ARKTCP_UNUSED(arg);
    return ARKTCP_ERR_AFNOSUPPORT;
}
#endif /* ARKTCP_CFG_IOCTL */

#if ARKTCP_CFG_PACKET_SOCKET
arktcp_err_t arktcp_packet_bind(arktcp_sock_t s, uint8_t ifindex)
{
    sock_t *so = sock_get(s);

    if (so == NULL || so->family != ARKTCP_AF_PACKET) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    if (ifindex != 0xFFu && arktcp_netif_find_by_index(ifindex) == NULL) {
        return ARKTCP_ERR_NOTFOUND;
    }
    so->pkt_ifindex = (ifindex == 0xFFu) ? -1 : (int16_t)ifindex;
    return ARKTCP_ERR_OK;
}

int arktcp_packet_send(arktcp_sock_t s, uint8_t ifindex, const void *frame,
                       uint16_t len)
{
    sock_t *so = sock_get(s);
    arktcp_netif_t *n;
    arktcp_pbuf_t *p;
    extern arktcp_err_t arktcp_netif_link_output(arktcp_netif_t *,
                                                 arktcp_pbuf_t *);

    if (so == NULL || so->family != ARKTCP_AF_PACKET) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    if (frame == NULL || len == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (ifindex == 0xFFu) {
        if (so->pkt_ifindex < 0) {
            return ARKTCP_ERR_VAL;
        }
        ifindex = (uint8_t)so->pkt_ifindex;
    }
    n = arktcp_netif_find_by_index(ifindex);
    if (n == NULL) {
        return ARKTCP_ERR_NOTFOUND;
    }
    p = arktcp_pbuf_alloc_ram(len);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    ARKTCP_CFG_MEMCPY(p->payload, frame, len);
    {
        arktcp_err_t err = arktcp_netif_link_output(n, p);
        return (err == ARKTCP_ERR_OK) ? (int)len : (int)err;
    }
}
#endif

int arktcp_fcntl(arktcp_sock_t s, int cmd, int arg)
{
    sock_t *so = sock_get(s);

    if (so == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (cmd == ARKTCP_F_GETFL) {
        return so->nonblock ? ARKTCP_O_NONBLOCK : 0;
    }
    if (cmd == ARKTCP_F_SETFL) {
        so->nonblock = (arg & ARKTCP_O_NONBLOCK) ? 1u : 0u;
        return 0;
    }
    return ARKTCP_ERR_AFNOSUPPORT;
}

/* ---------------------------------------------------------------- */
/* getaddrinfo（静态池 + 同步 DNS 查询）                              */
/* ---------------------------------------------------------------- */
static arktcp_addrinfo_t g_ai[ARKTCP_CFG_ADDRINFO_MAX];
static uint8_t g_ai_used[ARKTCP_CFG_ADDRINFO_MAX];

static arktcp_addrinfo_t *ai_alloc(void)
{
    int i;

    for (i = 0; i < ARKTCP_CFG_ADDRINFO_MAX; i++) {
        if (!g_ai_used[i]) {
            memset(&g_ai[i], 0, sizeof(g_ai[i]));
            g_ai_used[i] = 1u;
            return &g_ai[i];
        }
    }
    return NULL;
}

static void ai_release(arktcp_addrinfo_t *ai)
{
    int i;

    if (ai == NULL) {
        return;
    }
    for (i = 0; i < ARKTCP_CFG_ADDRINFO_MAX; i++) {
        if (&g_ai[i] == ai) {
            g_ai_used[i] = 0u;
            return;
        }
    }
}

int arktcp_getaddrinfo(const char *node, const char *service,
                       const arktcp_addrinfo_t *hints,
                       arktcp_addrinfo_t **res)
{
    arktcp_addrinfo_t *head = NULL;
    arktcp_addrinfo_t *tail = NULL;
    uint16_t port = 0;
    int family;
    int socktype;
    int fams[2];
    int nfam = 0;
    int i;

    if (res == NULL) {
        return ARKTCP_ERR_VAL;
    }
    *res = NULL;
    if (node == NULL && service == NULL) {
        return ARKTCP_ERR_VAL;
    }
    family = hints ? (int)hints->ai_family : ARKTCP_AF_UNSPEC;
    socktype = hints ? (int)hints->ai_socktype : 0;

    if (service != NULL) {
        uint32_t p = 0;
        const char *sp = service;

        if (*sp == '\0') {
            return ARKTCP_ERR_VAL;
        }
        while (*sp != '\0') {
            if (*sp < '0' || *sp > '9') {
                return ARKTCP_ERR_VAL;   /* 只支持十进制端口 */
            }
            p = p * 10u + (uint32_t)(*sp - '0');
            if (p > 65535u) {
                return ARKTCP_ERR_VAL;
            }
            sp++;
        }
        port = (uint16_t)p;
    }

    if (family == ARKTCP_AF_UNSPEC || family == ARKTCP_AF_INET) {
        fams[nfam++] = ARKTCP_AF_INET;
    }
#if ARKTCP_CFG_IP6
    if (family == ARKTCP_AF_UNSPEC || family == ARKTCP_AF_INET6) {
        fams[nfam++] = ARKTCP_AF_INET6;
    }
#endif
    if (nfam == 0) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }

    for (i = 0; i < nfam; i++) {
        arktcp_addrinfo_t *ai = ai_alloc();
        int ok = 0;
        int numeric_only = (hints != NULL &&
                            (hints->ai_flags & ARKTCP_AI_NUMERICHOST) != 0);

        if (ai == NULL) {
            arktcp_freeaddrinfo(head);
            return ARKTCP_ERR_MEM;
        }
        ai->ai_family = fams[i];
        ai->ai_socktype = socktype;
        ai->ai_protocol = (socktype == ARKTCP_SOCK_DGRAM) ?
                          ARKTCP_IPPROTO_UDP :
                          ((socktype == ARKTCP_SOCK_STREAM) ?
                           ARKTCP_IPPROTO_TCP : 0);
        ai->ai_port = port;
        if (node == NULL) {
            ok = 1;   /* 任意地址（bind 场景） */
        } else if (fams[i] == ARKTCP_AF_INET) {
            ok = arktcp_inet_pton(ARKTCP_AF_INET, node,
                                  &ai->ai_addr.v4) == 1;
            if (ok == 0 && numeric_only == 0) {
                ok = arktcp_dns_gethostbyname(node, &ai->ai_addr.v4,
                                              NULL, NULL) == ARKTCP_ERR_OK;
            }
        } else {
#if ARKTCP_CFG_IP6
            ok = arktcp_inet_pton(ARKTCP_AF_INET6, node,
                                  &ai->ai_addr.v6) == 1;
            if (ok == 0 && numeric_only == 0) {
                ok = arktcp_dns_gethostbyname6(node, &ai->ai_addr.v6,
                                               NULL, NULL) == ARKTCP_ERR_OK;
            }
#endif
        }
        if (!ok) {
            ai_release(ai);
            continue;
        }
        ai->ai_next = NULL;
        if (tail != NULL) {
            tail->ai_next = ai;
        } else {
            head = ai;
        }
        tail = ai;
    }
    if (head == NULL) {
        return ARKTCP_ERR_NOTFOUND;
    }
    *res = head;
    return 0;
}

void arktcp_freeaddrinfo(arktcp_addrinfo_t *res)
{
    while (res != NULL) {
        arktcp_addrinfo_t *next = res->ai_next;
        ai_release(res);
        res = next;
    }
}

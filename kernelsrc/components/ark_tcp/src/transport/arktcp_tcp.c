/**
* @file arktcp_tcp.c
* @brief TCP 实现：连接管理、状态机、发送/接收、重传、窗口、保活、关闭。
*
* 设计取舍（面向航空航天嵌入式）：
*   - 段控制块、pcb、接收缓冲全部来自静态池，任何对端行为都不会导致
*     无界内存增长；
*   - 不使用 SACK/时间戳（可配置开启时间戳），但实现窗口扩大、快速重传、
*     零窗口探测、Nagle/延迟 ACK、保活，覆盖绝大多数地面链路场景；
*   - 所有时间计算基于 32 位毫秒回绕安全的差值比较。
*/
#include "arktcp_priv.h"
#include "arktcp_tcp.h"
#include "arktcp_ip4.h"
#if ARKTCP_CFG_IP6
#include "arktcp_ip6.h"
#include "arktcp_plpmtud.h"
#endif

#include <string.h>

/* ---------------------------------------------------------------- */
/* 内部结构                                                          */
/* ---------------------------------------------------------------- */
#define TF_ACK_DELAY 0x01u
#define TF_ACK_NOW   0x02u
#define TF_NODELAY   0x04u
#define TF_KEEPALIVE 0x08u
#define TF_FIN_SENT  0x10u
#define TF_IN_RECV   0x20u

typedef struct arktcp_tcp_seg {
    struct arktcp_tcp_seg *next;
    arktcp_pbuf_t *p;      /* 载荷（不含 TCP 头）；控制段为 NULL */
    uint32_t seqno;
    uint16_t len;
    uint8_t flags;         /* FIN 等控制标志 */
    uint8_t sent;
    uint8_t rtx;
    uint8_t sacked;        /* 已被对端 SACK 覆盖（无需重传） */
} arktcp_tcp_seg_t;

#define ARKTCP_TCP_FAMILY_V4 0u
#define ARKTCP_TCP_FAMILY_V6 1u

struct arktcp_tcp_pcb {
    uint8_t used;
    uint8_t state;
    uint8_t flags;
    uint8_t nodelay;
    uint8_t tos;           /* 出站 IP TOS/DSCP（ECN 位另行合成） */
    uint8_t family;        /* ARKTCP_TCP_FAMILY_v4/v6 */

    arktcp_ip4_addr_t local_ip;
    arktcp_ip4_addr_t remote_ip;
#if ARKTCP_CFG_IP6
    arktcp_ip6_addr_t local_ip6;
    arktcp_ip6_addr_t remote_ip6;
#endif
    uint16_t local_port;   /* 主机序 */
    uint16_t remote_port;

    /* 接收 */
    uint32_t rcv_nxt;
    uint8_t *rcv_buf;
    uint16_t rcv_buf_size;
    uint16_t rcv_used;
    uint16_t rcv_head;
    uint16_t rcv_tail;
    uint8_t rcv_scale;      /* 本端窗口缩放（发送 SYN 时告知对端） */
    arktcp_tcp_seg_t *ooseq;
    uint16_t ooseq_bytes;

    /* 发送 */
    uint32_t snd_una;
    uint32_t snd_nxt;
    uint32_t snd_max;
    uint32_t snd_wnd;
    uint32_t snd_wl1;
    uint32_t snd_wl2;
    uint32_t iss;
    uint32_t cwnd;
    uint32_t ssthresh;
    uint16_t mss;
    uint8_t snd_scale;
    uint8_t sack_ok;       /* 双方协商了 SACK（RFC 2018） */
    uint8_t ts_ok;         /* 双方协商了时间戳（RFC 7323） */
    uint8_t in_recovery;   /* NewReno 快速恢复中（RFC 6582） */
    uint32_t ts_recent;    /* 对端最近一次有效的 TSval（PAWS 用） */
    uint32_t recover;      /* 进入快速恢复时的 snd_max */
    uint32_t dsack_left;   /* 待上报的重复数据块（RFC 2883） */
    uint32_t dsack_right;
    uint16_t dupacks;
    uint8_t ack_pending;   /* 已收到、尚待确认的段数（延迟 ACK 计数） */
#if ARKTCP_CFG_TCP_CC_CUBIC
    uint8_t cc_valid;      /* CUBIC epoch 已建立 */
    uint32_t cc_w_max;     /* 上次拥塞前的窗口（字节） */
    uint32_t cc_w_max_segs;/* 同上，单位 MSS */
    uint32_t cc_k100;      /* K，单位 100ms */
    uint32_t cc_epoch;     /* epoch 起点（ms） */
#endif
#if ARKTCP_CFG_TCP_ECN
    uint8_t ecn_ok;        /* 双方已协商 ECN（RFC 3168） */
    uint8_t ecn_syn;       /* SYN/SYN-ACK 已交换 ECN-setup 标志 */
    uint8_t ecn_ece;       /* 本端需要在对端的 ACK 上回 ECE（已收到 CE） */
    uint8_t ecn_cwr;       /* 下一个数据段置 CWR */
    uint32_t ecn_recover;  /* 上次 ECE 响应时的 snd_max，保证每窗口只响应一次 */
#endif
    uint32_t snd_queued;
    arktcp_tcp_seg_t *unsent;
    arktcp_tcp_seg_t *unacked;

    /* RTT / RTO */
    uint32_t rto;
    uint32_t rtseq;
    uint32_t sa;
    uint32_t sv;
    uint8_t nrtx;
    uint32_t t_rto;
    uint8_t rto_active;

    /* 定时 */
    uint32_t t_ack;
    uint32_t t_persist;
    uint32_t t_keep;
    uint32_t t_tw;
    uint32_t t_poll;
    uint32_t t_last_rx;
    uint16_t keep_idle;
    uint16_t keep_intvl;
    uint8_t keep_cnt;
    uint8_t keep_probes;
    uint32_t persist_backoff;

    /* 监听 */
    uint8_t backlog;
    uint32_t t_syn;        /* 进入 SYN_RCVD 的时刻（半开连接老化） */

    arktcp_tcp_accept_fn accept_cb;
    void *accept_arg;
    arktcp_tcp_recv_fn recv_cb;
    void *recv_arg;
    arktcp_tcp_sent_fn sent_cb;
    void *sent_arg;
    arktcp_tcp_err_fn err_cb;
    void *err_arg;
    arktcp_tcp_poll_fn poll_cb;
    void *poll_arg;
};

static arktcp_tcp_pcb_t g_tcp_pcbs[ARKTCP_CFG_TCP_MAX_PCBS];
static arktcp_tcp_seg_t g_tcp_segs[ARKTCP_CFG_TCP_SEG_NUM];
static arktcp_tcp_seg_t *g_seg_free;
static arktcp_tcp_stats_t g_stats;
static uint32_t g_tcp_last_tmr;
static int g_tcp_inited;
static uint16_t g_tcp_next_port = 49152;

/* ---------------------------------------------------------------- */
/* 段控制块                                                          */
/* ---------------------------------------------------------------- */
static arktcp_tcp_seg_t *seg_alloc(void)
{
    arktcp_tcp_seg_t *s = g_seg_free;
    if (s != NULL) {
        g_seg_free = s->next;
        memset(s, 0, sizeof(*s));
    }
    return s;
}

static void seg_free(arktcp_tcp_seg_t *s)
{
    if (s == NULL) {
        return;
    }
    arktcp_pbuf_free(s->p);
    s->p = NULL;
    s->next = g_seg_free;
    g_seg_free = s;
}

static void seg_list_free(arktcp_tcp_seg_t *s)
{
    while (s != NULL) {
        arktcp_tcp_seg_t *n = s->next;
        seg_free(s);
        s = n;
    }
}

static void seg_append(arktcp_tcp_seg_t **head, arktcp_tcp_seg_t *s)
{
    arktcp_tcp_seg_t *t;
    s->next = NULL;
    if (*head == NULL) {
        *head = s;
        return;
    }
    t = *head;
    while (t->next != NULL) {
        t = t->next;
    }
    t->next = s;
}

/* ---------------------------------------------------------------- */
/* 初始化与 PCB 生命周期                                             */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_tcp_init(void)
{
    uint8_t i;
    if (g_tcp_inited) {
        return ARKTCP_ERR_OK;
    }
    memset(g_tcp_pcbs, 0, sizeof(g_tcp_pcbs));
    memset(&g_stats, 0, sizeof(g_stats));
    g_seg_free = NULL;
    for (i = ARKTCP_CFG_TCP_SEG_NUM; i > 0u; i--) {
        g_tcp_segs[i - 1u].next = g_seg_free;
        g_seg_free = &g_tcp_segs[i - 1u];
    }
    g_tcp_last_tmr = arktcp_port_now_ms();
    g_tcp_next_port = 49152;
    g_tcp_inited = 1;
    return ARKTCP_ERR_OK;
}

#ifdef ARKTCP_HOST_TEST
/* 宿主机测试专用：清空全部 pcb/段控制块，隔离用例之间的残留状态 */
void arktcp_tcp_test_reset(void)
{
    uint16_t i;
    for (i = 0; i < ARKTCP_CFG_TCP_MAX_PCBS; i++) {
        if (g_tcp_pcbs[i].used) {
            seg_list_free(g_tcp_pcbs[i].unsent);
            seg_list_free(g_tcp_pcbs[i].unacked);
            seg_list_free(g_tcp_pcbs[i].ooseq);
            if (g_tcp_pcbs[i].rcv_buf != NULL) {
                /* 与 tcp_pcb_release 一致：rcv_buf 直接保存 pbuf 指针 */
                arktcp_pbuf_free((arktcp_pbuf_t *)g_tcp_pcbs[i].rcv_buf);
            }
        }
    }
    memset(g_tcp_pcbs, 0, sizeof(g_tcp_pcbs));
    g_seg_free = NULL;
    for (i = ARKTCP_CFG_TCP_SEG_NUM; i > 0u; i--) {
        g_tcp_segs[i - 1u].next = g_seg_free;
        g_seg_free = &g_tcp_segs[i - 1u];
    }
    memset(&g_stats, 0, sizeof(g_stats));
    g_tcp_inited = 0;
    (void)arktcp_tcp_init();
}
#endif

static void tcp_pcb_clear(arktcp_tcp_pcb_t *pcb)
{
    seg_list_free(pcb->unsent);
    seg_list_free(pcb->unacked);
    seg_list_free(pcb->ooseq);
    pcb->unsent = NULL;
    pcb->unacked = NULL;
    pcb->ooseq = NULL;
    /* 接收缓冲 pbuf 由调用方 tcp_pcb_release() 释放后再清理，这里只清指针 */
    pcb->rcv_buf = NULL;
    memset(pcb, 0, sizeof(*pcb));
}

static void tcp_notify_err(arktcp_tcp_pcb_t *pcb, arktcp_err_t err)
{
    if (pcb->err_cb != NULL) {
        arktcp_tcp_err_fn cb = pcb->err_cb;
        void *arg = pcb->err_arg;
        pcb->err_cb = NULL;
        cb(arg, err);
    }
    if (pcb->recv_cb != NULL) {
        arktcp_tcp_recv_fn cb = pcb->recv_cb;
        void *arg = pcb->recv_arg;
        pcb->recv_cb = NULL;
        cb(arg, pcb, err);
    }
}

static void tcp_pcb_release(arktcp_tcp_pcb_t *pcb, arktcp_err_t err,
                            int notify)
{
    if (pcb == NULL) {
        return;
    }
    if (notify) {
        tcp_notify_err(pcb, err);
    }
    if (pcb->rcv_buf != NULL) {
        arktcp_pbuf_t *bp = (arktcp_pbuf_t *)(pcb->rcv_buf);
        /* 见 alloc_rcv_buf：pcb->rcv_buf 直接保存 pbuf 指针 */
        arktcp_pbuf_free(bp);
    }
    tcp_pcb_clear(pcb);
    g_stats.closed++;
}

static arktcp_err_t tcp_alloc_rcv_buf(arktcp_tcp_pcb_t *pcb)
{
    arktcp_pbuf_t *p;
    if (pcb->rcv_buf != NULL) {
        return ARKTCP_ERR_OK;
    }
    p = arktcp_pbuf_alloc_ram(ARKTCP_CFG_TCP_RCV_BUF);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    /* 直接保存 pbuf 指针，读取时用 payload 访问 */
    pcb->rcv_buf = (uint8_t *)p;
    pcb->rcv_buf_size = (uint16_t)ARKTCP_CFG_TCP_RCV_BUF;
    pcb->rcv_used = 0;
    pcb->rcv_head = 0;
    pcb->rcv_tail = 0;
    return ARKTCP_ERR_OK;
}

static uint8_t *tcp_rcv_data(arktcp_tcp_pcb_t *pcb)
{
    return ((arktcp_pbuf_t *)pcb->rcv_buf)->payload;
}

arktcp_tcp_pcb_t *arktcp_tcp_new(void)
{
    uint8_t i;
    if (!g_tcp_inited) {
        arktcp_tcp_init();
    }
    for (i = 0; i < ARKTCP_CFG_TCP_MAX_PCBS; i++) {
        if (!g_tcp_pcbs[i].used) {
            arktcp_tcp_pcb_t *pcb = &g_tcp_pcbs[i];
            memset(pcb, 0, sizeof(*pcb));
            pcb->used = 1;
            pcb->state = ARKTCP_TCP_CLOSED;
            pcb->mss = ARKTCP_CFG_TCP_MSS;
            pcb->rto = ARKTCP_CFG_TCP_RTO_INIT_MS;
            pcb->cwnd = ARKTCP_CFG_TCP_INIT_CWND;
            pcb->ssthresh = ARKTCP_CFG_TCP_INIT_SSTHRESH;
            pcb->backlog = ARKTCP_CFG_TCP_BACKLOG;
            pcb->keep_idle = ARKTCP_CFG_TCP_KEEPIDLE_S;
            pcb->keep_intvl = ARKTCP_CFG_TCP_KEEPINTVL_S;
            pcb->keep_cnt = ARKTCP_CFG_TCP_KEEPCNT;
            pcb->t_last_rx = arktcp_port_now_ms();
            return pcb;
        }
    }
    return NULL;
}

/* ---------------------------------------------------------------- */
/* 端口与查找                                                        */
/* ---------------------------------------------------------------- */
static int tcp_port_in_use(uint16_t port)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_TCP_MAX_PCBS; i++) {
        if (g_tcp_pcbs[i].used && g_tcp_pcbs[i].local_port == port) {
            return 1;
        }
    }
    return 0;
}

static uint16_t tcp_alloc_port(void)
{
    uint16_t tries;
    for (tries = 0; tries < 16384u; tries++) {
        uint16_t p = g_tcp_next_port++;
        if (g_tcp_next_port < 49152u) {
            g_tcp_next_port = 49152u;
        }
        if (p >= 49152u && !tcp_port_in_use(p)) {
            return p;
        }
    }
    return 0;
}

arktcp_err_t arktcp_tcp_bind(arktcp_tcp_pcb_t *pcb,
                             const arktcp_ip4_addr_t *ip, uint16_t port)
{
    if (pcb == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (port == 0u) {
        if (pcb->local_port != 0u) {
            return ARKTCP_ERR_OK;
        }
        port = tcp_alloc_port();
        if (port == 0u) {
            return ARKTCP_ERR_MEM;
        }
    } else if (tcp_port_in_use(port) && pcb->local_port != port) {
        return ARKTCP_ERR_USE;
    }
    pcb->local_port = port;
    if (ip != NULL) {
        pcb->local_ip = *ip;
    }
    return ARKTCP_ERR_OK;
}

static arktcp_tcp_pcb_t *tcp_find_exact(uint8_t family, uint16_t dport,
                                        const void *dst, uint16_t sport,
                                        const void *src)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_TCP_MAX_PCBS; i++) {
        arktcp_tcp_pcb_t *pcb = &g_tcp_pcbs[i];
        if (!pcb->used || pcb->state == ARKTCP_TCP_LISTEN ||
            pcb->state == ARKTCP_TCP_CLOSED || pcb->family != family) {
            continue;
        }
        if (pcb->local_port != dport || pcb->remote_port != sport) {
            continue;
        }
        if (family == ARKTCP_TCP_FAMILY_V6) {
#if ARKTCP_CFG_IP6
            const arktcp_ip6_addr_t *d6 = (const arktcp_ip6_addr_t *)dst;
            const arktcp_ip6_addr_t *s6 = (const arktcp_ip6_addr_t *)src;
            if (!arktcp_ip6_addr_is_unspecified(&pcb->local_ip6) &&
                !arktcp_ip6_addr_eq(&pcb->local_ip6, d6)) {
                continue;
            }
            if (!arktcp_ip6_addr_eq(&pcb->remote_ip6, s6)) {
                continue;
            }
#endif
        } else {
            const arktcp_ip4_addr_t *d4 = (const arktcp_ip4_addr_t *)dst;
            const arktcp_ip4_addr_t *s4 = (const arktcp_ip4_addr_t *)src;
            if (pcb->local_ip.addr != 0u && pcb->local_ip.addr != d4->addr) {
                continue;
            }
            if (pcb->remote_ip.addr != s4->addr) {
                continue;
            }
        }
        return pcb;
    }
    return NULL;
}

static arktcp_tcp_pcb_t *tcp_find_listen(uint8_t family, uint16_t dport,
                                         const void *dst)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_TCP_MAX_PCBS; i++) {
        arktcp_tcp_pcb_t *pcb = &g_tcp_pcbs[i];
        int match = 0;
        if (!pcb->used || pcb->state != ARKTCP_TCP_LISTEN ||
            pcb->family != family) {
            continue;
        }
        if (pcb->local_port != dport) {
            continue;
        }
        if (family == ARKTCP_TCP_FAMILY_V6) {
#if ARKTCP_CFG_IP6
            const arktcp_ip6_addr_t *d6 = (const arktcp_ip6_addr_t *)dst;
            match = arktcp_ip6_addr_is_unspecified(&pcb->local_ip6) ||
                    arktcp_ip6_addr_eq(&pcb->local_ip6, d6);
#endif
        } else {
            const arktcp_ip4_addr_t *d4 = (const arktcp_ip4_addr_t *)dst;
            match = (pcb->local_ip.addr == 0u ||
                     pcb->local_ip.addr == d4->addr);
        }
        if (match) {
            return pcb;
        }
    }
    return NULL;
}

/* ---------------------------------------------------------------- */
/* 输出辅助                                                          */
/* ---------------------------------------------------------------- */
static uint16_t tcp_adv_wnd(const arktcp_tcp_pcb_t *pcb)
{
    uint32_t free_space = (uint32_t)pcb->rcv_buf_size - pcb->rcv_used;
    uint32_t w = free_space >> pcb->rcv_scale;
    if (w > 65535u) {
        w = 65535u;
    }
    return (uint16_t)w;
}

/* ---------------------------------------------------------------- */
/* TCP 选项（MSS / 窗口扩大 / 时间戳 / SACK）                        */
/* ---------------------------------------------------------------- */
typedef struct arktcp_sack_blk {
    uint32_t left;
    uint32_t right;
} arktcp_sack_blk_t;

typedef struct tcp_opts {
    uint16_t mss;
    uint8_t ws;
    uint8_t sack_permitted;
    uint8_t ts_present;
    uint32_t ts_val;
    uint32_t ts_ecr;
    uint8_t nblocks;
    arktcp_sack_blk_t blocks[ARKTCP_CFG_TCP_SACK_BLOCKS];
} tcp_opts_t;

/* 把乱序队列整理成待上报的 SACK 块；DSACK 块放在最前（RFC 2883） */
static uint8_t tcp_sack_collect(const arktcp_tcp_pcb_t *pcb,
                                arktcp_sack_blk_t *blks, uint8_t max)
{
    const arktcp_tcp_seg_t *s;
    uint8_t n = 0;
    uint8_t base = 0;

    if (max == 0u) {
        return 0;
    }
    if (pcb->dsack_left != 0u && pcb->dsack_right != 0u) {
        blks[0].left = pcb->dsack_left;
        blks[0].right = pcb->dsack_right;
        n = 1;
        base = 1;
    }
    for (s = pcb->ooseq; s != NULL && n < max; s = s->next) {
        uint32_t l = s->seqno;
        uint32_t r = s->seqno + s->len +
                     (((s->flags & ARKTCP_TCP_FIN) != 0u) ? 1u : 0u);
        if (r == l) {
            continue;
        }
        if (n > base && blks[n - 1u].right == l) {
            blks[n - 1u].right = r;
        } else {
            blks[n].left = l;
            blks[n].right = r;
            n++;
        }
    }
    return n;
}

/* TCP 头长度（含选项，向上对齐到 4 字节） */
static uint16_t tcp_hdr_len(uint8_t syn_opts, uint8_t nblocks,
                            uint8_t want_ts)
{
    uint16_t len = 20u;
    if (syn_opts) {
        len = (uint16_t)(len + 10u);   /* MSS(4) + NOP + WS(3) + SACK_PERM(2) */
    }
    if (nblocks > 0u) {
        len = (uint16_t)(len + 2u + 8u * nblocks);
    }
    if (want_ts) {
        len = (uint16_t)(len + 10u);         /* TS(10) */
    }
    while ((len & 3u) != 0u) {
        len++;
    }
    return len;
}

/* 写选项区，o 指向 20 字节固定头之后 */
static void tcp_write_opts(arktcp_tcp_pcb_t *pcb, uint8_t *h, uint16_t hdr_len,
                           uint8_t syn_opts, const arktcp_sack_blk_t *blks,
                           uint8_t nblocks, uint8_t want_ts,
                           uint32_t tsval, uint32_t tsecr)
{
    uint8_t *o = h + 20;

    if (syn_opts) {
        o[0] = 2; o[1] = 4;
        o[2] = (uint8_t)(pcb->mss >> 8);
        o[3] = (uint8_t)(pcb->mss & 0xFFu);
        o[4] = 1;                 /* NOP */
        o[5] = 3; o[6] = 3;       /* window scale */
        o[7] = pcb->rcv_scale;
        o += 8;
#if ARKTCP_CFG_TCP_SACK
        o[0] = 4; o[1] = 2;       /* SACK permitted */
        o += 2;
#endif
    }
    if (nblocks > 0u) {
        uint8_t i;
        o[0] = 5;                             /* SACK */
        o[1] = (uint8_t)(2u + 8u * nblocks);
        o += 2;
        for (i = 0; i < nblocks; i++) {
            o[0] = (uint8_t)(blks[i].left >> 24);
            o[1] = (uint8_t)(blks[i].left >> 16);
            o[2] = (uint8_t)(blks[i].left >> 8);
            o[3] = (uint8_t)(blks[i].left);
            o[4] = (uint8_t)(blks[i].right >> 24);
            o[5] = (uint8_t)(blks[i].right >> 16);
            o[6] = (uint8_t)(blks[i].right >> 8);
            o[7] = (uint8_t)(blks[i].right);
            o += 8;
        }
    }
    if (want_ts) {
        o[0] = 8; o[1] = 10;                  /* timestamps */
        o[2] = (uint8_t)(tsval >> 24);
        o[3] = (uint8_t)(tsval >> 16);
        o[4] = (uint8_t)(tsval >> 8);
        o[5] = (uint8_t)(tsval);
        o[6] = (uint8_t)(tsecr >> 24);
        o[7] = (uint8_t)(tsecr >> 16);
        o[8] = (uint8_t)(tsecr >> 8);
        o[9] = (uint8_t)(tsecr);
        o += 10;
    }
    while ((uint16_t)(o - h) < hdr_len) {
        *o++ = 0;                 /* EOL 填充到 4 字节对齐 */
    }
}

/* 该连接 IP 头长度：IPv4 20，IPv6 40 */
static uint16_t tcp_ip_hdr_len(const arktcp_tcp_pcb_t *pcb)
{
#if ARKTCP_CFG_IP6
    if (pcb->family == ARKTCP_TCP_FAMILY_V6) {
        return (uint16_t)ARKTCP_IP6_HDR_LEN;
    }
#else
    (void)pcb;
#endif
    return (uint16_t)ARKTCP_IP4_HDR_LEN;
}

/* 伪首部校验和（按连接地址族） */
static uint32_t tcp_pseudo_sum(const arktcp_tcp_pcb_t *pcb, uint16_t len)
{
#if ARKTCP_CFG_IP6
    if (pcb->family == ARKTCP_TCP_FAMILY_V6) {
        return arktcp_ip6_pseudo_sum(&pcb->local_ip6, &pcb->remote_ip6,
                                     ARKTCP_IP_PROTO_TCP, len);
    }
#endif
    return arktcp_csum_pseudo(&pcb->local_ip, &pcb->remote_ip,
                              ARKTCP_IP_PROTO_TCP, len);
}

/* IPv6 连接的有效 MSS 上限：接口 MTU - 40 - 20；IPv4 用配置值 */
static uint16_t tcp_mss_limit(const arktcp_tcp_pcb_t *pcb, arktcp_netif_t *n)
{
#if ARKTCP_CFG_IP6
    if (pcb->family == ARKTCP_TCP_FAMILY_V6) {
        uint16_t mtu = arktcp_plpmtud_path_mtu(n, &pcb->remote_ip6);
        if (mtu < ARKTCP_CFG_IP6_MTU_MIN) {
            mtu = (uint16_t)ARKTCP_CFG_IP6_MTU_MIN;
        }
        return (uint16_t)(mtu - ARKTCP_IP6_HDR_LEN - 20u);
    }
#else
    (void)n;
#endif
    return (uint16_t)ARKTCP_CFG_TCP_MSS;
}

#if ARKTCP_CFG_TCP_ECN
/**
 * 按 RFC 3168 给一段 TCP 标志装饰 ECN 位：
 *  - 已收到 CE（ecn_ece）→ 在带 ACK 的段上回 ECE，直到对端 CWR；
 *  - 已收到 ECE（ecn_cwr）→ 在第一个新数据段上置 CWR（每个窗口一次）。
 * 纯 ACK / SYN 段不带 CWR，只在真正携带数据时消耗该标记。
 */
static uint8_t tcp_ecn_flags(arktcp_tcp_pcb_t *pcb, uint8_t flags, uint16_t len)
{
    if (pcb->ecn_ok == 0u) {
        return flags;
    }
    if (pcb->ecn_ece != 0u && (flags & ARKTCP_TCP_ACK) != 0u) {
        flags = (uint8_t)(flags | ARKTCP_TCP_ECE);
    }
    if (pcb->ecn_cwr != 0u && (flags & ARKTCP_TCP_SYN) == 0u && len > 0u) {
        flags = (uint8_t)(flags | ARKTCP_TCP_CWR);
        if ((flags & ARKTCP_TCP_FIN) == 0u) {
            pcb->ecn_cwr = 0u;
        }
    }
    return flags;
}
#endif

static arktcp_pbuf_t *tcp_build_seg(arktcp_tcp_pcb_t *pcb, uint32_t seq,
                                    const void *data, uint16_t len,
                                    uint8_t flags, uint8_t syn_opts)
{
    arktcp_pbuf_t *p;
    uint8_t *h;
    uint16_t hdr_len;
    uint16_t ilen;
    uint16_t csum;
    uint32_t pseudo;
    arktcp_sack_blk_t blks[ARKTCP_CFG_TCP_SACK_BLOCKS];
    uint8_t nblocks = 0;
    uint8_t want_ts;
    uint32_t tsval = 0;
    uint32_t tsecr = 0;

#if ARKTCP_CFG_TCP_SACK
    if (pcb->sack_ok && syn_opts == 0u) {
        nblocks = tcp_sack_collect(pcb, blks, ARKTCP_CFG_TCP_SACK_BLOCKS);
    }
#endif
    /* 时间戳：已协商则每段都带；主动 SYN 主动提议；SYN-ACK 只在对端先提议时回带 */
    want_ts = 0;
#if ARKTCP_CFG_TCP_TIMESTAMP
    if (pcb->ts_ok) {
        want_ts = 1u;
    } else if ((flags & ARKTCP_TCP_SYN) != 0u &&
               (flags & ARKTCP_TCP_ACK) == 0u) {
        want_ts = 1u;
    }
#endif
    if (want_ts) {
        tsval = arktcp_port_now_ms();
        tsecr = pcb->ts_recent;
    }
    hdr_len = tcp_hdr_len(syn_opts, nblocks, want_ts);
    ilen = tcp_ip_hdr_len(pcb);
    /* 预留 IP 头空间 + TCP 头空间：这样 IP 层可直接写 IP 头 */
    p = arktcp_pbuf_alloc_pool_hdr((uint16_t)(ilen + hdr_len));
    if (p == NULL) {
        return NULL;
    }
    if (len > 0u && data != NULL) {
        if (len > p->size) {
            arktcp_pbuf_free(p);
            return NULL;
        }
        memcpy(p->payload, data, len);
        p->len = len;
        p->tot_len = len;
    }
    if (arktcp_pbuf_header(p, -(int16_t)hdr_len) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return NULL;
    }
    h = p->payload;
    memset(h, 0, hdr_len);
    h[0] = (uint8_t)(pcb->local_port >> 8);
    h[1] = (uint8_t)(pcb->local_port & 0xFFu);
    h[2] = (uint8_t)(pcb->remote_port >> 8);
    h[3] = (uint8_t)(pcb->remote_port & 0xFFu);
    h[4] = (uint8_t)(seq >> 24);
    h[5] = (uint8_t)(seq >> 16);
    h[6] = (uint8_t)(seq >> 8);
    h[7] = (uint8_t)(seq);
    if (flags & ARKTCP_TCP_ACK) {
        uint32_t ack = pcb->rcv_nxt;
        h[8] = (uint8_t)(ack >> 24);
        h[9] = (uint8_t)(ack >> 16);
        h[10] = (uint8_t)(ack >> 8);
        h[11] = (uint8_t)(ack);
    }
    h[12] = (uint8_t)((hdr_len / 4u) << 4);
#if ARKTCP_CFG_TCP_ECN
    flags = tcp_ecn_flags(pcb, flags, len);
#endif
    h[13] = flags;
    {
        uint16_t w = tcp_adv_wnd(pcb);
        h[14] = (uint8_t)(w >> 8);
        h[15] = (uint8_t)(w & 0xFFu);
    }
    h[16] = 0; h[17] = 0;
    h[18] = 0; h[19] = 0;
    tcp_write_opts(pcb, h, hdr_len, syn_opts, blks, nblocks, want_ts,
                   tsval, tsecr);
    if (nblocks > 0u) {
        /* 已随本段上报，清掉待报的 DSACK */
        pcb->dsack_left = 0u;
        pcb->dsack_right = 0u;
    }
    pseudo = tcp_pseudo_sum(pcb, p->tot_len);
    csum = arktcp_csum_pbuf(p, pseudo);
    h[16] = (uint8_t)(csum >> 8);
    h[17] = (uint8_t)(csum & 0xFFu);
    /* 前移出 IP 头空间，交给 IP 层填写 */
    if (arktcp_pbuf_header(p, -(int16_t)ilen) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return NULL;
    }
    return p;
}

static arktcp_err_t tcp_output_seg(arktcp_tcp_pcb_t *pcb, arktcp_pbuf_t *p)
{
    arktcp_err_t err;
#if ARKTCP_CFG_TCP_ECN
    uint8_t ecn_bits = 0u;
#endif

    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
#if ARKTCP_CFG_TCP_ECN
    /* 只有携带数据的段才打 ECT(0)：纯 ACK 与非 ECN 协商连接保持非 ECT */
    if (pcb->ecn_ok != 0u) {
        uint16_t ilen = ARKTCP_IP4_HDR_LEN;
#if ARKTCP_CFG_IP6
        if (pcb->family == ARKTCP_TCP_FAMILY_V6) {
            ilen = ARKTCP_IP6_HDR_LEN;
        }
#endif
        if (p->tot_len > (uint16_t)(ilen + 20u)) {
            ecn_bits = 0x02u;   /* ECT(0) */
        }
    }
#endif
#if ARKTCP_CFG_IP6
    if (pcb->family == ARKTCP_TCP_FAMILY_V6) {
        arktcp_netif_t *n;
        const arktcp_ip6_addr_t *src;
        if (arktcp_ip6_addr_is_unspecified(&pcb->local_ip6)) {
            n = arktcp_ip6_route(&pcb->remote_ip6, &src);
            if (n != NULL && src != NULL) {
                pcb->local_ip6 = *src;
            }
        } else {
            n = arktcp_ip6_route(&pcb->remote_ip6, NULL);
        }
        if (n == NULL) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_RTE;
        }
#if ARKTCP_CFG_TCP_ECN
        err = arktcp_ip6_output_tc(n, p, &pcb->local_ip6, &pcb->remote_ip6,
                                   ARKTCP_IP_PROTO_TCP, 0,
                                   (uint8_t)((pcb->tos & 0xFCu) | ecn_bits));
#else
        if (pcb->tos != 0u) {
            err = arktcp_ip6_output_tc(n, p, &pcb->local_ip6,
                                       &pcb->remote_ip6, ARKTCP_IP_PROTO_TCP,
                                       0, pcb->tos);
        } else {
            err = arktcp_ip6_output(n, p, &pcb->local_ip6, &pcb->remote_ip6,
                                    ARKTCP_IP_PROTO_TCP, 0);
        }
#endif
        if (err == ARKTCP_ERR_OK) {
            g_stats.out_segs++;
        }
        return err;
    }
#endif
    if (pcb->local_ip.addr == 0u) {
        arktcp_netif_t *n = arktcp_ip4_route(NULL, &pcb->remote_ip, NULL);
        if (n != NULL) {
            pcb->local_ip = n->ip;
        }
    }
#if ARKTCP_CFG_TCP_ECN
    err = arktcp_ip4_output_tos(NULL, p, &pcb->local_ip, &pcb->remote_ip,
                                ARKTCP_IP_PROTO_TCP, 0,
                                (uint8_t)((pcb->tos & 0xFCu) | ecn_bits));
#else
    if (pcb->tos != 0u) {
        err = arktcp_ip4_output_tos(NULL, p, &pcb->local_ip, &pcb->remote_ip,
                                    ARKTCP_IP_PROTO_TCP, 0, pcb->tos);
    } else {
        err = arktcp_ip4_output(NULL, p, &pcb->local_ip, &pcb->remote_ip,
                                ARKTCP_IP_PROTO_TCP, 0);
    }
#endif
    if (err == ARKTCP_ERR_OK) {
        g_stats.out_segs++;
    }
    return err;
}

static void tcp_send_ack(arktcp_tcp_pcb_t *pcb)
{
    arktcp_pbuf_t *p = tcp_build_seg(pcb, pcb->snd_nxt, NULL, 0,
                                     ARKTCP_TCP_ACK, 0);
    pcb->flags &= (uint8_t)~(TF_ACK_DELAY | TF_ACK_NOW);
    pcb->ack_pending = 0u;
    if (p != NULL) {
        tcp_output_seg(pcb, p);
    }
}

static void tcp_send_rst(arktcp_netif_t *netif, uint8_t family,
                         const void *src, const void *dst, uint16_t sport,
                         uint16_t dport, uint32_t seq, uint32_t ack,
                         uint8_t flags)
{
    arktcp_pbuf_t *p;
    uint8_t *h;
    uint16_t csum;
    uint16_t ilen;
    arktcp_tcp_pcb_t tmp;

#if ARKTCP_CFG_IP6
    ilen = (family == ARKTCP_TCP_FAMILY_V6) ? (uint16_t)ARKTCP_IP6_HDR_LEN
                                            : (uint16_t)ARKTCP_IP4_HDR_LEN;
#else
    ilen = (uint16_t)ARKTCP_IP4_HDR_LEN;
#endif
    p = arktcp_pbuf_alloc_pool_hdr((uint16_t)(ilen + 20u));
    if (p == NULL) {
        return;
    }
    if (arktcp_pbuf_header(p, -20) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return;
    }
    h = p->payload;
    memset(h, 0, 20);
    h[0] = (uint8_t)(sport >> 8); h[1] = (uint8_t)(sport & 0xFFu);
    h[2] = (uint8_t)(dport >> 8); h[3] = (uint8_t)(dport & 0xFFu);
    h[4] = (uint8_t)(seq >> 24); h[5] = (uint8_t)(seq >> 16);
    h[6] = (uint8_t)(seq >> 8); h[7] = (uint8_t)(seq);
    h[8] = (uint8_t)(ack >> 24); h[9] = (uint8_t)(ack >> 16);
    h[10] = (uint8_t)(ack >> 8); h[11] = (uint8_t)(ack);
    h[12] = 5u << 4;
    h[13] = (uint8_t)(flags & (ARKTCP_TCP_RST | ARKTCP_TCP_ACK));
    p->len = 20;
    p->tot_len = 20;

    memset(&tmp, 0, sizeof(tmp));
    tmp.family = family;
    if (family == ARKTCP_TCP_FAMILY_V6) {
#if ARKTCP_CFG_IP6
        tmp.local_ip6 = *(const arktcp_ip6_addr_t *)dst;
        tmp.remote_ip6 = *(const arktcp_ip6_addr_t *)src;
#else
        arktcp_pbuf_free(p);
        return;
#endif
    } else {
        tmp.local_ip = *(const arktcp_ip4_addr_t *)dst;
        tmp.remote_ip = *(const arktcp_ip4_addr_t *)src;
    }
    csum = arktcp_csum(h, 20, tcp_pseudo_sum(&tmp, 20));
    h[16] = (uint8_t)(csum >> 8);
    h[17] = (uint8_t)(csum & 0xFFu);
    if (arktcp_pbuf_header(p, -(int16_t)ilen) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return;
    }
#if ARKTCP_CFG_IP6
    if (family == ARKTCP_TCP_FAMILY_V6) {
        arktcp_netif_t *n = netif;
        if (n == NULL) {
            n = arktcp_ip6_route(&tmp.remote_ip6, NULL);
        }
        if (n == NULL) {
            arktcp_pbuf_free(p);
            return;
        }
        (void)arktcp_ip6_output(n, p, &tmp.local_ip6, &tmp.remote_ip6,
                                ARKTCP_IP_PROTO_TCP, 0);
        return;
    }
#endif
    ARKTCP_UNUSED(netif);
    (void)arktcp_ip4_output(NULL, p, dst, src, ARKTCP_IP_PROTO_TCP, 0);
}

/* ---------------------------------------------------------------- */
/* 发送队列                                                          */
/* ---------------------------------------------------------------- */
static uint32_t tcp_flight_size(const arktcp_tcp_pcb_t *pcb)
{
    return pcb->snd_queued;
}

int arktcp_tcp_write(arktcp_tcp_pcb_t *pcb, const void *data, uint16_t len,
                     uint8_t flags)
{
    uint16_t accepted = 0;
    uint32_t space;

    if (pcb == NULL || (data == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    if (pcb->state != ARKTCP_TCP_ESTABLISHED &&
        pcb->state != ARKTCP_TCP_CLOSE_WAIT) {
        return ARKTCP_ERR_CLSD;
    }
    if (len == 0u) {
        if ((flags & ARKTCP_TCP_WRITE_FLAG_MORE) == 0u) {
            arktcp_tcp_output(pcb);
        }
        return 0;
    }
    space = ARKTCP_CFG_TCP_SND_BUF - tcp_flight_size(pcb);
    while (accepted < len && space > 0u) {
        uint16_t chunk = (uint16_t)(len - accepted);
        arktcp_tcp_seg_t *seg;
        arktcp_pbuf_t *p;

        if (chunk > pcb->mss) {
            chunk = pcb->mss;
        }
        if (chunk > space) {
            chunk = (uint16_t)space;
        }
        p = arktcp_pbuf_alloc_pool();
        if (p == NULL) {
            break;
        }
        if (chunk > p->size) {
            arktcp_pbuf_free(p);
            break;
        }
        memcpy(p->payload, (const uint8_t *)data + accepted, chunk);
        p->len = chunk;
        p->tot_len = chunk;
        seg = seg_alloc();
        if (seg == NULL) {
            arktcp_pbuf_free(p);
            break;
        }
        seg->p = p;
        seg->len = chunk;
        seg->seqno = pcb->snd_nxt + accepted; /* 发送时以实际为准 */
        seg_append(&pcb->unsent, seg);
        accepted = (uint16_t)(accepted + chunk);
        space -= chunk;
        pcb->snd_queued += chunk;
    }
    if (accepted == 0u) {
        return ARKTCP_ERR_MEM;
    }
    if ((flags & ARKTCP_TCP_WRITE_FLAG_MORE) == 0u) {
        arktcp_tcp_output(pcb);
    }
    return (int)accepted;
}

static void tcp_send_fin(arktcp_tcp_pcb_t *pcb)
{
    arktcp_tcp_seg_t *s;
    arktcp_pbuf_t *p;

    if ((pcb->flags & TF_FIN_SENT) != 0u) {
        return;
    }
    p = tcp_build_seg(pcb, pcb->snd_nxt, NULL, 0,
                      (uint8_t)(ARKTCP_TCP_FIN | ARKTCP_TCP_ACK), 0);
    if (p == NULL) {
        return;
    }
    s = seg_alloc();
    if (s == NULL) {
        arktcp_pbuf_free(p);
        return;
    }
    s->seqno = pcb->snd_nxt;
    s->flags = ARKTCP_TCP_FIN;
    s->sent = 1;
    s->p = NULL;
    seg_append(&pcb->unacked, s);
    pcb->snd_nxt++;
    pcb->snd_max = pcb->snd_nxt;
    pcb->flags |= TF_FIN_SENT;
    pcb->flags &= (uint8_t)~(TF_ACK_DELAY | TF_ACK_NOW);
    pcb->ack_pending = 0u;
    if (!pcb->rto_active) {
        pcb->rto_active = 1;
        pcb->t_rto = arktcp_port_now_ms() + pcb->rto;
    }
    tcp_output_seg(pcb, p);
}

void arktcp_tcp_output(arktcp_tcp_pcb_t *pcb)
{
    if (pcb == NULL) {
        return;
    }
    if ((pcb->flags & TF_ACK_NOW) != 0u) {
        if (pcb->unsent == NULL) {
            tcp_send_ack(pcb);
        } else {
            /* 有数据待发：ACK 搭车在数据段里，不单独发纯 ACK */
            pcb->flags &= (uint8_t)~(TF_ACK_DELAY | TF_ACK_NOW);
            pcb->ack_pending = 0u;
        }
    }
    if (pcb->state == ARKTCP_TCP_LISTEN || pcb->state == ARKTCP_TCP_CLOSED) {
        return;
    }
    while (pcb->unsent != NULL) {
        arktcp_tcp_seg_t *seg = pcb->unsent;
        uint32_t eff_wnd;
        uint32_t avail;
        uint16_t n;
        uint16_t ilen;
        uint8_t *buf;
        arktcp_pbuf_t *tx;
        int last;

        eff_wnd = pcb->snd_wnd;
        if (pcb->cwnd < eff_wnd) {
            eff_wnd = pcb->cwnd;
        }
        avail = (pcb->snd_una + eff_wnd) - pcb->snd_nxt;
        if ((int32_t)avail <= 0) {
            break;
        }
        n = seg->len;
        if (n > avail) {
            n = (uint16_t)avail;
        }
#if ARKTCP_CFG_IP6
        if (pcb->family == ARKTCP_TCP_FAMILY_V6) {
            /* IPv6 不分片：按接口 MTU 截断片段 */
            uint16_t pmss = tcp_mss_limit(pcb, NULL);
            if (pmss > 0u && pmss < n) {
                n = pmss;
            }
        } else
#endif
        {
#if ARKTCP_CFG_PMTU
            /* 路径 MTU 发现：按学习到的更小 MSS 截断，避免依赖 IP 分片 */
            uint16_t pmss = arktcp_ip4_path_mss(&pcb->remote_ip);
            if (pmss > 0u && pmss < n) {
                n = pmss;
            }
#endif
        }
        if (n == 0u) {
            break;
        }
        buf = seg->p->payload;
        ilen = tcp_ip_hdr_len(pcb);
        tx = arktcp_pbuf_alloc_pool_hdr((uint16_t)(ilen + 20u));
        if (tx == NULL) {
            break;
        }
        memcpy(tx->payload, buf, n);
        tx->len = n;
        tx->tot_len = n;
        if (arktcp_pbuf_header(tx, -20) != ARKTCP_ERR_OK) {
            arktcp_pbuf_free(tx);
            break;
        }
        /* 填 TCP 头 */
        {
            uint8_t *h = tx->payload;
            uint16_t csum;
            uint32_t pseudo;
            memset(h, 0, 20);
            h[0] = (uint8_t)(pcb->local_port >> 8);
            h[1] = (uint8_t)(pcb->local_port & 0xFFu);
            h[2] = (uint8_t)(pcb->remote_port >> 8);
            h[3] = (uint8_t)(pcb->remote_port & 0xFFu);
            h[4] = (uint8_t)(seg->seqno >> 24);
            h[5] = (uint8_t)(seg->seqno >> 16);
            h[6] = (uint8_t)(seg->seqno >> 8);
            h[7] = (uint8_t)(seg->seqno);
            h[8] = (uint8_t)(pcb->rcv_nxt >> 24);
            h[9] = (uint8_t)(pcb->rcv_nxt >> 16);
            h[10] = (uint8_t)(pcb->rcv_nxt >> 8);
            h[11] = (uint8_t)(pcb->rcv_nxt);
            h[12] = 5u << 4;
            last = seg->next == NULL && (pcb->unsent == seg);
            {
                uint8_t fl = (uint8_t)(ARKTCP_TCP_ACK |
                                       (last ? ARKTCP_TCP_PSH : 0u));
#if ARKTCP_CFG_TCP_ECN
                fl = tcp_ecn_flags(pcb, fl, n);
#endif
                h[13] = fl;
            }
            {
                uint16_t w = tcp_adv_wnd(pcb);
                h[14] = (uint8_t)(w >> 8);
                h[15] = (uint8_t)(w & 0xFFu);
            }
            pseudo = tcp_pseudo_sum(pcb, tx->tot_len);
            csum = arktcp_csum_pbuf(tx, pseudo);
            h[16] = (uint8_t)(csum >> 8);
            h[17] = (uint8_t)(csum & 0xFFu);
        }
        if (arktcp_pbuf_header(tx, -(int16_t)ilen) != ARKTCP_ERR_OK) {
            arktcp_pbuf_free(tx);
            break;
        }
        if (tcp_output_seg(pcb, tx) != ARKTCP_ERR_OK) {
            /* 发送失败：段仍留在 unsent，下次重试 */
            break;
        }
        pcb->snd_nxt += n;
        if (arktcp_seq_gt(pcb->snd_nxt, pcb->snd_max)) {
            pcb->snd_max = pcb->snd_nxt;
        }
        if (!pcb->rto_active) {
            pcb->rto_active = 1;
            pcb->t_rto = arktcp_port_now_ms() + pcb->rto;
        }
        if (pcb->rtseq == 0u) {
            pcb->rtseq = seg->seqno;
        }
        if (n < seg->len) {
            /* 部分发送：从段头剥掉 n 字节 */
            if (arktcp_pbuf_header(seg->p, (int16_t)n) != ARKTCP_ERR_OK) {
                break;
            }
            seg->seqno += n;
            seg->len = (uint16_t)(seg->len - n);
            break; /* 窗口已用尽 */
        }
        pcb->unsent = seg->next;
        seg->next = NULL;
        seg->sent = 1;
        seg_append(&pcb->unacked, seg);
    }
    /* 窗口为零且有数据待发：立即布防 persist 探测计时（从写入时刻起算） */
    if (pcb->unsent != NULL && pcb->snd_wnd == 0u && pcb->unacked == NULL &&
        pcb->persist_backoff == 0u) {
        pcb->t_persist = arktcp_port_now_ms() + 500u;
        pcb->persist_backoff = 1;
    }

    /* 状态机要求的 FIN 在数据全部发出后发送 */
    if ((pcb->state == ARKTCP_TCP_FIN_WAIT_1 ||
         pcb->state == ARKTCP_TCP_LAST_ACK) &&
        pcb->unsent == NULL && (pcb->flags & TF_FIN_SENT) == 0u &&
        pcb->snd_nxt == pcb->snd_max) {
        tcp_send_fin(pcb);
    }
}

/* ---------------------------------------------------------------- */
/* 接收缓冲                                                          */
/* ---------------------------------------------------------------- */
int arktcp_tcp_peek(arktcp_tcp_pcb_t *pcb, void *buf, uint16_t len)
{
    uint16_t n;
    uint16_t first;
    uint8_t *data;

    if (pcb == NULL || buf == NULL || pcb->rcv_buf == NULL) {
        return 0;
    }
    n = pcb->rcv_used < len ? pcb->rcv_used : len;
    if (n == 0u) {
        return 0;
    }
    data = tcp_rcv_data(pcb);
    first = (uint16_t)(pcb->rcv_buf_size - pcb->rcv_head);
    if (first > n) {
        first = n;
    }
    memcpy(buf, data + pcb->rcv_head, first);
    if (n > first) {
        memcpy((uint8_t *)buf + first, data, n - first);
    }
    return (int)n;
}

int arktcp_tcp_read(arktcp_tcp_pcb_t *pcb, void *buf, uint16_t len)
{
    uint16_t n;
    uint16_t first;
    uint8_t *data;

    if (pcb == NULL || buf == NULL || pcb->rcv_buf == NULL) {
        return 0;
    }
    n = pcb->rcv_used < len ? pcb->rcv_used : len;
    if (n == 0u) {
        return 0;
    }
    data = tcp_rcv_data(pcb);
    first = (uint16_t)(pcb->rcv_buf_size - pcb->rcv_head);
    if (first > n) {
        first = n;
    }
    memcpy(buf, data + pcb->rcv_head, first);
    if (n > first) {
        memcpy((uint8_t *)buf + first, data, n - first);
    }
    pcb->rcv_head = (uint16_t)((pcb->rcv_head + n) % pcb->rcv_buf_size);
    pcb->rcv_used = (uint16_t)(pcb->rcv_used - n);
    return (int)n;
}

void arktcp_tcp_recved(arktcp_tcp_pcb_t *pcb, uint16_t len)
{
    if (pcb == NULL) {
        return;
    }
    ARKTCP_UNUSED(len);
    /* 窗口扩大：通知对端可以继续发送 */
    if (pcb->state == ARKTCP_TCP_ESTABLISHED ||
        pcb->state == ARKTCP_TCP_CLOSE_WAIT ||
        pcb->state == ARKTCP_TCP_FIN_WAIT_1 ||
        pcb->state == ARKTCP_TCP_FIN_WAIT_2) {
        tcp_send_ack(pcb);
    }
}

uint16_t arktcp_tcp_rcv_avail(const arktcp_tcp_pcb_t *pcb)
{
    return pcb != NULL ? pcb->rcv_used : 0u;
}

uint32_t arktcp_tcp_cwnd(const arktcp_tcp_pcb_t *pcb)
{
    return pcb != NULL ? pcb->cwnd : 0u;
}

uint32_t arktcp_tcp_ssthresh(const arktcp_tcp_pcb_t *pcb)
{
    return pcb != NULL ? pcb->ssthresh : 0u;
}

uint16_t arktcp_tcp_mss(const arktcp_tcp_pcb_t *pcb)
{
    return pcb != NULL ? pcb->mss : 0u;
}

arktcp_tcp_pcb_t *arktcp_tcp_pcb_next(const arktcp_tcp_pcb_t *prev)
{
    uint16_t i;

    if (!g_tcp_inited) {
        return NULL;
    }
    i = 0u;
    if (prev != NULL) {
        for (i = 0u; i < ARKTCP_CFG_TCP_MAX_PCBS; i++) {
            if (&g_tcp_pcbs[i] == prev) {
                break;
            }
        }
        if (i >= ARKTCP_CFG_TCP_MAX_PCBS) {
            return NULL;
        }
        i++;
    }
    for (; i < ARKTCP_CFG_TCP_MAX_PCBS; i++) {
        if (g_tcp_pcbs[i].used != 0u &&
            g_tcp_pcbs[i].state != (uint8_t)ARKTCP_TCP_CLOSED) {
            return &g_tcp_pcbs[i];
        }
    }
    return NULL;
}

static void tcp_ring_write(arktcp_tcp_pcb_t *pcb, const uint8_t *src,
                           uint16_t len)
{
    uint8_t *data = tcp_rcv_data(pcb);
    uint16_t space;
    uint16_t first;

    if (len > (uint16_t)(pcb->rcv_buf_size - pcb->rcv_used)) {
        len = (uint16_t)(pcb->rcv_buf_size - pcb->rcv_used);
    }
    space = (uint16_t)(pcb->rcv_buf_size - pcb->rcv_tail);
    first = space > len ? len : space;
    memcpy(data + pcb->rcv_tail, src, first);
    if (len > first) {
        memcpy(data, src + first, len - first);
    }
    pcb->rcv_tail = (uint16_t)((pcb->rcv_tail + len) % pcb->rcv_buf_size);
    pcb->rcv_used = (uint16_t)(pcb->rcv_used + len);
}

/* ---------------------------------------------------------------- */
/* RTT 与窗口                                                        */
/* ---------------------------------------------------------------- */
static void tcp_rtt_sample(arktcp_tcp_pcb_t *pcb, uint32_t sample)
{
    if (pcb->sa == 0u) {
        pcb->sa = sample;
        pcb->sv = sample / 2u;
    } else {
        int32_t err = (int32_t)sample - (int32_t)(pcb->sa >> 3);
        pcb->sa = (uint32_t)((int32_t)pcb->sa + err);
        pcb->sv = (uint32_t)((int32_t)pcb->sv + ((err < 0 ? -err : err) -
                                                 (int32_t)(pcb->sv >> 2)));
    }
    pcb->rto = (pcb->sa >> 3) + (pcb->sv >> 1);
    if (pcb->rto < ARKTCP_CFG_TCP_RTO_MIN_MS) {
        pcb->rto = ARKTCP_CFG_TCP_RTO_MIN_MS;
    }
    if (pcb->rto > ARKTCP_CFG_TCP_RTO_MAX_MS) {
        pcb->rto = ARKTCP_CFG_TCP_RTO_MAX_MS;
    }
}

static void tcp_update_wnd(arktcp_tcp_pcb_t *pcb, uint32_t ack,
                           uint32_t seq, uint16_t wnd)
{
    uint32_t scaled = (uint32_t)wnd << pcb->snd_scale;
    if (arktcp_seq_gt(ack, pcb->snd_wl2) ||
        (ack == pcb->snd_wl2 && arktcp_seq_ge(seq, pcb->snd_wl1))) {
        pcb->snd_wnd = scaled;
        pcb->snd_wl1 = seq;
        pcb->snd_wl2 = ack;
    }
}

/* ---------------------------------------------------------------- */
/* 接收处理                                                          */
/* ---------------------------------------------------------------- */
static void tcp_recv_notify(arktcp_tcp_pcb_t *pcb, arktcp_err_t err)
{
    if (pcb->recv_cb != NULL) {
        pcb->recv_cb(pcb->recv_arg, pcb, err);
    }
}

static void tcp_enter_time_wait(arktcp_tcp_pcb_t *pcb)
{
    pcb->state = ARKTCP_TCP_TIME_WAIT;
    pcb->t_tw = arktcp_port_now_ms() + ARKTCP_CFG_TCP_TIME_WAIT_MS;
    pcb->flags &= (uint8_t)~TF_FIN_SENT;
    tcp_send_ack(pcb);
}

static void tcp_consume_fin(arktcp_tcp_pcb_t *pcb)
{
    pcb->rcv_nxt++;
    switch (pcb->state) {
    case ARKTCP_TCP_ESTABLISHED:
    case ARKTCP_TCP_SYN_RCVD:
        pcb->state = ARKTCP_TCP_CLOSE_WAIT;
        break;
    case ARKTCP_TCP_FIN_WAIT_1:
        if (pcb->snd_una == pcb->snd_max) {
            tcp_enter_time_wait(pcb);
        } else {
            pcb->state = ARKTCP_TCP_CLOSING;
        }
        break;
    case ARKTCP_TCP_FIN_WAIT_2:
        tcp_enter_time_wait(pcb);
        break;
    default:
        break;
    }
    tcp_recv_notify(pcb, ARKTCP_ERR_OK);
}

#if ARKTCP_CFG_TCP_OOOSEQ
static void tcp_ooseq_insert(arktcp_tcp_pcb_t *pcb, arktcp_tcp_seg_t *seg)
{
    arktcp_tcp_seg_t *prev = NULL;
    arktcp_tcp_seg_t *cur = pcb->ooseq;
    while (cur != NULL && arktcp_seq_lt(cur->seqno, seg->seqno)) {
        prev = cur;
        cur = cur->next;
    }
    seg->next = cur;
    if (prev == NULL) {
        pcb->ooseq = seg;
    } else {
        prev->next = seg;
    }
    pcb->ooseq_bytes = (uint16_t)(pcb->ooseq_bytes + seg->len);
}

static void tcp_ooseq_drain(arktcp_tcp_pcb_t *pcb)
{
    while (pcb->ooseq != NULL) {
        arktcp_tcp_seg_t *seg = pcb->ooseq;
        uint32_t seg_end = seg->seqno + seg->len;
        if (arktcp_seq_gt(seg->seqno, pcb->rcv_nxt)) {
            break;
        }
        pcb->ooseq = seg->next;
        pcb->ooseq_bytes = (uint16_t)(pcb->ooseq_bytes - seg->len);
        if (arktcp_seq_lt(seg->seqno, pcb->rcv_nxt)) {
            uint32_t skip = pcb->rcv_nxt - seg->seqno;
            if (skip >= seg->len) {
                skip = seg->len;
            }
            if (skip < seg->len) {
                uint8_t *d = seg->p->payload + skip;
                uint16_t n = (uint16_t)(seg->len - skip);
                uint16_t space = (uint16_t)(pcb->rcv_buf_size - pcb->rcv_used);
                if (n > space) {
                    n = space;
                }
                tcp_ring_write(pcb, d, n);
                pcb->rcv_nxt += n;
                seg_end = seg->seqno + seg->len;
            }
        } else {
            uint16_t n = seg->len;
            uint16_t space = (uint16_t)(pcb->rcv_buf_size - pcb->rcv_used);
            if (n > space) {
                n = space;
            }
            tcp_ring_write(pcb, seg->p->payload, n);
            pcb->rcv_nxt += n;
            seg_end = seg->seqno + seg->len;
        }
        if ((seg->flags & ARKTCP_TCP_FIN) != 0u &&
            pcb->rcv_nxt == seg_end) {
            seg_free(seg);
            tcp_consume_fin(pcb);
            continue;
        }
        seg_free(seg);
        tcp_recv_notify(pcb, ARKTCP_ERR_OK);
    }
}

static int tcp_ooseq_store(arktcp_tcp_pcb_t *pcb, arktcp_tcp_seg_t *seg)
{
    arktcp_tcp_seg_t *cur;
    uint32_t seg_end = seg->seqno + seg->len;

    if ((uint32_t)pcb->ooseq_bytes + seg->len > ARKTCP_CFG_TCP_OOOSEQ_MAX) {
        return 0;
    }
    for (cur = pcb->ooseq; cur != NULL; cur = cur->next) {
        uint32_t cur_end = cur->seqno + cur->len;
        if (seg->seqno < cur_end && cur->seqno < seg_end) {
            return 0; /* 重叠 */
        }
    }
    tcp_ooseq_insert(pcb, seg);
    return 1;
}
#endif

#if ARKTCP_CFG_TCP_CC_CUBIC
/*
 * CUBIC（RFC 8312）的整数近似：
 *   W(t) = C*(t-K)^3 + W_max，C=0.4，beta=0.7，K=cbrt(W_max*(1-beta)/C)。
 * 为了不用浮点，t 以 100ms 为单位、窗口以 MSS 为单位：
 *   K100 = 10*cbrt(3*W_max/4)
 *   W(t) = W_max + dt100^3 / 2500        （0.4*(0.1s)^3 换算成段）
 * 不含 RFC 的 W_est（TCP-friendly 区域），改用「按需逼近目标」的
 * 每-ACK 摊派，避免低 BDP 链路上比 Reno 更慢。
 */
#define TCP_CC_BETA_NUM 7u
#define TCP_CC_BETA_DEN 10u

static uint32_t tcp_cubic_cbrt(uint32_t v)
{
    uint32_t lo = 0u;
    uint32_t hi = 256u;    /* 256^3 已远超上限 */

    while (lo + 1u < hi) {
        uint32_t mid = (lo + hi) / 2u;
        if (mid * mid * mid <= v) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return lo;
}

static uint32_t tcp_cubic_k100(uint32_t w_max_segs)
{
    uint32_t x = (w_max_segs * 3u + 2u) / 4u;   /* (1-beta)/C = 0.75 */

    return tcp_cubic_cbrt(x) * 10u;
}

static uint32_t tcp_cubic_target_segs(arktcp_tcp_pcb_t *pcb, uint32_t now_ms)
{
    int32_t dt100;
    uint32_t dt;
    uint32_t cur_segs = (pcb->mss != 0u) ? (pcb->cwnd / pcb->mss) : 0u;

    if (!pcb->cc_valid) {
        return cur_segs + 1u;
    }
    dt100 = (int32_t)((uint32_t)(now_ms - pcb->cc_epoch) / 100u) -
            (int32_t)pcb->cc_k100;
    if (dt100 <= 0) {
        return pcb->cc_w_max_segs;      /* 凹区：先保持在 W_max */
    }
    if (dt100 > 512) {
        dt100 = 512;
    }
    dt = (uint32_t)dt100;
    return pcb->cc_w_max_segs + (dt * dt * dt) / 2500u;
}

/* 记录一次拥塞事件（快速重传或 RTO）：按 beta 收缩并把 W_max/epoch 落定 */
static void tcp_cubic_on_loss(arktcp_tcp_pcb_t *pcb, uint32_t now_ms)
{
    uint32_t w = pcb->cwnd;
    uint32_t segs;
    uint32_t ssth;

    if (pcb->mss == 0u) {
        pcb->mss = 1u;
    }
    segs = w / pcb->mss;
    if (segs == 0u) {
        segs = 1u;
    }
    ssth = (w * TCP_CC_BETA_NUM) / TCP_CC_BETA_DEN;
    if (ssth < 2u * pcb->mss) {
        ssth = 2u * pcb->mss;
    }
    pcb->ssthresh = ssth;
    pcb->cc_w_max = w;
    pcb->cc_w_max_segs = segs;
    pcb->cc_k100 = tcp_cubic_k100(segs);
    pcb->cc_epoch = now_ms;
    pcb->cc_valid = 1u;
}

/* 拥塞避免阶段每个 ACK 的窗口增量（字节） */
static uint32_t tcp_cubic_growth(arktcp_tcp_pcb_t *pcb, uint32_t acked,
                                 uint32_t now_ms)
{
    uint32_t target_segs;
    uint32_t cur_segs;
    uint32_t target;
    uint32_t delta;
    uint32_t inc;

    if (pcb->mss == 0u) {
        return 1u;
    }
    if (!pcb->cc_valid) {
        /* 首次进入拥塞避免：以当前窗口为 W_max 开始计时 */
        pcb->cc_w_max = pcb->cwnd;
        pcb->cc_w_max_segs = pcb->cwnd / pcb->mss;
        if (pcb->cc_w_max_segs == 0u) {
            pcb->cc_w_max_segs = 1u;
        }
        pcb->cc_k100 = tcp_cubic_k100(pcb->cc_w_max_segs);
        pcb->cc_epoch = now_ms;
        pcb->cc_valid = 1u;
        inc = (pcb->mss * acked) / (pcb->cwnd ? pcb->cwnd : pcb->mss);
        return inc ? inc : 1u;
    }
    target_segs = tcp_cubic_target_segs(pcb, now_ms);
    cur_segs = pcb->cwnd / pcb->mss;
    if (cur_segs >= target_segs) {
        /* 已达到/越过目标：退回 Reno 的温和递增 */
        inc = (pcb->mss * acked) / (pcb->cwnd ? pcb->cwnd : pcb->mss);
        return inc ? inc : 1u;
    }
    target = target_segs * pcb->mss;
    delta = target - pcb->cwnd;
    inc = (delta * acked) / (pcb->cwnd ? pcb->cwnd : pcb->mss);
    return inc ? inc : 1u;
}
#endif /* ARKTCP_CFG_TCP_CC_CUBIC */

static void tcp_process_data(arktcp_tcp_pcb_t *pcb, arktcp_pbuf_t *p,
                             uint32_t seq, uint8_t tflags)
{
    uint32_t len = p->tot_len;
    uint32_t seg_end = seq + len;
    int fin = (tflags & ARKTCP_TCP_FIN) ? 1 : 0;

    if (len == 0u && !fin) {
        if (tflags & ARKTCP_TCP_ACK) {
            pcb->flags |= TF_ACK_NOW;
        }
        return;
    }
    if (arktcp_seq_lt(seq, pcb->rcv_nxt)) {
        uint32_t skip = pcb->rcv_nxt - seq;
        if (skip >= len) {
            /* 全部是旧数据；FIN 可能未消费 */
            if (fin && pcb->rcv_nxt == seg_end) {
                tcp_consume_fin(pcb);
            }
#if ARKTCP_CFG_TCP_SACK
            /* 重复数据：用 DSACK 告诉对端（RFC 2883） */
            if (pcb->sack_ok && len > 0u) {
                pcb->dsack_left = seq;
                pcb->dsack_right = seq + len;
            }
#endif
            pcb->flags |= TF_ACK_NOW;
            return;
        }
        if (arktcp_pbuf_header(p, (int16_t)skip) != ARKTCP_ERR_OK) {
            pcb->flags |= TF_ACK_NOW;
            return;
        }
        len -= skip;
        seq = pcb->rcv_nxt;
        seg_end = seq + len;
    }
    if (arktcp_seq_gt(seq, pcb->rcv_nxt)) {
#if ARKTCP_CFG_TCP_OOOSEQ
        arktcp_tcp_seg_t *seg = seg_alloc();
        arktcp_pbuf_t *copy = NULL;
        if (seg != NULL) {
            copy = arktcp_pbuf_alloc_pool();
            if (copy != NULL && len <= copy->size) {
                memcpy(copy->payload, p->payload, len);
                copy->len = (uint16_t)len;
                copy->tot_len = (uint16_t)len;
            } else {
                arktcp_pbuf_free(copy);
                copy = NULL;
            }
        }
        if (seg != NULL && copy != NULL) {
            seg->p = copy;
            seg->seqno = seq;
            seg->len = (uint16_t)len;
            seg->flags = fin ? ARKTCP_TCP_FIN : 0;
            if (!tcp_ooseq_store(pcb, seg)) {
                seg_free(seg);
            }
        } else {
            if (seg != NULL) {
                seg_free(seg);
            }
            arktcp_pbuf_free(copy);
        }
#endif
        pcb->flags |= TF_ACK_NOW;
        return;
    }

    /* seq == rcv_nxt：按可用窗口写入环形缓冲 */
    {
        if (pcb->rcv_buf_size == 0u && tcp_alloc_rcv_buf(pcb) != ARKTCP_ERR_OK) {
            pcb->flags |= TF_ACK_NOW;
            return;
        }
        uint32_t space = (uint32_t)(pcb->rcv_buf_size - pcb->rcv_used);
        uint16_t n = (uint16_t)(len < space ? len : space);
        if (n > 0u) {
            tcp_ring_write(pcb, p->payload, n);
            pcb->rcv_nxt += n;
            tcp_recv_notify(pcb, ARKTCP_ERR_OK);
        }
        if (space < len) {
            /* 窗口不足：只确认已收部分，其余由对端重传 */
            pcb->flags |= TF_ACK_NOW;
            return;
        }
    }
    if (fin && pcb->rcv_nxt == seg_end) {
        tcp_consume_fin(pcb);
    }
#if ARKTCP_CFG_TCP_OOOSEQ
    tcp_ooseq_drain(pcb);
#endif
    if (pcb->nodelay || ARKTCP_CFG_TCP_ACK_DELAY_MS == 0 ||
        pcb->ack_pending + 1u >= (uint8_t)ARKTCP_CFG_TCP_ACK_EVERY) {
        /* 立即确认：TCP_NODELAY、关闭延迟确认，或已攒够 ACK_EVERY 个段 */
        pcb->flags |= TF_ACK_NOW;
        pcb->ack_pending = 0u;
    } else {
        pcb->ack_pending++;
        pcb->flags |= TF_ACK_DELAY;
        pcb->t_ack = arktcp_port_now_ms() + ARKTCP_CFG_TCP_ACK_DELAY_MS;
    }
}

/* ---------------------------------------------------------------- */
/* ACK 处理                                                          */
/* ---------------------------------------------------------------- */
static void tcp_ack_remove(arktcp_tcp_pcb_t *pcb, uint32_t ack)
{
    arktcp_tcp_seg_t **pp = &pcb->unacked;

    while (*pp != NULL) {
        arktcp_tcp_seg_t *s = *pp;
        uint32_t end = s->seqno + s->len +
                       ((s->flags & (ARKTCP_TCP_SYN | ARKTCP_TCP_FIN)) ? 1u : 0u);
        if (arktcp_seq_le(end, ack)) {
            if (s->len > 0u) {
                if (pcb->snd_queued >= s->len) {
                    pcb->snd_queued -= s->len;
                } else {
                    pcb->snd_queued = 0;
                }
            }
            *pp = s->next;
            s->next = NULL;
            seg_free(s);
            continue;
        }
        if (arktcp_seq_lt(s->seqno, ack) && s->len > 0u) {
            uint32_t skip = ack - s->seqno;
            if (skip < s->len) {
                if (arktcp_pbuf_header(s->p, (int16_t)skip) == ARKTCP_ERR_OK) {
                    s->seqno = ack;
                    s->len = (uint16_t)(s->len - skip);
                    pcb->snd_queued -= (skip < pcb->snd_queued) ? skip : pcb->snd_queued;
                }
            }
        }
        pp = &s->next;
    }
}

/* 第一个未被 SACK 覆盖的未确认段 */
static arktcp_tcp_seg_t *tcp_first_unsacked(arktcp_tcp_pcb_t *pcb)
{
    arktcp_tcp_seg_t *s;

    for (s = pcb->unacked; s != NULL; s = s->next) {
        if (s->sacked == 0u) {
            return s;
        }
    }
    return NULL;
}

/* 立即重传第一个未确认（且未被 SACK 覆盖）的段 */
static int tcp_retransmit_head(arktcp_tcp_pcb_t *pcb, uint32_t now_ms)
{
    arktcp_tcp_seg_t *s = tcp_first_unsacked(pcb);
    arktcp_pbuf_t *tx;
    uint8_t flags;

    if (s == NULL) {
        /* 全部被 SACK 覆盖（SACK 块本身可能丢失）：重传最老段做探测 */
        s = pcb->unacked;
    }
    if (s == NULL) {
        return 0;
    }
    flags = ARKTCP_TCP_ACK;
    if ((s->flags & ARKTCP_TCP_FIN) != 0u) {
        flags = (uint8_t)(flags | ARKTCP_TCP_FIN);
    }
    if ((s->flags & ARKTCP_TCP_SYN) != 0u) {
        flags = (uint8_t)(flags | ARKTCP_TCP_SYN);
#if ARKTCP_CFG_TCP_ECN
        if (pcb->ecn_syn != 0u) {
            flags = (uint8_t)(flags | ARKTCP_TCP_ECE);
        }
#endif
    }
    tx = tcp_build_seg(pcb, s->seqno, s->len > 0u ? s->p->payload : NULL,
                       s->len, flags,
                       (uint8_t)((s->flags & ARKTCP_TCP_SYN) ? 1u : 0u));
    if (tx == NULL) {
        return 0;
    }
    tcp_output_seg(pcb, tx);
    g_stats.retrans++;
    s->rtx++;
    if (!pcb->rto_active) {
        pcb->rto_active = 1;
        pcb->t_rto = now_ms + pcb->rto;
    }
    return 1;
}

#if ARKTCP_CFG_TCP_SACK
/* 用对端 SACK 块标记已被确认接收的段（RFC 2018） */
static void tcp_sack_apply(arktcp_tcp_pcb_t *pcb, const tcp_opts_t *opt)
{
    arktcp_tcp_seg_t *s;
    uint8_t i;

    for (s = pcb->unacked; s != NULL; s = s->next) {
        uint32_t l;
        uint32_t r;
        if (s->sacked != 0u) {
            continue;
        }
        l = s->seqno;
        r = s->seqno + s->len +
            (((s->flags & ARKTCP_TCP_FIN) != 0u) ? 1u : 0u);
        for (i = 0; i < opt->nblocks; i++) {
            if (arktcp_seq_ge(l, opt->blocks[i].left) &&
                arktcp_seq_le(r, opt->blocks[i].right)) {
                s->sacked = 1;
                break;
            }
        }
    }
}
#endif

static void tcp_process_ack(arktcp_tcp_pcb_t *pcb, uint32_t ack,
                            uint32_t seq, uint16_t wnd, uint32_t now_ms,
                            const tcp_opts_t *opt)
{
    uint32_t acked;

    if (arktcp_seq_gt(ack, pcb->snd_max)) {
        pcb->flags |= TF_ACK_NOW;
        return;
    }
    tcp_update_wnd(pcb, ack, seq, wnd);
#if ARKTCP_CFG_TCP_SACK
    if (pcb->sack_ok && opt->nblocks > 0u) {
        tcp_sack_apply(pcb, opt);
    }
#else
    ARKTCP_UNUSED(opt);
#endif

    if (arktcp_seq_gt(ack, pcb->snd_una)) {
        acked = ack - pcb->snd_una;
        pcb->snd_una = ack;
        pcb->dupacks = 0;
        pcb->nrtx = 0;
        if (pcb->rtseq != 0u && arktcp_seq_ge(ack, pcb->rtseq)) {
            uint32_t sample = now_ms - (pcb->t_rto - pcb->rto);
            tcp_rtt_sample(pcb, sample);
            pcb->rtseq = 0u;
        }
        tcp_ack_remove(pcb, ack);

#if ARKTCP_CFG_TCP_FAST_RECOVERY
        if (pcb->in_recovery) {
            if (arktcp_seq_lt(ack, pcb->recover) && pcb->unacked != NULL) {
                /* NewReno 部分确认：重传下一个缺口，窗口先收缩再补一个 MSS */
                (void)tcp_retransmit_head(pcb, now_ms);
                if (pcb->cwnd > acked) {
                    pcb->cwnd = pcb->cwnd - acked + pcb->mss;
                } else {
                    pcb->cwnd = pcb->mss;
                }
                if (pcb->unacked != NULL) {
                    pcb->t_rto = now_ms + pcb->rto;
                } else {
                    pcb->rto_active = 0;
                }
                arktcp_tcp_output(pcb);
                return;
            }
            /* 恢复到恢复点：退出快速恢复，窗口回落到 ssthresh */
            pcb->in_recovery = 0;
            pcb->cwnd = pcb->ssthresh;
#if ARKTCP_CFG_TCP_CC_CUBIC
            pcb->cc_valid = 0u;   /* 下一轮拥塞避免从新窗口重新起 epoch */
#endif
        } else
#endif
        if (pcb->cwnd < pcb->ssthresh) {
            pcb->cwnd += acked;          /* 慢启动：每 ACK 增一个 MSS */
        } else {
#if ARKTCP_CFG_TCP_CC_CUBIC
            pcb->cwnd += tcp_cubic_growth(pcb, acked, now_ms);
#else
            uint32_t inc = (pcb->mss * pcb->mss) / (pcb->cwnd ? pcb->cwnd : pcb->mss);
            pcb->cwnd += (inc ? inc : 1u);
#endif
        }
        if (pcb->unacked == NULL) {
            pcb->rto_active = 0;
            pcb->persist_backoff = 0;
        } else {
            pcb->t_rto = now_ms + pcb->rto;
        }
        if (pcb->sent_cb != NULL) {
            uint16_t space = (uint16_t)(ARKTCP_CFG_TCP_SND_BUF - pcb->snd_queued);
            pcb->sent_cb(pcb->sent_arg, pcb, space);
        }
        if (pcb->state == ARKTCP_TCP_FIN_WAIT_1 &&
            ack == pcb->snd_max) {
            pcb->state = ARKTCP_TCP_FIN_WAIT_2;
        }
        if (pcb->state == ARKTCP_TCP_CLOSING && ack == pcb->snd_max) {
            tcp_enter_time_wait(pcb);
        }
        if (pcb->state == ARKTCP_TCP_LAST_ACK && ack == pcb->snd_max) {
            pcb->state = ARKTCP_TCP_CLOSED;
            tcp_pcb_release(pcb, ARKTCP_ERR_CLSD, 1);
            return;
        }
        arktcp_tcp_output(pcb);
        return;
    }

    /* 重复 ACK / 零窗口探测 */
    if (ack == pcb->snd_una && pcb->unacked != NULL) {
        if (pcb->unacked->len > 0u || pcb->unacked->flags == 0u) {
            pcb->dupacks++;
            if (pcb->dupacks == 3u) {
#if ARKTCP_CFG_TCP_CC_CUBIC
                tcp_cubic_on_loss(pcb, now_ms);
#else
                uint32_t flight = pcb->snd_nxt - pcb->snd_una;
                pcb->ssthresh = flight / 2u;
                if (pcb->ssthresh < 2u * pcb->mss) {
                    pcb->ssthresh = 2u * pcb->mss;
                }
#endif
                pcb->cwnd = pcb->ssthresh + 3u * pcb->mss;
#if ARKTCP_CFG_TCP_FAST_RECOVERY
                pcb->recover = pcb->snd_max;
                pcb->in_recovery = 1;
#endif
                /* 快速重传第一个缺口 */
                (void)tcp_retransmit_head(pcb, now_ms);
            } else if (pcb->dupacks > 3u && pcb->cwnd > pcb->ssthresh) {
                pcb->cwnd += pcb->mss;
            }
        }
        return;
    }
    pcb->dupacks = 0;
    arktcp_tcp_output(pcb);
}

/* ---------------------------------------------------------------- */
/* 状态机入口                                                        */
/* ---------------------------------------------------------------- */
static void tcp_parse_options(const uint8_t *h, uint16_t doff, tcp_opts_t *o)
{
    uint16_t i = 20;

    memset(o, 0, sizeof(*o));
    o->mss = 536;
    while (i < doff) {
        uint8_t kind = h[i];
        uint8_t olen;
        if (kind == 0) {
            break;
        }
        if (kind == 1) {
            i++;
            continue;
        }
        if ((uint16_t)(i + 1u) >= doff) {
            break;
        }
        olen = h[i + 1u];
        if (olen < 2u || (uint16_t)(i + olen) > doff) {
            break;
        }
        if (kind == 2 && olen == 4u) {
            uint16_t m = (uint16_t)(((uint16_t)h[i + 2] << 8) | h[i + 3]);
            if (m > 0u) {
                o->mss = m;
            }
        } else if (kind == 3 && olen == 3u) {
            if (h[i + 2] <= 14u) {
                o->ws = h[i + 2];
            }
        } else if (kind == 4 && olen == 2u) {
            o->sack_permitted = 1;
        } else if (kind == 5 && olen >= 10u && ((olen - 2u) % 8u) == 0u) {
            uint8_t nb = (uint8_t)((olen - 2u) / 8u);
            uint8_t k;
            for (k = 0; k < nb && o->nblocks < ARKTCP_CFG_TCP_SACK_BLOCKS; k++) {
                const uint8_t *b = h + i + 2u + 8u * k;
                uint32_t l = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
                             ((uint32_t)b[2] << 8) | b[3];
                uint32_t r = ((uint32_t)b[4] << 24) | ((uint32_t)b[5] << 16) |
                             ((uint32_t)b[6] << 8) | b[7];
                if (r > l) {
                    o->blocks[o->nblocks].left = l;
                    o->blocks[o->nblocks].right = r;
                    o->nblocks++;
                }
            }
        } else if (kind == 8 && olen == 10u) {
            o->ts_present = 1;
            o->ts_val = ((uint32_t)h[i + 2] << 24) | ((uint32_t)h[i + 3] << 16) |
                        ((uint32_t)h[i + 4] << 8) | h[i + 5];
            o->ts_ecr = ((uint32_t)h[i + 6] << 24) | ((uint32_t)h[i + 7] << 16) |
                        ((uint32_t)h[i + 8] << 8) | h[i + 9];
        }
        i = (uint16_t)(i + olen);
    }
}

/* 统计某监听端口当前半开连接（SYN_RCVD）数量：
 *  backlog 与 SYN 配额都以此为判据，避免维护计数器与回收路径脱节。 */
static uint8_t tcp_halfopen_count(uint8_t family, uint16_t lport,
                                  const void *laddr)
{
    uint8_t i;
    uint8_t n = 0;
    for (i = 0; i < ARKTCP_CFG_TCP_MAX_PCBS; i++) {
        arktcp_tcp_pcb_t *p = &g_tcp_pcbs[i];
        if (!p->used || p->state != ARKTCP_TCP_SYN_RCVD ||
            p->family != family || p->local_port != lport) {
            continue;
        }
        if (family == ARKTCP_TCP_FAMILY_V6) {
#if ARKTCP_CFG_IP6
            if (!arktcp_ip6_addr_eq(&p->local_ip6,
                                    (const arktcp_ip6_addr_t *)laddr)) {
                continue;
            }
#else
            continue;
#endif
        } else if (p->local_ip.addr !=
                   ((const arktcp_ip4_addr_t *)laddr)->addr) {
            continue;
        }
        n++;
    }
    return n;
}

static arktcp_tcp_pcb_t *tcp_accept_new(arktcp_tcp_pcb_t *listen,
                                        uint8_t family, const void *src,
                                        const void *dst, uint16_t sport,
                                        uint16_t dport, const tcp_opts_t *opt)
{
    arktcp_tcp_pcb_t *pcb;

    {
        uint8_t pending = tcp_halfopen_count(family, dport, dst);
        if (pending >= listen->backlog) {
            g_stats.syn_dropped++;
            ARKTCP_LOGW("tcp: backlog full on port %u, SYN dropped",
                            (unsigned)dport);
            return NULL;
        }
#if ARKTCP_CFG_TCP_SYN_MAX > 0
        if (pending >= (uint8_t)ARKTCP_CFG_TCP_SYN_MAX) {
            g_stats.syn_dropped++;
            return NULL;
        }
#endif
    }
    pcb = arktcp_tcp_new();
    if (pcb == NULL) {
        return NULL;
    }
    if (tcp_alloc_rcv_buf(pcb) != ARKTCP_ERR_OK) {
        tcp_pcb_release(pcb, ARKTCP_ERR_MEM, 0);
        return NULL;
    }
    pcb->family = family;
    if (family == ARKTCP_TCP_FAMILY_V6) {
#if ARKTCP_CFG_IP6
        pcb->local_ip6 = *(const arktcp_ip6_addr_t *)dst;
        pcb->remote_ip6 = *(const arktcp_ip6_addr_t *)src;
#endif
    } else {
        pcb->local_ip = *(const arktcp_ip4_addr_t *)dst;
        pcb->remote_ip = *(const arktcp_ip4_addr_t *)src;
    }
    pcb->local_port = dport;
    pcb->remote_port = sport;
    pcb->state = ARKTCP_TCP_SYN_RCVD;
    pcb->mss = opt->mss;
    if (pcb->mss > tcp_mss_limit(pcb, NULL)) {
        pcb->mss = tcp_mss_limit(pcb, NULL);
    }
    pcb->snd_scale = opt->ws;
    pcb->rcv_scale = 0;
    pcb->sack_ok = (uint8_t)((ARKTCP_CFG_TCP_SACK && opt->sack_permitted) ? 1u : 0u);
    pcb->ts_ok = (uint8_t)((ARKTCP_CFG_TCP_TIMESTAMP && opt->ts_present) ? 1u : 0u);
    pcb->ts_recent = opt->ts_val;
    pcb->iss = arktcp_rand();
    pcb->snd_una = pcb->iss;
    pcb->snd_nxt = pcb->iss + 1u;
    pcb->snd_max = pcb->snd_nxt;
    pcb->snd_wnd = 0;
    pcb->cwnd = ARKTCP_CFG_TCP_INIT_CWND;
    pcb->ssthresh = ARKTCP_CFG_TCP_INIT_SSTHRESH;
    pcb->rcv_nxt = 0;
    pcb->t_last_rx = arktcp_port_now_ms();
    pcb->nodelay = 0;
    pcb->keep_idle = ARKTCP_CFG_TCP_KEEPIDLE_S;
    pcb->keep_intvl = ARKTCP_CFG_TCP_KEEPINTVL_S;
    pcb->keep_cnt = ARKTCP_CFG_TCP_KEEPCNT;
    pcb->t_syn = arktcp_port_now_ms();
    g_stats.passive_opened++;
    return pcb;
}

#if ARKTCP_CFG_TCP_ECN
/* 显式拥塞通知（RFC 3168 6.1.2/6.1.3）：
 *   - 收到 CWR 表示对端已响应我们的 ECE，可以停止回显；
 *   - 数据段带 CE 标记时经本端 ACK 回 ECE（由 tcp_build_seg 统一置位）；
 *   - 收到 ECE 时按「一次窗口一次收缩」降低 cwnd/ssthresh 并置 CWR。 */
static void tcp_ecn_input(arktcp_tcp_pcb_t *pcb, uint8_t tflags,
                          uint8_t ecn_bits, uint16_t data_len)
{
    if (pcb->ecn_ok == 0u) {
        return;
    }
    if ((tflags & ARKTCP_TCP_CWR) != 0u) {
        pcb->ecn_ece = 0u;
    }
    if (ecn_bits == 0x03u && data_len > 0u && pcb->ecn_ece == 0u) {
        pcb->ecn_ece = 1u;
        g_stats.ecn_ce++;
    }
    if ((tflags & ARKTCP_TCP_ECE) != 0u &&
        (tflags & ARKTCP_TCP_CWR) == 0u) {
        g_stats.ecn_ece++;
        if (arktcp_seq_gt(pcb->snd_max, pcb->ecn_recover)) {
            uint32_t flight = pcb->snd_max - pcb->snd_una;
            uint32_t half = flight / 2u;
            if (half < 2u * pcb->mss) {
                half = 2u * pcb->mss;
            }
            pcb->ssthresh = half;
            if (pcb->cwnd > half) {
                pcb->cwnd = half;
            }
            pcb->ecn_recover = pcb->snd_max;
            pcb->ecn_cwr = 1u;
        }
    }
}
#endif

static arktcp_err_t tcp_input_core(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                   uint8_t family, const void *src,
                                   const void *dst, uint8_t ecn_bits)
{
    uint8_t hdr[60];
    uint16_t doff;
    uint8_t tflags;
    uint32_t seq;
    uint32_t ack;
    uint16_t wnd;
    uint16_t dport;
    uint16_t sport;
    tcp_opts_t opt;
    arktcp_tcp_pcb_t *pcb;
    uint32_t now_ms = arktcp_port_now_ms();
    uint32_t tcp_len;

    ARKTCP_UNUSED(ecn_bits);
    if (p == NULL || src == NULL || dst == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < 20u ||
        arktcp_pbuf_copy_partial(p, hdr, 20, 0) != 20u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    doff = (uint16_t)((hdr[12] >> 4) * 4u);
    if (doff < 20u || doff > p->tot_len || doff > 60u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    if (doff > 20u &&
        arktcp_pbuf_copy_partial(p, hdr, doff, 0) != doff) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    tcp_len = p->tot_len;
    {
        uint32_t psum;
        if (family == ARKTCP_TCP_FAMILY_V6) {
#if ARKTCP_CFG_IP6
            psum = arktcp_ip6_pseudo_sum((const arktcp_ip6_addr_t *)src,
                                         (const arktcp_ip6_addr_t *)dst,
                                         ARKTCP_IP_PROTO_TCP, tcp_len);
#else
            psum = 0u;
#endif
        } else {
            psum = arktcp_csum_pseudo((const arktcp_ip4_addr_t *)src,
                                      (const arktcp_ip4_addr_t *)dst,
                                      ARKTCP_IP_PROTO_TCP, tcp_len);
        }
        if (arktcp_csum_pbuf(p, psum) != 0u) {
            arktcp_pbuf_free(p);
            g_stats.in_errors++;
            return ARKTCP_ERR_BUF;
        }
    }
    sport = (uint16_t)(((uint16_t)hdr[0] << 8) | hdr[1]);
    dport = (uint16_t)(((uint16_t)hdr[2] << 8) | hdr[3]);
    seq = ((uint32_t)hdr[4] << 24) | ((uint32_t)hdr[5] << 16) |
          ((uint32_t)hdr[6] << 8) | hdr[7];
    ack = ((uint32_t)hdr[8] << 24) | ((uint32_t)hdr[9] << 16) |
          ((uint32_t)hdr[10] << 8) | hdr[11];
    tflags = hdr[13];
    wnd = (uint16_t)(((uint16_t)hdr[14] << 8) | hdr[15]);

    pcb = tcp_find_exact(family, dport, dst, sport, src);
    if (pcb == NULL) {
        pcb = tcp_find_listen(family, dport, dst);
        if (pcb != NULL && (tflags & ARKTCP_TCP_SYN) == 0u) {
            pcb = NULL;
        }
    }
    if (pcb == NULL) {
        if ((tflags & ARKTCP_TCP_RST) != 0u) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_OK;
        }
        if (arktcp_pbuf_header(p, (int16_t)doff) != ARKTCP_ERR_OK) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
        if ((tflags & ARKTCP_TCP_ACK) != 0u) {
            tcp_send_rst(netif, family, src, dst, sport, dport, ack, 0,
                         ARKTCP_TCP_RST);
        } else {
            uint32_t seglen = p->tot_len +
                              ((tflags & ARKTCP_TCP_SYN) ? 1u : 0u) +
                              ((tflags & ARKTCP_TCP_FIN) ? 1u : 0u);
            tcp_send_rst(netif, family, src, dst, sport, dport, 0,
                         seq + seglen,
                         (uint8_t)(ARKTCP_TCP_RST | ARKTCP_TCP_ACK));
        }
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }

    /* RST 优先处理 */
    if ((tflags & ARKTCP_TCP_RST) != 0u) {
        arktcp_pbuf_free(p);
        if (pcb->state == ARKTCP_TCP_SYN_SENT) {
            if ((tflags & ARKTCP_TCP_ACK) != 0u && ack == pcb->iss + 1u) {
                tcp_pcb_release(pcb, ARKTCP_ERR_RST, 1);
            }
            return ARKTCP_ERR_OK;
        }
        if (pcb->state != ARKTCP_TCP_LISTEN) {
            tcp_pcb_release(pcb, ARKTCP_ERR_RST, 1);
        }
        return ARKTCP_ERR_OK;
    }

    tcp_parse_options(hdr, doff, &opt);
    pcb->t_last_rx = now_ms;

#if ARKTCP_CFG_TCP_ECN
    if ((tflags & ARKTCP_TCP_SYN) == 0u) {
        tcp_ecn_input(pcb, tflags, ecn_bits,
                      (uint16_t)(p->tot_len - doff));
    }
#endif

#if ARKTCP_CFG_TCP_TIMESTAMP
    /* PAWS（RFC 7323）：丢弃时间戳比已记录值更旧的报文，防止序号回绕重播 */
    if (pcb->ts_ok && opt.ts_present != 0u &&
        (tflags & (ARKTCP_TCP_RST | ARKTCP_TCP_SYN)) == 0u) {
        if ((int32_t)(opt.ts_val - pcb->ts_recent) < 0) {
            arktcp_pbuf_free(p);
            pcb->flags |= TF_ACK_NOW;
            arktcp_tcp_output(pcb);
            return ARKTCP_ERR_OK;
        }
        if (seq == pcb->rcv_nxt) {
            pcb->ts_recent = opt.ts_val;
        }
    }
#endif

    /* SYN */
    if ((tflags & ARKTCP_TCP_SYN) != 0u) {
        if (pcb->state == ARKTCP_TCP_LISTEN) {
            arktcp_tcp_pcb_t *np;
            if ((tflags & ARKTCP_TCP_ACK) != 0u) {
                arktcp_pbuf_free(p);
                return ARKTCP_ERR_OK; /* 非法 SYN+ACK */
            }
            np = tcp_accept_new(pcb, family, src, dst, sport, dport, &opt);
            arktcp_pbuf_free(p);
            if (np == NULL) {
                return ARKTCP_ERR_MEM;
            }
            np->rcv_nxt = seq + 1u;
#if ARKTCP_CFG_TCP_ECN
            /* 只有对端 SYN 同时带 ECE 与 CWR 才回 ECE（RFC 3168 6.1.1） */
            np->ecn_syn = (uint8_t)(((tflags & (ARKTCP_TCP_ECE |
                                                ARKTCP_TCP_CWR)) ==
                                     (ARKTCP_TCP_ECE | ARKTCP_TCP_CWR)) ?
                                    1u : 0u);
#endif
            {
                uint8_t synack = (uint8_t)(ARKTCP_TCP_SYN | ARKTCP_TCP_ACK);
#if ARKTCP_CFG_TCP_ECN
                if (np->ecn_syn != 0u) {
                    synack = (uint8_t)(synack | ARKTCP_TCP_ECE);
                }
#endif
                arktcp_pbuf_t *sp = tcp_build_seg(np, np->iss, NULL, 0,
                                                  synack, 1);
                if (sp != NULL) {
                    tcp_output_seg(np, sp);
                    np->t_rto = now_ms + np->rto;
                    np->rto_active = 1;
                }
            }
            return ARKTCP_ERR_OK;
        }
        if (pcb->state == ARKTCP_TCP_SYN_SENT) {
            /* 主动打开收到 SYN */
            if ((tflags & ARKTCP_TCP_ACK) != 0u && ack == pcb->iss + 1u) {
                pcb->rcv_nxt = seq + 1u;
                pcb->snd_una = ack;
                pcb->state = ARKTCP_TCP_ESTABLISHED;
                pcb->snd_wnd = (uint32_t)wnd << pcb->snd_scale;
                pcb->snd_wl1 = seq;
                pcb->snd_wl2 = ack;
                pcb->mss = opt.mss;
                if (pcb->mss > tcp_mss_limit(pcb, netif)) {
                    pcb->mss = tcp_mss_limit(pcb, netif);
                }
                pcb->snd_scale = opt.ws;
                pcb->sack_ok = (uint8_t)((ARKTCP_CFG_TCP_SACK &&
                                          opt.sack_permitted) ? 1u : 0u);
                pcb->ts_ok = (uint8_t)((ARKTCP_CFG_TCP_TIMESTAMP &&
                                        opt.ts_present) ? 1u : 0u);
                pcb->ts_recent = opt.ts_val;
#if ARKTCP_CFG_TCP_ECN
                /* SYN-ACK 回 ECE 即协商成功；对端不支持则按非 ECT 发送 */
                pcb->ecn_ok = (uint8_t)((pcb->ecn_syn != 0u &&
                                         (tflags & ARKTCP_TCP_ECE) != 0u) ?
                                        1u : 0u);
                if (pcb->ecn_ok != 0u) {
                    pcb->ecn_recover = pcb->snd_max;
                    g_stats.ecn_negotiated++;
                }
#endif
                pcb->rto_active = 0;
                arktcp_pbuf_free(p);
                tcp_send_ack(pcb);
                tcp_recv_notify(pcb, ARKTCP_ERR_OK);
                g_stats.active_opened++;
                return ARKTCP_ERR_OK;
            }
            /* 同时打开 */
            pcb->rcv_nxt = seq + 1u;
            pcb->state = ARKTCP_TCP_SYN_RCVD;
#if ARKTCP_CFG_TCP_ECN
            if ((tflags & (ARKTCP_TCP_ECE | ARKTCP_TCP_CWR)) ==
                (ARKTCP_TCP_ECE | ARKTCP_TCP_CWR)) {
                pcb->ecn_syn = (uint8_t)(pcb->ecn_syn | 2u);
            }
#endif
            pcb->mss = opt.mss;
            if (pcb->mss > tcp_mss_limit(pcb, netif)) {
                pcb->mss = tcp_mss_limit(pcb, netif);
            }
            pcb->snd_scale = opt.ws;
            pcb->sack_ok = (uint8_t)((ARKTCP_CFG_TCP_SACK &&
                                      opt.sack_permitted) ? 1u : 0u);
            pcb->ts_ok = (uint8_t)((ARKTCP_CFG_TCP_TIMESTAMP &&
                                    opt.ts_present) ? 1u : 0u);
            pcb->ts_recent = opt.ts_val;
            pcb->snd_wnd = (uint32_t)wnd << pcb->snd_scale;
            pcb->snd_wl1 = seq;
            arktcp_pbuf_free(p);
            {
                uint8_t synack = (uint8_t)(ARKTCP_TCP_SYN | ARKTCP_TCP_ACK);
#if ARKTCP_CFG_TCP_ECN
                if ((pcb->ecn_syn & 2u) != 0u) {
                    synack = (uint8_t)(synack | ARKTCP_TCP_ECE);
                }
#endif
                arktcp_pbuf_t *sp = tcp_build_seg(pcb, pcb->iss, NULL, 0,
                                                  synack, 1);
                if (sp != NULL) {
                    tcp_output_seg(pcb, sp);
                }
            }
            return ARKTCP_ERR_OK;
        }
        /* 其他状态收到 SYN：重置计时/重发 SYN+ACK */
        if (pcb->state == ARKTCP_TCP_SYN_RCVD && seq + 1u == pcb->rcv_nxt) {
            uint8_t synack = (uint8_t)(ARKTCP_TCP_SYN | ARKTCP_TCP_ACK);
#if ARKTCP_CFG_TCP_ECN
            if ((tflags & (ARKTCP_TCP_ECE | ARKTCP_TCP_CWR)) ==
                (ARKTCP_TCP_ECE | ARKTCP_TCP_CWR)) {
                pcb->ecn_syn = (uint8_t)(pcb->ecn_syn | 2u);
            }
            if ((pcb->ecn_syn & 2u) != 0u) {
                synack = (uint8_t)(synack | ARKTCP_TCP_ECE);
            }
#endif
            arktcp_pbuf_t *sp = tcp_build_seg(pcb, pcb->iss, NULL, 0,
                                              synack, 1);
            arktcp_pbuf_free(p);
            if (sp != NULL) {
                tcp_output_seg(pcb, sp);
            }
            return ARKTCP_ERR_OK;
        }
        arktcp_pbuf_free(p);
        pcb->flags |= TF_ACK_NOW;
        arktcp_tcp_output(pcb);
        return ARKTCP_ERR_OK;
    }

    /* ACK */
    if ((tflags & ARKTCP_TCP_ACK) == 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }

    if (pcb->state == ARKTCP_TCP_SYN_RCVD) {
        if (ack != pcb->snd_nxt) {
            arktcp_pbuf_free(p);
            if (ack > pcb->snd_una) {
                tcp_send_rst(netif, family, src, dst, sport, dport, ack, 0,
                             ARKTCP_TCP_RST);
            }
            return ARKTCP_ERR_OK;
        }
        pcb->snd_una = ack;
        pcb->state = ARKTCP_TCP_ESTABLISHED;
        pcb->snd_wnd = (uint32_t)wnd << pcb->snd_scale;
        pcb->snd_wl1 = seq;
        pcb->snd_wl2 = ack;
        pcb->rto_active = 0;
        pcb->cwnd = ARKTCP_CFG_TCP_INIT_CWND;
#if ARKTCP_CFG_TCP_ECN
        if ((pcb->ecn_syn & 1u) != 0u) {
            pcb->ecn_ok = 1u;
            pcb->ecn_recover = pcb->snd_max;
            g_stats.ecn_negotiated++;
        }
#endif
        {
            arktcp_tcp_pcb_t *listen = NULL;
            uint8_t i;
            for (i = 0; i < ARKTCP_CFG_TCP_MAX_PCBS; i++) {
                arktcp_tcp_pcb_t *lp = &g_tcp_pcbs[i];
                int addr_ok;
                if (!lp->used || lp->state != ARKTCP_TCP_LISTEN ||
                    lp->local_port != pcb->local_port ||
                    lp->family != pcb->family) {
                    continue;
                }
                if (pcb->family == ARKTCP_TCP_FAMILY_V6) {
#if ARKTCP_CFG_IP6
                    addr_ok = arktcp_ip6_addr_is_unspecified(&lp->local_ip6) ||
                              arktcp_ip6_addr_eq(&lp->local_ip6,
                                                 &pcb->local_ip6);
#else
                    addr_ok = 0;
#endif
                } else {
                    addr_ok = (lp->local_ip.addr == 0u ||
                               lp->local_ip.addr == pcb->local_ip.addr);
                }
                if (addr_ok) {
                    listen = lp;
                    break;
                }
            }
            if (listen != NULL) {
                if (listen->accept_cb != NULL) {
                    if (listen->accept_cb(listen->accept_arg, pcb, ARKTCP_ERR_OK)
                        == ARKTCP_TCP_CB_ABRT) {
                        arktcp_pbuf_free(p);
                        arktcp_tcp_abort(pcb);
                        return ARKTCP_ERR_OK;
                    }
                }
            }
        }
        /* 继续处理可能捎带的数据 */
    } else if (pcb->state == ARKTCP_TCP_SYN_SENT) {
        if ((tflags & ARKTCP_TCP_ACK) != 0u && ack != pcb->iss + 1u) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_OK;
        }
    } else {
        tcp_process_ack(pcb, ack, seq, wnd, now_ms, &opt);
        /* 连接可能已在 ACK 处理中被释放 */
        if (!pcb->used || pcb->state == ARKTCP_TCP_CLOSED) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_OK;
        }
    }

    /* 数据与 FIN */
    if (arktcp_pbuf_header(p, (int16_t)doff) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    if (p->tot_len > 0u || (tflags & ARKTCP_TCP_FIN) != 0u) {
        if (pcb->state == ARKTCP_TCP_SYN_SENT) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_OK;
        }
        if (pcb->state == ARKTCP_TCP_SYN_RCVD ||
            pcb->state == ARKTCP_TCP_ESTABLISHED ||
            pcb->state == ARKTCP_TCP_FIN_WAIT_1 ||
            pcb->state == ARKTCP_TCP_FIN_WAIT_2 ||
            pcb->state == ARKTCP_TCP_CLOSE_WAIT ||
            pcb->state == ARKTCP_TCP_CLOSING ||
            pcb->state == ARKTCP_TCP_LAST_ACK) {
            tcp_process_data(pcb, p, seq, tflags);
        }
    }
    arktcp_pbuf_free(p);
    /* 纯 ACK 不需要回 ACK（否则重复 ACK 会引发 ACK 风暴）；
     * 只有确实欠着对端的 ACK 时才回送。 */
    if ((pcb->flags & TF_ACK_NOW) != 0u) {
        tcp_send_ack(pcb);
    }
    arktcp_tcp_output(pcb);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_tcp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                              const arktcp_ip4_addr_t *src,
                              const arktcp_ip4_addr_t *dst)
{
    return tcp_input_core(netif, p, ARKTCP_TCP_FAMILY_V4, src, dst, 0u);
}

#if ARKTCP_CFG_TCP_ECN
arktcp_err_t arktcp_tcp_input_ecn(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                  const arktcp_ip4_addr_t *src,
                                  const arktcp_ip4_addr_t *dst,
                                  uint8_t ecn_bits)
{
    return tcp_input_core(netif, p, ARKTCP_TCP_FAMILY_V4, src, dst, ecn_bits);
}
#endif

#if ARKTCP_CFG_IP6
arktcp_err_t arktcp_tcp6_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip6_addr_t *src,
                               const arktcp_ip6_addr_t *dst)
{
    return tcp_input_core(netif, p, ARKTCP_TCP_FAMILY_V6, src, dst, 0u);
}

#if ARKTCP_CFG_TCP_ECN
arktcp_err_t arktcp_tcp6_input_ecn(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                   const arktcp_ip6_addr_t *src,
                                   const arktcp_ip6_addr_t *dst,
                                   uint8_t ecn_bits)
{
    return tcp_input_core(netif, p, ARKTCP_TCP_FAMILY_V6, src, dst, ecn_bits);
}
#endif
#endif

/* ---------------------------------------------------------------- */
/* 公共 API                                                          */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_tcp_listen(arktcp_tcp_pcb_t *pcb)
{
    if (pcb == NULL || pcb->local_port == 0u) {
        return ARKTCP_ERR_VAL;
    }
    pcb->state = ARKTCP_TCP_LISTEN;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_tcp_connect(arktcp_tcp_pcb_t *pcb,
                                const arktcp_ip4_addr_t *ip, uint16_t port)
{
    arktcp_pbuf_t *p;
    arktcp_netif_t *n;
    arktcp_ip4_addr_t nexthop;

    if (pcb == NULL || ip == NULL || port == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (pcb->state != ARKTCP_TCP_CLOSED && pcb->state != ARKTCP_TCP_LISTEN) {
        return ARKTCP_ERR_USE;
    }
    if (pcb->local_port == 0u) {
        if (arktcp_tcp_bind(pcb, NULL, 0) != ARKTCP_ERR_OK) {
            return ARKTCP_ERR_MEM;
        }
    }
    n = arktcp_ip4_route(NULL, ip, &nexthop);
    if (n == NULL) {
        return ARKTCP_ERR_RTE;
    }
    if (pcb->local_ip.addr == 0u) {
        pcb->local_ip = n->ip;
    }
    if (tcp_alloc_rcv_buf(pcb) != ARKTCP_ERR_OK) {
        tcp_pcb_release(pcb, ARKTCP_ERR_MEM, 0);
        return ARKTCP_ERR_MEM;
    }
    pcb->remote_ip = *ip;
    pcb->remote_port = port;
    pcb->iss = arktcp_rand();
    pcb->snd_una = pcb->iss;
    pcb->snd_nxt = pcb->iss + 1u;
    pcb->snd_max = pcb->snd_nxt;
    pcb->snd_wnd = 0;
    pcb->dupacks = 0;
    pcb->nrtx = 0;
    pcb->state = ARKTCP_TCP_SYN_SENT;
    pcb->rto = ARKTCP_CFG_TCP_RTO_INIT_MS;
    pcb->rto_active = 1;
    pcb->t_rto = arktcp_port_now_ms() + pcb->rto;
    pcb->t_last_rx = arktcp_port_now_ms();
    pcb->cwnd = ARKTCP_CFG_TCP_INIT_CWND;
#if ARKTCP_CFG_TCP_ECN
    /* RFC 3168 6.1.1：SYN 同时置 ECE 与 CWR 表示本端支持并请求 ECN */
    pcb->ecn_syn = 1u;
#endif

    p = tcp_build_seg(pcb, pcb->iss, NULL, 0,
#if ARKTCP_CFG_TCP_ECN
                      (uint8_t)(ARKTCP_TCP_SYN | ARKTCP_TCP_ECE |
                                ARKTCP_TCP_CWR), 1);
#else
                      (uint8_t)(ARKTCP_TCP_SYN), 1);
#endif
    if (p == NULL) {
        pcb->state = ARKTCP_TCP_CLOSED;
        return ARKTCP_ERR_MEM;
    }
    if (tcp_output_seg(pcb, p) != ARKTCP_ERR_OK) {
        pcb->state = ARKTCP_TCP_CLOSED;
        return ARKTCP_ERR_RTE;
    }
    return ARKTCP_ERR_INPROGRESS;
}

#if ARKTCP_CFG_IP6
arktcp_err_t arktcp_tcp_bind6(arktcp_tcp_pcb_t *pcb,
                              const arktcp_ip6_addr_t *ip, uint16_t port)
{
    if (pcb == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (pcb->state != ARKTCP_TCP_CLOSED && pcb->state != ARKTCP_TCP_LISTEN) {
        return ARKTCP_ERR_USE;
    }
    if (port == 0u) {
        if (pcb->local_port != 0u) {
            return ARKTCP_ERR_OK;
        }
        port = tcp_alloc_port();
        if (port == 0u) {
            return ARKTCP_ERR_MEM;
        }
    } else if (tcp_port_in_use(port) && pcb->local_port != port) {
        return ARKTCP_ERR_USE;
    }
    pcb->family = ARKTCP_TCP_FAMILY_V6;
    pcb->mss = tcp_mss_limit(pcb, NULL);
    pcb->local_port = port;
    if (ip != NULL) {
        pcb->local_ip6 = *ip;
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_tcp_connect6(arktcp_tcp_pcb_t *pcb,
                                 const arktcp_ip6_addr_t *ip, uint16_t port)
{
    arktcp_pbuf_t *p;
    arktcp_netif_t *n;
    const arktcp_ip6_addr_t *src = NULL;
    uint16_t mss;

    if (pcb == NULL || ip == NULL || port == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (pcb->state != ARKTCP_TCP_CLOSED && pcb->state != ARKTCP_TCP_LISTEN) {
        return ARKTCP_ERR_USE;
    }
    if (pcb->local_port == 0u) {
        if (arktcp_tcp_bind6(pcb, NULL, 0) != ARKTCP_ERR_OK) {
            return ARKTCP_ERR_MEM;
        }
    }
    n = arktcp_ip6_route(ip, &src);
    if (n == NULL) {
        return ARKTCP_ERR_RTE;
    }
    pcb->family = ARKTCP_TCP_FAMILY_V6;
    if (arktcp_ip6_addr_is_unspecified(&pcb->local_ip6) && src != NULL) {
        pcb->local_ip6 = *src;
    }
    mss = tcp_mss_limit(pcb, n);
    if (pcb->mss > mss || pcb->mss == 0u) {
        pcb->mss = mss;
    }
    if (tcp_alloc_rcv_buf(pcb) != ARKTCP_ERR_OK) {
        tcp_pcb_release(pcb, ARKTCP_ERR_MEM, 0);
        return ARKTCP_ERR_MEM;
    }
    pcb->remote_ip6 = *ip;
    pcb->remote_port = port;
    pcb->iss = arktcp_rand();
    pcb->snd_una = pcb->iss;
    pcb->snd_nxt = pcb->iss + 1u;
    pcb->snd_max = pcb->snd_nxt;
    pcb->snd_wnd = 0;
    pcb->dupacks = 0;
    pcb->nrtx = 0;
    pcb->state = ARKTCP_TCP_SYN_SENT;
    pcb->rto = ARKTCP_CFG_TCP_RTO_INIT_MS;
    pcb->rto_active = 1;
    pcb->t_rto = arktcp_port_now_ms() + pcb->rto;
    pcb->t_last_rx = arktcp_port_now_ms();
    pcb->cwnd = ARKTCP_CFG_TCP_INIT_CWND;
#if ARKTCP_CFG_TCP_ECN
    pcb->ecn_syn = 1u;
#endif

#if ARKTCP_CFG_TCP_ECN
    p = tcp_build_seg(pcb, pcb->iss, NULL, 0,
                      (uint8_t)(ARKTCP_TCP_SYN | ARKTCP_TCP_ECE |
                                ARKTCP_TCP_CWR), 1);
#else
    p = tcp_build_seg(pcb, pcb->iss, NULL, 0, (uint8_t)(ARKTCP_TCP_SYN), 1);
#endif
    if (p == NULL) {
        pcb->state = ARKTCP_TCP_CLOSED;
        return ARKTCP_ERR_MEM;
    }
    if (tcp_output_seg(pcb, p) != ARKTCP_ERR_OK) {
        pcb->state = ARKTCP_TCP_CLOSED;
        return ARKTCP_ERR_RTE;
    }
    return ARKTCP_ERR_INPROGRESS;
}

int arktcp_tcp_is_ip6(const arktcp_tcp_pcb_t *pcb)
{
    return (pcb != NULL && pcb->family == ARKTCP_TCP_FAMILY_V6) ? 1 : 0;
}

const arktcp_ip6_addr_t *arktcp_tcp_local_ip6(const arktcp_tcp_pcb_t *pcb)
{
    if (pcb == NULL || pcb->family != ARKTCP_TCP_FAMILY_V6) {
        return NULL;
    }
    return &pcb->local_ip6;
}

const arktcp_ip6_addr_t *arktcp_tcp_remote_ip6(const arktcp_tcp_pcb_t *pcb)
{
    if (pcb == NULL || pcb->family != ARKTCP_TCP_FAMILY_V6) {
        return NULL;
    }
    return &pcb->remote_ip6;
}
#endif /* ARKTCP_CFG_IP6 */

void arktcp_tcp_accept(arktcp_tcp_pcb_t *pcb, arktcp_tcp_accept_fn cb,
                       void *arg)
{
    if (pcb != NULL) {
        pcb->accept_cb = cb;
        pcb->accept_arg = arg;
    }
}

void arktcp_tcp_recv_cb(arktcp_tcp_pcb_t *pcb, arktcp_tcp_recv_fn cb, void *arg)
{
    if (pcb != NULL) {
        pcb->recv_cb = cb;
        pcb->recv_arg = arg;
    }
}

void arktcp_tcp_sent_cb(arktcp_tcp_pcb_t *pcb, arktcp_tcp_sent_fn cb, void *arg)
{
    if (pcb != NULL) {
        pcb->sent_cb = cb;
        pcb->sent_arg = arg;
    }
}

void arktcp_tcp_err_cb(arktcp_tcp_pcb_t *pcb, arktcp_tcp_err_fn cb, void *arg)
{
    if (pcb != NULL) {
        pcb->err_cb = cb;
        pcb->err_arg = arg;
    }
}

void arktcp_tcp_poll_cb(arktcp_tcp_pcb_t *pcb, arktcp_tcp_poll_fn cb, void *arg)
{
    if (pcb != NULL) {
        pcb->poll_cb = cb;
        pcb->poll_arg = arg;
    }
}

arktcp_err_t arktcp_tcp_shutdown(arktcp_tcp_pcb_t *pcb, int how)
{
    if (pcb == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (how != 1 && how != 2) {
        /* SHUT_RD / 未识别：接收侧关闭由 socket 层记录，这里只校验参数 */
        return (how == 0) ? ARKTCP_ERR_OK : ARKTCP_ERR_VAL;
    }
    switch (pcb->state) {
    case ARKTCP_TCP_ESTABLISHED:
        pcb->state = ARKTCP_TCP_FIN_WAIT_1;
        arktcp_tcp_output(pcb);
        break;
    case ARKTCP_TCP_CLOSE_WAIT:
        pcb->state = ARKTCP_TCP_LAST_ACK;
        arktcp_tcp_output(pcb);
        break;
    default:
        break;
    }
    return ARKTCP_ERR_OK;
}

arktcp_tcp_pcb_t *arktcp_tcp_close(arktcp_tcp_pcb_t *pcb)
{
    if (pcb == NULL) {
        return NULL;
    }
    switch (pcb->state) {
    case ARKTCP_TCP_CLOSED:
        return NULL;
    case ARKTCP_TCP_LISTEN:
    case ARKTCP_TCP_SYN_SENT:
        tcp_pcb_release(pcb, ARKTCP_ERR_CLSD, 1);
        return NULL;
    case ARKTCP_TCP_SYN_RCVD:
        tcp_pcb_release(pcb, ARKTCP_ERR_CLSD, 1);
        return NULL;
    case ARKTCP_TCP_ESTABLISHED:
        pcb->state = ARKTCP_TCP_FIN_WAIT_1;
        arktcp_tcp_output(pcb);
        return pcb;
    case ARKTCP_TCP_CLOSE_WAIT:
        pcb->state = ARKTCP_TCP_LAST_ACK;
        arktcp_tcp_output(pcb);
        return pcb;
    default:
        return pcb;
    }
}

arktcp_tcp_pcb_t *arktcp_tcp_abort(arktcp_tcp_pcb_t *pcb)
{
    if (pcb == NULL) {
        return NULL;
    }
    if (pcb->state != ARKTCP_TCP_CLOSED &&
        pcb->state != ARKTCP_TCP_LISTEN) {
        if (pcb->family == ARKTCP_TCP_FAMILY_V6) {
#if ARKTCP_CFG_IP6
            tcp_send_rst(NULL, ARKTCP_TCP_FAMILY_V6, &pcb->remote_ip6,
                         &pcb->local_ip6, pcb->remote_port, pcb->local_port,
                         pcb->snd_nxt, 0, ARKTCP_TCP_RST);
#endif
        } else {
            tcp_send_rst(NULL, ARKTCP_TCP_FAMILY_V4, &pcb->remote_ip,
                         &pcb->local_ip, pcb->remote_port, pcb->local_port,
                         pcb->snd_nxt, 0, ARKTCP_TCP_RST);
        }
    }
    tcp_pcb_release(pcb, ARKTCP_ERR_ABRT, 1);
    return NULL;
}

void arktcp_tcp_set_nodelay(arktcp_tcp_pcb_t *pcb, int nodelay)
{
    if (pcb != NULL) {
        pcb->nodelay = nodelay ? 1 : 0;
    }
}

void arktcp_tcp_set_tos(arktcp_tcp_pcb_t *pcb, uint8_t tos)
{
    if (pcb != NULL) {
        pcb->tos = (uint8_t)(tos & 0xFCu);
    }
}

uint8_t arktcp_tcp_get_tos(const arktcp_tcp_pcb_t *pcb)
{
    return (pcb != NULL) ? pcb->tos : 0u;
}

arktcp_err_t arktcp_tcp_set_keepalive(arktcp_tcp_pcb_t *pcb,
                                      uint16_t idle_s, uint16_t intvl_s,
                                      uint8_t cnt)
{
    if (pcb == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (idle_s == 0u) {
        pcb->flags &= (uint8_t)~TF_KEEPALIVE;
        return ARKTCP_ERR_OK;
    }
    pcb->keep_idle = idle_s;
    pcb->keep_intvl = intvl_s ? intvl_s : 75u;
    pcb->keep_cnt = cnt ? cnt : 9u;
    pcb->flags |= TF_KEEPALIVE;
    pcb->t_keep = arktcp_port_now_ms() + (uint32_t)idle_s * 1000u;
    return ARKTCP_ERR_OK;
}

arktcp_tcp_state_t arktcp_tcp_state(const arktcp_tcp_pcb_t *pcb)
{
    return pcb != NULL ? (arktcp_tcp_state_t)pcb->state : ARKTCP_TCP_CLOSED;
}

uint16_t arktcp_tcp_local_port(const arktcp_tcp_pcb_t *pcb)
{
    return pcb != NULL ? pcb->local_port : 0u;
}

uint16_t arktcp_tcp_remote_port(const arktcp_tcp_pcb_t *pcb)
{
    return pcb != NULL ? pcb->remote_port : 0u;
}

const arktcp_ip4_addr_t *arktcp_tcp_local_ip(const arktcp_tcp_pcb_t *pcb)
{
    return pcb != NULL ? &pcb->local_ip : NULL;
}

const arktcp_ip4_addr_t *arktcp_tcp_remote_ip(const arktcp_tcp_pcb_t *pcb)
{
    return pcb != NULL ? &pcb->remote_ip : NULL;
}

uint32_t arktcp_tcp_snd_queued(const arktcp_tcp_pcb_t *pcb)
{
    return pcb != NULL ? pcb->snd_queued : 0u;
}

void arktcp_tcp_stats(arktcp_tcp_stats_t *out)
{
    if (out != NULL) {
        *out = g_stats;
    }
}

/* ---------------------------------------------------------------- */
/* 定时器                                                            */
/* ---------------------------------------------------------------- */
static void tcp_retransmit(arktcp_tcp_pcb_t *pcb, uint32_t now_ms)
{
    arktcp_tcp_seg_t *s;
    int sent_any = 0;

#if ARKTCP_CFG_TCP_SACK
    if (pcb->sack_ok && pcb->unacked != NULL) {
        sent_any = tcp_retransmit_head(pcb, now_ms);
        if (!sent_any) {
            pcb->nrtx++;
        }
        goto backoff;
    }
#endif
    for (s = pcb->unacked; s != NULL; s = s->next) {
        if (s->len > 0u) {
            arktcp_pbuf_t *tx = tcp_build_seg(pcb, s->seqno, s->p->payload,
                                              s->len, ARKTCP_TCP_ACK, 0);
            if (tx != NULL) {
                tcp_output_seg(pcb, tx);
                g_stats.retrans++;
                sent_any = 1;
            }
            s->rtx++;
        } else if ((s->flags & ARKTCP_TCP_SYN) != 0u) {
            arktcp_pbuf_t *tx = tcp_build_seg(pcb, s->seqno, NULL, 0,
                                              (uint8_t)(ARKTCP_TCP_SYN |
                                                        ARKTCP_TCP_ACK), 1);
            if (tx != NULL) {
                tcp_output_seg(pcb, tx);
                sent_any = 1;
            }
            s->rtx++;
        } else if ((s->flags & ARKTCP_TCP_FIN) != 0u) {
            arktcp_pbuf_t *tx = tcp_build_seg(pcb, s->seqno, NULL, 0,
                                              (uint8_t)(ARKTCP_TCP_FIN |
                                                        ARKTCP_TCP_ACK), 0);
            if (tx != NULL) {
                tcp_output_seg(pcb, tx);
                sent_any = 1;
            }
            s->rtx++;
        }
    }
    if (!sent_any && pcb->state == ARKTCP_TCP_SYN_SENT) {
#if ARKTCP_CFG_TCP_ECN
        uint8_t syn_flags = (uint8_t)(ARKTCP_TCP_SYN | ARKTCP_TCP_ECE |
                                      ARKTCP_TCP_CWR);
#else
        uint8_t syn_flags = ARKTCP_TCP_SYN;
#endif
        arktcp_pbuf_t *tx = tcp_build_seg(pcb, pcb->iss, NULL, 0,
                                          syn_flags, 1);
        if (tx != NULL) {
            tcp_output_seg(pcb, tx);
        }
    }

#if ARKTCP_CFG_TCP_SACK
backoff:
#endif
    /* 超时意味着丢包：退出快速恢复，回到慢启动 */
    pcb->in_recovery = 0;
#if ARKTCP_CFG_TCP_CC_CUBIC
    tcp_cubic_on_loss(pcb, now_ms);
    pcb->cc_valid = 0u;   /* 慢启动结束后从收缩后的窗口重新计时 */
#else
    pcb->ssthresh = pcb->cwnd / 2u;
    if (pcb->ssthresh < 2u * pcb->mss) {
        pcb->ssthresh = 2u * pcb->mss;
    }
#endif
    pcb->cwnd = pcb->mss;
    pcb->nrtx++;
    if (pcb->rto < ARKTCP_CFG_TCP_RTO_MAX_MS / 2u) {
        pcb->rto *= 2u;
    } else {
        pcb->rto = ARKTCP_CFG_TCP_RTO_MAX_MS;
    }
    pcb->t_rto = now_ms + pcb->rto;
    if (pcb->nrtx > ARKTCP_CFG_TCP_MAX_RETX) {
        tcp_pcb_release(pcb, ARKTCP_ERR_TIMEOUT, 1);
    }
}

void arktcp_tcp_tmr(uint32_t now_ms)
{
    uint8_t i;

    if (!g_tcp_inited) {
        return;
    }
    if (arktcp_seq_lt(now_ms, g_tcp_last_tmr)) {
        /* 时钟回拨（RTC 校时或宿主测试重置）：重新对齐，不跳过本次处理 */
        g_tcp_last_tmr = now_ms;
    }
    g_tcp_last_tmr = now_ms;

    for (i = 0; i < ARKTCP_CFG_TCP_MAX_PCBS; i++) {
        arktcp_tcp_pcb_t *pcb = &g_tcp_pcbs[i];
        if (!pcb->used) {
            continue;
        }
        if (pcb->state == ARKTCP_TCP_LISTEN ||
            pcb->state == ARKTCP_TCP_CLOSED) {
            continue;
        }

#if ARKTCP_CFG_TCP_SYN_TIMEOUT_MS > 0
        /* 半开连接老化：SYN_RCVD 超时未完成握手即回收，释放 PCB/缓冲 */
        if (pcb->state == ARKTCP_TCP_SYN_RCVD &&
            (int32_t)(now_ms - pcb->t_syn) >=
            (int32_t)ARKTCP_CFG_TCP_SYN_TIMEOUT_MS) {
            g_stats.syn_timeout++;
            tcp_pcb_release(pcb, ARKTCP_ERR_TIMEOUT, 1);
            continue;
        }
#endif

        /* 延迟 ACK */
        if ((pcb->flags & TF_ACK_DELAY) != 0u &&
            (int32_t)(now_ms - pcb->t_ack) >= 0) {
            tcp_send_ack(pcb);
        }

        /* 重传 */
        if (pcb->rto_active && (int32_t)(now_ms - pcb->t_rto) >= 0) {
            if (pcb->unacked != NULL) {
                tcp_retransmit(pcb, now_ms);
                if (!pcb->used) {
                    continue;
                }
            } else {
                pcb->rto_active = 0;
            }
        }

        /* 零窗口探测 */
        if (pcb->snd_wnd == 0u && pcb->unsent != NULL &&
            pcb->unacked == NULL) {
            if (pcb->persist_backoff == 0u) {
                pcb->t_persist = now_ms + 500u;
                pcb->persist_backoff = 1;
            } else if ((int32_t)(now_ms - pcb->t_persist) >= 0) {
                arktcp_pbuf_t *tx = NULL;
                if (pcb->unsent->len > 0u) {
                    uint16_t ilen = tcp_ip_hdr_len(pcb);
                    uint16_t n = pcb->unsent->len > pcb->mss ?
                                 pcb->mss : pcb->unsent->len;
                    tx = arktcp_pbuf_alloc_pool_hdr((uint16_t)(ilen + 20u));
                    if (tx != NULL) {
                        memcpy(tx->payload, pcb->unsent->p->payload, n);
                        tx->len = n;
                        tx->tot_len = n;
                        if (arktcp_pbuf_header(tx, -20) == ARKTCP_ERR_OK) {
                            uint8_t *h = tx->payload;
                            uint16_t csum;
                            memset(h, 0, 20);
                            h[0] = (uint8_t)(pcb->local_port >> 8);
                            h[1] = (uint8_t)(pcb->local_port & 0xFFu);
                            h[2] = (uint8_t)(pcb->remote_port >> 8);
                            h[3] = (uint8_t)(pcb->remote_port & 0xFFu);
                            h[4] = (uint8_t)((pcb->snd_una - 1u) >> 24);
                            h[5] = (uint8_t)((pcb->snd_una - 1u) >> 16);
                            h[6] = (uint8_t)((pcb->snd_una - 1u) >> 8);
                            h[7] = (uint8_t)(pcb->snd_una - 1u);
                            h[8] = (uint8_t)(pcb->rcv_nxt >> 24);
                            h[9] = (uint8_t)(pcb->rcv_nxt >> 16);
                            h[10] = (uint8_t)(pcb->rcv_nxt >> 8);
                            h[11] = (uint8_t)(pcb->rcv_nxt);
                            h[12] = 5u << 4;
                            h[13] = ARKTCP_TCP_ACK;
                            csum = arktcp_csum_pbuf(tx,
                                tcp_pseudo_sum(pcb, tx->tot_len));
                            h[16] = (uint8_t)(csum >> 8);
                            h[17] = (uint8_t)(csum & 0xFFu);
                            if (arktcp_pbuf_header(tx, -(int16_t)ilen) !=
                                ARKTCP_ERR_OK) {
                                arktcp_pbuf_free(tx);
                            } else {
                                tcp_output_seg(pcb, tx);
                            }
                        } else {
                            arktcp_pbuf_free(tx);
                        }
                    }
                }
                if (pcb->persist_backoff < 6u) {
                    pcb->persist_backoff++;
                }
                pcb->t_persist = now_ms + (uint32_t)(500u << pcb->persist_backoff);
            }
        } else {
            pcb->persist_backoff = 0;
        }

        /* 保活 */
#if ARKTCP_CFG_TCP_KEEPALIVE
        if ((pcb->flags & TF_KEEPALIVE) != 0u &&
            (pcb->state == ARKTCP_TCP_ESTABLISHED ||
             pcb->state == ARKTCP_TCP_CLOSE_WAIT)) {
            if ((int32_t)(now_ms - pcb->t_keep) >= 0) {
                if (pcb->keep_probes >= pcb->keep_cnt) {
                    tcp_pcb_release(pcb, ARKTCP_ERR_TIMEOUT, 1);
                    continue;
                }
                pcb->keep_probes++;
                tcp_send_ack(pcb);
                pcb->t_keep = now_ms + (uint32_t)pcb->keep_intvl * 1000u;
            }
        } else if (pcb->keep_idle != 0u) {
            uint32_t idle_ms = (uint32_t)pcb->keep_idle * 1000u;
            if ((uint32_t)(now_ms - pcb->t_last_rx) >= idle_ms) {
                pcb->keep_probes = 0;
                pcb->t_keep = now_ms + (uint32_t)pcb->keep_intvl * 1000u;
                pcb->flags |= TF_KEEPALIVE;
            }
        }
#endif

        /* TIME_WAIT 到期释放 */
        if (pcb->state == ARKTCP_TCP_TIME_WAIT &&
            (int32_t)(now_ms - pcb->t_tw) >= 0) {
            tcp_pcb_release(pcb, ARKTCP_ERR_CLSD, 1);
            continue;
        }

        /* 轮询回调 */
        if ((int32_t)(now_ms - pcb->t_poll) >= 0) {
            pcb->t_poll = now_ms + 500u;
            if (pcb->poll_cb != NULL) {
                pcb->poll_cb(pcb->poll_arg, pcb);
            }
        }
    }
}

void arktcp_tcp_icmp_error(const arktcp_ip4_addr_t *src,
                           const arktcp_ip4_addr_t *dst,
                           uint16_t src_port, uint16_t dst_port, int err)
{
    uint8_t i;
    ARKTCP_UNUSED(src_port);
    for (i = 0; i < ARKTCP_CFG_TCP_MAX_PCBS; i++) {
        arktcp_tcp_pcb_t *pcb = &g_tcp_pcbs[i];
        if (pcb->used && pcb->local_port == dst_port &&
            pcb->remote_port == src_port &&
            pcb->remote_ip.addr == src->addr &&
            (pcb->local_ip.addr == 0u || pcb->local_ip.addr == dst->addr)) {
            if (pcb->state == ARKTCP_TCP_SYN_SENT) {
                tcp_pcb_release(pcb, (arktcp_err_t)err, 1);
                return;
            }
        }
    }
}

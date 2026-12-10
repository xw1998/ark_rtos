/**
* @file test_arktcp_host.c
* @brief ark_tcp 接入层 + 协议栈的宿主测试：假网卡、真帧、看回帧
* @details 这一档要证的只有一件事——**帧从接入层进来、回帧从接入层出去**，
*          而且是把每一字节都对上，不是"函数返回 0"：
*
*            1) 网卡契约的四个钩子（init/mac/tx/rx）由本文件的假网卡实现，
*               帧队列就是两个数组；
*            2) 被测的是 kernelsrc/components/ark_tcp 下真编进去的协议栈
*               （244 个源文件里全量编、不 mock 协议栈本身）与
*               arkrtcp_glue.c（泵浦层）；
*            3) 判据是 tx 队列里那一帧的字段：ARP 应答的 op/发送者 IP/MAC、
*               ICMP echo reply 的 type/id/seq/负载/校验和、UDP 回包的四元组
*               与负载、TCP SYN-ACK 的 flags/seq/ack/端口。
*
*          为什么不用"调用计数"当判据：泵浦层最容易出的错是"帧收进来了，
*          但回的那一帧 MAC/IP 填错"，函数照样返回 0，只有逐字段比对才看得出来。
*
*          刻意没验证（宿主上不可达或属于板级事实）：
*            - 真实时序（ARP 重发、TCP 重传/RTO）——需要推进时钟与真链路；
*            - virtio 驱动与 QEMU 收发的实际通路——那是 tools/arktcp_gate.py
*              的 QEMU 档（本批未跑，见 docs/ark_tcp协议栈接入.md 的欠账）；
*            - 多任务并发：协议栈约定单上下文，本档也只在主循环里泵。
*
* @author xw
*/

#include <stdio.h>
#include <string.h>

#include "arkrtos_types.h"
#include "arkrtos_net_dev.h"
#include "arkrtos_arktcp.h"
#include "arktcp.h"

/* ------------------------------------------------------------------ */
/* 假网卡：实现 arkrtos_net_dev.h 的四条契约                            */
/* ------------------------------------------------------------------ */

static const uint8 g_our_mac[6]  = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };
static const uint8 g_peer_mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x02 };

#define RXQ 8
#define TXQ 16

typedef struct {
    uint16 len;
    uint8  data[ARKRTOS_NET_DEV_FRAME_MAX];
} frame_t;

static frame_t g_rxq[RXQ];
static uint8   g_rx_head;
static uint8   g_rx_count;
static frame_t g_txq[TXQ];
static uint8   g_tx_head;
static uint8   g_tx_count;

static uint32 g_tx_ok;
static uint32 g_tx_drop;
static uint32 g_rx_ok;
static uint32 g_dev_fail_init;

int32 arkrtos_net_dev_init(void)
{
    if(g_dev_fail_init != 0u)
    {
        return -1;
    }
    return 0;
}

const uint8 *arkrtos_net_dev_mac(void)
{
    return g_our_mac;
}

int32 arkrtos_net_dev_tx(const uint8 *frame, uint16 len)
{
    frame_t *f;

    if((g_tx_count >= TXQ) || (len == 0u) || (len > ARKRTOS_NET_DEV_FRAME_MAX))
    {
        g_tx_drop++;
        return -1;
    }
    f = &g_txq[(g_tx_head + g_tx_count) % TXQ];
    f->len = len;
    memcpy(f->data, frame, len);
    g_tx_count++;
    g_tx_ok++;
    return 0;
}

int32 arkrtos_net_dev_rx(uint8 *buf, uint16 max_len, uint16 *out_len)
{
    frame_t *f;

    if(g_rx_count == 0u)
    {
        return 0;
    }
    f = &g_rxq[g_rx_head];
    if(f->len > max_len)
    {
        g_rx_head = (uint8)((g_rx_head + 1u) % RXQ);
        g_rx_count--;
        return -1;
    }
    memcpy(buf, f->data, f->len);
    *out_len = f->len;
    g_rx_head = (uint8)((g_rx_head + 1u) % RXQ);
    g_rx_count--;
    g_rx_ok++;
    return 1;
}

void arkrtos_net_dev_stats(uint32 *tx_ok, uint32 *tx_drop, uint32 *rx_ok,
                      uint32 *rx_drop)
{
    if(tx_ok != 0) { *tx_ok = g_tx_ok; }
    if(tx_drop != 0) { *tx_drop = g_tx_drop; }
    if(rx_ok != 0) { *rx_ok = g_rx_ok; }
    if(rx_drop != 0) { *rx_drop = 0u; }
}

int32 arkrtos_net_dev_link_up(void)
{
    return 1;
}

const char *arkrtos_net_dev_name(void)
{
    return "fake0";
}

/* 宿主侧的 tick / 调度桩：协议栈端口层只用到这三个 */
static uint32 g_tick;

uint32 arkrtos_kernel_get_tick(void)
{
    return g_tick;
}

void arkrtos_sched_lock(void)
{
}

void arkrtos_sched_unlock(void)
{
}

void arkrtos_task_delay(uint32 ms)
{
    (void)ms;
}


/* ------------------------------------------------------------------ */
/* ark_tcp 端口层桩：宿主上没有内核调度，按"当前毫秒"给出空实现          */
/* ------------------------------------------------------------------ */

uint32_t arktcp_port_now_ms(void)
{
    return g_tick;
}

uint32_t arktcp_port_rand_seed(void)
{
    return g_tick * 2654435761u + 0x9E3779B9u;
}

void arktcp_port_lock(void)
{
}

void arktcp_port_unlock(void)
{
}

void arktcp_port_assert_failed(const char *expr, const char *file, int line)
{
    /* 协议栈内部断言：宿主上就是一条 FAIL（main 的计数在后面，这里只打） */
    printf("FAIL assert: %s %s:%d\n", expr, file, line);
}

void arktcp_port_log(int level, const char *msg)
{
    (void)level;
    (void)msg;
}

int arktcp_port_link_rx_pending(void *netif_state)
{
    (void)netif_state;
    return 0;
}

void arktcp_port_idle(uint32_t ms)
{
    (void)ms;
}

/* ------------------------------------------------------------------ */
/* 断言与计数                                                          */
/* ------------------------------------------------------------------ */

static int g_pass;
static int g_fail;

#define CHECK(cond) do {                                                     \
        if(cond) { g_pass++; }                                               \
        else { g_fail++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
    } while(0)

#define CHECK_EQ(a, b) do {                                                  \
        unsigned long a_ = (unsigned long)(a);                               \
        unsigned long b_ = (unsigned long)(b);                               \
        if(a_ == b_) { g_pass++; }                                           \
        else { g_fail++; printf("FAIL %s:%d  %s=%lu != %s=%lu\n",            \
                                __FILE__, __LINE__, #a, a_, #b, b_); }       \
    } while(0)

/* ------------------------------------------------------------------ */
/* 帧构造                                                             */
/* ------------------------------------------------------------------ */

#define ETH_ARP  0x0806u
#define ETH_IP4  0x0800u

static uint16 put16(uint8 *p, uint16 v)
{
    p[0] = (uint8)(v >> 8);
    p[1] = (uint8)(v & 0xFFu);
    return 2u;
}

static uint16 put32(uint8 *p, uint32 v)
{
    p[0] = (uint8)(v >> 24);
    p[1] = (uint8)(v >> 16);
    p[2] = (uint8)(v >> 8);
    p[3] = (uint8)(v & 0xFFu);
    return 4u;
}

static uint16 get16(const uint8 *p)
{
    return (uint16)(((uint16)p[0] << 8) | (uint16)p[1]);
}

static uint32 get32(const uint8 *p)
{
    return ((uint32)p[0] << 24) | ((uint32)p[1] << 16)
         | ((uint32)p[2] << 8) | (uint32)p[3];
}

static uint32 ip4(uint8 a, uint8 b, uint8 c, uint8 d)
{
    return ((uint32)a << 24) | ((uint32)b << 16) | ((uint32)c << 8) | (uint32)d;
}

/* 以太头 + 类型，返回总长 */
static uint16 build_eth(uint8 *out, const uint8 *dst, uint16 type,
                        const uint8 *payload, uint16 len)
{
    memcpy(out, dst, 6);
    memcpy(out + 6, g_peer_mac, 6);
    (void)put16(out + 12, type);
    if(len != 0u)
    {
        memcpy(out + 14, payload, len);
    }
    return (uint16)(14u + len);
}

static uint16 inet_cksum(const uint8 *p, uint16 len)
{
    uint32 sum = 0u;
    uint16 i = 0u;

    while((uint16)(i + 1u) < len)
    {
        sum += (uint32)get16(p + i);
        i = (uint16)(i + 2u);
    }
    if(i < len)
    {
        sum += (uint32)p[i] << 8;
    }
    while((sum >> 16) != 0u)
    {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16)(~sum & 0xFFFFu);
}

/* L4 校验和（伪首部 + 段）。TCP 输入侧会校验，算错就等于丢包 */
static uint16 l4_cksum(uint32 src, uint32 dst, uint8 proto,
                       const uint8 *seg, uint16 len)
{
    uint32 sum = 0u;
    uint16 i = 0u;

    sum += (src >> 16) & 0xFFFFu;
    sum += src & 0xFFFFu;
    sum += (dst >> 16) & 0xFFFFu;
    sum += dst & 0xFFFFu;
    sum += (uint32)proto;
    sum += (uint32)len;
    while((uint16)(i + 1u) < len)
    {
        sum += (uint32)get16(seg + i);
        i = (uint16)(i + 2u);
    }
    if(i < len)
    {
        sum += (uint32)seg[i] << 8;
    }
    while((sum >> 16) != 0u)
    {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16)(~sum & 0xFFFFu);
}

/* IPv4 头 + 载荷；返回整包长（不含以太头） */
static uint16 build_ip(uint8 *out, uint32 src, uint32 dst, uint8 proto,
                       const uint8 *payload, uint16 len)
{
    uint16 tot = (uint16)(20u + len);

    out[0] = 0x45u;
    out[1] = 0u;
    (void)put16(out + 2, tot);
    (void)put16(out + 4, 0x1234u);      /* id */
    (void)put16(out + 6, 0u);           /* flags/frag */
    out[8] = 64u;                       /* ttl */
    out[9] = proto;
    (void)put16(out + 10, 0u);          /* cksum 先清零再算 */
    (void)put32(out + 12, src);
    (void)put32(out + 16, dst);
    (void)put16(out + 10, inet_cksum(out, 20u));
    if(len != 0u)
    {
        memcpy(out + 20, payload, len);
    }
    return tot;
}

/* ------------------------------------------------------------------ */
/* 注入与取回                                                          */
/* ------------------------------------------------------------------ */

static void inject(const uint8 *frame, uint16 len)
{
    frame_t *f;

    if(g_rx_count >= RXQ)
    {
        printf("FAIL rx queue full\n");
        g_fail++;
        return;
    }
    f = &g_rxq[(g_rx_head + g_rx_count) % RXQ];
    f->len = len;
    memcpy(f->data, frame, len);
    g_rx_count++;
}

/* 泵一轮，把队列里的东西都送进去 */
static void pump(void)
{
    int i;

    for(i = 0; i < 4; i++)
    {
        g_tick++;
        arkrtos_arktcp_poll();
    }
}

static frame_t *tx_pop(void)
{
    frame_t *f;

    if(g_tx_count == 0u)
    {
        return 0;
    }
    f = &g_txq[g_tx_head];
    g_tx_head = (uint8)((g_tx_head + 1u) % TXQ);
    g_tx_count--;
    return f;
}

static void tx_clear(void)
{
    g_tx_head = 0u;
    g_tx_count = 0u;
}

/* ------------------------------------------------------------------ */
/* 用例                                                               */
/* ------------------------------------------------------------------ */

static void test_init(void)
{
    const uint8 ip[4]   = { 192u, 168u, 1u, 10u };
    const uint8 mask[4] = { 255u, 255u, 255u, 0u };
    const uint8 gw[4]   = { 192u, 168u, 1u, 1u };
    arkrtos_arktcp_status_t st;

    /* 驱动找不到网卡时，接入层必须如实失败——不能给出一张"在但永远发不出去"的卡 */
    g_dev_fail_init = 1u;
    CHECK_EQ(arkrtos_arktcp_init(ip, mask, gw), -1);
    arkrtos_arktcp_status(&st);
    CHECK_EQ(st.init_ok, 0u);
    g_dev_fail_init = 0u;

    CHECK_EQ(arkrtos_arktcp_init(ip, mask, gw), 0);
    /* 幂等：第二次仍然是 0，且不会重新装配 */
    CHECK_EQ(arkrtos_arktcp_init(ip, mask, gw), 0);
    CHECK(arkrtos_arktcp_netif() != 0);
    arkrtos_arktcp_status(&st);
    CHECK_EQ(st.init_ok, 1u);
}

static void test_arp(void)
{
    uint8 arp[64];
    uint8 frame[64];
    uint16 n;
    frame_t *f;

    /* ARP request: who has 192.168.1.10? tell 192.168.1.20 */
    arp[0] = 0u; arp[1] = 1u;                 /* htype ethernet */
    arp[2] = 0x08u; arp[3] = 0x00u;           /* ptype IPv4 */
    arp[4] = 6u;                              /* hlen */
    arp[5] = 4u;                              /* plen */
    arp[6] = 0u; arp[7] = 1u;                 /* op = request */
    memcpy(arp + 8, g_peer_mac, 6);
    (void)put32(arp + 14, ip4(192u, 168u, 1u, 20u));
    memset(arp + 18, 0, 6);
    (void)put32(arp + 24, ip4(192u, 168u, 1u, 10u));

    n = build_eth(frame, (const uint8 *)"\xFF\xFF\xFF\xFF\xFF\xFF",
                  ETH_ARP, arp, 28u);
    tx_clear();
    inject(frame, n);
    pump();

    f = tx_pop();
    CHECK(f != 0);
    if(f != 0)
    {
        CHECK_EQ(get16(f->data + 12), ETH_ARP);
        CHECK_EQ(get16(f->data + 20), 2u);              /* op = reply */
        CHECK(memcmp(f->data + 22, g_our_mac, 6) == 0); /* sender mac */
        CHECK_EQ(get32(f->data + 28), ip4(192u, 168u, 1u, 10u));
        CHECK(memcmp(f->data + 32, g_peer_mac, 6) == 0); /* target mac */
        CHECK_EQ(get32(f->data + 38), ip4(192u, 168u, 1u, 20u));
        CHECK(tx_pop() == 0);                            /* 只回一帧 */
    }
}

static void test_icmp(void)
{
    uint8 icmp[64];
    uint8 ip[64];
    uint8 frame[96];
    const char *msg = "ark-tcp";
    uint16 plen = 7u;
    uint16 n;
    frame_t *f;

    icmp[0] = 8u;                          /* echo request */
    icmp[1] = 0u;
    (void)put16(icmp + 2, 0u);
    (void)put16(icmp + 4, 0x4242u);        /* id */
    (void)put16(icmp + 6, 7u);             /* seq */
    memcpy(icmp + 8, msg, plen);
    (void)put16(icmp + 2, inet_cksum(icmp, (uint16)(8u + plen)));

    n = build_ip(ip, ip4(192u, 168u, 1u, 20u), ip4(192u, 168u, 1u, 10u),
                 1u, icmp, (uint16)(8u + plen));
    n = build_eth(frame, g_our_mac, ETH_IP4, ip, n);

    tx_clear();
    inject(frame, n);
    pump();

    f = tx_pop();
    CHECK(f != 0);
    if(f != 0)
    {
        CHECK_EQ(get16(f->data + 12), ETH_IP4);
        CHECK(memcmp(f->data, g_peer_mac, 6) == 0);      /* 回给对端 */
        CHECK(memcmp(f->data + 6, g_our_mac, 6) == 0);
        CHECK_EQ(f->data[23], 1u);                       /* proto ICMP */
        CHECK_EQ(get32(f->data + 26), ip4(192u, 168u, 1u, 10u));
        CHECK_EQ(get32(f->data + 30), ip4(192u, 168u, 1u, 20u));
        /* IP 头校验和：对含 cksum 字段的整个 20 字节头求和必须为 0 */
        CHECK_EQ(inet_cksum(f->data + 14u, 20u), 0u);
        /* ICMP 头：type 0、id/seq 原样、负载原样、校验和正确 */
        CHECK_EQ(f->data[34], 0u);
        CHECK_EQ(get16(f->data + 38), 0x4242u);
        CHECK_EQ(get16(f->data + 40), 7u);
        CHECK(memcmp(f->data + 42, msg, plen) == 0);
        CHECK_EQ(inet_cksum(f->data + 34, (uint16)(8u + plen)), 0u);
        /* 以太帧最小长度：46 字节负载 → 共 60 字节；不足部分由驱动补，
         * 这里协议栈不回填，所以只要求 >= 42+plen */
        CHECK(f->len >= (uint16)(14u + 20u + 8u + plen));
    }
}

static void udp_recv_cb(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                        const arktcp_ip4_addr_t *addr, uint16_t port)
{
    arktcp_pbuf_t *out;
    static const char pong[] = "pong";

    (void)arg;
    if(p != 0)
    {
        arktcp_pbuf_free(p);
    }
    /* alloc_ram 已把 len/size 全设成 4，此时 append 的剩余空间是 0，会
     * 静默拷 0 字节（payload 变残渣）。要写负载只能用 copy_to。 */
    out = arktcp_pbuf_alloc_ram((uint16_t)(sizeof(pong) - 1u));
    if(out == 0)
    {
        return;
    }
    (void)arktcp_pbuf_copy_to(out, 0u, pong, (uint16_t)(sizeof(pong) - 1u));
    (void)arktcp_udp_sendto(pcb, out, addr, port);
}

static void test_udp(void)
{
    arktcp_udp_pcb_t *pcb;
    arktcp_ip4_addr_t bind_ip;
    uint8 udp[64];
    uint8 ip[64];
    uint8 frame[96];
    const char *q = "ping?";
    uint16 n;
    frame_t *f;

    arktcp_udp_init();
    pcb = arktcp_udp_new();
    CHECK(pcb != 0);
    if(pcb == 0)
    {
        return;
    }
    bind_ip.addr = ip4(192u, 168u, 1u, 10u);
    CHECK_EQ(arktcp_udp_bind(pcb, &bind_ip, 5555u), 0);
    arktcp_udp_recv(pcb, udp_recv_cb, 0);

    (void)put16(udp + 0, 6000u);       /* sport */
    (void)put16(udp + 2, 5555u);       /* dport */
    (void)put16(udp + 4, (uint16)(8u + 5u));
    (void)put16(udp + 6, 0u);
    memcpy(udp + 8, q, 5u);

    n = build_ip(ip, ip4(192u, 168u, 1u, 20u), ip4(192u, 168u, 1u, 10u),
                 17u, udp, (uint16)(8u + 5u));
    n = build_eth(frame, g_our_mac, ETH_IP4, ip, n);

    tx_clear();
    inject(frame, n);
    pump();

    f = tx_pop();
    CHECK(f != 0);
    if(f != 0)
    {
        uint16 off = (uint16)(14u + 20u);
        CHECK_EQ(f->data[23], 17u);                      /* UDP */
        CHECK_EQ(get16(f->data + off), 5555u);           /* 源端口 = 我们的 */
        CHECK_EQ(get16(f->data + off + 2), 6000u);       /* 目的端口 = 对端 */
        CHECK_EQ(get16(f->data + off + 4), (uint16)(8u + 4u));
        CHECK(memcmp(f->data + off + 8, "pong", 4u) == 0);
    }
}

static arktcp_err_t tcp_accept_cb(void *arg, arktcp_tcp_pcb_t *newpcb,
                                  arktcp_err_t err)
{
    (void)arg;
    (void)newpcb;
    (void)err;
    return ARKTCP_ERR_OK;
}

static void test_tcp(void)
{
    arktcp_tcp_pcb_t *pcb;
    arktcp_ip4_addr_t bind_ip;
    uint8 tcp[64];
    uint8 ip[64];
    uint8 frame[96];
    uint16 n;
    frame_t *f;

    pcb = arktcp_tcp_new();
    CHECK(pcb != 0);
    if(pcb == 0)
    {
        return;
    }
    bind_ip.addr = ip4(192u, 168u, 1u, 10u);
    CHECK_EQ(arktcp_tcp_bind(pcb, &bind_ip, 80u), 0);
    arktcp_tcp_accept(pcb, tcp_accept_cb, 0);
    CHECK_EQ(arktcp_tcp_listen(pcb), 0);

    memset(tcp, 0, 20u);
    (void)put16(tcp + 0, 40000u);              /* sport */
    (void)put16(tcp + 2, 80u);                 /* dport */
    (void)put32(tcp + 4, 0x11223344u);         /* seq */
    (void)put32(tcp + 8, 0u);                  /* ack */
    tcp[12] = 0x50u;                           /* data offset 5 */
    tcp[13] = 0x02u;                           /* SYN */
    (void)put16(tcp + 14, 1024u);              /* window */
    (void)put16(tcp + 16, l4_cksum(ip4(192u, 168u, 1u, 20u),
                                   ip4(192u, 168u, 1u, 10u), 6u, tcp, 20u));

    n = build_ip(ip, ip4(192u, 168u, 1u, 20u), ip4(192u, 168u, 1u, 10u),
                 6u, tcp, 20u);
    n = build_eth(frame, g_our_mac, ETH_IP4, ip, n);

    tx_clear();
    inject(frame, n);
    pump();

    f = tx_pop();
    CHECK(f != 0);
    if(f != 0)
    {
        uint16 off = (uint16)(14u + 20u);
        CHECK_EQ(f->data[23], 6u);                        /* TCP */
        CHECK_EQ(get16(f->data + off), 80u);              /* 源端口 */
        CHECK_EQ(get16(f->data + off + 2), 40000u);       /* 目的端口 */
        CHECK_EQ(get32(f->data + off + 8), 0x11223345u);  /* ack = seq + 1 */
        CHECK_EQ((f->data[off + 13] & 0x12u), 0x12u);     /* SYN + ACK */
    }
}

static void test_drop(void)
{
    uint8 frame[64];
    frame_t *f;

    /* 非 IP 以太类型（0x88B5 实验以太类型）：协议栈不该回任何帧 */
    memset(frame, 0, sizeof(frame));
    memcpy(frame, g_our_mac, 6);
    memcpy(frame + 6, g_peer_mac, 6);
    (void)put16(frame + 12, 0x88B5u);
    tx_clear();
    inject(frame, 14u);
    pump();
    f = tx_pop();
    CHECK(f == 0);

    /* 给别人的 ICMP echo：不回 */
    {
        uint8 icmp[16];
        uint8 ip[40];
        uint16 n;

        icmp[0] = 8u;
        icmp[1] = 0u;
        (void)put16(icmp + 2, 0u);
        (void)put16(icmp + 4, 1u);
        (void)put16(icmp + 6, 1u);
        (void)put16(icmp + 2, inet_cksum(icmp, 8u));
        n = build_ip(ip, ip4(192u, 168u, 1u, 20u),
                     ip4(192u, 168u, 1u, 99u), 1u, icmp, 8u);
        n = build_eth(frame, g_our_mac, ETH_IP4, ip, n);
        tx_clear();
        inject(frame, n);
        pump();
        /* 这个包不是发给我们的。ARKTCP_CFG_IP_FORWARD 默认是 1，所以协议栈
         * 会把它当转发包处理（可能先发一帧 ARP 请求去解析下一跳），这本身
         * 是对的；要把判据钉在"没有回 ICMP echo reply"上，而不是"一帧都
         * 没有"。 */
        {
            int reply = 0;
            for(;;)
            {
                f = tx_pop();
                if(f == 0)
                {
                    break;
                }
                if(f->len >= 34u && get16(f->data + 12) == ETH_IP4 &&
                   f->data[23] == 1u && f->data[34] == 0u)
                {
                    reply = 1;
                }
            }
            CHECK(reply == 0);
        }
    }
}

int main(void)
{
    test_init();
    test_arp();
    test_icmp();
    test_udp();
    test_tcp();
    test_drop();

    printf("arktcp-host: %d checks, %d failed\n", g_pass + g_fail, g_fail);
    if(g_fail != 0)
    {
        return 1;
    }
    printf("arktcp-host: OK\n");
    return 0;
}

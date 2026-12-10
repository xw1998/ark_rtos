/**
* @file arktcp_netstat.c
* @brief 连接表/网卡表快照与 netstat 风格文本导出。
*/
#include "arktcp.h"
#include "arktcp_priv.h"
#include "arktcp_netstat.h"

#include <string.h>

#if ARKTCP_CFG_NETSTAT

const char *arktcp_netstat_proto_name(uint8_t proto)
{
    switch (proto) {
    case ARKTCP_NETSTAT_PROTO_TCP:
        return "TCP";
    case ARKTCP_NETSTAT_PROTO_UDP:
        return "UDP";
    default:
        return "?";
    }
}

const char *arktcp_netstat_state_name(uint8_t state)
{
    static const char *const names[] = {
        "CLOSED", "LISTEN", "SYN_SENT", "SYN_RCVD", "ESTABLISHED",
        "FIN_WAIT_1", "FIN_WAIT_2", "CLOSE_WAIT", "CLOSING", "LAST_ACK",
        "TIME_WAIT"
    };
    if (state < (uint8_t)(sizeof(names) / sizeof(names[0]))) {
        return names[state];
    }
    return "?";
}

static void ns_entry_from_tcp(arktcp_netstat_entry_t *e,
                              const arktcp_tcp_pcb_t *tp)
{
    const arktcp_ip4_addr_t *lip;
    const arktcp_ip4_addr_t *rip;

    memset(e, 0, sizeof(*e));
    e->proto = ARKTCP_NETSTAT_PROTO_TCP;
    e->state = (uint8_t)arktcp_tcp_state(tp);
    e->local_port = arktcp_tcp_local_port(tp);
    e->remote_port = arktcp_tcp_remote_port(tp);
    e->snd_queued = arktcp_tcp_snd_queued(tp);
    e->cwnd = arktcp_tcp_cwnd(tp);
    e->ssthresh = arktcp_tcp_ssthresh(tp);
    e->mss = arktcp_tcp_mss(tp);
    e->rcv_avail = arktcp_tcp_rcv_avail(tp);
    lip = arktcp_tcp_local_ip(tp);
    rip = arktcp_tcp_remote_ip(tp);
    if (lip != NULL) {
        e->local_ip = *lip;
    }
    if (rip != NULL) {
        e->remote_ip = *rip;
    }
    e->family = ARKTCP_NETSTAT_AF_INET;
#if ARKTCP_CFG_IP6
    if (arktcp_tcp_is_ip6(tp)) {
        const arktcp_ip6_addr_t *l6 = arktcp_tcp_local_ip6(tp);
        const arktcp_ip6_addr_t *r6 = arktcp_tcp_remote_ip6(tp);
        e->family = ARKTCP_NETSTAT_AF_INET6;
        if (l6 != NULL) {
            e->local_ip6 = *l6;
        }
        if (r6 != NULL) {
            e->remote_ip6 = *r6;
        }
    }
#endif
}

static void ns_entry_from_udp(arktcp_netstat_entry_t *e,
                              const arktcp_udp_pcb_t *up)
{
    memset(e, 0, sizeof(*e));
    e->family = ARKTCP_NETSTAT_AF_INET;
    e->proto = ARKTCP_NETSTAT_PROTO_UDP;
    e->local_ip = up->local_ip;
    e->remote_ip = up->remote_ip;
    e->local_port = up->local_port;
    e->remote_port = up->remote_port;
}

#if ARKTCP_CFG_IP6
static void ns_entry_from_udp6(arktcp_netstat_entry_t *e,
                               const arktcp_udp6_pcb_t *u6)
{
    memset(e, 0, sizeof(*e));
    e->family = ARKTCP_NETSTAT_AF_INET6;
    e->proto = ARKTCP_NETSTAT_PROTO_UDP;
    e->local_ip6 = u6->local_ip;
    e->local_port = u6->local_port;
}
#endif

int arktcp_netstat_entries(arktcp_netstat_entry_t *out, int max)
{
    int total = 0;
    const arktcp_tcp_pcb_t *tp = NULL;
    const arktcp_udp_pcb_t *up = NULL;

    while ((tp = arktcp_tcp_pcb_next(tp)) != NULL) {
        if (out != NULL && max > 0 && total < max) {
            ns_entry_from_tcp(&out[total], tp);
        }
        total++;
    }
    while ((up = arktcp_udp_pcb_next(up)) != NULL) {
        if (out != NULL && max > 0 && total < max) {
            ns_entry_from_udp(&out[total], up);
        }
        total++;
    }
#if ARKTCP_CFG_IP6
    {
        const arktcp_udp6_pcb_t *u6 = NULL;
        while ((u6 = arktcp_udp6_pcb_next(u6)) != NULL) {
            if (out != NULL && max > 0 && total < max) {
                ns_entry_from_udp6(&out[total], u6);
            }
            total++;
        }
    }
#endif
    return total;
}

int arktcp_netstat_netifs(arktcp_netstat_netif_t *out, int max)
{
    int total = 0;
    const arktcp_netif_t *n;

    for (n = arktcp_netif_list(); n != NULL; n = n->next) {
        if (out != NULL && max > 0 && total < max) {
            arktcp_netstat_netif_t *e = &out[total];
            memset(e, 0, sizeof(*e));
            e->num = n->num;
            e->flags = n->flags;
            e->hwaddr_len = n->hwaddr_len;
            if (e->hwaddr_len > ARKTCP_HWADDR_MAX_LEN) {
                e->hwaddr_len = ARKTCP_HWADDR_MAX_LEN;
            }
            memcpy(e->hwaddr, n->hwaddr, e->hwaddr_len);
            e->mtu = n->mtu;
            e->ip = n->ip;
            e->netmask = n->netmask;
            e->gw = n->gw;
            e->stats = n->stats;
        }
        total++;
    }
    return total;
}

/* ---------------- 文本快照 ---------------- */

typedef struct {
    char *buf;
    uint32_t len;    /**< 缓冲容量（含 NUL） */
    uint32_t pos;    /**< 已写入或本应写入的字节数 */
} ns_out_t;

static void ns_ch(ns_out_t *o, char c)
{
    if (o->buf != NULL && o->pos + 1u < o->len) {
        o->buf[o->pos] = c;
    }
    o->pos++;
}

static void ns_str(ns_out_t *o, const char *s)
{
    while (*s != '\0') {
        ns_ch(o, *s++);
    }
}

static void ns_u32(ns_out_t *o, uint32_t v)
{
    char tmp[10];
    uint8_t n = 0;

    if (v == 0u) {
        ns_ch(o, '0');
        return;
    }
    while (v > 0u && n < (uint8_t)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u) {
        ns_ch(o, tmp[--n]);
    }
}

static void ns_ip4(ns_out_t *o, const arktcp_ip4_addr_t *a)
{
    uint32_t v = a->addr;

    ns_u32(o, (v >> 24) & 0xFFu);
    ns_ch(o, '.');
    ns_u32(o, (v >> 16) & 0xFFu);
    ns_ch(o, '.');
    ns_u32(o, (v >> 8) & 0xFFu);
    ns_ch(o, '.');
    ns_u32(o, v & 0xFFu);
}

static void ns_hex16(ns_out_t *o, uint16_t v)
{
    static const char hex[] = "0123456789abcdef";
    int8_t shift;

    for (shift = 12; shift >= 0; shift -= 4) {
        ns_ch(o, hex[(v >> shift) & 0x0Fu]);
    }
}

#if ARKTCP_CFG_IP6
static void ns_ip6(ns_out_t *o, const arktcp_ip6_addr_t *a)
{
    uint8_t i;

    for (i = 0; i < 16u; i += 2u) {
        uint16_t g = (uint16_t)(((uint16_t)a->b[i] << 8) | a->b[i + 1u]);
        if (i != 0u) {
            ns_ch(o, ':');
        }
        ns_hex16(o, g);
    }
}
#endif

static void ns_hex8(ns_out_t *o, uint8_t v)
{
    static const char hex[] = "0123456789abcdef";

    ns_ch(o, hex[(v >> 4) & 0x0Fu]);
    ns_ch(o, hex[v & 0x0Fu]);
}

static void ns_netif_line(ns_out_t *o, const arktcp_netif_t *n)
{
    uint8_t k;

    ns_str(o, "NETIF ");
    ns_u32(o, n->num);
    ns_ch(o, ' ');
    ns_ip4(o, &n->ip);
    ns_ch(o, '/');
    ns_ip4(o, &n->netmask);
    ns_str(o, " gw=");
    ns_ip4(o, &n->gw);
    ns_str(o, " mtu=");
    ns_u32(o, n->mtu);
    ns_str(o, " flags=0x");
    ns_hex16(o, n->flags);
    ns_str(o, " mac=");
    for (k = 0; k < n->hwaddr_len && k < ARKTCP_HWADDR_MAX_LEN; k++) {
        if (k != 0u) {
            ns_ch(o, ':');
        }
        ns_hex8(o, n->hwaddr[k]);
    }
    ns_str(o, " rx=");
    ns_u32(o, n->stats.rx_packets);
    ns_str(o, " tx=");
    ns_u32(o, n->stats.tx_packets);
    ns_str(o, " rxd=");
    ns_u32(o, n->stats.rx_drop);
    ns_str(o, " txd=");
    ns_u32(o, n->stats.tx_drop);
    ns_ch(o, '\n');
}

static void ns_entry_line(ns_out_t *o, const arktcp_netstat_entry_t *e)
{
    ns_str(o, arktcp_netstat_proto_name(e->proto));
    ns_ch(o, ' ');
    if (e->family == ARKTCP_NETSTAT_AF_INET6) {
#if ARKTCP_CFG_IP6
        ns_ch(o, '[');
        ns_ip6(o, &e->local_ip6);
        ns_str(o, "]:");
        ns_u32(o, e->local_port);
        ns_str(o, " <- [");
        ns_ip6(o, &e->remote_ip6);
        ns_str(o, "]:");
        ns_u32(o, e->remote_port);
#else
        ns_str(o, "[ip6]:");
        ns_u32(o, e->local_port);
#endif
    } else {
        ns_ip4(o, &e->local_ip);
        ns_ch(o, ':');
        ns_u32(o, e->local_port);
        ns_str(o, " <- ");
        ns_ip4(o, &e->remote_ip);
        ns_ch(o, ':');
        ns_u32(o, e->remote_port);
    }
    ns_ch(o, ' ');
    if (e->proto == ARKTCP_NETSTAT_PROTO_TCP) {
        ns_str(o, arktcp_netstat_state_name(e->state));
        ns_str(o, " sndq=");
        ns_u32(o, e->snd_queued);
        ns_str(o, " cwnd=");
        ns_u32(o, e->cwnd);
        ns_str(o, " ssthresh=");
        ns_u32(o, e->ssthresh);
        ns_str(o, " mss=");
        ns_u32(o, e->mss);
        ns_str(o, " rcv=");
        ns_u32(o, e->rcv_avail);
    } else {
        ns_str(o, "UDP");
    }
    ns_ch(o, '\n');
}

int arktcp_netstat_format(char *buf, uint32_t len)
{
    ns_out_t o;
    const arktcp_netif_t *n;
    const arktcp_tcp_pcb_t *tp = NULL;
    const arktcp_udp_pcb_t *up = NULL;
    arktcp_netstat_entry_t e;
    int need;

    o.buf = buf;
    o.len = len;
    o.pos = 0u;

    for (n = arktcp_netif_list(); n != NULL; n = n->next) {
        ns_netif_line(&o, n);
    }
    while ((tp = arktcp_tcp_pcb_next(tp)) != NULL) {
        ns_entry_from_tcp(&e, tp);
        ns_entry_line(&o, &e);
    }
    while ((up = arktcp_udp_pcb_next(up)) != NULL) {
        ns_entry_from_udp(&e, up);
        ns_entry_line(&o, &e);
    }
#if ARKTCP_CFG_IP6
    {
        const arktcp_udp6_pcb_t *u6 = NULL;
        while ((u6 = arktcp_udp6_pcb_next(u6)) != NULL) {
            ns_entry_from_udp6(&e, u6);
            ns_entry_line(&o, &e);
        }
    }
#endif

    need = (int)o.pos;
    if (buf != NULL && len > 0u) {
        uint32_t end = o.pos < len ? o.pos : len - 1u;
        buf[end] = '\0';
    }
    return need;
}

#else /* !ARKTCP_CFG_NETSTAT：裁剪为空实现，保留链接符号 */

const char *arktcp_netstat_proto_name(uint8_t proto)
{
    ARKTCP_UNUSED(proto);
    return "?";
}

const char *arktcp_netstat_state_name(uint8_t state)
{
    ARKTCP_UNUSED(state);
    return "?";
}

int arktcp_netstat_entries(arktcp_netstat_entry_t *out, int max)
{
    ARKTCP_UNUSED(out);
    ARKTCP_UNUSED(max);
    return 0;
}

int arktcp_netstat_netifs(arktcp_netstat_netif_t *out, int max)
{
    ARKTCP_UNUSED(out);
    ARKTCP_UNUSED(max);
    return 0;
}

int arktcp_netstat_format(char *buf, uint32_t len)
{
    if (buf != NULL && len > 0u) {
        buf[0] = '\0';
    }
    return 0;
}

#endif /* ARKTCP_CFG_NETSTAT */

/**
* @file arktcp_dhcps.c
* @brief DHCP 服务端实现（RFC 2131 / RFC 2132）。
*
* 单实例、静态租约表、无动态内存。收到 DISCOVER 先占位发 OFFER，
* REQUEST 校验（服务器标识 / 请求地址 / 静态绑定）后 ACK 或 NAK；
* DECLINE 的地址在保留窗口内不再分配；RELEASE 立即释放租约。
*/
#include "arktcp_priv.h"
#include "arktcp_dhcps.h"
#include "arktcp_udp.h"
#include "arktcp_ip4.h"

#include <string.h>

#define DHCPS_BOOTP_LEN   236u
#define DHCPS_MAGIC_OFF   236u
#define DHCPS_OPT_OFF     240u
#define DHCPS_MAGIC       0x63825363u
#define DHCPS_MIN_LEN     300u

#define DHCPS_OP_REQUEST  1u
#define DHCPS_OP_REPLY    2u
#define DHCPS_HTYPE_ETH   1u
#define DHCPS_FLAG_BCAST  0x8000u

/* DHCP 消息类型 */
#define DHCPS_DISCOVER 1u
#define DHCPS_OFFER    2u
#define DHCPS_REQUEST  3u
#define DHCPS_DECLINE  4u
#define DHCPS_ACK      5u
#define DHCPS_NAK      6u
#define DHCPS_RELEASE  7u
#define DHCPS_INFORM   8u

/* 选项号 */
#define DOPT_PAD        0u
#define DOPT_NETMASK    1u
#define DOPT_ROUTER     3u
#define DOPT_DNS        6u
#define DOPT_BCAST      28u
#define DOPT_REQ_IP     50u
#define DOPT_LEASE      51u
#define DOPT_MSG_TYPE   53u
#define DOPT_SERVER_ID  54u
#define DOPT_T1         58u
#define DOPT_T2         59u
#define DOPT_END        255u

typedef struct {
    uint8_t op;
    uint8_t htype;
    uint8_t hlen;
    uint32_t xid;
    uint16_t flags;
    arktcp_ip4_addr_t ciaddr;
    arktcp_ip4_addr_t giaddr;
    uint8_t chaddr[16];
    uint8_t msg_type;
    uint8_t has_req_ip;
    uint8_t has_server_id;
    arktcp_ip4_addr_t req_ip;
    arktcp_ip4_addr_t server_id;
} dhcps_msg_t;

typedef struct {
    uint8_t used;
    uint8_t bound;
    uint8_t declined;
    uint8_t mac[6];
    arktcp_ip4_addr_t ip;
    uint32_t xid;
    uint32_t expires_ms;
} dhcps_lease_t;

typedef struct {
    uint8_t used;
    uint8_t mac[6];
    arktcp_ip4_addr_t ip;
} dhcps_static_t;

typedef struct {
    uint8_t running;
    arktcp_netif_t *netif;
    arktcp_udp_pcb_t *pcb;
    arktcp_dhcps_cfg_t cfg;
    arktcp_dhcps_stats_t stats;
    dhcps_lease_t leases[ARKTCP_CFG_DHCPS_LEASES];
    dhcps_static_t statics[ARKTCP_CFG_DHCPS_STATIC];
    uint8_t out[ARKTCP_CFG_DHCPS_BUF];
} dhcps_t;

static dhcps_t g_srv;

/* ---------------------------------------------------------------- */
/* 工具                                                              */
/* ---------------------------------------------------------------- */
static uint32_t srv_now(void)
{
    return arktcp_port_now_ms();
}

static int time_reached(uint32_t now, uint32_t when)
{
    return (int32_t)(now - when) >= 0;
}

static int mac_eq(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, 6) == 0;
}

static void rd32(const uint8_t *b, uint32_t *v)
{
    *v = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
         ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static void wr32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
}

static void rd16(const uint8_t *b, uint16_t *v)
{
    *v = (uint16_t)(((uint16_t)b[0] << 8) | (uint16_t)b[1]);
}

static void rdip(const uint8_t *b, arktcp_ip4_addr_t *ip)
{
    ip->addr = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
               ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static void wrip(uint8_t *b, const arktcp_ip4_addr_t *ip)
{
    b[0] = (uint8_t)(ip->addr >> 24);
    b[1] = (uint8_t)(ip->addr >> 16);
    b[2] = (uint8_t)(ip->addr >> 8);
    b[3] = (uint8_t)ip->addr;
}

/* ---------------------------------------------------------------- */
/* 报文解析                                                          */
/* ---------------------------------------------------------------- */
static int dhcps_parse(const uint8_t *b, uint16_t len, dhcps_msg_t *m)
{
    uint16_t off;
    uint32_t magic;

    if (len < DHCPS_OPT_OFF) {
        return 0;
    }
    rd32(b + DHCPS_MAGIC_OFF, &magic);
    if (magic != DHCPS_MAGIC) {
        return 0;                       /* 纯 BOOTP 或非 DHCP：不支持 */
    }
    m->op = b[0];
    m->htype = b[1];
    m->hlen = b[2];
    rd32(b + 4, &m->xid);
    rd16(b + 10, &m->flags);
    rdip(b + 12, &m->ciaddr);
    rdip(b + 24, &m->giaddr);
    memcpy(m->chaddr, b + 28, 16);
    m->msg_type = 0;
    m->has_req_ip = 0;
    m->has_server_id = 0;
    m->req_ip.addr = 0;
    m->server_id.addr = 0;

    off = DHCPS_OPT_OFF;
    while (off < len) {
        uint8_t code = b[off];
        uint8_t olen;
        if (code == (uint8_t)DOPT_PAD) {
            off++;
            continue;
        }
        if (code == (uint8_t)DOPT_END) {
            break;
        }
        if ((uint16_t)(off + 2) > len) {
            return 0;
        }
        olen = b[off + 1];
        if ((uint32_t)off + 2u + olen > len) {
            return 0;
        }
        if (code == (uint8_t)DOPT_MSG_TYPE && olen >= 1u) {
            m->msg_type = b[off + 2];
        } else if (code == (uint8_t)DOPT_REQ_IP && olen == 4u) {
            rdip(b + off + 2, &m->req_ip);
            m->has_req_ip = 1;
        } else if (code == (uint8_t)DOPT_SERVER_ID && olen == 4u) {
            rdip(b + off + 2, &m->server_id);
            m->has_server_id = 1;
        }
        off = (uint16_t)(off + 2u + olen);
    }
    if (m->msg_type == 0u) {
        return 0;
    }
    return 1;
}

/* ---------------------------------------------------------------- */
/* 租约表                                                            */
/* ---------------------------------------------------------------- */
static void lease_clear(dhcps_lease_t *l)
{
    memset(l, 0, sizeof(*l));
}

static int lease_expired(const dhcps_lease_t *l, uint32_t now)
{
    return l->used && time_reached(now, l->expires_ms);
}

static dhcps_lease_t *lease_by_mac(const uint8_t *mac, uint32_t now)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_DHCPS_LEASES; i++) {
        dhcps_lease_t *l = &g_srv.leases[i];
        if (lease_expired(l, now)) {
            lease_clear(l);
            continue;
        }
        if (l->used && mac_eq(l->mac, mac)) {
            return l;
        }
    }
    return NULL;
}

static dhcps_lease_t *lease_by_ip(const arktcp_ip4_addr_t *ip, uint32_t now)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_DHCPS_LEASES; i++) {
        dhcps_lease_t *l = &g_srv.leases[i];
        if (lease_expired(l, now)) {
            lease_clear(l);
            continue;
        }
        if (l->used && l->ip.addr == ip->addr) {
            return l;
        }
    }
    return NULL;
}

static dhcps_lease_t *lease_new_slot(void)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_DHCPS_LEASES; i++) {
        if (!g_srv.leases[i].used) {
            return &g_srv.leases[i];
        }
    }
    return NULL;
}

static const dhcps_static_t *static_by_mac(const uint8_t *mac)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_DHCPS_STATIC; i++) {
        if (g_srv.statics[i].used && mac_eq(g_srv.statics[i].mac, mac)) {
            return &g_srv.statics[i];
        }
    }
    return NULL;
}

static int ip_in_pool(const arktcp_ip4_addr_t *ip, uint32_t *index)
{
    uint32_t base = arktcp_ntohl(g_srv.cfg.pool_start.addr);
    uint32_t v = arktcp_ntohl(ip->addr);
    if (g_srv.cfg.pool_size == 0u || v < base) {
        return 0;
    }
    if (v - base >= (uint32_t)g_srv.cfg.pool_size) {
        return 0;
    }
    if (index != NULL) {
        *index = v - base;
    }
    return 1;
}

static arktcp_ip4_addr_t pool_ip(uint32_t index)
{
    arktcp_ip4_addr_t ip;
    ip.addr = arktcp_htonl(arktcp_ntohl(g_srv.cfg.pool_start.addr) + index);
    return ip;
}

static int ip_is_usable(const arktcp_ip4_addr_t *ip)
{
    uint32_t host;
    uint32_t mask;

    if (ip->addr == 0u || ip->addr == ARKTCP_IP4_ADDR_BROADCAST) {
        return 0;
    }
    if (g_srv.netif != NULL && ip->addr == g_srv.netif->ip.addr) {
        return 0;                       /* 服务器自身地址 */
    }
    if (g_srv.netif == NULL || g_srv.cfg.netmask.addr == 0u) {
        return 1;
    }
    mask = arktcp_ntohl(g_srv.cfg.netmask.addr);
    /* 子网广播（主机位全 1）与网络号（主机位全 0）不可分配 */
    host = arktcp_ntohl(g_srv.netif->ip.addr);
    if (arktcp_ntohl(ip->addr) == (host | ~mask)) {
        return 0;
    }
    if (arktcp_ntohl(ip->addr) == (host & mask)) {
        return 0;
    }
    return 1;
}

/* 为 mac 选定地址：静态绑定 > 已有租约 > 客户端请求 > 池内首个空闲 */
static int lease_assign(const dhcps_msg_t *m, uint32_t now,
                        arktcp_ip4_addr_t *out)
{
    const dhcps_static_t *st;
    dhcps_lease_t *l;
    uint32_t idx;

    st = static_by_mac(m->chaddr);
    if (st != NULL) {
        *out = st->ip;
        return 1;
    }
    l = lease_by_mac(m->chaddr, now);
    if (l != NULL && !l->declined) {
        *out = l->ip;
        return 1;
    }
    if (m->has_req_ip && ip_in_pool(&m->req_ip, &idx) &&
        ip_is_usable(&m->req_ip)) {
        dhcps_lease_t *old = lease_by_ip(&m->req_ip, now);
        if (old == NULL || mac_eq(old->mac, m->chaddr)) {
            *out = m->req_ip;
            return 1;
        }
    }
    for (idx = 0; idx < (uint32_t)g_srv.cfg.pool_size; idx++) {
        arktcp_ip4_addr_t cand = pool_ip(idx);
        if (!ip_is_usable(&cand)) {
            continue;
        }
        if (lease_by_ip(&cand, now) == NULL) {
            *out = cand;
            return 1;
        }
    }
    return 0;
}

static void lease_bind(const dhcps_msg_t *m, const arktcp_ip4_addr_t *ip,
                       uint32_t now, int bound)
{
    dhcps_lease_t *l = lease_by_mac(m->chaddr, now);

    if (l == NULL) {
        l = lease_by_ip(ip, now);
        if (l != NULL && !mac_eq(l->mac, m->chaddr)) {
            l = NULL;
        }
    }
    if (l == NULL) {
        l = lease_new_slot();
    }
    if (l == NULL) {
        return;
    }
    l->used = 1;
    l->declined = 0;
    l->bound = (uint8_t)(bound ? 1 : 0);
    memcpy(l->mac, m->chaddr, 6);
    l->ip = *ip;
    l->xid = m->xid;
    l->expires_ms = now + (bound ? (g_srv.cfg.lease_s * 1000u)
                                : ARKTCP_CFG_DHCPS_OFFER_HOLD_MS);
}

/* ---------------------------------------------------------------- */
/* 应答构造与发送                                                     */
/* ---------------------------------------------------------------- */
static uint16_t opt_put(uint8_t *b, uint16_t off, uint8_t code,
                        uint8_t olen, const uint8_t *data)
{
    uint16_t i;
    if ((uint32_t)off + 2u + olen > ARKTCP_CFG_DHCPS_BUF) {
        return off;
    }
    b[off] = code;
    b[off + 1] = olen;
    for (i = 0; i < olen; i++) {
        b[off + 2u + i] = data[i];
    }
    return (uint16_t)(off + 2u + olen);
}

static uint16_t opt_u8(uint8_t *b, uint16_t off, uint8_t code, uint8_t v)
{
    return opt_put(b, off, code, 1, &v);
}

static uint16_t opt_u32(uint8_t *b, uint16_t off, uint8_t code, uint32_t v)
{
    uint8_t t[4];
    wr32(t, v);
    return opt_put(b, off, code, 4, t);
}

static uint16_t opt_ip(uint8_t *b, uint16_t off, uint8_t code,
                       const arktcp_ip4_addr_t *ip)
{
    uint8_t t[4];
    wrip(t, ip);
    return opt_put(b, off, code, 4, t);
}

static uint16_t dhcps_build(const dhcps_msg_t *m, uint8_t type,
                            const arktcp_ip4_addr_t *yiaddr, int with_lease)
{
    uint8_t *b = g_srv.out;
    uint16_t off;
    uint32_t lease = g_srv.cfg.lease_s;

    memset(b, 0, ARKTCP_CFG_DHCPS_BUF);
    b[0] = (uint8_t)DHCPS_OP_REPLY;
    b[1] = (uint8_t)DHCPS_HTYPE_ETH;
    b[2] = 6;
    b[3] = 0;
    wr32(b + 4, m->xid);
    b[10] = (uint8_t)(m->flags >> 8);
    b[11] = (uint8_t)(m->flags & 0xFFu);
    if (yiaddr != NULL) {
        wrip(b + 16, yiaddr);
    }
    wrip(b + 24, &m->giaddr);
    memcpy(b + 28, m->chaddr, 16);
    wr32(b + DHCPS_MAGIC_OFF, (uint32_t)DHCPS_MAGIC);

    off = DHCPS_OPT_OFF;
    off = opt_u8(b, off, (uint8_t)DOPT_MSG_TYPE, type);
    off = opt_ip(b, off, (uint8_t)DOPT_SERVER_ID, &g_srv.netif->ip);
    if (with_lease) {
        off = opt_u32(b, off, (uint8_t)DOPT_LEASE, lease);
        off = opt_u32(b, off, (uint8_t)DOPT_T1, lease / 2u);
        off = opt_u32(b, off, (uint8_t)DOPT_T2, (lease * 7u) / 8u);
        off = opt_ip(b, off, (uint8_t)DOPT_NETMASK, &g_srv.cfg.netmask);
        off = opt_ip(b, off, (uint8_t)DOPT_ROUTER, &g_srv.cfg.gateway);
        if (g_srv.cfg.dns.addr != 0u) {
            off = opt_ip(b, off, (uint8_t)DOPT_DNS, &g_srv.cfg.dns);
        }
        {
            arktcp_ip4_addr_t bc;
            bc.addr = arktcp_htonl(arktcp_ntohl(g_srv.netif->ip.addr) |
                                   ~arktcp_ntohl(g_srv.cfg.netmask.addr));
            off = opt_ip(b, off, (uint8_t)DOPT_BCAST, &bc);
        }
    } else {
        off = opt_ip(b, off, (uint8_t)DOPT_NETMASK, &g_srv.cfg.netmask);
        off = opt_ip(b, off, (uint8_t)DOPT_ROUTER, &g_srv.cfg.gateway);
        if (g_srv.cfg.dns.addr != 0u) {
            off = opt_ip(b, off, (uint8_t)DOPT_DNS, &g_srv.cfg.dns);
        }
    }
    b[off] = (uint8_t)DOPT_END;
    off++;
    if (off < DHCPS_MIN_LEN) {
        off = DHCPS_MIN_LEN;            /* 补齐到最小 BOOTP 长度 */
    }
    return off;
}

static void dhcps_send(const dhcps_msg_t *m, uint8_t type,
                       const arktcp_ip4_addr_t *yiaddr, int with_lease)
{
    arktcp_ip4_addr_t dst;
    uint16_t dport = (uint16_t)ARKTCP_DHCPS_CLIENT_PORT;
    uint16_t len = dhcps_build(m, type, yiaddr, with_lease);
    arktcp_pbuf_t *p;

    if (m->giaddr.addr != 0u) {
        dst = m->giaddr;
        dport = (uint16_t)ARKTCP_DHCPS_PORT;
    } else if (type == (uint8_t)DHCPS_NAK ||
               (m->flags & DHCPS_FLAG_BCAST) != 0u ||
               m->ciaddr.addr == 0u) {
        dst.addr = ARKTCP_IP4_ADDR_BROADCAST;
    } else {
        dst = m->ciaddr;
    }

    p = arktcp_pbuf_alloc_ram(len);
    if (p == NULL) {
        g_srv.stats.drops++;
        return;
    }
    memcpy(p->payload, g_srv.out, (size_t)len);
    p->len = len;
    p->tot_len = len;
    (void)arktcp_udp_sendto(g_srv.pcb, p, &dst, dport);
}

/* ---------------------------------------------------------------- */
/* 消息处理                                                          */
/* ---------------------------------------------------------------- */
static void do_discover(const dhcps_msg_t *m, uint32_t now)
{
    arktcp_ip4_addr_t ip;

    g_srv.stats.discovers++;
    if (!lease_assign(m, now, &ip)) {
        g_srv.stats.drops++;            /* 池满 */
        return;
    }
    lease_bind(m, &ip, now, 0);
    g_srv.stats.offers++;
    dhcps_send(m, (uint8_t)DHCPS_OFFER, &ip, 1);
}

static void do_request(const dhcps_msg_t *m, uint32_t now)
{
    arktcp_ip4_addr_t want;
    dhcps_lease_t *l;

    g_srv.stats.requests++;
    if (m->has_server_id && m->server_id.addr != g_srv.netif->ip.addr) {
        g_srv.stats.drops++;            /* 选的是别的服务器：静默忽略 */
        return;
    }
    if (m->has_req_ip) {
        want = m->req_ip;
    } else if (m->ciaddr.addr != 0u) {
        want = m->ciaddr;               /* 续租 */
    } else {
        g_srv.stats.naks++;
        dhcps_send(m, (uint8_t)DHCPS_NAK, NULL, 0);
        return;
    }
    if (!ip_is_usable(&want)) {
        g_srv.stats.naks++;
        dhcps_send(m, (uint8_t)DHCPS_NAK, NULL, 0);
        return;
    }
    l = lease_by_ip(&want, now);
    if (l != NULL && !mac_eq(l->mac, m->chaddr)) {
        g_srv.stats.naks++;
        dhcps_send(m, (uint8_t)DHCPS_NAK, NULL, 0);
        return;
    }
    {
        const dhcps_static_t *st = static_by_mac(m->chaddr);
        if (st != NULL && st->ip.addr != want.addr) {
            g_srv.stats.naks++;
            dhcps_send(m, (uint8_t)DHCPS_NAK, NULL, 0);
            return;
        }
    }
    if (l == NULL && !ip_in_pool(&want, NULL) &&
        static_by_mac(m->chaddr) == NULL) {
        g_srv.stats.naks++;
        dhcps_send(m, (uint8_t)DHCPS_NAK, NULL, 0);
        return;
    }
    lease_bind(m, &want, now, 1);
    g_srv.stats.acks++;
    dhcps_send(m, (uint8_t)DHCPS_ACK, &want, 1);
}

static void do_decline(const dhcps_msg_t *m, uint32_t now)
{
    dhcps_lease_t *l;

    g_srv.stats.declines++;
    if (!m->has_req_ip && m->ciaddr.addr == 0u) {
        return;
    }
    {
        arktcp_ip4_addr_t ip = m->has_req_ip ? m->req_ip : m->ciaddr;
        l = lease_by_ip(&ip, now);
        if (l == NULL) {
            l = lease_new_slot();
            if (l == NULL) {
                return;
            }
            l->used = 1;
            l->ip = ip;
        }
        l->bound = 0;
        l->declined = 1;
        memcpy(l->mac, m->chaddr, 6);
        l->expires_ms = now + ARKTCP_CFG_DHCPS_DECLINE_HOLD_MS;
    }
}

static void do_release(const dhcps_msg_t *m, uint32_t now)
{
    dhcps_lease_t *l;

    g_srv.stats.releases++;
    l = lease_by_mac(m->chaddr, now);
    if (l != NULL) {
        lease_clear(l);
    }
}

static void do_inform(const dhcps_msg_t *m)
{
    g_srv.stats.informs++;
    dhcps_send(m, (uint8_t)DHCPS_ACK, NULL, 0);
}

static void dhcps_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                       const arktcp_ip4_addr_t *addr, uint16_t port)
{
    uint8_t buf[ARKTCP_CFG_DHCPS_BUF];
    uint16_t len;
    dhcps_msg_t m;
    uint32_t now;
    (void)arg; (void)pcb; (void)addr; (void)port;

    if (!g_srv.running) {
        arktcp_pbuf_free(p);
        return;
    }
    if (p->tot_len < DHCPS_OPT_OFF || p->tot_len > sizeof(buf)) {
        g_srv.stats.drops++;
        arktcp_pbuf_free(p);
        return;
    }
    len = arktcp_pbuf_copy_partial(p, buf, p->tot_len, 0);
    arktcp_pbuf_free(p);
    if (len < DHCPS_OPT_OFF) {
        g_srv.stats.drops++;
        return;
    }
    if (!dhcps_parse(buf, len, &m) || m.op != DHCPS_OP_REQUEST ||
        m.htype != DHCPS_HTYPE_ETH || m.hlen != 6u) {
        g_srv.stats.drops++;
        return;
    }
    now = srv_now();
    switch (m.msg_type) {
    case DHCPS_DISCOVER: do_discover(&m, now); break;
    case DHCPS_REQUEST:  do_request(&m, now);  break;
    case DHCPS_DECLINE:  do_decline(&m, now);  break;
    case DHCPS_RELEASE:  do_release(&m, now);  break;
    case DHCPS_INFORM:   do_inform(&m);        break;
    default:             g_srv.stats.drops++;  break;
    }
}

/* ---------------------------------------------------------------- */
/* 生命周期                                                          */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_dhcps_init(void)
{
    memset(&g_srv, 0, sizeof(g_srv));
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_dhcps_start(arktcp_netif_t *netif,
                                const arktcp_dhcps_cfg_t *cfg)
{
    arktcp_ip4_addr_t any;

    if (netif == NULL || cfg == NULL || cfg->pool_start.addr == 0u) {
        return ARKTCP_ERR_VAL;
    }
    arktcp_dhcps_stop();

    g_srv.cfg = *cfg;
    if (g_srv.cfg.pool_size == 0u) {
        g_srv.cfg.pool_size = (uint8_t)ARKTCP_CFG_DHCPS_LEASES;
    }
    if (g_srv.cfg.netmask.addr == 0u) {
        g_srv.cfg.netmask = netif->netmask;
    }
    if (g_srv.cfg.gateway.addr == 0u) {
        g_srv.cfg.gateway = netif->gw;
    }
    if (g_srv.cfg.lease_s == 0u) {
        g_srv.cfg.lease_s = (uint32_t)ARKTCP_CFG_DHCPS_LEASE_S;
    }
    g_srv.netif = netif;

    any.addr = 0u;
    g_srv.pcb = arktcp_udp_new();
    if (g_srv.pcb == NULL) {
        g_srv.netif = NULL;
        return ARKTCP_ERR_MEM;
    }
    if (arktcp_udp_bind(g_srv.pcb, &any, (uint16_t)ARKTCP_DHCPS_PORT) !=
        ARKTCP_ERR_OK) {
        arktcp_udp_remove(g_srv.pcb);
        g_srv.pcb = NULL;
        g_srv.netif = NULL;
        return ARKTCP_ERR_VAL;
    }
    arktcp_udp_recv(g_srv.pcb, dhcps_recv, NULL);
    g_srv.running = 1;
    return ARKTCP_ERR_OK;
}

void arktcp_dhcps_stop(void)
{
    if (g_srv.pcb != NULL) {
        arktcp_udp_remove(g_srv.pcb);
        g_srv.pcb = NULL;
    }
    g_srv.running = 0;
    g_srv.netif = NULL;
    memset(g_srv.leases, 0, sizeof(g_srv.leases));
    memset(&g_srv.stats, 0, sizeof(g_srv.stats));
    memset(&g_srv.cfg, 0, sizeof(g_srv.cfg));
}

int arktcp_dhcps_running(void)
{
    return g_srv.running ? 1 : 0;
}

arktcp_err_t arktcp_dhcps_add_static(const uint8_t mac[6],
                                     const arktcp_ip4_addr_t *ip)
{
    uint8_t i;

    if (mac == NULL || ip == NULL || ip->addr == 0u) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_DHCPS_STATIC; i++) {
        if (g_srv.statics[i].used && mac_eq(g_srv.statics[i].mac, mac)) {
            g_srv.statics[i].ip = *ip;
            return ARKTCP_ERR_OK;
        }
    }
    for (i = 0; i < ARKTCP_CFG_DHCPS_STATIC; i++) {
        if (!g_srv.statics[i].used) {
            g_srv.statics[i].used = 1;
            memcpy(g_srv.statics[i].mac, mac, 6);
            g_srv.statics[i].ip = *ip;
            return ARKTCP_ERR_OK;
        }
    }
    return ARKTCP_ERR_MEM;
}

void arktcp_dhcps_stats(arktcp_dhcps_stats_t *out)
{
    if (out != NULL) {
        *out = g_srv.stats;
    }
}

int arktcp_dhcps_leases(arktcp_dhcps_lease_t *entries, int max_entries)
{
    int n = 0;
    uint8_t i;
    uint32_t now = srv_now();

    for (i = 0; i < ARKTCP_CFG_DHCPS_LEASES; i++) {
        dhcps_lease_t *l = &g_srv.leases[i];
        if (lease_expired(l, now)) {
            lease_clear(l);
            continue;
        }
        if (!l->used) {
            continue;
        }
        if (entries != NULL) {
            if (n >= max_entries) {
                n++;
                continue;
            }
            entries[n].used = 1;
            entries[n].bound = l->bound;
            entries[n].declined = l->declined;
            memcpy(entries[n].mac, l->mac, 6);
            entries[n].ip = l->ip;
            entries[n].xid = l->xid;
            entries[n].expires_ms = l->expires_ms;
        }
        n++;
    }
    return n;
}

void arktcp_dhcps_tmr(uint32_t now_ms)
{
    uint8_t i;

    if (!g_srv.running) {
        return;
    }
    for (i = 0; i < ARKTCP_CFG_DHCPS_LEASES; i++) {
        dhcps_lease_t *l = &g_srv.leases[i];
        if (lease_expired(l, now_ms)) {
            lease_clear(l);
        }
    }
}

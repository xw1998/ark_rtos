/**
* @file arktcp_dhcp6s.c
* @brief DHCPv6 服务端实现（RFC 8415）。
*
* 资源：一个 UDP6 PCB（::/547）+ 静态 IA_NA 租约表 + 静态 IA_PD 前缀表，
* 无动态内存。服务端 DUID 为 DUID-LL（网卡 MAC）。
*
* 地址池：addr = pool_prefix(主机位清零) + 序号，序号写入最低位。
* 前缀池：prefix = pd_prefix + 序号 × 2^(128-pd_len)。
*/
#include "arktcp_priv.h"
#include "arktcp_dhcp6s.h"
#include "arktcp_udp6.h"
#include "arktcp_ip6.h"
#include "arktcp_mld.h"

#include <string.h>

#if ARKTCP_CFG_DHCP6S && ARKTCP_CFG_IP6

#define D6S_BUF     ARKTCP_CFG_DHCP6S_BUF
#define D6S_EE_MAX  ARKTCP_CFG_DHCP6S_LEASES

/* 消息类型 */
#define D6S_SOLICIT   1u
#define D6S_ADVERTISE 2u
#define D6S_REQUEST   3u
#define D6S_CONFIRM   4u
#define D6S_RENEW     5u
#define D6S_REBIND    6u
#define D6S_REPLY     7u
#define D6S_RELEASE   8u
#define D6S_DECLINE   9u
#define D6S_INFO_REQ  11u

/* 选项号 */
#define D6S_O_CLIENTID 1u
#define D6S_O_SERVERID 2u
#define D6S_O_IA_NA    3u
#define D6S_O_IAADDR   5u
#define D6S_O_ORO      6u
#define D6S_O_ELAPSED  8u
#define D6S_O_STATUS   13u
#define D6S_O_RAPID    14u
#define D6S_O_DNS      23u
#define D6S_O_IA_PD    25u
#define D6S_O_IAPREFIX 26u

/* 状态码 */
#define D6S_ST_SUCCESS  0u
#define D6S_ST_NOADDRS  2u
#define D6S_ST_NOBIND   3u
#define D6S_ST_NOTONLINK 4u

typedef struct {
    uint8_t has_client;
    uint8_t client_duid[ARKTCP_CFG_DHCP6S_DUID_MAX];
    uint8_t client_duid_len;
    uint8_t has_server;
    uint8_t has_ia_na;
    uint32_t iaid_na;
    uint8_t has_addr;
    arktcp_ip6_addr_t req_addr;
    uint8_t has_ia_pd;
    uint32_t iaid_pd;
    uint8_t has_prefix;
    arktcp_ip6_addr_t req_prefix;
    uint8_t req_prefix_len;
    uint8_t rapid;
} d6s_req_t;

typedef struct {
    uint8_t running;
    uint8_t joined;
    arktcp_netif_t *netif;
    arktcp_udp6_pcb_t *pcb;
    arktcp_dhcp6s_cfg_t cfg;
    arktcp_dhcp6s_stats_t stats;
    arktcp_dhcp6s_lease_t leases[ARKTCP_CFG_DHCP6S_LEASES];
    uint8_t out[D6S_BUF];
} d6s_t;

static d6s_t g_d6s;

/* ---------------------------------------------------------------- */
/* 工具                                                              */
/* ---------------------------------------------------------------- */
static uint32_t d6s_now(void)
{
    return arktcp_port_now_ms();
}

static int d6s_reached(uint32_t now, uint32_t when)
{
    return (int32_t)(now - when) >= 0;
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static int addr_eq(const arktcp_ip6_addr_t *a, const arktcp_ip6_addr_t *b)
{
    return arktcp_ip6_addr_eq(a, b) ? 1 : 0;
}

/* a += v << shift（大端序无符号加法） */
static void addr_add_bits(uint8_t a[16], uint32_t v, uint8_t shift)
{
    uint8_t i;

    if (shift >= 128u) {
        return;
    }
    for (i = 0; i < 32u; i++) {
        if ((v & (1u << i)) != 0u) {
            uint16_t pos = (uint16_t)(shift + i);

            while (pos < 128u) {
                uint8_t byte = (uint8_t)(15u - pos / 8u);
                uint8_t mask = (uint8_t)(1u << (pos % 8u));
                if ((a[byte] & mask) != 0u) {
                    a[byte] &= (uint8_t)~mask;
                    pos++;
                } else {
                    a[byte] |= mask;
                    break;
                }
            }
        }
    }
}

/* 前缀 + 序号 → 地址/前缀 */
static void pool_make(arktcp_ip6_addr_t *out,
                      const arktcp_ip6_addr_t *base, uint8_t plen,
                      uint32_t idx, uint8_t shift)
{
    uint8_t i;

    *out = *base;
    for (i = 0; i < 16u; i++) {
        uint8_t bits = (uint8_t)(i * 8u);
        if (bits >= plen) {
            out->b[i] = 0u;
        } else if ((uint16_t)bits + 8u > plen) {
            out->b[i] &= (uint8_t)(0xFF00u >> (plen - bits));
        }
    }
    addr_add_bits(out->b, idx, shift);
}

/* 判断地址是否落在前缀内，返回主机号（超过 32 位按低 32 位截断） */
static int pool_index_of(const arktcp_ip6_addr_t *base, uint8_t plen,
                         const arktcp_ip6_addr_t *addr, uint32_t *idx,
                         uint8_t shift)
{
    arktcp_ip6_addr_t masked;
    uint8_t i;

    pool_make(&masked, base, plen, 0u, 0u);
    for (i = 0; i < 16u; i++) {
        uint8_t bits = (uint8_t)(i * 8u);
        uint8_t keep = 0xFFu;

        if (bits >= plen) {
            keep = 0u;
        } else if ((uint16_t)bits + 8u > plen) {
            keep = (uint8_t)(0xFFu << (8u - (plen - bits)));
        }
        if ((addr->b[i] & keep) != masked.b[i]) {
            return 0;
        }
    }
    if (idx != NULL) {
        uint32_t value = 0u;
        int bit;

        for (bit = 0; bit < 32; bit++) {
            uint16_t pos = (uint16_t)(shift + (uint16_t)bit);
            uint8_t byte;

            if (pos >= 128u) {
                break;
            }
            byte = (uint8_t)(15u - pos / 8u);
            if ((addr->b[byte] & (uint8_t)(1u << (pos % 8u))) != 0u) {
                value |= (1u << bit);
            }
        }
        *idx = value;
    }
    return 1;
}

static uint8_t srv_duid_len(void)
{
    return 10u;
}

static void srv_duid(uint8_t *out)
{
    /* DUID-LL: type 3, hw type 1 (Ethernet), MAC */
    out[0] = 0x00u;
    out[1] = 0x03u;
    out[2] = 0x00u;
    out[3] = 0x01u;
    if (g_d6s.netif != NULL) {
        memcpy(&out[4], g_d6s.netif->hwaddr, 6u);
    } else {
        memset(&out[4], 0, 6u);
    }
}

static void lease_clear(arktcp_dhcp6s_lease_t *l)
{
    memset(l, 0, sizeof(*l));
}

static int lease_expired(const arktcp_dhcp6s_lease_t *l, uint32_t now)
{
    return l->used && d6s_reached(now, l->expires_ms);
}

static arktcp_dhcp6s_lease_t *lease_find(const uint8_t *duid, uint8_t len,
                                         uint32_t now)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_DHCP6S_LEASES; i++) {
        arktcp_dhcp6s_lease_t *l = &g_d6s.leases[i];
        if (lease_expired(l, now)) {
            lease_clear(l);
            continue;
        }
        if (l->used && l->duid_len == len && memcmp(l->duid, duid, len) == 0) {
            return l;
        }
    }
    return NULL;
}

static arktcp_dhcp6s_lease_t *lease_new(const uint8_t *duid, uint8_t len)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_DHCP6S_LEASES; i++) {
        if (!g_d6s.leases[i].used) {
            arktcp_dhcp6s_lease_t *l = &g_d6s.leases[i];
            lease_clear(l);
            l->used = 1u;
            l->duid_len = len;
            memcpy(l->duid, duid, len);
            return l;
        }
    }
    return NULL;
}

/* ---------------------------------------------------------------- */
/* 地址/前缀分配                                                     */
/* ---------------------------------------------------------------- */
static int lease_addr_taken(const arktcp_dhcp6s_lease_t *self,
                            const arktcp_ip6_addr_t *addr, uint32_t now)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_DHCP6S_LEASES; i++) {
        const arktcp_dhcp6s_lease_t *l = &g_d6s.leases[i];
        if (l == self || !l->used || l->declined || !l->has_addr) {
            continue;
        }
        if (lease_expired(l, now)) {
            continue;
        }
        if (addr_eq(&l->addr, addr)) {
            return 1;
        }
    }
    return 0;
}

static int lease_prefix_taken(const arktcp_dhcp6s_lease_t *self,
                              const arktcp_ip6_addr_t *pfx, uint32_t now)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_DHCP6S_LEASES; i++) {
        const arktcp_dhcp6s_lease_t *l = &g_d6s.leases[i];
        if (l == self || !l->used || l->declined || !l->has_pd) {
            continue;
        }
        if (lease_expired(l, now)) {
            continue;
        }
        if (addr_eq(&l->prefix, pfx)) {
            return 1;
        }
    }
    return 0;
}

static int assign_addr(arktcp_dhcp6s_lease_t *l, const arktcp_ip6_addr_t *want,
                       uint32_t now)
{
    uint32_t idx;
    uint32_t n;

    if (l->has_addr && l->bound == 0u) {
        /* ADVERTISE 后再次请求：保持同一地址 */
        return 1;
    }
    if (l->has_addr) {
        return 0;
    }
    if (want != NULL && pool_index_of(&g_d6s.cfg.pool_prefix,
                                      g_d6s.cfg.pool_len, want, &idx, 0u) &&
        idx < g_d6s.cfg.pool_size) {
        arktcp_ip6_addr_t cand;
        pool_make(&cand, &g_d6s.cfg.pool_prefix, g_d6s.cfg.pool_len, idx, 0u);
        if (addr_eq(&cand, want) &&
            !lease_addr_taken(l, &cand, now)) {
            l->addr = cand;
            l->has_addr = 1u;
            return 1;
        }
    }
    for (n = 0; n < g_d6s.cfg.pool_size; n++) {
        arktcp_ip6_addr_t cand;
        pool_make(&cand, &g_d6s.cfg.pool_prefix, g_d6s.cfg.pool_len, n, 0u);
        if (!lease_addr_taken(l, &cand, now)) {
            l->addr = cand;
            l->has_addr = 1u;
            return 1;
        }
    }
    return 0;
}

static int assign_prefix(arktcp_dhcp6s_lease_t *l, const arktcp_ip6_addr_t *want,
                         uint8_t want_len, uint32_t now)
{
    uint32_t n;

    if (l->has_pd) {
        return 1;
    }
    if (want != NULL && want_len == g_d6s.cfg.pd_len) {
        uint32_t idx;
        uint8_t pshift = (uint8_t)(128u - g_d6s.cfg.pd_len);

        if (pool_index_of(&g_d6s.cfg.pd_prefix, g_d6s.cfg.pd_len, want,
                          &idx, pshift) && idx < g_d6s.cfg.pd_size) {
            arktcp_ip6_addr_t cand;
            pool_make(&cand, &g_d6s.cfg.pd_prefix, g_d6s.cfg.pd_len, idx,
                      pshift);
            if (addr_eq(&cand, want) && !lease_prefix_taken(l, &cand, now)) {
                l->prefix = cand;
                l->prefix_len = g_d6s.cfg.pd_len;
                l->has_pd = 1u;
                return 1;
            }
        }
    }
    for (n = 0; n < g_d6s.cfg.pd_size; n++) {
        arktcp_ip6_addr_t cand;
        pool_make(&cand, &g_d6s.cfg.pd_prefix, g_d6s.cfg.pd_len, n,
                  (uint8_t)(128u - g_d6s.cfg.pd_len));
        if (!lease_prefix_taken(l, &cand, now)) {
            l->prefix = cand;
            l->prefix_len = g_d6s.cfg.pd_len;
            l->has_pd = 1u;
            return 1;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* 报文解析                                                          */
/* ---------------------------------------------------------------- */
#define D6S_IA_TOP 0u
#define D6S_IA_NA  1u
#define D6S_IA_PD  2u

static void scan_opts(const uint8_t *b, uint16_t len, uint16_t start,
                      d6s_req_t *out, uint8_t kind)
{
    uint16_t i = start;

    while ((uint16_t)(i + 4u) <= len) {
        uint16_t code = (uint16_t)(((uint16_t)b[i] << 8) | b[i + 1u]);
        uint16_t olen = (uint16_t)(((uint16_t)b[i + 2u] << 8) | b[i + 3u]);
        const uint8_t *v = &b[i + 4u];

        i = (uint16_t)(i + 4u);
        if ((uint16_t)(i + olen) > len) {
            break;
        }
        switch (code) {
        case D6S_O_CLIENTID:
            if (kind == D6S_IA_TOP && olen <= sizeof(out->client_duid)) {
                memcpy(out->client_duid, v, olen);
                out->client_duid_len = (uint8_t)olen;
                out->has_client = 1u;
            }
            break;
        case D6S_O_SERVERID:
            if (kind == D6S_IA_TOP) {
                out->has_server = 1u;
            }
            break;
        case D6S_O_IA_NA:
            if (kind == D6S_IA_TOP && olen >= 12u) {
                out->has_ia_na = 1u;
                out->iaid_na = rd32(v);
                if (olen > 12u) {
                    scan_opts(v, olen, 12u, out, D6S_IA_NA);
                }
            }
            break;
        case D6S_O_IAADDR:
            if (kind == D6S_IA_NA && olen >= 24u && !out->has_addr) {
                memcpy(out->req_addr.b, v, 16u);
                out->has_addr = 1u;
            }
            break;
        case D6S_O_IA_PD:
            if (kind == D6S_IA_TOP && olen >= 12u) {
                out->has_ia_pd = 1u;
                out->iaid_pd = rd32(v);
                if (olen > 12u) {
                    scan_opts(v, olen, 12u, out, D6S_IA_PD);
                }
            }
            break;
        case D6S_O_IAPREFIX:
            if (kind == D6S_IA_PD && olen >= 25u && !out->has_prefix) {
                out->req_prefix_len = v[8];
                memcpy(out->req_prefix.b, &v[9], 16u);
                out->has_prefix = 1u;
            }
            break;
        case D6S_O_RAPID:
            if (kind == D6S_IA_TOP) {
                out->rapid = 1u;
            }
            break;
        default:
            break;
        }
        i = (uint16_t)(i + olen);
    }
}

/* ---------------------------------------------------------------- */
/* 报文构造                                                          */
/* ---------------------------------------------------------------- */
static uint16_t put_opt(uint8_t *b, uint16_t pos, uint16_t code,
                        const uint8_t *val, uint16_t len)
{
    b[pos] = (uint8_t)(code >> 8);
    b[pos + 1u] = (uint8_t)(code & 0xFFu);
    b[pos + 2u] = (uint8_t)(len >> 8);
    b[pos + 3u] = (uint8_t)(len & 0xFFu);
    pos = (uint16_t)(pos + 4u);
    if (len > 0u && val != NULL) {
        memcpy(&b[pos], val, len);
        pos = (uint16_t)(pos + len);
    }
    return pos;
}

static uint16_t put_u16(uint8_t *b, uint16_t pos, uint16_t code, uint16_t v)
{
    uint8_t buf[2];
    buf[0] = (uint8_t)(v >> 8);
    buf[1] = (uint8_t)(v & 0xFFu);
    return put_opt(b, pos, code, buf, 2u);
}

static uint16_t put_status(uint8_t *b, uint16_t pos, uint16_t st)
{
    return put_u16(b, pos, (uint16_t)D6S_O_STATUS, st);
}

static uint16_t put_ia_na(uint8_t *b, uint16_t pos, uint32_t iaid,
                          uint32_t t1, uint32_t t2,
                          const arktcp_dhcp6s_lease_t *l, uint16_t status)
{
    uint16_t opt = pos;
    uint16_t p = (uint16_t)(pos + 4u);

    wr32(&b[p], iaid);
    wr32(&b[p + 4u], t1);
    wr32(&b[p + 8u], t2);
    p = (uint16_t)(p + 12u);
    if (l != NULL && l->has_addr) {
        uint8_t sub[24];
        memcpy(sub, l->addr.b, 16u);
        wr32(&sub[16], g_d6s.cfg.preferred_s);
        wr32(&sub[20], g_d6s.cfg.valid_s);
        p = put_opt(b, p, (uint16_t)D6S_O_IAADDR, sub, 24u);
    }
    if (status != D6S_ST_SUCCESS) {
        p = put_status(b, p, status);
    }
    b[opt] = (uint8_t)(D6S_O_IA_NA >> 8);
    b[opt + 1u] = (uint8_t)(D6S_O_IA_NA & 0xFFu);
    b[opt + 2u] = (uint8_t)((p - opt - 4u) >> 8);
    b[opt + 3u] = (uint8_t)((p - opt - 4u) & 0xFFu);
    return p;
}

static uint16_t put_ia_pd(uint8_t *b, uint16_t pos, uint32_t iaid,
                          uint32_t t1, uint32_t t2,
                          const arktcp_dhcp6s_lease_t *l, uint16_t status)
{
    uint16_t opt = pos;
    uint16_t p = (uint16_t)(pos + 4u);

    wr32(&b[p], iaid);
    wr32(&b[p + 4u], t1);
    wr32(&b[p + 8u], t2);
    p = (uint16_t)(p + 12u);
    if (l != NULL && l->has_pd) {
        uint8_t sub[25];
        wr32(&sub[0], g_d6s.cfg.preferred_s);
        wr32(&sub[4], g_d6s.cfg.valid_s);
        sub[8] = l->prefix_len;
        memcpy(&sub[9], l->prefix.b, 16u);
        p = put_opt(b, p, (uint16_t)D6S_O_IAPREFIX, sub, 25u);
    }
    if (status != D6S_ST_SUCCESS) {
        p = put_status(b, p, status);
    }
    b[opt] = (uint8_t)(D6S_O_IA_PD >> 8);
    b[opt + 1u] = (uint8_t)(D6S_O_IA_PD & 0xFFu);
    b[opt + 2u] = (uint8_t)((p - opt - 4u) >> 8);
    b[opt + 3u] = (uint8_t)((p - opt - 4u) & 0xFFu);
    return p;
}

static uint16_t build_msg(uint8_t type, uint32_t xid, const d6s_req_t *req,
                          const arktcp_dhcp6s_lease_t *l,
                          uint16_t na_status, uint16_t pd_status,
                          int with_config)
{
    uint8_t *b = g_d6s.out;
    uint8_t duid[16];
    uint16_t p = 0u;
    uint32_t t1 = g_d6s.cfg.preferred_s / 2u;
    uint32_t t2 = (g_d6s.cfg.preferred_s * 8u) / 10u;

    b[p++] = type;
    b[p++] = (uint8_t)(xid >> 16);
    b[p++] = (uint8_t)(xid >> 8);
    b[p++] = (uint8_t)xid;
    if (req->has_client) {
        p = put_opt(b, p, (uint16_t)D6S_O_CLIENTID, req->client_duid,
                    req->client_duid_len);
    }
    srv_duid(duid);
    p = put_opt(b, p, (uint16_t)D6S_O_SERVERID, duid, srv_duid_len());
    if (type == D6S_ADVERTISE || type == D6S_REPLY) {
        if (req->has_ia_na) {
            p = put_ia_na(b, p, req->iaid_na, t1, t2, l, na_status);
        }
        if (req->has_ia_pd && g_d6s.cfg.pd_size > 0u) {
            p = put_ia_pd(b, p, req->iaid_pd, t1, t2, l, pd_status);
        }
    }
    if (with_config && g_d6s.cfg.dns_count > 0u) {
        uint8_t dns[D6S_BUF];
        uint16_t dl = 0u;
        uint8_t i;

        for (i = 0; i < g_d6s.cfg.dns_count; i++) {
            if ((uint16_t)(dl + 16u) > sizeof(dns)) {
                break;
            }
            memcpy(&dns[dl], g_d6s.cfg.dns[i].b, 16u);
            dl = (uint16_t)(dl + 16u);
        }
        p = put_opt(b, p, (uint16_t)D6S_O_DNS, dns, dl);
    }
    if (type == D6S_REPLY && req->rapid && g_d6s.cfg.rapid_commit) {
        p = put_opt(b, p, (uint16_t)D6S_O_RAPID, NULL, 0u);
    }
    return p;
}

static void send_msg(const arktcp_ip6_addr_t *dst, const arktcp_ip6_addr_t *src,
                     uint16_t len)
{
    static const arktcp_ip6_addr_t all_servers = {
        { 0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x01, 0x00, 0x02 }
    };
    const arktcp_ip6_addr_t *to = dst;

    if (g_d6s.pcb == NULL) {
        return;
    }
    if (to == NULL || arktcp_ip6_addr_is_unspecified(to)) {
        to = &all_servers;
    }
    (void)arktcp_udp6_sendto_hoplimit(g_d6s.pcb, g_d6s.out, len, to,
                                      (uint16_t)ARKTCP_DHCP6S_CLIENT_PORT,
                                      src, 1u);
}

/* ---------------------------------------------------------------- */
/* 消息处理                                                          */
/* ---------------------------------------------------------------- */
static void release_pd_and_addr(arktcp_dhcp6s_lease_t *l)
{
    if (l != NULL) {
        lease_clear(l);
    }
}

static void do_solicit(const d6s_req_t *req, uint32_t xid,
                       const arktcp_ip6_addr_t *src, uint32_t now)
{
    arktcp_dhcp6s_lease_t *l;
    uint16_t na_status = D6S_ST_SUCCESS;
    uint16_t pd_status = D6S_ST_SUCCESS;
    uint8_t rapid = (uint8_t)(req->rapid && g_d6s.cfg.rapid_commit);

    g_d6s.stats.solicits++;
    l = lease_find(req->client_duid, req->client_duid_len, now);
    if (l == NULL) {
        l = lease_new(req->client_duid, req->client_duid_len);
    }
    if (l == NULL) {
        g_d6s.stats.drops++;
        return;
    }
    l->iaid = req->iaid_na;
    l->expires_ms = now + g_d6s.cfg.valid_s * 1000u;
    if (!g_d6s.cfg.stateless && g_d6s.cfg.pool_size > 0u) {
        if (!assign_addr(l, NULL, now)) {
            na_status = D6S_ST_NOADDRS;
        }
    } else {
        l->has_addr = 0u;
    }
    if (g_d6s.cfg.pd_size > 0u && !g_d6s.cfg.stateless) {
        if (!assign_prefix(l, NULL, 0u, now)) {
            pd_status = D6S_ST_NOADDRS;
        }
    } else {
        l->has_pd = 0u;
    }
    l->bound = rapid;
    if (rapid) {
        g_d6s.stats.replies++;
        send_msg(src, NULL, build_msg(D6S_REPLY, xid, req, l, na_status,
                                      pd_status, 1));
    } else {
        g_d6s.stats.advertises++;
        send_msg(src, NULL, build_msg(D6S_ADVERTISE, xid, req, l, na_status,
                                      pd_status, 1));
    }
}

static void do_request(const d6s_req_t *req, uint32_t xid,
                       const arktcp_ip6_addr_t *src, uint32_t now,
                       uint8_t renewing)
{
    arktcp_dhcp6s_lease_t *l;
    uint16_t na_status = D6S_ST_SUCCESS;
    uint16_t pd_status = D6S_ST_SUCCESS;

    l = lease_find(req->client_duid, req->client_duid_len, now);
    if (l == NULL && g_d6s.cfg.stateless == 0u) {
        l = lease_new(req->client_duid, req->client_duid_len);
    }
    if (l == NULL) {
        g_d6s.stats.replies++;
        send_msg(src, NULL, build_msg(D6S_REPLY, xid, req, NULL,
                                      D6S_ST_NOBIND, D6S_ST_NOBIND, 1));
        return;
    }
    l->iaid = req->iaid_na;
    l->bound = 1u;
    l->declined = 0u;
    l->expires_ms = now + g_d6s.cfg.valid_s * 1000u;
    if (!g_d6s.cfg.stateless && g_d6s.cfg.pool_size > 0u) {
        const arktcp_ip6_addr_t *want =
            (req->has_addr && !renewing) ? &req->req_addr : NULL;
        if (!l->has_addr && !assign_addr(l, want, now)) {
            na_status = D6S_ST_NOADDRS;
        }
    }
    if (g_d6s.cfg.pd_size > 0u && !g_d6s.cfg.stateless) {
        if (!l->has_pd && !assign_prefix(l, NULL, 0u, now)) {
            pd_status = D6S_ST_NOADDRS;
        }
    }
    g_d6s.stats.replies++;
    send_msg(src, NULL, build_msg(D6S_REPLY, xid, req, l, na_status,
                                  pd_status, 1));
}

static void do_confirm(const d6s_req_t *req, uint32_t xid,
                       const arktcp_ip6_addr_t *src)
{
    uint16_t st = D6S_ST_SUCCESS;
    uint16_t len;

    if (!g_d6s.cfg.stateless && req->has_addr) {
        if (!pool_index_of(&g_d6s.cfg.pool_prefix, g_d6s.cfg.pool_len,
                           &req->req_addr, NULL, 0u)) {
            st = D6S_ST_NOTONLINK;
        }
    }
    len = build_msg(D6S_REPLY, xid, req, NULL, 0u, 0u, 0);
    if (st != D6S_ST_SUCCESS) {
        len = put_status(g_d6s.out, len, st);
    }
    g_d6s.stats.replies++;
    send_msg(src, NULL, len);
}

static void do_release(const d6s_req_t *req, uint32_t xid,
                       const arktcp_ip6_addr_t *src, uint32_t now)
{
    arktcp_dhcp6s_lease_t *l = lease_find(req->client_duid,
                                          req->client_duid_len, now);

    g_d6s.stats.releases++;
    release_pd_and_addr(l);
    g_d6s.stats.replies++;
    send_msg(src, NULL, build_msg(D6S_REPLY, xid, req, NULL, 0u, 0u, 1));
}

static void do_decline(const d6s_req_t *req, uint32_t xid,
                       const arktcp_ip6_addr_t *src, uint32_t now)
{
    arktcp_dhcp6s_lease_t *l = lease_find(req->client_duid,
                                          req->client_duid_len, now);

    g_d6s.stats.declines++;
    if (l != NULL) {
        l->bound = 0u;
        l->declined = 1u;
        l->has_addr = 0u;
        l->has_pd = 0u;
        l->expires_ms = now + ARKTCP_CFG_DHCP6S_DECLINE_HOLD_MS;
    }
    g_d6s.stats.replies++;
    send_msg(src, NULL, build_msg(D6S_REPLY, xid, req, NULL, 0u, 0u, 1));
}

static void do_inform(const d6s_req_t *req, uint32_t xid,
                      const arktcp_ip6_addr_t *src)
{
    g_d6s.stats.informs++;
    g_d6s.stats.replies++;
    send_msg(src, NULL, build_msg(D6S_REPLY, xid, req, NULL, 0u, 0u, 1));
}

static void handle_msg(const uint8_t *b, uint16_t len,
                       const arktcp_ip6_addr_t *src, uint32_t now)
{
    d6s_req_t req;
    uint8_t type;
    uint32_t xid;

    if (len < 4u) {
        g_d6s.stats.drops++;
        return;
    }
    memset(&req, 0, sizeof(req));
    type = b[0];
    xid = ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
    scan_opts(b, len, 4u, &req, D6S_IA_TOP);
    if (!req.has_client) {
        g_d6s.stats.drops++;
        return;
    }
    switch (type) {
    case D6S_SOLICIT:
        do_solicit(&req, xid, src, now);
        break;
    case D6S_REQUEST:
        g_d6s.stats.requests++;
        do_request(&req, xid, src, now, 0u);
        break;
    case D6S_RENEW:
        g_d6s.stats.renews++;
        do_request(&req, xid, src, now, 1u);
        break;
    case D6S_REBIND:
        g_d6s.stats.rebinds++;
        do_request(&req, xid, src, now, 1u);
        break;
    case D6S_CONFIRM:
        g_d6s.stats.confirms++;
        do_confirm(&req, xid, src);
        break;
    case D6S_RELEASE:
        do_release(&req, xid, src, now);
        break;
    case D6S_DECLINE:
        do_decline(&req, xid, src, now);
        break;
    case D6S_INFO_REQ:
        do_inform(&req, xid, src);
        break;
    default:
        g_d6s.stats.drops++;
        break;
    }
}

static void d6s_udp_recv(void *arg, arktcp_udp6_pcb_t *pcb, arktcp_pbuf_t *p,
                         const arktcp_ip6_addr_t *src, uint16_t port)
{
    uint8_t buf[D6S_BUF];
    uint16_t len;

    (void)arg;
    (void)pcb;
    (void)port;
    if (!g_d6s.running || p == NULL) {
        arktcp_pbuf_free(p);
        return;
    }
    if (p->tot_len < 4u || p->tot_len > sizeof(buf)) {
        g_d6s.stats.drops++;
        arktcp_pbuf_free(p);
        return;
    }
    len = arktcp_pbuf_copy_partial(p, buf, p->tot_len, 0);
    arktcp_pbuf_free(p);
    if (len < 4u) {
        g_d6s.stats.drops++;
        return;
    }
    handle_msg(buf, len, src, d6s_now());
}

/* ---------------------------------------------------------------- */
/* 生命周期                                                          */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_dhcp6s_init(void)
{
    memset(&g_d6s, 0, sizeof(g_d6s));
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_dhcp6s_start(arktcp_netif_t *netif,
                                 const arktcp_dhcp6s_cfg_t *cfg)
{
    static const arktcp_ip6_addr_t any = {
        { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }
    };

    if (netif == NULL || cfg == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (cfg->pool_len > 127u || cfg->pd_len > 127u) {
        return ARKTCP_ERR_VAL;
    }
    if (!cfg->stateless && arktcp_ip6_addr_is_unspecified(&cfg->pool_prefix) &&
        cfg->pool_size == 0u) {
        return ARKTCP_ERR_VAL;
    }
    arktcp_dhcp6s_stop();

    g_d6s.cfg = *cfg;
    if (g_d6s.cfg.pool_len == 0u) {
        g_d6s.cfg.pool_len = 64u;
    }
    if (g_d6s.cfg.pd_len == 0u) {
        g_d6s.cfg.pd_len = 56u;
    }
    if (g_d6s.cfg.pool_size == 0u) {
        g_d6s.cfg.pool_size = (uint8_t)ARKTCP_CFG_DHCP6S_LEASES;
    }
    if (g_d6s.cfg.pd_size == 0u) {
        g_d6s.cfg.pd_size = (uint8_t)ARKTCP_CFG_DHCP6S_PD_LEASES;
    }
    if (g_d6s.cfg.pool_size > ARKTCP_CFG_DHCP6S_LEASES) {
        g_d6s.cfg.pool_size = (uint8_t)ARKTCP_CFG_DHCP6S_LEASES;
    }
    if (g_d6s.cfg.pd_size > ARKTCP_CFG_DHCP6S_PD_LEASES) {
        g_d6s.cfg.pd_size = (uint8_t)ARKTCP_CFG_DHCP6S_PD_LEASES;
    }
    if (g_d6s.cfg.preferred_s == 0u) {
        g_d6s.cfg.preferred_s = 3600u;
    }
    if (g_d6s.cfg.valid_s == 0u) {
        g_d6s.cfg.valid_s = 7200u;
    }
    if (g_d6s.cfg.dns_count > ARKTCP_CFG_DNS_MAX_SERVERS) {
        g_d6s.cfg.dns_count = ARKTCP_CFG_DNS_MAX_SERVERS;
    }
    g_d6s.netif = netif;

    g_d6s.pcb = arktcp_udp6_new();
    if (g_d6s.pcb == NULL) {
        g_d6s.netif = NULL;
        return ARKTCP_ERR_MEM;
    }
    if (arktcp_udp6_bind(g_d6s.pcb, &any,
                         (uint16_t)ARKTCP_DHCP6S_PORT) != ARKTCP_ERR_OK) {
        arktcp_udp6_remove(g_d6s.pcb);
        g_d6s.pcb = NULL;
        g_d6s.netif = NULL;
        return ARKTCP_ERR_USE;
    }
    arktcp_udp6_recv(g_d6s.pcb, d6s_udp_recv, NULL);
#if ARKTCP_CFG_MLD
    {
        static const arktcp_ip6_addr_t all_dhcp_servers = {
            { 0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x01, 0x00, 0x02 }
        };
        if (arktcp_mld_join(netif, &all_dhcp_servers) == ARKTCP_ERR_OK) {
            g_d6s.joined = 1u;
        }
    }
#endif
    g_d6s.running = 1u;
    return ARKTCP_ERR_OK;
}

void arktcp_dhcp6s_stop(void)
{
#if ARKTCP_CFG_MLD
    if (g_d6s.joined && g_d6s.netif != NULL) {
        static const arktcp_ip6_addr_t all_dhcp_servers = {
            { 0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x01, 0x00, 0x02 }
        };
        (void)arktcp_mld_leave(g_d6s.netif, &all_dhcp_servers);
        g_d6s.joined = 0u;
    }
#endif
    if (g_d6s.pcb != NULL) {
        arktcp_udp6_remove(g_d6s.pcb);
        g_d6s.pcb = NULL;
    }
    g_d6s.running = 0u;
    g_d6s.netif = NULL;
    memset(g_d6s.leases, 0, sizeof(g_d6s.leases));
    memset(&g_d6s.stats, 0, sizeof(g_d6s.stats));
    memset(&g_d6s.cfg, 0, sizeof(g_d6s.cfg));
}

int arktcp_dhcp6s_running(void)
{
    return g_d6s.running ? 1 : 0;
}

void arktcp_dhcp6s_stats(arktcp_dhcp6s_stats_t *out)
{
    if (out != NULL) {
        *out = g_d6s.stats;
    }
}

int arktcp_dhcp6s_leases(arktcp_dhcp6s_lease_t *entries, int max_entries)
{
    uint8_t i;
    int n = 0;
    uint32_t now = d6s_now();

    for (i = 0; i < ARKTCP_CFG_DHCP6S_LEASES; i++) {
        arktcp_dhcp6s_lease_t *l = &g_d6s.leases[i];
        if (lease_expired(l, now)) {
            lease_clear(l);
        }
        if (!l->used) {
            continue;
        }
        if (entries != NULL) {
            if (n >= max_entries) {
                n++;
                continue;
            }
            entries[n] = *l;
        }
        n++;
    }
    return n;
}

arktcp_err_t arktcp_dhcp6s_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                 const arktcp_ip6_addr_t *src)
{
    uint8_t buf[D6S_BUF];
    uint16_t len;

    if (p == NULL || src == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (!g_d6s.running || netif != g_d6s.netif) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < 4u || p->tot_len > sizeof(buf)) {
        g_d6s.stats.drops++;
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    len = arktcp_pbuf_copy_partial(p, buf, p->tot_len, 0);
    arktcp_pbuf_free(p);
    handle_msg(buf, len, src, d6s_now());
    return ARKTCP_ERR_OK;
}

void arktcp_dhcp6s_tmr(uint32_t now_ms)
{
    uint8_t i;

    if (!g_d6s.running) {
        return;
    }
    for (i = 0; i < ARKTCP_CFG_DHCP6S_LEASES; i++) {
        if (lease_expired(&g_d6s.leases[i], now_ms)) {
            lease_clear(&g_d6s.leases[i]);
        }
    }
}

#endif /* ARKTCP_CFG_DHCP6S && ARKTCP_CFG_IP6 */

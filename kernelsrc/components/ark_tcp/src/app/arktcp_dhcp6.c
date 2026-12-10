/**
* @file arktcp_dhcp6.c
* @brief DHCPv6 客户端实现（RFC 8415）。
*
* 状态迁移：
*   INIT --start--> SOLICITING --ADVERTISE--> REQUESTING --REPLY--> BOUND
*   SOLICITING --REPLY(Rapid Commit)--> BOUND
*   BOUND --T1--> RENEWING --T2--> REBINDING --REPLY--> BOUND
*   BOUND/RENEW/REBIND --valid 到期--> SOLICITING
*   任意 --release--> RELEASING --REPLY--> OFF
*
* 资源：每个 netif 一个静态上下文 + 一个 UDP6 PCB（端口 546）。
*/
#include "arktcp_priv.h"
#include "arktcp_dhcp6.h"
#include "arktcp_udp6.h"
#include "arktcp_ip6.h"

#include <string.h>

#if ARKTCP_CFG_DHCP6 && ARKTCP_CFG_IP6

#define DHCP6_CLIENT_PORT 546u
#define DHCP6_SERVER_PORT 547u
#define DHCP6_BUF         256u

/* 消息类型 */
#define DH6_SOLICIT   1u
#define DH6_ADVERTISE 2u
#define DH6_REQUEST   3u
#define DH6_CONFIRM   4u
#define DH6_RENEW     5u
#define DH6_REBIND    6u
#define DH6_REPLY     7u
#define DH6_RELEASE   8u
#define DH6_DECLINE   9u
#define DH6_INFO_REQ  11u

/* 选项号 */
#define O6_CLIENTID    1u
#define O6_SERVERID    2u
#define O6_IA_NA       3u
#define O6_IAADDR      5u
#define O6_ORO         6u
#define O6_PREFERENCE  7u
#define O6_ELAPSED     8u
#define O6_STATUS      13u
#define O6_IA_PD       25u
#define O6_IAPREFIX    26u
#define O6_RAPID       14u
#define O6_DNS_SERVERS 23u
#define O6_SOL_MAX_RT  82u
#define O6_INF_MAX_RT  83u

/* 状态码 */
#define D6_ST_SUCCESS     0u
#define D6_ST_NOADDRS     2u
#define D6_ST_NOBINDING   3u
#define D6_ST_NOTONLINK   4u

/* 默认定时器（毫秒，RFC 8415 21.4 的取值） */
#define DH6_SOL_TIMEOUT 1000u
#define DH6_SOL_MAX_RT  120000u
#define DH6_REQ_TIMEOUT 1000u
#define DH6_REQ_MAX_RT  30000u
#define DH6_REN_TIMEOUT 10000u
#define DH6_REN_MAX_RT  600000u
#define DH6_INF_TIMEOUT 1000u
#define DH6_INF_MAX_RT  120000u
#define DH6_REL_MAX_RC  3u

typedef struct {
    uint8_t used;
    arktcp_netif_t *netif;
    arktcp_udp6_pcb_t *pcb;
    arktcp_dhcp6_state_t state;
    arktcp_dhcp6_cb_t cb;
    void *cb_arg;

    uint32_t xid;            /**< 24 位事务 ID */
    uint32_t iaid;           /**< IA_NA 的 IAID */
    uint32_t iaid_pd;        /**< IA_PD 的 IAID */
    uint32_t rt_ms;
    uint32_t max_rt_ms;
    uint32_t next_tx_ms;
    uint8_t retries;
    uint8_t release_rc;

    uint8_t have_server;
    arktcp_ip6_addr_t server;        /**< 服务器链路本地地址 */
    uint8_t server_duid[64];
    uint8_t server_duid_len;

    arktcp_dhcp6_lease_t lease;
    uint32_t t_bound_ms;

    uint8_t tx_buf[DHCP6_BUF];
} dhcp6_client_t;

static dhcp6_client_t g_dhcp6[ARKTCP_CFG_MAX_NETIF];

/* ---------------------------------------------------------------- */
/* 工具                                                              */
/* ---------------------------------------------------------------- */
static dhcp6_client_t *dhcp6_client(arktcp_netif_t *netif, int create)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MAX_NETIF; i++) {
        if (g_dhcp6[i].used && g_dhcp6[i].netif == netif) {
            return &g_dhcp6[i];
        }
    }
    if (!create) {
        return NULL;
    }
    for (i = 0; i < ARKTCP_CFG_MAX_NETIF; i++) {
        if (!g_dhcp6[i].used) {
            memset(&g_dhcp6[i], 0, sizeof(g_dhcp6[i]));
            g_dhcp6[i].used = 1u;
            g_dhcp6[i].netif = netif;
            g_dhcp6[i].state = ARKTCP_DHCP6_INIT;
            return &g_dhcp6[i];
        }
    }
    return NULL;
}

static void dhcp6_notify(dhcp6_client_t *c, arktcp_dhcp6_state_t st)
{
    c->state = st;
    if (c->cb != NULL) {
        c->cb(c->netif, st, c->cb_arg);
    }
}

static const arktcp_ip6_addr_t *dhcp6_linklocal(const arktcp_netif_t *netif)
{
    uint8_t i;
    const arktcp_ip6_addr_t *first = NULL;

    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        const arktcp_netif_ip6_t *e = &netif->ip6[i];
        if (e->state != ARKTCP_NETIF_IP6_PREFERRED) {
            continue;
        }
        if (arktcp_ip6_addr_is_linklocal(&e->addr)) {
            return &e->addr;
        }
        if (first == NULL) {
            first = &e->addr;
        }
    }
    return first;
}

static void dhcp6_all_servers(arktcp_ip6_addr_t *out)
{
    static const uint8_t raw[16] = { 0xFF, 0x02, 0, 0, 0, 0, 0, 0,
                                     0, 0, 0, 0, 0x00, 0x01, 0x00, 0x02 };
    memcpy(out->b, raw, 16);
}

static uint32_t dhcp6_rt_next(uint32_t rt, uint32_t max_rt)
{
    uint32_t jitter = rt / 10u;
    uint32_t r = (jitter > 0u) ? (arktcp_rand() % (jitter + 1u)) : 0u;

    rt = rt * 2u + r;
    if (rt > max_rt) {
        rt = max_rt;
    }
    return rt;
}

/* ---------------------------------------------------------------- */
/* 报文构造                                                          */
/* ---------------------------------------------------------------- */
static uint16_t o6_put(uint8_t *b, uint16_t pos, uint16_t code,
                       const uint8_t *val, uint16_t len)
{
    b[pos] = (uint8_t)(code >> 8);
    b[pos + 1] = (uint8_t)(code & 0xFFu);
    b[pos + 2] = (uint8_t)(len >> 8);
    b[pos + 3] = (uint8_t)(len & 0xFFu);
    pos = (uint16_t)(pos + 4u);
    if (len > 0u && val != NULL) {
        memcpy(&b[pos], val, len);
        pos = (uint16_t)(pos + len);
    }
    return pos;
}

static uint16_t o6_put_u16(uint8_t *b, uint16_t pos, uint16_t code,
                           uint16_t v)
{
    uint8_t t[2];
    t[0] = (uint8_t)(v >> 8);
    t[1] = (uint8_t)(v);
    return o6_put(b, pos, code, t, 2);
}

/* 构造 IA_NA 选项，返回新位置。带地址时附带 IAADDR 子选项。 */
static uint16_t o6_ia_na(uint8_t *b, uint16_t pos, dhcp6_client_t *c,
                         int with_addr)
{
    uint16_t opt;
    uint16_t p;

    opt = pos;
    p = (uint16_t)(pos + 4u);
    b[p++] = (uint8_t)(c->iaid >> 24);
    b[p++] = (uint8_t)(c->iaid >> 16);
    b[p++] = (uint8_t)(c->iaid >> 8);
    b[p++] = (uint8_t)(c->iaid);
    b[p++] = 0u; b[p++] = 0u; b[p++] = 0u; b[p++] = 0u;   /* T1 */
    b[p++] = 0u; b[p++] = 0u; b[p++] = 0u; b[p++] = 0u;   /* T2 */
    if (with_addr && c->lease.has_addr) {
        uint8_t v[24];
        memcpy(v, c->lease.addr.b, 16);
        v[16] = (uint8_t)(c->lease.preferred_s >> 24);
        v[17] = (uint8_t)(c->lease.preferred_s >> 16);
        v[18] = (uint8_t)(c->lease.preferred_s >> 8);
        v[19] = (uint8_t)(c->lease.preferred_s);
        v[20] = (uint8_t)(c->lease.valid_s >> 24);
        v[21] = (uint8_t)(c->lease.valid_s >> 16);
        v[22] = (uint8_t)(c->lease.valid_s >> 8);
        v[23] = (uint8_t)(c->lease.valid_s);
        p = o6_put(b, p, O6_IAADDR, v, 24u);
    }
    b[opt] = (uint8_t)(O6_IA_NA >> 8);
    b[opt + 1] = (uint8_t)(O6_IA_NA & 0xFFu);
    b[opt + 2] = (uint8_t)((p - opt - 4u) >> 8);
    b[opt + 3] = (uint8_t)((p - opt - 4u) & 0xFFu);
    return p;
}

/* 构造 IA_PD 选项（前缀委派），返回新位置。带缓存前缀时附带 IAPREFIX。 */
#if ARKTCP_CFG_DHCP6_PD
static uint16_t o6_ia_pd(uint8_t *b, uint16_t pos, dhcp6_client_t *c,
                         int with_prefix)
{
    uint16_t opt;
    uint16_t p;

    opt = pos;
    p = (uint16_t)(pos + 4u);
    b[p++] = (uint8_t)(c->iaid_pd >> 24);
    b[p++] = (uint8_t)(c->iaid_pd >> 16);
    b[p++] = (uint8_t)(c->iaid_pd >> 8);
    b[p++] = (uint8_t)(c->iaid_pd);
    b[p++] = 0u; b[p++] = 0u; b[p++] = 0u; b[p++] = 0u;   /* T1 */
    b[p++] = 0u; b[p++] = 0u; b[p++] = 0u; b[p++] = 0u;   /* T2 */
    if (with_prefix && c->lease.pd.has_prefix) {
        uint8_t v[25];
        v[0] = (uint8_t)(c->lease.pd.preferred_s >> 24);
        v[1] = (uint8_t)(c->lease.pd.preferred_s >> 16);
        v[2] = (uint8_t)(c->lease.pd.preferred_s >> 8);
        v[3] = (uint8_t)(c->lease.pd.preferred_s);
        v[4] = (uint8_t)(c->lease.pd.valid_s >> 24);
        v[5] = (uint8_t)(c->lease.pd.valid_s >> 16);
        v[6] = (uint8_t)(c->lease.pd.valid_s >> 8);
        v[7] = (uint8_t)(c->lease.pd.valid_s);
        v[8] = c->lease.pd.prefix_len;
        memcpy(&v[9], c->lease.pd.prefix.b, 16);
        p = o6_put(b, p, O6_IAPREFIX, v, 25u);
    }
    b[opt] = (uint8_t)(O6_IA_PD >> 8);
    b[opt + 1] = (uint8_t)(O6_IA_PD & 0xFFu);
    b[opt + 2] = (uint8_t)((p - opt - 4u) >> 8);
    b[opt + 3] = (uint8_t)((p - opt - 4u) & 0xFFu);
    return p;
}
#endif /* ARKTCP_CFG_DHCP6_PD */

static uint16_t dhcp6_build(dhcp6_client_t *c, uint8_t msg_type)
{
    uint8_t *b = c->tx_buf;
    uint16_t pos;
    int with_addr = (msg_type == DH6_REQUEST || msg_type == DH6_RENEW ||
                     msg_type == DH6_REBIND || msg_type == DH6_RELEASE ||
                     msg_type == DH6_DECLINE) && c->lease.has_addr;
#if ARKTCP_CFG_DHCP6_PD
    int with_prefix = (msg_type == DH6_REQUEST || msg_type == DH6_RENEW ||
                       msg_type == DH6_REBIND || msg_type == DH6_RELEASE) &&
                      c->lease.pd.has_prefix;
#endif
    static const uint8_t oro[2] = { 0x00, O6_DNS_SERVERS };

    memset(b, 0, DHCP6_BUF);
    b[0] = msg_type;
    b[1] = (uint8_t)(c->xid >> 16);
    b[2] = (uint8_t)(c->xid >> 8);
    b[3] = (uint8_t)(c->xid);
    pos = 4u;

    /* Client ID：DUID-LL（type 3，以太网 1 + MAC） */
    {
        uint8_t duid[10];
        duid[0] = 0x00; duid[1] = 0x03;
        duid[2] = 0x00; duid[3] = 0x01;
        memcpy(&duid[4], c->netif->hwaddr, 6);
        pos = o6_put(b, pos, O6_CLIENTID, duid, 10u);
    }

    if (msg_type != DH6_SOLICIT && msg_type != DH6_INFO_REQ &&
        c->have_server && c->server_duid_len > 0u) {
        pos = o6_put(b, pos, O6_SERVERID, c->server_duid,
                     c->server_duid_len);
    }

    if (msg_type != DH6_INFO_REQ) {
        pos = o6_ia_na(b, pos, c, with_addr);
#if ARKTCP_CFG_DHCP6_PD
        pos = o6_ia_pd(b, pos, c, with_prefix);
#endif
    }

    pos = o6_put(b, pos, O6_ORO, oro, 2u);
    pos = o6_put_u16(b, pos, O6_ELAPSED, 0u);

#if ARKTCP_CFG_DHCP6_RAPID_COMMIT
    if (msg_type == DH6_SOLICIT) {
        pos = o6_put(b, pos, O6_RAPID, NULL, 0u);
    }
#endif

    return pos;
}

static arktcp_err_t dhcp6_send(dhcp6_client_t *c, uint8_t msg_type)
{
    const arktcp_ip6_addr_t *src;
    arktcp_ip6_addr_t dst;
    uint16_t len;
    int unicast;

    src = dhcp6_linklocal(c->netif);
    if (src == NULL) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    unicast = (msg_type == DH6_REQUEST || msg_type == DH6_RENEW ||
               msg_type == DH6_RELEASE || msg_type == DH6_DECLINE) &&
              c->have_server;
    if (unicast) {
        dst = c->server;
    } else {
        dhcp6_all_servers(&dst);
    }
    len = dhcp6_build(c, msg_type);
    return arktcp_udp6_sendto_hoplimit(c->pcb, c->tx_buf, len, &dst,
                                       DHCP6_SERVER_PORT, src, 1u);
}

/* ---------------------------------------------------------------- */
/* 解析                                                              */
/* ---------------------------------------------------------------- */
typedef struct {
    uint8_t type;
    uint8_t server_duid[64];
    uint8_t server_duid_len;
    uint8_t has_server;
    uint8_t preference;
    uint8_t rapid;
    uint16_t status;
    uint8_t has_status;
    uint8_t have_ia;
    uint8_t ia_status;
    uint8_t have_addr;
    arktcp_ip6_addr_t addr;
    uint32_t preferred_s;
    uint32_t valid_s;
    uint32_t t1_s;
    uint32_t t2_s;
    arktcp_ip6_addr_t dns[ARKTCP_CFG_DNS_MAX_SERVERS];
    uint8_t dns_count;
    /* IA_PD / IAPREFIX */
    uint8_t have_ia_pd;
    uint8_t pd_status;
    uint8_t have_prefix;
    arktcp_ip6_addr_t prefix;
    uint8_t prefix_len;
    uint32_t pd_preferred_s;
    uint32_t pd_valid_s;
    uint32_t pd_t1_s;
    uint32_t pd_t2_s;
    uint32_t sol_max_rt_ms;
    uint32_t inf_max_rt_ms;
} dhcp6_parsed_t;

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

#define D6_IA_TOP 0u
#define D6_IA_NA  1u
#define D6_IA_PD  2u

static void dhcp6_scan_opts(const uint8_t *b, uint16_t len, uint16_t start,
                            dhcp6_parsed_t *out, uint8_t ia_kind)
{
    uint16_t i = start;

    while (i + 4u <= len) {
        uint16_t code = (uint16_t)(((uint16_t)b[i] << 8) | b[i + 1]);
        uint16_t olen = (uint16_t)(((uint16_t)b[i + 2] << 8) | b[i + 3]);
        const uint8_t *v = &b[i + 4u];

        i = (uint16_t)(i + 4u);
        if ((uint16_t)(i + olen) > len) {
            break;
        }
        switch (code) {
        case O6_CLIENTID:
            break;
        case O6_SERVERID:
            if (olen <= sizeof(out->server_duid)) {
                memcpy(out->server_duid, v, olen);
                out->server_duid_len = (uint8_t)olen;
                out->has_server = 1u;
            }
            break;
        case O6_IA_NA:
            out->have_ia = 1u;
            if (olen >= 12u) {
                out->t1_s = rd32(&v[4]);
                out->t2_s = rd32(&v[8]);
                if (olen > 12u) {
                    dhcp6_scan_opts(v, olen, 12u, out, D6_IA_NA);
                }
            }
            break;
        case O6_IAADDR:
            if (olen >= 24u) {
                memcpy(out->addr.b, v, 16);
                out->preferred_s = rd32(&v[16]);
                out->valid_s = rd32(&v[20]);
                out->have_addr = 1u;
            }
            break;
        case O6_IA_PD:
            out->have_ia_pd = 1u;
            if (olen >= 12u) {
                out->pd_t1_s = rd32(&v[4]);
                out->pd_t2_s = rd32(&v[8]);
                if (olen > 12u) {
                    dhcp6_scan_opts(v, olen, 12u, out, D6_IA_PD);
                }
            }
            break;
        case O6_IAPREFIX:
            if (olen >= 25u) {
                out->pd_preferred_s = rd32(v);
                out->pd_valid_s = rd32(&v[4]);
                out->prefix_len = v[8];
                memcpy(out->prefix.b, &v[9], 16);
                out->have_prefix = 1u;
            }
            break;
        case O6_STATUS:
            if (olen >= 2u) {
                uint16_t st = (uint16_t)(((uint16_t)v[0] << 8) | v[1]);
                if (ia_kind == D6_IA_NA) {
                    out->ia_status = (uint8_t)st;
                } else if (ia_kind == D6_IA_PD) {
                    out->pd_status = (uint8_t)st;
                } else {
                    out->status = st;
                    out->has_status = 1u;
                }
            }
            break;
        case O6_PREFERENCE:
            if (olen >= 1u) {
                out->preference = v[0];
            }
            break;
        case O6_RAPID:
            out->rapid = 1u;
            break;
        case O6_DNS_SERVERS:
            {
                uint16_t k = 0;
                while ((uint16_t)(k + 16u) <= olen &&
                       out->dns_count < ARKTCP_CFG_DNS_MAX_SERVERS) {
                    memcpy(out->dns[out->dns_count].b, &v[k], 16);
                    out->dns_count++;
                    k = (uint16_t)(k + 16u);
                }
            }
            break;
        case O6_SOL_MAX_RT:
            if (olen >= 4u) {
                out->sol_max_rt_ms = rd32(v) * 1000u;
            }
            break;
        case O6_INF_MAX_RT:
            if (olen >= 4u) {
                out->inf_max_rt_ms = rd32(v) * 1000u;
            }
            break;
        default:
            break;
        }
        i = (uint16_t)(i + olen);
    }
}

/* ---------------------------------------------------------------- */
/* 应用租约                                                          */
/* ---------------------------------------------------------------- */
static void dhcp6_apply_addr(dhcp6_client_t *c, const dhcp6_parsed_t *in)
{
    arktcp_netif_t *n = c->netif;

    if (!in->have_addr) {
        return;
    }
    if (c->lease.has_addr &&
        !arktcp_ip6_addr_eq(&c->lease.addr, &in->addr)) {
        (void)arktcp_netif_ip6_del(n, &c->lease.addr);
        c->lease.has_addr = 0u;
    }
    c->lease.addr = in->addr;
    c->lease.has_addr = 1u;
    c->lease.prefix_len = 128u;
    c->lease.preferred_s = in->preferred_s;
    c->lease.valid_s = in->valid_s;
    c->lease.t1_s = in->t1_s;
    c->lease.t2_s = in->t2_s;
    if (c->lease.t1_s == 0u) {
        c->lease.t1_s = c->lease.valid_s / 2u;
    }
    if (c->lease.t2_s == 0u) {
        c->lease.t2_s = (c->lease.valid_s * 4u) / 5u;
    }
    if (!arktcp_netif_ip6_has(n, &in->addr)) {
        (void)arktcp_netif_ip6_add_dad(n, &in->addr, 128u);
    }
}

#if ARKTCP_CFG_DHCP6_PD
static void dhcp6_apply_pd(dhcp6_client_t *c, const dhcp6_parsed_t *in)
{
    arktcp_dhcp6_pd_t *pd = &c->lease.pd;
    uint8_t i;
    uint8_t host_bits;

    if (!in->have_prefix) {
        return;
    }
    /* 主机位清零（从末尾字节往前），保证前缀语义干净 */
    memcpy(pd->prefix.b, in->prefix.b, 16u);
    host_bits = (uint8_t)(in->prefix_len < 128u ? 128u - in->prefix_len : 0u);
    for (i = 16u; i > 0u && host_bits > 0u; i--) {
        if (host_bits >= 8u) {
            pd->prefix.b[i - 1u] = 0u;
            host_bits = (uint8_t)(host_bits - 8u);
        } else {
            pd->prefix.b[i - 1u] &= (uint8_t)(0xFFu << host_bits);
            host_bits = 0u;
        }
    }
    pd->has_prefix = 1u;
    pd->iaid = c->iaid_pd;
    pd->prefix_len = in->prefix_len;
    pd->preferred_s = in->pd_preferred_s;
    pd->valid_s = in->pd_valid_s;
    pd->t1_s = in->pd_t1_s;
    pd->t2_s = in->pd_t2_s;
    if (pd->t1_s == 0u) {
        pd->t1_s = pd->valid_s / 2u;
    }
    if (pd->t2_s == 0u) {
        pd->t2_s = (pd->valid_s * 4u) / 5u;
    }
}
#endif /* ARKTCP_CFG_DHCP6_PD */

static void dhcp6_apply_reply(dhcp6_client_t *c, const dhcp6_parsed_t *in,
                              uint32_t now)
{
    uint8_t k;

    if (in->has_server && in->server_duid_len > 0u) {
        memcpy(c->server_duid, in->server_duid, in->server_duid_len);
        c->server_duid_len = in->server_duid_len;
        c->have_server = 1u;
        c->lease.has_server_duid = 1u;
        memcpy(c->lease.server_duid, in->server_duid, in->server_duid_len);
        c->lease.server_duid_len = in->server_duid_len;
    }
    for (k = 0; k < in->dns_count; k++) {
        c->lease.dns[k] = in->dns[k];
    }
    c->lease.dns_count = in->dns_count;

    if (c->state == ARKTCP_DHCP6_RELEASING) {
        dhcp6_notify(c, ARKTCP_DHCP6_OFF);
        return;
    }

    dhcp6_apply_addr(c, in);
#if ARKTCP_CFG_DHCP6_PD
    dhcp6_apply_pd(c, in);
#endif
    if (c->state == ARKTCP_DHCP6_INFORMING) {
        dhcp6_notify(c, ARKTCP_DHCP6_OFF);
        return;
    }
    /* NoAddrsAvail / NoBinding：本次失败，回到 INIT 等待下次触发 */
    if (in->have_ia && !in->have_addr &&
        (in->ia_status == D6_ST_NOADDRS || in->ia_status == D6_ST_NOBINDING ||
         in->status == D6_ST_NOADDRS || in->status == D6_ST_NOBINDING)) {
        dhcp6_notify(c, ARKTCP_DHCP6_INIT);
        return;
    }
    if (in->has_status && in->status != D6_ST_SUCCESS &&
        in->status != D6_ST_NOTONLINK) {
        dhcp6_notify(c, ARKTCP_DHCP6_INIT);
        return;
    }
    if (!c->lease.has_addr
#if ARKTCP_CFG_DHCP6_PD
        && !c->lease.pd.has_prefix
#endif
       ) {
        dhcp6_notify(c, ARKTCP_DHCP6_INIT);
        return;
    }
    c->t_bound_ms = now;
    c->retries = 0u;
    c->rt_ms = ARKTCP_CFG_DHCP6_TIMEOUT_MS;
    dhcp6_notify(c, ARKTCP_DHCP6_BOUND);
}

/* ---------------------------------------------------------------- */
/* UDP 回调                                                          */
/* ---------------------------------------------------------------- */
static void dhcp6_udp_recv(void *arg, arktcp_udp6_pcb_t *pcb,
                           arktcp_pbuf_t *p,
                           const arktcp_ip6_addr_t *addr, uint16_t port)
{
    dhcp6_client_t *c = (dhcp6_client_t *)arg;

    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(port);
    if (c != NULL) {
        (void)arktcp_dhcp6_input(c->netif, p, addr, NULL);
    } else {
        arktcp_pbuf_free(p);
    }
}

/* ---------------------------------------------------------------- */
/* 状态进入                                                          */
/* ---------------------------------------------------------------- */
static void dhcp6_enter(dhcp6_client_t *c, arktcp_dhcp6_state_t st,
                        uint32_t now)
{
    switch (st) {
    case ARKTCP_DHCP6_SOLICITING:
        c->rt_ms = ARKTCP_CFG_DHCP6_TIMEOUT_MS;
        c->max_rt_ms = DH6_SOL_MAX_RT;
        break;
    case ARKTCP_DHCP6_REQUESTING:
        c->rt_ms = ARKTCP_CFG_DHCP6_TIMEOUT_MS;
        c->max_rt_ms = DH6_REQ_MAX_RT;
        break;
    case ARKTCP_DHCP6_RENEWING:
        c->rt_ms = DH6_REN_TIMEOUT;
        c->max_rt_ms = DH6_REN_MAX_RT;
        break;
    case ARKTCP_DHCP6_REBINDING:
        c->rt_ms = DH6_REN_TIMEOUT;
        c->max_rt_ms = DH6_REN_MAX_RT;
        break;
    case ARKTCP_DHCP6_INFORMING:
        c->rt_ms = ARKTCP_CFG_DHCP6_TIMEOUT_MS;
        c->max_rt_ms = DH6_INF_MAX_RT;
        break;
    case ARKTCP_DHCP6_RELEASING:
        c->rt_ms = ARKTCP_CFG_DHCP6_TIMEOUT_MS;
        c->max_rt_ms = DH6_SOL_MAX_RT;
        break;
    default:
        break;
    }
    c->retries = 0u;
    c->release_rc = 0u;
    c->next_tx_ms = now;
    dhcp6_notify(c, st);
}

/* ---------------------------------------------------------------- */
/* 公共接口                                                          */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_dhcp6_init(void)
{
    memset(g_dhcp6, 0, sizeof(g_dhcp6));
    return ARKTCP_ERR_OK;
}

void arktcp_dhcp6_set_cb(arktcp_netif_t *netif, arktcp_dhcp6_cb_t cb,
                         void *arg)
{
    dhcp6_client_t *c = dhcp6_client(netif, 1);

    if (c == NULL) {
        return;
    }
    c->cb = cb;
    c->cb_arg = arg;
}

static arktcp_err_t dhcp6_open_pcb(dhcp6_client_t *c)
{
    static const arktcp_ip6_addr_t any = { { 0, 0, 0, 0, 0, 0, 0, 0,
                                              0, 0, 0, 0, 0, 0, 0, 0 } };

    if (c->pcb != NULL) {
        return ARKTCP_ERR_OK;
    }
    c->pcb = arktcp_udp6_new();
    if (c->pcb == NULL) {
        return ARKTCP_ERR_MEM;
    }
    if (arktcp_udp6_bind(c->pcb, &any, DHCP6_CLIENT_PORT) != ARKTCP_ERR_OK) {
        arktcp_udp6_remove(c->pcb);
        c->pcb = NULL;
        return ARKTCP_ERR_USE;
    }
    arktcp_udp6_recv(c->pcb, dhcp6_udp_recv, c);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_dhcp6_start(arktcp_netif_t *netif)
{
    dhcp6_client_t *c;
    uint32_t r;

    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (dhcp6_linklocal(netif) == NULL) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    c = dhcp6_client(netif, 1);
    if (c == NULL) {
        return ARKTCP_ERR_MEM;
    }
    {
        arktcp_err_t err = dhcp6_open_pcb(c);
        if (err != ARKTCP_ERR_OK) {
            return err;
        }
    }
    r = arktcp_rand();
    c->xid = r & 0x00FFFFFFu;
    c->iaid = (r >> 8) ^ (r << 3);
    c->iaid_pd = c->iaid ^ 0x9E3779B9u;
    c->have_server = 0u;
    c->server_duid_len = 0u;
    memset(&c->lease, 0, sizeof(c->lease));
    c->lease.iaid = c->iaid;
    dhcp6_enter(c, ARKTCP_DHCP6_SOLICITING, arktcp_port_now_ms());
    return ARKTCP_ERR_OK;
}

void arktcp_dhcp6_stop(arktcp_netif_t *netif)
{
    dhcp6_client_t *c = dhcp6_client(netif, 0);

    if (c == NULL) {
        return;
    }
    if (c->pcb != NULL) {
        arktcp_udp6_remove(c->pcb);
        c->pcb = NULL;
    }
    if (c->lease.has_addr) {
        (void)arktcp_netif_ip6_del(netif, &c->lease.addr);
        c->lease.has_addr = 0u;
    }
    dhcp6_notify(c, ARKTCP_DHCP6_OFF);
    c->used = 0u;
    c->netif = NULL;
}

arktcp_err_t arktcp_dhcp6_renew(arktcp_netif_t *netif)
{
    dhcp6_client_t *c = dhcp6_client(netif, 0);

    if (c == NULL || c->state != ARKTCP_DHCP6_BOUND) {
        return ARKTCP_ERR_VAL;
    }
    dhcp6_enter(c, ARKTCP_DHCP6_RENEWING, arktcp_port_now_ms());
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_dhcp6_rebind(arktcp_netif_t *netif)
{
    dhcp6_client_t *c = dhcp6_client(netif, 0);

    if (c == NULL || c->state != ARKTCP_DHCP6_BOUND) {
        return ARKTCP_ERR_VAL;
    }
    c->have_server = 0u;
    dhcp6_enter(c, ARKTCP_DHCP6_REBINDING, arktcp_port_now_ms());
    return ARKTCP_ERR_OK;
}

void arktcp_dhcp6_release(arktcp_netif_t *netif)
{
    dhcp6_client_t *c = dhcp6_client(netif, 0);

    if (c == NULL) {
        return;
    }
    if (c->pcb != NULL && c->have_server && c->lease.has_addr) {
        (void)dhcp6_send(c, DH6_RELEASE);
    }
    if (c->lease.has_addr) {
        (void)arktcp_netif_ip6_del(netif, &c->lease.addr);
        c->lease.has_addr = 0u;
    }
    if (c->pcb != NULL) {
        arktcp_udp6_remove(c->pcb);
        c->pcb = NULL;
    }
    dhcp6_notify(c, ARKTCP_DHCP6_OFF);
}

arktcp_err_t arktcp_dhcp6_inform(arktcp_netif_t *netif)
{
    dhcp6_client_t *c;
    arktcp_err_t err;
    uint32_t r;

    if (netif == NULL || dhcp6_linklocal(netif) == NULL) {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    c = dhcp6_client(netif, 1);
    if (c == NULL) {
        return ARKTCP_ERR_MEM;
    }
    err = dhcp6_open_pcb(c);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    r = arktcp_rand();
    c->xid = r & 0x00FFFFFFu;
    c->lease.dns_count = 0u;
    dhcp6_enter(c, ARKTCP_DHCP6_INFORMING, arktcp_port_now_ms());
    return ARKTCP_ERR_OK;
}

arktcp_dhcp6_state_t arktcp_dhcp6_state(const arktcp_netif_t *netif)
{
    dhcp6_client_t *c = dhcp6_client((arktcp_netif_t *)netif, 0);

    return (c == NULL) ? ARKTCP_DHCP6_OFF : c->state;
}

arktcp_err_t arktcp_dhcp6_get_lease(const arktcp_netif_t *netif,
                                    arktcp_dhcp6_lease_t *out)
{
    dhcp6_client_t *c = dhcp6_client((arktcp_netif_t *)netif, 0);

    if (c == NULL || out == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (!c->lease.has_addr && c->lease.dns_count == 0u) {
        return ARKTCP_ERR_NOTFOUND;
    }
    *out = c->lease;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_dhcp6_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                const arktcp_ip6_addr_t *src,
                                const arktcp_ip6_addr_t *dst)
{
    dhcp6_client_t *c = dhcp6_client(netif, 0);
    uint8_t buf[DHCP6_BUF];
    uint16_t len;
    uint32_t xid;
    uint32_t now;
    dhcp6_parsed_t in;

    ARKTCP_UNUSED(dst);
    if (c == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    len = (uint16_t)((p->tot_len < DHCP6_BUF) ? p->tot_len : DHCP6_BUF);
    memset(buf, 0, sizeof(buf));
    if (arktcp_pbuf_copy_partial(p, buf, len, 0) != len) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    arktcp_pbuf_free(p);

    if (len < 4u) {
        return ARKTCP_ERR_BUF;
    }
    xid = ((uint32_t)buf[1] << 16) | ((uint32_t)buf[2] << 8) | buf[3];
    if (xid != c->xid) {
        return ARKTCP_ERR_OK;
    }
    memset(&in, 0, sizeof(in));
    in.type = buf[0];
    dhcp6_scan_opts(buf, len, 4u, &in, D6_IA_TOP);

    now = arktcp_port_now_ms();

    switch (in.type) {
    case DH6_ADVERTISE:
        if (c->state != ARKTCP_DHCP6_SOLICITING) {
            break;
        }
        if (in.has_server && in.server_duid_len > 0u &&
            in.server_duid_len <= sizeof(c->server_duid)) {
            memcpy(c->server_duid, in.server_duid, in.server_duid_len);
            c->server_duid_len = in.server_duid_len;
            c->have_server = 1u;
            c->lease.has_server_duid = 1u;
            memcpy(c->lease.server_duid, in.server_duid, in.server_duid_len);
            c->lease.server_duid_len = in.server_duid_len;
        }
        if (src != NULL) {
            c->server = *src;
        }
        /* 记住服务器建议的地址，供 REQUEST 的 IAADDR 提示使用（暂不装入网卡） */
        if (in.have_addr) {
            c->lease.addr = in.addr;
            c->lease.has_addr = 1u;
            c->lease.prefix_len = 128u;
            c->lease.preferred_s = in.preferred_s;
            c->lease.valid_s = in.valid_s;
        }
#if ARKTCP_CFG_DHCP6_PD
        /* 记住服务器建议的前缀，供 REQUEST 的 IAPREFIX 提示使用 */
        if (in.have_prefix) {
            dhcp6_apply_pd(c, &in);
        }
#endif
        if (in.sol_max_rt_ms >= 1000u) {
            /* 只在未进入 BOUND 前影响 Solicit 重传上限 */
            if (in.sol_max_rt_ms < DH6_SOL_MAX_RT) {
                c->max_rt_ms = in.sol_max_rt_ms;
            }
        }
        dhcp6_enter(c, ARKTCP_DHCP6_REQUESTING, now);
        break;

    case DH6_REPLY:
        if (src != NULL && c->state == ARKTCP_DHCP6_SOLICITING) {
            c->server = *src;
        }
        if (c->state == ARKTCP_DHCP6_SOLICITING ||
            c->state == ARKTCP_DHCP6_REQUESTING ||
            c->state == ARKTCP_DHCP6_RENEWING ||
            c->state == ARKTCP_DHCP6_REBINDING ||
            c->state == ARKTCP_DHCP6_INFORMING ||
            c->state == ARKTCP_DHCP6_RELEASING) {
            dhcp6_apply_reply(c, &in, now);
        }
        break;

    default:
        break;
    }
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 定时器                                                            */
/* ---------------------------------------------------------------- */
static int dhcp6_need_send(const dhcp6_client_t *c)
{
    switch (c->state) {
    case ARKTCP_DHCP6_SOLICITING:
    case ARKTCP_DHCP6_REQUESTING:
    case ARKTCP_DHCP6_RENEWING:
    case ARKTCP_DHCP6_REBINDING:
    case ARKTCP_DHCP6_INFORMING:
    case ARKTCP_DHCP6_RELEASING:
        return 1;
    default:
        return 0;
    }
}

static uint8_t dhcp6_msg_of(const dhcp6_client_t *c)
{
    switch (c->state) {
    case ARKTCP_DHCP6_SOLICITING:  return DH6_SOLICIT;
    case ARKTCP_DHCP6_REQUESTING:  return DH6_REQUEST;
    case ARKTCP_DHCP6_RENEWING:    return DH6_RENEW;
    case ARKTCP_DHCP6_REBINDING:   return DH6_REBIND;
    case ARKTCP_DHCP6_INFORMING:   return DH6_INFO_REQ;
    default:                       return DH6_RELEASE;
    }
}

static void dhcp6_drop_addr(dhcp6_client_t *c)
{
    if (c->lease.has_addr) {
        (void)arktcp_netif_ip6_del(c->netif, &c->lease.addr);
        c->lease.has_addr = 0u;
    }
#if ARKTCP_CFG_DHCP6_PD
    c->lease.pd.has_prefix = 0u;
#endif
}

/* 是否有任何有效租约（IA_NA 地址或 IA_PD 前缀）。 */
static int dhcp6_has_lease(const dhcp6_client_t *c)
{
    if (c->lease.has_addr) {
        return 1;
    }
#if ARKTCP_CFG_DHCP6_PD
    if (c->lease.pd.has_prefix) {
        return 1;
    }
#endif
    return 0;
}

/* 取最短有效寿命 / T1 / T2，用于到期与续租判定。 */
static uint32_t dhcp6_min_lifetime(const dhcp6_client_t *c)
{
    uint32_t v = 0xFFFFFFFFu;

    if (c->lease.has_addr && c->lease.valid_s < v) {
        v = c->lease.valid_s;
    }
#if ARKTCP_CFG_DHCP6_PD
    if (c->lease.pd.has_prefix && c->lease.pd.valid_s < v) {
        v = c->lease.pd.valid_s;
    }
#endif
    return (v == 0xFFFFFFFFu) ? 0u : v;
}

static uint32_t dhcp6_min_t1(const dhcp6_client_t *c)
{
    uint32_t v = 0xFFFFFFFFu;

    if (c->lease.has_addr && c->lease.t1_s < v) {
        v = c->lease.t1_s;
    }
#if ARKTCP_CFG_DHCP6_PD
    if (c->lease.pd.has_prefix && c->lease.pd.t1_s < v) {
        v = c->lease.pd.t1_s;
    }
#endif
    return (v == 0xFFFFFFFFu) ? 0u : v;
}

static uint32_t dhcp6_min_t2(const dhcp6_client_t *c)
{
    uint32_t v = 0xFFFFFFFFu;

    if (c->lease.has_addr && c->lease.t2_s < v) {
        v = c->lease.t2_s;
    }
#if ARKTCP_CFG_DHCP6_PD
    if (c->lease.pd.has_prefix && c->lease.pd.t2_s < v) {
        v = c->lease.pd.t2_s;
    }
#endif
    return (v == 0xFFFFFFFFu) ? 0u : v;
}

void arktcp_dhcp6_tmr(uint32_t now_ms)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MAX_NETIF; i++) {
        dhcp6_client_t *c = &g_dhcp6[i];
        uint32_t elapsed_s;

        if (!c->used || c->state == ARKTCP_DHCP6_OFF ||
            c->state == ARKTCP_DHCP6_INIT) {
            continue;
        }

        if (c->state == ARKTCP_DHCP6_BOUND) {
            uint32_t life = dhcp6_min_lifetime(c);
            if (!dhcp6_has_lease(c) || life == 0u) {
                continue;
            }
            elapsed_s = (uint32_t)((now_ms - c->t_bound_ms) / 1000u);
            if (elapsed_s >= life) {
                dhcp6_drop_addr(c);
                dhcp6_enter(c, ARKTCP_DHCP6_SOLICITING, now_ms);
                continue;
            }
            if (elapsed_s >= dhcp6_min_t2(c)) {
                c->have_server = 0u;
                dhcp6_enter(c, ARKTCP_DHCP6_REBINDING, now_ms);
            } else if (elapsed_s >= dhcp6_min_t1(c)) {
                dhcp6_enter(c, ARKTCP_DHCP6_RENEWING, now_ms);
            } else {
                continue;
            }
        }

        if (c->state == ARKTCP_DHCP6_RENEWING ||
            c->state == ARKTCP_DHCP6_REBINDING) {
            uint32_t life = dhcp6_min_lifetime(c);
            if (!dhcp6_has_lease(c) || life == 0u) {
                continue;
            }
            elapsed_s = (uint32_t)((now_ms - c->t_bound_ms) / 1000u);
            if (elapsed_s >= life) {
                dhcp6_drop_addr(c);
                dhcp6_enter(c, ARKTCP_DHCP6_SOLICITING, now_ms);
                continue;
            }
        }

        if (!dhcp6_need_send(c) || c->pcb == NULL) {
            continue;
        }
        if ((int32_t)(now_ms - c->next_tx_ms) < 0) {
            continue;
        }

        if (c->retries >= ARKTCP_CFG_DHCP6_MAX_RETRY) {
            if (c->state == ARKTCP_DHCP6_RELEASING) {
                dhcp6_notify(c, ARKTCP_DHCP6_OFF);
                continue;
            }
            if (c->state == ARKTCP_DHCP6_INFORMING) {
                dhcp6_notify(c, ARKTCP_DHCP6_OFF);
                continue;
            }
            if (c->state == ARKTCP_DHCP6_RENEWING) {
                c->have_server = 0u;
                dhcp6_enter(c, ARKTCP_DHCP6_REBINDING, now_ms);
                continue;
            }
            dhcp6_notify(c, ARKTCP_DHCP6_INIT);
            continue;
        }

        (void)dhcp6_send(c, dhcp6_msg_of(c));
        c->retries++;
        c->rt_ms = dhcp6_rt_next(c->rt_ms, c->max_rt_ms);
        c->next_tx_ms = now_ms + c->rt_ms;
        if (c->state == ARKTCP_DHCP6_RELEASING &&
            ++c->release_rc >= DH6_REL_MAX_RC) {
            dhcp6_notify(c, ARKTCP_DHCP6_OFF);
        }
    }
}

#endif /* ARKTCP_CFG_DHCP6 && ARKTCP_CFG_IP6 */

/**
* @file arktcp_dns.c
* @brief DNS 解析客户端（A/AAAA 记录，RFC 1035 子集）。
*
* 设计：
*   - 每个查询占一个静态槽位与一个 UDP PCB（本地临时端口由 UDP 层分配）；
*   - 响应按事务 ID 匹配，忽略其他 ID 的报文；
*   - 解析单个响应内的 A/AAAA 记录（含 CNAME 链后的地址记录）；
*   - UDP 响应带 TC 截断位时改用 DNS over TCP（RFC 1035 4.2.2）重取；
*   - 超时按 2s/4s/8s 重传，重试耗尽后回调失败，绝不无限占用资源。
*/
#include "arktcp_priv.h"
#include "arktcp_dns.h"
#include "arktcp_udp.h"
#include "arktcp_ip4.h"
#include "arktcp_tcp.h"
#include "arktcp_ip6.h"

#include <string.h>

#define DNS_PORT 53u
#define DNS_MAX_MSG 512u
#define DNS_RETRY_MAX 3u
#define DNS_RTO_INIT_MS 2000u

typedef struct {
    uint8_t family;
    arktcp_dns_cb_t cb;
    void *arg;
    arktcp_ip4_addr_t *out_addr;
    arktcp_dns6_cb_t cb6;
    void *arg6;
    arktcp_ip6_addr_t *out_addr6;
} dns_waiter_t;

typedef struct {
    uint8_t used;
    uint8_t family;          /* 4 = A，6 = AAAA */
    uint16_t id;
    uint32_t rto_ms;
    uint32_t next_tx_ms;
    uint8_t retries;
    uint8_t server_idx;
    char name[ARKTCP_DNS_NAME_MAX];
    arktcp_dns_cb_t cb;
    void *arg;
    arktcp_ip4_addr_t *out_addr;
    arktcp_dns6_cb_t cb6;
    void *arg6;
    arktcp_ip6_addr_t *out_addr6;
    arktcp_udp_pcb_t *pcb;

    /* TC 截断后改用 TCP（RFC 1035 4.2.2） */
    uint8_t tcp_mode;
    arktcp_tcp_pcb_t *tcp;
    uint16_t tcp_len;
    uint16_t tcp_want;
    uint8_t tcp_query_sent;
    uint8_t tcp_buf[ARKTCP_CFG_DNS_TCP_BUF];
    dns_waiter_t waiters[ARKTCP_CFG_DNS_MAX_WAITERS];
    uint8_t waiter_count;
} dns_query_t;

static dns_query_t g_dns[ARKTCP_CFG_DNS_MAX_QUERIES];
static arktcp_ip4_addr_t g_dns_servers[ARKTCP_CFG_DNS_MAX_SERVERS];
static uint16_t g_dns_next_id = 1;
static arktcp_dns_stats_t g_dns_stats;

/* DNS 域名大小写不敏感 */
static int dns_name_eq(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        char ca = *a;
        char cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) {
            return 0;
        }
        a++;
        b++;
    }
    return *a == *b;
}


#if ARKTCP_CFG_DNS_CACHE_SIZE > 0
typedef struct {
    uint8_t used;
    uint8_t negative;     /* 1 = NXDOMAIN / 无地址记录的负缓存 */
    uint8_t family;       /* 4 = A，6 = AAAA */
    char name[ARKTCP_DNS_NAME_MAX];
    arktcp_ip4_addr_t ip;
    arktcp_ip6_addr_t ip6;
    uint32_t expire_ms;
    uint32_t stored_ms;   /* 用于 LRU/到期优先淘汰 */
} dns_cache_entry_t;

static dns_cache_entry_t g_dns_cache[ARKTCP_CFG_DNS_CACHE_SIZE];

static dns_cache_entry_t *dns_cache_find(const char *name, uint8_t family)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_DNS_CACHE_SIZE; i++) {
        if (g_dns_cache[i].used && g_dns_cache[i].family == family &&
            dns_name_eq(g_dns_cache[i].name, name)) {
            return &g_dns_cache[i];
        }
    }
    return NULL;
}

/* 返回 1 表示命中并写出 ip；过期条目视为未命中并顺带清除。 */
static int dns_cache_lookup(const char *name, uint8_t family,
                            arktcp_ip4_addr_t *out4, arktcp_ip6_addr_t *out6,
                            uint32_t now_ms)
{
    dns_cache_entry_t *e = dns_cache_find(name, family);
    if (e == NULL) {
        return 0;
    }
    if ((int32_t)(now_ms - e->expire_ms) >= 0) {
        e->used = 0;   /* 已过期 */
        return 0;
    }
    if (e->negative) {
        return -1;                 /* 负缓存命中 */
    }
    if (family == 6u) {
        if (out6 != NULL) {
            *out6 = e->ip6;
        }
    } else if (out4 != NULL) {
        *out4 = e->ip;
    }
    return 1;
}

static void dns_cache_store(const char *name, uint8_t family,
                            const arktcp_ip4_addr_t *ip,
                            const arktcp_ip6_addr_t *ip6,
                            uint32_t ttl_s, uint32_t now_ms, int negative)
{
    dns_cache_entry_t *e;
    dns_cache_entry_t *victim = NULL;
    uint8_t i;

    if (ttl_s == 0u) {
        return;                    /* TTL=0 表示不缓存 */
    }
    if (ttl_s > ARKTCP_CFG_DNS_CACHE_MAX_TTL) {
        ttl_s = ARKTCP_CFG_DNS_CACHE_MAX_TTL;
    }
    e = dns_cache_find(name, family);
    if (e == NULL) {
        for (i = 0; i < ARKTCP_CFG_DNS_CACHE_SIZE; i++) {
            if (!g_dns_cache[i].used) {
                e = &g_dns_cache[i];
                break;
            }
        }
    }
    if (e == NULL) {
        /* 淘汰最久未更新（stored_ms 最小）的一条 */
        for (i = 0; i < ARKTCP_CFG_DNS_CACHE_SIZE; i++) {
            if (victim == NULL ||
                arktcp_seq_lt(g_dns_cache[i].stored_ms, victim->stored_ms)) {
                victim = &g_dns_cache[i];
            }
        }
        e = victim;
    }
    if (e == NULL) {
        return;
    }
    e->used = 1;
    e->negative = negative ? 1u : 0u;
    e->family = family;
    strncpy(e->name, name, sizeof(e->name) - 1u);
    e->name[sizeof(e->name) - 1u] = '\0';
    if (ip != NULL) {
        e->ip = *ip;
    } else {
        e->ip.addr = 0u;
    }
    if (ip6 != NULL) {
        e->ip6 = *ip6;
    } else {
        memset(&e->ip6, 0, sizeof(e->ip6));
    }
    e->expire_ms = now_ms + ttl_s * 1000u;
    e->stored_ms = now_ms;
}
#endif /* ARKTCP_CFG_DNS_CACHE_SIZE > 0 */

arktcp_err_t arktcp_dns_init(void)
{
    memset(g_dns, 0, sizeof(g_dns));
    memset(g_dns_servers, 0, sizeof(g_dns_servers));
    memset(&g_dns_stats, 0, sizeof(g_dns_stats));
    g_dns_next_id = 1;
#if ARKTCP_CFG_DNS_CACHE_SIZE > 0
    memset(g_dns_cache, 0, sizeof(g_dns_cache));
#endif
    return ARKTCP_ERR_OK;
}

void arktcp_dns_cache_clear(void)
{
#if ARKTCP_CFG_DNS_CACHE_SIZE > 0
    memset(g_dns_cache, 0, sizeof(g_dns_cache));
#endif
}

arktcp_err_t arktcp_dns_set_server(uint8_t idx, const arktcp_ip4_addr_t *ip)
{
    if (idx >= ARKTCP_CFG_DNS_MAX_SERVERS || ip == NULL) {
        return ARKTCP_ERR_VAL;
    }
    g_dns_servers[idx] = *ip;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_dns_get_server(uint8_t idx, arktcp_ip4_addr_t *ip)
{
    if (idx >= ARKTCP_CFG_DNS_MAX_SERVERS || ip == NULL) {
        return ARKTCP_ERR_VAL;
    }
    *ip = g_dns_servers[idx];
    return ARKTCP_ERR_OK;
}

int arktcp_dns_busy(void)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_DNS_MAX_QUERIES; i++) {
        if (g_dns[i].used) {
            return 1;
        }
    }
    return 0;
}

void arktcp_dns_stats(arktcp_dns_stats_t *out)
{
    if (out != NULL) {
        *out = g_dns_stats;
    }
}

/* ---------------------------------------------------------------- */
/* 报文构造与解析                                                    */
/* ---------------------------------------------------------------- */
static int dns_encode_name(const char *name, uint8_t *out, uint16_t cap,
                           uint16_t *used)
{
    uint16_t pos = 0;
    const char *label = name;

    while (*label != '\0') {
        const char *dot = strchr(label, '.');
        uint16_t len = (dot == NULL) ? (uint16_t)strlen(label)
                                     : (uint16_t)(dot - label);
        if (len == 0u || len > 63u || pos + 1u + len + 1u > cap) {
            return -1;
        }
        out[pos++] = (uint8_t)len;
        memcpy(&out[pos], label, len);
        pos = (uint16_t)(pos + len);
        if (dot == NULL) {
            break;
        }
        label = dot + 1;
    }
    if (pos + 1u > cap) {
        return -1;
    }
    out[pos++] = 0;
    *used = pos;
    return 0;
}

/* 把一条 DNS 查询（单问题）编码到 buf，返回报文长度；失败返回 0。 */
static uint16_t dns_build_query_msg(const char *name, uint16_t id,
                                    uint8_t family, uint8_t *buf,
                                    uint16_t cap)
{
    uint16_t pos = 12;
    uint16_t nlen = 0;

    if (cap <= 12u + 5u) {
        return 0;
    }
    memset(buf, 0, cap);
    buf[0] = (uint8_t)(id >> 8);
    buf[1] = (uint8_t)(id & 0xFFu);
    buf[2] = 0x01;              /* RD */
    buf[5] = 1;                 /* QDCOUNT = 1 */
    if (dns_encode_name(name, buf + pos, (uint16_t)(cap - pos - 4u),
                        &nlen) != 0) {
        return 0;
    }
    pos = (uint16_t)(pos + nlen);
    buf[pos++] = 0; buf[pos++] = (family == 6u) ? 28u : 1u;  /* QTYPE A/AAAA */
    buf[pos++] = 0; buf[pos++] = 1;   /* QCLASS IN */
    return pos;
}

static arktcp_pbuf_t *dns_build_query(const dns_query_t *q)
{
    uint8_t buf[DNS_MAX_MSG];
    uint16_t pos;
    arktcp_pbuf_t *p;

    pos = dns_build_query_msg(q->name, q->id, q->family, buf,
                              (uint16_t)sizeof(buf));
    if (pos == 0u) {
        return NULL;
    }

    p = arktcp_pbuf_alloc_pool_hdr(28);
    if (p == NULL) {
        return NULL;
    }
    if (pos > p->size) {
        arktcp_pbuf_free(p);
        return NULL;
    }
    memcpy(p->payload, buf, pos);
    p->len = pos;
    p->tot_len = pos;
    return p;
}

/* 跳过（可能被压缩的）域名，返回下一个字节偏移；失败返回 0 */
static uint16_t dns_skip_name(const uint8_t *b, uint16_t len, uint16_t pos)
{
    while (pos < len) {
        uint8_t c = b[pos];
        if (c == 0u) {
            return (uint16_t)(pos + 1u);
        }
        if ((c & 0xC0u) == 0xC0u) {
            return (uint16_t)(pos + 2u);
        }
        if (c > 63u) {
            return 0;
        }
        pos = (uint16_t)(pos + 1u + c);
    }
    return 0;
}

static int dns_parse_answers(const uint8_t *b, uint16_t len, uint8_t family,
                             arktcp_ip4_addr_t *addr4,
                             arktcp_ip6_addr_t *addr6, uint32_t *ttl_out)
{
    uint16_t qdcount = (uint16_t)(((uint16_t)b[4] << 8) | b[5]);
    uint16_t ancount = (uint16_t)(((uint16_t)b[6] << 8) | b[7]);
    uint16_t pos = 12;
    uint16_t i;

    for (i = 0; i < qdcount; i++) {
        pos = dns_skip_name(b, len, pos);
        if (pos == 0u || (uint16_t)(pos + 4u) > len) {
            return -1;
        }
        pos = (uint16_t)(pos + 4u);
    }
    for (i = 0; i < ancount; i++) {
        uint16_t type;
        uint16_t dlen;

        pos = dns_skip_name(b, len, pos);
        if (pos == 0u || (uint16_t)(pos + 10u) > len) {
            return -1;
        }
        type = (uint16_t)(((uint16_t)b[pos] << 8) | b[pos + 1]);
        dlen = (uint16_t)(((uint16_t)b[pos + 8] << 8) | b[pos + 9]);
        pos = (uint16_t)(pos + 10u);
        if ((uint16_t)(pos + dlen) > len) {
            return -1;
        }
        if (family == 4u && type == 1u && dlen == 4u) {     /* A 记录 */
            if (addr4 != NULL) {
                addr4->addr = ((uint32_t)b[pos] << 24) |
                              ((uint32_t)b[pos + 1] << 16) |
                              ((uint32_t)b[pos + 2] << 8) | b[pos + 3];
            }
            if (ttl_out != NULL) {
                uint16_t tp = (uint16_t)(pos - 6u);
                *ttl_out = ((uint32_t)b[tp] << 24) |
                           ((uint32_t)b[tp + 1] << 16) |
                           ((uint32_t)b[tp + 2] << 8) | b[tp + 3];
            }
            return 0;
        }
        if (family == 6u && type == 28u && dlen == 16u) {   /* AAAA 记录 */
            if (addr6 != NULL) {
                memcpy(addr6->b, &b[pos], 16);
            }
            if (ttl_out != NULL) {
                /* TTL 位于记录头：type(2)+class(2) 之后的 4 字节 */
                uint16_t tp = (uint16_t)(pos - 6u);
                *ttl_out = ((uint32_t)b[tp] << 24) | ((uint32_t)b[tp + 1] << 16) |
                           ((uint32_t)b[tp + 2] << 8) | b[tp + 3];
            }
            return 0;
        }
        pos = (uint16_t)(pos + dlen);
    }
    return -1;
}

/* ---------------------------------------------------------------- */
/* 查询生命周期                                                      */
/* ---------------------------------------------------------------- */
static void dns_finish(dns_query_t *q, const arktcp_ip4_addr_t *addr,
                       const arktcp_ip6_addr_t *addr6)
{
    uint8_t i;

    if (q->out_addr != NULL && addr != NULL) {
        *q->out_addr = *addr;
    }
    if (q->out_addr6 != NULL && addr6 != NULL) {
        *q->out_addr6 = *addr6;
    }
    if (q->pcb != NULL) {
        arktcp_udp_remove(q->pcb);
        q->pcb = NULL;
    }
    if (q->tcp != NULL) {
        q->tcp = arktcp_tcp_close(q->tcp);
    }
    if (q->cb != NULL) {
        q->cb(q->name, addr, q->arg);
    }
    if (q->cb6 != NULL) {
        q->cb6(q->name, addr6, q->arg6);
    }
    for (i = 0; i < q->waiter_count; i++) {
        dns_waiter_t *w = &q->waiters[i];
        if (w->family == 6u) {
            if (addr6 != NULL && w->out_addr6 != NULL) {
                *w->out_addr6 = *addr6;
            }
            if (w->cb6 != NULL) {
                w->cb6(q->name, addr6, w->arg6);
            }
        } else {
            if (addr != NULL && w->out_addr != NULL) {
                *w->out_addr = *addr;
            }
            if (w->cb != NULL) {
                w->cb(q->name, addr, w->arg);
            }
        }
    }
    q->waiter_count = 0;
    q->used = 0;
    q->cb = NULL;
    q->arg = NULL;
    q->out_addr = NULL;
    q->cb6 = NULL;
    q->arg6 = NULL;
    q->out_addr6 = NULL;
}

static void dns_process(dns_query_t *q, const uint8_t *buf, uint16_t len)
{
    arktcp_ip4_addr_t result4;
    arktcp_ip6_addr_t result6;
    uint32_t ttl = 0u;

    if (len < 12u || (((uint16_t)buf[0] << 8) | buf[1]) != q->id ||
        (buf[2] & 0x80u) == 0u) {
        return;
    }
    if ((buf[3] & 0x0Fu) != 0u) {          /* RCODE != NOERROR */
#if ARKTCP_CFG_DNS_CACHE_SIZE > 0 && ARKTCP_CFG_DNS_NEG_TTL_S > 0
        if ((buf[3] & 0x0Fu) == 3u) {      /* NXDOMAIN 可负缓存 */
            dns_cache_store(q->name, q->family, NULL, NULL,
                            ARKTCP_CFG_DNS_NEG_TTL_S,
                            arktcp_port_now_ms(), 1);
        }
#endif
        g_dns_stats.errors++;
        dns_finish(q, NULL, NULL);
        return;
    }
    memset(&result4, 0, sizeof(result4));
    memset(&result6, 0, sizeof(result6));
    if (dns_parse_answers(buf, len, q->family, &result4, &result6, &ttl) != 0) {
#if ARKTCP_CFG_DNS_CACHE_SIZE > 0 && ARKTCP_CFG_DNS_NEG_TTL_S > 0
        /* NODATA（无对应地址记录）同样负缓存 */
        dns_cache_store(q->name, q->family, NULL, NULL,
                        ARKTCP_CFG_DNS_NEG_TTL_S, arktcp_port_now_ms(), 1);
#endif
        g_dns_stats.errors++;
        dns_finish(q, NULL, NULL);
        return;
    }
    g_dns_stats.answers++;
#if ARKTCP_CFG_DNS_CACHE_SIZE > 0
    dns_cache_store(q->name, q->family, &result4, &result6, ttl,
                    arktcp_port_now_ms(), 0);
#endif
    if (q->family == 6u) {
        dns_finish(q, NULL, &result6);
    } else {
        dns_finish(q, &result4, NULL);
    }
}

static arktcp_err_t dns_tcp_recv(void *arg, arktcp_tcp_pcb_t *pcb,
                                 arktcp_err_t err);
static void dns_tcp_err(void *arg, arktcp_err_t err);
static void dns_tcp_start(dns_query_t *q);

static void dns_udp_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                         const arktcp_ip4_addr_t *addr, uint16_t port)
{
    dns_query_t *q = (dns_query_t *)arg;
    uint8_t buf[DNS_MAX_MSG];
    uint16_t len;

    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(addr);
    ARKTCP_UNUSED(port);
    if (q == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return;
    }
    len = p->tot_len;
    if (len > DNS_MAX_MSG) {
        len = DNS_MAX_MSG;
    }
    if (arktcp_pbuf_copy_partial(p, buf, len, 0) != len) {
        arktcp_pbuf_free(p);
        g_dns_stats.errors++;
        dns_finish(q, NULL, NULL);
        return;
    }
    arktcp_pbuf_free(p);

    if (len < 12u || (((uint16_t)buf[0] << 8) | buf[1]) != q->id ||
        (buf[2] & 0x80u) == 0u) {
        return;
    }
    /* TC=1：响应被截断，改用 TCP 重取 */
    if ((buf[2] & 0x02u) != 0u) {
        g_dns_stats.tcp_fallbacks++;
        dns_tcp_start(q);
        return;
    }
    dns_process(q, buf, len);
}

/* ---------------- DNS over TCP（RFC 1035 4.2.2） ---------------- */
static void dns_tcp_start(dns_query_t *q)
{
    static const arktcp_ip4_addr_t zero = { 0u };
    arktcp_err_t err;

    if (q->pcb != NULL) {
        arktcp_udp_remove(q->pcb);
        q->pcb = NULL;
    }
    if (q->tcp == NULL) {
        q->tcp = arktcp_tcp_new();
        if (q->tcp == NULL) {
            dns_finish(q, NULL, NULL);
            return;
        }
        arktcp_tcp_recv_cb(q->tcp, dns_tcp_recv, q);
        arktcp_tcp_err_cb(q->tcp, dns_tcp_err, q);
    }
    q->tcp_mode = 1;
    q->tcp_len = 0;
    q->tcp_want = 0;
    err = arktcp_tcp_connect(q->tcp, &g_dns_servers[q->server_idx], DNS_PORT);
    if (err != ARKTCP_ERR_OK && err != ARKTCP_ERR_INPROGRESS) {
        dns_finish(q, NULL, NULL);
        return;
    }
    ARKTCP_UNUSED(zero);
    q->next_tx_ms = arktcp_port_now_ms() + q->rto_ms;
}

static void dns_tcp_send(dns_query_t *q)
{
    arktcp_pbuf_t *p = dns_build_query(q);
    uint8_t hdr[2];

    if (p == NULL) {
        dns_finish(q, NULL, NULL);
        return;
    }
    hdr[0] = (uint8_t)(p->len >> 8);
    hdr[1] = (uint8_t)(p->len & 0xFFu);
    if (arktcp_tcp_write(q->tcp, hdr, 2u, 0) != 2 ||
        arktcp_tcp_write(q->tcp, p->payload, p->len, 0) != p->len) {
        arktcp_pbuf_free(p);
        dns_finish(q, NULL, NULL);
        return;
    }
    arktcp_pbuf_free(p);
    arktcp_tcp_output(q->tcp);
}

static arktcp_err_t dns_tcp_recv(void *arg, arktcp_tcp_pcb_t *pcb,
                                 arktcp_err_t err)
{
    dns_query_t *q = (dns_query_t *)arg;

    if (q == NULL) {
        return ARKTCP_ERR_ABRT;
    }
    if (err != ARKTCP_ERR_OK) {
        dns_finish(q, NULL, NULL);
        return ARKTCP_ERR_ABRT;
    }
    if (arktcp_tcp_state(pcb) != ARKTCP_TCP_ESTABLISHED) {
        return ARKTCP_ERR_OK;
    }
    if (!q->tcp_query_sent) {
        q->tcp_query_sent = 1;
        q->tcp_len = 0;
        q->tcp_want = 0;
        dns_tcp_send(q);
        return ARKTCP_ERR_OK;
    }
    for (;;) {
        uint16_t room;
        int n;

        if (q->tcp_want == 0u) {
            if (q->tcp_len < 2u) {
                room = (uint16_t)(2u - q->tcp_len);
                n = arktcp_tcp_read(pcb, &q->tcp_buf[q->tcp_len], room);
                if (n <= 0) {
                    break;
                }
                q->tcp_len = (uint16_t)(q->tcp_len + (uint16_t)n);
                if (q->tcp_len < 2u) {
                    continue;
                }
                q->tcp_want = (uint16_t)(((uint16_t)q->tcp_buf[0] << 8) |
                                         q->tcp_buf[1]);
                if (q->tcp_want == 0u) {
                    break;
                }
            }
            room = (uint16_t)(2u + q->tcp_want - q->tcp_len);
        } else {
            room = (uint16_t)(2u + q->tcp_want - q->tcp_len);
        }
        if (room > (uint16_t)(sizeof(q->tcp_buf) - q->tcp_len)) {
            dns_finish(q, NULL, NULL);
            return ARKTCP_ERR_ABRT;
        }
        n = arktcp_tcp_read(pcb, &q->tcp_buf[q->tcp_len], room);
        if (n <= 0) {
            break;
        }
        q->tcp_len = (uint16_t)(q->tcp_len + (uint16_t)n);
        arktcp_tcp_recved(pcb, (uint16_t)n);
        if (q->tcp_want != 0u &&
            q->tcp_len >= (uint16_t)(2u + q->tcp_want)) {
            uint16_t mlen = q->tcp_want;
            uint8_t msg[ARKTCP_CFG_DNS_TCP_BUF];

            memcpy(msg, &q->tcp_buf[2], mlen);
            dns_process(q, msg, mlen);
            return ARKTCP_ERR_OK;
        }
    }
    return ARKTCP_ERR_OK;
}

static void dns_tcp_err(void *arg, arktcp_err_t err)
{
    dns_query_t *q = (dns_query_t *)arg;

    ARKTCP_UNUSED(err);
    if (q != NULL) {
        q->tcp = NULL;
        dns_finish(q, NULL, NULL);
    }
}

static int dns_parse_literal(const char *s, arktcp_ip4_addr_t *out)
{
    uint32_t v[4];
    uint8_t k;
    for (k = 0; k < 4u; k++) {
        uint32_t n = 0u;
        uint8_t digits = 0u;
        while (*s >= '0' && *s <= '9') {
            n = n * 10u + (uint32_t)(*s - '0');
            if (++digits > 3u || n > 255u) {
                return -1;
            }
            s++;
        }
        if (digits == 0u) {
            return -1;
        }
        v[k] = n;
        if (k < 3u) {
            if (*s != '.') {
                return -1;
            }
            s++;
        }
    }
    if (*s != '\0') {
        return -1;
    }
    out->addr = ARKTCP_IP4_MAKE(v[0], v[1], v[2], v[3]);
    return 0;
}

static arktcp_err_t dns_resolve(const char *name, uint8_t family,
                                arktcp_ip4_addr_t *out4,
                                arktcp_ip6_addr_t *out6,
                                arktcp_dns_cb_t cb, void *arg,
                                arktcp_dns6_cb_t cb6, void *arg6)
{
    dns_query_t *q = NULL;
    uint8_t i;
    size_t n;

    if (name == NULL) {
        return ARKTCP_ERR_VAL;
    }
    n = strlen(name);
    if (n == 0u || n >= ARKTCP_DNS_NAME_MAX) {
        return ARKTCP_ERR_VAL;
    }
    if (family == 4u) {
        arktcp_ip4_addr_t ip;
        if (dns_parse_literal(name, &ip) == 0) {
            if (out4 != NULL) {
                *out4 = ip;
            }
            if (cb != NULL) {
                cb(name, &ip, arg);
            }
            return ARKTCP_ERR_OK;
        }
    } else {
        arktcp_ip6_addr_t ip6;
        if (strchr(name, ':') != NULL &&
            arktcp_ip6_addr_from_str(name, &ip6) == ARKTCP_ERR_OK) {
            if (out6 != NULL) {
                *out6 = ip6;
            }
            if (cb6 != NULL) {
                cb6(name, &ip6, arg6);
            }
            return ARKTCP_ERR_OK;
        }
    }
#if ARKTCP_CFG_DNS_CACHE_SIZE > 0
    {
        arktcp_ip4_addr_t cached4;
        arktcp_ip6_addr_t cached6;
        int hit = dns_cache_lookup(name, family, &cached4, &cached6,
                                   arktcp_port_now_ms());
        if (hit > 0) {
            if (family == 6u) {
                if (out6 != NULL) {
                    *out6 = cached6;
                }
                if (cb6 != NULL) {
                    cb6(name, &cached6, arg6);
                }
            } else {
                if (out4 != NULL) {
                    *out4 = cached4;
                }
                if (cb != NULL) {
                    cb(name, &cached4, arg);
                }
            }
            g_dns_stats.cache_hits++;
            return ARKTCP_ERR_OK;
        }
        if (hit < 0) {                    /* 负缓存命中，立即失败 */
            if (family == 6u) {
                if (out6 != NULL) {
                    memset(out6, 0, sizeof(*out6));
                }
                if (cb6 != NULL) {
                    cb6(name, NULL, arg6);
                }
            } else {
                if (out4 != NULL) {
                    out4->addr = 0u;
                }
                if (cb != NULL) {
                    cb(name, NULL, arg);
                }
            }
            g_dns_stats.neg_hits++;
            return ARKTCP_ERR_OK;
        }
    }
#endif
    /* 同名同族查询已在飞行中：挂接为等待者，避免重复发包 */
    for (i = 0; i < ARKTCP_CFG_DNS_MAX_QUERIES; i++) {
        if (g_dns[i].used && g_dns[i].family == family &&
            dns_name_eq(g_dns[i].name, name)) {
            dns_query_t *q2 = &g_dns[i];
            if (q2->waiter_count < ARKTCP_CFG_DNS_MAX_WAITERS) {
                dns_waiter_t *w = &q2->waiters[q2->waiter_count];
                w->family = family;
                w->cb = cb;
                w->arg = arg;
                w->out_addr = out4;
                w->cb6 = cb6;
                w->arg6 = arg6;
                w->out_addr6 = out6;
                q2->waiter_count++;
                g_dns_stats.dedup_hits++;
                return ARKTCP_ERR_INPROGRESS;
            }
            break;
        }
    }
    for (i = 0; i < ARKTCP_CFG_DNS_MAX_QUERIES; i++) {
        if (!g_dns[i].used) {
            q = &g_dns[i];
            break;
        }
    }
    if (q == NULL) {
        return ARKTCP_ERR_MEM;
    }
    if (g_dns_servers[0].addr == 0u) {
        return ARKTCP_ERR_RTE;
    }
    memset(q, 0, sizeof(*q));
    q->used = 1;
    q->family = family;
    q->id = g_dns_next_id++;
    if (g_dns_next_id == 0u) {
        g_dns_next_id = 1;
    }
    memcpy(q->name, name, n + 1u);
    q->cb = cb;
    q->arg = arg;
    q->out_addr = out4;
    q->cb6 = cb6;
    q->arg6 = arg6;
    q->out_addr6 = out6;
    q->rto_ms = DNS_RTO_INIT_MS;
    q->next_tx_ms = arktcp_port_now_ms();
    q->server_idx = 0;

    q->pcb = arktcp_udp_new();
    if (q->pcb == NULL) {
        q->used = 0;
        return ARKTCP_ERR_MEM;
    }
    arktcp_udp_recv(q->pcb, dns_udp_recv, q);
    g_dns_stats.queries++;
    return ARKTCP_ERR_INPROGRESS;
}


/* ---------------------------------------------------------------- */
/* DNS over TLS（RFC 7858）/ DNS over HTTPS（RFC 8484）              */
/* ---------------------------------------------------------------- */
#if ARKTCP_CFG_DNS_SECURE

static const arktcp_dns_tls_ops_t *g_tls_ops;
static void *g_tls_arg;
static uint8_t g_sec_buf[ARKTCP_CFG_DNS_SECURE_BUF];
static char g_sec_hdr[256];

arktcp_err_t arktcp_dns_set_tls(const arktcp_dns_tls_ops_t *ops, void *arg)
{
    if (ops != NULL && (ops->open == NULL || ops->write == NULL ||
                        ops->read == NULL || ops->close == NULL)) {
        return ARKTCP_ERR_VAL;
    }
    g_tls_ops = ops;
    g_tls_arg = arg;
    return ARKTCP_ERR_OK;
}

int arktcp_dns_tls_ready(void)
{
    return g_tls_ops != NULL ? 1 : 0;
}

static uint16_t sec_next_id(void)
{
    uint16_t id = g_dns_next_id++;

    if (g_dns_next_id == 0u) {
        g_dns_next_id = 1u;
    }
    return id;
}

static int sec_write_all(arktcp_tls_stream_t *st, const uint8_t *b, uint16_t n)
{
    uint16_t off = 0;

    while (off < n) {
        int w = g_tls_ops->write(st, &b[off], (uint16_t)(n - off));
        if (w <= 0) {
            return -1;
        }
        off = (uint16_t)(off + (uint16_t)w);
    }
    return 0;
}

static int sec_read_all(arktcp_tls_stream_t *st, uint8_t *b, uint16_t n)
{
    uint16_t off = 0;

    while (off < n) {
        int r = g_tls_ops->read(st, &b[off], (uint16_t)(n - off));
        if (r <= 0) {
            return -1;
        }
        off = (uint16_t)(off + (uint16_t)r);
    }
    return 0;
}

/* 校验并解析一条 DNS 响应；返回 OK 表示取到地址。 */
static arktcp_err_t sec_parse(const uint8_t *msg, uint16_t len, uint16_t id,
                              uint8_t family, arktcp_ip4_addr_t *o4,
                              arktcp_ip6_addr_t *o6)
{
    if (len < 12u) {
        return ARKTCP_ERR_BUF;
    }
    if ((((uint16_t)msg[0] << 8) | msg[1]) != id) {
        return ARKTCP_ERR_BUF;
    }
    if ((msg[3] & 0x0Fu) != 0u) {          /* RCODE != NOERROR */
        return ARKTCP_ERR_NOTFOUND;
    }
    if (dns_parse_answers(msg, len, family, o4, o6, NULL) != 0) {
        return ARKTCP_ERR_NOTFOUND;
    }
    return ARKTCP_ERR_OK;
}

static arktcp_err_t dot_resolve(const char *server, uint16_t port,
                                const char *name, uint8_t family,
                                arktcp_ip4_addr_t *o4, arktcp_ip6_addr_t *o6)
{
    arktcp_tls_stream_t *st;
    uint8_t pre[2];
    uint16_t id;
    uint16_t n;
    uint16_t rlen;
    arktcp_err_t rc;

    if (g_tls_ops == NULL || server == NULL || name == NULL ||
        strlen(name) == 0u || strlen(name) >= ARKTCP_DNS_NAME_MAX) {
        return ARKTCP_ERR_VAL;
    }
    if (port == 0u) {
        port = 853u;
    }
    id = sec_next_id();
    n = dns_build_query_msg(name, id, family, g_sec_buf,
                            (uint16_t)sizeof(g_sec_buf));
    if (n == 0u) {
        return ARKTCP_ERR_VAL;
    }
    st = g_tls_ops->open(server, port, g_tls_arg);
    if (st == NULL) {
        return ARKTCP_ERR_CONN;
    }
    pre[0] = (uint8_t)(n >> 8);
    pre[1] = (uint8_t)n;
    rc = ARKTCP_ERR_OK;
    if (sec_write_all(st, pre, 2u) != 0 ||
        sec_write_all(st, g_sec_buf, n) != 0 ||
        sec_read_all(st, pre, 2u) != 0) {
        rc = ARKTCP_ERR_CONN;
    }
    rlen = (uint16_t)(((uint16_t)pre[0] << 8) | pre[1]);
    if (rc == ARKTCP_ERR_OK) {
        if (rlen < 12u || rlen > (uint16_t)sizeof(g_sec_buf)) {
            rc = ARKTCP_ERR_BUF;
        } else if (sec_read_all(st, g_sec_buf, rlen) != 0) {
            rc = ARKTCP_ERR_CONN;
        } else {
            rc = sec_parse(g_sec_buf, rlen, id, family, o4, o6);
        }
    }
    g_tls_ops->close(st);
    return rc;
}

/* 无符号十进制转字符串，返回写入字节数 */
static uint16_t sec_utoa(uint32_t v, char *out)
{
    char tmp[10];
    uint16_t n = 0;
    uint16_t i;

    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && n < (uint16_t)sizeof(tmp));
    for (i = 0; i < n; i++) {
        out[i] = tmp[n - 1u - i];
    }
    return n;
}

static arktcp_err_t doh_resolve(const char *host, uint16_t port,
                                const char *path, const char *name,
                                uint8_t family,
                                arktcp_ip4_addr_t *o4,
                                arktcp_ip6_addr_t *o6)
{
    arktcp_tls_stream_t *st;
    uint16_t id;
    uint16_t n;
    uint16_t hp = 0;
    uint16_t off = 0;
    uint16_t hdr_end = 0;
    uint16_t cl = 0;
    int has_cl = 0;
    int closed = 0;
    int done = 0;
    arktcp_err_t rc = ARKTCP_ERR_OK;

    if (g_tls_ops == NULL || host == NULL || name == NULL || path == NULL ||
        strlen(name) == 0u || strlen(name) >= ARKTCP_DNS_NAME_MAX) {
        return ARKTCP_ERR_VAL;
    }
    if (port == 0u) {
        port = 443u;
    }
    id = sec_next_id();
    n = dns_build_query_msg(name, id, family, g_sec_buf,
                            (uint16_t)sizeof(g_sec_buf));
    if (n == 0u) {
        return ARKTCP_ERR_VAL;
    }

#define SEC_PUT(str) do { \
        const char *sp_ = (str); \
        while (*sp_ != '\0' && hp + 1u < (uint16_t)sizeof(g_sec_hdr)) { \
            g_sec_hdr[hp++] = *sp_++; \
        } \
    } while (0)
    SEC_PUT("POST ");
    SEC_PUT(path);
    SEC_PUT(" HTTP/1.1\r\nHost: ");
    SEC_PUT(host);
    SEC_PUT("\r\nAccept: application/dns-message\r\n"
            "Content-Type: application/dns-message\r\nContent-Length: ");
    hp = (uint16_t)(hp + sec_utoa(n, &g_sec_hdr[hp]));
    SEC_PUT("\r\nConnection: close\r\n\r\n");
#undef SEC_PUT
    g_sec_hdr[hp] = '\0';

    st = g_tls_ops->open(host, port, g_tls_arg);
    if (st == NULL) {
        return ARKTCP_ERR_CONN;
    }
    if (sec_write_all(st, (const uint8_t *)g_sec_hdr, hp) != 0 ||
        sec_write_all(st, g_sec_buf, n) != 0) {
        g_tls_ops->close(st);
        return ARKTCP_ERR_CONN;
    }

    /* 整段读到关闭或读满；随后剥离头部，只留响应体 */
    while (!closed) {
        int r;
        if (off >= (uint16_t)sizeof(g_sec_buf)) {
            break;
        }
        r = g_tls_ops->read(st, &g_sec_buf[off],
                            (uint16_t)(sizeof(g_sec_buf) - off));
        if (r < 0) {
            g_tls_ops->close(st);
            return ARKTCP_ERR_CONN;
        }
        if (r == 0) {
            closed = 1;
            break;
        }
        off = (uint16_t)(off + (uint16_t)r);
        /* 头已完整时，若 Content-Length 已知且体已读够，可提前结束 */
        if (hdr_end == 0u) {
            uint16_t i;
            for (i = 0; (uint16_t)(i + 3u) < off; i++) {
                if (g_sec_buf[i] == '\r' && g_sec_buf[i + 1u] == '\n' &&
                    g_sec_buf[i + 2u] == '\r' && g_sec_buf[i + 3u] == '\n') {
                    hdr_end = (uint16_t)(i + 4u);
                    break;
                }
            }
            if (hdr_end != 0u) {
                uint16_t j;
                for (j = 0; (uint16_t)(j + 15u) < hdr_end; j++) {
                    if ((g_sec_buf[j] == 'C' || g_sec_buf[j] == 'c') &&
                        memcmp(&g_sec_buf[j], "content-length:", 15u) == 0) {
                        uint32_t v = 0;
                        uint16_t k = (uint16_t)(j + 15u);
                        while (k < hdr_end &&
                               (g_sec_buf[k] == ' ' || g_sec_buf[k] == '\t')) {
                            k++;
                        }
                        while (k < hdr_end && g_sec_buf[k] >= '0' &&
                               g_sec_buf[k] <= '9') {
                            v = v * 10u + (uint32_t)(g_sec_buf[k] - '0');
                            k++;
                        }
                        if (v > 0u && v <= (uint32_t)sizeof(g_sec_buf)) {
                            cl = (uint16_t)v;
                            has_cl = 1;
                        }
                        break;
                    }
                }
            }
        }
        if (hdr_end != 0u && has_cl &&
            (uint16_t)(off - hdr_end) >= cl) {
            done = 1;
            closed = 1;
            break;
        }
    }
    ARKTCP_UNUSED(done);

    if (off < 12u) {
        g_tls_ops->close(st);
        return ARKTCP_ERR_CONN;
    }
    if (hdr_end == 0u) {
        g_tls_ops->close(st);
        return ARKTCP_ERR_BUF;
    }
    /* 状态行必须为 HTTP/x.y 200 */
    {
        uint16_t sp = 0;
        uint16_t i;

        for (i = 0; (uint16_t)(i + 1u) < hdr_end && i < 16u; i++) {
            if (g_sec_buf[i] == ' ') {
                sp = i;
                break;
            }
        }
        if (sp == 0u || (uint16_t)(sp + 4u) > hdr_end ||
            memcmp(&g_sec_buf[sp + 1u], "200", 3u) != 0 ||
            memcmp(g_sec_buf, "HTTP/", 5u) != 0) {
            g_tls_ops->close(st);
            return ARKTCP_ERR_NOTFOUND;
        }
    }
    {
        uint16_t body = (uint16_t)(off - hdr_end);
        if (has_cl && body > cl) {
            body = cl;
        }
        if (body < 12u) {
            g_tls_ops->close(st);
            return ARKTCP_ERR_BUF;
        }
        memmove(g_sec_buf, &g_sec_buf[hdr_end], body);
        rc = sec_parse(g_sec_buf, body, id, family, o4, o6);
    }
    g_tls_ops->close(st);
    return rc;
}

arktcp_err_t arktcp_dns_resolve_dot(const char *server, uint16_t port,
                                    const char *name,
                                    arktcp_ip4_addr_t *out_addr)
{
    arktcp_ip4_addr_t ip;

    if (out_addr == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (dot_resolve(server, port, name, 4u, &ip, NULL) != ARKTCP_ERR_OK) {
        return ARKTCP_ERR_NOTFOUND;
    }
    *out_addr = ip;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_dns_resolve_doh(const char *host, uint16_t port,
                                    const char *path, const char *name,
                                    arktcp_ip4_addr_t *out_addr)
{
    arktcp_ip4_addr_t ip;

    if (out_addr == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (doh_resolve(host, port, path, name, 4u, &ip, NULL) != ARKTCP_ERR_OK) {
        return ARKTCP_ERR_NOTFOUND;
    }
    *out_addr = ip;
    return ARKTCP_ERR_OK;
}

#if ARKTCP_CFG_IP6
arktcp_err_t arktcp_dns_resolve_dot6(const char *server, uint16_t port,
                                     const char *name,
                                     arktcp_ip6_addr_t *out_addr)
{
    arktcp_ip6_addr_t ip6;

    if (out_addr == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (dot_resolve(server, port, name, 6u, NULL, &ip6) != ARKTCP_ERR_OK) {
        return ARKTCP_ERR_NOTFOUND;
    }
    *out_addr = ip6;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_dns_resolve_doh6(const char *host, uint16_t port,
                                     const char *path, const char *name,
                                     arktcp_ip6_addr_t *out_addr)
{
    arktcp_ip6_addr_t ip6;

    if (out_addr == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (doh_resolve(host, port, path, name, 6u, NULL, &ip6) != ARKTCP_ERR_OK) {
        return ARKTCP_ERR_NOTFOUND;
    }
    *out_addr = ip6;
    return ARKTCP_ERR_OK;
}
#endif /* ARKTCP_CFG_IP6 */

#else  /* ARKTCP_CFG_DNS_SECURE */

arktcp_err_t arktcp_dns_set_tls(const arktcp_dns_tls_ops_t *ops, void *arg)
{
    ARKTCP_UNUSED(ops);
    ARKTCP_UNUSED(arg);
    return ARKTCP_ERR_VAL;
}

int arktcp_dns_tls_ready(void)
{
    return 0;
}

arktcp_err_t arktcp_dns_resolve_dot(const char *server, uint16_t port,
                                    const char *name,
                                    arktcp_ip4_addr_t *out_addr)
{
    ARKTCP_UNUSED(server);
    ARKTCP_UNUSED(port);
    ARKTCP_UNUSED(name);
    ARKTCP_UNUSED(out_addr);
    return ARKTCP_ERR_VAL;
}

arktcp_err_t arktcp_dns_resolve_doh(const char *host, uint16_t port,
                                    const char *path, const char *name,
                                    arktcp_ip4_addr_t *out_addr)
{
    ARKTCP_UNUSED(host);
    ARKTCP_UNUSED(port);
    ARKTCP_UNUSED(path);
    ARKTCP_UNUSED(name);
    ARKTCP_UNUSED(out_addr);
    return ARKTCP_ERR_VAL;
}

#if ARKTCP_CFG_IP6
arktcp_err_t arktcp_dns_resolve_dot6(const char *server, uint16_t port,
                                     const char *name,
                                     arktcp_ip6_addr_t *out_addr)
{
    ARKTCP_UNUSED(server);
    ARKTCP_UNUSED(port);
    ARKTCP_UNUSED(name);
    ARKTCP_UNUSED(out_addr);
    return ARKTCP_ERR_VAL;
}

arktcp_err_t arktcp_dns_resolve_doh6(const char *host, uint16_t port,
                                     const char *path, const char *name,
                                     arktcp_ip6_addr_t *out_addr)
{
    ARKTCP_UNUSED(host);
    ARKTCP_UNUSED(port);
    ARKTCP_UNUSED(path);
    ARKTCP_UNUSED(name);
    ARKTCP_UNUSED(out_addr);
    return ARKTCP_ERR_VAL;
}
#endif

#endif /* ARKTCP_CFG_DNS_SECURE */

arktcp_err_t arktcp_dns_gethostbyname(const char *name,
                                      arktcp_ip4_addr_t *out_addr,
                                      arktcp_dns_cb_t cb, void *arg)
{
    return dns_resolve(name, 4u, out_addr, NULL, cb, arg, NULL, NULL);
}

#if ARKTCP_CFG_IP6
arktcp_err_t arktcp_dns_gethostbyname6(const char *name,
                                       arktcp_ip6_addr_t *out_addr,
                                       arktcp_dns6_cb_t cb, void *arg)
{
    return dns_resolve(name, 6u, NULL, out_addr, NULL, NULL, cb, arg);
}
#endif

void arktcp_dns_icmp_error(uint16_t src_port, uint16_t dst_port)
{
    ARKTCP_UNUSED(src_port);
    ARKTCP_UNUSED(dst_port);
    /* 端口不可达：让定时器下一轮重发/失败，避免半开查询长期占用 */
}

void arktcp_dns_tmr(uint32_t now_ms)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_DNS_MAX_QUERIES; i++) {
        dns_query_t *q = &g_dns[i];
        arktcp_pbuf_t *p;

        if (!q->used || (q->pcb == NULL && q->tcp == NULL)) {
            continue;
        }
        if ((int32_t)(now_ms - q->next_tx_ms) < 0) {
            continue;
        }
        if (q->retries >= DNS_RETRY_MAX) {
            g_dns_stats.timeouts++;
            dns_finish(q, NULL, NULL);
            continue;
        }
        if (q->tcp_mode) {
            /* TCP 事务不重发查询，只按超时收尾，避免半开连接占资源 */
            q->retries++;
            q->next_tx_ms = now_ms + q->rto_ms;
            q->rto_ms *= 2u;
            continue;
        }
        p = dns_build_query(q);
        if (p != NULL) {
            (void)arktcp_udp_sendto(q->pcb, p, &g_dns_servers[q->server_idx],
                                    DNS_PORT);
        }
        q->retries++;
        q->next_tx_ms = now_ms + q->rto_ms;
        q->rto_ms *= 2u;
    }
}

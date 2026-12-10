/**
* @file arktcp_mdns.c
* @brief mDNS 响应器 + 浏览器实现：5353/224.0.0.251、ff02::fb 上的
*        A/AAAA/PTR/SRV/TXT 应答、公告、探针与 DNS-SD 浏览。
*
* 报文处理流程：收到 UDP 载荷 → 解析 DNS 头部与问题区（名字支持压缩指针）
* → 与本地主机名/服务表逐条比对 → 命中的记录写进应答缓冲 → 按 QU 位选择
* 单播或组播发出。公告走同一套记录构造函数，只是不带问题区。
*
* 另外两条旁路：
*   - QR=1 的响应：检查是否有主机名冲突（A/AAAA 地址不同则改名重探），
*     并把记录分发给 DNS-SD 浏览器；
*   - 查询携带的已知答案（Answer 区）用于抑制重复应答。
*/
#include "arktcp_priv.h"
#include "arktcp_mdns.h"
#include "arktcp_udp.h"
#include "arktcp_udp6.h"
#include "arktcp_netif.h"
#include "arktcp_igmp.h"
#include "arktcp_mld.h"
#include "arktcp_ip6.h"

#include <string.h>

#define MD_TYPE_A     1u
#define MD_TYPE_PTR   12u
#define MD_TYPE_TXT   16u
#define MD_TYPE_AAAA  28u
#define MD_TYPE_SRV   33u
#define MD_TYPE_ANY   255u

#define MD_CLASS_IN    1u
#define MD_CLASS_QU    0x8000u   /* 问题：要求单播应答 */
#define MD_CLASS_FLUSH 0x8000u   /* 记录：cache-flush */

#define MD_HDR_LEN   12u
#define MD_QUERY_MAX 512u
#define MD_NAME_BUF  (ARKTCP_CFG_MDNS_NAME_MAX + 8u)
#define MD_ENUM_NAME "_services._dns-sd._udp.local"

/** 探针/公告节奏（RFC 6762 §8.1：3 次探针间隔 250 ms） */
#define MD_PROBE_COUNT   3u
#define MD_PROBE_MS      250u
#define MD_ANNOUNCE_CNT  3u
/** 浏览器周期性重发 PTR 查询的间隔 */
#define MD_BROWSE_MS     30000u
/** 已知答案抑制表容量 */
#define MD_KA_MAX        8u
/** 一次查询携带的最大问题数 */
#define MD_QD_MAX        16u
/** 冲突改名上限（base-2 … base-10） */
#define MD_RENAME_MAX    10u

#if (ARKTCP_CFG_IP6 && ARKTCP_CFG_MDNS_IP6)
#define MD_IP6_ENABLED 1
#else
#define MD_IP6_ENABLED 0
#endif

static const uint8_t g_md_group_mac[6] = { 0x01, 0x00, 0x5e, 0x00, 0x00, 0xfb };

typedef struct {
    uint8_t used;
    uint16_t port;
    char instance[ARKTCP_CFG_MDNS_NAME_MAX];
    char service[ARKTCP_CFG_MDNS_NAME_MAX];   /* 不含 .local，如 "_http._tcp" */
    char txt[ARKTCP_CFG_MDNS_NAME_MAX];
} md_service_t;

/** 已知答案（仅 A/AAAA，其余类型按类型存在性抑制） */
typedef struct {
    char name[MD_NAME_BUF * 2u];
    uint16_t type;
    uint8_t rdlen;
    uint8_t rdata[16];
} md_ka_t;

/** 一个问题 */
typedef struct {
    char name[MD_NAME_BUF * 2u];
    uint16_t type;
    uint16_t qclass;
} md_question_t;

/** 浏览器结果槽 */
typedef struct {
    uint8_t used;
    uint8_t reported;
    uint16_t port;
    arktcp_ip4_addr_t addr;
    uint8_t has_addr;
    arktcp_ip6_addr_t addr6;
    uint8_t has_addr6;
    char instance[ARKTCP_CFG_MDNS_NAME_MAX];
    char host[ARKTCP_CFG_MDNS_NAME_MAX];
    char txt[ARKTCP_CFG_MDNS_NAME_MAX];
} md_res_t;

typedef struct {
    uint8_t used;
    char service[ARKTCP_CFG_MDNS_NAME_MAX];
    arktcp_mdns_result_cb_t cb;
    void *arg;
    uint32_t next_ms;
    md_res_t res[ARKTCP_CFG_MDNS_BROWSE_RESULTS];
} md_browse_t;

/** 发送源：决定走 IPv4 还是 IPv6 通道 */
typedef struct {
    uint8_t is6;
    arktcp_ip4_addr_t a4;
    arktcp_ip6_addr_t a6;
    uint16_t port;
} md_src_t;

static struct {
    arktcp_udp_pcb_t *pcb;
    arktcp_udp6_pcb_t *pcb6;
    char host[ARKTCP_CFG_MDNS_NAME_MAX];
    char base_host[ARKTCP_CFG_MDNS_NAME_MAX];
    uint8_t rename_seq;
    arktcp_ip4_addr_t ip;
    uint8_t ip_set;
    arktcp_ip6_addr_t ip6;
    uint8_t ip6_set;
    uint8_t pending;       /* 剩余公告次数 */
    uint8_t probe_active;
    uint8_t probe_left;
    uint8_t started;
    uint32_t next_ms;
} g_md;

static md_service_t g_md_svc[ARKTCP_CFG_MDNS_MAX_SERVICES];
static md_browse_t g_md_br[ARKTCP_CFG_MDNS_BROWSE_MAX];
static uint8_t g_md_tx[ARKTCP_CFG_MDNS_BUF];
static md_question_t g_md_q[MD_QD_MAX];
static md_ka_t g_md_ka[MD_KA_MAX];
static arktcp_mdns_stats_t g_md_stats;

static int md_streq_i(const char *a, const char *b);
static int md_inst_fqdn_root(char *dst, uint16_t cap, const char *instance);

static void md_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                    const arktcp_ip4_addr_t *addr, uint16_t port);
#if MD_IP6_ENABLED
static void md_recv6(void *arg, arktcp_udp6_pcb_t *pcb, arktcp_pbuf_t *p,
                     const arktcp_ip6_addr_t *addr, uint16_t port);
#endif

/* ---------------------------------------------------------------- */
/* 写缓冲小工具                                                      */
/* ---------------------------------------------------------------- */
static int md_u16(uint8_t *b, uint16_t cap, uint16_t *pos, uint16_t v)
{
    if ((uint32_t)*pos + 2u > cap) {
        return -1;
    }
    b[(*pos)++] = (uint8_t)(v >> 8);
    b[(*pos)++] = (uint8_t)(v & 0xFFu);
    return 0;
}

static int md_u32(uint8_t *b, uint16_t cap, uint16_t *pos, uint32_t v)
{
    if ((uint32_t)*pos + 4u > cap) {
        return -1;
    }
    b[(*pos)++] = (uint8_t)(v >> 24);
    b[(*pos)++] = (uint8_t)((v >> 16) & 0xFFu);
    b[(*pos)++] = (uint8_t)((v >> 8) & 0xFFu);
    b[(*pos)++] = (uint8_t)(v & 0xFFu);
    return 0;
}

/** 把 "a.b.c" 编码成 DNS 名字（各标签长度 + 内容 + 结尾 0）。 */
static int md_name(uint8_t *b, uint16_t cap, uint16_t *pos, const char *name)
{
    const char *p = name;

    if (name == NULL || *name == '\0') {
        return -1;
    }
    while (*p != '\0') {
        const char *dot = strchr(p, '.');
        uint16_t n = (dot != NULL) ? (uint16_t)(dot - p) : (uint16_t)strlen(p);

        if (n == 0u || n > 63u) {
            return -1;
        }
        if ((uint32_t)*pos + n + 1u > cap) {
            return -1;
        }
        b[(*pos)++] = (uint8_t)n;
        memcpy(&b[*pos], p, n);
        *pos = (uint16_t)(*pos + n);
        if (dot == NULL) {
            break;
        }
        p = dot + 1;
    }
    if ((uint32_t)*pos + 1u > cap) {
        return -1;
    }
    b[(*pos)++] = 0u;
    return 0;
}

/** 资源记录：名字 + 类型 + 类 + TTL + 长度 + 数据。 */
static int md_rr(uint8_t *b, uint16_t cap, uint16_t *pos, const char *name,
                 uint16_t type, uint16_t cls, uint32_t ttl,
                 const uint8_t *rd, uint16_t rdlen)
{
    if (md_name(b, cap, pos, name) != 0 ||
        md_u16(b, cap, pos, type) != 0 ||
        md_u16(b, cap, pos, cls) != 0 ||
        md_u32(b, cap, pos, ttl) != 0 ||
        md_u16(b, cap, pos, rdlen) != 0) {
        return -1;
    }
    if ((uint32_t)*pos + rdlen > cap) {
        return -1;
    }
    if (rdlen > 0u && rd != NULL) {
        memcpy(&b[*pos], rd, rdlen);
    }
    *pos = (uint16_t)(*pos + rdlen);
    return 0;
}

/** dst = a + b + c（b/c 可为 NULL），超长返回 -1。 */
static int md_join(char *dst, uint16_t cap, const char *a, const char *b,
                   const char *c)
{
    uint16_t n = 0;
    const char *parts[3];
    uint8_t i;

    parts[0] = a;
    parts[1] = b;
    parts[2] = c;
    for (i = 0; i < 3u; i++) {
        uint16_t len;

        if (parts[i] == NULL) {
            continue;
        }
        len = (uint16_t)strlen(parts[i]);
        if ((uint32_t)n + len + 1u > cap) {
            return -1;
        }
        memcpy(&dst[n], parts[i], len);
        n = (uint16_t)(n + len);
    }
    dst[n] = '\0';
    return 0;
}

/** 服务类型全名："_http._tcp" → "_http._tcp.local" */
static int md_svc_fqdn(char *dst, uint16_t cap, const char *service)
{
    uint16_t slen = (uint16_t)strlen(service);

    if (slen >= 6u && strcmp(&service[slen - 6u], ".local") == 0) {
        if ((uint32_t)slen + 1u > cap) {
            return -1;
        }
        memcpy(dst, service, slen + 1u);
        return 0;
    }
    return md_join(dst, cap, service, ".local", NULL);
}

/** 实例全名："inst" + "." + "_http._tcp.local" */
static int md_inst_fqdn(char *dst, uint16_t cap, const md_service_t *s)
{
    uint16_t n = (uint16_t)strlen(s->instance);
    uint16_t rest;

    if ((uint32_t)n + 2u > cap) {
        return -1;
    }
    memcpy(dst, s->instance, n);
    dst[n] = '.';
    if (md_svc_fqdn(&dst[n + 1u], (uint16_t)(cap - n - 1u), s->service) != 0) {
        return -1;
    }
    rest = (uint16_t)(strlen(&dst[n + 1u]) + 1u);
    return ((uint32_t)n + 1u + rest <= cap) ? 0 : -1;
}

static int md_host_fqdn(char *dst, uint16_t cap)
{
    if (g_md.host[0] == '\0') {
        return -1;
    }
    return md_join(dst, cap, g_md.host, ".local", NULL);
}

/** 实例名 + ".local"（浏览器的实例全名前缀） */
static int md_inst_fqdn_root(char *dst, uint16_t cap, const char *instance)
{
    return md_join(dst, cap, instance, ".local", NULL);
}

/* ---------------------------------------------------------------- */
/* 记录构造                                                          */
/* ---------------------------------------------------------------- */
/** 找第一个可用的物理网卡（跳过回环与未配置地址的）。 */
static arktcp_netif_t *md_default_netif(void)
{
    arktcp_netif_t *n;

    for (n = arktcp_netif_list(); n != NULL; n = n->next) {
        if ((n->flags & ARKTCP_NETIF_FLAG_LOOPBACK) != 0u) {
            continue;
        }
        if (n->ip.addr == 0u) {
            continue;
        }
        return n;
    }
    return NULL;
}

static arktcp_ip4_addr_t md_local_ip(void)
{
    arktcp_netif_t *n;

    if (g_md.ip_set) {
        return g_md.ip;
    }
    n = md_default_netif();
    if (n != NULL) {
        return n->ip;
    }
    {
        arktcp_ip4_addr_t z;
        z.addr = 0u;
        return z;
    }
}

#if MD_IP6_ENABLED
static arktcp_ip6_addr_t md_local_ip6(void)
{
    arktcp_netif_t *n;
    arktcp_ip6_addr_t z;

    if (g_md.ip6_set) {
        return g_md.ip6;
    }
    memset(&z, 0, sizeof(z));
    n = md_default_netif();
    if (n != NULL) {
        return n->ip6[0].addr;
    }
    return z;
}
#endif

static int md_add_a(uint8_t *b, uint16_t cap, uint16_t *pos)
{
    char host[MD_NAME_BUF];
    arktcp_ip4_addr_t ip = md_local_ip();
    uint8_t rd[4];

    if (md_host_fqdn(host, (uint16_t)sizeof(host)) != 0) {
        return -1;
    }
    rd[0] = (uint8_t)(ip.addr & 0xFFu);
    rd[1] = (uint8_t)((ip.addr >> 8) & 0xFFu);
    rd[2] = (uint8_t)((ip.addr >> 16) & 0xFFu);
    rd[3] = (uint8_t)((ip.addr >> 24) & 0xFFu);
    return md_rr(b, cap, pos, host, MD_TYPE_A,
                 (uint16_t)(MD_CLASS_IN | MD_CLASS_FLUSH),
                 ARKTCP_CFG_MDNS_TTL_HOST, rd, 4u);
}

#if MD_IP6_ENABLED
static int md_add_aaaa(uint8_t *b, uint16_t cap, uint16_t *pos)
{
    char host[MD_NAME_BUF];
    arktcp_ip6_addr_t ip6 = md_local_ip6();

    if (md_host_fqdn(host, (uint16_t)sizeof(host)) != 0) {
        return -1;
    }
    if (arktcp_ip6_addr_is_unspecified(&ip6)) {
        return -1;
    }
    return md_rr(b, cap, pos, host, MD_TYPE_AAAA,
                 (uint16_t)(MD_CLASS_IN | MD_CLASS_FLUSH),
                 ARKTCP_CFG_MDNS_TTL_HOST, ip6.b, 16u);
}
#endif

static int md_add_ptr(uint8_t *b, uint16_t cap, uint16_t *pos,
                      const char *name, const char *target)
{
    uint8_t rd[280];
    uint16_t rdlen = 0;

    if (md_name(rd, (uint16_t)sizeof(rd), &rdlen, target) != 0) {
        return -1;
    }
    return md_rr(b, cap, pos, name, MD_TYPE_PTR, MD_CLASS_IN,
                 ARKTCP_CFG_MDNS_TTL_SVC, rd, rdlen);
}

/** PTR 记录（带已知答案抑制）；返回 1=写入 0=抑制 -1=失败。 */
static int md_emit_ptr(uint8_t *b, uint16_t cap, uint16_t *pos,
                       const char *name, const char *target)
{
    uint8_t rd[280];
    uint16_t rdlen = 0;
    uint8_t i;

    if (md_name(rd, (uint16_t)sizeof(rd), &rdlen, target) != 0) {
        return -1;
    }
    for (i = 0; i < MD_KA_MAX; i++) {
        if (g_md_ka[i].type == MD_TYPE_PTR && g_md_ka[i].rdlen == rdlen &&
            md_streq_i(g_md_ka[i].name, name) &&
            memcmp(g_md_ka[i].rdata, rd, rdlen) == 0) {
            return 0;
        }
    }
    return (md_rr(b, cap, pos, name, MD_TYPE_PTR, MD_CLASS_IN,
                  ARKTCP_CFG_MDNS_TTL_SVC, rd, rdlen) == 0) ? 1 : -1;
}

static int md_add_srv(uint8_t *b, uint16_t cap, uint16_t *pos,
                      const md_service_t *s, const char *inst_fqdn)
{
    uint8_t rd[300];
    uint16_t rdlen = 0;
    char host[MD_NAME_BUF];

    if (md_host_fqdn(host, (uint16_t)sizeof(host)) != 0) {
        return -1;
    }
    if (md_u16(rd, (uint16_t)sizeof(rd), &rdlen, 0u) != 0 ||   /* 优先级 */
        md_u16(rd, (uint16_t)sizeof(rd), &rdlen, 0u) != 0 ||   /* 权重 */
        md_u16(rd, (uint16_t)sizeof(rd), &rdlen, s->port) != 0 ||
        md_name(rd, (uint16_t)sizeof(rd), &rdlen, host) != 0) {
        return -1;
    }
    return md_rr(b, cap, pos, inst_fqdn, MD_TYPE_SRV,
                 (uint16_t)(MD_CLASS_IN | MD_CLASS_FLUSH),
                 ARKTCP_CFG_MDNS_TTL_SVC, rd, rdlen);
}

static int md_add_txt(uint8_t *b, uint16_t cap, uint16_t *pos,
                      const char *inst_fqdn, const char *txt)
{
    uint8_t rd[258];
    uint16_t rdlen;
    uint16_t n = (txt != NULL) ? (uint16_t)strlen(txt) : 0u;

    if (n > 255u) {
        n = 255u;
    }
    rd[0] = (uint8_t)n;
    if (n > 0u) {
        memcpy(&rd[1], txt, n);
    }
    rdlen = (uint16_t)(n + 1u);
    return md_rr(b, cap, pos, inst_fqdn, MD_TYPE_TXT,
                 (uint16_t)(MD_CLASS_IN | MD_CLASS_FLUSH),
                 ARKTCP_CFG_MDNS_TTL_SVC, rd, rdlen);
}

/* ---------------------------------------------------------------- */
/* 发送                                                              */
/* ---------------------------------------------------------------- */
static void md_group4(arktcp_ip4_addr_t *out)
{
    ARKTCP_IP4_ADDR(out, 224, 0, 0, 251);
}

#if MD_IP6_ENABLED
static void md_group6(arktcp_ip6_addr_t *out)
{
    static const uint8_t g[16] = { 0xFF, 0x02, 0, 0, 0, 0, 0, 0,
                                   0, 0, 0, 0, 0, 0, 0, 0xFB };
    memcpy(out->b, g, 16);
}
#endif

static arktcp_err_t md_ensure(void)
{
    arktcp_netif_t *n;
    arktcp_ip4_addr_t group;

    if (g_md.pcb != NULL) {
        return ARKTCP_ERR_OK;
    }
    n = md_default_netif();
    if (n == NULL) {
        return ARKTCP_ERR_IF;
    }
    g_md.pcb = arktcp_udp_new();
    if (g_md.pcb == NULL) {
        return ARKTCP_ERR_MEM;
    }
    (void)arktcp_udp_bind(g_md.pcb, NULL, ARKTCP_MDNS_PORT);
    arktcp_udp_recv(g_md.pcb, md_recv, NULL);
    /* 注意：不能 udp_connect 到组地址——已连接 pcb 只收对端 IP 的报文，
     * 会把其他主机发来的 5353 查询全部丢掉。组播发送统一走 sendto。 */
    md_group4(&group);
    (void)arktcp_igmp_join(n, &group);
#if ARKTCP_CFG_ETH_MCAST_MAC
    (void)arktcp_netif_mcast_mac_add(n, g_md_group_mac);
#endif
    return ARKTCP_ERR_OK;
}

#if MD_IP6_ENABLED
static arktcp_err_t md_ensure6(void)
{
    arktcp_netif_t *n;
    arktcp_ip6_addr_t group;

    if (g_md.pcb6 != NULL) {
        return ARKTCP_ERR_OK;
    }
    n = md_default_netif();
    if (n == NULL) {
        return ARKTCP_ERR_IF;
    }
    g_md.pcb6 = arktcp_udp6_new();
    if (g_md.pcb6 == NULL) {
        return ARKTCP_ERR_MEM;
    }
    (void)arktcp_udp6_bind(g_md.pcb6, NULL, ARKTCP_MDNS_PORT);
    arktcp_udp6_recv(g_md.pcb6, md_recv6, NULL);
    md_group6(&group);
    (void)arktcp_mld_join(n, &group);
    return ARKTCP_ERR_OK;
}
#endif

/** 按 src 指定的协议族发送缓冲内容（src==NULL → IPv4 组播）。 */
static arktcp_err_t md_send(uint16_t len, int unicast, const md_src_t *src)
{
    if (len <= MD_HDR_LEN) {
        return ARKTCP_ERR_OK;
    }
    if (src != NULL && src->is6) {
#if MD_IP6_ENABLED
        arktcp_ip6_addr_t group;
        const arktcp_ip6_addr_t *dst = &src->a6;
        uint16_t port = src->port;

        if (!unicast) {
            md_group6(&group);
            dst = &group;
            port = ARKTCP_MDNS_PORT;
        }
        if (g_md.pcb6 != NULL) {
            return arktcp_udp6_sendto(g_md.pcb6, g_md_tx, len, dst, port, NULL);
        }
#endif
        return ARKTCP_ERR_IF;
    }
    {
        arktcp_pbuf_t *p;
        arktcp_ip4_addr_t group;
        const arktcp_ip4_addr_t *dst = &group;
        uint16_t port = ARKTCP_MDNS_PORT;

        md_group4(&group);
        if (unicast && src != NULL) {
            dst = (const arktcp_ip4_addr_t *)&src->a4;
            port = src->port;
        }
        if (g_md.pcb == NULL) {
            return ARKTCP_ERR_IF;
        }
        p = arktcp_pbuf_alloc_pool_hdr(28);
        if (p == NULL) {
            return ARKTCP_ERR_MEM;
        }
        if (len > p->size) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_MEM;
        }
        memcpy(p->payload, g_md_tx, len);
        p->len = len;
        p->tot_len = len;
        return arktcp_udp_sendto(g_md.pcb, p, dst, port);
    }
}

/** 填好 ANCOUNT 后发送；an=0 时什么都不发。 */
static arktcp_err_t md_flush(uint16_t len, uint16_t an, int unicast,
                             const md_src_t *src)
{
    if (an == 0u || len <= MD_HDR_LEN) {
        return ARKTCP_ERR_OK;
    }
    g_md_tx[6] = (uint8_t)(an >> 8);
    g_md_tx[7] = (uint8_t)(an & 0xFFu);
    return md_send(len, unicast, src);
}

/** 公告：A (+AAAA) + 每个服务 PTR/SRV/TXT。 */
static void md_announce_now(void)
{
    uint16_t pos = MD_HDR_LEN;
    uint16_t an = 0;
    uint8_t i;
    char type_name[MD_NAME_BUF];
    char inst_name[MD_NAME_BUF * 2u];
    char host[MD_NAME_BUF];
    md_src_t s4;

    if (md_ensure() != ARKTCP_ERR_OK) {
        return;
    }
    memset(g_md_tx, 0, MD_HDR_LEN);
    g_md_tx[2] = 0x84u;                       /* QR=1, AA=1 */

    if (md_host_fqdn(host, (uint16_t)sizeof(host)) == 0 &&
        md_add_a(g_md_tx, (uint16_t)sizeof(g_md_tx), &pos) == 0) {
        an++;
    }
#if MD_IP6_ENABLED
    if (md_add_aaaa(g_md_tx, (uint16_t)sizeof(g_md_tx), &pos) == 0) {
        an++;
    }
#endif
    for (i = 0; i < ARKTCP_CFG_MDNS_MAX_SERVICES; i++) {
        md_service_t *s = &g_md_svc[i];

        if (!s->used) {
            continue;
        }
        if (md_svc_fqdn(type_name, (uint16_t)sizeof(type_name),
                        s->service) != 0 ||
            md_inst_fqdn(inst_name, (uint16_t)sizeof(inst_name), s) != 0) {
            continue;
        }
        if (md_add_ptr(g_md_tx, (uint16_t)sizeof(g_md_tx), &pos, type_name,
                       inst_name) != 0) {
            break;
        }
        an++;
        if (md_add_srv(g_md_tx, (uint16_t)sizeof(g_md_tx), &pos, s,
                       inst_name) != 0) {
            break;
        }
        an++;
        if (md_add_txt(g_md_tx, (uint16_t)sizeof(g_md_tx), &pos, inst_name,
                       s->txt) != 0) {
            break;
        }
        an++;
    }
    memset(&s4, 0, sizeof(s4));
    if (md_flush(pos, an, 0, &s4) == ARKTCP_ERR_OK) {
        g_md_stats.announces++;
    }
#if MD_IP6_ENABLED
    if (g_md.ip6_set && md_ensure6() == ARKTCP_ERR_OK) {
        md_src_t s6;

        memset(&s6, 0, sizeof(s6));
        s6.is6 = 1;
        (void)md_flush(pos, an, 0, &s6);
    }
#endif
}

/** 探测：查询 主机名.local 的 ANY 记录（QU 置位，强制组播）。 */
static void md_send_probe(void)
{
    uint16_t pos = MD_HDR_LEN;
    md_src_t s4;

    if (md_ensure() != ARKTCP_ERR_OK) {
        return;
    }
    memset(g_md_tx, 0, MD_HDR_LEN);
    g_md_tx[5] = 1u;                          /* QDCOUNT = 1 */
    {
        char host[MD_NAME_BUF];

        if (md_host_fqdn(host, (uint16_t)sizeof(host)) != 0) {
            return;
        }
        if (md_name(g_md_tx, (uint16_t)sizeof(g_md_tx), &pos, host) != 0) {
            return;
        }
    }
    if (md_u16(g_md_tx, (uint16_t)sizeof(g_md_tx), &pos, MD_TYPE_ANY) != 0 ||
        md_u16(g_md_tx, (uint16_t)sizeof(g_md_tx), &pos,
               (uint16_t)(MD_CLASS_IN | MD_CLASS_QU)) != 0) {
        return;
    }
    memset(&s4, 0, sizeof(s4));
    if (md_send(pos, 0, &s4) == ARKTCP_ERR_OK) {
        g_md_stats.probes++;
    }
}

/* ---------------------------------------------------------------- */
/* 收包：解析与应答                                                  */
/* ---------------------------------------------------------------- */
static uint8_t md_lower(uint8_t c);

/** 大小写不敏感比较（DNS 名字不区分大小写）。 */
static int md_streq_i(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (md_lower((uint8_t)*a) != md_lower((uint8_t)*b)) {
            return 0;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

static uint8_t md_lower(uint8_t c)
{
    if (c >= 'A' && c <= 'Z') {
        return (uint8_t)(c - 'A' + 'a');
    }
    return c;
}

/** 解码（可能带压缩指针的）名字；lower=1 时输出小写点分形式。 */
static int md_read_name_ex(const uint8_t *pkt, uint16_t len, uint16_t *off,
                           char *out, uint16_t cap, int lower)
{
    uint16_t pos = *off;
    uint16_t olen = 0;
    uint16_t after = 0;
    uint8_t jumped = 0;
    uint8_t depth = 0;

    while (pos < len) {
        uint8_t l = pkt[pos];

        if (l == 0u) {
            pos++;
            break;
        }
        if ((l & 0xC0u) == 0xC0u) {
            uint16_t ptr;

            if ((uint32_t)pos + 1u >= len || depth >= 4u) {
                return -1;
            }
            ptr = (uint16_t)(((uint16_t)(l & 0x3Fu) << 8) | pkt[pos + 1u]);
            if (!jumped) {
                after = (uint16_t)(pos + 2u);
                jumped = 1u;
            }
            if (ptr >= pos) {
                return -1;                    /* 只允许向前跳，防止环 */
            }
            pos = ptr;
            depth++;
            continue;
        }
        if (l > 63u || (uint32_t)pos + 1u + l > len) {
            return -1;
        }
        if ((uint32_t)olen + l + 2u > cap) {
            return -1;
        }
        if (olen > 0u) {
            out[olen++] = '.';
        }
        {
            uint16_t i;
            for (i = 0; i < l; i++) {
                out[olen++] = lower ? (char)md_lower(pkt[pos + 1u + i])
                                    : (char)pkt[pos + 1u + i];
            }
        }
        pos = (uint16_t)(pos + 1u + l);
    }
    out[olen] = '\0';
    *off = jumped ? after : pos;
    return 0;
}

/** 解码名字并转小写（比较用）。 */
static int md_read_name(const uint8_t *pkt, uint16_t len, uint16_t *off,
                        char *out, uint16_t cap)
{
    return md_read_name_ex(pkt, len, off, out, cap, 1);
}

static uint16_t md_rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

/* ---------- DNS-SD 浏览器 ---------- */
static void md_br_emit(md_browse_t *b, const md_res_t *r, uint8_t ev,
                       const char *service)
{
    arktcp_mdns_result_t out;

    if (b->cb == NULL) {
        return;
    }
    memset(&out, 0, sizeof(out));
    out.event = ev;
    md_join(out.service, (uint16_t)sizeof(out.service), service, NULL, NULL);
    md_join(out.instance, (uint16_t)sizeof(out.instance), r->instance, NULL,
            NULL);
    md_join(out.host, (uint16_t)sizeof(out.host), r->host, NULL, NULL);
    md_join(out.txt, (uint16_t)sizeof(out.txt), r->txt, NULL, NULL);
    out.port = r->port;
    out.addr = r->addr;
    out.has_addr = r->has_addr;
    out.addr6 = r->addr6;
    out.has_addr6 = r->has_addr6;
    b->cb(&out, b->arg);
}

/** 发一条查询（浏览器用，走组播）。 */
static void md_send_query(const char *name, uint16_t qtype)
{
    uint16_t pos = MD_HDR_LEN;
    md_src_t s4;

    if (md_ensure() != ARKTCP_ERR_OK) {
        return;
    }
    memset(g_md_tx, 0, MD_HDR_LEN);
    g_md_tx[5] = 1u;
    if (md_name(g_md_tx, (uint16_t)sizeof(g_md_tx), &pos, name) != 0 ||
        md_u16(g_md_tx, (uint16_t)sizeof(g_md_tx), &pos, qtype) != 0 ||
        md_u16(g_md_tx, (uint16_t)sizeof(g_md_tx), &pos, MD_CLASS_IN) != 0) {
        return;
    }
    memset(&s4, 0, sizeof(s4));
    (void)md_send(pos, 0, &s4);
}

static md_res_t *md_br_find(md_browse_t *b, const char *instance)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MDNS_BROWSE_RESULTS; i++) {
        if (b->res[i].used && md_streq_i(b->res[i].instance, instance)) {
            return &b->res[i];
        }
    }
    return NULL;
}

static md_res_t *md_br_alloc(md_browse_t *b, const char *instance)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MDNS_BROWSE_RESULTS; i++) {
        if (!b->res[i].used) {
            memset(&b->res[i], 0, sizeof(b->res[i]));
            b->res[i].used = 1u;
            md_join(b->res[i].instance, (uint16_t)sizeof(b->res[i].instance),
                    instance, NULL, NULL);
            return &b->res[i];
        }
    }
    return NULL;
}

/** 拼出实例全名：实例 + 服务类型 + ".local"。 */
static int md_full_inst(char *dst, uint16_t cap, const char *instance,
                        const char *service)
{
    char inst[MD_NAME_BUF * 2u];
    char svc[MD_NAME_BUF];

    if (md_join(inst, (uint16_t)sizeof(inst), instance, ".", NULL) != 0 ||
        md_svc_fqdn(svc, (uint16_t)sizeof(svc), service) != 0) {
        return -1;
    }
    return md_join(dst, cap, inst, svc, NULL);
}

/** PTR 命中：target 为去掉 .local 的“实例.服务类型”。 */
static void md_br_on_ptr(const char *name, const char *target)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MDNS_BROWSE_MAX; i++) {
        md_browse_t *b = &g_md_br[i];
        char svc[MD_NAME_BUF];
        char inst[MD_NAME_BUF];
        md_res_t *r;
        uint16_t tlen;
        uint16_t slen;

        if (!b->used) {
            continue;
        }
        if (md_svc_fqdn(svc, (uint16_t)sizeof(svc), b->service) != 0) {
            continue;
        }
        if (!md_streq_i(name, svc)) {
            continue;
        }
        tlen = (uint16_t)strlen(target);
        slen = (uint16_t)strlen(b->service);
        if (tlen > (uint16_t)(slen + 1u) &&
            target[tlen - slen - 1u] == '.' &&
            md_streq_i(&target[tlen - slen], b->service)) {
            uint16_t ilen = (uint16_t)(tlen - slen - 1u);

            if (ilen >= (uint16_t)sizeof(inst)) {
                ilen = (uint16_t)(sizeof(inst) - 1u);
            }
            memcpy(inst, target, ilen);
            inst[ilen] = '\0';
        } else if (md_join(inst, (uint16_t)sizeof(inst), target, NULL, NULL)
                   != 0) {
            continue;
        }
        r = md_br_find(b, inst);
        if (r == NULL) {
            char q[MD_NAME_BUF * 2u];

            r = md_br_alloc(b, inst);
            if (r == NULL) {
                continue;
            }
            md_br_emit(b, r, ARKTCP_MDNS_EV_FOUND, b->service);
            if (md_full_inst(q, (uint16_t)sizeof(q), inst, b->service) == 0) {
                md_send_query(q, MD_TYPE_SRV);
                md_send_query(q, MD_TYPE_TXT);
                md_send_query(q, MD_TYPE_A);
                md_send_query(q, MD_TYPE_AAAA);
            }
        }
    }
}

/** 在浏览器的结果槽里按实例全名查找。 */
static md_res_t *md_br_by_inst(md_browse_t *b, const char *inst_fqdn,
                               char *service_out)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MDNS_BROWSE_RESULTS; i++) {
        char tmp[MD_NAME_BUF * 2u];

        if (!b->res[i].used) {
            continue;
        }
        if (md_full_inst(tmp, (uint16_t)sizeof(tmp), b->res[i].instance,
                         b->service) != 0) {
            continue;
        }
        if (md_streq_i(tmp, inst_fqdn)) {
            if (service_out != NULL) {
                md_join(service_out, MD_NAME_BUF, b->service, NULL, NULL);
            }
            return &b->res[i];
        }
    }
    return NULL;
}

/** 按主机全名查找浏览器结果（A/AAAA 记录用）。 */
static md_res_t *md_br_by_host(const char *host_fqdn, md_browse_t **bout,
                               char *service_out)
{
    uint8_t i;
    uint8_t k;

    for (i = 0; i < ARKTCP_CFG_MDNS_BROWSE_MAX; i++) {
        md_browse_t *b = &g_md_br[i];

        if (!b->used) {
            continue;
        }
        for (k = 0; k < ARKTCP_CFG_MDNS_BROWSE_RESULTS; k++) {
            char tmp[MD_NAME_BUF * 2u];

            if (!b->res[k].used || b->res[k].host[0] == '\0') {
                continue;
            }
            if (md_join(tmp, (uint16_t)sizeof(tmp), b->res[k].host, ".local",
                        NULL) != 0) {
                continue;
            }
            if (md_streq_i(tmp, host_fqdn)) {
                *bout = b;
                if (service_out != NULL) {
                    md_join(service_out, MD_NAME_BUF, b->service, NULL, NULL);
                }
                return &b->res[k];
            }
        }
    }
    return NULL;
}

/** 处理一条响应记录（冲突检测 + 浏览器分发）。 */
static void md_br_record(const uint8_t *pkt, uint16_t len, uint16_t rd_off,
                         uint16_t rdlen, const char *name, uint16_t type)
{
    uint8_t i;
    char host_fqdn[MD_NAME_BUF];
    int conflict = 0;

    /* 主机名冲突：同名 A/AAAA 但地址不同 */
    if ((type == MD_TYPE_A || type == MD_TYPE_AAAA) &&
        md_host_fqdn(host_fqdn, (uint16_t)sizeof(host_fqdn)) == 0 &&
        md_streq_i(name, host_fqdn)) {
        if (type == MD_TYPE_A && rdlen == 4u) {
            arktcp_ip4_addr_t ip = md_local_ip();

            if (ip.addr != 0u) {
                uint8_t a[4];

                a[0] = (uint8_t)(ip.addr & 0xFFu);
                a[1] = (uint8_t)((ip.addr >> 8) & 0xFFu);
                a[2] = (uint8_t)((ip.addr >> 16) & 0xFFu);
                a[3] = (uint8_t)((ip.addr >> 24) & 0xFFu);
                conflict = (memcmp(a, &pkt[rd_off], 4u) != 0);
            }
        }
#if MD_IP6_ENABLED
        else if (type == MD_TYPE_AAAA && rdlen == 16u) {
            arktcp_ip6_addr_t ip6 = md_local_ip6();

            if (!arktcp_ip6_addr_is_unspecified(&ip6)) {
                conflict = (memcmp(ip6.b, &pkt[rd_off], 16u) != 0);
            }
        }
#endif
        if (conflict) {
            if (g_md.rename_seq < MD_RENAME_MAX && g_md.base_host[0] != '\0') {
                char suf[4];
                uint8_t n = (uint8_t)(g_md.rename_seq + 2u);

                g_md_stats.conflicts++;
                g_md.rename_seq++;
                suf[0] = '-';
                if (n >= 10u) {
                    suf[1] = (char)('0' + (n / 10u));
                    suf[2] = (char)('0' + (n % 10u));
                    suf[3] = '\0';
                } else {
                    suf[1] = (char)('0' + n);
                    suf[2] = '\0';
                }
                (void)md_join(g_md.host, (uint16_t)sizeof(g_md.host),
                              g_md.base_host, suf, NULL);
                g_md.pending = 0u;
                g_md.probe_active = 1u;
                g_md.probe_left = MD_PROBE_COUNT;
                g_md.next_ms = arktcp_port_now_ms();
            }
            return;
        }
    }

    if (type == MD_TYPE_PTR) {
        uint16_t off = rd_off;
        char target[MD_NAME_BUF * 2u];

        if (md_read_name_ex(pkt, len, &off, target, (uint16_t)sizeof(target),
                            0) == 0) {
            uint16_t tlen = (uint16_t)strlen(target);

            if (tlen > 6u && md_streq_i(&target[tlen - 6u], ".local")) {
                target[tlen - 6u] = '\0';
            }
            md_br_on_ptr(name, target);
        }
        return;
    }

    if (type == MD_TYPE_A && rdlen == 4u) {
        md_browse_t *b = NULL;
        char svc[MD_NAME_BUF];
        md_res_t *r = md_br_by_host(name, &b, svc);

        if (r != NULL) {
            arktcp_ip4_addr_t ip;
            const uint8_t *a = &pkt[rd_off];

            ip.addr = (uint32_t)a[0] | ((uint32_t)a[1] << 8) |
                      ((uint32_t)a[2] << 16) | ((uint32_t)a[3] << 24);
            if (!r->has_addr || r->addr.addr != ip.addr) {
                r->addr = ip;
                r->has_addr = 1u;
                md_br_emit(b, r, ARKTCP_MDNS_EV_UPDATED, svc);
            }
        }
        return;
    }

#if MD_IP6_ENABLED
    if (type == MD_TYPE_AAAA && rdlen == 16u) {
        md_browse_t *b = NULL;
        char svc[MD_NAME_BUF];
        md_res_t *r = md_br_by_host(name, &b, svc);

        if (r != NULL) {
            arktcp_ip6_addr_t ip6;

            memcpy(ip6.b, &pkt[rd_off], 16u);
            if (!r->has_addr6 || !arktcp_ip6_addr_eq(&r->addr6, &ip6)) {
                r->addr6 = ip6;
                r->has_addr6 = 1u;
                md_br_emit(b, r, ARKTCP_MDNS_EV_UPDATED, svc);
            }
        }
    }
#endif

    for (i = 0; i < ARKTCP_CFG_MDNS_BROWSE_MAX; i++) {
        md_browse_t *b = &g_md_br[i];
        md_res_t *r;
        char svc[MD_NAME_BUF];

        if (!b->used) {
            continue;
        }
        r = md_br_by_inst(b, name, svc);
        if (r == NULL) {
            continue;
        }
        if (type == MD_TYPE_SRV && rdlen >= 6u) {
            uint16_t off = (uint16_t)(rd_off + 6u);
            char target[MD_NAME_BUF * 2u];
            uint16_t port = md_rd16(&pkt[rd_off + 4u]);
            int changed = 0;

            if (md_read_name_ex(pkt, len, &off, target,
                                (uint16_t)sizeof(target), 0) != 0) {
                continue;
            }
            {
                uint16_t tlen = (uint16_t)strlen(target);

                if (tlen > 6u && md_streq_i(&target[tlen - 6u], ".local")) {
                    target[tlen - 6u] = '\0';
                }
            }
            if (r->port != port) {
                r->port = port;
                changed = 1;
            }
            if (!md_streq_i(r->host, target)) {
                md_join(r->host, (uint16_t)sizeof(r->host), target, NULL, NULL);
                changed = 1;
            }
            if (changed) {
                md_br_emit(b, r, ARKTCP_MDNS_EV_UPDATED, svc);
            }
        } else if (type == MD_TYPE_TXT && rdlen >= 1u) {
            uint8_t n = pkt[rd_off];
            char txt[ARKTCP_CFG_MDNS_NAME_MAX];
            uint8_t k;

            if (n >= (uint8_t)sizeof(txt)) {
                n = (uint8_t)(sizeof(txt) - 1u);
            }
            if ((uint32_t)rd_off + 1u + n > len) {
                continue;
            }
            for (k = 0; k < n; k++) {
                txt[k] = (char)pkt[rd_off + 1u + k];
            }
            txt[n] = '\0';
            if (!md_streq_i(r->txt, txt)) {
                md_join(r->txt, (uint16_t)sizeof(r->txt), txt, NULL, NULL);
                md_br_emit(b, r, ARKTCP_MDNS_EV_UPDATED, svc);
            }
        }
    }
}

/** 应答单个问题；返回追加的记录数（已知答案抑制的不计）。 */
static uint16_t md_answer_q(const char *qname, uint16_t qtype,
                            uint8_t *b, uint16_t cap, uint16_t *pos)
{
    uint16_t an = 0;
    uint8_t i;
    char host[MD_NAME_BUF];

    /* 1) 主机 A / AAAA 记录 */
    if (md_host_fqdn(host, (uint16_t)sizeof(host)) == 0 &&
        md_streq_i(qname, host)) {
        if (qtype == MD_TYPE_A || qtype == MD_TYPE_ANY) {
            arktcp_ip4_addr_t ip = md_local_ip();
            uint8_t rd[4];
            int suppressed = 0;
            uint8_t k;

            rd[0] = (uint8_t)(ip.addr & 0xFFu);
            rd[1] = (uint8_t)((ip.addr >> 8) & 0xFFu);
            rd[2] = (uint8_t)((ip.addr >> 16) & 0xFFu);
            rd[3] = (uint8_t)((ip.addr >> 24) & 0xFFu);
            for (k = 0; k < MD_KA_MAX; k++) {
                if (g_md_ka[k].type == MD_TYPE_A && g_md_ka[k].rdlen == 4u &&
                    md_streq_i(g_md_ka[k].name, host) &&
                    memcmp(g_md_ka[k].rdata, rd, 4u) == 0) {
                    suppressed = 1;
                    break;
                }
            }
            if (!suppressed && md_add_a(b, cap, pos) == 0) {
                an++;
            }
        }
#if MD_IP6_ENABLED
        if (qtype == MD_TYPE_AAAA || qtype == MD_TYPE_ANY) {
            arktcp_ip6_addr_t ip6 = md_local_ip6();
            int suppressed = 0;
            uint8_t k;

            for (k = 0; k < MD_KA_MAX; k++) {
                if (g_md_ka[k].type == MD_TYPE_AAAA &&
                    g_md_ka[k].rdlen == 16u &&
                    md_streq_i(g_md_ka[k].name, host) &&
                    memcmp(g_md_ka[k].rdata, ip6.b, 16u) == 0) {
                    suppressed = 1;
                    break;
                }
            }
            if (!suppressed &&
                md_add_aaaa(b, cap, pos) == 0) {
                an++;
            }
        }
#endif
    }

    /* 2) 服务类型枚举 */
    if (md_streq_i(qname, MD_ENUM_NAME) &&
        (qtype == MD_TYPE_PTR || qtype == MD_TYPE_ANY)) {
        for (i = 0; i < ARKTCP_CFG_MDNS_MAX_SERVICES; i++) {
            char type_name[MD_NAME_BUF];
            int rc;

            if (!g_md_svc[i].used) {
                continue;
            }
            if (md_svc_fqdn(type_name, (uint16_t)sizeof(type_name),
                            g_md_svc[i].service) != 0) {
                continue;
            }
            rc = md_emit_ptr(b, cap, pos, MD_ENUM_NAME, type_name);
            if (rc < 0) {
                break;
            }
            an = (uint16_t)(an + (uint16_t)(rc > 0));
        }
    }

    for (i = 0; i < ARKTCP_CFG_MDNS_MAX_SERVICES; i++) {
        md_service_t *s = &g_md_svc[i];
        char type_name[MD_NAME_BUF];
        char inst_name[MD_NAME_BUF * 2u];

        if (!s->used) {
            continue;
        }
        if (md_svc_fqdn(type_name, (uint16_t)sizeof(type_name),
                        s->service) != 0 ||
            md_inst_fqdn(inst_name, (uint16_t)sizeof(inst_name), s) != 0) {
            continue;
        }
        /* 3) 服务类型 → 实例列表 */
        if (md_streq_i(qname, type_name) &&
            (qtype == MD_TYPE_PTR || qtype == MD_TYPE_ANY)) {
            int rc = md_emit_ptr(b, cap, pos, type_name, inst_name);

            if (rc < 0) {
                break;
            }
            an = (uint16_t)(an + (uint16_t)(rc > 0));
        }
        /* 4) 实例 → SRV / TXT / A / AAAA */
        if (md_streq_i(qname, inst_name)) {
            if ((qtype == MD_TYPE_SRV || qtype == MD_TYPE_ANY) &&
                md_add_srv(b, cap, pos, s, inst_name) == 0) {
                an++;
            }
            if ((qtype == MD_TYPE_TXT || qtype == MD_TYPE_ANY) &&
                md_add_txt(b, cap, pos, inst_name, s->txt) == 0) {
                an++;
            }
            if ((qtype == MD_TYPE_A || qtype == MD_TYPE_ANY) &&
                md_add_a(b, cap, pos) == 0) {
                an++;
            }
#if MD_IP6_ENABLED
            if ((qtype == MD_TYPE_AAAA || qtype == MD_TYPE_ANY) &&
                md_add_aaaa(b, cap, pos) == 0) {
                an++;
            }
#endif
        }
    }
    return an;
}

/** 解析 Answer 区的已知答案（仅 A/AAAA 用于抑制）。 */
static uint8_t md_parse_ka(const uint8_t *pkt, uint16_t len, uint16_t *pos,
                           uint16_t ancount)
{
    uint16_t i;
    uint8_t n = 0;

    memset(g_md_ka, 0, sizeof(g_md_ka));
    for (i = 0; i < ancount && n < MD_KA_MAX; i++) {
        char name[MD_NAME_BUF * 2u];
        uint16_t type;
        uint16_t rdlen;

        if (md_read_name(pkt, len, pos, name, (uint16_t)sizeof(name)) != 0) {
            break;
        }
        if ((uint32_t)*pos + 10u > len) {
            break;
        }
        type = md_rd16(&pkt[*pos]);
        rdlen = md_rd16(&pkt[*pos + 8u]);
        *pos = (uint16_t)(*pos + 10u);
        if ((uint32_t)*pos + rdlen > len) {
            break;
        }
        if ((type == MD_TYPE_A && rdlen == 4u) ||
            (type == MD_TYPE_AAAA && rdlen == 16u)) {
            memcpy(g_md_ka[n].rdata, &pkt[*pos], rdlen);
            g_md_ka[n].rdlen = (uint8_t)rdlen;
            g_md_ka[n].type = type;
            md_join(g_md_ka[n].name, (uint16_t)sizeof(g_md_ka[n].name), name,
                    NULL, NULL);
            n++;
        }
        *pos = (uint16_t)(*pos + rdlen);
    }
    return n;
}

/** 查询处理：问题区解码 → 已知答案 → 逐条应答。 */
static void md_handle_query(const uint8_t *q, uint16_t len,
                            const md_src_t *src)
{
    uint16_t qd;
    uint16_t an;
    uint16_t pos = MD_HDR_LEN;
    uint16_t wpos = MD_HDR_LEN;
    uint16_t total = 0;
    uint16_t i;
    int unicast = 0;

    qd = md_rd16(&q[4]);
    an = md_rd16(&q[6]);
    if (qd == 0u || qd > MD_QD_MAX) {
        g_md_stats.drops++;
        return;
    }
    for (i = 0; i < qd; i++) {
        if (md_read_name(q, len, &pos, g_md_q[i].name,
                         (uint16_t)sizeof(g_md_q[i].name)) != 0) {
            g_md_stats.drops++;
            return;
        }
        if ((uint32_t)pos + 4u > len) {
            g_md_stats.drops++;
            return;
        }
        g_md_q[i].type = md_rd16(&q[pos]);
        g_md_q[i].qclass = md_rd16(&q[pos + 2u]);
        pos = (uint16_t)(pos + 4u);
        if ((g_md_q[i].qclass & MD_CLASS_QU) != 0u) {
            unicast = 1;
        }
    }
    if (an > 0u) {
        (void)md_parse_ka(q, len, &pos, an);
    }

    memset(g_md_tx, 0, MD_HDR_LEN);
    g_md_tx[2] = 0x84u;
    for (i = 0; i < qd; i++) {
        total = (uint16_t)(total +
                md_answer_q(g_md_q[i].name, g_md_q[i].type, g_md_tx,
                            (uint16_t)sizeof(g_md_tx), &wpos));
    }
    if (total == 0u) {
        return;
    }
    /* RFC 6762 §6：mDNS 应答不含问题区（QDCOUNT=0），记录紧随 12 字节头部。 */
    g_md_stats.queries++;
    if (md_flush(wpos, total, unicast, src) == ARKTCP_ERR_OK) {
        g_md_stats.responses++;
    }
}

/** 响应处理：冲突检测 + 浏览器记录分发。 */
static void md_handle_response(const uint8_t *q, uint16_t len,
                               const md_src_t *src)
{
    uint16_t qd = md_rd16(&q[4]);
    uint16_t an = md_rd16(&q[6]);
    uint16_t pos = MD_HDR_LEN;
    uint16_t i;

    ARKTCP_UNUSED(src);
    /* 跳过问题区（探针等） */
    for (i = 0; i < qd; i++) {
        char name[MD_NAME_BUF * 2u];

        if (md_read_name(q, len, &pos, name, (uint16_t)sizeof(name)) != 0) {
            return;
        }
        if ((uint32_t)pos + 4u > len) {
            return;
        }
        pos = (uint16_t)(pos + 4u);
    }
    for (i = 0; i < an; i++) {
        char name[MD_NAME_BUF * 2u];
        uint16_t type;
        uint16_t rdlen;
        uint16_t rd_off;

        if (md_read_name(q, len, &pos, name, (uint16_t)sizeof(name)) != 0) {
            return;
        }
        if ((uint32_t)pos + 10u > len) {
            return;
        }
        type = md_rd16(&q[pos]);
        rdlen = md_rd16(&q[pos + 8u]);
        pos = (uint16_t)(pos + 10u);
        if ((uint32_t)pos + rdlen > len) {
            return;
        }
        rd_off = pos;
        pos = (uint16_t)(pos + rdlen);
        md_br_record(q, len, rd_off, rdlen, name, type);
    }
}

static void md_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                    const arktcp_ip4_addr_t *addr, uint16_t port)
{
    uint8_t q[MD_QUERY_MAX];
    uint16_t len;
    md_src_t src;

    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(pcb);
    if (p == NULL) {
        return;
    }
    len = arktcp_pbuf_totlen(p);
    if (len < MD_HDR_LEN || len > (uint16_t)sizeof(q)) {
        arktcp_pbuf_free(p);
        g_md_stats.drops++;
        return;
    }
    if (arktcp_pbuf_copy_partial(p, q, len, 0u) != len) {
        arktcp_pbuf_free(p);
        g_md_stats.drops++;
        return;
    }
    arktcp_pbuf_free(p);

    memset(&src, 0, sizeof(src));
    src.is6 = 0u;
    if (addr != NULL) {
        src.a4 = *addr;
    }
    src.port = port;

    if ((q[2] & 0x80u) != 0u) {                /* QR=1：应答 */
        md_handle_response(q, len, &src);
        return;
    }
    md_handle_query(q, len, &src);
}

#if MD_IP6_ENABLED
static void md_recv6(void *arg, arktcp_udp6_pcb_t *pcb, arktcp_pbuf_t *p,
                     const arktcp_ip6_addr_t *addr, uint16_t port)
{
    uint8_t q[MD_QUERY_MAX];
    uint16_t len;
    md_src_t src;

    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(pcb);
    if (p == NULL) {
        return;
    }
    len = arktcp_pbuf_totlen(p);
    if (len < MD_HDR_LEN || len > (uint16_t)sizeof(q)) {
        arktcp_pbuf_free(p);
        g_md_stats.drops++;
        return;
    }
    if (arktcp_pbuf_copy_partial(p, q, len, 0u) != len) {
        arktcp_pbuf_free(p);
        g_md_stats.drops++;
        return;
    }
    arktcp_pbuf_free(p);

    memset(&src, 0, sizeof(src));
    src.is6 = 1u;
    if (addr != NULL) {
        src.a6 = *addr;
    }
    src.port = port;

    if ((q[2] & 0x80u) != 0u) {
        md_handle_response(q, len, &src);
        return;
    }
    md_handle_query(q, len, &src);
}
#endif /* MD_IP6_ENABLED */

/* ---------------------------------------------------------------- */
/* 对外接口                                                          */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_mdns_init(void)
{
    if (g_md.pcb != NULL) {
        arktcp_udp_remove(g_md.pcb);
    }
#if MD_IP6_ENABLED
    if (g_md.pcb6 != NULL) {
        arktcp_udp6_remove(g_md.pcb6);
    }
#endif
    memset(g_md_svc, 0, sizeof(g_md_svc));
    memset(g_md_br, 0, sizeof(g_md_br));
    memset(&g_md_stats, 0, sizeof(g_md_stats));
    memset(&g_md, 0, sizeof(g_md));
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_mdns_set_hostname(const char *name)
{
    uint16_t n;

    if (name == NULL) {
        g_md.host[0] = '\0';
        g_md.base_host[0] = '\0';
        return ARKTCP_ERR_OK;
    }
    n = (uint16_t)strlen(name);
    if (n == 0u || n + 7u > (uint16_t)sizeof(g_md.host)) {
        return ARKTCP_ERR_VAL;
    }
    memcpy(g_md.host, name, n + 1u);
    memcpy(g_md.base_host, name, n + 1u);
    g_md.rename_seq = 0u;
    (void)md_ensure();          /* 网卡已就绪时尽早绑定 5353 */
    return ARKTCP_ERR_OK;
}

const char *arktcp_mdns_hostname(void)
{
    return (g_md.host[0] != '\0') ? g_md.host : NULL;
}

arktcp_err_t arktcp_mdns_set_ip(const arktcp_ip4_addr_t *ip)
{
    if (ip == NULL) {
        g_md.ip_set = 0u;
        return ARKTCP_ERR_OK;
    }
    g_md.ip = *ip;
    g_md.ip_set = 1u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_mdns_set_ip6(const arktcp_ip6_addr_t *ip)
{
#if MD_IP6_ENABLED
    if (ip == NULL) {
        g_md.ip6_set = 0u;
        return ARKTCP_ERR_OK;
    }
    g_md.ip6 = *ip;
    g_md.ip6_set = 1u;
    (void)md_ensure6();
    return ARKTCP_ERR_OK;
#else
    ARKTCP_UNUSED(ip);
    return ARKTCP_ERR_AFNOSUPPORT;
#endif
}

arktcp_err_t arktcp_mdns_add_service(const char *instance,
                                     const char *service, uint16_t port,
                                     const char *txt)
{
    uint8_t i;
    md_service_t *s = NULL;

    if (instance == NULL || service == NULL || port == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (strlen(instance) >= (size_t)ARKTCP_CFG_MDNS_NAME_MAX ||
        strlen(service) >= (size_t)ARKTCP_CFG_MDNS_NAME_MAX) {
        return ARKTCP_ERR_VAL;
    }
    if (txt != NULL && strlen(txt) >= (size_t)ARKTCP_CFG_MDNS_NAME_MAX) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_MDNS_MAX_SERVICES; i++) {
        if (g_md_svc[i].used &&
            strcmp(g_md_svc[i].instance, instance) == 0 &&
            strcmp(g_md_svc[i].service, service) == 0) {
            s = &g_md_svc[i];             /* 同名条目视为更新 */
            break;
        }
        if (!g_md_svc[i].used && s == NULL) {
            s = &g_md_svc[i];
        }
    }
    if (s == NULL) {
        return ARKTCP_ERR_MEM;
    }
    memset(s, 0, sizeof(*s));
    s->used = 1u;
    s->port = port;
    memcpy(s->instance, instance, strlen(instance) + 1u);
    memcpy(s->service, service, strlen(service) + 1u);
    if (txt != NULL) {
        memcpy(s->txt, txt, strlen(txt) + 1u);
    }
    (void)md_ensure();
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_mdns_del_service(const char *instance,
                                     const char *service)
{
    uint8_t i;

    if (instance == NULL || service == NULL) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_MDNS_MAX_SERVICES; i++) {
        if (g_md_svc[i].used &&
            strcmp(g_md_svc[i].instance, instance) == 0 &&
            strcmp(g_md_svc[i].service, service) == 0) {
            memset(&g_md_svc[i], 0, sizeof(g_md_svc[i]));
            return ARKTCP_ERR_OK;
        }
    }
    return ARKTCP_ERR_NOTFOUND;
}

arktcp_err_t arktcp_mdns_announce(void)
{
#if ARKTCP_CFG_MDNS_PROBE
    if (g_md.host[0] != '\0') {
        /* RFC 6762 §8.1：先探针，再由 tmr 转公告 */
        g_md.pending = 0u;
        g_md.probe_active = 1u;
        g_md.probe_left = MD_PROBE_COUNT;
        g_md.next_ms = arktcp_port_now_ms();
        md_send_probe();
        g_md.probe_left--;
        g_md.next_ms = arktcp_port_now_ms() + MD_PROBE_MS;
        return ARKTCP_ERR_OK;
    }
#endif
    g_md.pending = (uint8_t)(MD_ANNOUNCE_CNT - 1u);
    g_md.next_ms = arktcp_port_now_ms();
    md_announce_now();
    return ARKTCP_ERR_OK;
}

void arktcp_mdns_tmr(uint32_t now_ms)
{
    uint8_t i;

    if (g_md.probe_active) {
        if ((int32_t)(now_ms - g_md.next_ms) < 0) {
            return;
        }
        if (g_md.probe_left > 0u) {
            md_send_probe();
            g_md.probe_left--;
            g_md.next_ms = now_ms + MD_PROBE_MS;
            return;
        }
        g_md.probe_active = 0u;
        g_md.pending = (uint8_t)(MD_ANNOUNCE_CNT - 1u);
        g_md.next_ms = now_ms + MD_PROBE_MS;
        md_announce_now();
        return;
    }

    if (g_md.pending > 0u && (int32_t)(now_ms - g_md.next_ms) >= 0) {
        md_announce_now();
        g_md.pending--;
        /* 首次 1s、末次 2s */
        g_md.next_ms = now_ms + ((g_md.pending == 0u) ? 2000u : 1000u);
    }

    /* 浏览器周期性重发 PTR 查询 */
    for (i = 0; i < ARKTCP_CFG_MDNS_BROWSE_MAX; i++) {
        md_browse_t *b = &g_md_br[i];
        char svc[MD_NAME_BUF];

        if (!b->used) {
            continue;
        }
        if ((int32_t)(now_ms - b->next_ms) < 0) {
            continue;
        }
        b->next_ms = now_ms + MD_BROWSE_MS;
        if (md_svc_fqdn(svc, (uint16_t)sizeof(svc), b->service) == 0) {
            md_send_query(svc, MD_TYPE_PTR);
        }
    }
}

arktcp_err_t arktcp_mdns_browse_start(const char *service,
                                      arktcp_mdns_result_cb_t cb, void *arg)
{
    uint8_t i;
    md_browse_t *b = NULL;
    char svc[MD_NAME_BUF];

    if (service == NULL || cb == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (strlen(service) >= (size_t)ARKTCP_CFG_MDNS_NAME_MAX) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_MDNS_BROWSE_MAX; i++) {
        if (g_md_br[i].used &&
            md_streq_i(g_md_br[i].service, service)) {
            b = &g_md_br[i];              /* 重复启动视为更新回调 */
            break;
        }
        if (!g_md_br[i].used && b == NULL) {
            b = &g_md_br[i];
        }
    }
    if (b == NULL) {
        return ARKTCP_ERR_MEM;
    }
    if (!b->used) {
        memset(b, 0, sizeof(*b));
        b->used = 1u;
    }
    md_join(b->service, (uint16_t)sizeof(b->service), service, NULL, NULL);
    b->cb = cb;
    b->arg = arg;
    b->next_ms = arktcp_port_now_ms() + MD_BROWSE_MS;
    if (md_svc_fqdn(svc, (uint16_t)sizeof(svc), b->service) == 0) {
        md_send_query(svc, MD_TYPE_PTR);
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_mdns_browse_stop(const char *service)
{
    uint8_t i;

    if (service == NULL) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_MDNS_BROWSE_MAX; i++) {
        if (g_md_br[i].used && md_streq_i(g_md_br[i].service, service)) {
            memset(&g_md_br[i], 0, sizeof(g_md_br[i]));
            return ARKTCP_ERR_OK;
        }
    }
    return ARKTCP_ERR_NOTFOUND;
}

void arktcp_mdns_stats(arktcp_mdns_stats_t *out)
{
    if (out != NULL) {
        *out = g_md_stats;
    }
}

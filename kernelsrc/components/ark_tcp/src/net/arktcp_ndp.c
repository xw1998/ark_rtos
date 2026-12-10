/**
* @file arktcp_ndp.c
* @brief IPv6 邻居发现主机侧：NS/NA 解析、RS/RA 前缀与默认路由。
*/
#include "arktcp_priv.h"
#include "arktcp_ip6.h"
#include "arktcp_ndp.h"
#include "arktcp_mld.h"
#include "arktcp_eth.h"
#include "arktcp_util.h"

#include <string.h>

#if ARKTCP_CFG_IP6

#define NDP_STATE_UNUSED     0u
#define NDP_STATE_INCOMPLETE 1u
#define NDP_STATE_REACHABLE  2u
#define NDP_STATE_STALE      3u
#define NDP_STATE_DELAY      4u
#define NDP_STATE_PROBE      5u

#define NDP_OPT_SLLA 1u
#define NDP_OPT_TLLA 2u
#define NDP_OPT_PREFIX 3u

typedef struct {
    arktcp_netif_t *netif;
    arktcp_ip6_addr_t addr;
    uint8_t mac[6];
    uint8_t state;
    uint8_t retries;          /**< INCOMPLETE 已发 NS 次数 */
    uint8_t probes;           /**< PROBE 已发探测次数 */
    uint8_t is_static;        /**< 静态表项：不老化、不探测 */
    uint32_t ts_ms;
    uint32_t next_ms;
    arktcp_pbuf_t *pending;   /**< 等待解析的报文（以太网头已就绪） */
} ndp_entry_t;

static ndp_entry_t g_ndp[ARKTCP_CFG_NDP_CACHE];

#if ARKTCP_CFG_NDP_RA
static void ndp_ra_reset(void);
static void ndp_ra_tmr(uint32_t now_ms);
#endif

arktcp_err_t arktcp_ndp_init(void)
{
    memset(g_ndp, 0, sizeof(g_ndp));
#if ARKTCP_CFG_NDP_RA
    ndp_ra_reset();
#endif
    return ARKTCP_ERR_OK;
}

static ndp_entry_t *ndp_find(const arktcp_netif_t *netif,
                             const arktcp_ip6_addr_t *addr)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_NDP_CACHE; i++) {
        if (g_ndp[i].state != NDP_STATE_UNUSED &&
            g_ndp[i].netif == netif &&
            arktcp_ip6_addr_eq(&g_ndp[i].addr, addr)) {
            return &g_ndp[i];
        }
    }
    return NULL;
}

static void ndp_free_entry(ndp_entry_t *e)
{
    if (e->pending != NULL) {
        arktcp_pbuf_free(e->pending);
    }
    memset(e, 0, sizeof(*e));
}

static ndp_entry_t *ndp_alloc(const arktcp_netif_t *netif,
                              const arktcp_ip6_addr_t *addr)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_NDP_CACHE; i++) {
        if (g_ndp[i].state == NDP_STATE_UNUSED) {
            memset(&g_ndp[i], 0, sizeof(g_ndp[i]));
            g_ndp[i].netif = (arktcp_netif_t *)netif;
            g_ndp[i].addr = *addr;
            return &g_ndp[i];
        }
    }
    return NULL;
}

/* 表项是否已经学到 MAC（除 INCOMPLETE/UNUSED 外的状态） */
static int ndp_has_mac(const ndp_entry_t *e)
{
    return e->state == NDP_STATE_REACHABLE || e->state == NDP_STATE_STALE ||
           e->state == NDP_STATE_DELAY || e->state == NDP_STATE_PROBE;
}

/* 动态学到一条映射（来自 NS/NA/RA 的 SLLA/TLLA）：先置 STALE，
 * 下次用它发包时进入 DELAY 验证可达性；不覆盖静态表项。 */
static void ndp_learn(arktcp_netif_t *netif, const arktcp_ip6_addr_t *addr,
                      const uint8_t *mac)
{
    ndp_entry_t *e;

    if (netif == NULL || addr == NULL || mac == NULL ||
        arktcp_ip6_addr_is_unspecified(addr)) {
        return;
    }
    e = ndp_find(netif, addr);
    if (e != NULL && e->is_static) {
        return;
    }
    if (e == NULL) {
        e = ndp_alloc(netif, addr);
        if (e == NULL) {
            return;
        }
    }
    memcpy(e->mac, mac, 6);
    if (!ndp_has_mac(e)) {
        e->state = NDP_STATE_STALE;
    }
    e->is_static = 0u;
    e->ts_ms = arktcp_port_now_ms();
}

/* 本机链路本地地址（没有则取第一个地址） */
static const arktcp_ip6_addr_t *ndp_local_src(const arktcp_netif_t *netif)
{
    uint8_t i;

    if (netif == NULL) {
        return NULL;
    }
    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        if (netif->ip6[i].state == ARKTCP_NETIF_IP6_PREFERRED &&
            arktcp_ip6_addr_is_linklocal(&netif->ip6[i].addr)) {
            return &netif->ip6[i].addr;
        }
    }
    return arktcp_netif_ip6_get(netif);
}

/* 发送一条 ICMPv6 报文（已含选项）。src/dst 可为 NULL（自动选择）。 */
static arktcp_err_t ndp_send_icmp6(arktcp_netif_t *netif, uint8_t type,
                                   const arktcp_ip6_addr_t *dst,
                                   const uint8_t *msg, uint16_t len)
{
    arktcp_pbuf_t *p;
    const arktcp_ip6_addr_t *src;
    uint8_t *w;
    uint32_t sum;
    uint16_t csum;

    p = arktcp_ip6_pbuf_alloc(len);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    w = p->payload + ARKTCP_IP6_HDR_LEN;
    memcpy(w, msg, len);

    src = ndp_local_src(netif);
    sum = arktcp_ip6_pseudo_sum(src, dst, len, ARKTCP_IP6_NEXT_ICMP6);
    csum = arktcp_csum(w, len, sum);
    w[2] = (uint8_t)(csum >> 8);
    w[3] = (uint8_t)(csum & 0xFFu);
    ARKTCP_UNUSED(type);

    if (src == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    return arktcp_ip6_output(netif, p, src, dst, ARKTCP_IP6_NEXT_ICMP6, 255u);
}

/* ---------------------------------------------------------------- */
/* NS / NA                                                           */
/* ---------------------------------------------------------------- */
static void ndp_send_ns(arktcp_netif_t *netif,
                        const arktcp_ip6_addr_t *target)
{
    uint8_t msg[32];
    arktcp_ip6_addr_t dst;

    if (netif->hwaddr_len != 6u) {
        return;
    }
    memset(msg, 0, sizeof(msg));
    msg[0] = (uint8_t)ARKTCP_ICMP6_NS;
    memcpy(&msg[8], target->b, ARKTCP_IP6_ADDR_LEN);
    msg[24] = NDP_OPT_SLLA;
    msg[25] = 1u;
    memcpy(&msg[26], netif->hwaddr, 6);

    arktcp_ip6_addr_solicited_node(target, &dst);
    (void)ndp_send_icmp6(netif, ARKTCP_ICMP6_NS, &dst, msg, sizeof(msg));
}

static void ndp_send_na(arktcp_netif_t *netif,
                        const arktcp_ip6_addr_t *target,
                        const arktcp_ip6_addr_t *dst)
{
    uint8_t msg[32];
    arktcp_ip6_addr_t all_nodes;
    arktcp_pbuf_t *p;
    const arktcp_ip6_addr_t *src;
    uint8_t unicast[16];
    uint8_t *w;
    uint32_t sum;
    uint16_t csum;

    if (netif->hwaddr_len != 6u) {
        return;
    }
    memcpy(unicast, target->b, ARKTCP_IP6_ADDR_LEN);
    memset(msg, 0, sizeof(msg));
    msg[0] = (uint8_t)ARKTCP_ICMP6_NA;
    msg[4] = 0x60u;      /* Solicited + Override */
    memcpy(&msg[8], unicast, ARKTCP_IP6_ADDR_LEN);
    msg[24] = NDP_OPT_TLLA;
    msg[25] = 1u;
    memcpy(&msg[26], netif->hwaddr, 6);

    if (dst == NULL || arktcp_ip6_addr_is_unspecified(dst)) {
        arktcp_ip6_addr_all_nodes(&all_nodes);
        dst = &all_nodes;
    }
    p = arktcp_ip6_pbuf_alloc(sizeof(msg));
    if (p == NULL) {
        return;
    }
    w = p->payload + ARKTCP_IP6_HDR_LEN;
    memcpy(w, msg, sizeof(msg));
    src = ndp_local_src(netif);
    if (src == NULL) {
        arktcp_pbuf_free(p);
        return;
    }
    sum = arktcp_ip6_pseudo_sum(src, dst, sizeof(msg), ARKTCP_IP6_NEXT_ICMP6);
    csum = arktcp_csum(w, sizeof(msg), sum);
    w[2] = (uint8_t)(csum >> 8);
    w[3] = (uint8_t)(csum & 0xFFu);
    (void)arktcp_ip6_output(netif, p, src, dst, ARKTCP_IP6_NEXT_ICMP6, 255u);
}

/* ---------------------------------------------------------------- */
/* DAD（重复地址检测）                                               */
/* ---------------------------------------------------------------- */
#if ARKTCP_CFG_IP6_DAD
/* 发送一个 DAD 探测：源 ::（未指定），目的被请求节点组播，不带 SLLA 选项 */
static void ndp_send_dad_ns(arktcp_netif_t *netif,
                            const arktcp_ip6_addr_t *target)
{
    uint8_t msg[24];
    arktcp_ip6_addr_t dst;
    arktcp_ip6_addr_t unspec;
    arktcp_pbuf_t *p;
    uint8_t *w;
    uint32_t sum;
    uint16_t csum;

    if (netif->hwaddr_len != 6u) {
        return;
    }
    memset(msg, 0, sizeof(msg));
    msg[0] = (uint8_t)ARKTCP_ICMP6_NS;
    memcpy(&msg[8], target->b, ARKTCP_IP6_ADDR_LEN);

    memset(unspec.b, 0, ARKTCP_IP6_ADDR_LEN);
    arktcp_ip6_addr_solicited_node(target, &dst);

    p = arktcp_ip6_pbuf_alloc((uint16_t)sizeof(msg));
    if (p == NULL) {
        return;
    }
    w = p->payload + ARKTCP_IP6_HDR_LEN;
    memcpy(w, msg, sizeof(msg));
    sum = arktcp_ip6_pseudo_sum(&unspec, &dst, (uint32_t)sizeof(msg),
                                ARKTCP_IP6_NEXT_ICMP6);
    csum = arktcp_csum(w, (uint16_t)sizeof(msg), sum);
    w[2] = (uint8_t)(csum >> 8);
    w[3] = (uint8_t)(csum & 0xFFu);
    (void)arktcp_ip6_output(netif, p, &unspec, &dst,
                            ARKTCP_IP6_NEXT_ICMP6, 255u);
}

void arktcp_ndp_dad_start(arktcp_netif_t *netif, uint8_t idx)
{
    arktcp_netif_ip6_t *e;

    if (netif == NULL || idx >= ARKTCP_CFG_IP6_ADDRS) {
        return;
    }
    e = &netif->ip6[idx];
    if (e->state != ARKTCP_NETIF_IP6_TENTATIVE) {
        return;
    }
    e->dad_probes = 1u;
    e->dad_ms = arktcp_port_now_ms() + (uint32_t)ARKTCP_CFG_IP6_DAD_MS;
    ndp_send_dad_ns(netif, &e->addr);
}

/* 定时器侧：探测重发与转正 */
static void ndp_dad_tmr(uint32_t now_ms)
{
    arktcp_netif_t *n;

    for (n = arktcp_netif_list(); n != NULL; n = n->next) {
        uint8_t i;
        for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
            arktcp_netif_ip6_t *e = &n->ip6[i];
            if (e->state != ARKTCP_NETIF_IP6_TENTATIVE) {
                continue;
            }
            if ((int32_t)(now_ms - e->dad_ms) < 0) {
                continue;
            }
            if (e->dad_probes < (uint8_t)ARKTCP_CFG_IP6_DAD_PROBES) {
                e->dad_probes++;
                e->dad_ms = now_ms + (uint32_t)ARKTCP_CFG_IP6_DAD_MS;
                ndp_send_dad_ns(n, &e->addr);
            } else {
                e->state = ARKTCP_NETIF_IP6_PREFERRED;   /* DAD 通过 */
                e->dad_probes = 0u;
            }
        }
    }
}
#endif /* ARKTCP_CFG_IP6_DAD */

/* NUD 探测：向邻居的单播地址发 NS（不带选项），用于 PROBE 状态验证可达性 */
static void ndp_send_probe(arktcp_netif_t *netif,
                           const arktcp_ip6_addr_t *target)
{
    uint8_t msg[24];

    memset(msg, 0, sizeof(msg));
    msg[0] = (uint8_t)ARKTCP_ICMP6_NS;
    memcpy(&msg[8], target->b, ARKTCP_IP6_ADDR_LEN);
    (void)ndp_send_icmp6(netif, ARKTCP_ICMP6_NS, target, msg, sizeof(msg));
}

/* ---------------------------------------------------------------- */
/* 邻居表                                                            */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_ndp_output(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip6_addr_t *dst)
{
    ndp_entry_t *e;
    uint32_t now;

    if (netif == NULL || dst == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    now = arktcp_port_now_ms();
    e = ndp_find(netif, dst);
    if (e != NULL && ndp_has_mac(e)) {
#if ARKTCP_CFG_NDP_NUD
        /* REACHABLE 到期先转 STALE；用 STALE 发包时进入 DELAY，
         * 由定时器升为 PROBE，在后台验证可达性（RFC 4861 7.3.2） */
        if (e->state == NDP_STATE_REACHABLE && !e->is_static &&
            (uint32_t)(now - e->ts_ms) >=
                (uint32_t)ARKTCP_CFG_NDP_MAXAGE_MS) {
            e->state = NDP_STATE_STALE;
        }
        if (e->state == NDP_STATE_STALE && !e->is_static) {
            e->state = NDP_STATE_DELAY;
            e->next_ms = now + (uint32_t)ARKTCP_CFG_NDP_DELAY_MS;
        }
        return arktcp_eth_output(netif, p, e->mac, ARKTCP_ETH_TYPE_IPV6);
#else
        /* 无 NUD：可达态超时后直接重新解析 */
        if (e->state != NDP_STATE_REACHABLE || e->is_static ||
            (uint32_t)(now - e->ts_ms) <
                (uint32_t)ARKTCP_CFG_NDP_MAXAGE_MS) {
            return arktcp_eth_output(netif, p, e->mac, ARKTCP_ETH_TYPE_IPV6);
        }
        ndp_free_entry(e);
        e = NULL;
#endif
    }
    if (e != NULL) {
        /* 已有请求在途：只保留最早的那一个报文，避免无界排队 */
        arktcp_pbuf_free(e->pending);
        e->pending = p;
        return ARKTCP_ERR_OK;
    }
    e = ndp_alloc(netif, dst);
    if (e == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_MEM;
    }
    e->state = NDP_STATE_INCOMPLETE;
    e->retries = 0u;
    e->ts_ms = now;
    e->next_ms = now + (uint32_t)ARKTCP_CFG_NDP_RETRY_MS;
    e->pending = p;
    ndp_send_ns(netif, dst);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_ndp_add_static(arktcp_netif_t *netif,
                                   const arktcp_ip6_addr_t *addr,
                                   const uint8_t *mac)
{
    ndp_entry_t *e;

    if (netif == NULL || addr == NULL || mac == NULL) {
        return ARKTCP_ERR_VAL;
    }
    e = ndp_find(netif, addr);
    if (e == NULL) {
        e = ndp_alloc(netif, addr);
        if (e == NULL) {
            return ARKTCP_ERR_MEM;
        }
    }
    if (e->pending != NULL) {
        arktcp_pbuf_free(e->pending);
        e->pending = NULL;
    }
    memcpy(e->mac, mac, 6);
    e->state = NDP_STATE_REACHABLE;
    e->is_static = 1u;
    e->ts_ms = arktcp_port_now_ms();
    e->retries = 0u;
    e->probes = 0u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_ndp_lookup(arktcp_netif_t *netif,
                               const arktcp_ip6_addr_t *addr, uint8_t *mac)
{
    ndp_entry_t *e;

    e = ndp_find(netif, addr);
    if (e == NULL || !ndp_has_mac(e)) {
        return ARKTCP_ERR_NOTFOUND;
    }
    if (mac != NULL) {
        memcpy(mac, e->mac, 6);
    }
    return ARKTCP_ERR_OK;
}

int arktcp_ndp_state(const arktcp_netif_t *netif,
                     const arktcp_ip6_addr_t *addr)
{
    ndp_entry_t *e;

    if (netif == NULL || addr == NULL) {
        return 0;
    }
    e = ndp_find(netif, addr);
    return e != NULL ? (int)e->state : 0;
}

void arktcp_ndp_confirm(arktcp_netif_t *netif,
                        const arktcp_ip6_addr_t *addr)
{
    ndp_entry_t *e;

    if (netif == NULL || addr == NULL) {
        return;
    }
    e = ndp_find(netif, addr);
    if (e != NULL && ndp_has_mac(e)) {
        e->state = NDP_STATE_REACHABLE;
        e->ts_ms = arktcp_port_now_ms();
        e->retries = 0u;
        e->probes = 0u;
    }
}

void arktcp_ndp_flush(arktcp_netif_t *netif)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_NDP_CACHE; i++) {
        if (g_ndp[i].state != NDP_STATE_UNUSED && g_ndp[i].netif == netif) {
            ndp_free_entry(&g_ndp[i]);
        }
    }
}

void arktcp_ndp_tmr(uint32_t now_ms)
{
    uint8_t i;

#if ARKTCP_CFG_NDP_RA
    ndp_ra_tmr(now_ms);
#endif
#if ARKTCP_CFG_IP6_DAD
    ndp_dad_tmr(now_ms);
#endif
    for (i = 0; i < ARKTCP_CFG_NDP_CACHE; i++) {
        ndp_entry_t *e = &g_ndp[i];
        switch (e->state) {
        case NDP_STATE_INCOMPLETE:
            if ((int32_t)(now_ms - e->next_ms) < 0) {
                break;
            }
            if (e->retries < (uint8_t)ARKTCP_CFG_NDP_RETRIES) {
                e->retries++;
                e->next_ms = now_ms + (uint32_t)ARKTCP_CFG_NDP_RETRY_MS;
                ndp_send_ns(e->netif, &e->addr);
            } else {
                ndp_free_entry(e);    /* 解析失败：丢弃排队报文 */
            }
            break;
        case NDP_STATE_REACHABLE:
            if (e->is_static) {
                break;
            }
#if ARKTCP_CFG_NDP_NUD
            if ((uint32_t)(now_ms - e->ts_ms) >=
                (uint32_t)ARKTCP_CFG_NDP_MAXAGE_MS) {
                e->state = NDP_STATE_STALE;   /* 保留 MAC，下次发送时验证 */
            }
#else
            if ((uint32_t)(now_ms - e->ts_ms) >=
                (uint32_t)ARKTCP_CFG_NDP_MAXAGE_MS) {
                ndp_free_entry(e);    /* 无 NUD：老化后重新解析 */
            }
#endif
            break;
#if ARKTCP_CFG_NDP_NUD
        case NDP_STATE_DELAY:
            if (e->is_static || (int32_t)(now_ms - e->next_ms) < 0) {
                break;
            }
            e->state = NDP_STATE_PROBE;
            e->probes = 1u;
            e->next_ms = now_ms + (uint32_t)ARKTCP_CFG_NDP_PROBE_MS;
            ndp_send_probe(e->netif, &e->addr);
            break;
        case NDP_STATE_PROBE:
            if (e->is_static || (int32_t)(now_ms - e->next_ms) < 0) {
                break;
            }
            if (e->probes < (uint8_t)ARKTCP_CFG_NDP_PROBE_MAX) {
                e->probes++;
                e->next_ms = now_ms + (uint32_t)ARKTCP_CFG_NDP_PROBE_MS;
                ndp_send_probe(e->netif, &e->addr);
            } else {
                ndp_free_entry(e);    /* 确认不可达：删除表项 */
            }
            break;
#endif
        default:
            break;
        }
    }
}

/* ---------------------------------------------------------------- */
/* RS / RA                                                           */
/* ---------------------------------------------------------------- */
void arktcp_ndp_send_rs(arktcp_netif_t *netif)
{
    uint8_t msg[16];
    arktcp_ip6_addr_t all_routers;

    if (netif == NULL || netif->hwaddr_len != 6u) {
        return;
    }
    memset(msg, 0, sizeof(msg));
    msg[0] = (uint8_t)ARKTCP_ICMP6_RS;
    msg[8] = NDP_OPT_SLLA;
    msg[9] = 1u;
    memcpy(&msg[10], netif->hwaddr, 6);

    memset(all_routers.b, 0, ARKTCP_IP6_ADDR_LEN);
    all_routers.b[0] = 0xFFu;
    all_routers.b[1] = 0x02u;
    all_routers.b[15] = 0x02u;
    (void)ndp_send_icmp6(netif, ARKTCP_ICMP6_RS, &all_routers, msg,
                         sizeof(msg));
}

#if ARKTCP_CFG_NDP_RA
/* ---------------------------------------------------------------- */
/* 路由器侧：路由器广告（RA）发送                                    */
/* ---------------------------------------------------------------- */
#define NDP_OPT_MTU    5u
#define NDP_OPT_RDNSS  25u

typedef struct ndp_ra_state {
    arktcp_netif_t *netif;
    arktcp_ra_cfg_t cfg;
    uint32_t next_ms;
    uint32_t last_sol_ms;   /* 上次应答 RS 的时刻（1s 节流，RFC 4861 6.2.6） */
    uint8_t used;
} ndp_ra_state_t;

static ndp_ra_state_t g_ra[ARKTCP_CFG_NDP_RA_ROUTERS];

static void ndp_ra_reset(void)
{
    memset(g_ra, 0, sizeof(g_ra));
}

/* 找不到网卡上带前缀的全局地址时，PIO 关闭，只发 SLLA/MTU */
static void ndp_ra_defaults(arktcp_netif_t *netif, arktcp_ra_cfg_t *cfg)
{
    uint8_t i;

    memset(cfg, 0, sizeof(*cfg));
    cfg->router_lifetime_s = (uint16_t)ARKTCP_CFG_NDP_RA_LIFETIME_S;
    cfg->valid_s = (uint32_t)ARKTCP_CFG_NDP_RA_VALID_S;
    cfg->preferred_s = (uint32_t)ARKTCP_CFG_NDP_RA_PREFERRED_S;
    cfg->interval_ms = (uint32_t)ARKTCP_CFG_NDP_RA_INTERVAL_MS;
    cfg->send_mtu = 1u;
    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        if (netif->ip6[i].state != ARKTCP_NETIF_IP6_PREFERRED ||
            netif->ip6[i].prefix_len == 0u ||
            arktcp_ip6_addr_is_linklocal(&netif->ip6[i].addr)) {
            continue;
        }
        cfg->prefix = netif->ip6[i].addr;
        cfg->prefix_len = netif->ip6[i].prefix_len;
        break;
    }
}

static void ndp_ra_send_to(arktcp_netif_t *netif, const arktcp_ra_cfg_t *cfg,
                           const arktcp_ip6_addr_t *dst)
{
    uint8_t msg[96];
    uint16_t off = 16u;
    uint16_t lifetime = cfg->router_lifetime_s;
    uint8_t flags = 0u;
    arktcp_ip6_addr_t all_nodes;

    if (netif == NULL || netif->hwaddr_len != 6u) {
        return;
    }
    memset(msg, 0, sizeof(msg));
    msg[0] = (uint8_t)ARKTCP_ICMP6_RA;
    msg[4] = (uint8_t)ARKTCP_CFG_IP6_HOPLIMIT;   /* Current Hop Limit */
    if (cfg->managed != 0u) {
        flags = (uint8_t)(flags | 0x80u);
    }
    if (cfg->other != 0u) {
        flags = (uint8_t)(flags | 0x40u);
    }
    msg[5] = flags;
    msg[6] = (uint8_t)(lifetime >> 8);
    msg[7] = (uint8_t)(lifetime & 0xFFu);
    /* Reachable Time / Retrans Timer 留 0：由主机自行决定 */

    /* Source Link-Layer Address */
    msg[off] = NDP_OPT_SLLA;
    msg[off + 1u] = 1u;
    memcpy(&msg[off + 2u], netif->hwaddr, 6);
    off = (uint16_t)(off + 8u);

    /* MTU */
    if (cfg->send_mtu != 0u) {
        uint16_t mtu = netif->ip6_mtu != 0u ? netif->ip6_mtu : netif->mtu;
        msg[off] = NDP_OPT_MTU;
        msg[off + 1u] = 1u;
        msg[off + 4u] = (uint8_t)(mtu >> 8);
        msg[off + 5u] = (uint8_t)(mtu & 0xFFu);
        off = (uint16_t)(off + 8u);
    }

    /* Prefix Information：L=1（on-link）A=1（自治配置） */
    if (cfg->prefix_len != 0u) {
        msg[off] = NDP_OPT_PREFIX;
        msg[off + 1u] = 4u;
        msg[off + 2u] = cfg->prefix_len;
        msg[off + 3u] = 0xC0u;
        msg[off + 4u] = (uint8_t)(cfg->valid_s >> 24);
        msg[off + 5u] = (uint8_t)(cfg->valid_s >> 16);
        msg[off + 6u] = (uint8_t)(cfg->valid_s >> 8);
        msg[off + 7u] = (uint8_t)(cfg->valid_s & 0xFFu);
        msg[off + 8u] = (uint8_t)(cfg->preferred_s >> 24);
        msg[off + 9u] = (uint8_t)(cfg->preferred_s >> 16);
        msg[off + 10u] = (uint8_t)(cfg->preferred_s >> 8);
        msg[off + 11u] = (uint8_t)(cfg->preferred_s & 0xFFu);
        memcpy(&msg[off + 16u], cfg->prefix.b, ARKTCP_IP6_ADDR_LEN);
        /* 前缀长度之外的位必须为 0（RFC 4861 4.6.2） */
        if (cfg->prefix_len < 128u) {
            uint8_t fb = (uint8_t)(cfg->prefix_len / 8u);
            uint8_t bits = (uint8_t)(cfg->prefix_len % 8u);
            if (bits != 0u && fb < ARKTCP_IP6_ADDR_LEN) {
                msg[off + 16u + fb] =
                    (uint8_t)(msg[off + 16u + fb] &
                              (uint8_t)(0xFFu << (8u - bits)));
                fb++;
            }
            while (fb < ARKTCP_IP6_ADDR_LEN) {
                msg[off + 16u + fb] = 0u;
                fb++;
            }
        }
        off = (uint16_t)(off + 32u);
    }

    /* Recursive DNS Server */
    if (cfg->send_rdnss != 0u) {
        msg[off] = NDP_OPT_RDNSS;
        msg[off + 1u] = 3u;
        msg[off + 2u] = (uint8_t)(lifetime >> 8);
        msg[off + 3u] = (uint8_t)(lifetime & 0xFFu);
        memcpy(&msg[off + 8u], cfg->dns.b, ARKTCP_IP6_ADDR_LEN);
        off = (uint16_t)(off + 24u);
    }

    memset(all_nodes.b, 0, ARKTCP_IP6_ADDR_LEN);
    all_nodes.b[0] = 0xFFu;
    all_nodes.b[1] = 0x02u;
    all_nodes.b[15] = 0x01u;      /* ff02::1 */
    (void)ndp_send_icmp6(netif, ARKTCP_ICMP6_RA,
                         dst != NULL ? dst : &all_nodes, msg, off);
}

static ndp_ra_state_t *ndp_ra_find(const arktcp_netif_t *netif)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_NDP_RA_ROUTERS; i++) {
        if (g_ra[i].used != 0u && g_ra[i].netif == netif) {
            return &g_ra[i];
        }
    }
    return NULL;
}

/* 收到 RS（RFC 4861 6.2.6）：单播回一份 RA，1s 内不重复应答。
 * RS 若带 Source Link-Layer Address，先记入邻居表，避免单播依赖 NS 解析。 */
static void ndp_handle_rs(arktcp_netif_t *netif,
                          const arktcp_ip6_addr_t *src,
                          const uint8_t *msg, uint16_t len)
{
    ndp_ra_state_t *st = ndp_ra_find(netif);
    uint32_t now;

    if (st == NULL) {
        return;                     /* 本机不是该网卡上的路由器 */
    }
    if (arktcp_ip6_addr_is_unspecified(src) ||
        arktcp_ip6_addr_is_multicast(src)) {
        return;
    }
    if (len >= 16u && msg[8] == NDP_OPT_SLLA && msg[9] == 1u) {
        ndp_learn(netif, src, &msg[10]);
    } else if (len >= 16u && msg[8] == NDP_OPT_TLLA && msg[9] == 1u) {
        ndp_learn(netif, src, &msg[10]);
    }
    now = arktcp_port_now_ms();
    if (st->last_sol_ms != 0u &&
        (int32_t)(now - st->last_sol_ms) < 1000) {
        return;
    }
    st->last_sol_ms = now;
    ndp_ra_send_to(netif, &st->cfg, src);
}

arktcp_err_t arktcp_ndp_ra_start(arktcp_netif_t *netif,
                                 const arktcp_ra_cfg_t *cfg)
{
    ndp_ra_state_t *st;

    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    st = ndp_ra_find(netif);
    if (st == NULL) {
        uint8_t i;
        for (i = 0; i < ARKTCP_CFG_NDP_RA_ROUTERS; i++) {
            if (g_ra[i].used == 0u) {
                st = &g_ra[i];
                break;
            }
        }
    }
    if (st == NULL) {
        return ARKTCP_ERR_MEM;
    }
    st->netif = netif;
    st->used = 1u;
    if (cfg != NULL) {
        st->cfg = *cfg;
    } else {
        ndp_ra_defaults(netif, &st->cfg);
    }
    if (st->cfg.interval_ms == 0u) {
        st->cfg.interval_ms = (uint32_t)ARKTCP_CFG_NDP_RA_INTERVAL_MS;
    }
    st->next_ms = arktcp_port_now_ms() + st->cfg.interval_ms;
#if ARKTCP_CFG_MLD
    {
        arktcp_ip6_addr_t all_routers;
        memset(all_routers.b, 0, ARKTCP_IP6_ADDR_LEN);
        all_routers.b[0] = 0xFFu;
        all_routers.b[1] = 0x02u;
        all_routers.b[15] = 0x02u;
        (void)arktcp_mld_join(netif, &all_routers);
    }
#endif
    ndp_ra_send_to(netif, &st->cfg, NULL);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_ndp_ra_update(arktcp_netif_t *netif,
                                  const arktcp_ra_cfg_t *cfg)
{
    return arktcp_ndp_ra_start(netif, cfg);
}

void arktcp_ndp_ra_send(arktcp_netif_t *netif)
{
    ndp_ra_state_t *st = ndp_ra_find(netif);

    if (st == NULL) {
        arktcp_ra_cfg_t cfg;
        if (netif == NULL) {
            return;
        }
        ndp_ra_defaults(netif, &cfg);
        ndp_ra_send_to(netif, &cfg, NULL);
        return;
    }
    ndp_ra_send_to(netif, &st->cfg, NULL);
}

void arktcp_ndp_ra_stop(arktcp_netif_t *netif)
{
    ndp_ra_state_t *st = ndp_ra_find(netif);

    if (st != NULL) {
        memset(st, 0, sizeof(*st));
#if ARKTCP_CFG_MLD
        {
            arktcp_ip6_addr_t all_routers;
            memset(all_routers.b, 0, ARKTCP_IP6_ADDR_LEN);
            all_routers.b[0] = 0xFFu;
            all_routers.b[1] = 0x02u;
            all_routers.b[15] = 0x02u;
            (void)arktcp_mld_leave(netif, &all_routers);
        }
#endif
    }
}

int arktcp_ndp_ra_active(const arktcp_netif_t *netif)
{
    return ndp_ra_find(netif) != NULL ? 1 : 0;
}

/* 由 arktcp_ndp_tmr 驱动：到点发送，并按配置间隔推进 */
static void ndp_ra_tmr(uint32_t now_ms)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_NDP_RA_ROUTERS; i++) {
        ndp_ra_state_t *st = &g_ra[i];
        if (st->used == 0u ||
            (int32_t)(now_ms - st->next_ms) < 0) {
            continue;
        }
        st->next_ms = now_ms + st->cfg.interval_ms;
        ndp_ra_send_to(st->netif, &st->cfg, NULL);
    }
}
#endif /* ARKTCP_CFG_NDP_RA */

/* 用 RA 前缀 + 接口标识生成本地地址 */
static void ndp_add_ra_prefix(arktcp_netif_t *netif,
                              const arktcp_ip6_addr_t *prefix,
                              uint8_t prefix_len)
{
    arktcp_ip6_addr_t addr;
    const arktcp_ip6_addr_t *ll;
    uint8_t start;
    uint8_t i;

    if (prefix_len == 0u || prefix_len > 128u ||
        arktcp_ip6_addr_is_linklocal(prefix) ||
        arktcp_ip6_addr_is_multicast(prefix) ||
        arktcp_ip6_addr_is_unspecified(prefix)) {
        return;
    }
    ll = ndp_local_src(netif);
    if (ll == NULL) {
        return;
    }
    addr = *prefix;
    start = (uint8_t)((prefix_len + 7u) / 8u);
    for (i = start; i < ARKTCP_IP6_ADDR_LEN; i++) {
        addr.b[i] = ll->b[i];
    }
    if (!arktcp_netif_ip6_has(netif, &addr)) {
#if ARKTCP_CFG_IP6_DAD
        (void)arktcp_netif_ip6_add_dad(netif, &addr, prefix_len);
#else
        (void)arktcp_netif_ip6_add(netif, &addr, prefix_len);
#endif
    }
}

static void ndp_handle_ra(arktcp_netif_t *netif,
                          const arktcp_ip6_addr_t *src,
                          const uint8_t *msg, uint16_t len)
{
    uint16_t router_lifetime;
    uint16_t off;
    uint8_t learn_mac[6];
    int have_mac = 0;

    if (len < 16u) {
        return;
    }
    router_lifetime = (uint16_t)(((uint16_t)msg[6] << 8) | msg[7]);
    off = 16u;
    while (off + 8u <= len) {
        uint8_t otype = msg[off];
        uint8_t olen = msg[off + 1u];
        uint16_t olen_bytes;

        if (olen == 0u) {
            break;
        }
        olen_bytes = (uint16_t)(olen * 8u);
        if (off + olen_bytes > len) {
            break;
        }
        if (otype == NDP_OPT_SLLA && olen_bytes >= 8u) {
            memcpy(learn_mac, &msg[off + 2], 6);
            have_mac = 1;
        } else if (otype == NDP_OPT_PREFIX && olen_bytes >= 32u) {
            uint8_t plen = msg[off + 2];
            uint8_t flags = msg[off + 3];
            arktcp_ip6_addr_t prefix;
            memcpy(prefix.b, &msg[off + 16], ARKTCP_IP6_ADDR_LEN);
            if ((flags & 0xC0u) == 0xC0u) {   /* L + A */
                ndp_add_ra_prefix(netif, &prefix, plen);
            }
        }
        off = (uint16_t)(off + olen_bytes);
    }
    if (router_lifetime > 0u && arktcp_ip6_addr_is_linklocal(src)) {
        arktcp_netif_ip6_set_gw(netif, src);
    } else if (router_lifetime == 0u && netif->ip6_gw_used &&
               arktcp_ip6_addr_eq(&netif->ip6_gw, src)) {
        arktcp_netif_ip6_set_gw(netif, NULL);
    }
    if (have_mac) {
        ndp_learn(netif, src, learn_mac);
    }
}

/* ---------------------------------------------------------------- */
/* 输入                                                              */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_ndp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                              const arktcp_ip6_addr_t *src,
                              const arktcp_ip6_addr_t *dst)
{
    uint8_t msg[128];
    uint16_t len;
    uint8_t type;
    arktcp_ip6_addr_t target;

    if (netif == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    len = p->tot_len;
    /* RS 最短 8 字节（无选项），NS/NA 需要 24 字节；先按最小长度放行，
     * 再按消息类型做各自的长度校验。 */
    if (len < 8u || len > sizeof(msg)) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    if (arktcp_pbuf_copy_partial(p, msg, len, 0) != len) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    /* ICMPv6 校验和 */
    {
        uint32_t sum = arktcp_ip6_pseudo_sum(src, dst, p->tot_len,
                                             ARKTCP_IP6_NEXT_ICMP6);
        if (arktcp_csum(msg, len, sum) != 0u) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
    }
    type = msg[0];
    if (type == ARKTCP_ICMP6_NS || type == ARKTCP_ICMP6_NA) {
        if (len < 24u) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
        arktcp_ip6_addr_set(&target, &msg[8]);
    }

    if (type == ARKTCP_ICMP6_NS) {
        if (len >= 32u && msg[24] == NDP_OPT_SLLA && msg[25] == 1u) {
            ndp_learn(netif, src, &msg[26]);
        }
        if (arktcp_netif_ip6_is_tentative(netif, &target)) {
            /* 别的节点也在探测同地址：判为冲突，删除本机暂态地址 */
            (void)arktcp_netif_ip6_del(netif, &target);
            netif->stats.rx_drop++;       /* 冲突计数（便于诊断） */
        } else if (arktcp_netif_ip6_has(netif, &target)) {
            ndp_send_na(netif, &target,
                        arktcp_ip6_addr_is_unspecified(src) ? NULL : src);
        }
    } else if (type == ARKTCP_ICMP6_NA) {
        ndp_entry_t *e;
        /* DAD 冲突：其他节点声明同地址 -> 删除本机 tentative 地址 */
        if (arktcp_netif_ip6_is_tentative(netif, &target)) {
            (void)arktcp_netif_ip6_del(netif, &target);
            netif->stats.rx_drop++;
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_OK;
        }
        if (len >= 32u && (msg[24] == NDP_OPT_TLLA || msg[24] == NDP_OPT_SLLA) &&
            msg[25] == 1u) {
            e = ndp_find(netif, &target);
            if (e == NULL) {
                /* 未请求的 NA：建立 STALE 表项，下次发送时验证 */
                e = ndp_alloc(netif, &target);
                if (e != NULL) {
                    memcpy(e->mac, &msg[26], 6);
                    e->state = NDP_STATE_STALE;
                    e->ts_ms = arktcp_port_now_ms();
                }
            } else {
                int was_incomplete = (e->state == NDP_STATE_INCOMPLETE);
                memcpy(e->mac, &msg[26], 6);
                e->state = NDP_STATE_REACHABLE;
                e->ts_ms = arktcp_port_now_ms();
                e->retries = 0u;
                e->probes = 0u;
                if (was_incomplete && e->pending != NULL) {
                    arktcp_pbuf_t *q = e->pending;
                    e->pending = NULL;
                    (void)arktcp_eth_output(netif, q, e->mac,
                                            ARKTCP_ETH_TYPE_IPV6);
                }
            }
        }
    } else if (type == ARKTCP_ICMP6_RA) {
        ndp_handle_ra(netif, src, msg, len);
    }
#if ARKTCP_CFG_NDP_RA
    else if (type == ARKTCP_ICMP6_RS) {
        ndp_handle_rs(netif, src, msg, len);
    }
#endif
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_OK;
}

#else /* !ARKTCP_CFG_IP6 */

typedef int arktcp_ndp_disabled_t;

#endif /* ARKTCP_CFG_IP6 */

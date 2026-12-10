/**
* @file arktcp_igmp.c
* @brief IGMP 主机侧（RFC 2236 / RFC 3376）与路由器侧查询器实现。
*
* 主机：维护组成员表（含源过滤），按 IGMPv2 或 IGMPv3 发送报告；
*       响应 v1/v2/v3 查询（通用查询与特定组查询）。
* 路由器（可选）：周期发送通用查询、收到离开后发特定组查询并老化组员。
*
* 表项是静态的：加入失败返回 ERR_MEM 由调用方处理，绝不动态分配。
* 所有 IGMP 报文携带 Router Alert IP 选项（0x94 0x04 0x00 0x00），
* 因此这里直接构造 IP 头，而不经过只写 20 字节定长头的 arktcp_ip4_output()。
*/
#include "arktcp_priv.h"
#include "arktcp_igmp.h"
#include "arktcp_ip4.h"
#include "arktcp_eth.h"

#include <string.h>

#if ARKTCP_CFG_IGMP

#define IGMP_TYPE_QUERY      0x11u
#define IGMP_TYPE_V2_REPORT  0x16u
#define IGMP_TYPE_V2_LEAVE   0x17u
#define IGMP_TYPE_V3_REPORT  0x22u

/* IGMPv3 记录类型（RFC 3376 4.2.12） */
#define IGMP_REC_MODE_IS_INCLUDE    1u
#define IGMP_REC_MODE_IS_EXCLUDE    2u
#define IGMP_REC_CHANGE_TO_INCLUDE  3u
#define IGMP_REC_CHANGE_TO_EXCLUDE  4u
#define IGMP_REC_ALLOW_NEW_SOURCES  5u
#define IGMP_REC_BLOCK_OLD_SOURCES  6u

#define IGMP_ALL_HOSTS       ((uint32_t)0xE0000001u)  /* 224.0.0.1 */
#define IGMP_ALL_ROUTERS     ((uint32_t)0xE0000002u)  /* 224.0.0.2 */
#define IGMP_V3_ALL_ROUTERS  ((uint32_t)0xE0000016u)  /* 224.0.0.22 */

#define IGMP_HDR_LEN        8u
#define IGMP_RA_OPT_LEN     4u
#define IGMP_IP_HDR_LEN     (20u + IGMP_RA_OPT_LEN)

#if ARKTCP_CFG_IGMP_SOURCES > 0
#define IGMP_SRC_CAP        ARKTCP_CFG_IGMP_SOURCES
#else
#define IGMP_SRC_CAP        1
#endif

/* 路由器侧组员老化时间：查询间隔 × Robustness + 启动查询间隔 */
#define IGMP_MEMBER_TIMEOUT_MS \
    ((uint32_t)ARKTCP_CFG_IGMP_QUERY_INTERVAL_MS * ARKTCP_CFG_IGMP_ROBUSTNESS + \
     (uint32_t)ARKTCP_CFG_IGMP_STARTUP_QUERY_MS)

typedef struct {
    arktcp_netif_t *netif;
    arktcp_ip4_addr_t group;
    uint8_t mode;                 /**< ARKTCP_IGMP_MODE_xxx */
    uint8_t nsrc;
    arktcp_ip4_addr_t srcs[IGMP_SRC_CAP];
    uint32_t sched_ms;
    uint8_t used;
    uint8_t pending;              /**< 有查询响应待发 */
} igmp_entry_t;

static igmp_entry_t g_igmp[ARKTCP_CFG_IGMP_GROUPS];

#if ARKTCP_CFG_IGMP_QUERIER
typedef struct {
    arktcp_netif_t *netif;
    uint32_t next_ms;
    uint8_t startup;              /**< 剩余启动查询次数 */
    uint8_t used;
} igmp_querier_t;

typedef struct {
    arktcp_netif_t *netif;
    arktcp_ip4_addr_t group;
    uint8_t mode;
    uint8_t nsrc;
    arktcp_ip4_addr_t srcs[IGMP_SRC_CAP];
    uint32_t expire_ms;
    uint32_t q_next_ms;
    uint8_t q_retries;
    uint8_t q_pending;
    uint8_t used;
} igmp_router_t;

static igmp_querier_t g_querier[ARKTCP_CFG_IGMP_QUERIERS];
static igmp_router_t g_router[ARKTCP_CFG_IGMP_ROUTER_GROUPS];
#endif

/* ---------------------------------------------------------------- */
/* 工具                                                              */
/* ---------------------------------------------------------------- */
static void igmp_put_addr(uint8_t *dst, uint32_t addr)
{
    dst[0] = (uint8_t)(addr >> 24);
    dst[1] = (uint8_t)(addr >> 16);
    dst[2] = (uint8_t)(addr >> 8);
    dst[3] = (uint8_t)(addr);
}

static uint32_t igmp_get_addr(const uint8_t *src)
{
    return ((uint32_t)src[0] << 24) | ((uint32_t)src[1] << 16) |
           ((uint32_t)src[2] << 8) | (uint32_t)src[3];
}

/* 分配 pbuf 并写 IP 头（IHL=6，带 Router Alert），返回的 IGMP 区在 +24。 */
static arktcp_pbuf_t *igmp_alloc(arktcp_netif_t *netif,
                                 const arktcp_ip4_addr_t *ip_dst,
                                 uint16_t igmp_len)
{
    arktcp_pbuf_t *p;
    uint8_t *h;
    uint16_t ip_len = (uint16_t)IGMP_IP_HDR_LEN;
    uint16_t total = (uint16_t)(ip_len + igmp_len);
    uint16_t csum;
    uint32_t id;

    if (netif == NULL || ip_dst == NULL) {
        return NULL;
    }
    p = arktcp_pbuf_alloc_pool_hdr(ARKTCP_ETH_HDR_LEN);
    if (p == NULL) {
        return NULL;
    }
    if (total > p->size) {
        arktcp_pbuf_free(p);
        return NULL;
    }
    h = p->payload;
    memset(h, 0, total);
    p->len = total;
    p->tot_len = total;

    h[0] = (uint8_t)(0x40u | (ip_len / 4u));
    h[1] = 0xC0u;                              /* Internet Control */
    h[2] = (uint8_t)(total >> 8);
    h[3] = (uint8_t)(total & 0xFFu);
    id = arktcp_next_id();
    h[4] = (uint8_t)(id >> 8);
    h[5] = (uint8_t)(id & 0xFFu);
    h[8] = 1u;                                 /* TTL=1，IGMP 不出本链路 */
    h[9] = ARKTCP_IP_PROTO_IGMP;
    igmp_put_addr(&h[12], netif->ip.addr);
    igmp_put_addr(&h[16], ip_dst->addr);
    /* Router Alert 选项：类型 148、长度 4、值 0 */
    h[20] = 0x94u;
    h[21] = 0x04u;
    h[22] = 0x00u;
    h[23] = 0x00u;
    csum = arktcp_csum(h, ip_len, 0);
    h[10] = (uint8_t)(csum >> 8);
    h[11] = (uint8_t)(csum & 0xFFu);
    return p;
}

/* ---------------------------------------------------------------- */
/* 发送                                                              */
/* ---------------------------------------------------------------- */
/* IGMPv2 报文（类型 0x16/0x17）：IGMP 头 8 字节。 */
static void igmp_send_v2(arktcp_netif_t *netif,
                         const arktcp_ip4_addr_t *ip_dst,
                         const arktcp_ip4_addr_t *group,
                         uint8_t type, uint8_t max_resp)
{
    arktcp_pbuf_t *p;
    uint8_t *igmp;
    uint16_t csum;

    p = igmp_alloc(netif, ip_dst, IGMP_HDR_LEN);
    if (p == NULL) {
        return;
    }
    igmp = p->payload + IGMP_IP_HDR_LEN;
    igmp[0] = type;
    igmp[1] = max_resp;
    igmp_put_addr(&igmp[4], group->addr);
    csum = arktcp_csum(igmp, IGMP_HDR_LEN, 0);
    igmp[2] = (uint8_t)(csum >> 8);
    igmp[3] = (uint8_t)(csum & 0xFFu);
    (void)arktcp_netif_output_ip(netif, p, ip_dst);
}

#if ARKTCP_CFG_IGMP_VERSION >= 3
typedef struct {
    uint8_t type;
    const arktcp_ip4_addr_t *group;
    const arktcp_ip4_addr_t *srcs;
    uint8_t nsrc;
} igmp_rec_t;

/* IGMPv3 成员报告（类型 0x22）：8 字节头 + 若干组记录（4+4+4*n）。 */
static void igmp_send_v3(arktcp_netif_t *netif,
                         const igmp_rec_t *recs, uint8_t nrec)
{
    arktcp_ip4_addr_t dst;
    arktcp_pbuf_t *p;
    uint8_t *igmp;
    uint16_t len = IGMP_HDR_LEN;
    uint16_t off;
    uint16_t csum;
    uint8_t i;
    uint8_t j;

    if (netif == NULL || recs == NULL || nrec == 0u) {
        return;
    }
    for (i = 0; i < nrec; i++) {
        len = (uint16_t)(len + 8u + 4u * recs[i].nsrc);
    }
    dst.addr = IGMP_V3_ALL_ROUTERS;
    p = igmp_alloc(netif, &dst, len);
    if (p == NULL) {
        return;
    }
    igmp = p->payload + IGMP_IP_HDR_LEN;
    igmp[0] = IGMP_TYPE_V3_REPORT;
    igmp[6] = (uint8_t)(nrec >> 8);
    igmp[7] = (uint8_t)(nrec & 0xFFu);
    off = IGMP_HDR_LEN;
    for (i = 0; i < nrec; i++) {
        igmp[off] = recs[i].type;
        igmp[off + 1] = 0u;                    /* Aux Data Len */
        igmp[off + 2] = 0u;
        igmp[off + 3] = recs[i].nsrc;
        igmp_put_addr(&igmp[off + 4], recs[i].group->addr);
        for (j = 0; j < recs[i].nsrc; j++) {
            igmp_put_addr(&igmp[off + 8u + 4u * j], recs[i].srcs[j].addr);
        }
        off = (uint16_t)(off + 8u + 4u * recs[i].nsrc);
    }
    csum = arktcp_csum(igmp, len, 0);
    igmp[2] = (uint8_t)(csum >> 8);
    igmp[3] = (uint8_t)(csum & 0xFFu);
    (void)arktcp_netif_output_ip(netif, p, &dst);
}
#endif /* ARKTCP_CFG_IGMP_VERSION >= 3 */

/* 单个表项按当前模式/源列表发送成员报告。 */
static void igmp_report_entry(arktcp_netif_t *netif, const igmp_entry_t *e,
                              uint8_t rtype)
{
#if ARKTCP_CFG_IGMP_VERSION >= 3
    igmp_rec_t rec;

    rec.type = rtype;
    rec.group = &e->group;
    rec.srcs = e->srcs;
    rec.nsrc = e->nsrc;
    igmp_send_v3(netif, &rec, 1u);
#else
    /* IGMPv2：离开发往 224.0.0.2，其余报告发往组地址本身 */
    if (rtype == IGMP_REC_CHANGE_TO_INCLUDE && e->nsrc == 0u) {
        arktcp_ip4_addr_t all_routers;
        all_routers.addr = IGMP_ALL_ROUTERS;
        igmp_send_v2(netif, &all_routers, &e->group, IGMP_TYPE_V2_LEAVE, 0u);
    } else {
        igmp_send_v2(netif, &e->group, &e->group, IGMP_TYPE_V2_REPORT, 0u);
    }
#endif
}

/* ---------------------------------------------------------------- */
/* 主机表项                                                          */
/* ---------------------------------------------------------------- */
static igmp_entry_t *igmp_find(const arktcp_netif_t *netif,
                               const arktcp_ip4_addr_t *group)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_IGMP_GROUPS; i++) {
        if (g_igmp[i].used && g_igmp[i].netif == netif &&
            g_igmp[i].group.addr == group->addr) {
            return &g_igmp[i];
        }
    }
    return NULL;
}

static igmp_entry_t *igmp_alloc_entry(arktcp_netif_t *netif,
                                      const arktcp_ip4_addr_t *group)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_IGMP_GROUPS; i++) {
        if (!g_igmp[i].used) {
            memset(&g_igmp[i], 0, sizeof(g_igmp[i]));
            g_igmp[i].used = 1u;
            g_igmp[i].netif = netif;
            g_igmp[i].group = *group;
            g_igmp[i].mode = ARKTCP_IGMP_MODE_EXCLUDE;
            return &g_igmp[i];
        }
    }
    return NULL;
}

arktcp_err_t arktcp_igmp_init(void)
{
    memset(g_igmp, 0, sizeof(g_igmp));
#if ARKTCP_CFG_IGMP_QUERIER
    memset(g_querier, 0, sizeof(g_querier));
    memset(g_router, 0, sizeof(g_router));
#endif
    return ARKTCP_ERR_OK;
}

int arktcp_igmp_is_ssm(const arktcp_ip4_addr_t *group)
{
    uint32_t mask;
    uint32_t start = (uint32_t)ARKTCP_CFG_IGMP_SSM_START;

    if (group == NULL) {
        return 0;
    }
    if (ARKTCP_CFG_IGMP_SSM_LEN <= 0) {
        return 0;
    } else if (ARKTCP_CFG_IGMP_SSM_LEN >= 32) {
        mask = 0xFFFFFFFFu;
    } else {
        mask = (uint32_t)(0xFFFFFFFFu << (32 - ARKTCP_CFG_IGMP_SSM_LEN));
    }
    return ((group->addr & mask) == (start & mask)) ? 1 : 0;
}

arktcp_err_t arktcp_igmp_join_filter(arktcp_netif_t *netif,
                                     const arktcp_ip4_addr_t *group,
                                     uint8_t mode,
                                     const arktcp_ip4_addr_t *srcs,
                                     uint8_t nsrc)
{
    igmp_entry_t *e;
    arktcp_ip4_addr_t old_srcs[IGMP_SRC_CAP];
    uint8_t old_nsrc;
    uint8_t old_mode;
    uint8_t i;

    if (netif == NULL || group == NULL ||
        !arktcp_ip4_addr_is_multicast(group) ||
        group->addr == IGMP_ALL_HOSTS) {
        return ARKTCP_ERR_VAL;
    }
    if (mode != ARKTCP_IGMP_MODE_INCLUDE && mode != ARKTCP_IGMP_MODE_EXCLUDE) {
        return ARKTCP_ERR_VAL;
    }
    if (nsrc > (uint8_t)ARKTCP_CFG_IGMP_SOURCES ||
        (nsrc > 0u && srcs == NULL)) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < nsrc; i++) {
        if (srcs[i].addr == 0u || arktcp_ip4_addr_is_multicast(&srcs[i])) {
            return ARKTCP_ERR_VAL;
        }
    }

    e = igmp_find(netif, group);
    if (e == NULL) {
        e = igmp_alloc_entry(netif, group);
        if (e == NULL) {
            return ARKTCP_ERR_MEM;
        }
        e->mode = mode;
        e->nsrc = nsrc;
        for (i = 0; i < nsrc; i++) {
            e->srcs[i] = srcs[i];
        }
        igmp_report_entry(netif, e,
                          (mode == ARKTCP_IGMP_MODE_INCLUDE) ?
                          IGMP_REC_MODE_IS_INCLUDE : IGMP_REC_MODE_IS_EXCLUDE);
#if ARKTCP_CFG_ETH_MCAST_MAC
        {
            uint8_t mm[6];
            arktcp_ip4_multicast_mac(group, mm);
            (void)arktcp_netif_mcast_mac_add(netif, mm);
        }
#endif
        return ARKTCP_ERR_OK;
    }

    /* 记录旧状态，供 CHANGE_TO_* / BLOCK_OLD 使用 */
    old_mode = e->mode;
    old_nsrc = e->nsrc;
    for (i = 0; i < old_nsrc; i++) {
        old_srcs[i] = e->srcs[i];
    }
    e->mode = mode;
    e->nsrc = nsrc;
    for (i = 0; i < nsrc; i++) {
        e->srcs[i] = srcs[i];
    }

    if (mode != old_mode) {
        igmp_entry_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.group = *group;
        tmp.mode = old_mode;
        tmp.nsrc = old_nsrc;
        for (i = 0; i < old_nsrc; i++) {
            tmp.srcs[i] = old_srcs[i];
        }
        igmp_report_entry(netif, &tmp,
                          (mode == ARKTCP_IGMP_MODE_INCLUDE) ?
                          IGMP_REC_CHANGE_TO_INCLUDE : IGMP_REC_CHANGE_TO_EXCLUDE);
    } else if (mode == ARKTCP_IGMP_MODE_INCLUDE) {
        igmp_report_entry(netif, e, IGMP_REC_CHANGE_TO_INCLUDE);
    } else {
        /* EXCLUDE→EXCLUDE：只报告被移除的源（BLOCK_OLD_SOURCES） */
        igmp_entry_t tmp;
        uint8_t j;
        uint8_t keep;

        memset(&tmp, 0, sizeof(tmp));
        tmp.group = *group;
        for (i = 0; i < old_nsrc; i++) {
            keep = 0u;
            for (j = 0; j < nsrc; j++) {
                if (old_srcs[i].addr == srcs[j].addr) {
                    keep = 1u;
                    break;
                }
            }
            if (!keep && tmp.nsrc < (uint8_t)IGMP_SRC_CAP) {
                tmp.srcs[tmp.nsrc] = old_srcs[i];
                tmp.nsrc++;
            }
        }
        if (tmp.nsrc > 0u) {
            igmp_report_entry(netif, &tmp, IGMP_REC_BLOCK_OLD_SOURCES);
        }
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_igmp_leave_filter(arktcp_netif_t *netif,
                                      const arktcp_ip4_addr_t *group,
                                      uint8_t mode,
                                      const arktcp_ip4_addr_t *srcs,
                                      uint8_t nsrc)
{
    igmp_entry_t *e;
    uint8_t i;
    uint8_t j;
    uint8_t removed;

    if (netif == NULL || group == NULL) {
        return ARKTCP_ERR_VAL;
    }
    e = igmp_find(netif, group);
    if (e == NULL) {
        return ARKTCP_ERR_NOTFOUND;
    }
    if (mode == ARKTCP_IGMP_MODE_INCLUDE && nsrc > 0u && srcs != NULL &&
        e->mode == ARKTCP_IGMP_MODE_INCLUDE) {
        /* 只移除指定源 */
        removed = 0u;
        for (i = 0; i < nsrc; i++) {
            for (j = 0; j < e->nsrc; j++) {
                if (e->srcs[j].addr == srcs[i].addr) {
                    uint8_t k;
                    for (k = j; (uint8_t)(k + 1u) < e->nsrc; k++) {
                        e->srcs[k] = e->srcs[k + 1u];
                    }
                    if (e->nsrc > 0u) {
                        e->nsrc--;
                    }
                    removed = 1u;
                    break;
                }
            }
        }
        if (e->nsrc > 0u) {
            if (removed) {
                igmp_report_entry(netif, e, IGMP_REC_BLOCK_OLD_SOURCES);
            }
            return ARKTCP_ERR_OK;
        }
        /* 源列表已空：等同完全离开 */
    }
    /* 完全离开：发送 CHANGE_TO_INCLUDE（空源），随后删除表项 */
    {
        igmp_entry_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.group = *group;
        tmp.mode = ARKTCP_IGMP_MODE_INCLUDE;
        igmp_report_entry(netif, &tmp, IGMP_REC_CHANGE_TO_INCLUDE);
    }
    e->used = 0u;
    e->pending = 0u;
    e->nsrc = 0u;
#if ARKTCP_CFG_ETH_MCAST_MAC
    {
        uint8_t mm[6];
        arktcp_ip4_multicast_mac(group, mm);
        (void)arktcp_netif_mcast_mac_del(netif, mm);
    }
#endif
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_igmp_join(arktcp_netif_t *netif,
                              const arktcp_ip4_addr_t *group)
{
    return arktcp_igmp_join_filter(netif, group, ARKTCP_IGMP_MODE_EXCLUDE,
                                   NULL, 0u);
}

arktcp_err_t arktcp_igmp_leave(arktcp_netif_t *netif,
                               const arktcp_ip4_addr_t *group)
{
    return arktcp_igmp_leave_filter(netif, group, ARKTCP_IGMP_MODE_INCLUDE,
                                    NULL, 0u);
}

int arktcp_igmp_is_member(const arktcp_netif_t *netif,
                          const arktcp_ip4_addr_t *group)
{
    if (netif == NULL || group == NULL) {
        return 0;
    }
    /* 224.0.0.1（本网段所有主机）始终属于本机 */
    if (group->addr == IGMP_ALL_HOSTS) {
        return 1;
    }
    return igmp_find(netif, group) != NULL ? 1 : 0;
}

int arktcp_igmp_get_filter(const arktcp_netif_t *netif,
                           const arktcp_ip4_addr_t *group,
                           uint8_t *mode,
                           arktcp_ip4_addr_t *srcs,
                           uint8_t max_src,
                           uint8_t *nsrc)
{
    const igmp_entry_t *e;
    uint8_t i;
    uint8_t n;

    if (netif == NULL || group == NULL) {
        return 0;
    }
    e = igmp_find(netif, group);
    if (e == NULL) {
        return 0;
    }
    if (mode != NULL) {
        *mode = e->mode;
    }
    n = e->nsrc;
    if (srcs != NULL) {
        if (n > max_src) {
            n = max_src;
        }
        for (i = 0; i < n; i++) {
            srcs[i] = e->srcs[i];
        }
    }
    if (nsrc != NULL) {
        *nsrc = n;
    }
    return 1;
}

/* ---------------------------------------------------------------- */
/* 路由器：查询器与组员表                                            */
/* ---------------------------------------------------------------- */
#if ARKTCP_CFG_IGMP_QUERIER
static void igmp_send_query(arktcp_netif_t *netif,
                            const arktcp_ip4_addr_t *group, uint8_t max_resp)
{
    arktcp_ip4_addr_t dst;
    arktcp_pbuf_t *p;
    uint8_t *igmp;
    uint16_t csum;

    dst.addr = (group != NULL && group->addr != 0u) ? group->addr
                                                    : IGMP_ALL_HOSTS;
    p = igmp_alloc(netif, &dst, 12u);
    if (p == NULL) {
        return;
    }
    igmp = p->payload + IGMP_IP_HDR_LEN;
    igmp[0] = IGMP_TYPE_QUERY;
    igmp[1] = max_resp;
    if (group != NULL && group->addr != 0u) {
        igmp_put_addr(&igmp[4], group->addr);
    }
    igmp[8] = 0u;                              /* Resv/S/QRV */
    igmp[9] = 125u;                            /* QQIC：125 秒 */
    igmp[10] = 0u;                             /* Number of Sources */
    igmp[11] = 0u;
    csum = arktcp_csum(igmp, 12u, 0);
    igmp[2] = (uint8_t)(csum >> 8);
    igmp[3] = (uint8_t)(csum & 0xFFu);
    (void)arktcp_netif_output_ip(netif, p, &dst);
}

static igmp_router_t *igmp_router_find(const arktcp_netif_t *netif,
                                       const arktcp_ip4_addr_t *group)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_IGMP_ROUTER_GROUPS; i++) {
        if (g_router[i].used && g_router[i].netif == netif &&
            g_router[i].group.addr == group->addr) {
            return &g_router[i];
        }
    }
    return NULL;
}

static void igmp_router_update(arktcp_netif_t *netif,
                               const arktcp_ip4_addr_t *group,
                               uint8_t mode,
                               const arktcp_ip4_addr_t *srcs, uint8_t nsrc,
                               uint32_t now_ms)
{
    igmp_router_t *r;
    uint8_t i;
    uint8_t limit;

    if (group->addr == 0u) {
        return;
    }
    r = igmp_router_find(netif, group);
    if (r == NULL) {
        for (i = 0; i < ARKTCP_CFG_IGMP_ROUTER_GROUPS; i++) {
            if (!g_router[i].used) {
                r = &g_router[i];
                memset(r, 0, sizeof(*r));
                r->used = 1u;
                r->netif = netif;
                r->group = *group;
                break;
            }
        }
    }
    if (r == NULL) {
        return;                                /* 表满：丢弃 */
    }
    r->mode = mode;
    limit = (nsrc > (uint8_t)IGMP_SRC_CAP) ? (uint8_t)IGMP_SRC_CAP : nsrc;
    r->nsrc = limit;
    for (i = 0; i < limit; i++) {
        r->srcs[i] = srcs[i];
    }
    r->expire_ms = now_ms + IGMP_MEMBER_TIMEOUT_MS;
    r->q_pending = 0u;
    r->q_retries = 0u;
}

static void igmp_router_leave(arktcp_netif_t *netif,
                              const arktcp_ip4_addr_t *group, uint32_t now_ms)
{
    igmp_router_t *r = igmp_router_find(netif, group);

    if (r == NULL) {
        return;
    }
    if (r->q_pending) {
        return;
    }
    r->q_pending = 1u;
    r->q_retries = (uint8_t)ARKTCP_CFG_IGMP_LMQC;
    r->q_next_ms = now_ms + (uint32_t)ARKTCP_CFG_IGMP_LMQI_MS;
}

arktcp_err_t arktcp_igmp_querier_start(arktcp_netif_t *netif)
{
    igmp_querier_t *q = NULL;
    uint8_t i;

    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_IGMP_QUERIERS; i++) {
        if (g_querier[i].used && g_querier[i].netif == netif) {
            return ARKTCP_ERR_OK;              /* 幂等 */
        }
        if (!g_querier[i].used && q == NULL) {
            q = &g_querier[i];
        }
    }
    if (q == NULL) {
        return ARKTCP_ERR_MEM;
    }
    memset(q, 0, sizeof(*q));
    q->used = 1u;
    q->netif = netif;
    q->startup = (uint8_t)ARKTCP_CFG_IGMP_STARTUP_QUERIES;
    igmp_send_query(netif, NULL, 100u);
    q->next_ms = arktcp_port_now_ms() +
                 ((q->startup > 0u) ? (uint32_t)ARKTCP_CFG_IGMP_STARTUP_QUERY_MS
                                    : (uint32_t)ARKTCP_CFG_IGMP_QUERY_INTERVAL_MS);
    return ARKTCP_ERR_OK;
}

void arktcp_igmp_querier_stop(arktcp_netif_t *netif)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_IGMP_QUERIERS; i++) {
        if (g_querier[i].used && g_querier[i].netif == netif) {
            g_querier[i].used = 0u;
        }
    }
    for (i = 0; i < ARKTCP_CFG_IGMP_ROUTER_GROUPS; i++) {
        if (g_router[i].used && g_router[i].netif == netif) {
            g_router[i].used = 0u;
        }
    }
}

int arktcp_igmp_router_membership(const arktcp_netif_t *netif,
                                  const arktcp_ip4_addr_t *group)
{
    if (netif == NULL || group == NULL) {
        return 0;
    }
    return igmp_router_find(netif, group) != NULL ? 1 : 0;
}

uint8_t arktcp_igmp_router_group_count(const arktcp_netif_t *netif)
{
    uint8_t i;
    uint8_t n = 0u;

    for (i = 0; i < ARKTCP_CFG_IGMP_ROUTER_GROUPS; i++) {
        if (g_router[i].used && g_router[i].netif == netif) {
            n++;
        }
    }
    return n;
}

/* 解析 IGMPv3 报告中的一条记录并更新组员表 */
static void igmp_router_rec(arktcp_netif_t *netif, uint8_t rtype,
                            const arktcp_ip4_addr_t *group,
                            const arktcp_ip4_addr_t *srcs, uint8_t nsrc,
                            uint32_t now_ms)
{
    igmp_router_t *r;
    uint8_t i;
    uint8_t j;

    switch (rtype) {
    case IGMP_REC_MODE_IS_INCLUDE:
    case IGMP_REC_CHANGE_TO_INCLUDE:
        igmp_router_update(netif, group, ARKTCP_IGMP_MODE_INCLUDE,
                           srcs, nsrc, now_ms);
        break;
    case IGMP_REC_MODE_IS_EXCLUDE:
    case IGMP_REC_CHANGE_TO_EXCLUDE:
        igmp_router_update(netif, group, ARKTCP_IGMP_MODE_EXCLUDE,
                           srcs, nsrc, now_ms);
        break;
    case IGMP_REC_ALLOW_NEW_SOURCES:
    case IGMP_REC_BLOCK_OLD_SOURCES:
        r = igmp_router_find(netif, group);
        if (r == NULL) {
            break;
        }
        if (rtype == IGMP_REC_ALLOW_NEW_SOURCES) {
            for (i = 0; i < nsrc; i++) {
                uint8_t found = 0u;
                for (j = 0; j < r->nsrc; j++) {
                    if (r->srcs[j].addr == srcs[i].addr) {
                        found = 1u;
                        break;
                    }
                }
                if (!found && r->nsrc < (uint8_t)IGMP_SRC_CAP) {
                    r->srcs[r->nsrc] = srcs[i];
                    r->nsrc++;
                }
            }
        } else {
            for (i = 0; i < nsrc; i++) {
                for (j = 0; j < r->nsrc; j++) {
                    if (r->srcs[j].addr == srcs[i].addr) {
                        uint8_t k;
                        for (k = j; (uint8_t)(k + 1u) < r->nsrc; k++) {
                            r->srcs[k] = r->srcs[k + 1u];
                        }
                        if (r->nsrc > 0u) {
                            r->nsrc--;
                        }
                        break;
                    }
                }
            }
        }
        r->expire_ms = now_ms + IGMP_MEMBER_TIMEOUT_MS;
        break;
    default:
        break;
    }
}

/* 解析 IGMPv3 报告（直接读 pbuf，避免大块临时缓冲） */
static void igmp_router_v3_report(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                  uint32_t now_ms)
{
    uint8_t hdr[IGMP_HDR_LEN];
    uint8_t rec[8];
    uint16_t len = p->tot_len;
    uint16_t off = IGMP_HDR_LEN;
    uint16_t nrec;
    uint16_t i;
    arktcp_ip4_addr_t group;
    arktcp_ip4_addr_t srcs[IGMP_SRC_CAP];

    if (len < IGMP_HDR_LEN ||
        arktcp_pbuf_copy_partial(p, hdr, IGMP_HDR_LEN, 0) != IGMP_HDR_LEN) {
        return;
    }
    nrec = (uint16_t)(((uint16_t)hdr[6] << 8) | hdr[7]);
    for (i = 0; i < nrec; i++) {
        uint8_t rtype;
        uint8_t aux_len;
        uint16_t nsrc;
        uint16_t j;
        uint16_t rec_len;

        if ((uint32_t)off + 8u > len ||
            arktcp_pbuf_copy_partial(p, rec, 8u, off) != 8u) {
            break;
        }
        rtype = rec[0];
        aux_len = rec[1];
        nsrc = (uint16_t)(((uint16_t)rec[2] << 8) | rec[3]);
        group.addr = igmp_get_addr(&rec[4]);
        rec_len = (uint16_t)(8u + 4u * aux_len + 4u * nsrc);
        if ((uint32_t)off + rec_len > len) {
            break;
        }
        if (nsrc > (uint16_t)IGMP_SRC_CAP) {
            nsrc = (uint16_t)IGMP_SRC_CAP;
        }
        for (j = 0; j < nsrc; j++) {
            uint8_t sb[4];
            if (arktcp_pbuf_copy_partial(p, sb, 4u,
                                         (uint32_t)off + 8u + 4u * j) != 4u) {
                break;
            }
            srcs[j].addr = igmp_get_addr(sb);
        }
        igmp_router_rec(netif, rtype, &group, srcs, (uint8_t)nsrc, now_ms);
        off = (uint16_t)(off + rec_len);
    }
}
#endif /* ARKTCP_CFG_IGMP_QUERIER */

/* ---------------------------------------------------------------- */
/* 输入与定时                                                        */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_igmp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip4_addr_t *src,
                               const arktcp_ip4_addr_t *dst)
{
    uint8_t hdr[IGMP_HDR_LEN];
    uint32_t group;
    uint32_t now = arktcp_port_now_ms();

    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    if (p == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < IGMP_HDR_LEN ||
        arktcp_pbuf_copy_partial(p, hdr, IGMP_HDR_LEN, 0) != IGMP_HDR_LEN ||
        arktcp_csum_pbuf(p, 0) != 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    group = igmp_get_addr(&hdr[4]);

    if (hdr[0] == IGMP_TYPE_QUERY) {
        /* 主机侧：安排延迟报告；v1/v2/v3 查询均接受 */
        uint8_t i;
        uint32_t delay = ARKTCP_CFG_IGMP_REPORT_DELAY_MS;

        if (p->tot_len >= 12u && hdr[1] != 0u) {
            uint32_t mr = hdr[1];
            if (mr > 127u) {
                mr = (uint32_t)((mr & 0x0Fu) | (0x10u << (((mr >> 4) & 0x07u) + 3)));
            }
            /* 最大响应时间单位 1/10 秒，取不超过配置延迟的值 */
            if (mr * 100u < delay) {
                delay = mr * 100u;
            }
        }
        for (i = 0; i < ARKTCP_CFG_IGMP_GROUPS; i++) {
            igmp_entry_t *e = &g_igmp[i];
            if (!e->used || e->netif != netif) {
                continue;
            }
            if (group == 0u || group == e->group.addr) {
                e->pending = 1u;
                e->sched_ms = now + delay + (uint32_t)i * 10u;
            }
        }
    }
#if ARKTCP_CFG_IGMP_QUERIER
    else if (hdr[0] == IGMP_TYPE_V2_REPORT) {
        if (group != 0u) {
            arktcp_ip4_addr_t g;
            g.addr = group;
            igmp_router_update(netif, &g, ARKTCP_IGMP_MODE_EXCLUDE,
                               NULL, 0u, now);
        }
    } else if (hdr[0] == IGMP_TYPE_V2_LEAVE) {
        if (group != 0u) {
            arktcp_ip4_addr_t g;
            g.addr = group;
            igmp_router_leave(netif, &g, now);
        }
    } else if (hdr[0] == IGMP_TYPE_V3_REPORT) {
        igmp_router_v3_report(netif, p, now);
    }
#else
    ARKTCP_UNUSED(now);
#endif
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_OK;
}

void arktcp_igmp_tmr(uint32_t now_ms)
{
    uint8_t i;

    /* 主机侧：发送到期的查询响应 */
#if ARKTCP_CFG_IGMP_VERSION >= 3
    for (i = 0; i < ARKTCP_CFG_IGMP_GROUPS; i++) {
        igmp_entry_t *e = &g_igmp[i];
        igmp_rec_t recs[ARKTCP_CFG_IGMP_GROUPS];
        arktcp_netif_t *nif;
        uint8_t nrec = 0u;
        uint8_t j;

        if (!e->used || !e->pending ||
            (int32_t)(now_ms - e->sched_ms) < 0) {
            continue;
        }
        nif = e->netif;
        /* 同一网卡上所有到期表项合并进一个 v3 报告 */
        for (j = 0; j < ARKTCP_CFG_IGMP_GROUPS; j++) {
            igmp_entry_t *f = &g_igmp[j];
            if (f->used && f->pending && f->netif == nif &&
                (int32_t)(now_ms - f->sched_ms) >= 0) {
                f->pending = 0u;
                recs[nrec].type = (f->mode == ARKTCP_IGMP_MODE_INCLUDE) ?
                                  IGMP_REC_MODE_IS_INCLUDE :
                                  IGMP_REC_MODE_IS_EXCLUDE;
                recs[nrec].group = &f->group;
                recs[nrec].srcs = f->srcs;
                recs[nrec].nsrc = f->nsrc;
                nrec++;
            }
        }
        if (nrec > 0u) {
            igmp_send_v3(nif, recs, nrec);
        }
    }
#else
    for (i = 0; i < ARKTCP_CFG_IGMP_GROUPS; i++) {
        igmp_entry_t *e = &g_igmp[i];
        if (e->used && e->pending &&
            (int32_t)(now_ms - e->sched_ms) >= 0) {
            e->pending = 0u;
            igmp_send_v2(e->netif, &e->group, &e->group,
                         IGMP_TYPE_V2_REPORT, 0u);
        }
    }
#endif

#if ARKTCP_CFG_IGMP_QUERIER
    /* 查询器：周期通用查询 */
    for (i = 0; i < ARKTCP_CFG_IGMP_QUERIERS; i++) {
        igmp_querier_t *q = &g_querier[i];
        if (!q->used || (int32_t)(now_ms - q->next_ms) < 0) {
            continue;
        }
        igmp_send_query(q->netif, NULL, 100u);
        if (q->startup > 0u) {
            q->startup--;
        }
        q->next_ms = now_ms +
                     ((q->startup > 0u) ?
                      (uint32_t)ARKTCP_CFG_IGMP_STARTUP_QUERY_MS :
                      (uint32_t)ARKTCP_CFG_IGMP_QUERY_INTERVAL_MS);
    }
    /* 组员表：老化与离开重传 */
    for (i = 0; i < ARKTCP_CFG_IGMP_ROUTER_GROUPS; i++) {
        igmp_router_t *r = &g_router[i];
        if (!r->used) {
            continue;
        }
        if (r->q_pending &&
            (int32_t)(now_ms - r->q_next_ms) >= 0) {
            if (r->q_retries == 0u) {
                r->used = 0u;
                continue;
            }
            igmp_send_query(r->netif, &r->group,
                            (uint8_t)(ARKTCP_CFG_IGMP_LMQI_MS / 100));
            r->q_retries--;
            r->q_next_ms = now_ms + (uint32_t)ARKTCP_CFG_IGMP_LMQI_MS;
        }
        if ((int32_t)(now_ms - r->expire_ms) >= 0) {
            r->used = 0u;
        }
    }
#endif /* ARKTCP_CFG_IGMP_QUERIER */
}

#else /* !ARKTCP_CFG_IGMP */
/* 关闭时本翻译单元为空；头文件提供同名 static inline 空实现。 */
typedef int arktcp_igmp_disabled_t;

#endif /* ARKTCP_CFG_IGMP */

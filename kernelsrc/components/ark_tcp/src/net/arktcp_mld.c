/**
* @file arktcp_mld.c
* @brief MLD 主机侧（RFC 2710 / RFC 3810）与路由器侧查询器实现。
*
* 主机：维护带源过滤的组员表，按 MLDv1 或 MLDv2 发送报告；
*       响应 v1/v2 查询（通用查询与特定组查询）。
* 路由器（可选）：周期发送通用查询、收到离开后发特定组查询并老化组员。
*
* 表项是静态的：加入失败返回 ERR_MEM 由调用方处理，绝不动态分配。
* 所有 MLD 报文是 ICMPv6 类型 130/131/132/143，必须带 Hop-by-Hop Router Alert
* 选项且跳数限制为 1，因此这里自行拼出 HBH 扩展头后交给 arktcp_ip6_output()。
*/
#include "arktcp_priv.h"
#include "arktcp_mld.h"
#include "arktcp_ip6.h"

#include <string.h>

#if ARKTCP_CFG_MLD && ARKTCP_CFG_IP6

#define MLD_V1_MSG_LEN   24u   /* 类型/码/校验和/最大响应延迟/保留/组地址 */
#define MLD_V2_HDR_LEN   8u    /* 类型/码/校验和/保留/记录数 */
#define MLD_QUERY_BASE   28u   /* v2 查询基础长度（含源计数） */
#define MLD_HBH_LEN      8u    /* 下一个首部/长度/Router Alert 选项/PadN */
#define MLD_HOPLIMIT     1u

#if ARKTCP_CFG_MLD_SOURCES > 0
#define MLD_SRC_CAP      ARKTCP_CFG_MLD_SOURCES
#else
#define MLD_SRC_CAP      1
#endif

/* 路由器侧组员老化时间：查询间隔 × Robustness + 启动查询间隔 */
#define MLD_MEMBER_TIMEOUT_MS \
    ((uint32_t)ARKTCP_CFG_MLD_QUERY_INTERVAL_MS * ARKTCP_CFG_MLD_ROBUSTNESS + \
     (uint32_t)ARKTCP_CFG_MLD_STARTUP_QUERY_MS)

typedef struct {
    arktcp_netif_t *netif;
    arktcp_ip6_addr_t group;
    uint8_t mode;                 /**< ARKTCP_MLD_MODE_xxx */
    uint8_t nsrc;
    arktcp_ip6_addr_t srcs[MLD_SRC_CAP];
    uint32_t sched_ms;
    uint8_t used;
    uint8_t pending;              /**< 有查询响应待发 */
} mld_entry_t;

static mld_entry_t g_mld[ARKTCP_CFG_MLD_GROUPS];

#if ARKTCP_CFG_MLD_QUERIER
typedef struct {
    arktcp_netif_t *netif;
    uint32_t next_ms;
    uint8_t startup;              /**< 剩余启动查询次数 */
    uint8_t used;
} mld_querier_t;

typedef struct {
    arktcp_netif_t *netif;
    arktcp_ip6_addr_t group;
    uint8_t mode;
    uint8_t nsrc;
    arktcp_ip6_addr_t srcs[MLD_SRC_CAP];
    uint32_t expire_ms;
    uint32_t q_next_ms;
    uint8_t q_retries;
    uint8_t q_pending;
    uint8_t used;
} mld_router_t;

static mld_querier_t g_querier[ARKTCP_CFG_MLD_QUERIERS];
static mld_router_t g_router[ARKTCP_CFG_MLD_ROUTER_GROUPS];
#endif

/* ---------------------------------------------------------------- */
/* 工具                                                              */
/* ---------------------------------------------------------------- */
/* 构造 ff02::X 链路本地组播地址 */
static void mld_addr_ff02(arktcp_ip6_addr_t *a, uint8_t last)
{
    memset(a->b, 0, 16);
    a->b[0] = 0xFFu;
    a->b[1] = 0x02u;
    a->b[15] = last;
}

/* 构造 ff02::16（所有 MLDv2 路由器） */
static void mld_addr_all_mld2(arktcp_ip6_addr_t *a)
{
    memset(a->b, 0, 16);
    a->b[0] = 0xFFu;
    a->b[1] = 0x02u;
    a->b[15] = 0x16u;
}

/* 源地址优先用链路本地（MLD 报文不应使用全局地址作为源） */
static const arktcp_ip6_addr_t *mld_local_src(const arktcp_netif_t *netif)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        const arktcp_netif_ip6_t *e = &netif->ip6[i];
        if (e->state == ARKTCP_NETIF_IP6_PREFERRED &&
            arktcp_ip6_addr_is_linklocal(&e->addr)) {
            return &e->addr;
        }
    }
    return arktcp_netif_ip6_get(netif);
}

/* 分配 pbuf：HBH 扩展头写在 IPv6 头后，ICMPv6 区已清零。
 * 返回 pbuf；*src_out 为选定的源地址。失败返回 NULL。 */
static arktcp_pbuf_t *mld_alloc(arktcp_netif_t *netif,
                                const arktcp_ip6_addr_t *ip_dst,
                                uint16_t msg_len,
                                const arktcp_ip6_addr_t **src_out)
{
    arktcp_pbuf_t *p;
    uint8_t *w;
    const arktcp_ip6_addr_t *src;

    if (netif == NULL || ip_dst == NULL || src_out == NULL) {
        return NULL;
    }
    src = mld_local_src(netif);
    if (src == NULL) {
        return NULL;
    }
    p = arktcp_ip6_pbuf_alloc((uint16_t)(MLD_HBH_LEN + msg_len));
    if (p == NULL) {
        return NULL;
    }
    w = p->payload + ARKTCP_IP6_HDR_LEN;
    /* Hop-by-Hop：下一个首部 58、扩展长度 0；
     * 选项 1 = Router Alert（类型 5、长度 2、值 0），选项 2 = PadN（类型 1、长度 0） */
    w[0] = (uint8_t)ARKTCP_IP6_NEXT_ICMP6;
    w[1] = 0u;
    w[2] = 0x05u;
    w[3] = 0x02u;
    w[4] = 0x00u;
    w[5] = 0x00u;
    w[6] = 0x01u;
    w[7] = 0x00u;
    memset(w + MLD_HBH_LEN, 0, msg_len);
    *src_out = src;
    return p;
}

/* 计算校验和并发出。msg_len 只覆盖 ICMPv6 报文（不含 HBH）。 */
static void mld_finish(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                       const arktcp_ip6_addr_t *ip_dst, uint16_t msg_len,
                       const arktcp_ip6_addr_t *src)
{
    uint8_t *m = p->payload + ARKTCP_IP6_HDR_LEN + MLD_HBH_LEN;
    uint32_t sum = arktcp_ip6_pseudo_sum(src, ip_dst, msg_len,
                                         ARKTCP_IP6_NEXT_ICMP6);
    uint16_t csum = arktcp_csum(m, msg_len, sum);

    m[2] = (uint8_t)(csum >> 8);
    m[3] = (uint8_t)(csum & 0xFFu);
    (void)arktcp_ip6_output(netif, p, src, ip_dst,
                            ARKTCP_IP6_NEXT_HOPBY_HOP, MLD_HOPLIMIT);
}

/* MLDv1 报告/离开（类型 131/132）：24 字节 ICMPv6 消息。 */
static void mld_send_v1(arktcp_netif_t *netif,
                        const arktcp_ip6_addr_t *ip_dst,
                        const arktcp_ip6_addr_t *group, uint8_t type,
                        uint16_t max_delay)
{
    arktcp_pbuf_t *p;
    const arktcp_ip6_addr_t *src;
    uint8_t *m;

    p = mld_alloc(netif, ip_dst, MLD_V1_MSG_LEN, &src);
    if (p == NULL) {
        return;
    }
    m = p->payload + ARKTCP_IP6_HDR_LEN + MLD_HBH_LEN;
    m[0] = type;
    m[1] = 0u;
    m[4] = (uint8_t)(max_delay >> 8);
    m[5] = (uint8_t)(max_delay & 0xFFu);
    memcpy(&m[8], group->b, 16);
    mld_finish(netif, p, ip_dst, MLD_V1_MSG_LEN, src);
}

#if ARKTCP_CFG_MLD_VERSION >= 2
typedef struct {
    uint8_t type;
    const arktcp_ip6_addr_t *group;
    const arktcp_ip6_addr_t *srcs;
    uint8_t nsrc;
} mld_rec_t;

/* MLDv2 成员报告（类型 143）：8 字节头 + 若干组记录（8+16+16*n）。 */
static void mld_send_v2(arktcp_netif_t *netif,
                        const mld_rec_t *recs, uint8_t nrec)
{
    arktcp_ip6_addr_t dst;
    arktcp_pbuf_t *p;
    const arktcp_ip6_addr_t *src;
    uint8_t *m;
    uint16_t len = MLD_V2_HDR_LEN;
    uint16_t off;
    uint8_t i;
    uint8_t j;

    if (netif == NULL || recs == NULL || nrec == 0u) {
        return;
    }
    for (i = 0; i < nrec; i++) {
        len = (uint16_t)(len + 20u + 16u * recs[i].nsrc);
    }
    mld_addr_all_mld2(&dst);
    p = mld_alloc(netif, &dst, len, &src);
    if (p == NULL) {
        return;
    }
    m = p->payload + ARKTCP_IP6_HDR_LEN + MLD_HBH_LEN;
    m[0] = (uint8_t)ARKTCP_ICMP6_MLD2_REPORT;
    m[6] = (uint8_t)(nrec >> 8);
    m[7] = (uint8_t)(nrec & 0xFFu);
    off = MLD_V2_HDR_LEN;
    for (i = 0; i < nrec; i++) {
        m[off] = recs[i].type;
        m[off + 1] = 0u;                    /* Aux Data Len */
        m[off + 2] = 0u;
        m[off + 3] = recs[i].nsrc;
        memcpy(&m[off + 4], recs[i].group->b, 16);
        for (j = 0; j < recs[i].nsrc; j++) {
            memcpy(&m[off + 20u + 16u * j], recs[i].srcs[j].b, 16);
        }
        off = (uint16_t)(off + 20u + 16u * recs[i].nsrc);
    }
    mld_finish(netif, p, &dst, len, src);
}
#endif /* ARKTCP_CFG_MLD_VERSION >= 2 */

/* 单个表项按当前模式/源列表发送成员报告。 */
static void mld_report_entry(arktcp_netif_t *netif, const mld_entry_t *e,
                             uint8_t rtype)
{
#if ARKTCP_CFG_MLD_VERSION >= 2
    mld_rec_t rec;

    rec.type = rtype;
    rec.group = &e->group;
    rec.srcs = e->srcs;
    rec.nsrc = e->nsrc;
    mld_send_v2(netif, &rec, 1u);
#else
    /* MLDv1：离开发往 ff02::2，其余报告发往组地址本身 */
    if (rtype == ARKTCP_MLD_REC_CHANGE_TO_INCLUDE && e->nsrc == 0u) {
        arktcp_ip6_addr_t all_routers;
        mld_addr_ff02(&all_routers, 0x02u);
        mld_send_v1(netif, &all_routers, &e->group,
                    (uint8_t)ARKTCP_ICMP6_MLD_DONE, 0u);
    } else {
        mld_send_v1(netif, &e->group, &e->group,
                    (uint8_t)ARKTCP_ICMP6_MLD_REPORT, 0u);
    }
#endif
}

/* 查询响应延迟：在 [0, max_delay] 内按组地址和当前时刻做伪随机，
 * 避免多台主机同一时刻集中应答。max_delay 为 0 时用配置的固定值。 */
static uint32_t mld_rand_delay(uint16_t max_delay_ms, uint32_t salt)
{
    uint32_t span;
    uint32_t r;

    span = max_delay_ms != 0u ? (uint32_t)max_delay_ms
                              : (uint32_t)ARKTCP_CFG_MLD_REPORT_DELAY_MS;
    if (span == 0u) {
        return 0u;
    }
    r = arktcp_port_now_ms() ^ (salt * 2654435761u);
    return r % (span + 1u);
}

/* ---------------------------------------------------------------- */
/* 主机表项                                                          */
/* ---------------------------------------------------------------- */
static mld_entry_t *mld_find(const arktcp_netif_t *netif,
                             const arktcp_ip6_addr_t *group)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MLD_GROUPS; i++) {
        if (g_mld[i].used && g_mld[i].netif == netif &&
            arktcp_ip6_addr_eq(&g_mld[i].group, group)) {
            return &g_mld[i];
        }
    }
    return NULL;
}

static mld_entry_t *mld_alloc_entry(arktcp_netif_t *netif,
                                    const arktcp_ip6_addr_t *group)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MLD_GROUPS; i++) {
        if (!g_mld[i].used) {
            memset(&g_mld[i], 0, sizeof(g_mld[i]));
            g_mld[i].used = 1u;
            g_mld[i].netif = netif;
            g_mld[i].group = *group;
            g_mld[i].mode = ARKTCP_MLD_MODE_EXCLUDE;
            return &g_mld[i];
        }
    }
    return NULL;
}

static int mld_group_is_zero(const arktcp_ip6_addr_t *group)
{
    uint8_t i;

    for (i = 0; i < 16u; i++) {
        if (group->b[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

arktcp_err_t arktcp_mld_init(void)
{
    memset(g_mld, 0, sizeof(g_mld));
#if ARKTCP_CFG_MLD_QUERIER
    memset(g_querier, 0, sizeof(g_querier));
    memset(g_router, 0, sizeof(g_router));
#endif
    return ARKTCP_ERR_OK;
}

int arktcp_mld_is_ssm(const arktcp_ip6_addr_t *group)
{
    if (group == NULL) {
        return 0;
    }
    /* SSM 范围 ff3x::/32（RFC 4607）：首字节 0xFF，第二字节高 4 位为 0011 */
    return (group->b[0] == 0xFFu && (group->b[1] & 0xF0u) == 0x30u) ? 1 : 0;
}

arktcp_err_t arktcp_mld_join_filter(arktcp_netif_t *netif,
                                    const arktcp_ip6_addr_t *group,
                                    uint8_t mode,
                                    const arktcp_ip6_addr_t *srcs,
                                    uint8_t nsrc)
{
    arktcp_ip6_addr_t all_nodes;
    mld_entry_t *e;
    arktcp_ip6_addr_t old_srcs[MLD_SRC_CAP];
    uint8_t old_nsrc;
    uint8_t old_mode;
    uint8_t i;

    if (netif == NULL || group == NULL ||
        !arktcp_ip6_addr_is_multicast(group)) {
        return ARKTCP_ERR_VAL;
    }
    if (mode != ARKTCP_MLD_MODE_INCLUDE && mode != ARKTCP_MLD_MODE_EXCLUDE) {
        return ARKTCP_ERR_VAL;
    }
    /* 所有节点组恒为成员，无需加入 */
    arktcp_ip6_addr_all_nodes(&all_nodes);
    if (arktcp_ip6_addr_eq(group, &all_nodes)) {
        return ARKTCP_ERR_VAL;
    }
    if (nsrc > (uint8_t)ARKTCP_CFG_MLD_SOURCES ||
        (nsrc > 0u && srcs == NULL)) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < nsrc; i++) {
        if (arktcp_ip6_addr_is_multicast(&srcs[i])) {
            return ARKTCP_ERR_VAL;
        }
    }
#if ARKTCP_CFG_MLD_VERSION < 2
    /* MLDv1 无源过滤：只接受全组加入（EXCLUDE、无源） */
    if (mode != ARKTCP_MLD_MODE_EXCLUDE || nsrc != 0u) {
        return ARKTCP_ERR_VAL;
    }
#endif

    e = mld_find(netif, group);
    if (e == NULL) {
        e = mld_alloc_entry(netif, group);
        if (e == NULL) {
            return ARKTCP_ERR_MEM;
        }
        e->mode = mode;
        e->nsrc = nsrc;
        for (i = 0; i < nsrc; i++) {
            e->srcs[i] = srcs[i];
        }
        mld_report_entry(netif, e,
                         (mode == ARKTCP_MLD_MODE_INCLUDE) ?
                         ARKTCP_MLD_REC_MODE_IS_INCLUDE :
                         ARKTCP_MLD_REC_MODE_IS_EXCLUDE);
#if ARKTCP_CFG_ETH_MCAST_MAC
        {
            uint8_t mm[6];
            arktcp_ip6_multicast_mac(group, mm);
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
        mld_entry_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.group = *group;
        tmp.mode = old_mode;
        tmp.nsrc = old_nsrc;
        for (i = 0; i < old_nsrc; i++) {
            tmp.srcs[i] = old_srcs[i];
        }
        mld_report_entry(netif, &tmp,
                         (mode == ARKTCP_MLD_MODE_INCLUDE) ?
                         ARKTCP_MLD_REC_CHANGE_TO_INCLUDE :
                         ARKTCP_MLD_REC_CHANGE_TO_EXCLUDE);
    } else if (mode == ARKTCP_MLD_MODE_INCLUDE) {
        mld_report_entry(netif, e, ARKTCP_MLD_REC_CHANGE_TO_INCLUDE);
    } else {
        /* EXCLUDE→EXCLUDE：只报告被移除的源（BLOCK_OLD_SOURCES） */
        mld_entry_t tmp;
        uint8_t j;
        uint8_t keep;

        memset(&tmp, 0, sizeof(tmp));
        tmp.group = *group;
        for (i = 0; i < old_nsrc; i++) {
            keep = 0u;
            for (j = 0; j < nsrc; j++) {
                if (arktcp_ip6_addr_eq(&old_srcs[i], &srcs[j])) {
                    keep = 1u;
                    break;
                }
            }
            if (!keep && tmp.nsrc < (uint8_t)MLD_SRC_CAP) {
                tmp.srcs[tmp.nsrc] = old_srcs[i];
                tmp.nsrc++;
            }
        }
        if (tmp.nsrc > 0u) {
            mld_report_entry(netif, &tmp, ARKTCP_MLD_REC_BLOCK_OLD_SOURCES);
        }
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_mld_leave_filter(arktcp_netif_t *netif,
                                     const arktcp_ip6_addr_t *group,
                                     uint8_t mode,
                                     const arktcp_ip6_addr_t *srcs,
                                     uint8_t nsrc)
{
    mld_entry_t *e;
    uint8_t i;
    uint8_t j;
    uint8_t removed;

    if (netif == NULL || group == NULL) {
        return ARKTCP_ERR_VAL;
    }
    e = mld_find(netif, group);
    if (e == NULL) {
        return ARKTCP_ERR_NOTFOUND;
    }
    if (mode == ARKTCP_MLD_MODE_INCLUDE && nsrc > 0u && srcs != NULL &&
        e->mode == ARKTCP_MLD_MODE_INCLUDE) {
        /* 只移除指定源；BLOCK_OLD_SOURCES 报告被移除的源 */
        mld_entry_t tmp;

        memset(&tmp, 0, sizeof(tmp));
        tmp.group = *group;
        removed = 0u;
        for (i = 0; i < nsrc; i++) {
            for (j = 0; j < e->nsrc; j++) {
                if (arktcp_ip6_addr_eq(&e->srcs[j], &srcs[i])) {
                    uint8_t k;
                    if (tmp.nsrc < (uint8_t)MLD_SRC_CAP) {
                        tmp.srcs[tmp.nsrc] = e->srcs[j];
                        tmp.nsrc++;
                    }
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
            if (removed && tmp.nsrc > 0u) {
                mld_report_entry(netif, &tmp, ARKTCP_MLD_REC_BLOCK_OLD_SOURCES);
            }
            return ARKTCP_ERR_OK;
        }
        /* 源列表已空：等同完全离开 */
    }
    /* 完全离开：发送 CHANGE_TO_INCLUDE（空源），随后删除表项 */
    {
        mld_entry_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.group = *group;
        tmp.mode = ARKTCP_MLD_MODE_INCLUDE;
        mld_report_entry(netif, &tmp, ARKTCP_MLD_REC_CHANGE_TO_INCLUDE);
    }
#if ARKTCP_CFG_ETH_MCAST_MAC
    {
        uint8_t mm[6];
        arktcp_ip6_multicast_mac(group, mm);
        (void)arktcp_netif_mcast_mac_del(netif, mm);
    }
#endif

    e->used = 0u;
    e->pending = 0u;
    e->nsrc = 0u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_mld_join(arktcp_netif_t *netif,
                             const arktcp_ip6_addr_t *group)
{
    return arktcp_mld_join_filter(netif, group, ARKTCP_MLD_MODE_EXCLUDE,
                                  NULL, 0u);
}

arktcp_err_t arktcp_mld_leave(arktcp_netif_t *netif,
                              const arktcp_ip6_addr_t *group)
{
    return arktcp_mld_leave_filter(netif, group, ARKTCP_MLD_MODE_INCLUDE,
                                   NULL, 0u);
}

int arktcp_mld_is_member(const arktcp_netif_t *netif,
                         const arktcp_ip6_addr_t *group)
{
    arktcp_ip6_addr_t all_nodes;

    if (netif == NULL || group == NULL) {
        return 0;
    }
    /* ff02::1（本链路所有节点）始终属于本机 */
    arktcp_ip6_addr_all_nodes(&all_nodes);
    if (arktcp_ip6_addr_eq(group, &all_nodes)) {
        return 1;
    }
    return mld_find(netif, group) != NULL ? 1 : 0;
}

int arktcp_mld_get_filter(const arktcp_netif_t *netif,
                          const arktcp_ip6_addr_t *group,
                          uint8_t *mode,
                          arktcp_ip6_addr_t *srcs,
                          uint8_t max_src,
                          uint8_t *nsrc)
{
    const mld_entry_t *e;
    uint8_t i;
    uint8_t n;

    if (netif == NULL || group == NULL) {
        return 0;
    }
    e = mld_find(netif, group);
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
#if ARKTCP_CFG_MLD_QUERIER
static void mld_send_query(arktcp_netif_t *netif,
                           const arktcp_ip6_addr_t *group, uint8_t max_resp)
{
    arktcp_ip6_addr_t all_nodes;
    arktcp_ip6_addr_t dst;
    arktcp_pbuf_t *p;
    const arktcp_ip6_addr_t *src;
    uint8_t *m;

    if (group != NULL && !mld_group_is_zero(group)) {
        dst = *group;
    } else {
        arktcp_ip6_addr_all_nodes(&all_nodes);
        dst = all_nodes;
    }
    p = mld_alloc(netif, &dst, MLD_QUERY_BASE, &src);
    if (p == NULL) {
        return;
    }
    m = p->payload + ARKTCP_IP6_HDR_LEN + MLD_HBH_LEN;
    m[0] = (uint8_t)ARKTCP_ICMP6_MLD_QUERY;
    m[1] = 0u;
    m[4] = 0u;
    m[5] = max_resp;                           /* Max Resp Code */
    if (group != NULL) {
        memcpy(&m[8], group->b, 16);           /* 通用查询时为全零 */
    }
    m[24] = 0u;                                /* Resv/S/QRV */
    m[25] = 125u;                              /* QQIC：125 秒 */
    m[26] = 0u;                                /* Number of Sources */
    m[27] = 0u;
    mld_finish(netif, p, &dst, MLD_QUERY_BASE, src);
}

static mld_router_t *mld_router_find(const arktcp_netif_t *netif,
                                     const arktcp_ip6_addr_t *group)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MLD_ROUTER_GROUPS; i++) {
        if (g_router[i].used && g_router[i].netif == netif &&
            arktcp_ip6_addr_eq(&g_router[i].group, group)) {
            return &g_router[i];
        }
    }
    return NULL;
}

static void mld_router_update(arktcp_netif_t *netif,
                              const arktcp_ip6_addr_t *group,
                              uint8_t mode,
                              const arktcp_ip6_addr_t *srcs, uint8_t nsrc,
                              uint32_t now_ms)
{
    mld_router_t *r;
    uint8_t i;
    uint8_t limit;

    if (mld_group_is_zero(group)) {
        return;
    }
    r = mld_router_find(netif, group);
    if (r == NULL) {
        for (i = 0; i < ARKTCP_CFG_MLD_ROUTER_GROUPS; i++) {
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
    limit = (nsrc > (uint8_t)MLD_SRC_CAP) ? (uint8_t)MLD_SRC_CAP : nsrc;
    r->nsrc = limit;
    for (i = 0; i < limit; i++) {
        r->srcs[i] = srcs[i];
    }
    r->expire_ms = now_ms + MLD_MEMBER_TIMEOUT_MS;
    r->q_pending = 0u;
    r->q_retries = 0u;
}

static void mld_router_leave(arktcp_netif_t *netif,
                             const arktcp_ip6_addr_t *group, uint32_t now_ms)
{
    mld_router_t *r = mld_router_find(netif, group);

    if (r == NULL) {
        return;
    }
    if (r->q_pending) {
        return;
    }
    r->q_pending = 1u;
    r->q_retries = (uint8_t)ARKTCP_CFG_MLD_LMQC;
    r->q_next_ms = now_ms + (uint32_t)ARKTCP_CFG_MLD_LMI_MS;
}

arktcp_err_t arktcp_mld_querier_start(arktcp_netif_t *netif)
{
    mld_querier_t *q = NULL;
    uint8_t i;

    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_MLD_QUERIERS; i++) {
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
    q->startup = (uint8_t)ARKTCP_CFG_MLD_STARTUP_QUERIES;
    mld_send_query(netif, NULL, 100u);
    q->next_ms = arktcp_port_now_ms() +
                 ((q->startup > 0u) ? (uint32_t)ARKTCP_CFG_MLD_STARTUP_QUERY_MS
                                    : (uint32_t)ARKTCP_CFG_MLD_QUERY_INTERVAL_MS);
    return ARKTCP_ERR_OK;
}

void arktcp_mld_querier_stop(arktcp_netif_t *netif)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MLD_QUERIERS; i++) {
        if (g_querier[i].used && g_querier[i].netif == netif) {
            g_querier[i].used = 0u;
        }
    }
    for (i = 0; i < ARKTCP_CFG_MLD_ROUTER_GROUPS; i++) {
        if (g_router[i].used && g_router[i].netif == netif) {
            g_router[i].used = 0u;
        }
    }
}

int arktcp_mld_querier_active(const arktcp_netif_t *netif)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_MLD_QUERIERS; i++) {
        if (g_querier[i].used && g_querier[i].netif == netif) {
            return 1;
        }
    }
    return 0;
}

int arktcp_mld_router_membership(const arktcp_netif_t *netif,
                                 const arktcp_ip6_addr_t *group)
{
    if (netif == NULL || group == NULL) {
        return 0;
    }
    return mld_router_find(netif, group) != NULL ? 1 : 0;
}

uint8_t arktcp_mld_router_group_count(const arktcp_netif_t *netif)
{
    uint8_t i;
    uint8_t n = 0u;

    for (i = 0; i < ARKTCP_CFG_MLD_ROUTER_GROUPS; i++) {
        if (g_router[i].used && g_router[i].netif == netif) {
            n++;
        }
    }
    return n;
}

/* 解析 MLDv2 报告中的一条记录并更新组员表 */
static void mld_router_rec(arktcp_netif_t *netif, uint8_t rtype,
                           const arktcp_ip6_addr_t *group,
                           const arktcp_ip6_addr_t *srcs, uint8_t nsrc,
                           uint32_t now_ms)
{
    mld_router_t *r;
    uint8_t i;
    uint8_t j;

    switch (rtype) {
    case ARKTCP_MLD_REC_MODE_IS_INCLUDE:
    case ARKTCP_MLD_REC_CHANGE_TO_INCLUDE:
        mld_router_update(netif, group, ARKTCP_MLD_MODE_INCLUDE,
                          srcs, nsrc, now_ms);
        break;
    case ARKTCP_MLD_REC_MODE_IS_EXCLUDE:
    case ARKTCP_MLD_REC_CHANGE_TO_EXCLUDE:
        mld_router_update(netif, group, ARKTCP_MLD_MODE_EXCLUDE,
                          srcs, nsrc, now_ms);
        break;
    case ARKTCP_MLD_REC_ALLOW_NEW_SOURCES:
    case ARKTCP_MLD_REC_BLOCK_OLD_SOURCES:
        r = mld_router_find(netif, group);
        if (r == NULL) {
            break;
        }
        if (rtype == ARKTCP_MLD_REC_ALLOW_NEW_SOURCES) {
            for (i = 0; i < nsrc; i++) {
                uint8_t found = 0u;
                for (j = 0; j < r->nsrc; j++) {
                    if (arktcp_ip6_addr_eq(&r->srcs[j], &srcs[i])) {
                        found = 1u;
                        break;
                    }
                }
                if (!found && r->nsrc < (uint8_t)MLD_SRC_CAP) {
                    r->srcs[r->nsrc] = srcs[i];
                    r->nsrc++;
                }
            }
        } else {
            for (i = 0; i < nsrc; i++) {
                for (j = 0; j < r->nsrc; j++) {
                    if (arktcp_ip6_addr_eq(&r->srcs[j], &srcs[i])) {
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
        r->expire_ms = now_ms + MLD_MEMBER_TIMEOUT_MS;
        break;
    default:
        break;
    }
}

/* 解析 MLDv2 报告（直接读 pbuf，避免大块临时缓冲） */
static void mld_router_v2_report(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                 uint32_t now_ms)
{
    uint8_t hdr[MLD_V2_HDR_LEN];
    uint8_t rec[20];
    uint16_t len = p->tot_len;
    uint16_t off = MLD_V2_HDR_LEN;
    uint16_t nrec;
    uint16_t i;
    arktcp_ip6_addr_t group;
    arktcp_ip6_addr_t srcs[MLD_SRC_CAP];

    if (len < MLD_V2_HDR_LEN ||
        arktcp_pbuf_copy_partial(p, hdr, MLD_V2_HDR_LEN, 0) != MLD_V2_HDR_LEN) {
        return;
    }
    nrec = (uint16_t)(((uint16_t)hdr[6] << 8) | hdr[7]);
    for (i = 0; i < nrec; i++) {
        uint8_t rtype;
        uint8_t aux_len;
        uint16_t nsrc;
        uint16_t j;
        uint16_t rec_len;

        if ((uint32_t)off + 20u > len ||
            arktcp_pbuf_copy_partial(p, rec, 20u, off) != 20u) {
            break;
        }
        rtype = rec[0];
        aux_len = rec[1];
        nsrc = (uint16_t)(((uint16_t)rec[2] << 8) | rec[3]);
        memcpy(group.b, &rec[4], 16);
        rec_len = (uint16_t)(20u + 4u * aux_len + 16u * nsrc);
        if ((uint32_t)off + rec_len > len) {
            break;
        }
        if (nsrc > (uint16_t)MLD_SRC_CAP) {
            nsrc = (uint16_t)MLD_SRC_CAP;
        }
        for (j = 0; j < nsrc; j++) {
            if (arktcp_pbuf_copy_partial(p, srcs[j].b, 16u,
                                         (uint32_t)off + 20u + 16u * j) != 16u) {
                break;
            }
        }
        mld_router_rec(netif, rtype, &group, srcs, (uint8_t)nsrc, now_ms);
        off = (uint16_t)(off + rec_len);
    }
}
#endif /* ARKTCP_CFG_MLD_QUERIER */

/* ---------------------------------------------------------------- */
/* 输入与定时                                                        */
/* ---------------------------------------------------------------- */
/* 解析查询报文：通用/特定组，v1 用毫秒，v2 用浮点编码 Max Resp Code。 */
static uint16_t mld_query_max_delay(const uint8_t *m, uint16_t len)
{
    uint16_t code = (uint16_t)(((uint16_t)m[4] << 8) | m[5]);
    uint32_t ms;

    if (len < MLD_QUERY_BASE) {
        return code;                           /* v1：直接是毫秒 */
    }
    if (code < 32768u) {
        return code;                           /* v2：单位 1/10 秒，这里按毫秒近似 */
    }
    /* 浮点编码：|1|exp(3)|mant(12)|，值 = (mant|0x1000) << (exp+3) */
    {
        uint8_t exp = (uint8_t)((code >> 12) & 0x07u);
        uint16_t mant = (uint16_t)(code & 0x0FFFu);
        ms = ((uint32_t)(mant | 0x1000u)) << (exp + 3u);
    }
    return (ms > 0xFFFFu) ? 0xFFFFu : (uint16_t)ms;
}

arktcp_err_t arktcp_mld_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                              const arktcp_ip6_addr_t *src,
                              const arktcp_ip6_addr_t *dst)
{
    uint8_t hdr[MLD_QUERY_BASE];
    uint16_t len;
    uint32_t now = arktcp_port_now_ms();

    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    if (netif == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    len = p->tot_len;
    if (len < MLD_V1_MSG_LEN ||
        arktcp_pbuf_copy_partial(p, hdr, MLD_V1_MSG_LEN, 0) != MLD_V1_MSG_LEN) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }

    if (hdr[0] == (uint8_t)ARKTCP_ICMP6_MLD_QUERY) {
        arktcp_ip6_addr_t group;
        uint16_t max_delay;
        uint32_t salt;
        uint8_t i;

        if (len >= MLD_QUERY_BASE) {
            (void)arktcp_pbuf_copy_partial(p, hdr, MLD_QUERY_BASE, 0);
        }
        memcpy(group.b, &hdr[8], 16);
        max_delay = mld_query_max_delay(hdr, len);
        /* 不超过配置的固定应答延迟（0 表示用配置值） */
        if (max_delay == 0u || max_delay > (uint16_t)ARKTCP_CFG_MLD_REPORT_DELAY_MS) {
            max_delay = (uint16_t)ARKTCP_CFG_MLD_REPORT_DELAY_MS;
        }
        salt = ((uint32_t)group.b[12] << 24) | ((uint32_t)group.b[13] << 16) |
               ((uint32_t)group.b[14] << 8) | group.b[15];
        for (i = 0; i < ARKTCP_CFG_MLD_GROUPS; i++) {
            mld_entry_t *e = &g_mld[i];
            if (!e->used || e->netif != netif) {
                continue;
            }
            /* 通用查询（组地址为 0）或针对本组的查询 */
            if (mld_group_is_zero(&group) ||
                arktcp_ip6_addr_eq(&group, &e->group)) {
                e->pending = 1u;
                e->sched_ms = now + mld_rand_delay(max_delay, salt) +
                              (uint32_t)i * 10u;
            }
        }
    }
#if ARKTCP_CFG_MLD_QUERIER
    else if (hdr[0] == (uint8_t)ARKTCP_ICMP6_MLD_REPORT) {
        if (len >= MLD_V1_MSG_LEN) {
            arktcp_ip6_addr_t group;
            memcpy(group.b, &hdr[8], 16);
            if (!mld_group_is_zero(&group)) {
                mld_router_update(netif, &group, ARKTCP_MLD_MODE_EXCLUDE,
                                  NULL, 0u, now);
            }
        }
    } else if (hdr[0] == (uint8_t)ARKTCP_ICMP6_MLD_DONE) {
        if (len >= MLD_V1_MSG_LEN) {
            arktcp_ip6_addr_t group;
            memcpy(group.b, &hdr[8], 16);
            if (!mld_group_is_zero(&group)) {
                mld_router_leave(netif, &group, now);
            }
        }
    } else if (hdr[0] == (uint8_t)ARKTCP_ICMP6_MLD2_REPORT) {
        mld_router_v2_report(netif, p, now);
    }
#else
    ARKTCP_UNUSED(now);
#endif
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_OK;
}

void arktcp_mld_tmr(uint32_t now_ms)
{
    uint8_t i;

    /* 主机侧：发送到期的查询响应 */
#if ARKTCP_CFG_MLD_VERSION >= 2
    for (i = 0; i < ARKTCP_CFG_MLD_GROUPS; i++) {
        mld_entry_t *e = &g_mld[i];
        mld_rec_t recs[ARKTCP_CFG_MLD_GROUPS];
        arktcp_netif_t *nif;
        uint8_t nrec = 0u;
        uint8_t j;

        if (!e->used || !e->pending ||
            (int32_t)(now_ms - e->sched_ms) < 0) {
            continue;
        }
        nif = e->netif;
        /* 同一网卡上所有到期表项合并进一个 v2 报告 */
        for (j = 0; j < ARKTCP_CFG_MLD_GROUPS; j++) {
            mld_entry_t *f = &g_mld[j];
            if (f->used && f->pending && f->netif == nif &&
                (int32_t)(now_ms - f->sched_ms) >= 0) {
                f->pending = 0u;
                recs[nrec].type = (f->mode == ARKTCP_MLD_MODE_INCLUDE) ?
                                  ARKTCP_MLD_REC_MODE_IS_INCLUDE :
                                  ARKTCP_MLD_REC_MODE_IS_EXCLUDE;
                recs[nrec].group = &f->group;
                recs[nrec].srcs = f->srcs;
                recs[nrec].nsrc = f->nsrc;
                nrec++;
            }
        }
        if (nrec > 0u) {
            mld_send_v2(nif, recs, nrec);
        }
    }
#else
    for (i = 0; i < ARKTCP_CFG_MLD_GROUPS; i++) {
        mld_entry_t *e = &g_mld[i];
        if (e->used && e->pending &&
            (int32_t)(now_ms - e->sched_ms) >= 0) {
            e->pending = 0u;
            mld_send_v1(e->netif, &e->group, &e->group,
                        (uint8_t)ARKTCP_ICMP6_MLD_REPORT, 0u);
        }
    }
#endif

#if ARKTCP_CFG_MLD_QUERIER
    /* 查询器：周期通用查询 */
    for (i = 0; i < ARKTCP_CFG_MLD_QUERIERS; i++) {
        mld_querier_t *q = &g_querier[i];
        if (!q->used || (int32_t)(now_ms - q->next_ms) < 0) {
            continue;
        }
        mld_send_query(q->netif, NULL, 100u);
        if (q->startup > 0u) {
            q->startup--;
        }
        q->next_ms = now_ms +
                     ((q->startup > 0u) ?
                      (uint32_t)ARKTCP_CFG_MLD_STARTUP_QUERY_MS :
                      (uint32_t)ARKTCP_CFG_MLD_QUERY_INTERVAL_MS);
    }
    /* 组员表：老化与离开重传 */
    for (i = 0; i < ARKTCP_CFG_MLD_ROUTER_GROUPS; i++) {
        mld_router_t *r = &g_router[i];
        if (!r->used) {
            continue;
        }
        if (r->q_pending && (int32_t)(now_ms - r->q_next_ms) >= 0) {
            if (r->q_retries == 0u) {
                r->used = 0u;
                continue;
            }
            mld_send_query(r->netif, &r->group,
                           (uint8_t)(ARKTCP_CFG_MLD_LMI_MS / 100));
            r->q_retries--;
            r->q_next_ms = now_ms + (uint32_t)ARKTCP_CFG_MLD_LMI_MS;
        }
        if ((int32_t)(now_ms - r->expire_ms) >= 0) {
            r->used = 0u;
        }
    }
#endif /* ARKTCP_CFG_MLD_QUERIER */
}

#else /* !(ARKTCP_CFG_MLD && ARKTCP_CFG_IP6) */
/* 关闭时本翻译单元为空；头文件提供同名 static inline 空实现。 */
typedef int arktcp_mld_disabled_t;

#endif /* ARKTCP_CFG_MLD && ARKTCP_CFG_IP6 */

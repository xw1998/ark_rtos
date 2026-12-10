/**
* @file arktcp_rpl.c
* @brief RPL（RFC 6550）子集实现：DIO/DIS/DAO/DAO-ACK、OF0 跳数形态、
*        存储模式向下路由安装。
*
* 实现边界见 arktcp_rpl.h 与 docs/DEBTS.md：不做 RPL 安全、非存储模式、
* 多实例并行、多播 DAO、ETX 度量与目标聚合。所有表项静态，无动态内存。
*/
#include "arktcp_priv.h"
#include "arktcp_rpl.h"
#include "arktcp_ip6.h"
#include "arktcp_route.h"

#include <string.h>

#if ARKTCP_CFG_RPL && ARKTCP_CFG_IP6

#define RPL_DIO_BASE      24u
#define RPL_DIS_BASE      3u
#define RPL_DAO_BASE      4u
#define RPL_DAO_ACK_BASE  5u
#define RPL_DIO_MAX       (RPL_DIO_BASE + 16u + 32u)
#define RPL_DAO_MAX       (RPL_DAO_BASE + 2u + 16u + 2u + 4u)
#define RPL_MSG_MAX       96u
#define RPL_ICMP6_NEXTHDR 58u
#define RPL_HOPLIMIT      255u
#define RPL_DIS_INTERVAL  10000u
#define RPL_DAO_ACK_OK    0u

static arktcp_rpl_t *g_rpl;

/* ---------------------------------------------------------------- */
/* 小工具                                                            */
/* ---------------------------------------------------------------- */

static uint16_t rd16(const uint8_t *b)
{
    return (uint16_t)(((uint16_t)b[0] << 8) | (uint16_t)b[1]);
}

static void wr16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v >> 8);
    b[1] = (uint8_t)v;
}

static void wr32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
}

static void all_rpl_nodes(arktcp_ip6_addr_t *out)
{
    memset(out, 0, sizeof(*out));
    out->b[0] = 0xFFu;
    out->b[1] = 0x02u;
    out->b[15] = 0x1Au;   /* ff02::1a */
}

static const arktcp_ip6_addr_t *rpl_linklocal(const arktcp_rpl_t *rpl)
{
    uint8_t i;

    if (rpl == NULL || rpl->netif == NULL) {
        return NULL;
    }
    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        const arktcp_netif_ip6_t *e = &rpl->netif->ip6[i];
        if (e->state == ARKTCP_NETIF_IP6_PREFERRED &&
            arktcp_ip6_addr_is_linklocal(&e->addr)) {
            return &e->addr;
        }
    }
    return arktcp_netif_ip6_get(rpl->netif);
}

static arktcp_rpl_dodag_t *dodag_find(arktcp_rpl_t *rpl, uint8_t iid,
                                      const arktcp_ip6_addr_t *id)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_RPL_DODAG_NUM; i++) {
        arktcp_rpl_dodag_t *d = &rpl->dodag[i];
        if (d->used && d->instance_id == iid &&
            arktcp_ip6_addr_eq(&d->dodag_id, id)) {
            return d;
        }
    }
    return NULL;
}

static arktcp_rpl_dodag_t *dodag_alloc(arktcp_rpl_t *rpl, uint8_t iid,
                                       const arktcp_ip6_addr_t *id)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_RPL_DODAG_NUM; i++) {
        arktcp_rpl_dodag_t *d = &rpl->dodag[i];
        if (!d->used) {
            memset(d, 0, sizeof(*d));
            d->used = 1u;
            d->instance_id = iid;
            d->dodag_id = *id;
            d->rank = ARKTCP_RPL_RANK_INFINITE;
            d->parent_rank = ARKTCP_RPL_RANK_INFINITE;
            return d;
        }
    }
    return NULL;
}

static const arktcp_rpl_dodag_t *dodag_instance_c(const arktcp_rpl_t *rpl,
                                                  uint8_t iid)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_RPL_DODAG_NUM; i++) {
        if (rpl->dodag[i].used && rpl->dodag[i].instance_id == iid) {
            return &rpl->dodag[i];
        }
    }
    return NULL;
}

static arktcp_rpl_dodag_t *dodag_instance(arktcp_rpl_t *rpl, uint8_t iid)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_RPL_DODAG_NUM; i++) {
        if (rpl->dodag[i].used && rpl->dodag[i].instance_id == iid) {
            return &rpl->dodag[i];
        }
    }
    return NULL;
}

/* ---------------------------------------------------------------- */
/* 发送                                                              */
/* ---------------------------------------------------------------- */

static arktcp_err_t rpl_send(arktcp_rpl_t *rpl, const arktcp_ip6_addr_t *dst,
                             uint8_t code, const uint8_t *body, uint16_t len)
{
    arktcp_pbuf_t *p;
    uint8_t *w;
    const arktcp_ip6_addr_t *src;
    uint32_t sum;
    uint16_t msg_len;
    uint16_t csum;

    if (rpl == NULL || rpl->netif == NULL || dst == NULL || len == 0u) {
        return ARKTCP_ERR_VAL;
    }
    src = rpl_linklocal(rpl);
    if (src == NULL) {
        return ARKTCP_ERR_VAL;
    }
    msg_len = (uint16_t)(4u + len);
    p = arktcp_ip6_pbuf_alloc(msg_len);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    w = (uint8_t *)p->payload + ARKTCP_IP6_HDR_LEN;
    w[0] = (uint8_t)ARKTCP_RPL_ICMP6_TYPE;
    w[1] = code;
    w[2] = 0u;
    w[3] = 0u;
    memcpy(&w[4], body, len);
    sum = arktcp_ip6_pseudo_sum(src, dst, msg_len, RPL_ICMP6_NEXTHDR);
    csum = arktcp_csum(w, msg_len, sum);
    w[2] = (uint8_t)(csum >> 8);
    w[3] = (uint8_t)csum;
    return arktcp_ip6_output(rpl->netif, p, src, dst, RPL_ICMP6_NEXTHDR,
                             RPL_HOPLIMIT);
}

static void dio_schedule(arktcp_rpl_t *rpl, arktcp_rpl_dodag_t *d,
                         uint32_t now_ms, int reset)
{
    uint32_t interval;
    uint32_t max_interval = rpl->dio_min_ms;
    uint8_t i;

    for (i = 0; i < rpl->dio_doublings; i++) {
        max_interval <<= 1;
        if (max_interval == 0u) {
            max_interval = 0xFFFFFFFFu;
            break;
        }
    }
    if (reset || d->interval_ms < rpl->dio_min_ms ||
        d->interval_ms > max_interval) {
        interval = rpl->dio_min_ms;
    } else {
        interval = d->interval_ms << 1;
        if (interval > max_interval) {
            interval = max_interval;
        }
    }
    d->interval_ms = interval;
    d->next_dio_ms = now_ms + interval;
}

arktcp_err_t arktcp_rpl_send_dio(arktcp_rpl_t *rpl, uint8_t instance_id)
{
    arktcp_rpl_dodag_t *d;
    uint8_t b[RPL_DIO_MAX];
    uint16_t i;
    arktcp_ip6_addr_t all;
    arktcp_err_t rc;

    if (rpl == NULL) {
        return ARKTCP_ERR_VAL;
    }
    d = dodag_instance(rpl, instance_id);
    if (d == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(b, 0, sizeof(b));
    b[0] = d->instance_id;
    b[1] = d->version;
    wr16(&b[2], d->rank);
    b[4] = (uint8_t)((d->g != 0u ? 0x80u : 0u) |
                     ((uint8_t)(d->mop & 0x07u) << 3) |
                     (uint8_t)(d->prf & 0x07u));
    b[5] = d->dtsn;
    memcpy(&b[8], d->dodag_id.b, ARKTCP_IP6_ADDR_LEN);
    i = RPL_DIO_BASE;

    /* DODAG Configuration（长度 14） */
    b[i++] = ARKTCP_RPL_OPT_DODAG_CONF;
    b[i++] = 14u;
    b[i++] = 0u;                                  /* flags */
    b[i++] = rpl->dio_doublings;
    b[i++] = 0u;                                  /* DIOIntMin（编码值，本实现不依此调度） */
    b[i++] = 0u;                                  /* DIORedundancyConstant */
    wr16(&b[i], rpl->min_hop_rank_increase);
    i = (uint16_t)(i + 2u);
    wr16(&b[i], rpl->ocp);
    i = (uint16_t)(i + 2u);
    b[i++] = 0u;
    b[i++] = rpl->default_lifetime;
    wr16(&b[i], rpl->lifetime_unit);
    i = (uint16_t)(i + 2u);
    wr16(&b[i], 0u);
    i = (uint16_t)(i + 2u);

    /* 根节点或已学空前缀的节点通告 Prefix Information（长度 30） */
    if (d->prefix_len == 64u) {
        b[i++] = ARKTCP_RPL_OPT_PREFIX;
        b[i++] = 30u;
        b[i++] = d->prefix_len;
        b[i++] = 0u;
        wr32(&b[i], 0xFFFFFFFFu);                 /* Valid Lifetime */
        i = (uint16_t)(i + 4u);
        wr32(&b[i], 0xFFFFFFFFu);                 /* Preferred Lifetime */
        i = (uint16_t)(i + 4u);
        wr32(&b[i], 0u);
        i = (uint16_t)(i + 4u);
        memcpy(&b[i], d->prefix.b, ARKTCP_IP6_ADDR_LEN);
        i = (uint16_t)(i + ARKTCP_IP6_ADDR_LEN);
    }

    all_rpl_nodes(&all);
    rc = rpl_send(rpl, &all, ARKTCP_RPL_CODE_DIO, b, i);
    if (rc == ARKTCP_ERR_OK) {
        rpl->stats.dio_sent++;
    }
    return rc;
}

arktcp_err_t arktcp_rpl_send_dis(arktcp_rpl_t *rpl, uint8_t instance_id)
{
    uint8_t b[RPL_DIS_BASE];
    arktcp_ip6_addr_t all;
    arktcp_err_t rc;

    if (rpl == NULL) {
        return ARKTCP_ERR_VAL;
    }
    b[0] = instance_id;
    b[1] = 0u;
    b[2] = 0u;
    all_rpl_nodes(&all);
    rc = rpl_send(rpl, &all, ARKTCP_RPL_CODE_DIS, b, RPL_DIS_BASE);
    if (rc == ARKTCP_ERR_OK) {
        rpl->stats.dis_sent++;
    }
    return rc;
}

/* 构造并发送 DAO：target 前缀 + Transit（E=1，父地址省略）。 */
static arktcp_err_t rpl_send_dao_to(arktcp_rpl_t *rpl,
                                    const arktcp_ip6_addr_t *dst,
                                    uint8_t instance_id, uint8_t seq,
                                    const arktcp_ip6_addr_t *prefix,
                                    uint8_t prefix_len)
{
    uint8_t b[RPL_DAO_MAX];
    uint16_t i;
    arktcp_err_t rc;

    memset(b, 0, sizeof(b));
    b[0] = instance_id;
    b[1] = 0u;                     /* K=0、D=0 */
    b[2] = 0u;
    b[3] = seq;
    i = RPL_DAO_BASE;
    b[i++] = ARKTCP_RPL_OPT_TARGET;
    b[i++] = (prefix_len == 64u) ? 16u : 0u;
    if (prefix_len == 64u) {
        memcpy(&b[i], prefix->b, ARKTCP_IP6_ADDR_LEN);
        i = (uint16_t)(i + ARKTCP_IP6_ADDR_LEN);
    }
    b[i++] = ARKTCP_RPL_OPT_TRANSIT;
    b[i++] = 4u;
    b[i++] = 0x80u;                /* E=1：父地址省略 */
    b[i++] = 0u;                   /* Path Control */
    b[i++] = seq;                  /* Path Sequence */
    b[i++] = rpl->default_lifetime;
    rc = rpl_send(rpl, dst, ARKTCP_RPL_CODE_DAO, b, i);
    if (rc == ARKTCP_ERR_OK) {
        rpl->stats.dao_sent++;
    }
    return rc;
}

arktcp_err_t arktcp_rpl_send_dao(arktcp_rpl_t *rpl, uint8_t instance_id)
{
    arktcp_rpl_dodag_t *d;

    if (rpl == NULL) {
        return ARKTCP_ERR_VAL;
    }
    d = dodag_instance(rpl, instance_id);
    if (d == NULL || d->joined == 0u || d->prefix_len != 64u) {
        return ARKTCP_ERR_VAL;
    }
    d->seq = (uint8_t)(d->seq + 1u);
    return rpl_send_dao_to(rpl, &d->parent, instance_id, d->seq, &d->prefix,
                           d->prefix_len);
}

static void send_dao_ack(arktcp_rpl_t *rpl, const arktcp_ip6_addr_t *dst,
                         uint8_t instance_id, uint8_t seq, uint8_t status)
{
    uint8_t b[RPL_DAO_ACK_BASE];

    b[0] = instance_id;
    b[1] = 0u;
    b[2] = 0u;
    b[3] = seq;
    b[4] = status;
    (void)rpl_send(rpl, dst, ARKTCP_RPL_CODE_DAO_ACK, b, RPL_DAO_ACK_BASE);
}

/* ---------------------------------------------------------------- */
/* 接收                                                              */
/* ---------------------------------------------------------------- */

static void dio_options(arktcp_rpl_t *rpl, arktcp_rpl_dodag_t *d,
                        const uint8_t *b, uint16_t len, uint16_t i)
{
    while (i < len) {
        uint8_t t = b[i];
        uint8_t l;
        uint16_t off;

        if (t == ARKTCP_RPL_OPT_PAD1) {
            i = (uint16_t)(i + 1u);
            continue;
        }
        if ((uint16_t)(i + 2u) > len) {
            rpl->stats.bad++;
            return;
        }
        l = b[i + 1u];
        off = (uint16_t)(i + 2u);
        if ((uint16_t)(off + l) > len) {
            rpl->stats.bad++;
            return;
        }
        if (t == ARKTCP_RPL_OPT_DODAG_CONF && l >= 14u) {
            uint16_t minhop = rd16(&b[off + 4u]);
            if (minhop > 0u) {
                rpl->min_hop_rank_increase = minhop;
            }
            rpl->ocp = rd16(&b[off + 6u]);
        } else if (t == ARKTCP_RPL_OPT_PREFIX && l == 30u) {
            uint8_t plen = b[off];
            if (plen == 64u) {
                memcpy(d->prefix.b, &b[off + 14u], ARKTCP_IP6_ADDR_LEN);
                memset(&d->prefix.b[8], 0, 8u);
                d->prefix_len = plen;
            }
        }
        i = (uint16_t)(off + l);
    }
}

static void dio_input(arktcp_rpl_t *rpl, const uint8_t *b, uint16_t len,
                      const arktcp_ip6_addr_t *src)
{
    uint8_t iid;
    uint8_t version;
    uint8_t gmop;
    uint8_t dtsn;
    uint8_t prf;
    uint8_t mop;
    uint8_t g;
    uint16_t rank;
    arktcp_ip6_addr_t id;
    arktcp_rpl_dodag_t *d;

    rpl->stats.dio_recv++;
    if (len < RPL_DIO_BASE) {
        rpl->stats.bad++;
        return;
    }
    iid = b[0];
    version = b[1];
    rank = rd16(&b[2]);
    gmop = b[4];
    dtsn = b[5];
    g = (uint8_t)((gmop & 0x80u) != 0u);
    mop = (uint8_t)((gmop >> 3) & 0x07u);
    prf = (uint8_t)(gmop & 0x07u);
    arktcp_ip6_addr_set(&id, &b[8]);

    d = dodag_find(rpl, iid, &id);
    if (d == NULL) {
        if (rpl->is_root != 0u || rpl->joining == 0u ||
            iid != rpl->join_iid) {
            return;    /* 未订阅该实例：忽略，不为其建表 */
        }
        d = dodag_alloc(rpl, iid, &id);
        if (d == NULL) {
            rpl->stats.bad++;
            return;
        }
        d->version = version;
        d->mop = mop;
        d->g = g;
        d->prf = prf;
        d->dtsn = dtsn;
        d->prefix_len = rpl->is_root ? rpl->prefix_len : 0u;
        if (rpl->is_root) {
            d->prefix = rpl->prefix;
            d->rank = ARKTCP_RPL_RANK_ROOT;
            d->dodag_rank = 1u;
            d->joined = 1u;
        } else {
            d->rank = ARKTCP_RPL_RANK_INFINITE;
            d->parent_rank = ARKTCP_RPL_RANK_INFINITE;
        }
    }

    /* 版本更新（RFC 6550 §8.2.2.2 的序列比较）→ 重置本 DODAG 状态 */
    if ((int8_t)(version - d->version) > 0) {
        d->version = version;
        d->rank = rpl->is_root ? ARKTCP_RPL_RANK_ROOT : ARKTCP_RPL_RANK_INFINITE;
        d->parent_rank = ARKTCP_RPL_RANK_INFINITE;
        d->joined = rpl->is_root ? 1u : 0u;
        d->prefix_len = rpl->is_root ? rpl->prefix_len : 0u;
        d->seq = 0u;
        memset(&d->parent, 0, sizeof(d->parent));
    }
    dio_options(rpl, d, b, len, RPL_DIO_BASE);

    if (rpl->is_root) {
        return;
    }

    /* 父节点秩变为无穷：视为链路/路由失效，脱离该父 */
    if (rank >= ARKTCP_RPL_RANK_INFINITE) {
        if (d->joined != 0u && arktcp_ip6_addr_eq(src, &d->parent)) {
            d->joined = 0u;
            d->rank = ARKTCP_RPL_RANK_INFINITE;
            d->parent_rank = ARKTCP_RPL_RANK_INFINITE;
            d->interval_ms = 0u;
            d->next_dio_ms = 0u;
        }
        return;
    }
    if (rank >= rpl->rank_limit) {
        return;
    }

    {
        uint16_t new_rank = (uint16_t)(rank + rpl->min_hop_rank_increase);
        int better;

        if (new_rank > ARKTCP_RPL_RANK_INFINITE - 1u) {
            new_rank = (uint16_t)(ARKTCP_RPL_RANK_INFINITE - 1u);
        }
        if (d->joined != 0u && arktcp_ip6_addr_eq(src, &d->parent)) {
            /* 同一父节点：更新秩与刷新其参数，不需要切换 */
            d->parent_rank = rank;
            d->rank = new_rank;
            d->mop = mop;
            d->g = g;
            return;
        }
        better = (d->joined == 0u) || (rank < d->parent_rank) ||
                 (rank == d->parent_rank && prf > d->prf);
        if (!better) {
            return;
        }
        d->parent = *src;
        d->parent_rank = rank;
        d->rank = new_rank;
        d->mop = mop;
        d->g = g;
        d->prf = prf;
        d->dtsn = dtsn;
        d->joined = 1u;
        d->dodag_rank = (uint16_t)(rank / (rpl->min_hop_rank_increase != 0u
                                          ? rpl->min_hop_rank_increase : 1u));
        d->interval_ms = 0u;
        rpl->stats.parents_switched++;

        /* 成为路由器：立即广播一次 DIO 让子节点跟上 */
        (void)arktcp_rpl_send_dio(rpl, iid);
        dio_schedule(rpl, d, 0u, 1);
        /* 向上通告目的前缀（存储模式） */
        if (d->prefix_len == 64u) {
            (void)arktcp_rpl_send_dao(rpl, iid);
        }
        rpl->joining = 0u;
    }
}

static void dao_input(arktcp_rpl_t *rpl, const uint8_t *b, uint16_t len,
                      const arktcp_ip6_addr_t *src)
{
    uint8_t iid;
    uint8_t flags;
    uint8_t k;
    uint8_t seq;
    uint16_t i;
    uint8_t target[16];
    int has_target = 0;

    rpl->stats.dao_recv++;
    if (len < RPL_DAO_BASE) {
        rpl->stats.bad++;
        return;
    }
    iid = b[0];
    flags = b[1];
    k = (uint8_t)((flags & 0x80u) != 0u);
    seq = b[3];
    i = RPL_DAO_BASE;
    while (i < len) {
        uint8_t t = b[i];
        uint8_t l;
        uint16_t off;

        if (t == ARKTCP_RPL_OPT_PAD1) {
            i = (uint16_t)(i + 1u);
            continue;
        }
        if ((uint16_t)(i + 2u) > len) {
            rpl->stats.bad++;
            break;
        }
        l = b[i + 1u];
        off = (uint16_t)(i + 2u);
        if ((uint16_t)(off + l) > len) {
            rpl->stats.bad++;
            break;
        }
        if (t == ARKTCP_RPL_OPT_TARGET && l == 16u) {
            memcpy(target, &b[off], 16u);
            has_target = 1;
        }
        i = (uint16_t)(off + l);
    }

    if (has_target != 0) {
        arktcp_ip6_addr_t prefix;

        arktcp_ip6_addr_set(&prefix, target);
        memset(&prefix.b[8], 0, 8u);
        /* 下一跳＝DAO 源地址；失效期限由上层/管理器负责，这里只做安装 */
        if (arktcp_route6_add(&prefix, 64u, src, rpl->netif) == ARKTCP_ERR_OK) {
            rpl->stats.routes_installed++;
        }
        /* 存储模式：非根节点继续向上转发（同一 Target） */
        if (rpl->is_root == 0u) {
            arktcp_rpl_dodag_t *d = dodag_instance(rpl, iid);
            if (d != NULL && d->joined != 0u) {
                (void)rpl_send_dao_to(rpl, &d->parent, iid, seq, &prefix, 64u);
            }
        }
    }
    if (k != 0u) {
        send_dao_ack(rpl, src, iid, seq, RPL_DAO_ACK_OK);
    }
}

arktcp_err_t arktcp_rpl_input(arktcp_pbuf_t *p, const arktcp_ip6_addr_t *src,
                             const arktcp_ip6_addr_t *dst)
{
    uint8_t buf[RPL_MSG_MAX];
    uint16_t n;
    uint8_t code;

    if (p == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (g_rpl == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    n = p->tot_len > (uint16_t)sizeof(buf) ? (uint16_t)sizeof(buf) : p->tot_len;
    (void)arktcp_pbuf_copy_partial(p, buf, n, 0u);
    arktcp_pbuf_free(p);
    if (n < 4u) {
        g_rpl->stats.bad++;
        return ARKTCP_ERR_VAL;
    }
    if (buf[0] != (uint8_t)ARKTCP_RPL_ICMP6_TYPE) {
        g_rpl->stats.bad++;
        return ARKTCP_ERR_VAL;
    }
    code = buf[1];
    switch (code) {
    case ARKTCP_RPL_CODE_DIO:
        dio_input(g_rpl, &buf[4], (uint16_t)(n - 4u), src);
        break;
    case ARKTCP_RPL_CODE_DIS:
        g_rpl->stats.dis_recv++;
        if (g_rpl->is_root != 0u) {
            (void)arktcp_rpl_send_dio(g_rpl, buf[4]);
        } else {
            /* 叶节点收到 DIS：如果已有 DODAG 就回一个 DIO（做父节点） */
            arktcp_rpl_dodag_t *d = dodag_instance(g_rpl, buf[4]);
            if (d != NULL && d->joined != 0u) {
                (void)arktcp_rpl_send_dio(g_rpl, d->instance_id);
            }
        }
        break;
    case ARKTCP_RPL_CODE_DAO:
        dao_input(g_rpl, &buf[4], (uint16_t)(n - 4u), src);
        break;
    case ARKTCP_RPL_CODE_DAO_ACK:
        g_rpl->stats.dao_ack_recv++;
        break;
    default:
        g_rpl->stats.bad++;
        break;
    }
    (void)dst;
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 生命周期                                                          */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_rpl_init(arktcp_rpl_t *rpl, arktcp_netif_t *netif)
{
    if (rpl == NULL || netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(rpl, 0, sizeof(*rpl));
    rpl->netif = netif;
    rpl->default_lifetime = 30u;
    rpl->lifetime_unit = 60u;
    rpl->min_hop_rank_increase = 256u;
    rpl->ocp = 1u;                 /* OF0 */
    rpl->dio_min_ms = 4000u;
    rpl->dio_doublings = 6u;       /* 上限 4s << 6 = 256s */
    rpl->rank_limit = (uint16_t)(ARKTCP_RPL_RANK_INFINITE - 1u);
    return ARKTCP_ERR_OK;
}

void arktcp_rpl_attach(arktcp_rpl_t *rpl)
{
    g_rpl = rpl;
}

arktcp_err_t arktcp_rpl_root_start(arktcp_rpl_t *rpl, uint8_t instance_id,
                                  const arktcp_ip6_addr_t *dodag_id,
                                  const arktcp_ip6_addr_t *prefix,
                                  uint8_t prefix_len)
{
    arktcp_rpl_dodag_t *d;
    arktcp_ip6_addr_t id;

    if (rpl == NULL || rpl->netif == NULL || instance_id > 127u) {
        return ARKTCP_ERR_VAL;
    }
    if (prefix_len != 0u && prefix_len != 64u) {
        return ARKTCP_ERR_VAL;
    }
    if (dodag_id != NULL && !arktcp_ip6_addr_is_unspecified(dodag_id)) {
        id = *dodag_id;
    } else if (prefix != NULL && prefix_len == 64u) {
        id = *prefix;
    } else {
        const arktcp_ip6_addr_t *ll = rpl_linklocal(rpl);
        if (ll == NULL) {
            return ARKTCP_ERR_VAL;
        }
        id = *ll;
    }
    rpl->is_root = 1u;
    if (prefix_len == 64u) {
        rpl->prefix = *prefix;
        rpl->prefix_len = prefix_len;
    }
    d = dodag_find(rpl, instance_id, &id);
    if (d == NULL) {
        d = dodag_alloc(rpl, instance_id, &id);
        if (d == NULL) {
            return ARKTCP_ERR_MEM;
        }
    }
    d->version = 1u;
    d->mop = ARKTCP_RPL_MOP_STORING;
    d->g = 1u;
    d->prf = 0u;
    d->rank = ARKTCP_RPL_RANK_ROOT;
    d->dodag_rank = 1u;
    d->joined = 1u;
    d->parent_rank = ARKTCP_RPL_RANK_ROOT;
    d->prefix_len = prefix_len;
    if (prefix_len == 64u) {
        d->prefix = *prefix;
    }
    d->interval_ms = 0u;
    dio_schedule(rpl, d, 0u, 1);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_rpl_join(arktcp_rpl_t *rpl, uint8_t instance_id)
{
    if (rpl == NULL || rpl->netif == NULL || instance_id > 127u) {
        return ARKTCP_ERR_VAL;
    }
    rpl->joining = 1u;
    rpl->join_iid = instance_id;
    rpl->last_dis_ms = 0u;
    return arktcp_rpl_send_dis(rpl, instance_id);
}

void arktcp_rpl_stop(arktcp_rpl_t *rpl)
{
    if (rpl == NULL) {
        return;
    }
    if (g_rpl == rpl) {
        g_rpl = NULL;
    }
    memset(rpl, 0, sizeof(*rpl));
}

void arktcp_rpl_tmr(arktcp_rpl_t *rpl, uint32_t now_ms)
{
    uint8_t i;

    if (rpl == NULL || rpl->netif == NULL) {
        return;
    }
    if (rpl->joining != 0u && rpl->is_root == 0u &&
        (uint32_t)(now_ms - rpl->last_dis_ms) >= RPL_DIS_INTERVAL) {
        (void)arktcp_rpl_send_dis(rpl, rpl->join_iid);
        rpl->last_dis_ms = now_ms;
    }
    for (i = 0; i < ARKTCP_RPL_DODAG_NUM; i++) {
        arktcp_rpl_dodag_t *d = &rpl->dodag[i];
        if (!d->used) {
            continue;
        }
        if (d->joined == 0u) {
            continue;
        }
        if ((int32_t)(now_ms - d->next_dio_ms) >= 0) {
            dio_schedule(rpl, d, now_ms, 0);
            (void)arktcp_rpl_send_dio(rpl, d->instance_id);
        }
    }
}

uint16_t arktcp_rpl_rank(const arktcp_rpl_t *rpl, uint8_t instance_id)
{
    const arktcp_rpl_dodag_t *d;

    if (rpl == NULL) {
        return ARKTCP_RPL_RANK_INFINITE;
    }
    d = dodag_instance_c(rpl, instance_id);
    if (d == NULL) {
        return ARKTCP_RPL_RANK_INFINITE;
    }
    return d->rank;
}

arktcp_err_t arktcp_rpl_parent(const arktcp_rpl_t *rpl, uint8_t instance_id,
                               arktcp_ip6_addr_t *out)
{
    const arktcp_rpl_dodag_t *d;

    if (rpl == NULL || out == NULL) {
        return ARKTCP_ERR_VAL;
    }
    d = dodag_instance_c(rpl, instance_id);
    if (d == NULL || d->joined == 0u) {
        return ARKTCP_ERR_NOTFOUND;
    }
    *out = d->parent;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_rpl_prefix(const arktcp_rpl_t *rpl, uint8_t instance_id,
                               arktcp_ip6_addr_t *out, uint8_t *prefix_len)
{
    const arktcp_rpl_dodag_t *d;

    if (rpl == NULL || out == NULL || prefix_len == NULL) {
        return ARKTCP_ERR_VAL;
    }
    d = dodag_instance_c(rpl, instance_id);
    if (d == NULL || d->prefix_len == 0u) {
        return ARKTCP_ERR_NOTFOUND;
    }
    *out = d->prefix;
    *prefix_len = d->prefix_len;
    return ARKTCP_ERR_OK;
}

const arktcp_rpl_stats_t *arktcp_rpl_get_stats(const arktcp_rpl_t *rpl)
{
    return (rpl != NULL) ? &rpl->stats : NULL;
}

#endif /* ARKTCP_CFG_RPL && ARKTCP_CFG_IP6 */

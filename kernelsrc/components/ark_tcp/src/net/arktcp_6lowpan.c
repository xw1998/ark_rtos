/**
* @file arktcp_6lowpan.c
* @brief 6LoWPAN 实现：RFC 4944 分发/分片 + RFC 6282 IPHC/NHC。
*
* 设计要点：
*   - 纯函数式编解码，除实例内的重组槽与工作缓冲外不使用任何静态全局；
*   - 解压严格按字段长度校验，任何越界都返回错误而不是截断；
*   - HC1（RFC 4944 §10）已被 RFC 8065 弃用，本实现明确拒绝（ERR_VAL），
*     主流实现（Zephyr/lwIP/Contiki-NG）同样只保留 IPHC。
*/
#include "arktcp.h"
#include "arktcp_6lowpan.h"

#if ARKTCP_CFG_6LOWPAN

#include <string.h>

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */
static uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

/* Traffic Class 在 IPHC 中信道右移 2 位（ECN 提到最高 2 位）。 */
static uint8_t tc_ror2(uint8_t b)
{
    return (uint8_t)((uint8_t)((b & 0x3Fu) << 2) | (uint8_t)((b & 0xC0u) >> 6));
}

static uint8_t tc_rol2(uint8_t tc)
{
    return (uint8_t)((uint8_t)(tc >> 2) | (uint8_t)(tc << 6));
}

/** 由 802.15.4 链路地址推导 IID（RFC 6282 §3.2.2）。 */
static void iid_from_link(const arktcp_lowpan_lladdr_t *ll, uint8_t iid[8])
{
    memset(iid, 0, 8);
    if (ll == NULL || ll->len == 0u) {
        return;
    }
    if (ll->len == 8u) {
        memcpy(iid, ll->addr, 8);
        iid[0] = (uint8_t)(iid[0] ^ 0x02u);   /* 反转 U/L 位 */
    } else if (ll->len == 2u) {
        iid[3] = 0xFFu;
        iid[4] = 0xFEu;
        iid[5] = 0x00u;
        iid[6] = ll->addr[1];                 /* 线上小端 -> 网络序 */
        iid[7] = ll->addr[0];
    }
}

static int is_linklocal(const uint8_t a[16])
{
    return a[0] == 0xFEu && a[1] == 0x80u && a[2] == 0u && a[3] == 0u &&
           a[4] == 0u && a[5] == 0u && a[6] == 0u && a[7] == 0u;
}

static int all_zero(const uint8_t *p, uint16_t n)
{
    uint16_t i;
    for (i = 0; i < n; i++) {
        if (p[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* 读取游标                                                            */
/* ------------------------------------------------------------------ */
typedef struct {
    const uint8_t *p;
    uint16_t len;
    uint16_t i;
} lowpan_rd_t;

static int rd8(lowpan_rd_t *r)
{
    if (r->i >= r->len) {
        return -1;
    }
    return (int)r->p[r->i++];
}

static int rd_n(lowpan_rd_t *r, uint8_t *out, uint16_t n)
{
    if ((uint16_t)(r->len - r->i) < n) {
        return -1;
    }
    memcpy(out, &r->p[r->i], n);
    r->i = (uint16_t)(r->i + n);
    return 0;
}

static int rd_be16r(lowpan_rd_t *r)
{
    if ((uint16_t)(r->len - r->i) < 2u) {
        return -1;
    }
    {
        int v = (int)rd_be16(&r->p[r->i]);
        r->i = (uint16_t)(r->i + 2u);
        return v;
    }
}

/* ------------------------------------------------------------------ */
/* 上下文                                                              */
/* ------------------------------------------------------------------ */
void arktcp_lowpan_init(arktcp_lowpan_t *lp)
{
    if (lp == NULL) {
        return;
    }
    memset(lp, 0, sizeof(*lp));
}

arktcp_err_t arktcp_lowpan_set_context(arktcp_lowpan_t *lp, uint8_t cid,
                                       const uint8_t prefix[16],
                                       uint8_t prefix_len)
{
    arktcp_lowpan_ctx_t *c;

    if (lp == NULL || prefix == NULL || cid >= ARKTCP_6LOWPAN_CTX_NUM) {
        return ARKTCP_ERR_VAL;
    }
    if (prefix_len > 128u) {
        prefix_len = 128u;
    }
    c = &lp->ctx[cid];
    memcpy(c->prefix, prefix, 16);
    if (prefix_len < 128u) {
        uint8_t full = (uint8_t)(prefix_len / 8u);
        uint8_t bits = (uint8_t)(prefix_len % 8u);
        if (bits != 0u) {
            uint8_t mask = (uint8_t)(0xFFu << (8u - bits));
            c->prefix[full] = (uint8_t)(c->prefix[full] & mask);
            memset(&c->prefix[full + 1u], 0, (size_t)(15u - full));
        } else {
            memset(&c->prefix[full], 0, (size_t)(16u - full));
        }
    }
    c->prefix_len = prefix_len;
    c->used = 1u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lowpan_clear_context(arktcp_lowpan_t *lp, uint8_t cid)
{
    if (lp == NULL || cid >= ARKTCP_6LOWPAN_CTX_NUM) {
        return ARKTCP_ERR_VAL;
    }
    memset(&lp->ctx[cid], 0, sizeof(lp->ctx[cid]));
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lowpan_get_context(const arktcp_lowpan_t *lp, uint8_t cid,
                                       uint8_t prefix[16], uint8_t *prefix_len)
{
    if (lp == NULL || cid >= ARKTCP_6LOWPAN_CTX_NUM || !lp->ctx[cid].used) {
        return ARKTCP_ERR_NOTFOUND;
    }
    if (prefix != NULL) {
        memcpy(prefix, lp->ctx[cid].prefix, 16);
    }
    if (prefix_len != NULL) {
        *prefix_len = lp->ctx[cid].prefix_len;
    }
    return ARKTCP_ERR_OK;
}

/* ------------------------------------------------------------------ */
/* 地址还原                                                            */
/* ------------------------------------------------------------------ */
static void apply_ctx_prefix(uint8_t out[16], const arktcp_lowpan_ctx_t *c)
{
    uint8_t full = (uint8_t)(c->prefix_len / 8u);
    uint8_t bits = (uint8_t)(c->prefix_len % 8u);

    if (full > 0u) {
        memcpy(out, c->prefix, full);
    }
    if (bits != 0u && full < 16u) {
        uint8_t mask = (uint8_t)(0xFFu << (8u - bits));
        out[full] = (uint8_t)((c->prefix[full] & mask) | (out[full] & ~mask));
    }
}

/**
* 还原单播地址。
* @param sac  SAC/DAC 位；@param mode SAM/DAM；
* @param ctx  上下文（sac=1 时使用，可为 NULL）
*/
static int addr_from(lowpan_rd_t *r, uint8_t sac, uint8_t mode,
                     const arktcp_lowpan_ctx_t *ctx,
                     const arktcp_lowpan_lladdr_t *link, uint8_t out[16])
{
    uint8_t iid[8];

    memset(iid, 0, sizeof(iid));
    if (sac == 0u) {
        switch (mode) {
        case 0u:
            return rd_n(r, out, 16);
        case 1u:
            memset(out, 0, 16);
            out[0] = 0xFEu;
            out[1] = 0x80u;
            return rd_n(r, &out[8], 8);
        case 2u:
            memset(out, 0, 16);
            out[0] = 0xFEu;
            out[1] = 0x80u;
            out[11] = 0xFFu;
            out[12] = 0xFEu;
            return rd_n(r, &out[14], 2);
        default: /* 3：由链路地址推导 */
            memset(out, 0, 16);
            out[0] = 0xFEu;
            out[1] = 0x80u;
            iid_from_link(link, iid);
            memcpy(&out[8], iid, 8);
            return 0;
        }
    }

    /* 状态化（上下文）压缩 */
    if (ctx == NULL || !ctx->used) {
        return -1;
    }
    memcpy(out, ctx->prefix, 16);
    switch (mode) {
    case 0u:                    /* SAC=1, SAM=00 保留 */
        return -1;
    case 1u:
        if (rd_n(r, iid, 8) < 0) {
            return -1;
        }
        break;
    case 2u:
        iid[3] = 0xFFu;
        iid[4] = 0xFEu;
        if (rd_n(r, &iid[6], 2) < 0) {
            return -1;
        }
        break;
    default:                    /* 3：由链路地址推导 */
        iid_from_link(link, iid);
        break;
    }
    memcpy(&out[8], iid, 8);
    apply_ctx_prefix(out, ctx);
    return 0;
}

/** 还原多播目的地址（DAC=0 的无状态压缩）。 */
static int mcast_from(lowpan_rd_t *r, uint8_t dam, uint8_t dac, uint8_t out[16])
{
    int b;

    if (dac != 0u) {
        return -1;              /* 状态化多播压缩（RFC 6282 §3.2.4）不支持 */
    }
    memset(out, 0, 16);
    out[0] = 0xFFu;
    switch (dam) {
    case 0u:
        return rd_n(r, out, 16);
    case 1u:
        b = rd8(r);
        if (b < 0) {
            return -1;
        }
        out[1] = (uint8_t)b;
        return rd_n(r, &out[11], 5);
    case 2u:
        b = rd8(r);
        if (b < 0) {
            return -1;
        }
        out[1] = (uint8_t)b;
        return rd_n(r, &out[13], 3);
    default:
        out[1] = 0x02u;
        b = rd8(r);
        if (b < 0) {
            return -1;
        }
        out[15] = (uint8_t)b;
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* UDP 校验和                                                          */
/* ------------------------------------------------------------------ */
static uint32_t csum_add(uint32_t sum, const uint8_t *p, uint16_t n)
{
    while (n > 1u) {
        sum += (uint32_t)(((uint16_t)p[0] << 8) | p[1]);
        p += 2;
        n = (uint16_t)(n - 2u);
    }
    if (n == 1u) {
        sum += (uint32_t)((uint16_t)p[0] << 8);
    }
    return sum;
}

static uint16_t csum_fold(uint32_t sum)
{
    while ((sum >> 16) != 0u) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16_t)(~sum & 0xFFFFu);
}

static uint16_t udp_checksum(const uint8_t src[16], const uint8_t dst[16],
                             const uint8_t *udp, uint16_t ulen)
{
    uint32_t sum = 0u;

    sum = csum_add(sum, src, 16);
    sum = csum_add(sum, dst, 16);
    sum += (uint32_t)ulen;
    sum += 17u;                 /* Next Header = UDP */
    sum = csum_add(sum, udp, ulen);
    {
        uint16_t v = csum_fold(sum);
        return v == 0u ? 0xFFFFu : v;
    }
}

/* ------------------------------------------------------------------ */
/* IPHC 解压                                                           */
/* ------------------------------------------------------------------ */
static int iphc_decompress(arktcp_lowpan_t *lp, const uint8_t *in, uint16_t len,
                           uint8_t *out, uint16_t cap,
                           const arktcp_lowpan_link_t *link)
{
    lowpan_rd_t r;
    uint8_t b0, b1;
    uint8_t tf, nh, hlim;
    uint8_t cid, sac, sam, m, dac, dam;
    uint8_t sci = 0u, dci = 0u;
    uint8_t src[16], dst[16];
    uint8_t hdr[ARKTCP_6LOWPAN_IPV6_HDR_LEN];
    uint16_t o;
    int nh_pos = 6;
    int nexthdr = -1;
    int d;

    if (lp == NULL || in == NULL || out == NULL || len < 2u || cap < 40u) {
        return ARKTCP_ERR_VAL;
    }

    b0 = in[0];
    b1 = in[1];
    tf = (uint8_t)((b0 >> 3) & 0x03u);
    nh = (uint8_t)((b0 >> 2) & 0x01u);
    hlim = (uint8_t)(b0 & 0x03u);
    cid = (uint8_t)((b1 >> 7) & 0x01u);
    sac = (uint8_t)((b1 >> 6) & 0x01u);
    sam = (uint8_t)((b1 >> 4) & 0x03u);
    m = (uint8_t)((b1 >> 3) & 0x01u);
    dac = (uint8_t)((b1 >> 2) & 0x01u);
    dam = (uint8_t)(b1 & 0x03u);

    r.p = in;
    r.len = len;
    r.i = 2u;

    if (cid != 0u) {
        d = rd8(&r);
        if (d < 0) {
            return ARKTCP_ERR_VAL;
        }
        sci = (uint8_t)(((uint8_t)d >> 4) & 0x0Fu);
        dci = (uint8_t)((uint8_t)d & 0x0Fu);
    }

    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 0x60u;

    /* Traffic Class / Flow Label */
    if (tf == 0u) {
        uint8_t b[4];
        if (rd_n(&r, b, 4) < 0) {
            return ARKTCP_ERR_VAL;
        }
        hdr[0] = (uint8_t)(0x60u | (tc_ror2(b[0]) >> 4));
        hdr[1] = (uint8_t)((uint8_t)(tc_ror2(b[0]) << 4) |
                           (uint8_t)((b[1] & 0x0Fu)));
        hdr[2] = b[2];
        hdr[3] = b[3];
    } else if (tf == 1u || tf == 2u) {
        d = rd8(&r);
        if (d < 0) {
            return ARKTCP_ERR_VAL;
        }
        if (tf == 2u) {
            uint8_t tc = tc_ror2((uint8_t)d);
            hdr[0] = (uint8_t)(0x60u | (tc >> 4));
            hdr[1] = (uint8_t)(tc << 4);
        } else {
            /* TF=01：仅 ECN 内联（最高 2 位），DSCP 省略 */
            uint8_t tc = (uint8_t)(((uint8_t)d >> 6) & 0x03u);
            hdr[0] = (uint8_t)(0x60u | (tc >> 4));
            hdr[1] = (uint8_t)((uint8_t)(tc << 4) | (uint8_t)(d & 0x0Fu));
            if (rd_n(&r, &hdr[2], 2) < 0) {
                return ARKTCP_ERR_VAL;
            }
        }
    }

    /* Next Header（IPv6 头中先于 Hop Limit） */
    if (nh == 0u) {
        d = rd8(&r);
        if (d < 0) {
            return ARKTCP_ERR_VAL;
        }
        nexthdr = d;
    }

    /* Hop Limit */
    switch (hlim) {
    case 0u:
        d = rd8(&r);
        if (d < 0) {
            return ARKTCP_ERR_VAL;
        }
        hdr[7] = (uint8_t)d;
        break;
    case 1u:
        hdr[7] = 1u;
        break;
    case 2u:
        hdr[7] = 64u;
        break;
    default:
        hdr[7] = 255u;
        break;
    }

    /* 源地址 */
    if (addr_from(&r, sac, sam,
                  sac ? &lp->ctx[sci < ARKTCP_6LOWPAN_CTX_NUM ? sci : 0u] : NULL,
                  link ? &link->src : NULL, src) < 0) {
        return ARKTCP_ERR_VAL;
    }
    /* 目的地址 */
    if (m != 0u) {
        if (mcast_from(&r, dam, dac, dst) < 0) {
            return ARKTCP_ERR_VAL;
        }
    } else {
        if (addr_from(&r, dac, dam,
                      dac ? &lp->ctx[dci < ARKTCP_6LOWPAN_CTX_NUM ? dci : 0u] : NULL,
                      link ? &link->dst : NULL, dst) < 0) {
            return ARKTCP_ERR_VAL;
        }
    }
    memcpy(&hdr[8], src, 16);
    memcpy(&hdr[24], dst, 16);

    o = 40u;

    /* NHC 链 */
    while (nh != 0u && nexthdr < 0) {
        d = rd8(&r);
        if (d < 0) {
            return ARKTCP_ERR_VAL;
        }
        if (((uint8_t)d & 0xF8u) == ARKTCP_6LOWPAN_NHC_UDP) {
            uint8_t C = (uint8_t)(((uint8_t)d >> 3) & 0x01u);
            uint8_t P = (uint8_t)(((uint8_t)d >> 1) & 0x03u);
            uint16_t sp = 0u, dp = 0u, ulen, csum = 0u;
            uint16_t udp_off = o;

            switch (P) {
            case 0u:
                d = rd_be16r(&r);
                if (d < 0) {
                    return ARKTCP_ERR_VAL;
                }
                sp = (uint16_t)d;
                d = rd_be16r(&r);
                if (d < 0) {
                    return ARKTCP_ERR_VAL;
                }
                dp = (uint16_t)d;
                break;
            case 1u:            /* 源 16 位、目的 8 位 */
                d = rd_be16r(&r);
                if (d < 0) {
                    return ARKTCP_ERR_VAL;
                }
                sp = (uint16_t)d;
                d = rd8(&r);
                if (d < 0) {
                    return ARKTCP_ERR_VAL;
                }
                dp = (uint16_t)(ARKTCP_6LOWPAN_PORT_8BIT | (uint16_t)d);
                break;
            case 2u:            /* 源 8 位、目的 16 位 */
                d = rd8(&r);
                if (d < 0) {
                    return ARKTCP_ERR_VAL;
                }
                sp = (uint16_t)(ARKTCP_6LOWPAN_PORT_8BIT | (uint16_t)d);
                d = rd_be16r(&r);
                if (d < 0) {
                    return ARKTCP_ERR_VAL;
                }
                dp = (uint16_t)d;
                break;
            default:            /* 各 4 位 */
                d = rd8(&r);
                if (d < 0) {
                    return ARKTCP_ERR_VAL;
                }
                sp = (uint16_t)(ARKTCP_6LOWPAN_PORT_4BIT |
                                (((uint8_t)d >> 4) & 0x0Fu));
                dp = (uint16_t)(ARKTCP_6LOWPAN_PORT_4BIT |
                                ((uint8_t)d & 0x0Fu));
                break;
            }
            if (C == 0u) {
                d = rd_be16r(&r);
                if (d < 0) {
                    return ARKTCP_ERR_VAL;
                }
                csum = (uint16_t)d;
            }
            ulen = (uint16_t)((uint16_t)(r.len - r.i) + 8u);
            if ((uint32_t)o + ulen > cap) {
                return ARKTCP_ERR_MEM;
            }
            wr_be16(&out[udp_off], sp);
            wr_be16(&out[udp_off + 2u], dp);
            wr_be16(&out[udp_off + 4u], ulen);
            wr_be16(&out[udp_off + 6u], csum);
            o = (uint16_t)(o + 8u);
            {
                uint16_t rest = (uint16_t)(r.len - r.i);
                if (rest > 0u && rd_n(&r, &out[o], rest) < 0) {
                    return ARKTCP_ERR_VAL;
                }
                o = (uint16_t)(o + rest);
            }
            if (C != 0u) {
                uint16_t cs = udp_checksum(src, dst, &out[udp_off], ulen);
                wr_be16(&out[udp_off + 6u], cs);
            }
            out[nh_pos] = 17u;
            nexthdr = 17;
        } else if (((uint8_t)d & 0xE0u) == 0xE0u) {
            uint8_t eid = (uint8_t)(((uint8_t)d >> 1) & 0x07u);
            uint8_t nhb = (uint8_t)((uint8_t)d & 0x01u);

            if (eid == 7u) {
                return ARKTCP_ERR_VAL;  /* 嵌套 IPHC 不支持 */
            }
            if (eid == 5u || eid == 6u) {
                return ARKTCP_ERR_VAL;  /* 保留 */
            }
            if (eid == 2u) {            /* Fragment */
                int nx = 0;
                if (nhb == 0u) {
                    nx = rd8(&r);
                    if (nx < 0) {
                        return ARKTCP_ERR_VAL;
                    }
                }
                if ((uint32_t)o + 8u > cap) {
                    return ARKTCP_ERR_MEM;
                }
                out[o] = (uint8_t)nx;
                if (rd_n(&r, &out[o + 1u], 7) < 0) {
                    return ARKTCP_ERR_VAL;
                }
                out[nh_pos] = 44u;
                nh_pos = (int)o;
                o = (uint16_t)(o + 8u);
                if (nhb == 0u) {
                    nexthdr = nx;
                }
            } else {                    /* HBH/Routing/DestOpts/Mobility */
                int nx = 0;
                int elen;
                uint16_t total, padded;
                if (nhb == 0u) {
                    nx = rd8(&r);
                    if (nx < 0) {
                        return ARKTCP_ERR_VAL;
                    }
                }
                elen = rd8(&r);
                if (elen < 0) {
                    return ARKTCP_ERR_VAL;
                }
                total = (uint16_t)(2u + (uint16_t)elen);
                padded = (uint16_t)((total + 7u) & ~7u);
                if ((uint32_t)o + padded > cap) {
                    return ARKTCP_ERR_MEM;
                }
                out[o] = (uint8_t)nx;
                out[o + 1u] = (uint8_t)(padded / 8u - 1u);
                if (rd_n(&r, &out[o + 2u], (uint16_t)elen) < 0) {
                    return ARKTCP_ERR_VAL;
                }
                if (padded > total) {
                    memset(&out[o + total], 0, (size_t)(padded - total));
                }
                out[nh_pos] = (uint8_t)(eid == 0u ? 0u :
                                        (eid == 1u ? 43u :
                                         (eid == 3u ? 60u : 135u)));
                nh_pos = (int)o;
                o = (uint16_t)(o + padded);
                if (nhb == 0u) {
                    nexthdr = nx;
                }
            }
        } else {
            return ARKTCP_ERR_VAL;
        }
    }

    if (nh == 0u) {
        uint16_t plen = (uint16_t)(r.len - r.i);
        if ((uint32_t)o + plen > cap) {
            return ARKTCP_ERR_MEM;
        }
        if (plen > 0u && rd_n(&r, &out[o], plen) < 0) {
            return ARKTCP_ERR_VAL;
        }
        o = (uint16_t)(o + plen);
    }

    hdr[6] = (uint8_t)nexthdr;
    wr_be16(&hdr[4], (uint16_t)(o - 40u));
    /* 先把 40 字节头写进输出（此时 out 可能已经写了扩展头和载荷） */
    if (cap < o) {
        return ARKTCP_ERR_MEM;
    }
    /* hdr 独立缓冲，避免与已写入的载荷冲突：先写头再复制？out 头部未用过，
     * 直接 memcpy 安全。 */
    memcpy(out, hdr, 40);
    return (int)o;
}

/* ------------------------------------------------------------------ */
/* 解压入口                                                            */
/* ------------------------------------------------------------------ */
int arktcp_lowpan_decompress(arktcp_lowpan_t *lp, const uint8_t *in,
                             uint16_t len, uint8_t *out, uint16_t cap,
                             const arktcp_lowpan_link_t *link)
{
    lowpan_rd_t r;
    int d;

    if (lp == NULL || in == NULL || out == NULL || len == 0u) {
        return ARKTCP_ERR_VAL;
    }
    r.p = in;
    r.len = len;
    r.i = 0u;

    d = rd8(&r);
    if (d < 0) {
        return ARKTCP_ERR_VAL;
    }
    if ((uint8_t)d == ARKTCP_6LOWPAN_DISPATCH_ESC) {
        d = rd8(&r);
        if (d < 0) {
            return ARKTCP_ERR_VAL;
        }
    }

    if (((uint8_t)d & ARKTCP_6LOWPAN_IPHC_MASK) == ARKTCP_6LOWPAN_IPHC_BASE) {
        return iphc_decompress(lp, &in[r.i - 1u], (uint16_t)(len - (r.i - 1u)),
                               out, cap, link);
    }
    if ((uint8_t)d == ARKTCP_6LOWPAN_DISPATCH_IPV6) {
        if (r.len < r.i + 40u || (uint16_t)(r.len - r.i) > cap) {
            return ARKTCP_ERR_MEM;
        }
        if (in[r.i] >> 4 != 6u) {
            return ARKTCP_ERR_VAL;
        }
        memcpy(out, &in[r.i], (size_t)(r.len - r.i));
        return (int)(r.len - r.i);
    }
    if ((uint8_t)d == ARKTCP_6LOWPAN_DISPATCH_HC1) {
        return ARKTCP_ERR_VAL;  /* RFC 8065 已弃用 HC1 */
    }
    return ARKTCP_ERR_VAL;
}

/* ------------------------------------------------------------------ */
/* 重组                                                                */
/* ------------------------------------------------------------------ */
static arktcp_lowpan_reasm_t *reasm_get(arktcp_lowpan_t *lp,
                                        const uint8_t *src, uint8_t src_len,
                                        uint16_t tag)
{
    int i;
    int free_idx = -1;
    int oldest = 0;

    for (i = 0; i < (int)ARKTCP_6LOWPAN_REASM_NUM; i++) {
        arktcp_lowpan_reasm_t *s = &lp->reasm[i];
        if (s->used && s->tag == tag && s->src_len == src_len &&
            memcmp(s->src, src, src_len) == 0) {
            return s;
        }
        if (!s->used && free_idx < 0) {
            free_idx = i;
        }
        if (s->ts_ms < lp->reasm[oldest].ts_ms) {
            oldest = i;
        }
    }
    if (free_idx < 0) {
        free_idx = oldest;
        lp->rx_dropped++;
    }
    memset(&lp->reasm[free_idx], 0, sizeof(lp->reasm[free_idx]));
    lp->reasm[free_idx].used = 1u;
    lp->reasm[free_idx].src_len = src_len;
    if (src_len > 0u) {
        memcpy(lp->reasm[free_idx].src, src, src_len);
    }
    lp->reasm[free_idx].tag = tag;
    lp->reasm[free_idx].ts_ms = arktcp_port_now_ms();
    return &lp->reasm[free_idx];
}

void arktcp_lowpan_tmr(arktcp_lowpan_t *lp)
{
    uint32_t now;
    int i;

    if (lp == NULL) {
        return;
    }
    now = arktcp_port_now_ms();
    for (i = 0; i < (int)ARKTCP_6LOWPAN_REASM_NUM; i++) {
        arktcp_lowpan_reasm_t *s = &lp->reasm[i];
        if (s->used &&
            (uint32_t)(now - s->ts_ms) > ARKTCP_CFG_6LOWPAN_REASM_TIMEOUT_MS) {
            s->used = 0u;
            lp->rx_reasm_timeout++;
        }
    }
}

uint16_t arktcp_lowpan_next_tag(arktcp_lowpan_t *lp)
{
    if (lp == NULL) {
        return 1u;
    }
    lp->next_tag = (uint16_t)(lp->next_tag + 1u);
    if (lp->next_tag == 0u) {
        lp->next_tag = 1u;
    }
    return lp->next_tag;
}

/* ------------------------------------------------------------------ */
/* 输入                                                                */
/* ------------------------------------------------------------------ */
static uint8_t lowpan_src_key(const arktcp_lowpan_link_t *link, uint8_t *out,
                              uint8_t *out_len)
{
    if (link != NULL && link->src.len == 8u) {
        memcpy(out, link->src.addr, 8);
        *out_len = 8u;
        return 1u;
    }
    if (link != NULL && link->src.len == 2u) {
        memcpy(out, link->src.addr, 2);
        *out_len = 2u;
        return 1u;
    }
    *out_len = 0u;
    return 0u;
}

arktcp_err_t arktcp_lowpan_input(arktcp_lowpan_t *lp, const uint8_t *in,
                                 uint16_t len, const arktcp_lowpan_link_t *link,
                                 arktcp_lowpan_emit_fn emit, void *arg)
{
    lowpan_rd_t r;
    uint8_t src_key[8];
    uint8_t src_len = 0u;
    int d;

    if (lp == NULL || in == NULL || emit == NULL || len == 0u) {
        return ARKTCP_ERR_VAL;
    }
    lp->rx_frames++;
    r.p = in;
    r.len = len;
    r.i = 0u;

    (void)lowpan_src_key(link, src_key, &src_len);

    d = rd8(&r);
    if (d < 0) {
        lp->rx_dropped++;
        return ARKTCP_ERR_VAL;
    }

    /* MESH：10xxxxxx */
    if (((uint8_t)d & 0xC0u) == 0x80u) {
        uint8_t v = (uint8_t)(((uint8_t)d >> 5) & 0x01u);
        uint8_t f = (uint8_t)(((uint8_t)d >> 4) & 0x01u);
        uint8_t hops = (uint8_t)((uint8_t)d & 0x0Fu);
        uint8_t origin[8];
        uint16_t oal = v ? 2u : 8u;
        uint16_t fal = f ? 2u : 8u;

        if (hops == 0x0Fu) {
            d = rd8(&r);        /* Deep Hops Left */
            if (d < 0) {
                lp->rx_dropped++;
                return ARKTCP_ERR_VAL;
            }
        }
        if (rd_n(&r, origin, oal) < 0) {
            lp->rx_dropped++;
            return ARKTCP_ERR_VAL;
        }
        if (r.len - r.i < fal) {
            lp->rx_dropped++;
            return ARKTCP_ERR_VAL;
        }
        r.i = (uint16_t)(r.i + fal);    /* 本节点即终点，忽略 Final 地址 */
        /* 没有链路地址时用 mesh originator 作为分片标识 */
        if (src_len == 0u && oal == 8u) {
            memcpy(src_key, origin, 8);
            src_len = 8u;
        }
        d = rd8(&r);
        if (d < 0) {
            lp->rx_dropped++;
            return ARKTCP_ERR_VAL;
        }
    }

    /* BC0：0x50 + 1 字节序号，随后是真正的内层分发字节 */
    if ((uint8_t)d == ARKTCP_6LOWPAN_DISPATCH_BC0) {
        if (rd8(&r) < 0) {
            lp->rx_dropped++;
            return ARKTCP_ERR_VAL;
        }
        d = rd8(&r);
        if (d < 0) {
            lp->rx_dropped++;
            return ARKTCP_ERR_VAL;
        }
    }

    /* 分片 */
    if (((uint8_t)d & 0xF8u) == ARKTCP_6LOWPAN_DISPATCH_FRAG1 ||
        ((uint8_t)d & 0xF8u) == ARKTCP_6LOWPAN_DISPATCH_FRAGN) {
        int first = (((uint8_t)d & 0xF8u) == ARKTCP_6LOWPAN_DISPATCH_FRAG1);
        uint16_t size = (uint16_t)(((uint16_t)((uint8_t)d & 0x07u) << 8) |
                                   (uint16_t)rd8(&r));
        int tag_v = rd_be16r(&r);
        uint16_t off = 0u;
        uint16_t n;
        arktcp_lowpan_reasm_t *slot;

        if (tag_v < 0) {
            lp->rx_dropped++;
            return ARKTCP_ERR_VAL;
        }
        if (!first) {
            d = rd8(&r);
            if (d < 0) {
                lp->rx_dropped++;
                return ARKTCP_ERR_VAL;
            }
            off = (uint16_t)((uint16_t)d * ARKTCP_6LOWPAN_FRAG_UNIT);
        }
        if (size == 0u || size > ARKTCP_CFG_6LOWPAN_MAX_LEN) {
            lp->rx_dropped++;
            return ARKTCP_ERR_VAL;
        }
        n = (uint16_t)(r.len - r.i);
        if ((uint32_t)off + n > size) {
            lp->rx_dropped++;
            return ARKTCP_ERR_VAL;
        }
        slot = reasm_get(lp, src_key, src_len, (uint16_t)tag_v);
        if (slot->size != 0u && slot->size != size) {
            slot->used = 0u;
            lp->rx_dropped++;
            return ARKTCP_ERR_VAL;
        }
        slot->size = size;
        if (off == 0u || off <= slot->received) {
            memcpy(&slot->buf[off], &in[r.i], n);
            if (off == slot->received) {
                slot->received = (uint16_t)(slot->received + n);
            } else if ((uint16_t)(off + n) > slot->received) {
                slot->received = (uint16_t)(off + n);
            }
        }
        slot->ts_ms = arktcp_port_now_ms();
        if (slot->received >= slot->size) {
            int plen = arktcp_lowpan_decompress(lp, slot->buf, slot->size,
                                                lp->txbuf,
                                                (uint16_t)sizeof(lp->txbuf),
                                                link);
            slot->used = 0u;
            if (plen < 0) {
                lp->rx_dropped++;
                return (arktcp_err_t)plen;
            }
            lp->rx_completed++;
            return emit(arg, lp->txbuf, (uint16_t)plen);
        }
        return ARKTCP_ERR_OK;
    }

    /* 单帧：从分发字节开始解压 */
    {
        int plen = arktcp_lowpan_decompress(lp, &in[r.i - 1u],
                                            (uint16_t)(len - (r.i - 1u)),
                                            lp->txbuf,
                                            (uint16_t)sizeof(lp->txbuf), link);
        if (plen < 0) {
            lp->rx_dropped++;
            return (arktcp_err_t)plen;
        }
        lp->rx_completed++;
        return emit(arg, lp->txbuf, (uint16_t)plen);
    }
}

/* ------------------------------------------------------------------ */
/* 压缩                                                                */
/* ------------------------------------------------------------------ */
static int addr_mode(const uint8_t a[16], const arktcp_lowpan_lladdr_t *ll)
{
    if (is_linklocal(a)) {
        uint8_t iid[8];
        if (ll != NULL && ll->len != 0u) {
            iid_from_link(ll, iid);
            if (memcmp(&a[8], iid, 8) == 0) {
                return 3;
            }
        }
        if (a[11] == 0xFFu && a[12] == 0xFEu && a[13] == 0x00u) {
            return 2;
        }
        return 1;
    }
    return 0;
}

static int mcast_mode(const uint8_t d[16])
{
    if (d[0] != 0xFFu) {
        return 0;
    }
    if (d[1] == 0x02u && all_zero(&d[2], 13)) {
        return 3;
    }
    if (all_zero(&d[2], 11)) {
        return 2;
    }
    if (all_zero(&d[2], 9)) {
        return 1;
    }
    return 0;
}

static uint16_t addr_write(uint8_t *out, uint16_t o, const uint8_t a[16],
                           int mode)
{
    switch (mode) {
    case 3:
        break;
    case 2:
        out[o] = a[14];
        out[o + 1u] = a[15];
        o = (uint16_t)(o + 2u);
        break;
    case 1:
        memcpy(&out[o], &a[8], 8);
        o = (uint16_t)(o + 8u);
        break;
    default:
        memcpy(&out[o], a, 16);
        o = (uint16_t)(o + 16u);
        break;
    }
    return o;
}

static int iphc_compress(const uint8_t *ip, uint16_t len,
                         const arktcp_lowpan_link_t *link,
                         uint8_t *out, uint16_t cap)
{
    uint8_t tc;
    uint32_t fl;
    uint8_t nh, hlim;
    const uint8_t *src = &ip[8];
    const uint8_t *dst = &ip[24];
    uint16_t plen;
    uint8_t b0, b1;
    uint8_t hlim_mode;
    int tf;
    int sam, m, dam;
    int nhc;
    uint16_t o;

    if (len < 40u || (ip[0] >> 4) != 6u) {
        return ARKTCP_ERR_VAL;
    }
    tc = (uint8_t)((uint8_t)((ip[0] & 0x0Fu) << 4) | (uint8_t)(ip[1] >> 4));
    fl = ((uint32_t)(ip[1] & 0x0Fu) << 16) | ((uint32_t)ip[2] << 8) | ip[3];
    nh = ip[6];
    hlim = ip[7];
    plen = (uint16_t)(len - 40u);

    nhc = (nh == 17u && plen >= 8u) ? 1 : 0;
    tf = (tc == 0u && fl == 0u) ? 3 : (fl == 0u ? 2 : 0);
    hlim_mode = (hlim == 1u) ? 1u : ((hlim == 64u) ? 2u : ((hlim == 255u) ? 3u : 0u));

    /* TF=11 + NH=1 + HLIM=11 组合出的首字节恰为 0x7F，与 RFC 4944 的
     * ESC 分发值冲突（RFC 6282 §3.1 规定 0x7F 保留给 ESC，不得用作 IPHC）。
     * 此时退回 TF=10（内联 1 字节 TC，取值 0），首字节变为 0x77，语义不变。 */
    if (tf == 3 && nhc != 0 && hlim_mode == 3u) {
        tf = 2;
    }

    sam = addr_mode(src, link ? &link->src : NULL);
    m = 0;
    dam = 0;
    if (dst[0] == 0xFFu) {
        m = 1;
        dam = mcast_mode(dst);
    } else {
        dam = addr_mode(dst, link ? &link->dst : NULL);
    }

    b0 = (uint8_t)(0x60u | (uint8_t)(tf << 3) | (uint8_t)(nhc ? 0x04u : 0u) |
                   hlim_mode);
    b1 = (uint8_t)((uint8_t)(sam << 4) | (uint8_t)(m << 3) | (uint8_t)dam);

    if (cap < 4u) {
        return ARKTCP_ERR_MEM;
    }
    out[0] = b0;
    out[1] = b1;
    o = 2u;

    if (tf == 0u) {
        if ((uint16_t)(o + 4u) > cap) {
            return ARKTCP_ERR_MEM;
        }
        out[o++] = tc_rol2(tc);
        out[o++] = (uint8_t)((fl >> 16) & 0x0Fu);
        out[o++] = (uint8_t)(fl >> 8);
        out[o++] = (uint8_t)fl;
    } else if (tf == 2u) {
        if (o + 1u > cap) {
            return ARKTCP_ERR_MEM;
        }
        out[o++] = tc_rol2(tc);
    }
    if (!nhc) {
        if (o + 1u > cap) {
            return ARKTCP_ERR_MEM;
        }
        out[o++] = nh;
    }
    if (hlim_mode == 0u) {
        if (o + 1u > cap) {
            return ARKTCP_ERR_MEM;
        }
        out[o++] = hlim;
    }

    /* 源地址 */
    if (sam == 3) {
        /* 全省略 */
    } else if (sam == 2) {
        if (o + 2u > cap) {
            return ARKTCP_ERR_MEM;
        }
        out[o++] = src[14];
        out[o++] = src[15];
    } else if (sam == 1) {
        if (o + 8u > cap) {
            return ARKTCP_ERR_MEM;
        }
        memcpy(&out[o], &src[8], 8);
        o = (uint16_t)(o + 8u);
    } else {
        if (o + 16u > cap) {
            return ARKTCP_ERR_MEM;
        }
        memcpy(&out[o], src, 16);
        o = (uint16_t)(o + 16u);
    }

    /* 目的地址 */
    if (m != 0) {
        if (dam == 3) {
            if (o + 1u > cap) {
                return ARKTCP_ERR_MEM;
            }
            out[o++] = dst[15];
        } else if (dam == 2) {
            if (o + 4u > cap) {
                return ARKTCP_ERR_MEM;
            }
            out[o++] = dst[1];
            memcpy(&out[o], &dst[13], 3);
            o = (uint16_t)(o + 3u);
        } else if (dam == 1) {
            if (o + 6u > cap) {
                return ARKTCP_ERR_MEM;
            }
            out[o++] = dst[1];
            memcpy(&out[o], &dst[11], 5);
            o = (uint16_t)(o + 5u);
        } else {
            if (o + 16u > cap) {
                return ARKTCP_ERR_MEM;
            }
            memcpy(&out[o], dst, 16);
            o = (uint16_t)(o + 16u);
        }
    } else {
        o = addr_write(out, o, dst, dam);
    }

    /* 上层：UDP NHC 或原样 */
    if (nhc != 0) {
        uint16_t sp = rd_be16(&ip[40]);
        uint16_t dp = rd_be16(&ip[42]);
        uint16_t csum = rd_be16(&ip[46]);
        uint8_t p_mode = 0u;

        if ((sp & 0xFFF0u) == ARKTCP_6LOWPAN_PORT_4BIT &&
            (dp & 0xFFF0u) == ARKTCP_6LOWPAN_PORT_4BIT) {
            p_mode = 3u;
        } else if ((sp & 0xFF00u) == ARKTCP_6LOWPAN_PORT_8BIT) {
            p_mode = 2u;
        } else if ((dp & 0xFF00u) == ARKTCP_6LOWPAN_PORT_8BIT) {
            p_mode = 1u;
        }
        if (o + 1u > cap) {
            return ARKTCP_ERR_MEM;
        }
        out[o++] = (uint8_t)(ARKTCP_6LOWPAN_NHC_UDP | (uint8_t)(p_mode << 1));
        switch (p_mode) {
        case 3u:
            if (o + 1u > cap) {
                return ARKTCP_ERR_MEM;
            }
            out[o++] = (uint8_t)((uint8_t)((sp & 0x0Fu) << 4) |
                                 (uint8_t)(dp & 0x0Fu));
            break;
        case 2u:
            if (o + 3u > cap) {
                return ARKTCP_ERR_MEM;
            }
            out[o++] = (uint8_t)(sp & 0xFFu);
            out[o++] = (uint8_t)(dp >> 8);
            out[o++] = (uint8_t)dp;
            break;
        case 1u:
            if (o + 3u > cap) {
                return ARKTCP_ERR_MEM;
            }
            out[o++] = (uint8_t)(sp >> 8);
            out[o++] = (uint8_t)sp;
            out[o++] = (uint8_t)(dp & 0xFFu);
            break;
        default:
            if (o + 4u > cap) {
                return ARKTCP_ERR_MEM;
            }
            wr_be16(&out[o], sp);
            o = (uint16_t)(o + 2u);
            wr_be16(&out[o], dp);
            o = (uint16_t)(o + 2u);
            break;
        }
        if (o + 2u > cap) {
            return ARKTCP_ERR_MEM;
        }
        wr_be16(&out[o], csum);
        o = (uint16_t)(o + 2u);
        if ((uint32_t)o + (plen - 8u) > cap) {
            return ARKTCP_ERR_MEM;
        }
        memcpy(&out[o], &ip[48], (size_t)(plen - 8u));
        o = (uint16_t)(o + (plen - 8u));
    } else {
        if ((uint32_t)o + plen > cap) {
            return ARKTCP_ERR_MEM;
        }
        memcpy(&out[o], &ip[40], plen);
        o = (uint16_t)(o + plen);
    }
    return (int)o;
}

arktcp_err_t arktcp_lowpan_output(arktcp_lowpan_t *lp, const uint8_t *ipv6,
                                  uint16_t len, const arktcp_lowpan_link_t *link,
                                  uint16_t psdu_max, uint16_t tag,
                                  arktcp_lowpan_emit_fn emit, void *arg)
{
    uint8_t frame[256];
    int clen;
    uint16_t size;
    uint16_t t;
    uint16_t off;
    uint16_t hdr_len;
    int first = 1;
    uint16_t first_chunk;

    if (lp == NULL || ipv6 == NULL || emit == NULL) {
        return ARKTCP_ERR_VAL;
    }
    clen = iphc_compress(ipv6, len, link, lp->txbuf,
                         (uint16_t)sizeof(lp->txbuf));
    if (clen < 0) {
        return (arktcp_err_t)clen;
    }
    if (psdu_max == 0u || psdu_max > sizeof(frame)) {
        psdu_max = 127u;
    }
    size = (uint16_t)clen;
    if (size <= psdu_max) {
        return emit(arg, lp->txbuf, size);
    }
    if (size > 0x7FFu || psdu_max <= ARKTCP_6LOWPAN_FRAGN_HDR_LEN) {
        return ARKTCP_ERR_VAL;
    }
    t = tag;
    if (t == 0u) {
        t = arktcp_lowpan_next_tag(lp);
    }
    first_chunk = (uint16_t)((psdu_max - ARKTCP_6LOWPAN_FRAG1_HDR_LEN) &
                             (uint16_t)~(ARKTCP_6LOWPAN_FRAG_UNIT - 1u));
    if (first_chunk == 0u) {
        return ARKTCP_ERR_VAL;
    }

    off = 0u;
    while (off < size) {
        uint16_t room;
        uint16_t n;
        arktcp_err_t err;

        hdr_len = first ? ARKTCP_6LOWPAN_FRAG1_HDR_LEN
                        : ARKTCP_6LOWPAN_FRAGN_HDR_LEN;
        room = (uint16_t)(psdu_max - hdr_len);
        n = (uint16_t)(size - off);
        if (first) {
            if (n > first_chunk) {
                n = first_chunk;
            }
        } else if (n > room) {
            n = (uint16_t)(room & (uint16_t)~(ARKTCP_6LOWPAN_FRAG_UNIT - 1u));
        }
        if ((uint16_t)(off + n) < size) {
            n = (uint16_t)(n & (uint16_t)~(ARKTCP_6LOWPAN_FRAG_UNIT - 1u));
        }
        if (n == 0u) {
            return ARKTCP_ERR_VAL;
        }
        frame[0] = (uint8_t)((first ? ARKTCP_6LOWPAN_DISPATCH_FRAG1
                                    : ARKTCP_6LOWPAN_DISPATCH_FRAGN) |
                             (uint8_t)((size >> 8) & 0x07u));
        frame[1] = (uint8_t)(size & 0xFFu);
        wr_be16(&frame[2], t);
        if (!first) {
            frame[4] = (uint8_t)(off / ARKTCP_6LOWPAN_FRAG_UNIT);
            hdr_len = ARKTCP_6LOWPAN_FRAGN_HDR_LEN;
        } else {
            hdr_len = ARKTCP_6LOWPAN_FRAG1_HDR_LEN;
        }
        memcpy(&frame[hdr_len], &lp->txbuf[off], n);
        err = emit(arg, frame, (uint16_t)(hdr_len + n));
        if (err != ARKTCP_ERR_OK) {
            return err;
        }
        off = (uint16_t)(off + n);
        first = 0;
    }
    return ARKTCP_ERR_OK;
}

/* ------------------------------------------------------------------ */
/* 交付给协议栈                                                        */
/* ------------------------------------------------------------------ */
#if ARKTCP_CFG_IP6
typedef struct {
    arktcp_netif_t *netif;
} lowpan_deliver_ctx_t;

static arktcp_err_t lowpan_deliver_emit(void *arg, const uint8_t *pkt,
                                        uint16_t len)
{
    lowpan_deliver_ctx_t *ctx = (lowpan_deliver_ctx_t *)arg;
    arktcp_pbuf_t *p;

    if (ctx == NULL || ctx->netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    p = arktcp_pbuf_alloc_ram(len);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    memcpy(p->payload, pkt, len);
    p->len = len;
    p->tot_len = len;
    return arktcp_ip6_input(ctx->netif, p);
}
#endif /* ARKTCP_CFG_IP6 */

arktcp_err_t arktcp_lowpan_deliver(arktcp_netif_t *netif, arktcp_lowpan_t *lp,
                                   const uint8_t *in, uint16_t len,
                                   const arktcp_lowpan_link_t *link)
{
#if ARKTCP_CFG_IP6
    lowpan_deliver_ctx_t ctx;

    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    ctx.netif = netif;
    return arktcp_lowpan_input(lp, in, len, link, lowpan_deliver_emit, &ctx);
#else
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(lp);
    ARKTCP_UNUSED(in);
    ARKTCP_UNUSED(len);
    ARKTCP_UNUSED(link);
    return ARKTCP_ERR_AFNOSUPPORT;
#endif
}

#endif /* ARKTCP_CFG_6LOWPAN */

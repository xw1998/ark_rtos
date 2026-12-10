/**
* @file arktcp_snmp.c
* @brief SNMP v2c agent：极简 BER 编解码 + 静态对象表 + GET/GETNEXT/GETBULK
*        + 内置 MIB-II（system / interfaces / snmp 组）+ v2c Trap 发送。
*/
#include "arktcp_priv.h"
#include "arktcp_snmp.h"
#include "arktcp_udp.h"
#include "arktcp_crypto.h"

#include <string.h>

#if ARKTCP_CFG_SNMP

/* ---------------------------------------------------------------- */
/* 常量与内部结构                                                    */
/* ---------------------------------------------------------------- */
#define SNMP_OIDMAX ARKTCP_SNMP_OID_MAX
#define SNMP_MAXVBS ARKTCP_CFG_SNMP_MAX_VBS
#define SNMP_OBJ_SLOTS  (ARKTCP_CFG_SNMP_OBJECTS + 24)
#define SNMP_SUB_SLOTS  (ARKTCP_CFG_SNMP_SUBTREES + 2)

/* PDU 标签 */
#define SNMP_PDU_GET      0xA0u
#define SNMP_PDU_GETNEXT  0xA1u
#define SNMP_PDU_RESPONSE 0xA2u
#define SNMP_PDU_GETBULK  0xA5u
#define SNMP_PDU_TRAPV2   0xA7u

/** 响应头部字段统一用 4 字节 INTEGER（合法 BER，编码简单） */
#define SNMP_INT_TLV 6u

typedef struct {
    uint32_t oid[SNMP_OIDMAX];
    uint8_t oid_len;
    uint8_t used;
    uint8_t type;
    const void *data;
    uint16_t data_len;
    uint32_t num;
    const uint32_t *ref;
    arktcp_snmp_get_fn get;
    void *arg;
} snmp_obj_t;

typedef struct {
    uint32_t base[SNMP_OIDMAX];
    uint8_t base_len;
    uint8_t used;
    arktcp_snmp_get_fn get;
    arktcp_snmp_next_fn next;
    void *arg;
} snmp_sub_t;

typedef struct {
    uint32_t oid[SNMP_OIDMAX];
    uint8_t oid_len;
    arktcp_snmp_value_t val;
} snmp_result_t;

static snmp_obj_t g_obj[SNMP_OBJ_SLOTS];
static snmp_sub_t g_sub[SNMP_SUB_SLOTS];
static uint8_t g_obj_used;
static uint8_t g_sub_used;
static uint8_t g_builtin_objs;
static uint8_t g_builtin_subs;

static char g_community[ARKTCP_CFG_SNMP_COMMUNITY_MAX + 1u];
static arktcp_udp_pcb_t *g_pcb;
static arktcp_udp_pcb_t *g_trap_pcb;
static int32_t g_reqid;

static uint8_t g_in[ARKTCP_CFG_SNMP_BUF];
static uint8_t g_out[ARKTCP_CFG_SNMP_BUF];
static uint8_t g_scratch[340];
static snmp_result_t g_res[SNMP_MAXVBS];

static arktcp_snmp_stats_t g_stats;

static const char *g_sysdescr = "ark_tcp SNMP v2c agent";
static const char *g_syscontact = "";
static const char *g_sysname = "arktcp";
static const char *g_syslocation = "";

/* ---------------------------------------------------------------- */
/* 小工具                                                            */
/* ---------------------------------------------------------------- */
static int oid_cmp(const uint32_t *a, uint8_t alen, const uint32_t *b,
                   uint8_t blen)
{
    uint8_t i;
    uint8_t n = (alen < blen) ? alen : blen;

    for (i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            return (a[i] < b[i]) ? -1 : 1;
        }
    }
    if (alen == blen) {
        return 0;
    }
    return (alen < blen) ? -1 : 1;
}

static int oid_prefix(const uint32_t *prefix, uint8_t plen,
                      const uint32_t *oid, uint8_t olen)
{
    uint8_t i;

    if (plen > olen) {
        return 0;
    }
    for (i = 0; i < plen; i++) {
        if (prefix[i] != oid[i]) {
            return 0;
        }
    }
    return 1;
}

static void val_move(arktcp_snmp_value_t *dst,
                     const arktcp_snmp_value_t *src)
{
    *dst = *src;
    if (src->str == src->tmp) {
        dst->str = dst->tmp;
    }
}

/* ---------------------------------------------------------------- */
/* BER 编码                                                          */
/* ---------------------------------------------------------------- */
static int hdr_len(uint32_t n)
{
    if (n < 128u) {
        return 1;
    }
    if (n < 256u) {
        return 2;
    }
    if (n < 65536u) {
        return 3;
    }
    return 4;
}

static int put_hdr(uint8_t *b, uint16_t cap, uint16_t *off, uint8_t tag,
                   uint32_t n)
{
    uint16_t need = (uint16_t)(1u + (uint32_t)hdr_len(n));

    if ((uint32_t)*off + need > (uint32_t)cap) {
        return -1;
    }
    b[(*off)++] = tag;
    if (n < 128u) {
        b[(*off)++] = (uint8_t)n;
    } else if (n < 256u) {
        b[(*off)++] = 0x81u;
        b[(*off)++] = (uint8_t)n;
    } else if (n < 65536u) {
        b[(*off)++] = 0x82u;
        b[(*off)++] = (uint8_t)(n >> 8);
        b[(*off)++] = (uint8_t)n;
    } else {
        b[(*off)++] = 0x83u;
        b[(*off)++] = (uint8_t)(n >> 16);
        b[(*off)++] = (uint8_t)(n >> 8);
        b[(*off)++] = (uint8_t)n;
    }
    return 0;
}

static int subid_len(uint32_t v)
{
    int n = 1;

    while (v >= 128u) {
        v >>= 7;
        n++;
    }
    return n;
}

static int put_subid(uint8_t *b, uint16_t cap, uint16_t *off, uint32_t v)
{
    uint8_t tmp[5];
    int n = 0;
    int i;

    tmp[n++] = (uint8_t)(v & 0x7Fu);
    v >>= 7;
    while (v != 0u) {
        tmp[n++] = (uint8_t)(0x80u | (v & 0x7Fu));
        v >>= 7;
    }
    if ((uint32_t)*off + (uint32_t)n > (uint32_t)cap) {
        return -1;
    }
    for (i = n - 1; i >= 0; i--) {
        b[(*off)++] = tmp[i];
    }
    return 0;
}

static int oid_body_len(const uint32_t *o, uint8_t n)
{
    uint32_t first;
    int len;
    uint8_t i;
    uint8_t start;

    if (n == 0u) {
        return 0;
    }
    if (n == 1u) {
        first = o[0] * 40u;
        start = 1u;
    } else {
        first = o[0] * 40u + o[1];
        start = 2u;
    }
    len = subid_len(first);
    for (i = start; i < n; i++) {
        len += subid_len(o[i]);
    }
    return len;
}

static int put_oid_body(uint8_t *b, uint16_t cap, uint16_t *off,
                        const uint32_t *o, uint8_t n)
{
    uint32_t first;
    uint8_t start;
    uint8_t i;

    if (n == 0u) {
        return 0;
    }
    if (n == 1u) {
        first = o[0] * 40u;
        start = 1u;
    } else {
        first = o[0] * 40u + o[1];
        start = 2u;
    }
    if (put_subid(b, cap, off, first) != 0) {
        return -1;
    }
    for (i = start; i < n; i++) {
        if (put_subid(b, cap, off, o[i]) != 0) {
            return -1;
        }
    }
    return 0;
}

static int uint_body_len(uint32_t v)
{
    int n = 1;

    while (v > 0xFFu) {
        v >>= 8;
        n++;
    }
    if ((v & 0x80u) != 0u) {
        n++;              /* 最高位为 1 时需补 0x00 前导字节避免被读成负数 */
    }
    return n;
}

static int put_uint_body(uint8_t *b, uint16_t cap, uint16_t *off, uint32_t v)
{
    uint8_t tmp[5];
    int n = 0;
    int i;

    do {
        tmp[n++] = (uint8_t)(v & 0xFFu);
        v >>= 8;
    } while (v != 0u);
    if ((tmp[n - 1u] & 0x80u) != 0u) {
        tmp[n++] = 0x00u;
    }
    if ((uint32_t)*off + (uint32_t)n > (uint32_t)cap) {
        return -1;
    }
    for (i = n - 1; i >= 0; i--) {
        b[(*off)++] = tmp[i];
    }
    return 0;
}

static int u64_body_len(uint64_t v)
{
    int n = 1;

    while (v > 0xFFu) {
        v >>= 8;
        n++;
    }
    if ((v & 0x80u) != 0u) {
        n++;
    }
    return n;
}

static int put_u64_body(uint8_t *b, uint16_t cap, uint16_t *off, uint64_t v)
{
    uint8_t tmp[9];
    int n = 0;
    int i;

    do {
        tmp[n++] = (uint8_t)(v & 0xFFu);
        v >>= 8;
    } while (v != 0u);
    if ((tmp[n - 1u] & 0x80u) != 0u) {
        tmp[n++] = 0x00u;
    }
    if ((uint32_t)*off + (uint32_t)n > (uint32_t)cap) {
        return -1;
    }
    for (i = n - 1; i >= 0; i--) {
        b[(*off)++] = tmp[i];
    }
    return 0;
}

static int put_int32(uint8_t *b, uint16_t cap, uint16_t *off, int32_t v)
{
    if (put_hdr(b, cap, off, (uint8_t)ARKTCP_SNMP_INTEGER, 4u) != 0) {
        return -1;
    }
    if ((uint32_t)*off + 4u > (uint32_t)cap) {
        return -1;
    }
    b[(*off)++] = (uint8_t)((uint32_t)v >> 24);
    b[(*off)++] = (uint8_t)((uint32_t)v >> 16);
    b[(*off)++] = (uint8_t)((uint32_t)v >> 8);
    b[(*off)++] = (uint8_t)(uint32_t)v;
    return 0;
}

static int put_octets(uint8_t *b, uint16_t cap, uint16_t *off,
                      const uint8_t *d, uint16_t n)
{
    if (put_hdr(b, cap, off, (uint8_t)ARKTCP_SNMP_OCTET_STRING, n) != 0) {
        return -1;
    }
    if ((uint32_t)*off + n > (uint32_t)cap) {
        return -1;
    }
    if (n > 0u && d != NULL) {
        memcpy(&b[*off], d, n);
    }
    *off = (uint16_t)(*off + n);
    return 0;
}

static int val_body_len(const arktcp_snmp_value_t *v)
{
    switch (v->type) {
    case ARKTCP_SNMP_INTEGER:
    case ARKTCP_SNMP_COUNTER32:
    case ARKTCP_SNMP_GAUGE32:
    case ARKTCP_SNMP_TIMETICKS:
        return uint_body_len(v->u32);
    case ARKTCP_SNMP_OCTET_STRING:
        return (int)v->str_len;
    case ARKTCP_SNMP_OID:
        return oid_body_len(v->oid, v->oid_len);
    case ARKTCP_SNMP_IPADDR:
        return 4;
    case ARKTCP_SNMP_COUNTER64:
        return u64_body_len(v->u64);
    default:
        return 0;
    }
}

static int put_val(uint8_t *b, uint16_t cap, uint16_t *off,
                   const arktcp_snmp_value_t *v)
{
    uint8_t ip[4];

    if (put_hdr(b, cap, off, (uint8_t)v->type,
                (uint32_t)val_body_len(v)) != 0) {
        return -1;
    }
    switch (v->type) {
    case ARKTCP_SNMP_INTEGER:
    case ARKTCP_SNMP_COUNTER32:
    case ARKTCP_SNMP_GAUGE32:
    case ARKTCP_SNMP_TIMETICKS:
        return put_uint_body(b, cap, off, v->u32);
    case ARKTCP_SNMP_OCTET_STRING:
        if ((uint32_t)*off + v->str_len > (uint32_t)cap) {
            return -1;
        }
        if (v->str_len > 0u && v->str != NULL) {
            memcpy(&b[*off], v->str, v->str_len);
        }
        *off = (uint16_t)(*off + v->str_len);
        return 0;
    case ARKTCP_SNMP_OID:
        return put_oid_body(b, cap, off, v->oid, v->oid_len);
    case ARKTCP_SNMP_IPADDR:
        ip[0] = ARKTCP_IP4_OCTET1(v->u32);
        ip[1] = ARKTCP_IP4_OCTET2(v->u32);
        ip[2] = ARKTCP_IP4_OCTET3(v->u32);
        ip[3] = ARKTCP_IP4_OCTET4(v->u32);
        if ((uint32_t)*off + 4u > (uint32_t)cap) {
            return -1;
        }
        memcpy(&b[*off], ip, 4);
        *off = (uint16_t)(*off + 4u);
        return 0;
    case ARKTCP_SNMP_COUNTER64:
        return put_u64_body(b, cap, off, v->u64);
    default:
        return 0;   /* NULL / 异常值：空内容 */
    }
}

/* 把一个 varbind 编码为 SEQUENCE{ OID, value }；返回长度，失败 -1。 */
static int enc_vb(uint8_t *dst, uint16_t cap, const uint32_t *oid,
                  uint8_t olen, const arktcp_snmp_value_t *v)
{
    uint16_t off = 4u;   /* 预留 SEQUENCE 头 */
    uint32_t inner;
    int hl;
    uint16_t start;
    uint16_t total;

    if (put_hdr(dst, cap, &off, (uint8_t)ARKTCP_SNMP_OID,
                (uint32_t)oid_body_len(oid, olen)) != 0) {
        return -1;
    }
    if (put_oid_body(dst, cap, &off, oid, olen) != 0) {
        return -1;
    }
    if (put_val(dst, cap, &off, v) != 0) {
        return -1;
    }
    inner = (uint32_t)(off - 4u);
    hl = 1 + hdr_len(inner);   /* 标签 + 长度字段 */
    if (hl > 4) {
        return -1;
    }
    start = (uint16_t)(4u - (uint16_t)hl);
    dst[start] = 0x30u;
    if (hl == 2) {
        dst[start + 1u] = (uint8_t)inner;
    } else if (hl == 3) {
        dst[start + 1u] = 0x81u;
        dst[start + 2u] = (uint8_t)inner;
    } else {
        dst[start + 1u] = 0x82u;
        dst[start + 2u] = (uint8_t)(inner >> 8);
        dst[start + 3u] = (uint8_t)inner;
    }
    total = (uint16_t)(off - start);
    if (start != 0u) {
        memmove(dst, &dst[start], total);
    }
    return (int)total;
}

/* ---------------------------------------------------------------- */
/* BER 解码                                                          */
/* ---------------------------------------------------------------- */
typedef struct {
    const uint8_t *b;
    uint16_t len;
    uint16_t pos;
} snmp_rd_t;

static int rd_tlv(snmp_rd_t *r, uint8_t *tag, const uint8_t **val,
                  uint16_t *vlen)
{
    uint32_t n = 0;
    uint8_t c;
    int i;

    if ((uint32_t)r->pos + 2u > (uint32_t)r->len) {
        return -1;
    }
    *tag = r->b[r->pos++];
    c = r->b[r->pos++];
    if ((c & 0x80u) == 0u) {
        n = c;
    } else {
        uint8_t k = (uint8_t)(c & 0x7Fu);
        if (k == 0u || k > 3u) {
            return -1;
        }
        if ((uint32_t)r->pos + k > (uint32_t)r->len) {
            return -1;
        }
        for (i = 0; i < (int)k; i++) {
            n = (n << 8) | r->b[r->pos++];
        }
    }
    if ((uint32_t)r->pos + n > (uint32_t)r->len) {
        return -1;
    }
    *val = &r->b[r->pos];
    *vlen = (uint16_t)n;
    r->pos = (uint16_t)(r->pos + (uint16_t)n);
    return 0;
}

static int32_t rd_int(const uint8_t *b, uint16_t n)
{
    uint32_t v = 0;
    uint16_t i;

    if (n == 0u) {
        return 0;
    }
    for (i = 0; i < n && i < 4u; i++) {
        v = (v << 8) | b[i];
    }
    if (n < 4u && (b[0] & 0x80u) != 0u) {
        v |= 0xFFFFFFFFu << (8u * n);
    }
    return (int32_t)v;
}

static int rd_oid(const uint8_t *b, uint16_t n, uint32_t *out,
                  uint8_t *out_len)
{
    uint16_t i = 0;
    uint8_t k = 0;
    int first = 1;

    if (n == 0u) {
        return -1;
    }
    while (i < n) {
        uint8_t c = b[i++];
        uint32_t v = (uint32_t)(c & 0x7Fu);
        uint8_t guard = 0;

        while ((c & 0x80u) != 0u) {
            if (i >= n) {
                return -1;
            }
            c = b[i++];
            v = (v << 7) | (uint32_t)(c & 0x7Fu);
            if (++guard > 4u) {
                return -1;
            }
        }
        if (first) {
            first = 0;
            if (v < 40u) {
                if (k + 2u > SNMP_OIDMAX) {
                    return -1;
                }
                out[k++] = 0u;
                out[k++] = v;
            } else if (v < 80u) {
                if (k + 2u > SNMP_OIDMAX) {
                    return -1;
                }
                out[k++] = 1u;
                out[k++] = v - 40u;
            } else {
                if (k + 2u > SNMP_OIDMAX) {
                    return -1;
                }
                out[k++] = 2u;
                out[k++] = v - 80u;
            }
        } else {
            if (k >= SNMP_OIDMAX) {
                return -1;
            }
            out[k++] = v;
        }
    }
    *out_len = k;
    return 0;
}

/* ---------------------------------------------------------------- */
/* 对象表                                                            */
/* ---------------------------------------------------------------- */
static int obj_fill(const snmp_obj_t *o, arktcp_snmp_value_t *val)
{
    memset(val, 0, sizeof(*val));
    if (o->get != NULL) {
        return o->get(o->arg, o->oid, o->oid_len, val);
    }
    val->type = (arktcp_snmp_type_t)o->type;
    switch (o->type) {
    case ARKTCP_SNMP_OCTET_STRING:
        val->str = (const uint8_t *)o->data;
        val->str_len = o->data_len;
        break;
    case ARKTCP_SNMP_OID:
        val->oid = (const uint32_t *)o->data;
        val->oid_len = (uint8_t)o->data_len;
        break;
    case ARKTCP_SNMP_COUNTER64:
        val->u64 = (uint64_t)o->num;
        break;
    default:
        val->u32 = (o->ref != NULL) ? *o->ref : o->num;
        break;
    }
    return 0;
}

static int snmp_get(const uint32_t *oid, uint8_t olen,
                    arktcp_snmp_value_t *val)
{
    uint8_t i;

    for (i = 0; i < g_obj_used; i++) {
        const snmp_obj_t *o = &g_obj[i];
        if (o->used && o->oid_len == olen &&
            oid_cmp(o->oid, o->oid_len, oid, olen) == 0) {
            return obj_fill(o, val);
        }
    }
    for (i = 0; i < g_sub_used; i++) {
        const snmp_sub_t *s = &g_sub[i];
        if (s->used && s->get != NULL &&
            oid_prefix(s->base, s->base_len, oid, olen)) {
            if (s->get(s->arg, oid, olen, val) == 0) {
                return 0;
            }
        }
    }
    return -1;
}

static int snmp_next(const uint32_t *in, uint8_t ilen, uint32_t *out,
                     uint8_t *olen, arktcp_snmp_value_t *val)
{
    uint8_t i;
    int have = 0;
    uint32_t best[SNMP_OIDMAX];
    uint8_t best_len = 0;
    arktcp_snmp_value_t bestv;

    memset(&bestv, 0, sizeof(bestv));

    for (i = 0; i < g_obj_used; i++) {
        const snmp_obj_t *o = &g_obj[i];
        arktcp_snmp_value_t v;

        if (!o->used || oid_cmp(o->oid, o->oid_len, in, ilen) <= 0) {
            continue;
        }
        if (have && oid_cmp(o->oid, o->oid_len, best, best_len) >= 0) {
            continue;
        }
        if (obj_fill(o, &v) != 0) {
            continue;
        }
        memcpy(best, o->oid, (size_t)o->oid_len * sizeof(uint32_t));
        best_len = o->oid_len;
        val_move(&bestv, &v);
        have = 1;
    }
    for (i = 0; i < g_sub_used; i++) {
        const snmp_sub_t *s = &g_sub[i];
        uint32_t c[SNMP_OIDMAX];
        uint8_t cl = 0;
        arktcp_snmp_value_t v;

        if (!s->used || s->next == NULL) {
            continue;
        }
        memset(&v, 0, sizeof(v));
        if (s->next(s->arg, in, ilen, c, &cl, &v) != 0 || cl > SNMP_OIDMAX) {
            continue;
        }
        if (oid_cmp(c, cl, in, ilen) <= 0) {
            continue;
        }
        if (have && oid_cmp(c, cl, best, best_len) >= 0) {
            continue;
        }
        memcpy(best, c, (size_t)cl * sizeof(uint32_t));
        best_len = cl;
        val_move(&bestv, &v);
        have = 1;
    }
    if (!have) {
        return -1;
    }
    memcpy(out, best, (size_t)best_len * sizeof(uint32_t));
    *olen = best_len;
    val_move(val, &bestv);
    return 0;
}

/* ---------------------------------------------------------------- */
/* 内置 MIB-II                                                       */
/* ---------------------------------------------------------------- */
static uint32_t sys_uptime_ticks(void)
{
    return arktcp_port_now_ms() / 10u;
}

static int get_sysuptime(void *arg, const uint32_t *oid, uint8_t olen,
                         arktcp_snmp_value_t *val)
{
    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(oid);
    ARKTCP_UNUSED(olen);
    memset(val, 0, sizeof(*val));
    val->type = ARKTCP_SNMP_TIMETICKS;
    val->u32 = sys_uptime_ticks();
    return 0;
}

static uint32_t if_count(void)
{
    arktcp_netif_t *n = arktcp_netif_list();
    uint32_t c = 0;

    while (n != NULL) {
        c++;
        n = n->next;
    }
    return c;
}

static arktcp_netif_t *if_at(uint32_t idx)
{
    arktcp_netif_t *n = arktcp_netif_list();
    uint32_t i = 1;

    while (n != NULL) {
        if (i == idx) {
            return n;
        }
        i++;
        n = n->next;
    }
    return NULL;
}

static int get_ifnumber(void *arg, const uint32_t *oid, uint8_t olen,
                        arktcp_snmp_value_t *val)
{
    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(oid);
    ARKTCP_UNUSED(olen);
    memset(val, 0, sizeof(*val));
    val->type = ARKTCP_SNMP_INTEGER;
    val->u32 = if_count();
    return 0;
}

static const uint32_t g_if_base[] = { 1u, 3u, 6u, 1u, 2u, 1u, 2u, 2u, 1u };
#define IF_BASE_LEN 9u

static const uint8_t g_if_cols[] = { 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 10u, 16u };
#define IF_NCOLS ((uint8_t)(sizeof(g_if_cols) / sizeof(g_if_cols[0])))

static int if_get(void *arg, const uint32_t *oid, uint8_t olen,
                  arktcp_snmp_value_t *val)
{
    uint32_t col;
    uint32_t idx;
    arktcp_netif_t *n;

    ARKTCP_UNUSED(arg);
    if (olen != IF_BASE_LEN + 2u) {
        return -1;
    }
    if (!oid_prefix(g_if_base, IF_BASE_LEN, oid, olen)) {
        return -1;
    }
    col = oid[IF_BASE_LEN];
    idx = oid[IF_BASE_LEN + 1u];
    n = if_at(idx);
    if (n == NULL) {
        return -1;
    }
    memset(val, 0, sizeof(*val));
    switch (col) {
    case 1u:
        val->type = ARKTCP_SNMP_INTEGER;
        val->u32 = idx;
        return 0;
    case 2u: {
        uint32_t v = n->num;
        char digits[12];
        int d = 0;
        int k = 0;

        do {
            digits[d++] = (char)('0' + (v % 10u));
            v /= 10u;
        } while (v != 0u && d < (int)sizeof(digits));
        if ((n->flags & ARKTCP_NETIF_FLAG_LOOPBACK) != 0u) {
            val->tmp[k++] = (uint8_t)'l';
            val->tmp[k++] = (uint8_t)'o';
            d = 0;
        } else {
            val->tmp[k++] = (uint8_t)'e';
            val->tmp[k++] = (uint8_t)'t';
            val->tmp[k++] = (uint8_t)'h';
        }
        while (d > 0) {
            val->tmp[k++] = (uint8_t)digits[--d];
        }
        val->type = ARKTCP_SNMP_OCTET_STRING;
        val->str = val->tmp;
        val->str_len = (uint16_t)k;
        return 0;
    }
    case 3u:
        val->type = ARKTCP_SNMP_INTEGER;
        val->u32 = ((n->flags & ARKTCP_NETIF_FLAG_LOOPBACK) != 0u) ? 24u : 6u;
        return 0;
    case 4u:
        val->type = ARKTCP_SNMP_INTEGER;
        val->u32 = n->mtu;
        return 0;
    case 5u:
        val->type = ARKTCP_SNMP_GAUGE32;
        val->u32 = 0u;
        return 0;
    case 6u:
        val->type = ARKTCP_SNMP_OCTET_STRING;
        val->str = n->hwaddr;
        val->str_len = n->hwaddr_len;
        return 0;
    case 7u:
        val->type = ARKTCP_SNMP_INTEGER;
        val->u32 = ((n->flags & ARKTCP_NETIF_FLAG_UP) != 0u) ? 1u : 2u;
        return 0;
    case 8u: {
        int up = ((n->flags & ARKTCP_NETIF_FLAG_UP) != 0u) ? 1 : 0;

        if (up && n->link_up != NULL && n->link_up(n) == 0) {
            up = 0;
        }
        val->type = ARKTCP_SNMP_INTEGER;
        val->u32 = (up != 0) ? 1u : 2u;
        return 0;
    }
    case 10u:
        val->type = ARKTCP_SNMP_COUNTER32;
        val->u32 = n->stats.rx_bytes;
        return 0;
    case 16u:
        val->type = ARKTCP_SNMP_COUNTER32;
        val->u32 = n->stats.tx_bytes;
        return 0;
    default:
        return -1;
    }
}

static int if_next(void *arg, const uint32_t *in, uint8_t in_len,
                   uint32_t *out, uint8_t *out_len,
                   arktcp_snmp_value_t *val)
{
    uint32_t total = if_count();
    uint32_t idx;
    uint8_t ci;

    ARKTCP_UNUSED(arg);
    for (ci = 0; ci < IF_NCOLS; ci++) {
        for (idx = 1; idx <= total; idx++) {
            uint32_t cand[IF_BASE_LEN + 2u];
            uint8_t clen = (uint8_t)(IF_BASE_LEN + 2u);

            memcpy(cand, g_if_base, sizeof(g_if_base));
            cand[IF_BASE_LEN] = g_if_cols[ci];
            cand[IF_BASE_LEN + 1u] = idx;
            if (oid_cmp(cand, clen, in, in_len) <= 0) {
                continue;
            }
            if (if_get(NULL, cand, clen, val) != 0) {
                continue;
            }
            memcpy(out, cand, (size_t)clen * sizeof(uint32_t));
            *out_len = clen;
            return 0;
        }
    }
    return -1;
}

static const uint32_t OID_SYS_DESCR[] = { 1u, 3u, 6u, 1u, 2u, 1u, 1u, 1u, 0u };
static const uint32_t OID_SYS_OBJID[] = { 1u, 3u, 6u, 1u, 2u, 1u, 1u, 2u, 0u };
static const uint32_t OID_SYS_UPTIME[] = { 1u, 3u, 6u, 1u, 2u, 1u, 1u, 3u, 0u };
static const uint32_t OID_SYS_CONTACT[] = { 1u, 3u, 6u, 1u, 2u, 1u, 1u, 4u, 0u };
static const uint32_t OID_SYS_NAME[] = { 1u, 3u, 6u, 1u, 2u, 1u, 1u, 5u, 0u };
static const uint32_t OID_SYS_LOCATION[] = { 1u, 3u, 6u, 1u, 2u, 1u, 1u, 6u, 0u };
static const uint32_t OID_SYS_SERVICES[] = { 1u, 3u, 6u, 1u, 2u, 1u, 1u, 7u, 0u };
static const uint32_t OID_IF_NUMBER[] = { 1u, 3u, 6u, 1u, 2u, 1u, 2u, 1u, 0u };

static void add_snmp_group(uint32_t sub, const uint32_t *ref)
{
    uint32_t oid[9];

    oid[0] = 1u;
    oid[1] = 3u;
    oid[2] = 6u;
    oid[3] = 1u;
    oid[4] = 2u;
    oid[5] = 1u;
    oid[6] = 11u;
    oid[7] = sub;
    oid[8] = 0u;
    (void)arktcp_snmp_add_ref(oid, 9u, ARKTCP_SNMP_COUNTER32, ref);
}

static void register_builtin(void)
{
    static const uint32_t sysobj[] = { 1u, 3u, 6u, 1u, 4u, 1u, 99999u, 1u };

    (void)arktcp_snmp_add(OID_SYS_DESCR, 9u, ARKTCP_SNMP_OCTET_STRING,
                          g_sysdescr, (uint16_t)strlen(g_sysdescr), 0u);
    (void)arktcp_snmp_add(OID_SYS_OBJID, 9u, ARKTCP_SNMP_OID, sysobj,
                          (uint16_t)(sizeof(sysobj) / sizeof(sysobj[0])), 0u);
    (void)arktcp_snmp_add_fn(OID_SYS_UPTIME, 9u, get_sysuptime, NULL);
    (void)arktcp_snmp_add(OID_SYS_CONTACT, 9u, ARKTCP_SNMP_OCTET_STRING,
                          g_syscontact, (uint16_t)strlen(g_syscontact), 0u);
    (void)arktcp_snmp_add(OID_SYS_NAME, 9u, ARKTCP_SNMP_OCTET_STRING,
                          g_sysname, (uint16_t)strlen(g_sysname), 0u);
    (void)arktcp_snmp_add(OID_SYS_LOCATION, 9u, ARKTCP_SNMP_OCTET_STRING,
                          g_syslocation, (uint16_t)strlen(g_syslocation), 0u);
    /* sysServices = 72（internet + application） */
    (void)arktcp_snmp_add(OID_SYS_SERVICES, 9u, ARKTCP_SNMP_INTEGER, NULL, 0u,
                          72u);

    (void)arktcp_snmp_add_fn(OID_IF_NUMBER, 9u, get_ifnumber, NULL);
    (void)arktcp_snmp_add_subtree(g_if_base, IF_BASE_LEN, if_get, if_next,
                                  NULL);

    add_snmp_group(1u, &g_stats.in_pkts);
    add_snmp_group(2u, &g_stats.out_pkts);
    add_snmp_group(3u, &g_stats.in_bad_version);
    add_snmp_group(4u, &g_stats.in_bad_community);
    add_snmp_group(6u, &g_stats.in_bad_pdu);
    add_snmp_group(15u, &g_stats.in_get);
    add_snmp_group(16u, &g_stats.in_getnext);
    add_snmp_group(19u, &g_stats.in_traps);
    add_snmp_group(20u, &g_stats.out_too_big);
    add_snmp_group(28u, &g_stats.out_pkts);
    add_snmp_group(29u, &g_stats.out_traps);

    g_builtin_objs = g_obj_used;
    g_builtin_subs = g_sub_used;
}

/* ---------------------------------------------------------------- */
/* 公共注册接口                                                      */
/* ---------------------------------------------------------------- */
static snmp_obj_t *obj_find(const uint32_t *oid, uint8_t oid_len)
{
    uint8_t i;

    for (i = 0; i < g_obj_used; i++) {
        if (g_obj[i].used && g_obj[i].oid_len == oid_len &&
            oid_cmp(g_obj[i].oid, g_obj[i].oid_len, oid, oid_len) == 0) {
            return &g_obj[i];
        }
    }
    return NULL;
}

arktcp_err_t arktcp_snmp_add(const uint32_t *oid, uint8_t oid_len,
                             arktcp_snmp_type_t type, const void *data,
                             uint16_t data_len, uint32_t num)
{
    snmp_obj_t *o;

    if (oid == NULL || oid_len == 0u || oid_len > SNMP_OIDMAX) {
        return ARKTCP_ERR_VAL;
    }
    o = obj_find(oid, oid_len);
    if (o == NULL) {
        if (g_obj_used >= SNMP_OBJ_SLOTS) {
            return ARKTCP_ERR_FULL;
        }
        o = &g_obj[g_obj_used++];
        memset(o, 0, sizeof(*o));
        memcpy(o->oid, oid, (size_t)oid_len * sizeof(uint32_t));
        o->oid_len = oid_len;
    } else {
        memset(o, 0, sizeof(*o));
        memcpy(o->oid, oid, (size_t)oid_len * sizeof(uint32_t));
        o->oid_len = oid_len;
    }
    o->used = 1u;
    o->type = (uint8_t)type;
    o->data = data;
    o->data_len = data_len;
    o->num = num;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_snmp_add_ref(const uint32_t *oid, uint8_t oid_len,
                                 arktcp_snmp_type_t type, const uint32_t *ref)
{
    arktcp_err_t err = arktcp_snmp_add(oid, oid_len, type, NULL, 0u, 0u);
    snmp_obj_t *o;

    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    o = obj_find(oid, oid_len);
    if (o != NULL) {
        o->ref = ref;
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_snmp_add_fn(const uint32_t *oid, uint8_t oid_len,
                                arktcp_snmp_get_fn get, void *arg)
{
    arktcp_err_t err = arktcp_snmp_add(oid, oid_len, ARKTCP_SNMP_NULL,
                                       NULL, 0u, 0u);
    snmp_obj_t *o;

    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    o = obj_find(oid, oid_len);
    if (o != NULL) {
        o->get = get;
        o->arg = arg;
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_snmp_add_subtree(const uint32_t *base, uint8_t base_len,
                                     arktcp_snmp_get_fn get,
                                     arktcp_snmp_next_fn next, void *arg)
{
    snmp_sub_t *s;

    if (base == NULL || base_len == 0u || base_len > SNMP_OIDMAX ||
        next == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (g_sub_used >= SNMP_SUB_SLOTS) {
        return ARKTCP_ERR_FULL;
    }
    s = &g_sub[g_sub_used++];
    memset(s, 0, sizeof(*s));
    memcpy(s->base, base, (size_t)base_len * sizeof(uint32_t));
    s->base_len = base_len;
    s->used = 1u;
    s->get = get;
    s->next = next;
    s->arg = arg;
    return ARKTCP_ERR_OK;
}

void arktcp_snmp_clear(void)
{
    uint8_t i;

    for (i = g_builtin_objs; i < g_obj_used; i++) {
        g_obj[i].used = 0u;
    }
    g_obj_used = g_builtin_objs;
    for (i = g_builtin_subs; i < g_sub_used; i++) {
        g_sub[i].used = 0u;
    }
    g_sub_used = g_builtin_subs;
}

/* ---------------------------------------------------------------- */
/* 请求处理                                                          */
/* ---------------------------------------------------------------- */
static int build_response(int32_t reqid, uint8_t nvb)
{
    uint16_t lens[SNMP_MAXVBS];
    uint32_t list_len = 0;
    uint8_t i;
    uint16_t clen = (uint16_t)strlen(g_community);
    uint32_t pdu_body;
    uint32_t msg_body;
    uint16_t p = 0;

    for (i = 0; i < nvb; i++) {
        int n = enc_vb(g_scratch, sizeof(g_scratch), g_res[i].oid,
                       g_res[i].oid_len, &g_res[i].val);
        if (n < 0) {
            return 0;
        }
        lens[i] = (uint16_t)n;
        list_len += (uint32_t)n;
    }
    pdu_body = 3u * (uint32_t)SNMP_INT_TLV + 1u +
               (uint32_t)hdr_len(list_len) + list_len;
    msg_body = (uint32_t)SNMP_INT_TLV + 1u + (uint32_t)hdr_len(clen) + clen +
               1u + (uint32_t)hdr_len(pdu_body) + pdu_body;
    if (1u + (uint32_t)hdr_len(msg_body) + msg_body > (uint32_t)sizeof(g_out)) {
        return 0;
    }
    if (put_hdr(g_out, sizeof(g_out), &p, 0x30u, msg_body) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, 1) != 0 ||
        put_octets(g_out, sizeof(g_out), &p, (const uint8_t *)g_community,
                   clen) != 0 ||
        put_hdr(g_out, sizeof(g_out), &p, SNMP_PDU_RESPONSE, pdu_body) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, reqid) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, 0) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, 0) != 0 ||
        put_hdr(g_out, sizeof(g_out), &p, 0x30u, list_len) != 0) {
        return 0;
    }
    for (i = 0; i < nvb; i++) {
        int n = enc_vb(&g_out[p], (uint16_t)(sizeof(g_out) - p), g_res[i].oid,
                       g_res[i].oid_len, &g_res[i].val);
        if (n < 0 || (uint16_t)n != lens[i]) {
            return 0;
        }
        p = (uint16_t)(p + (uint16_t)n);
    }
    return (int)p;
}

static void do_get(const uint32_t *oid, uint8_t olen, snmp_result_t *r)
{
    memcpy(r->oid, oid, (size_t)olen * sizeof(uint32_t));
    r->oid_len = olen;
    memset(&r->val, 0, sizeof(r->val));
    if (snmp_get(oid, olen, &r->val) != 0) {
        g_stats.in_no_such++;
        memset(&r->val, 0, sizeof(r->val));
        r->val.type = (arktcp_snmp_type_t)ARKTCP_SNMP_EXC_NO_SUCH_OBJECT;
    }
}

static void do_next(const uint32_t *oid, uint8_t olen, snmp_result_t *r)
{
    uint32_t out[SNMP_OIDMAX];
    uint8_t olen2 = 0;
    arktcp_snmp_value_t v;

    memset(&v, 0, sizeof(v));
    if (snmp_next(oid, olen, out, &olen2, &v) != 0) {
        memcpy(r->oid, oid, (size_t)olen * sizeof(uint32_t));
        r->oid_len = olen;
        memset(&r->val, 0, sizeof(r->val));
        r->val.type = (arktcp_snmp_type_t)ARKTCP_SNMP_EXC_END_OF_MIB_VIEW;
        return;
    }
    memcpy(r->oid, out, (size_t)olen2 * sizeof(uint32_t));
    r->oid_len = olen2;
    val_move(&r->val, &v);
}

/* 解析并执行一个 PDU（GET/GETNEXT/GETBULK），结果写入 g_res，
 * 返回 varbind 个数；失败返回 -1。reqid 输出请求 ID。 */
static int pdu_dispatch(uint8_t pdu_tag, const uint8_t *pdu, uint16_t pdu_len,
                        int32_t *reqid)
{
    snmp_rd_t inner;
    uint8_t tag;
    const uint8_t *v;
    uint16_t vl;
    int32_t rid;
    int32_t p1;
    int32_t p2;
    uint32_t oids[SNMP_MAXVBS][SNMP_OIDMAX];
    uint8_t oid_lens[SNMP_MAXVBS];
    uint8_t nvb = 0;
    uint8_t i;

    if (pdu_tag != SNMP_PDU_GET && pdu_tag != SNMP_PDU_GETNEXT &&
        pdu_tag != SNMP_PDU_GETBULK) {
        if (pdu_tag == SNMP_PDU_TRAPV2) {
            g_stats.in_traps++;
        }
        g_stats.in_bad_pdu++;
        return -1;
    }

    inner.b = pdu;
    inner.len = pdu_len;
    inner.pos = 0;
    if (rd_tlv(&inner, &tag, &v, &vl) != 0 || tag != ARKTCP_SNMP_INTEGER) {
        g_stats.in_bad_pdu++;
        return -1;
    }
    rid = rd_int(v, vl);
    *reqid = rid;
    if (rd_tlv(&inner, &tag, &v, &vl) != 0) {
        g_stats.in_bad_pdu++;
        return -1;
    }
    p1 = rd_int(v, vl);
    if (rd_tlv(&inner, &tag, &v, &vl) != 0) {
        g_stats.in_bad_pdu++;
        return -1;
    }
    p2 = rd_int(v, vl);
    if (rd_tlv(&inner, &tag, &v, &vl) != 0 || tag != 0x30u) {
        g_stats.in_bad_pdu++;
        return -1;
    }
    {
        snmp_rd_t list;

        list.b = v;
        list.len = vl;
        list.pos = 0;
        while (list.pos < list.len && nvb < SNMP_MAXVBS) {
            const uint8_t *vb;
            uint16_t vblen;
            snmp_rd_t one;

            if (rd_tlv(&list, &tag, &vb, &vblen) != 0 || tag != 0x30u) {
                break;
            }
            one.b = vb;
            one.len = vblen;
            one.pos = 0;
            if (rd_tlv(&one, &tag, &v, &vl) != 0 || tag != ARKTCP_SNMP_OID) {
                break;
            }
            if (rd_oid(v, vl, oids[nvb], &oid_lens[nvb]) != 0) {
                break;
            }
            nvb++;
        }
    }
    if (nvb == 0u) {
        g_stats.in_bad_pdu++;
        return -1;
    }

    if (pdu_tag == SNMP_PDU_GET) {
        g_stats.in_get++;
        for (i = 0; i < nvb; i++) {
            do_get(oids[i], oid_lens[i], &g_res[i]);
        }
        return (int)nvb;
    }
    if (pdu_tag == SNMP_PDU_GETNEXT) {
        g_stats.in_getnext++;
        for (i = 0; i < nvb; i++) {
            do_next(oids[i], oid_lens[i], &g_res[i]);
        }
        return (int)nvb;
    }

    /* GETBULK：p1 = non-repeaters，p2 = max-repetitions */
    {
        uint8_t out_n = 0;
        uint8_t nr = (p1 < 0) ? 0u
                              : (uint8_t)((p1 > (int32_t)nvb) ? nvb : p1);
        uint32_t reps = (p2 < 0) ? 0u : (uint32_t)p2;

        g_stats.in_getbulk++;
        for (i = 0; i < nr && out_n < SNMP_MAXVBS; i++) {
            do_next(oids[i], oid_lens[i], &g_res[out_n++]);
        }
        for (i = nr; i < nvb && out_n < SNMP_MAXVBS; i++) {
            uint32_t cur[SNMP_OIDMAX];
            uint8_t clen = oid_lens[i];
            uint32_t k;

            memcpy(cur, oids[i], (size_t)clen * sizeof(uint32_t));
            for (k = 0; k < reps && out_n < SNMP_MAXVBS; k++) {
                do_next(cur, clen, &g_res[out_n]);
                memcpy(cur, g_res[out_n].oid,
                       (size_t)g_res[out_n].oid_len * sizeof(uint32_t));
                clen = g_res[out_n].oid_len;
                out_n++;
                if (g_res[out_n - 1u].val.type ==
                    (arktcp_snmp_type_t)ARKTCP_SNMP_EXC_END_OF_MIB_VIEW) {
                    break;
                }
            }
        }
        return (int)out_n;
    }
}

/* ---------------------------------------------------------------- */
/* SNMPv3 USM（RFC 3414 / RFC 7860 / RFC 3826）                       */
/* ---------------------------------------------------------------- */
#if ARKTCP_CFG_SNMP_USERS > 0

#define SNMP_PDU_REPORT    0xA8u
#define SNMP_V3_SECMODEL   3u
#define SNMP_USM_AUTH_LEN  24u   /* usmHMAC192SHA256AuthProtocol 摘要长度 */
#define SNMP_USM_KEY_LEN   32u   /* SHA-256 本地化密钥长度 */
#define SNMP_USM_SALT_LEN  8u
#define SNMP_TIME_WINDOW   150u

/* usmStats：1.3.6.1.6.3.15.1.1.1.x.0 */
#define USM_STAT_UNSUPPORTED 0u
#define USM_STAT_NOT_WINDOW  1u
#define USM_STAT_UNKNOWN_USR 2u
#define USM_STAT_UNKNOWN_ENG 3u
#define USM_STAT_WRONG_DIG   4u
#define USM_STAT_DECRYPT     5u

static const uint32_t OID_USM_STATS[6][12] = {
    { 1u,3u,6u,1u,6u,3u,15u,1u,1u,1u,1u,0u },
    { 1u,3u,6u,1u,6u,3u,15u,1u,1u,1u,2u,0u },
    { 1u,3u,6u,1u,6u,3u,15u,1u,1u,1u,3u,0u },
    { 1u,3u,6u,1u,6u,3u,15u,1u,1u,1u,4u,0u },
    { 1u,3u,6u,1u,6u,3u,15u,1u,1u,1u,5u,0u },
    { 1u,3u,6u,1u,6u,3u,15u,1u,1u,1u,6u,0u }
};

typedef struct {
    uint8_t used;
    uint8_t auth;                 /* ARKTCP_SNMP_AUTH_xxx */
    uint8_t priv;                 /* ARKTCP_SNMP_PRIV_xxx */
    uint8_t name_len;
    char name[ARKTCP_CFG_SNMP_USER_MAX + 1u];
    char apass[ARKTCP_CFG_SNMP_PASS_MAX + 1u];
    char ppass[ARKTCP_CFG_SNMP_PASS_MAX + 1u];
    uint8_t auth_key[SNMP_USM_KEY_LEN];
    uint8_t priv_key[SNMP_USM_KEY_LEN];
} snmp_user_t;

typedef struct {
    int32_t msg_id;
    int32_t max_size;
    uint8_t flags;
    uint8_t secmodel;
    const uint8_t *engine_id;
    uint8_t engine_id_len;
    int32_t boots;
    int32_t time_s;
    const uint8_t *user;
    uint16_t user_len;
    uint16_t auth_off;            /* auth 参数值在整包内的偏移 */
    uint16_t auth_len;
    uint8_t priv[SNMP_USM_SALT_LEN];
    uint16_t priv_len;
    const uint8_t *scoped;
    uint16_t scoped_len;
    uint8_t scoped_tag;
} snmp_v3_t;

static snmp_user_t g_users[ARKTCP_CFG_SNMP_USERS];
static uint8_t g_engine_id[ARKTCP_SNMP_ENGINE_ID_MAX];
static uint8_t g_engine_id_len;
static uint8_t g_engine_ready;
static uint8_t g_engine_explicit;
static uint32_t g_engine_boots = 1u;
static uint64_t g_priv_salt = 0x0135A7C0DE1u;
static uint32_t g_usm_stat[6];
static uint8_t g_plain[ARKTCP_CFG_SNMP_BUF];
static uint8_t g_ctx_name[64];
static uint8_t g_sec_buf[128];

/* 口令 -> 本地化密钥（RFC 3414 A.2：Ku = H(1MB 口令)，Kul = H(Ku||engineID||Ku)） */
static void usm_key_localize(const char *pass, uint8_t out[SNMP_USM_KEY_LEN])
{
    arktcp_sha256_t h;
    uint8_t ku[SNMP_USM_KEY_LEN];
    uint8_t block[64];
    uint16_t plen = (uint16_t)strlen(pass);
    uint32_t i;
    uint16_t n = 0;

    if (plen == 0u) {
        memset(out, 0, SNMP_USM_KEY_LEN);
        return;
    }
    arktcp_sha256_init(&h);
    for (i = 0; i < (1048576u / 64u); i++) {
        uint8_t j;

        for (j = 0; j < 64u; j++) {
            block[j] = (uint8_t)pass[n];
            n++;
            if (n >= plen) {
                n = 0;
            }
        }
        arktcp_sha256_update(&h, block, 64u);
    }
    arktcp_sha256_final(&h, ku);
    arktcp_sha256_init(&h);
    arktcp_sha256_update(&h, ku, SNMP_USM_KEY_LEN);
    arktcp_sha256_update(&h, g_engine_id, g_engine_id_len);
    arktcp_sha256_update(&h, ku, SNMP_USM_KEY_LEN);
    arktcp_sha256_final(&h, out);
}

static void usm_users_relocalize(void)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_SNMP_USERS; i++) {
        if (g_users[i].used == 0u) {
            continue;
        }
        if (g_users[i].auth != ARKTCP_SNMP_AUTH_NONE) {
            usm_key_localize(g_users[i].apass, g_users[i].auth_key);
        }
        if (g_users[i].priv != ARKTCP_SNMP_PRIV_NONE) {
            usm_key_localize(g_users[i].ppass, g_users[i].priv_key);
        }
    }
}

/* 默认引擎标识：企业号格式 0x80||0x00001F88，后接首块网卡 MAC */
static void usm_engine_default(void)
{
    arktcp_netif_t *n = arktcp_netif_list();

    g_engine_id[0] = 0x80u;
    g_engine_id[1] = 0x00u;
    g_engine_id[2] = 0x00u;
    g_engine_id[3] = 0x1Fu;
    g_engine_id[4] = 0x88u;
    g_engine_id_len = 5u;
    while (n != NULL) {
        if (n->hwaddr_len > 0u && n->hwaddr_len <= 8u &&
            (uint16_t)(g_engine_id_len + n->hwaddr_len) <=
                (uint16_t)ARKTCP_SNMP_ENGINE_ID_MAX) {
            memcpy(&g_engine_id[g_engine_id_len], n->hwaddr, n->hwaddr_len);
            g_engine_id_len = (uint8_t)(g_engine_id_len + n->hwaddr_len);
            return;
        }
        n = n->next;
    }
    memcpy(&g_engine_id[g_engine_id_len], "arktcp", 6u);
    g_engine_id_len = (uint8_t)(g_engine_id_len + 6u);
}

static void usm_engine_ensure(void)
{
    if (g_engine_ready != 0u) {
        return;
    }
    usm_engine_default();
    g_engine_ready = 1u;
    usm_users_relocalize();
}

static uint32_t usm_engine_time(void)
{
    return arktcp_port_now_ms() / 1000u;
}

/* HMAC-SHA-256-192：先把 auth 参数区清零再算，算完恢复 */
static void usm_auth_digest(const uint8_t *key, uint8_t *msg, uint16_t len,
                            uint16_t off, uint16_t alen,
                            uint8_t out[SNMP_USM_AUTH_LEN])
{
    uint8_t save[SNMP_USM_AUTH_LEN];
    uint8_t full[ARKTCP_SHA256_LEN];

    if (alen > SNMP_USM_AUTH_LEN) {
        alen = SNMP_USM_AUTH_LEN;
    }
    memcpy(save, &msg[off], alen);
    memset(&msg[off], 0, alen);
    arktcp_hmac_sha256(key, SNMP_USM_KEY_LEN, msg, len, full);
    memcpy(&msg[off], save, alen);
    memcpy(out, full, SNMP_USM_AUTH_LEN);
}

/* AES-128-CFB128 加/解密（原地），enc=1 加密，0 解密 */
static void usm_aes_cfb(const arktcp_aes_t *aes, const uint8_t iv[16],
                        uint8_t *buf, uint32_t len, int enc)
{
    uint8_t fb[16];
    uint8_t ks[16];

    memcpy(fb, iv, 16u);
    while (len > 0u) {
        uint8_t cb[16];
        uint32_t n = (len < 16u) ? len : 16u;
        uint32_t i;

        arktcp_aes_encrypt_block(aes, fb, ks);
        memcpy(cb, buf, (size_t)n);
        for (i = 0; i < n; i++) {
            buf[i] = (uint8_t)(buf[i] ^ ks[i]);
        }
        if (n == 16u) {
            if (enc != 0) {
                memcpy(fb, buf, 16u);
            } else {
                memcpy(fb, cb, 16u);
            }
        }
        buf += n;
        len -= n;
    }
}

static snmp_user_t *usm_user_find(const uint8_t *name, uint16_t len)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_SNMP_USERS; i++) {
        if (g_users[i].used != 0u && g_users[i].name_len == (uint8_t)len &&
            memcmp(g_users[i].name, name, len) == 0) {
            return &g_users[i];
        }
    }
    return NULL;
}

/* 解析 v3 报文外层（不含加密 ScopedPDU 内容） */
static int v3_parse(const uint8_t *buf, uint16_t len, snmp_v3_t *m)
{
    snmp_rd_t r;
    snmp_rd_t inner;
    snmp_rd_t hdr;
    snmp_rd_t sec;
    snmp_rd_t sp;
    uint8_t tag;
    const uint8_t *v;
    uint16_t vl;

    memset(m, 0, sizeof(*m));
    r.b = buf;
    r.len = len;
    r.pos = 0;
    if (rd_tlv(&r, &tag, &v, &vl) != 0 || tag != 0x30u) {
        return -1;
    }
    inner.b = v;
    inner.len = vl;
    inner.pos = 0;

    if (rd_tlv(&inner, &tag, &v, &vl) != 0 || tag != ARKTCP_SNMP_INTEGER ||
        rd_int(v, vl) != 3) {
        return -1;
    }
    /* HeaderData */
    if (rd_tlv(&inner, &tag, &v, &vl) != 0 || tag != 0x30u) {
        return -1;
    }
    hdr.b = v;
    hdr.len = vl;
    hdr.pos = 0;
    if (rd_tlv(&hdr, &tag, &v, &vl) != 0 || tag != ARKTCP_SNMP_INTEGER) {
        return -1;
    }
    m->msg_id = rd_int(v, vl);
    if (rd_tlv(&hdr, &tag, &v, &vl) != 0 || tag != ARKTCP_SNMP_INTEGER) {
        return -1;
    }
    m->max_size = rd_int(v, vl);
    if (rd_tlv(&hdr, &tag, &v, &vl) != 0 ||
        tag != ARKTCP_SNMP_OCTET_STRING || vl < 1u) {
        return -1;
    }
    m->flags = v[0];
    if (rd_tlv(&hdr, &tag, &v, &vl) != 0 || tag != ARKTCP_SNMP_INTEGER) {
        return -1;
    }
    m->secmodel = (uint8_t)rd_int(v, vl);

    /* msgSecurityParameters：OCTET STRING 内是一个 USM SEQUENCE */
    if (rd_tlv(&inner, &tag, &v, &vl) != 0 ||
        tag != ARKTCP_SNMP_OCTET_STRING) {
        return -1;
    }
    sec.b = v;
    sec.len = vl;
    sec.pos = 0;
    if (rd_tlv(&sec, &tag, &v, &vl) != 0 || tag != 0x30u) {
        return -1;
    }
    sp.b = v;
    sp.len = vl;
    sp.pos = 0;
    if (rd_tlv(&sp, &tag, &m->engine_id, &vl) != 0 ||
        tag != ARKTCP_SNMP_OCTET_STRING || vl > ARKTCP_SNMP_ENGINE_ID_MAX) {
        return -1;
    }
    m->engine_id_len = (uint8_t)vl;
    if (rd_tlv(&sp, &tag, &v, &vl) != 0 || tag != ARKTCP_SNMP_INTEGER) {
        return -1;
    }
    m->boots = rd_int(v, vl);
    if (rd_tlv(&sp, &tag, &v, &vl) != 0 || tag != ARKTCP_SNMP_INTEGER) {
        return -1;
    }
    m->time_s = rd_int(v, vl);
    if (rd_tlv(&sp, &tag, &m->user, &vl) != 0 ||
        tag != ARKTCP_SNMP_OCTET_STRING) {
        return -1;
    }
    m->user_len = vl;
    if (rd_tlv(&sp, &tag, &v, &vl) != 0 ||
        tag != ARKTCP_SNMP_OCTET_STRING) {
        return -1;
    }
    m->auth_off = (uint16_t)(v - buf);
    m->auth_len = vl;
    if (rd_tlv(&sp, &tag, &v, &vl) != 0 ||
        tag != ARKTCP_SNMP_OCTET_STRING || vl > SNMP_USM_SALT_LEN) {
        return -1;
    }
    m->priv_len = vl;
    if (vl > 0u) {
        memcpy(m->priv, v, vl);
    }
    /* msgData */
    if (rd_tlv(&inner, &tag, &v, &vl) != 0) {
        return -1;
    }
    if (tag != 0x30u && tag != ARKTCP_SNMP_OCTET_STRING) {
        return -1;
    }
    m->scoped_tag = tag;
    m->scoped = v;
    m->scoped_len = vl;
    return 0;
}

/* 编码 ScopedPDU：contextEngineID + contextName + PDU */
static int build_scoped(uint8_t *dst, uint16_t cap, const uint8_t *ctxname,
                        uint16_t ctxlen, int32_t reqid, uint8_t nvb,
                        uint8_t pdu_tag)
{
    uint16_t lens[SNMP_MAXVBS];
    uint32_t list_len = 0;
    uint32_t pdu_body;
    uint32_t body;
    uint16_t p = 0;
    uint8_t i;

    for (i = 0; i < nvb; i++) {
        int n = enc_vb(g_scratch, sizeof(g_scratch), g_res[i].oid,
                       g_res[i].oid_len, &g_res[i].val);
        if (n < 0) {
            return 0;
        }
        lens[i] = (uint16_t)n;
        list_len += (uint32_t)n;
    }
    pdu_body = 3u * (uint32_t)SNMP_INT_TLV + 1u +
               (uint32_t)hdr_len(list_len) + list_len;
    body = (uint32_t)1 + (uint32_t)hdr_len(g_engine_id_len) +
           g_engine_id_len +
           (uint32_t)1 + (uint32_t)hdr_len(ctxlen) + ctxlen +
           (uint32_t)1 + (uint32_t)hdr_len(pdu_body) + pdu_body;
    if (1u + (uint32_t)hdr_len(body) + body > (uint32_t)cap) {
        return 0;
    }
    if (put_hdr(dst, cap, &p, 0x30u, body) != 0 ||
        put_octets(dst, cap, &p, g_engine_id, g_engine_id_len) != 0 ||
        put_octets(dst, cap, &p, ctxname, ctxlen) != 0 ||
        put_hdr(dst, cap, &p, pdu_tag, pdu_body) != 0 ||
        put_int32(dst, cap, &p, reqid) != 0 ||
        put_int32(dst, cap, &p, 0) != 0 ||
        put_int32(dst, cap, &p, 0) != 0 ||
        put_hdr(dst, cap, &p, 0x30u, list_len) != 0) {
        return 0;
    }
    for (i = 0; i < nvb; i++) {
        int n = enc_vb(&dst[p], (uint16_t)(cap - p), g_res[i].oid,
                       g_res[i].oid_len, &g_res[i].val);
        if (n < 0 || (uint16_t)n != lens[i]) {
            return 0;
        }
        p = (uint16_t)(p + (uint16_t)n);
    }
    return (int)p;
}

/* 组装并（按需）加密、认证一条 v3 报文；scoped 原地加密 */
static int build_v3_message(const snmp_v3_t *m, const uint8_t *uname,
                            uint16_t uname_len, uint8_t auth, uint8_t priv,
                            const uint8_t *auth_key, const uint8_t *priv_key,
                            uint8_t *scoped, uint16_t scoped_len)
{
    uint16_t p = 0;
    uint16_t sp = 0;
    uint16_t auth_off_sec = 0;
    uint16_t sec_start;
    uint16_t auth_off;
    uint8_t priv_salt[SNMP_USM_SALT_LEN];
    uint8_t flags;
    uint8_t data_tag;
    uint8_t zeros[SNMP_USM_AUTH_LEN];
    uint8_t digest[SNMP_USM_AUTH_LEN];
    uint32_t time_now = usm_engine_time();
    uint32_t sec_len;
    uint32_t hdr_body = 3u * (uint32_t)SNMP_INT_TLV + 3u;  /* msgID/maxSize/secModel + flags(04 01 xx) */
    uint32_t msg_body;
    uint8_t i;

    memset(zeros, 0, sizeof(zeros));
    flags = (uint8_t)((auth != 0u ? 0x01u : 0u) | (priv != 0u ? 0x02u : 0u));

    if (priv != 0u) {
        arktcp_aes_t aes;
        uint8_t iv[16];
        uint64_t s = g_priv_salt++;

        for (i = 0; i < SNMP_USM_SALT_LEN; i++) {
            priv_salt[i] = (uint8_t)(s >> (56u - 8u * i));
        }
        for (i = 0; i < 4u; i++) {
            iv[i] = (uint8_t)(g_engine_boots >> (24u - 8u * i));
            iv[4u + i] = (uint8_t)(time_now >> (24u - 8u * i));
        }
        memcpy(&iv[8], priv_salt, SNMP_USM_SALT_LEN);
        if (arktcp_aes_setkey(&aes, priv_key, 128u) != 0) {
            return 0;
        }
        usm_aes_cfb(&aes, iv, scoped, scoped_len, 1);
        data_tag = (uint8_t)ARKTCP_SNMP_OCTET_STRING;
    } else {
        data_tag = 0x30u;
    }

    /* USM 安全参数（内容，不含外层 OCTET STRING） */
    if (put_octets(g_sec_buf, sizeof(g_sec_buf), &sp, g_engine_id,
                   g_engine_id_len) != 0 ||
        put_int32(g_sec_buf, sizeof(g_sec_buf), &sp,
                  (int32_t)g_engine_boots) != 0 ||
        put_int32(g_sec_buf, sizeof(g_sec_buf), &sp, (int32_t)time_now) != 0 ||
        put_octets(g_sec_buf, sizeof(g_sec_buf), &sp, uname, uname_len) != 0) {
        return 0;
    }
    if (auth != 0u) {
        /* 值起点 = 当前偏移 + OCTET STRING 头（长度 24 < 128，恒为 2 字节） */
        auth_off_sec = (uint16_t)(sp + 2u);
    }
    if (put_octets(g_sec_buf, sizeof(g_sec_buf), &sp, zeros,
                   (uint16_t)(auth != 0u ? SNMP_USM_AUTH_LEN : 0u)) != 0 ||
        put_octets(g_sec_buf, sizeof(g_sec_buf), &sp,
                   (priv != 0u) ? priv_salt : NULL,
                   (uint16_t)(priv != 0u ? SNMP_USM_SALT_LEN : 0u)) != 0) {
        return 0;
    }
    /* 安全参数内容包一层 SEQUENCE，再作为 OCTET STRING 承载 */
    sec_len = (uint32_t)1 + (uint32_t)hdr_len(sp) + sp;

    msg_body = (uint32_t)SNMP_INT_TLV +   /* msgVersion */
               (uint32_t)1 + (uint32_t)hdr_len(hdr_body) + hdr_body +
               (uint32_t)1 + (uint32_t)hdr_len(sec_len) + sec_len +
               (uint32_t)1 + (uint32_t)hdr_len(scoped_len) + scoped_len;
    if (1u + (uint32_t)hdr_len(msg_body) + msg_body > (uint32_t)sizeof(g_out)) {
        return 0;
    }
    if (put_hdr(g_out, sizeof(g_out), &p, 0x30u, msg_body) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, 3) != 0 ||
        put_hdr(g_out, sizeof(g_out), &p, 0x30u, hdr_body) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, m->msg_id) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, 65507) != 0 ||
        put_octets(g_out, sizeof(g_out), &p, &flags, 1u) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, (int32_t)SNMP_V3_SECMODEL) != 0 ||
        put_hdr(g_out, sizeof(g_out), &p, (uint8_t)ARKTCP_SNMP_OCTET_STRING,
                sec_len) != 0 ||
        put_hdr(g_out, sizeof(g_out), &p, 0x30u, (uint32_t)sp) != 0 ||
        (uint32_t)p + sp > (uint32_t)sizeof(g_out)) {
        return 0;
    }
    memcpy(&g_out[p], g_sec_buf, sp);
    sec_start = p;
    p = (uint16_t)(p + sp);
    if (put_hdr(g_out, sizeof(g_out), &p, data_tag, scoped_len) != 0 ||
        (uint32_t)p + scoped_len > (uint32_t)sizeof(g_out)) {
        return 0;
    }
    memcpy(&g_out[p], scoped, scoped_len);
    p = (uint16_t)(p + scoped_len);

    if (auth != 0u) {
        auth_off = (uint16_t)(sec_start + auth_off_sec);
        usm_auth_digest(auth_key, g_out, p, auth_off, SNMP_USM_AUTH_LEN,
                        digest);
        memcpy(&g_out[auth_off], digest, SNMP_USM_AUTH_LEN);
    }
    return (int)p;
}

/* 发 Report：单 varbind 的 usmStats 计数器 */
static int v3_report(const snmp_v3_t *m, uint8_t stat_idx,
                     const snmp_user_t *user, uint8_t auth)
{
    int n;

    g_usm_stat[stat_idx]++;
    memset(&g_res[0], 0, sizeof(g_res[0]));
    memcpy(g_res[0].oid, OID_USM_STATS[stat_idx], 12u * sizeof(uint32_t));
    g_res[0].oid_len = 12u;
    g_res[0].val.type = ARKTCP_SNMP_COUNTER32;
    g_res[0].val.u32 = g_usm_stat[stat_idx];

    n = build_scoped(g_plain, sizeof(g_plain), NULL, 0u, m->msg_id, 1u,
                     SNMP_PDU_REPORT);
    if (n <= 0) {
        return 0;
    }
    g_stats.out_reports++;
    n = build_v3_message(m,
                         (user != NULL) ? (const uint8_t *)user->name
                                        : (const uint8_t *)"",
                         (user != NULL) ? user->name_len : 0u,
                         auth, 0u,
                         (user != NULL) ? user->auth_key : NULL, NULL,
                         g_plain, n);
    if (n > 0) {
        g_stats.out_v3++;
    }
    return n;
}

static int snmp_v3_handle(const uint8_t *buf, uint16_t len)
{
    snmp_v3_t m;
    snmp_user_t *u;
    const uint8_t *pdu;
    uint16_t pdu_len;
    uint8_t pdu_tag;
    int32_t reqid = 0;
    int nvb;
    int n;
    uint32_t now;
    uint16_t ctx_len = 0;
    uint8_t auth;

    usm_engine_ensure();
    if (v3_parse(buf, len, &m) != 0 || m.secmodel != SNMP_V3_SECMODEL) {
        g_stats.in_bad_pdu++;
        return -1;
    }
    g_stats.in_v3++;

    /* 引擎发现 / 未知引擎 */
    if (m.engine_id_len != g_engine_id_len ||
        memcmp(m.engine_id, g_engine_id, g_engine_id_len) != 0) {
        return v3_report(&m, USM_STAT_UNKNOWN_ENG, NULL, 0u);
    }
    /* priv 必须与 auth 同时使用 */
    if ((m.flags & 0x02u) != 0u && (m.flags & 0x01u) == 0u) {
        return v3_report(&m, USM_STAT_UNSUPPORTED, NULL, 0u);
    }

    u = usm_user_find(m.user, m.user_len);
    if (u == NULL) {
        g_stats.in_v3_unknown_user++;
        return v3_report(&m, USM_STAT_UNKNOWN_USR, NULL, 0u);
    }
    auth = (uint8_t)((m.flags & 0x01u) != 0u ? 1u : 0u);
    if (auth != 0u) {
        uint8_t dig[SNMP_USM_AUTH_LEN];

        if (u->auth == ARKTCP_SNMP_AUTH_NONE ||
            m.auth_len != SNMP_USM_AUTH_LEN) {
            g_stats.in_v3_auth_fail++;
            return v3_report(&m, USM_STAT_WRONG_DIG, u, 1u);
        }
        usm_auth_digest(u->auth_key, (uint8_t *)buf, len, m.auth_off,
                        m.auth_len, dig);
        if (memcmp(dig, &buf[m.auth_off], SNMP_USM_AUTH_LEN) != 0) {
            g_stats.in_v3_auth_fail++;
            return v3_report(&m, USM_STAT_WRONG_DIG, u, 1u);
        }
        now = usm_engine_time();
        if (m.boots != (int32_t)g_engine_boots ||
            m.time_s + (int32_t)SNMP_TIME_WINDOW < (int32_t)now ||
            m.time_s > (int32_t)now + (int32_t)SNMP_TIME_WINDOW) {
            g_stats.in_v3_not_in_window++;
            return v3_report(&m, USM_STAT_NOT_WINDOW, u, 1u);
        }
    }

    pdu = m.scoped;
    pdu_len = m.scoped_len;
    if ((m.flags & 0x02u) != 0u) {
        arktcp_aes_t aes;
        uint8_t iv[16];
        uint8_t i;

        if (u->priv == ARKTCP_SNMP_PRIV_NONE || m.priv_len != 8u ||
            m.scoped_tag != (uint8_t)ARKTCP_SNMP_OCTET_STRING ||
            m.scoped_len > (uint16_t)sizeof(g_plain)) {
            g_stats.in_v3_decrypt_fail++;
            return v3_report(&m, USM_STAT_DECRYPT, u, 1u);
        }
        memcpy(g_plain, m.scoped, m.scoped_len);
        for (i = 0; i < 4u; i++) {
            iv[i] = (uint8_t)(g_engine_boots >> (24u - 8u * i));
            iv[4u + i] = (uint8_t)(usm_engine_time() >> (24u - 8u * i));
        }
        memcpy(&iv[8], m.priv, SNMP_USM_SALT_LEN);
        if (arktcp_aes_setkey(&aes, u->priv_key, 128u) != 0) {
            g_stats.in_v3_decrypt_fail++;
            return -1;
        }
        usm_aes_cfb(&aes, iv, g_plain, m.scoped_len, 0);
        pdu = g_plain;
        pdu_len = m.scoped_len;
    }

    /* ScopedPDU：contextEngineID + contextName + PDU */
    {
        snmp_rd_t r;
        snmp_rd_t sp;
        uint8_t tag;
        const uint8_t *v;
        uint16_t vl;

        r.b = pdu;
        r.len = pdu_len;
        r.pos = 0;
        if (rd_tlv(&r, &tag, &v, &vl) != 0 || tag != 0x30u) {
            g_stats.in_bad_pdu++;
            return -1;
        }
        sp.b = v;
        sp.len = vl;
        sp.pos = 0;
        if (rd_tlv(&sp, &tag, &v, &vl) != 0 ||
            tag != ARKTCP_SNMP_OCTET_STRING) {
            g_stats.in_bad_pdu++;
            return -1;
        }
        if (rd_tlv(&sp, &tag, &v, &vl) != 0 ||
            tag != ARKTCP_SNMP_OCTET_STRING) {
            g_stats.in_bad_pdu++;
            return -1;
        }
        ctx_len = (uint16_t)((vl > sizeof(g_ctx_name)) ? sizeof(g_ctx_name)
                                                       : vl);
        memcpy(g_ctx_name, v, ctx_len);
        if (rd_tlv(&sp, &pdu_tag, &pdu, &pdu_len) != 0) {
            g_stats.in_bad_pdu++;
            return -1;
        }
    }

    nvb = pdu_dispatch(pdu_tag, pdu, pdu_len, &reqid);
    if (nvb < 0) {
        return -1;
    }
    n = build_scoped(g_plain, sizeof(g_plain), g_ctx_name, ctx_len, reqid,
                     (uint8_t)nvb, SNMP_PDU_RESPONSE);
    if (n <= 0) {
        g_stats.out_too_big++;
        return 0;
    }
    n = build_v3_message(&m, (const uint8_t *)u->name, u->name_len,
                         (uint8_t)(auth != 0u ? u->auth : 0u),
                         (uint8_t)((m.flags & 0x02u) != 0u ? u->priv : 0u),
                         u->auth_key, u->priv_key, g_plain, (uint16_t)n);
    if (n > 0) {
        g_stats.out_v3++;
    }
    return n;
}

arktcp_err_t arktcp_snmp_add_user(const char *name, uint8_t auth_proto,
                                  const char *auth_pass, uint8_t priv_proto,
                                  const char *priv_pass)
{
    snmp_user_t *u = NULL;
    uint16_t nlen;
    uint16_t alen;
    uint16_t plen;
    uint8_t i;

    if (name == NULL || auth_proto > ARKTCP_SNMP_AUTH_SHA256 ||
        priv_proto > ARKTCP_SNMP_PRIV_AES128) {
        return ARKTCP_ERR_VAL;
    }
    if (priv_proto != ARKTCP_SNMP_PRIV_NONE && auth_proto == ARKTCP_SNMP_AUTH_NONE) {
        return ARKTCP_ERR_VAL;
    }
    nlen = (uint16_t)strlen(name);
    if (nlen == 0u || nlen > ARKTCP_CFG_SNMP_USER_MAX) {
        return ARKTCP_ERR_VAL;
    }
    alen = (auth_pass != NULL) ? (uint16_t)strlen(auth_pass) : 0u;
    plen = (priv_pass != NULL) ? (uint16_t)strlen(priv_pass) : 0u;
    if (auth_proto != ARKTCP_SNMP_AUTH_NONE &&
        (alen < 8u || alen > ARKTCP_CFG_SNMP_PASS_MAX)) {
        return ARKTCP_ERR_VAL;
    }
    if (priv_proto != ARKTCP_SNMP_PRIV_NONE &&
        (plen < 8u || plen > ARKTCP_CFG_SNMP_PASS_MAX)) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_SNMP_USERS; i++) {
        if (g_users[i].used != 0u && g_users[i].name_len == (uint8_t)nlen &&
            memcmp(g_users[i].name, name, nlen) == 0) {
            u = &g_users[i];
            break;
        }
        if (u == NULL && g_users[i].used == 0u) {
            u = &g_users[i];
        }
    }
    if (u == NULL) {
        return ARKTCP_ERR_FULL;
    }
    memset(u, 0, sizeof(*u));
    u->used = 1u;
    u->auth = auth_proto;
    u->priv = priv_proto;
    u->name_len = (uint8_t)nlen;
    memcpy(u->name, name, nlen);
    if (alen > 0u) {
        memcpy(u->apass, auth_pass, alen);
    }
    if (plen > 0u) {
        memcpy(u->ppass, priv_pass, plen);
    }
    usm_engine_ensure();
    usm_users_relocalize();
    return ARKTCP_ERR_OK;
}

void arktcp_snmp_clear_users(void)
{
    memset(g_users, 0, sizeof(g_users));
}

arktcp_err_t arktcp_snmp_set_engine_id(const uint8_t *id, uint8_t len)
{
    if (id == NULL || len < 5u || len > ARKTCP_SNMP_ENGINE_ID_MAX) {
        return ARKTCP_ERR_VAL;
    }
    memcpy(g_engine_id, id, len);
    g_engine_id_len = len;
    g_engine_ready = 1u;
    g_engine_explicit = 1u;
    usm_users_relocalize();
    return ARKTCP_ERR_OK;
}

const uint8_t *arktcp_snmp_engine_id(uint8_t *len)
{
    usm_engine_ensure();
    if (len != NULL) {
        *len = g_engine_id_len;
    }
    return g_engine_id;
}

void arktcp_snmp_set_engine_boots(uint32_t boots)
{
    g_engine_boots = boots;
}

uint32_t arktcp_snmp_engine_boots(void)
{
    return g_engine_boots;
}

uint32_t arktcp_snmp_engine_time(void)
{
    return usm_engine_time();
}

/* 编码 v3 Trap 的 ScopedPDU 内容（PDU 0xA7） */
static int build_trap_scoped(uint8_t *dst, uint16_t cap, int32_t reqid,
                             const uint32_t *trap_oid, uint8_t trap_oid_len,
                             const arktcp_snmp_vb_t *vbs, uint8_t nvbs)
{
    static const uint32_t oid_uptime[] = { 1u,3u,6u,1u,2u,1u,1u,3u,0u };
    static const uint32_t oid_trapid[] = { 1u,3u,6u,1u,6u,3u,1u,1u,4u,1u,0u };
    uint16_t lens[2u + 16u];
    uint32_t list_len = 0;
    uint32_t pdu_body;
    uint32_t body;
    uint16_t p = 0;
    uint8_t total = (uint8_t)(2u + nvbs);
    uint8_t i;
    arktcp_snmp_value_t v;

    if (nvbs > 16u) {
        return 0;
    }
    memset(&v, 0, sizeof(v));
    v.type = ARKTCP_SNMP_TIMETICKS;
    v.u32 = sys_uptime_ticks();
    {
        int n = enc_vb(g_scratch, sizeof(g_scratch), oid_uptime, 9u, &v);
        if (n < 0) {
            return 0;
        }
        lens[0] = (uint16_t)n;
        list_len += (uint32_t)n;
    }
    memset(&v, 0, sizeof(v));
    v.type = ARKTCP_SNMP_OID;
    v.oid = trap_oid;
    v.oid_len = trap_oid_len;
    {
        int n = enc_vb(g_scratch, sizeof(g_scratch), oid_trapid, 11u, &v);
        if (n < 0) {
            return 0;
        }
        lens[1] = (uint16_t)n;
        list_len += (uint32_t)n;
    }
    for (i = 0; i < nvbs; i++) {
        int n = enc_vb(g_scratch, sizeof(g_scratch), vbs[i].oid,
                       vbs[i].oid_len, &vbs[i].value);
        if (n < 0) {
            return 0;
        }
        lens[2u + i] = (uint16_t)n;
        list_len += (uint32_t)n;
    }
    pdu_body = 3u * (uint32_t)SNMP_INT_TLV + 1u +
               (uint32_t)hdr_len(list_len) + list_len;
    body = (uint32_t)1 + (uint32_t)hdr_len(g_engine_id_len) +
           g_engine_id_len + 2u +
           (uint32_t)1 + (uint32_t)hdr_len(pdu_body) + pdu_body;
    if (1u + (uint32_t)hdr_len(body) + body > (uint32_t)cap) {
        return 0;
    }
    if (put_hdr(dst, cap, &p, 0x30u, body) != 0 ||
        put_octets(dst, cap, &p, g_engine_id, g_engine_id_len) != 0 ||
        put_octets(dst, cap, &p, NULL, 0u) != 0 ||
        put_hdr(dst, cap, &p, SNMP_PDU_TRAPV2, pdu_body) != 0 ||
        put_int32(dst, cap, &p, reqid) != 0 ||
        put_int32(dst, cap, &p, 0) != 0 ||
        put_int32(dst, cap, &p, 0) != 0 ||
        put_hdr(dst, cap, &p, 0x30u, list_len) != 0) {
        return 0;
    }
    for (i = 0; i < total; i++) {
        int n;

        if (i == 0u) {
            memset(&v, 0, sizeof(v));
            v.type = ARKTCP_SNMP_TIMETICKS;
            v.u32 = sys_uptime_ticks();
            n = enc_vb(&dst[p], (uint16_t)(cap - p), oid_uptime, 9u, &v);
        } else if (i == 1u) {
            memset(&v, 0, sizeof(v));
            v.type = ARKTCP_SNMP_OID;
            v.oid = trap_oid;
            v.oid_len = trap_oid_len;
            n = enc_vb(&dst[p], (uint16_t)(cap - p), oid_trapid, 11u, &v);
        } else {
            n = enc_vb(&dst[p], (uint16_t)(cap - p), vbs[i - 2u].oid,
                       vbs[i - 2u].oid_len, &vbs[i - 2u].value);
        }
        if (n < 0 || (uint16_t)n != lens[i]) {
            return 0;
        }
        p = (uint16_t)(p + (uint16_t)n);
    }
    return (int)p;
}

arktcp_err_t arktcp_snmp_send_trap_v3(const arktcp_ip4_addr_t *dst,
                                      uint16_t port, const char *user,
                                      const uint32_t *trap_oid,
                                      uint8_t trap_oid_len,
                                      const arktcp_snmp_vb_t *vbs,
                                      uint8_t nvbs)
{
    snmp_v3_t m;
    snmp_user_t *u = NULL;
    uint8_t auth = 0u;
    uint8_t priv = 0u;
    int n;
    arktcp_pbuf_t *pb;

    if (dst == NULL || trap_oid == NULL || trap_oid_len == 0u) {
        return ARKTCP_ERR_VAL;
    }
    usm_engine_ensure();
    if (user != NULL) {
        u = usm_user_find((const uint8_t *)user, (uint16_t)strlen(user));
        if (u != NULL) {
            auth = (uint8_t)((u->auth != ARKTCP_SNMP_AUTH_NONE) ? 1u : 0u);
            priv = (uint8_t)((u->priv != ARKTCP_SNMP_PRIV_NONE) ? 1u : 0u);
        }
    }
    memset(&m, 0, sizeof(m));
    m.msg_id = g_reqid;
    m.max_size = 65507;
    n = build_trap_scoped(g_plain, sizeof(g_plain), g_reqid, trap_oid,
                          trap_oid_len, vbs, nvbs);
    if (n <= 0) {
        return ARKTCP_ERR_MEM;
    }
    n = build_v3_message(&m, (u != NULL) ? (const uint8_t *)u->name
                                         : (const uint8_t *)"",
                         (u != NULL) ? u->name_len : 0u, auth, priv,
                         (u != NULL) ? u->auth_key : NULL,
                         (u != NULL) ? u->priv_key : NULL,
                         g_plain, (uint16_t)n);
    if (n <= 0) {
        return ARKTCP_ERR_MEM;
    }
    if (g_trap_pcb == NULL) {
        g_trap_pcb = arktcp_udp_new();
        if (g_trap_pcb == NULL) {
            return ARKTCP_ERR_MEM;
        }
    }
    pb = arktcp_pbuf_alloc_ram((uint16_t)n);
    if (pb == NULL) {
        return ARKTCP_ERR_MEM;
    }
    memcpy(pb->payload, g_out, (size_t)n);
    pb->len = (uint16_t)n;
    pb->tot_len = (uint16_t)n;
    if (arktcp_udp_connect(g_trap_pcb, dst, port) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(pb);
        return ARKTCP_ERR_VAL;
    }
    {
        arktcp_err_t err = arktcp_udp_send(g_trap_pcb, pb->payload,
                                           pb->tot_len);

        arktcp_pbuf_free(pb);
        if (err == ARKTCP_ERR_OK) {
            g_reqid++;
            g_stats.out_traps++;
            g_stats.out_v3++;
        }
        return err;
    }
}

#else /* ARKTCP_CFG_SNMP_USERS == 0：v3 关闭，保留 API 桩 */

arktcp_err_t arktcp_snmp_add_user(const char *name, uint8_t auth_proto,
                                  const char *auth_pass, uint8_t priv_proto,
                                  const char *priv_pass)
{
    ARKTCP_UNUSED(name);
    ARKTCP_UNUSED(auth_proto);
    ARKTCP_UNUSED(auth_pass);
    ARKTCP_UNUSED(priv_proto);
    ARKTCP_UNUSED(priv_pass);
    return ARKTCP_ERR_IF;
}

void arktcp_snmp_clear_users(void)
{
}

arktcp_err_t arktcp_snmp_set_engine_id(const uint8_t *id, uint8_t len)
{
    ARKTCP_UNUSED(id);
    ARKTCP_UNUSED(len);
    return ARKTCP_ERR_IF;
}

const uint8_t *arktcp_snmp_engine_id(uint8_t *len)
{
    if (len != NULL) {
        *len = 0u;
    }
    return NULL;
}

void arktcp_snmp_set_engine_boots(uint32_t boots)
{
    ARKTCP_UNUSED(boots);
}

uint32_t arktcp_snmp_engine_boots(void)
{
    return 0u;
}

uint32_t arktcp_snmp_engine_time(void)
{
    return 0u;
}

arktcp_err_t arktcp_snmp_send_trap_v3(const arktcp_ip4_addr_t *dst,
                                      uint16_t port, const char *user,
                                      const uint32_t *trap_oid,
                                      uint8_t trap_oid_len,
                                      const arktcp_snmp_vb_t *vbs,
                                      uint8_t nvbs)
{
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(port);
    ARKTCP_UNUSED(user);
    ARKTCP_UNUSED(trap_oid);
    ARKTCP_UNUSED(trap_oid_len);
    ARKTCP_UNUSED(vbs);
    ARKTCP_UNUSED(nvbs);
    return ARKTCP_ERR_IF;
}

#endif /* ARKTCP_CFG_SNMP_USERS */
/* 返回 >0：响应长度；0：tooBig；-1：丢弃 */
static int handle_request(const uint8_t *buf, uint16_t len)
{
    snmp_rd_t r;
    snmp_rd_t inner;
    uint8_t tag;
    const uint8_t *v;
    uint16_t vl;
    int32_t version;
    const uint8_t *comm;
    uint16_t commlen;
    uint8_t pdu_tag;
    const uint8_t *pdu;
    uint16_t pdu_len;
    int32_t reqid = 0;
    int nvb;

    r.b = buf;
    r.len = len;
    r.pos = 0;

    if (rd_tlv(&r, &tag, &v, &vl) != 0 || tag != 0x30u) {
        g_stats.in_bad_pdu++;
        return -1;
    }
    inner.b = v;
    inner.len = vl;
    inner.pos = 0;
    if (rd_tlv(&inner, &tag, &v, &vl) != 0 || tag != ARKTCP_SNMP_INTEGER) {
        g_stats.in_bad_pdu++;
        return -1;
    }
    version = rd_int(v, vl);
    if (version == 3) {
#if ARKTCP_CFG_SNMP_USERS > 0
        return snmp_v3_handle(buf, len);
#else
        g_stats.in_bad_version++;
        return -1;
#endif
    }
    if (version != 1) {
        g_stats.in_bad_version++;
        return -1;
    }
    if (rd_tlv(&inner, &tag, &comm, &commlen) != 0 ||
        tag != ARKTCP_SNMP_OCTET_STRING) {
        g_stats.in_bad_pdu++;
        return -1;
    }
    if (commlen != (uint16_t)strlen(g_community) ||
        memcmp(comm, g_community, commlen) != 0) {
        g_stats.in_bad_community++;
        return -1;
    }
    if (rd_tlv(&inner, &pdu_tag, &pdu, &pdu_len) != 0) {
        g_stats.in_bad_pdu++;
        return -1;
    }
    nvb = pdu_dispatch(pdu_tag, pdu, pdu_len, &reqid);
    if (nvb < 0) {
        return -1;
    }
    return build_response(reqid, (uint8_t)nvb);
}

/* ---------------------------------------------------------------- */
/* 收包                                                              */
/* ---------------------------------------------------------------- */
static void snmp_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                      const arktcp_ip4_addr_t *addr, uint16_t port)
{
    uint16_t len;
    int n;
    arktcp_pbuf_t *q;

    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(pcb);
    if (p == NULL) {
        return;
    }
    g_stats.in_pkts++;
    len = p->tot_len;
    if (len > (uint16_t)sizeof(g_in) || len > p->len) {
        g_stats.in_bad_pdu++;
        arktcp_pbuf_free(p);
        return;
    }
    memcpy(g_in, p->payload, len);
    arktcp_pbuf_free(p);

    n = handle_request(g_in, len);
    if (n <= 0) {
        if (n == 0) {
            g_stats.out_too_big++;
        }
        return;
    }
    q = arktcp_pbuf_alloc_ram((uint16_t)n);
    if (q == NULL) {
        return;
    }
    memcpy(q->payload, g_out, (size_t)n);
    q->len = (uint16_t)n;
    q->tot_len = (uint16_t)n;
    if (arktcp_udp_sendto(g_pcb, q, addr, port) == ARKTCP_ERR_OK) {
        g_stats.out_pkts++;
    }
}

/* ---------------------------------------------------------------- */
/* 生命周期                                                          */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_snmp_set_community(const char *community)
{
    uint16_t n;

    if (community == NULL) {
        return ARKTCP_ERR_VAL;
    }
    n = (uint16_t)strlen(community);
    if (n > ARKTCP_CFG_SNMP_COMMUNITY_MAX) {
        n = ARKTCP_CFG_SNMP_COMMUNITY_MAX;
    }
    memcpy(g_community, community, n);
    g_community[n] = '\0';
    return ARKTCP_ERR_OK;
}

const char *arktcp_snmp_community(void)
{
    return g_community;
}

arktcp_err_t arktcp_snmp_init(void)
{
    g_builtin_objs = 0u;
    g_builtin_subs = 0u;
    memset(g_obj, 0, sizeof(g_obj));
    memset(g_sub, 0, sizeof(g_sub));
    memset(&g_stats, 0, sizeof(g_stats));
    g_obj_used = 0u;
    g_sub_used = 0u;
    g_pcb = NULL;
    g_trap_pcb = NULL;
    g_reqid = 1;
#if ARKTCP_CFG_SNMP_USERS > 0
    memset(g_usm_stat, 0, sizeof(g_usm_stat));
    if (g_engine_explicit == 0u) {
        g_engine_ready = 0u;
        g_engine_id_len = 0u;
    }
#endif
    (void)arktcp_snmp_set_community(ARKTCP_CFG_SNMP_COMMUNITY);
    register_builtin();
    return ARKTCP_ERR_OK;
}

void arktcp_snmp_set_sysdescr(const char *s)
{
    g_sysdescr = (s != NULL) ? s : "";
}

void arktcp_snmp_set_syscontact(const char *s)
{
    g_syscontact = (s != NULL) ? s : "";
}

void arktcp_snmp_set_sysname(const char *s)
{
    g_sysname = (s != NULL) ? s : "";
}

void arktcp_snmp_set_syslocation(const char *s)
{
    g_syslocation = (s != NULL) ? s : "";
}

arktcp_err_t arktcp_snmp_start(void)
{
    arktcp_err_t err;

    if (g_pcb != NULL) {
        return ARKTCP_ERR_OK;
    }
    g_pcb = arktcp_udp_new();
    if (g_pcb == NULL) {
        return ARKTCP_ERR_MEM;
    }
    arktcp_udp_recv(g_pcb, snmp_recv, NULL);
    err = arktcp_udp_bind(g_pcb, NULL, ARKTCP_SNMP_PORT);
    if (err != ARKTCP_ERR_OK) {
        arktcp_udp_remove(g_pcb);
        g_pcb = NULL;
        return err;
    }
    return ARKTCP_ERR_OK;
}

void arktcp_snmp_stop(void)
{
    if (g_pcb != NULL) {
        arktcp_udp_remove(g_pcb);
        g_pcb = NULL;
    }
}

int arktcp_snmp_running(void)
{
    return (g_pcb != NULL) ? 1 : 0;
}

const arktcp_snmp_stats_t *arktcp_snmp_stats(void)
{
    return &g_stats;
}

void arktcp_snmp_reset_stats(void)
{
    memset(&g_stats, 0, sizeof(g_stats));
}

/* ---------------------------------------------------------------- */
/* Trap 发送                                                         */
/* ---------------------------------------------------------------- */
static const uint32_t OID_TRAP_UPTIME[] = { 1u, 3u, 6u, 1u, 2u, 1u, 1u, 3u, 0u };
static const uint32_t OID_TRAP_ID[] = { 1u, 3u, 6u, 1u, 6u, 3u, 1u, 1u, 4u, 1u, 0u };

arktcp_err_t arktcp_snmp_send_trap(const arktcp_ip4_addr_t *dst,
                                   uint16_t port, const uint32_t *trap_oid,
                                   uint8_t trap_oid_len,
                                   const arktcp_snmp_vb_t *vbs, uint8_t nvbs)
{
    uint32_t list_len = 0;
    uint16_t lens[2u + 16u];
    uint16_t clen = (uint16_t)strlen(g_community);
    uint32_t pdu_body;
    uint32_t msg_body;
    uint16_t p = 0;
    uint8_t i;
    uint8_t total_vbs;
    arktcp_snmp_value_t v;
    arktcp_pbuf_t *pb;

    if (dst == NULL || trap_oid == NULL || trap_oid_len == 0u ||
        nvbs > 16u) {
        return ARKTCP_ERR_VAL;
    }
    total_vbs = (uint8_t)(2u + nvbs);

    /* sysUpTime.0 */
    memset(&v, 0, sizeof(v));
    v.type = ARKTCP_SNMP_TIMETICKS;
    v.u32 = sys_uptime_ticks();
    {
        int n = enc_vb(g_scratch, sizeof(g_scratch), OID_TRAP_UPTIME, 9u, &v);
        if (n < 0) {
            return ARKTCP_ERR_MEM;
        }
        lens[0] = (uint16_t)n;
        list_len += (uint32_t)n;
    }
    /* snmpTrapOID.0 */
    memset(&v, 0, sizeof(v));
    v.type = ARKTCP_SNMP_OID;
    v.oid = trap_oid;
    v.oid_len = trap_oid_len;
    {
        int n = enc_vb(g_scratch, sizeof(g_scratch), OID_TRAP_ID, 11u, &v);
        if (n < 0) {
            return ARKTCP_ERR_MEM;
        }
        lens[1] = (uint16_t)n;
        list_len += (uint32_t)n;
    }
    for (i = 0; i < nvbs; i++) {
        int n = enc_vb(g_scratch, sizeof(g_scratch), vbs[i].oid,
                       vbs[i].oid_len, &vbs[i].value);
        if (n < 0) {
            return ARKTCP_ERR_MEM;
        }
        lens[2u + i] = (uint16_t)n;
        list_len += (uint32_t)n;
    }

    pdu_body = 3u * (uint32_t)SNMP_INT_TLV + 1u +
               (uint32_t)hdr_len(list_len) + list_len;
    msg_body = (uint32_t)SNMP_INT_TLV + 1u + (uint32_t)hdr_len(clen) + clen +
               1u + (uint32_t)hdr_len(pdu_body) + pdu_body;
    if (1u + (uint32_t)hdr_len(msg_body) + msg_body > (uint32_t)sizeof(g_out)) {
        return ARKTCP_ERR_MEM;
    }
    if (put_hdr(g_out, sizeof(g_out), &p, 0x30u, msg_body) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, 1) != 0 ||
        put_octets(g_out, sizeof(g_out), &p, (const uint8_t *)g_community,
                   clen) != 0 ||
        put_hdr(g_out, sizeof(g_out), &p, SNMP_PDU_TRAPV2, pdu_body) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, g_reqid) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, 0) != 0 ||
        put_int32(g_out, sizeof(g_out), &p, 0) != 0 ||
        put_hdr(g_out, sizeof(g_out), &p, 0x30u, list_len) != 0) {
        return ARKTCP_ERR_MEM;
    }
    for (i = 0; i < total_vbs; i++) {
        int n;
        if (i == 0u) {
            memset(&v, 0, sizeof(v));
            v.type = ARKTCP_SNMP_TIMETICKS;
            v.u32 = sys_uptime_ticks();
            n = enc_vb(&g_out[p], (uint16_t)(sizeof(g_out) - p),
                       OID_TRAP_UPTIME, 9u, &v);
        } else if (i == 1u) {
            memset(&v, 0, sizeof(v));
            v.type = ARKTCP_SNMP_OID;
            v.oid = trap_oid;
            v.oid_len = trap_oid_len;
            n = enc_vb(&g_out[p], (uint16_t)(sizeof(g_out) - p), OID_TRAP_ID,
                       11u, &v);
        } else {
            n = enc_vb(&g_out[p], (uint16_t)(sizeof(g_out) - p),
                       vbs[i - 2u].oid, vbs[i - 2u].oid_len,
                       &vbs[i - 2u].value);
        }
        if (n < 0 || (uint16_t)n != lens[i]) {
            return ARKTCP_ERR_MEM;
        }
        p = (uint16_t)(p + (uint16_t)n);
    }
    if (p != (uint16_t)(1u + (uint32_t)hdr_len(msg_body) + msg_body)) {
        return ARKTCP_ERR_MEM;
    }

    if (g_trap_pcb == NULL) {
        g_trap_pcb = arktcp_udp_new();
        if (g_trap_pcb == NULL) {
            return ARKTCP_ERR_MEM;
        }
    }
    pb = arktcp_pbuf_alloc_ram(p);
    if (pb == NULL) {
        return ARKTCP_ERR_MEM;
    }
    memcpy(pb->payload, g_out, p);
    pb->len = p;
    pb->tot_len = p;
    if (arktcp_udp_connect(g_trap_pcb, dst, port) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(pb);
        return ARKTCP_ERR_VAL;
    }
    {
        arktcp_err_t err = arktcp_udp_send(g_trap_pcb, pb->payload, p);
        arktcp_pbuf_free(pb);
        if (err == ARKTCP_ERR_OK) {
            g_reqid++;
            g_stats.out_traps++;
        }
        return err;
    }
}

#else /* !ARKTCP_CFG_SNMP */

arktcp_err_t arktcp_snmp_init(void)
{
    return ARKTCP_ERR_OK;
}

#endif /* ARKTCP_CFG_SNMP */

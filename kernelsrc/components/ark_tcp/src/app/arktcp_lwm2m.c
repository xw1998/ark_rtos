/**
* @file arktcp_lwm2m.c
* @brief OMA LwM2M 1.0/1.1 客户端（承载于内置 CoAP）。
*/
#include "arktcp/arktcp_cfg.h"

#if ARKTCP_CFG_LWM2M && ARKTCP_CFG_COAP

#include "arktcp/arktcp_lwm2m.h"
#include "arktcp/arktcp_coap.h"
#if ARKTCP_CFG_COAPS && ARKTCP_CFG_TLS
#include "arktcp/arktcp_coaps.h"
#endif

#include <string.h>

/* ---------------------------------------------------------------- */
/* 内部状态                                                          */
/* ---------------------------------------------------------------- */

typedef struct {
    uint8_t inited;
    uint8_t running;
    uint8_t coap_owned;
    arktcp_ip4_addr_t server;
    uint16_t sport;
    uint16_t lport;
    char endpoint[ARKTCP_CFG_LWM2M_ENDPOINT_MAX];
    char location[ARKTCP_CFG_LWM2M_LOCATION_MAX];
    char sec_uri[48];
    uint32_t lifetime_s;
    uint8_t binding;
    arktcp_lwm2m_state_t state;
    uint32_t next_ms;
    uint32_t now_ms;
    arktcp_coap_client_req_t *cur;
    struct arktcp_coaps *coaps;     /**< secure 模式下的 coaps 会话 */
    uint8_t tx_id;                  /**< secure 模式的 CoAP 传输 id */
    uint8_t secure;
    const char *mfr;
    const char *mdl;
    const char *ser;
    const char *fw;
    arktcp_lwm2m_obj_t objs[ARKTCP_CFG_LWM2M_OBJECTS];
    uint8_t nobj;
    arktcp_lwm2m_stats_t st;
    uint8_t rb[ARKTCP_CFG_LWM2M_PAYLOAD];
    char sbuf[ARKTCP_CFG_LWM2M_LINK_BUF];
    /* Bootstrap / Security 对象运行时值 */
    arktcp_ip4_addr_t bsserver;
    uint16_t bsport;
    uint8_t bs_active;
    uint8_t bs_finish_pending;
    uint32_t bs_deadline;
    uint8_t sec_dirty;
    uint8_t sec_mode;
    uint8_t sec_boot;
    uint16_t sec_short_id;
} lwm2m_g_t;

static lwm2m_g_t g;

/* ---------------------------------------------------------------- */
/* 文本小工具                                                        */
/* ---------------------------------------------------------------- */

static uint16_t sb_app(char *b, uint16_t cap, uint16_t off, const char *s)
{
    while (*s != '\0' && (uint16_t)(off + 1u) < cap) {
        b[off++] = *s++;
    }
    b[off] = '\0';
    return off;
}

static uint16_t sb_app_u(char *b, uint16_t cap, uint16_t off, uint32_t v)
{
    char t[11];
    uint8_t n = 0;

    if (v == 0u) {
        t[n++] = '0';
    } else {
        while (v != 0u && n < sizeof(t)) {
            t[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0u && (uint16_t)(off + 1u) < cap) {
        b[off++] = t[--n];
    }
    b[off] = '\0';
    return off;
}

static int parse_obj_path(const char *path, uint16_t *ids, int *level)
{
    int n = 0;
    uint32_t acc = 0;
    int in_num = 0;
    const char *p = path;

    if (path == NULL || *path == '\0') {
        return -1;
    }
    for (;;) {
        char c = *p;
        if (c >= '0' && c <= '9') {
            acc = acc * 10u + (uint32_t)(c - '0');
            if (acc > 0xFFFFu) {
                return -1;
            }
            in_num = 1;
        } else if (c == '/' || c == '\0') {
            if (!in_num) {
                return -1;
            }
            if (n >= 3) {
                return -1;
            }
            ids[n++] = (uint16_t)acc;
            acc = 0;
            in_num = 0;
            if (c == '\0') {
                break;
            }
        } else {
            return -1;             /* 非数字路径（如 rd/xxx）不属于 DM */
        }
        p++;
    }
    *level = n;
    return 0;
}

static arktcp_lwm2m_obj_t *find_obj(uint16_t obj_id)
{
    uint8_t i;

    for (i = 0; i < g.nobj; i++) {
        if (g.objs[i].obj_id == obj_id) {
            return &g.objs[i];
        }
    }
    return NULL;
}

static int res_present(const arktcp_lwm2m_obj_t *o, uint16_t res)
{
    if (res >= 64u) {
        return 0;
    }
    return (int)((o->res_mask >> res) & 1u);
}

/* ---------------------------------------------------------------- */
/* 内置对象（Security / Server / Device）                             */
/* ---------------------------------------------------------------- */

static uint16_t put_str(uint8_t *out, uint16_t cap, uint16_t *len,
                        const char *s)
{
    uint16_t n = 0;

    while (s[n] != '\0' && (uint16_t)(n + 1u) < cap) {
        out[n] = (uint8_t)s[n];
        n++;
    }
    *len = n;
    return n;
}

static uint16_t put_u32(uint8_t *out, uint16_t cap, uint16_t *len, uint32_t v)
{
    char t[11];
    uint16_t off = 0;
    uint8_t n = 0;

    if (v == 0u) {
        t[n++] = '0';
    } else {
        while (v != 0u && n < sizeof(t)) {
            t[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n > 0u && (uint16_t)(off + 1u) < cap) {
        out[off++] = (uint8_t)t[--n];
    }
    *len = off;
    return off;
}

static int parse_u32(const uint8_t *in, uint16_t in_len, uint32_t *out)
{
    uint32_t v = 0;
    uint16_t i;

    if (in_len == 0u || in_len > 10u) {   /* >10 位必然溢出 uint32 */
        return -1;
    }
    for (i = 0; i < in_len; i++) {
        if (in[i] < '0' || in[i] > '9') {
            return -1;
        }
        v = v * 10u + (uint32_t)(in[i] - '0');
    }
    *out = v;
    return 0;
}

static const char *str_or(const char *s, const char *d)
{
    return (s != NULL && *s != '\0') ? s : d;
}

static int security_handler(uint16_t obj, uint16_t inst, uint16_t res,
                            uint8_t op, const uint8_t *in, uint16_t in_len,
                            uint8_t *out, uint16_t out_cap, uint16_t *out_len,
                            uint8_t *out_fmt, void *arg)
{
    ARKTCP_UNUSED(obj);
    ARKTCP_UNUSED(inst);
    ARKTCP_UNUSED(arg);

    if (op == ARKTCP_LWM2M_OP_WRITE) {
        uint32_t v = 0;

        /* Security 对象只在 Bootstrap 引导阶段可写 */
        if (g.bs_active == 0u) {
            return -1;
        }
        switch (res) {
        case 0u:                    /* LwM2M Server URI */
            if (in_len == 0u || in_len >= sizeof(g.sec_uri)) {
                return -1;
            }
            memcpy(g.sec_uri, in, in_len);
            g.sec_uri[in_len] = '\0';
            g.sec_dirty = 1u;
            return 0;
        case 1u:                    /* Bootstrap-Server */
            if (parse_u32(in, in_len, &v) != 0 || v > 1u) {
                return -1;
            }
            g.sec_boot = (uint8_t)v;
            return 0;
        case 2u:                    /* Security Mode */
            if (parse_u32(in, in_len, &v) != 0 || v > 3u) {
                return -1;
            }
            g.sec_mode = (uint8_t)v;
            return 0;
        case 10u:                   /* Short Server ID */
            if (parse_u32(in, in_len, &v) != 0 || v == 0u || v > 0xFFFFu) {
                return -1;
            }
            g.sec_short_id = (uint16_t)v;
            return 0;
        default:
            return -1;
        }
    }
    if (op != ARKTCP_LWM2M_OP_READ) {
        return -1;
    }
    *out_fmt = ARKTCP_LWM2M_CT_TEXT;
    switch (res) {
    case 0u:                        /* LwM2M Server URI */
        put_str(out, out_cap, out_len, g.sec_uri);
        return 0;
    case 1u:                        /* Bootstrap-Server */
        put_u32(out, out_cap, out_len, (uint32_t)g.sec_boot);
        return 0;
    case 2u:                        /* Security Mode: NoSec */
        put_u32(out, out_cap, out_len, (uint32_t)g.sec_mode);
        return 0;
    case 10u:                       /* Short Server ID */
        put_u32(out, out_cap, out_len, (uint32_t)g.sec_short_id);
        return 0;
    default:
        return -1;
    }
}

static int server_handler(uint16_t obj, uint16_t inst, uint16_t res,
                          uint8_t op, const uint8_t *in, uint16_t in_len,
                          uint8_t *out, uint16_t out_cap, uint16_t *out_len,
                          uint8_t *out_fmt, void *arg)
{
    ARKTCP_UNUSED(obj);
    ARKTCP_UNUSED(inst);
    ARKTCP_UNUSED(arg);

    if (op == ARKTCP_LWM2M_OP_EXEC && res == 8u) {
        (void)arktcp_lwm2m_update();   /* Registration Update Trigger */
        return 0;
    }
    if (op == ARKTCP_LWM2M_OP_WRITE) {
        uint32_t v = 0;

        if (res == 1u) {               /* Lifetime */
            if (parse_u32(in, in_len, &v) == 0 && v != 0u) {
                arktcp_lwm2m_set_lifetime(v);
                return 0;
            }
            return -1;
        }
        if (res == 0u) {               /* Short Server ID */
            if (parse_u32(in, in_len, &v) != 0 || v == 0u || v > 0xFFFFu) {
                return -1;
            }
            g.sec_short_id = (uint16_t)v;
            return 0;
        }
        if (res == 7u) {               /* Binding */
            if (in_len != 1u) {
                return -1;
            }
            g.binding = in[0];
            return 0;
        }
        if (res == 6u) {               /* Notification Storing */
            return (parse_u32(in, in_len, &v) == 0 && v <= 1u) ? 0 : -1;
        }
        return 0;                      /* 其它可写资源静默接受 */
    }
    if (op != ARKTCP_LWM2M_OP_READ) {
        return -1;
    }
    *out_fmt = ARKTCP_LWM2M_CT_TEXT;
    switch (res) {
    case 0u:                        /* Short Server ID */
        put_u32(out, out_cap, out_len, 1u);
        return 0;
    case 1u:                        /* Lifetime */
        put_u32(out, out_cap, out_len, g.lifetime_s);
        return 0;
    case 6u:                        /* Notification Storing */
        put_u32(out, out_cap, out_len, 1u);
        return 0;
    case 7u: {                      /* Binding */
        char bs[2];
        bs[0] = (g.binding != 0u) ? (char)g.binding : 'U';
        bs[1] = '\0';
        put_str(out, out_cap, out_len, bs);
        return 0;
    }
    default:
        return -1;
    }
}

static int device_handler(uint16_t obj, uint16_t inst, uint16_t res,
                          uint8_t op, const uint8_t *in, uint16_t in_len,
                          uint8_t *out, uint16_t out_cap, uint16_t *out_len,
                          uint8_t *out_fmt, void *arg)
{
    ARKTCP_UNUSED(obj);
    ARKTCP_UNUSED(inst);
    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(in);
    ARKTCP_UNUSED(in_len);

    if (op == ARKTCP_LWM2M_OP_EXEC && res == 4u) {
        return 0;                      /* Reboot：由平台实现，栈内视为成功 */
    }
    if (op != ARKTCP_LWM2M_OP_READ) {
        return -1;
    }
    *out_fmt = ARKTCP_LWM2M_CT_TEXT;
    switch (res) {
    case 0u:
        put_str(out, out_cap, out_len, str_or(g.mfr, "ArkRTOS"));
        return 0;
    case 1u:
        put_str(out, out_cap, out_len, str_or(g.mdl, "ArkTCP"));
        return 0;
    case 2u:
        put_str(out, out_cap, out_len, str_or(g.ser, "000000"));
        return 0;
    case 3u:
        put_str(out, out_cap, out_len, str_or(g.fw, "1.0"));
        return 0;
    case 9u:                        /* Battery Level */
        put_u32(out, out_cap, out_len, 100u);
        return 0;
    case 10u:                       /* Memory Free */
        put_u32(out, out_cap, out_len, 65536u);
        return 0;
    case 16u: {                     /* Supported Binding */
        char bs[2];
        bs[0] = (g.binding != 0u) ? (char)g.binding : 'U';
        bs[1] = '\0';
        put_str(out, out_cap, out_len, bs);
        return 0;
    }
    default:
        return -1;
    }
}

/* ---------------------------------------------------------------- */
/* 对象登记                                                          */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_lwm2m_add_object(const arktcp_lwm2m_obj_t *obj)
{
    if (obj == NULL || obj->handler == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (g.nobj >= (uint8_t)ARKTCP_CFG_LWM2M_OBJECTS) {
        return ARKTCP_ERR_MEM;
    }
    if (find_obj(obj->obj_id) != NULL) {
        return ARKTCP_ERR_VAL;         /* 不允许重复对象 ID */
    }
    g.objs[g.nobj++] = *obj;
    return ARKTCP_ERR_OK;
}

static void add_builtin_objects(void)
{
    arktcp_lwm2m_obj_t o;

    memset(&o, 0, sizeof(o));
    o.obj_id = ARKTCP_LWM2M_OBJ_SECURITY;
    o.num_instances = 1;
    o.res_mask = (1ull << 0) | (1ull << 1) | (1ull << 2) | (1ull << 10);
    o.handler = security_handler;
    (void)arktcp_lwm2m_add_object(&o);

    memset(&o, 0, sizeof(o));
    o.obj_id = ARKTCP_LWM2M_OBJ_SERVER;
    o.num_instances = 1;
    o.res_mask = (1ull << 0) | (1ull << 1) | (1ull << 6) | (1ull << 7) |
                 (1ull << 8);
    o.handler = server_handler;
    (void)arktcp_lwm2m_add_object(&o);

    memset(&o, 0, sizeof(o));
    o.obj_id = ARKTCP_LWM2M_OBJ_DEVICE;
    o.num_instances = 1;
    o.res_mask = (1ull << 0) | (1ull << 1) | (1ull << 2) | (1ull << 3) |
                 (1ull << 4) | (1ull << 9) | (1ull << 10) | (1ull << 16);
    o.handler = device_handler;
    (void)arktcp_lwm2m_add_object(&o);
}

/* ---------------------------------------------------------------- */
/* 载荷编解码：OMA-TLV 与 SenML JSON（LwM2M 1.0/1.1）                 */
/* ---------------------------------------------------------------- */

#define LWM2M_TLV_OBJ_INST  0u
#define LWM2M_TLV_RES_INST  1u
#define LWM2M_TLV_MULTI_RES 2u
#define LWM2M_TLV_RES_VALUE 3u

/** TLV/SenML 组装缓冲（与 handler 取值缓冲 g.rb 分离）。 */
static uint8_t g_eb[ARKTCP_CFG_LWM2M_PAYLOAD];
/** 二进制值转文本的小缓冲。 */
static uint8_t g_wb[64];

/* 十进制整数判定（支持负号）。成功返回 1 并写 *out。 */
static int text_is_int(const uint8_t *t, uint16_t n, int32_t *out)
{
    int32_t v = 0;
    uint16_t i = 0u;
    int neg = 0;

    if (n == 0u || n > 11u) {
        return 0;
    }
    if (t[0] == '-') {
        neg = 1;
        i = 1u;
        if (n == 1u) {
            return 0;
        }
    }
    for (; i < n; i++) {
        if (t[i] < '0' || t[i] > '9') {
            return 0;
        }
        if (v > 214748364) {           /* 防 32 位溢出 */
            return 0;
        }
        v = v * 10 + (int32_t)(t[i] - '0');
    }
    *out = neg ? -v : v;
    return 1;
}

/* 最小宽度二补码大端编码，返回字节数（1..4）。 */
static uint8_t int_to_bytes(int32_t v, uint8_t *b)
{
    uint8_t n = 4u;
    uint8_t i;

    if (v >= -128 && v <= 127) {
        n = 1u;
    } else if (v >= -32768 && v <= 32767) {
        n = 2u;
    } else if (v >= -8388608 && v <= 8388607) {
        n = 3u;
    }
    for (i = 0; i < n; i++) {
        b[i] = (uint8_t)((uint32_t)v >> (8u * (n - 1u - i)));
    }
    return n;
}

static uint16_t put_i32(uint8_t *out, uint16_t cap, int32_t v)
{
    char t[12];
    uint8_t n = 0u;
    uint16_t off = 0u;
    uint32_t u;

    if (v < 0) {
        if (off < cap) {
            out[off++] = '-';
        }
        u = (uint32_t)(-v);
    } else {
        u = (uint32_t)v;
    }
    if (u == 0u) {
        t[n++] = '0';
    } else {
        while (u != 0u && n < sizeof(t)) {
            t[n++] = (char)('0' + (u % 10u));
            u /= 10u;
        }
    }
    while (n > 0u && off < cap) {
        out[off++] = (uint8_t)t[--n];
    }
    return off;
}

/* 写一个 TLV 头+值；type 取 LWM2M_TLV_*，返回 0 成功。 */
static int tlv_write_ent(uint8_t *buf, uint16_t cap, uint16_t *off, uint8_t type,
                         uint16_t id, const uint8_t *val, uint16_t vlen)
{
    uint16_t o = *off;
    uint8_t idlen = (id > 0xFFu) ? 2u : 1u;
    uint8_t inline_ok = (uint8_t)((type == LWM2M_TLV_RES_VALUE) ||
                                  (type == LWM2M_TLV_RES_INST));
    uint8_t nlen;
    uint8_t hdr;

    if (inline_ok != 0u && vlen < 8u) {
        nlen = 0u;
        hdr = (uint8_t)((type << 6) | (vlen & 7u));
    } else if (vlen < 0x100u) {
        nlen = 1u;
        hdr = (uint8_t)((type << 6) | (1u << 3));
    } else {
        nlen = 2u;
        hdr = (uint8_t)((type << 6) | (2u << 3));
    }
    if (idlen == 2u) {
        hdr = (uint8_t)(hdr | 0x20u);
    }
    if (((uint32_t)o + 1u + idlen + nlen + vlen) > cap) {
        return -1;
    }
    buf[o++] = hdr;
    if (idlen == 2u) {
        buf[o++] = (uint8_t)(id >> 8);
    }
    buf[o++] = (uint8_t)(id & 0xFFu);
    if (nlen == 1u) {
        buf[o++] = (uint8_t)vlen;
    } else if (nlen == 2u) {
        buf[o++] = (uint8_t)(vlen >> 8);
        buf[o++] = (uint8_t)(vlen & 0xFFu);
    }
    if (vlen > 0u) {
        memcpy(buf + o, val, vlen);
        o = (uint16_t)(o + vlen);
    }
    *off = o;
    return 0;
}

typedef struct {
    uint8_t type;
    uint8_t idlen;
    uint16_t id;
    uint16_t vlen;
    const uint8_t *val;
} lwm2m_tlv_ent_t;

/* 解析一个 TLV 条目；*pos 前进到下一个条目。 */
static int tlv_read_ent(const uint8_t *b, uint16_t len, uint16_t *pos,
                        lwm2m_tlv_ent_t *e)
{
    uint16_t p = *pos;
    uint8_t hdr;
    uint8_t lt;
    uint32_t vl = 0u;
    uint8_t k;

    if (p >= len) {
        return -1;
    }
    hdr = b[p++];
    e->type = (uint8_t)(hdr >> 6);
    e->idlen = (uint8_t)((hdr & 0x20u) ? 2u : 1u);
    lt = (uint8_t)((hdr >> 3) & 3u);
    if ((uint32_t)p + e->idlen > len) {
        return -1;
    }
    if (e->idlen == 2u) {
        e->id = (uint16_t)(((uint16_t)b[p] << 8) | b[p + 1u]);
    } else {
        e->id = b[p];
    }
    p = (uint16_t)(p + e->idlen);
    if (lt == 0u) {
        if (e->type != LWM2M_TLV_RES_VALUE && e->type != LWM2M_TLV_RES_INST) {
            return -1;                  /* 对象实例/多资源必须有长度字段 */
        }
        vl = (uint32_t)(hdr & 7u);
    } else {
        if ((uint32_t)p + lt > len) {
            return -1;
        }
        for (k = 0; k < lt; k++) {
            vl = (vl << 8) | b[p++];
        }
        if (vl > 0xFFFFu) {
            return -1;
        }
    }
    if ((uint32_t)p + vl > len) {
        return -1;
    }
    e->vlen = (uint16_t)vl;
    e->val = b + p;
    *pos = (uint16_t)(p + vl);
    return 0;
}

/* TLV 二进制值 -> 文本（回调以文本或二进制输入）。 */
static uint16_t tlv_val_to_text(const uint8_t *v, uint16_t n, uint8_t *out,
                                uint16_t cap)
{
    int32_t iv;
    uint16_t k;

    if (n >= 1u && n <= 4u) {
        iv = (v[0] & 0x80u) ? -1 : 0;
        for (k = 0; k < n; k++) {
            iv = (int32_t)(((uint32_t)iv << 8) | v[k]);
        }
        return put_i32(out, cap, iv);
    }
    if (n > cap) {
        n = cap;
    }
    if (n > 0u) {
        memcpy(out, v, n);
    }
    return n;
}

/* 读一个资源并编码为 TLV Resource-with-Value。 */
static int tlv_enc_res(const arktcp_lwm2m_obj_t *o, uint16_t inst, uint16_t res,
                       uint8_t *buf, uint16_t cap, uint16_t *off)
{
    uint8_t ib[4];
    uint16_t out_len = 0u;
    uint8_t fmt = ARKTCP_LWM2M_CT_TEXT;
    int32_t iv;

    if (o->handler(o->obj_id, inst, res, ARKTCP_LWM2M_OP_READ, NULL, 0u, g.rb,
                   (uint16_t)sizeof(g.rb), &out_len, &fmt, o->arg) != 0) {
        return -2;                  /* 不可读资源（如 Execute 专用） */
    }
    if (text_is_int(g.rb, out_len, &iv) != 0) {
        uint8_t n = int_to_bytes(iv, ib);

        return tlv_write_ent(buf, cap, off, LWM2M_TLV_RES_VALUE, res, ib, n);
    }
    if (out_len == 4u && memcmp(g.rb, "true", 4u) == 0) {
        ib[0] = 1u;
        return tlv_write_ent(buf, cap, off, LWM2M_TLV_RES_VALUE, res, ib, 1u);
    }
    if (out_len == 5u && memcmp(g.rb, "false", 5u) == 0) {
        ib[0] = 0u;
        return tlv_write_ent(buf, cap, off, LWM2M_TLV_RES_VALUE, res, ib, 1u);
    }
    return tlv_write_ent(buf, cap, off, LWM2M_TLV_RES_VALUE, res, g.rb, out_len);
}

/* 构造 TLV Read 响应（level 1 对象 / 2 实例 / 3 资源）。 */
static int build_tlv_read(const uint16_t *ids, int level, uint16_t *out_len)
{
    uint16_t off = 0u;
    int rc;
    uint8_t i;
    uint16_t inst;
    uint16_t res;
    int found = 0;

    for (i = 0; i < g.nobj; i++) {
        arktcp_lwm2m_obj_t *o = &g.objs[i];
        uint8_t *ib = (uint8_t *)g.sbuf;   /* 实例内容先写复用缓冲 */

        if (level >= 1 && o->obj_id != ids[0]) {
            continue;
        }
        for (inst = 0; inst < o->num_instances; inst++) {
            uint16_t ioff = 0u;

            if (level >= 2 && inst != ids[1]) {
                continue;
            }
            if (level == 3) {
                if (!res_present(o, ids[2])) {
                    return -1;
                }
                rc = tlv_enc_res(o, inst, ids[2], g_eb, sizeof(g_eb), &off);
                if (rc != 0) {
                    return -1;
                }
                found = 1;
                continue;
            }
            for (res = 0; res < 64u; res++) {
                uint16_t save = ioff;
                int erc;

                if (!res_present(o, res)) {
                    continue;
                }
                erc = tlv_enc_res(o, inst, res, ib, (uint16_t)sizeof(g.sbuf),
                                  &ioff);
                if (erc == -2) {
                    ioff = save;        /* 跳过不可读资源 */
                } else if (erc != 0) {
                    return -1;
                }
            }
            if (level == 1) {
                if (tlv_write_ent(g_eb, sizeof(g_eb), &off, LWM2M_TLV_OBJ_INST,
                                  inst, ib, ioff) != 0) {
                    return -1;
                }
            } else {
                if (((uint32_t)off + ioff) > sizeof(g_eb)) {
                    return -1;
                }
                memcpy(g_eb + off, ib, ioff);
                off = (uint16_t)(off + ioff);
            }
            found = 1;
        }
    }
    if (found == 0) {
        return -1;
    }
    *out_len = off;
    return 0;
}

/* 文本拼接辅助（写 json 用；截断不报错，由调用方检查尾字符）。 */
static uint16_t sn_app(uint8_t *b, uint16_t cap, uint16_t off, const char *s)
{
    while (*s != '\0' && off < cap) {
        b[off++] = (uint8_t)*s++;
    }
    return off;
}

static uint16_t sn_app_esc(uint8_t *b, uint16_t cap, uint16_t off,
                           const uint8_t *s, uint16_t n)
{
    uint16_t i;

    for (i = 0; i < n && off < cap; i++) {
        uint8_t c = s[i];
        if (c == '"' || c == '\\') {
            if ((uint16_t)(off + 1u) >= cap) {
                break;
            }
            b[off++] = '\\';
        } else if (c < 0x20u) {
            c = ' ';
        }
        b[off++] = c;
    }
    return off;
}

/* 拼一条 SenML 记录：{"n":"/o/i/r","v":...}。 */
static int senml_enc_res(const arktcp_lwm2m_obj_t *o, uint16_t inst,
                         uint16_t res, uint8_t *buf, uint16_t cap,
                         uint16_t *off, int *first)
{
    uint16_t off2 = *off;
    uint16_t out_len = 0u;
    uint8_t fmt = ARKTCP_LWM2M_CT_TEXT;
    int32_t iv;

    if (((uint32_t)cap - off2) < 32u) {
        return -1;
    }
    if (o->handler(o->obj_id, inst, res, ARKTCP_LWM2M_OP_READ, NULL, 0u, g.rb,
                   (uint16_t)sizeof(g.rb), &out_len, &fmt, o->arg) != 0) {
        *off = off2;
        return -2;                  /* 不可读资源 */
    }
    if (*first == 0) {
        off2 = sn_app(buf, cap, off2, ",");
    }
    off2 = sn_app(buf, cap, off2, "{\"n\":\"/");
    off2 = sb_app_u((char *)buf, cap, off2, o->obj_id);
    off2 = sn_app(buf, cap, off2, "/");
    off2 = sb_app_u((char *)buf, cap, off2, inst);
    off2 = sn_app(buf, cap, off2, "/");
    off2 = sb_app_u((char *)buf, cap, off2, res);
    off2 = sn_app(buf, cap, off2, "\",");
    if (text_is_int(g.rb, out_len, &iv) != 0) {
        off2 = sn_app(buf, cap, off2, "\"v\":");
        off2 = put_i32(buf + off2, (uint16_t)(cap - off2), iv) + off2;
    } else if (out_len == 4u && memcmp(g.rb, "true", 4u) == 0) {
        off2 = sn_app(buf, cap, off2, "\"vb\":true");
    } else if (out_len == 5u && memcmp(g.rb, "false", 5u) == 0) {
        off2 = sn_app(buf, cap, off2, "\"vb\":false");
    } else {
        off2 = sn_app(buf, cap, off2, "\"vs\":\"");
        off2 = sn_app_esc(buf, cap, off2, g.rb, out_len);
        off2 = sn_app(buf, cap, off2, "\"");
    }
    off2 = sn_app(buf, cap, off2, "}");
    if (off2 >= cap || buf[off2 - 1u] != '}') {
        return -1;
    }
    *off = off2;
    *first = 0;
    return 0;
}

static int build_senml_read(const uint16_t *ids, int level, uint16_t *out_len)
{
    uint16_t off = 0u;
    int rc;
    uint8_t i;
    uint16_t inst;
    uint16_t res;
    int found = 0;
    int first = 1;

    off = sn_app(g_eb, sizeof(g_eb), off, "[");
    for (i = 0; i < g.nobj; i++) {
        arktcp_lwm2m_obj_t *o = &g.objs[i];

        if (level >= 1 && o->obj_id != ids[0]) {
            continue;
        }
        for (inst = 0; inst < o->num_instances; inst++) {
            if (level >= 2 && inst != ids[1]) {
                continue;
            }
            if (level == 3) {
                if (!res_present(o, ids[2])) {
                    return -1;
                }
                rc = senml_enc_res(o, inst, ids[2], g_eb, sizeof(g_eb), &off,
                                   &first);
                if (rc != 0) {
                    return -1;
                }
                found = 1;
                continue;
            }
            for (res = 0; res < 64u; res++) {
                uint16_t save = off;
                int fsave = first;
                int erc;

                if (!res_present(o, res)) {
                    continue;
                }
                erc = senml_enc_res(o, inst, res, g_eb, sizeof(g_eb), &off,
                                    &first);
                if (erc == -2) {
                    off = save;         /* 跳过不可读资源 */
                    first = fsave;
                } else if (erc != 0) {
                    return -1;
                }
            }
            found = 1;
        }
    }
    if (found == 0) {
        return -1;
    }
    off = sn_app(g_eb, sizeof(g_eb), off, "]");
    *out_len = off;
    return 0;
}

/* 写一个资源（文本形式交给回调）。 */
static int write_res_text(uint16_t obj, uint16_t inst, uint16_t res,
                          const uint8_t *v, uint16_t vlen)
{
    arktcp_lwm2m_obj_t *o = find_obj(obj);
    uint16_t out_len = 0u;
    uint8_t fmt = ARKTCP_LWM2M_CT_TEXT;

    if (o == NULL || inst >= o->num_instances || !res_present(o, res)) {
        return -1;
    }
    return (o->handler(o->obj_id, inst, res, ARKTCP_LWM2M_OP_WRITE, v, vlen,
                       g.rb, (uint16_t)sizeof(g.rb), &out_len, &fmt,
                       o->arg) == 0) ? 0 : -1;
}

/* 递归应用 TLV 写入；level 1 期望对象实例条目，2 期望资源条目。 */
static int tlv_apply_write(const arktcp_lwm2m_obj_t *o, uint16_t inst,
                           int level, const uint8_t *b, uint16_t len)
{
    uint16_t pos = 0u;

    while (pos < len) {
        lwm2m_tlv_ent_t e;
        uint16_t tlen;

        if (tlv_read_ent(b, len, &pos, &e) != 0) {
            return -1;
        }
        if (e.type == LWM2M_TLV_OBJ_INST) {
            if (level != 1) {
                return -1;
            }
            if (tlv_apply_write(o, e.id, 2, e.val, e.vlen) != 0) {
                return -1;
            }
        } else if (e.type == LWM2M_TLV_RES_VALUE) {
            if (level == 1) {
                return -1;
            }
            tlen = tlv_val_to_text(e.val, e.vlen, g_wb, (uint16_t)sizeof(g_wb));
            if (write_res_text(o->obj_id, inst, e.id, g_wb, tlen) != 0) {
                return -1;
            }
        } else if (e.type == LWM2M_TLV_MULTI_RES) {
            uint16_t ip = 0u;
            lwm2m_tlv_ent_t ie;
            int wrote = 0;

            if (level == 1) {
                return -1;
            }
            /* 栈内对象模型为单实例：多实例资源取首个实例值写入 */
            while (ip < e.vlen) {
                if (tlv_read_ent(e.val, e.vlen, &ip, &ie) != 0 ||
                    ie.type != LWM2M_TLV_RES_INST) {
                    return -1;
                }
                if (wrote == 0) {
                    tlen = tlv_val_to_text(ie.val, ie.vlen, g_wb,
                                           (uint16_t)sizeof(g_wb));
                    if (write_res_text(o->obj_id, inst, e.id, g_wb, tlen) != 0) {
                        return -1;
                    }
                    wrote = 1;
                }
            }
        } else {
            return -1;
        }
    }
    return 0;
}

/* 资源级 TLV 写入：允许带 Resource-with-Value 头，也接受裸值。 */
static int tlv_apply_level3(const arktcp_lwm2m_obj_t *o, uint16_t inst,
                            uint16_t res, const uint8_t *b, uint16_t len)
{
    uint16_t pos = 0u;
    lwm2m_tlv_ent_t e;
    uint16_t tlen;

    if (len >= 1u && tlv_read_ent(b, len, &pos, &e) == 0) {
        if (e.type != LWM2M_TLV_RES_VALUE || e.id != res) {
            return -1;
        }
        tlen = tlv_val_to_text(e.val, e.vlen, g_wb, (uint16_t)sizeof(g_wb));
        return write_res_text(o->obj_id, inst, res, g_wb, tlen);
    }
    return write_res_text(o->obj_id, inst, res, b, len);
}

/* ---------------- SenML JSON 解析 ---------------- */

static const char *json_skip_ws(const char *p, const char *e)
{
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        p++;
    }
    return p;
}

/* 在记录 [p,e) 中查找 key 的值；字符串去掉引号（不解转义）。 */
static const char *json_value(const char *p, const char *e, const char *key,
                              uint16_t *vlen)
{
    uint16_t klen = (uint16_t)strlen(key);
    const char *q = p;

    while ((const char *)(q + klen + 2) < e) {
        if (*q == '"' && memcmp(q + 1, key, klen) == 0 && q[1 + klen] == '"') {
            const char *r = json_skip_ws(q + klen + 2, e);

            if (r < e && *r == ':') {
                r = json_skip_ws(r + 1, e);
                if (r >= e) {
                    return NULL;
                }
                if (*r == '"') {
                    const char *s = r + 1;
                    const char *t = s;

                    while (t < e && *t != '"') {
                        if (*t == '\\' && (const char *)(t + 1) < e) {
                            t++;
                        }
                        t++;
                    }
                    if (t >= e) {
                        return NULL;
                    }
                    *vlen = (uint16_t)(t - s);
                    return s;
                }
                {
                    const char *t = r;

                    while (t < e && *t != ',' && *t != '}' && *t != ']') {
                        t++;
                    }
                    *vlen = (uint16_t)(t - r);
                    return r;
                }
            }
        }
        q++;
    }
    return NULL;
}

/* 应用 SenML JSON 写入；rids/rlevel 为请求路径。 */
static int senml_apply_write(const uint16_t *rids, int rlevel, const uint8_t *buf,
                             uint16_t len)
{
    const char *p = (const char *)buf;
    const char *e = p + len;

    while (p < e) {
        const char *rs;
        const char *re;
        const char *nv;
        const char *vv;
        uint16_t nlen = 0u;
        uint16_t vlen = 0u;
        char path[64];
        uint16_t plen = 0u;
        uint16_t ids[3];
        uint16_t full[3];
        int lv = 0;
        uint16_t i;
        uint16_t tlen;
        int have_val = 0;

        while (p < e && *p != '{') {
            p++;
        }
        if (p >= e) {
            break;
        }
        rs = p + 1;
        re = rs;
        while (re < e && *re != '}') {
            re++;
        }
        p = (re < e) ? (re + 1) : e;

        /* 名称 = bn（可选）+ n */
        nv = json_value(rs, re, "bn", &nlen);
        if (nv != NULL && nlen > 0u && plen + nlen < sizeof(path)) {
            memcpy(path + plen, nv, nlen);
            plen = (uint16_t)(plen + nlen);
        }
        nv = json_value(rs, re, "n", &nlen);
        if (nv != NULL && nlen > 0u) {
            if (plen > 0u && path[plen - 1u] != '/' && nlen > 0u &&
                nv[0] != '/') {
                if (plen + 1u < sizeof(path)) {
                    path[plen++] = '/';
                }
            }
            if (plen + nlen >= sizeof(path)) {
                return -1;
            }
            memcpy(path + plen, nv, nlen);
            plen = (uint16_t)(plen + nlen);
        }
        path[plen] = '\0';

        /* 值：v（数字）/ vs（字符串）/ vb（布尔） */
        vv = json_value(rs, re, "v", &vlen);
        if (vv != NULL) {
            tlen = (vlen > sizeof(g_wb)) ? (uint16_t)sizeof(g_wb) : vlen;
            memcpy(g_wb, vv, tlen);
            have_val = 1;
        } else {
            vv = json_value(rs, re, "vs", &vlen);
            if (vv != NULL) {
                uint16_t k = 0u;

                for (i = 0; i < vlen && k < sizeof(g_wb); i++) {
                    if (vv[i] == '\\' && (uint16_t)(i + 1u) < vlen) {
                        i++;
                    }
                    g_wb[k++] = (uint8_t)vv[i];
                }
                tlen = k;
                have_val = 1;
            } else {
                vv = json_value(rs, re, "vb", &vlen);
                if (vv != NULL) {
                    g_wb[0] = (vlen == 4u && memcmp(vv, "true", 4u) == 0) ? 1u : 0u;
                    tlen = 1u;
                    have_val = 1;
                }
            }
        }
        if (have_val == 0) {
            return -1;                  /* 不支持 vd（base64）等其它形式 */
        }

        if (plen == 0u) {
            if (rlevel != 3) {
                return -1;
            }
            full[0] = rids[0];
            full[1] = rids[1];
            full[2] = rids[2];
        } else {
            const char *pth = path;

            while (*pth == '/') {       /* SenML 名允许前导 '/' */
                pth++;
            }
            if (parse_obj_path(pth, ids, &lv) != 0) {
                return -1;
            }
            if (lv == 3) {
                full[0] = ids[0];
                full[1] = ids[1];
                full[2] = ids[2];
            } else if (lv == 2) {
                if (rlevel < 1) {
                    return -1;
                }
                full[0] = rids[0];
                full[1] = ids[0];
                full[2] = ids[1];
            } else if (lv == 1) {
                if (rlevel < 2) {
                    return -1;
                }
                full[0] = rids[0];
                full[1] = rids[1];
                full[2] = ids[0];
            } else {
                return -1;
            }
        }
        if (write_res_text(full[0], full[1], full[2], g_wb, tlen) != 0) {
            return -1;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* 下行 DM 处理（CoAP 服务端 handler）                                */
/* ---------------------------------------------------------------- */

static int build_discover(const uint16_t *ids, int level, uint16_t *out_len)
{
    uint16_t off = 0;
    uint8_t i;
    uint16_t inst;
    uint16_t res;
    int first = 1;

    for (i = 0; i < g.nobj; i++) {
        arktcp_lwm2m_obj_t *o = &g.objs[i];

        if (level >= 1 && o->obj_id != ids[0]) {
            continue;
        }
        for (inst = 0; inst < o->num_instances; inst++) {
            if (level >= 2 && inst != ids[1]) {
                continue;
            }
            if (level >= 3) {
                /* 仅返回目标资源（若存在） */
                if (!res_present(o, ids[2])) {
                    return -1;
                }
                if (!first) {
                    off = sb_app(g.sbuf, sizeof(g.sbuf), off, ",");
                }
                off = sb_app(g.sbuf, sizeof(g.sbuf), off, "</");
                off = sb_app_u(g.sbuf, sizeof(g.sbuf), off, o->obj_id);
                off = sb_app(g.sbuf, sizeof(g.sbuf), off, "/");
                off = sb_app_u(g.sbuf, sizeof(g.sbuf), off, inst);
                off = sb_app(g.sbuf, sizeof(g.sbuf), off, "/");
                off = sb_app_u(g.sbuf, sizeof(g.sbuf), off, ids[2]);
                off = sb_app(g.sbuf, sizeof(g.sbuf), off, ">");
                first = 0;
                continue;
            }
            for (res = 0; res < 64u; res++) {
                if (!res_present(o, res)) {
                    continue;
                }
                if (!first) {
                    off = sb_app(g.sbuf, sizeof(g.sbuf), off, ",");
                }
                off = sb_app(g.sbuf, sizeof(g.sbuf), off, "</");
                off = sb_app_u(g.sbuf, sizeof(g.sbuf), off, o->obj_id);
                off = sb_app(g.sbuf, sizeof(g.sbuf), off, "/");
                off = sb_app_u(g.sbuf, sizeof(g.sbuf), off, inst);
                off = sb_app(g.sbuf, sizeof(g.sbuf), off, "/");
                off = sb_app_u(g.sbuf, sizeof(g.sbuf), off, res);
                off = sb_app(g.sbuf, sizeof(g.sbuf), off, ">");
                first = 0;
            }
        }
    }
    if (first) {
        return -1;
    }
    *out_len = off;
    return 0;
}

/* ---------------------------------------------------------------- */
/* Bootstrap 引导                                                    */
/* ---------------------------------------------------------------- */

/* DELETE /：清空 Security / Server 对象实例（内置对象保留实例槽）。 */
static int bootstrap_delete_all(void)
{
    uint8_t i;
    uint16_t inst;
    uint16_t out_len = 0u;
    uint8_t fmt = ARKTCP_LWM2M_CT_TEXT;

    for (i = 0; i < g.nobj; i++) {
        arktcp_lwm2m_obj_t *o = &g.objs[i];

        if (o->obj_id != ARKTCP_LWM2M_OBJ_SECURITY &&
            o->obj_id != ARKTCP_LWM2M_OBJ_SERVER) {
            continue;
        }
        for (inst = 0; inst < o->num_instances; inst++) {
            (void)o->handler(o->obj_id, inst, ARKTCP_LWM2M_INVALID,
                             ARKTCP_LWM2M_OP_DELETE, NULL, 0u, g.rb,
                             (uint16_t)sizeof(g.rb), &out_len, &fmt, o->arg);
        }
    }
    return 0;
}

/* 引导写回的 "coap://ip:port" / "coaps://ip:port" 应用到运行参数。 */
static int apply_sec_uri(void)
{
    const char *p = g.sec_uri;
    uint32_t oct[4] = { 0u, 0u, 0u, 0u };
    uint8_t idx = 0u;
    uint16_t port = 0u;
    uint8_t secure = 0u;
    arktcp_ip4_addr_t ip;

    if (strncmp(p, "coaps://", 9) == 0) {
        secure = 1u;
        p += 9;
    } else if (strncmp(p, "coap://", 7) == 0) {
        p += 7;
    } else {
        return -1;
    }
    for (;;) {
        char c = *p;

        if (c >= '0' && c <= '9') {
            oct[idx] = oct[idx] * 10u + (uint32_t)(c - '0');
            if (oct[idx] > 255u) {
                return -1;
            }
            p++;
        } else if (c == '.') {
            if (idx >= 3u) {
                return -1;
            }
            idx++;
            p++;
        } else {
            break;
        }
    }
    if (idx != 3u) {
        return -1;
    }
    if (*p == ':') {
        p++;
        if (*p < '0' || *p > '9') {
            return -1;
        }
        while (*p >= '0' && *p <= '9') {
            port = (uint16_t)(port * 10u + (uint16_t)(*p - '0'));
            p++;
        }
    }
    if (*p != '\0' && *p != '/') {
        return -1;
    }
    /* 运行中不做安全模式切换（coaps 传输在 start 时已建立） */
    if (secure != g.secure) {
        return -1;
    }
    ARKTCP_IP4_ADDR(&ip, (uint8_t)oct[0], (uint8_t)oct[1], (uint8_t)oct[2],
                    (uint8_t)oct[3]);
    g.server = ip;
    if (port != 0u) {
        g.sport = port;
    }
    return 0;
}

/* /bs 与根路径：Bootstrap-Request / Bootstrap-Finish / DELETE all。 */
static int dm_bootstrap_req(const arktcp_coap_req_t *req,
                            arktcp_coap_resp_t *resp)
{
    if (req->code == ARKTCP_COAP_POST) {
        if (req->path[0] == 'b' && strstr(req->query, "ep=") != NULL) {
            /* 服务器发起式引导请求：进入引导状态，等待 Delete/Write */
            g.bs_active = 1u;
            g.state = ARKTCP_LWM2M_STATE_BOOTSTRAPPING;
            g.bs_deadline = g.now_ms + ARKTCP_CFG_LWM2M_BOOTSTRAP_TIMEOUT_MS;
            resp->code = ARKTCP_COAP_204_CHANGED;
            return 0;
        }
        if (req->path[0] == 'b') {      /* Bootstrap-Finish */
            resp->code = ARKTCP_COAP_204_CHANGED;
            g.bs_finish_pending = 1u;   /* 在 tmr 中应用并注册（避免重入） */
            return 0;
        }
        resp->code = ARKTCP_COAP_405_METHOD;
        g.st.dm_errors++;
        return 0;
    }
    if (req->code == ARKTCP_COAP_DELETE && req->path[0] == '\0') {
        (void)bootstrap_delete_all();
        resp->code = ARKTCP_COAP_202_DELETED;
        return 0;
    }
    resp->code = ARKTCP_COAP_405_METHOD;
    g.st.dm_errors++;
    return 0;
}

static int dm_handler(const arktcp_coap_req_t *req, arktcp_coap_resp_t *resp,
                      void *arg)
{
    uint16_t ids[3];
    int level = 0;
    arktcp_lwm2m_obj_t *o;
    uint16_t out_len = 0;
    uint8_t fmt = ARKTCP_LWM2M_CT_TEXT;
    int rc;

    ARKTCP_UNUSED(arg);
    g.st.dm_requests++;

    /* Bootstrap 接口：/bs（Bootstrap-Request / Finish）与根路径 DELETE */
    if (req->path[0] == '\0' || strcmp(req->path, "bs") == 0) {
        return dm_bootstrap_req(req, resp);
    }

    if (parse_obj_path(req->path, ids, &level) != 0) {
        resp->code = ARKTCP_COAP_404_NOT_FOUND;
        g.st.dm_errors++;
        return 0;
    }

    /* Discover：GET + Accept: application/link-format */
    if (req->code == ARKTCP_COAP_GET &&
        req->accept == ARKTCP_LWM2M_CT_LINK) {
        if (build_discover(ids, level, &out_len) != 0) {
            resp->code = ARKTCP_COAP_404_NOT_FOUND;
            g.st.dm_errors++;
            return 0;
        }
        resp->code = ARKTCP_COAP_205_CONTENT;
        resp->content_format = ARKTCP_LWM2M_CT_LINK;
        resp->payload = g.sbuf;
        resp->payload_len = out_len;
        g.st.dm_discovers++;
        return 0;
    }

    o = find_obj(ids[0]);
    if (o == NULL) {
        resp->code = ARKTCP_COAP_404_NOT_FOUND;
        g.st.dm_errors++;
        return 0;
    }

    if (req->code == ARKTCP_COAP_GET) {
        if (req->accept == ARKTCP_LWM2M_CT_TLV ||
            req->accept == ARKTCP_LWM2M_CT_SENML_JSON) {
            int tlv = (req->accept == ARKTCP_LWM2M_CT_TLV);

            rc = tlv ? build_tlv_read(ids, level, &out_len)
                     : build_senml_read(ids, level, &out_len);
            if (rc != 0) {
                resp->code = ARKTCP_COAP_404_NOT_FOUND;
                g.st.dm_errors++;
                return 0;
            }
            if (tlv) {
                g.st.dm_tlv++;
            } else {
                g.st.dm_senml++;
            }
            resp->code = ARKTCP_COAP_205_CONTENT;
            resp->content_format = req->accept;
            resp->payload = g_eb;
            resp->payload_len = out_len;
            return 0;
        }
        if (level != 3 || !res_present(o, ids[2]) || ids[1] >= o->num_instances) {
            /* 非资源级 Read：退化为 Discover（部分服务器如此使用） */
            if (build_discover(ids, level, &out_len) == 0) {
                resp->code = ARKTCP_COAP_205_CONTENT;
                resp->content_format = ARKTCP_LWM2M_CT_LINK;
                resp->payload = g.sbuf;
                resp->payload_len = out_len;
                g.st.dm_discovers++;
                return 0;
            }
            resp->code = ARKTCP_COAP_404_NOT_FOUND;
            g.st.dm_errors++;
            return 0;
        }
        out_len = 0;
        rc = o->handler(o->obj_id, ids[1], ids[2], ARKTCP_LWM2M_OP_READ,
                        NULL, 0, g.rb, sizeof(g.rb), &out_len, &fmt, o->arg);
        if (rc != 0) {
            resp->code = ARKTCP_COAP_404_NOT_FOUND;
            g.st.dm_errors++;
            return 0;
        }
        resp->code = ARKTCP_COAP_205_CONTENT;
        resp->content_format = fmt;
        resp->payload = g.rb;
        resp->payload_len = out_len;
        g.st.dm_reads++;
        return 0;
    }

    if (req->code == ARKTCP_COAP_PUT) {
        if (req->content_format == ARKTCP_LWM2M_CT_TLV ||
            req->content_format == ARKTCP_LWM2M_CT_SENML_JSON) {
            int tlv = (req->content_format == ARKTCP_LWM2M_CT_TLV);

            if (level < 1 || level > 3 || ids[0] == ARKTCP_LWM2M_INVALID) {
                resp->code = ARKTCP_COAP_404_NOT_FOUND;
                g.st.dm_errors++;
                return 0;
            }
            if (tlv) {
                rc = (level == 3)
                         ? tlv_apply_level3(o, ids[1], ids[2], req->payload,
                                            req->payload_len)
                         : tlv_apply_write(o, (level == 1) ? 0u : ids[1], level,
                                           req->payload, req->payload_len);
            } else {
                rc = senml_apply_write(ids, level, req->payload,
                                       req->payload_len);
            }
            if (rc != 0) {
                resp->code = ARKTCP_COAP_400_BAD_REQUEST;
                g.st.dm_errors++;
                return 0;
            }
            if (tlv) {
                g.st.dm_tlv++;
            } else {
                g.st.dm_senml++;
            }
            resp->code = ARKTCP_COAP_204_CHANGED;
            g.st.dm_writes++;
            return 0;
        }
        if (level != 3 || ids[1] >= o->num_instances ||
            !res_present(o, ids[2])) {
            resp->code = ARKTCP_COAP_404_NOT_FOUND;
            g.st.dm_errors++;
            return 0;
        }
        rc = o->handler(o->obj_id, ids[1], ids[2], ARKTCP_LWM2M_OP_WRITE,
                        req->payload, req->payload_len, g.rb, sizeof(g.rb),
                        &out_len, &fmt, o->arg);
        if (rc != 0) {
            resp->code = ARKTCP_COAP_400_BAD_REQUEST;
            g.st.dm_errors++;
            return 0;
        }
        resp->code = ARKTCP_COAP_204_CHANGED;
        g.st.dm_writes++;
        return 0;
    }

    if (req->code == ARKTCP_COAP_POST) {
        if (level == 2) {              /* Create 实例 */
            rc = o->handler(o->obj_id, o->num_instances, ARKTCP_LWM2M_INVALID,
                            ARKTCP_LWM2M_OP_CREATE, req->payload,
                            req->payload_len, g.rb, sizeof(g.rb), &out_len,
                            &fmt, o->arg);
            if (rc != 0) {
                resp->code = ARKTCP_COAP_400_BAD_REQUEST;
                g.st.dm_errors++;
                return 0;
            }
            resp->code = ARKTCP_COAP_201_CREATED;
            return 0;
        }
        if (level == 3 && res_present(o, ids[2]) &&
            ids[1] < o->num_instances) { /* Execute */
            rc = o->handler(o->obj_id, ids[1], ids[2], ARKTCP_LWM2M_OP_EXEC,
                            req->payload, req->payload_len, g.rb, sizeof(g.rb),
                            &out_len, &fmt, o->arg);
            if (rc != 0) {
                resp->code = ARKTCP_COAP_405_METHOD;
                g.st.dm_errors++;
                return 0;
            }
            resp->code = ARKTCP_COAP_204_CHANGED;
            g.st.dm_execs++;
            return 0;
        }
        resp->code = ARKTCP_COAP_404_NOT_FOUND;
        g.st.dm_errors++;
        return 0;
    }

    if (req->code == ARKTCP_COAP_DELETE) {
        if (level != 2 || ids[1] >= o->num_instances) {
            resp->code = ARKTCP_COAP_404_NOT_FOUND;
            g.st.dm_errors++;
            return 0;
        }
        rc = o->handler(o->obj_id, ids[1], ARKTCP_LWM2M_INVALID,
                        ARKTCP_LWM2M_OP_DELETE, NULL, 0, g.rb, sizeof(g.rb),
                        &out_len, &fmt, o->arg);
        if (rc != 0) {
            resp->code = ARKTCP_COAP_405_METHOD;
            g.st.dm_errors++;
            return 0;
        }
        resp->code = ARKTCP_COAP_202_DELETED;
        return 0;
    }

    resp->code = ARKTCP_COAP_405_METHOD;
    g.st.dm_errors++;
    return 0;
}

/* ---------------------------------------------------------------- */
/* 注册/更新/注销                                                    */
/* ---------------------------------------------------------------- */

static void build_reg_payload(void)
{
    uint16_t off = 0;
    uint8_t i;
    uint16_t inst;
    int first = 1;

    g.sbuf[0] = '\0';
    for (i = 0; i < g.nobj; i++) {
        arktcp_lwm2m_obj_t *o = &g.objs[i];

        for (inst = 0; inst < o->num_instances; inst++) {
            if (!first) {
                off = sb_app(g.sbuf, sizeof(g.sbuf), off, ",");
            }
            off = sb_app(g.sbuf, sizeof(g.sbuf), off, "</");
            off = sb_app_u(g.sbuf, sizeof(g.sbuf), off, o->obj_id);
            off = sb_app(g.sbuf, sizeof(g.sbuf), off, "/");
            off = sb_app_u(g.sbuf, sizeof(g.sbuf), off, inst);
            off = sb_app(g.sbuf, sizeof(g.sbuf), off, ">");
            first = 0;
        }
    }
}

static uint16_t build_reg_query(char *q, uint16_t cap, const char *ep,
                                uint32_t lt, uint8_t binding)
{
    uint16_t off = 0;
    uint16_t guard = (uint16_t)(cap - 16u); /* 预留尾部 "&lwm2m=..&b=U" */

    off = sb_app(q, cap, off, "ep=");
    while (*ep != '\0' && off < guard) {
        q[off++] = *ep++;
    }
    q[off] = '\0';
    off = sb_app(q, cap, off, "&lt=");
    off = sb_app_u(q, cap, off, lt);
    off = sb_app(q, cap, off, "&lwm2m=1.1&b=");
    q[off++] = (binding != 0u) ? (char)binding : 'U';
    q[off] = '\0';
    return off;
}

/* 80% lifetime（毫秒）；饱和处理，避免 32 位溢出（lifetime 约 62 天以上）。 */
static uint32_t lwm2m_next_interval_ms(void)
{
    if (g.lifetime_s > 5368709u) {
        return 0xFFFFFFFFu;
    }
    return g.lifetime_s * 800u;
}

static void reg_done_cb(arktcp_coap_client_req_t *req, int err, uint8_t code,
                        const uint8_t *payload, uint16_t payload_len, void *arg);

/** secure 模式下把请求绑定到 coaps 传输通道。 */
static void lwm2m_bind_transport(arktcp_coap_client_req_t *r)
{
#if ARKTCP_CFG_COAPS && ARKTCP_CFG_TLS
    if (g.secure != 0u && g.tx_id != 0u) {
        (void)arktcp_coap_request_transport(r, g.tx_id);
    }
#else
    ARKTCP_UNUSED(r);
#endif
}

static arktcp_err_t do_register(void)
{
    arktcp_coap_client_req_t *r;
    char q[ARKTCP_COAP_QUERY_MAX];

    g.cur = NULL;
    if (!g.running || g.endpoint[0] == '\0') {
        return ARKTCP_ERR_VAL;
    }
    build_reg_payload();
    r = arktcp_coap_request(&g.server, g.sport, ARKTCP_COAP_POST, "rd",
                            reg_done_cb, NULL);
    if (r == NULL) {
        return ARKTCP_ERR_MEM;
    }
    lwm2m_bind_transport(r);
    build_reg_query(q, sizeof(q), g.endpoint, g.lifetime_s, g.binding);
    (void)arktcp_coap_request_query(r, q);
    (void)arktcp_coap_request_payload(r, g.sbuf,
                                      (uint16_t)strlen(g.sbuf),
                                      ARKTCP_LWM2M_CT_LINK);
    if (arktcp_coap_request_send(r) != ARKTCP_ERR_OK) {
        arktcp_coap_request_cancel(r);
        return ARKTCP_ERR_RTE;
    }
    g.cur = r;
    g.state = ARKTCP_LWM2M_STATE_REGISTERING;
    return ARKTCP_ERR_OK;
}

static void reg_done_cb(arktcp_coap_client_req_t *req, int err, uint8_t code,
                        const uint8_t *payload, uint16_t payload_len, void *arg)
{
    ARKTCP_UNUSED(payload);
    ARKTCP_UNUSED(payload_len);
    ARKTCP_UNUSED(arg);

    g.cur = NULL;
    if (err != 0 || code != ARKTCP_COAP_201_CREATED) {
        g.st.reg_errors++;
        g.state = ARKTCP_LWM2M_STATE_IDLE;
        g.next_ms = g.now_ms + ARKTCP_CFG_LWM2M_RETRY_MS;
        return;
    }
    {
        const char *loc = arktcp_coap_resp_location(req);
        if (loc != NULL && loc[0] != '\0') {
            (void)strncpy(g.location, loc, sizeof(g.location) - 1u);
            g.location[sizeof(g.location) - 1u] = '\0';
        } else {
            g.location[0] = '\0';
        }
    }
    g.st.registrations++;
    g.state = ARKTCP_LWM2M_STATE_REGISTERED;
    /* 在生命周期 80% 处更新 */
    g.next_ms = g.now_ms + lwm2m_next_interval_ms();
}

static void update_done_cb(arktcp_coap_client_req_t *req, int err, uint8_t code,
                           const uint8_t *payload, uint16_t payload_len,
                           void *arg);
static void dereg_done_cb(arktcp_coap_client_req_t *req, int err, uint8_t code,
                          const uint8_t *payload, uint16_t payload_len,
                          void *arg);

arktcp_err_t arktcp_lwm2m_update(void)
{
    arktcp_coap_client_req_t *r;
    char q[ARKTCP_COAP_QUERY_MAX];
    uint16_t off = 0;

    g.cur = NULL;
    if (!g.running || g.location[0] == '\0') {
        return ARKTCP_ERR_VAL;
    }
    r = arktcp_coap_request(&g.server, g.sport, ARKTCP_COAP_POST, g.location,
                            update_done_cb, NULL);
    if (r == NULL) {
        return ARKTCP_ERR_MEM;
    }
    lwm2m_bind_transport(r);
    off = sb_app(q, sizeof(q), off, "lt=");
    off = sb_app_u(q, sizeof(q), off, g.lifetime_s);
    (void)arktcp_coap_request_query(r, q);
    if (arktcp_coap_request_send(r) != ARKTCP_ERR_OK) {
        arktcp_coap_request_cancel(r);
        return ARKTCP_ERR_RTE;
    }
    g.cur = r;
    g.state = ARKTCP_LWM2M_STATE_UPDATING;
    return ARKTCP_ERR_OK;
}

static void update_done_cb(arktcp_coap_client_req_t *req, int err, uint8_t code,
                           const uint8_t *payload, uint16_t payload_len,
                           void *arg)
{
    ARKTCP_UNUSED(req);
    ARKTCP_UNUSED(payload);
    ARKTCP_UNUSED(payload_len);
    ARKTCP_UNUSED(arg);

    g.cur = NULL;
    if (err != 0 || (code != ARKTCP_COAP_204_CHANGED &&
                     code != ARKTCP_COAP_205_CONTENT)) {
        g.st.update_errors++;
        g.state = ARKTCP_LWM2M_STATE_IDLE;
        g.next_ms = g.now_ms + ARKTCP_CFG_LWM2M_RETRY_MS;
        return;
    }
    g.st.updates++;
    g.state = ARKTCP_LWM2M_STATE_REGISTERED;
    g.next_ms = g.now_ms + lwm2m_next_interval_ms();
}

arktcp_err_t arktcp_lwm2m_deregister(void)
{
    arktcp_coap_client_req_t *r;

    g.cur = NULL;
    if (!g.running || g.location[0] == '\0') {
        return ARKTCP_ERR_VAL;
    }
    r = arktcp_coap_request(&g.server, g.sport, ARKTCP_COAP_DELETE, g.location,
                            dereg_done_cb, NULL);
    if (r == NULL) {
        return ARKTCP_ERR_MEM;
    }
    lwm2m_bind_transport(r);
    if (arktcp_coap_request_send(r) != ARKTCP_ERR_OK) {
        arktcp_coap_request_cancel(r);
        return ARKTCP_ERR_RTE;
    }
    g.cur = r;
    g.state = ARKTCP_LWM2M_STATE_DEREGISTERING;
    return ARKTCP_ERR_OK;
}

static void dereg_done_cb(arktcp_coap_client_req_t *req, int err, uint8_t code,
                          const uint8_t *payload, uint16_t payload_len,
                          void *arg)
{
    ARKTCP_UNUSED(req);
    ARKTCP_UNUSED(payload);
    ARKTCP_UNUSED(payload_len);
    ARKTCP_UNUSED(arg);

    g.cur = NULL;
    if (err == 0 && (code == ARKTCP_COAP_202_DELETED ||
                     code == ARKTCP_COAP_204_CHANGED ||
                     code == ARKTCP_COAP_205_CONTENT)) {
        g.st.deregistrations++;
    }
    g.location[0] = '\0';
    g.state = ARKTCP_LWM2M_STATE_IDLE;
    g.next_ms = 0;
}

arktcp_err_t arktcp_lwm2m_register(void)
{
    return do_register();
}

/* ---------------------------------------------------------------- */
/* Bootstrap（客户端发起式）                                          */
/* ---------------------------------------------------------------- */

static void bs_done_cb(arktcp_coap_client_req_t *req, int err, uint8_t code,
                       const uint8_t *payload, uint16_t payload_len, void *arg)
{
    ARKTCP_UNUSED(payload);
    ARKTCP_UNUSED(payload_len);
    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(req);

    g.cur = NULL;
    if (err != 0 || (code != ARKTCP_COAP_204_CHANGED &&
                     code != ARKTCP_COAP_201_CREATED &&
                     code != ARKTCP_COAP_205_CONTENT)) {
        g.st.bootstrap_errors++;
        g.bs_active = 0u;
        g.bs_deadline = 0u;
        g.state = ARKTCP_LWM2M_STATE_IDLE;
        g.next_ms = g.now_ms + ARKTCP_CFG_LWM2M_RETRY_MS;
        return;
    }
    /* 引导服务器随后下发 Delete/Write，最后以 Bootstrap-Finish 结束 */
    g.state = ARKTCP_LWM2M_STATE_BOOTSTRAPPING;
    g.bs_deadline = g.now_ms + ARKTCP_CFG_LWM2M_BOOTSTRAP_TIMEOUT_MS;
}

arktcp_err_t arktcp_lwm2m_bootstrap(void)
{
    arktcp_coap_client_req_t *r;
    char q[ARKTCP_COAP_QUERY_MAX];
    uint16_t off = 0u;

    if (!g.running || g.endpoint[0] == '\0' || g.bsserver.addr == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (g.cur != NULL) {
        arktcp_coap_request_cancel(g.cur);
        g.cur = NULL;
    }
    off = sb_app(q, sizeof(q), off, "ep=");
    (void)sb_app(q, sizeof(q), off, g.endpoint);
    r = arktcp_coap_request(&g.bsserver, g.bsport, ARKTCP_COAP_POST, "bs",
                            bs_done_cb, NULL);
    if (r == NULL) {
        return ARKTCP_ERR_MEM;
    }
    (void)arktcp_coap_request_query(r, q);
    if (arktcp_coap_request_send(r) != ARKTCP_ERR_OK) {
        arktcp_coap_request_cancel(r);
        return ARKTCP_ERR_RTE;
    }
    g.cur = r;
    g.bs_active = 1u;
    g.state = ARKTCP_LWM2M_STATE_BOOTSTRAPPING;
    g.bs_deadline = g.now_ms + ARKTCP_CFG_LWM2M_BOOTSTRAP_TIMEOUT_MS;
    return ARKTCP_ERR_OK;
}

int arktcp_lwm2m_bootstrapping(void)
{
    return (g.state == ARKTCP_LWM2M_STATE_BOOTSTRAPPING) ? 1 : 0;
}

arktcp_err_t arktcp_lwm2m_bootstrap_done(void)
{
    if (g.bs_active == 0u && g.state != ARKTCP_LWM2M_STATE_BOOTSTRAPPING) {
        return ARKTCP_ERR_VAL;
    }
    g.bs_active = 0u;
    g.bs_deadline = 0u;
    g.bs_finish_pending = 0u;
    if (g.sec_dirty != 0u) {
        /* 引导写回的服务器 URI 应用到运行参数；失败则保留原配置 */
        (void)apply_sec_uri();
        g.sec_dirty = 0u;
    }
    g.st.bootstraps++;
    g.state = ARKTCP_LWM2M_STATE_IDLE;
    g.next_ms = 0u;
    return do_register();
}


/* ---------------------------------------------------------------- */
/* 通知                                                              */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_lwm2m_notify(uint16_t obj, uint16_t inst, uint16_t res)
{
    arktcp_lwm2m_obj_t *o = find_obj(obj);
    uint16_t out_len = 0;
    uint8_t fmt = ARKTCP_LWM2M_CT_TEXT;
    char path[24];
    uint16_t off = 0;
    int sent;

    if (!g.running || o == NULL || inst >= o->num_instances ||
        !res_present(o, res)) {
        return ARKTCP_ERR_VAL;
    }
    if (o->handler(o->obj_id, inst, res, ARKTCP_LWM2M_OP_READ, NULL, 0, g.rb,
                   sizeof(g.rb), &out_len, &fmt, o->arg) != 0) {
        return ARKTCP_ERR_VAL;
    }
    off = sb_app_u(path, sizeof(path), off, obj);
    off = sb_app(path, sizeof(path), off, "/");
    off = sb_app_u(path, sizeof(path), off, inst);
    off = sb_app(path, sizeof(path), off, "/");
    off = sb_app_u(path, sizeof(path), off, res);
    sent = arktcp_coap_notify(path, g.rb, out_len, fmt);
    if (sent <= 0) {
        return ARKTCP_ERR_RTE;
    }
    g.st.notifications++;
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 生命周期与查询                                                    */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_lwm2m_init(void)
{
    memset(&g, 0, sizeof(g));
    g.inited = 1;
    g.lifetime_s = ARKTCP_CFG_LWM2M_DEFAULT_LIFETIME;
    g.state = ARKTCP_LWM2M_STATE_IDLE;
    g.sec_mode = 3u;
    g.sec_short_id = 1u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lwm2m_start(const arktcp_lwm2m_cfg_t *cfg)
{
    if (!g.inited) {
        (void)arktcp_lwm2m_init();
    }
    if (cfg == NULL || cfg->server_ip.addr == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (g.running) {
        arktcp_lwm2m_stop();
    }
    g.server = cfg->server_ip;
    g.secure = cfg->secure ? 1u : 0u;
#if ARKTCP_CFG_COAPS && ARKTCP_CFG_TLS
    if (cfg->server_port != 0u) {
        g.sport = cfg->server_port;
    } else {
        g.sport = (g.secure != 0u) ? (uint16_t)ARKTCP_COAPS_PORT
                                   : (uint16_t)ARKTCP_LWM2M_PORT;
    }
#else
    g.sport = (cfg->server_port != 0u) ? cfg->server_port : ARKTCP_LWM2M_PORT;
#endif
    g.lport = (cfg->local_port != 0u) ? cfg->local_port : ARKTCP_LWM2M_PORT;
    g.lifetime_s = (cfg->lifetime_s != 0u) ? cfg->lifetime_s
                                           : ARKTCP_CFG_LWM2M_DEFAULT_LIFETIME;
    g.binding = cfg->binding;
    g.bsserver = cfg->bootstrap_ip;
    g.bsport = (cfg->bootstrap_port != 0u) ? cfg->bootstrap_port
                                           : (uint16_t)ARKTCP_LWM2M_PORT;
    g.bs_active = 0u;
    g.bs_finish_pending = 0u;
    g.bs_deadline = 0u;
    g.sec_dirty = 0u;
    g.sec_mode = 3u;
    g.sec_boot = 0u;
    g.sec_short_id = 1u;
    g.mfr = cfg->manufacturer;
    g.mdl = cfg->model;
    g.ser = cfg->serial;
    g.fw = cfg->fw_version;
    (void)strncpy(g.endpoint, cfg->endpoint, sizeof(g.endpoint) - 1u);
    g.endpoint[sizeof(g.endpoint) - 1u] = '\0';
    g.location[0] = '\0';

    /* Security 对象的 server URI（文本形式） */
    {
        uint16_t off = 0;
        off = sb_app(g.sec_uri, sizeof(g.sec_uri), off,
                     (g.secure != 0u) ? "coaps://" : "coap://");
        off = sb_app_u(g.sec_uri, sizeof(g.sec_uri), off,
                       (uint32_t)ARKTCP_IP4_OCTET1(g.server.addr));
        off = sb_app(g.sec_uri, sizeof(g.sec_uri), off, ".");
        off = sb_app_u(g.sec_uri, sizeof(g.sec_uri), off,
                       (uint32_t)ARKTCP_IP4_OCTET2(g.server.addr));
        off = sb_app(g.sec_uri, sizeof(g.sec_uri), off, ".");
        off = sb_app_u(g.sec_uri, sizeof(g.sec_uri), off,
                       (uint32_t)ARKTCP_IP4_OCTET3(g.server.addr));
        off = sb_app(g.sec_uri, sizeof(g.sec_uri), off, ".");
        off = sb_app_u(g.sec_uri, sizeof(g.sec_uri), off,
                       (uint32_t)ARKTCP_IP4_OCTET4(g.server.addr));
        off = sb_app(g.sec_uri, sizeof(g.sec_uri), off, ":");
        off = sb_app_u(g.sec_uri, sizeof(g.sec_uri), off, (uint32_t)g.sport);
    }

    if (cfg->add_builtin) {
        add_builtin_objects();
    }

#if ARKTCP_CFG_COAPS && ARKTCP_CFG_TLS
    if (g.secure != 0u) {
        arktcp_coaps_cfg_t cc;

        memset(&cc, 0, sizeof(cc));
        cc.identity = cfg->psk_identity;
        cc.psk = cfg->psk;
        cc.psk_len = cfg->psk_len;
        cc.verify = cfg->verify;
        cc.local_port = 0u;
        g.coaps = arktcp_coaps_connect(&g.server, g.sport, &cc);
        if (g.coaps == NULL) {
            return ARKTCP_ERR_CONN;
        }
        g.tx_id = arktcp_coaps_transport(g.coaps);
        if (arktcp_coap_start_transport(g.tx_id, dm_handler, NULL) !=
            ARKTCP_ERR_OK) {
            arktcp_coaps_close(g.coaps);
            g.coaps = NULL;
            g.tx_id = 0u;
            return ARKTCP_ERR_MEM;
        }
    } else
#endif
    if (arktcp_coap_start(g.lport, dm_handler, NULL) != ARKTCP_ERR_OK) {
        return ARKTCP_ERR_MEM;
    }
    g.coap_owned = 1;
    g.running = 1;
    g.next_ms = 0;
    if (cfg->bootstrap != 0u && g.bsserver.addr != 0u) {
        return arktcp_lwm2m_bootstrap();
    }
    return do_register();
}

void arktcp_lwm2m_stop(void)
{
    if (g.cur != NULL) {
        arktcp_coap_request_cancel(g.cur);
        g.cur = NULL;
    }
    if (g.coap_owned) {
        arktcp_coap_stop();
        g.coap_owned = 0;
    }
#if ARKTCP_CFG_COAPS && ARKTCP_CFG_TLS
    if (g.coaps != NULL) {
        arktcp_coaps_close(g.coaps);
        g.coaps = NULL;
        g.tx_id = 0u;
    }
#endif
    g.secure = 0u;
    g.running = 0;
    g.state = ARKTCP_LWM2M_STATE_IDLE;
    g.location[0] = '\0';
}

int arktcp_lwm2m_running(void)
{
    return g.running ? 1 : 0;
}

int arktcp_lwm2m_registered(void)
{
    return (g.state == ARKTCP_LWM2M_STATE_REGISTERED) ? 1 : 0;
}

arktcp_lwm2m_state_t arktcp_lwm2m_state(void)
{
    return g.state;
}

struct arktcp_coaps *arktcp_lwm2m_coaps(void)
{
    return g.coaps;
}

void arktcp_lwm2m_set_lifetime(uint32_t s)
{
    if (s != 0u) {
        g.lifetime_s = s;
    }
}

const char *arktcp_lwm2m_location(void)
{
    return g.location;
}

void arktcp_lwm2m_stats(arktcp_lwm2m_stats_t *out)
{
    if (out != NULL) {
        *out = g.st;
    }
}

void arktcp_lwm2m_tmr(uint32_t now_ms)
{
    g.now_ms = now_ms;
    if (!g.running) {
        return;
    }
    if (g.bs_finish_pending != 0u) {
        if (g.cur != NULL) {
            return;                    /* 等当前请求结束后再收尾 */
        }
        g.bs_finish_pending = 0u;
        (void)arktcp_lwm2m_bootstrap_done();
        return;
    }
    if (g.state == ARKTCP_LWM2M_STATE_BOOTSTRAPPING && g.cur == NULL &&
        g.bs_deadline != 0u && now_ms >= g.bs_deadline) {
        g.st.bootstrap_errors++;
        g.bs_active = 0u;
        g.bs_deadline = 0u;
        g.state = ARKTCP_LWM2M_STATE_IDLE;
        g.next_ms = now_ms + ARKTCP_CFG_LWM2M_RETRY_MS;
        return;
    }
    if (g.cur != NULL) {
        return;
    }
    if (g.next_ms == 0u) {
        return;
    }
    if (now_ms < g.next_ms) {
        return;
    }
    if (g.state == ARKTCP_LWM2M_STATE_REGISTERED) {
        (void)arktcp_lwm2m_update();
    } else if (g.state == ARKTCP_LWM2M_STATE_IDLE) {
        (void)do_register();
    }
}

#endif /* ARKTCP_CFG_LWM2M && ARKTCP_CFG_COAP */

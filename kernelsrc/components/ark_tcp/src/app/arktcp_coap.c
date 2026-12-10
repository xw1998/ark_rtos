/**
* @file arktcp_coap.c
* @brief CoAP（RFC 7252）实现：报文编解码、服务端资源回调、去重、
*        Observe（RFC 7641）、Block1/Block2（RFC 7959）与客户端重传。
*
* 单执行上下文、全静态内存、无动态分配。服务端与客户端共用一个编解码
* 临时缓冲，发送后立即拷贝进 pbuf 或去重缓存，因此不存在跨调用引用。
*/
#include "arktcp_priv.h"
#include "arktcp_coap.h"
#include "arktcp_udp.h"

#include <string.h>

/* ---------------------------------------------------------------- */
/* 内部类型                                                          */
/* ---------------------------------------------------------------- */
/** 编码输入（服务端响应与客户端请求共用）。 */
typedef struct {
    uint8_t type;
    uint8_t code;
    uint16_t msg_id;
    uint8_t token_len;
    uint8_t token[ARKTCP_COAP_TOKEN_MAX];
    const char *path;
    const char *query;
    uint16_t content_format;   /* ARKTCP_COAP_NO_UINT = 不发送 */
    uint16_t accept;
    uint8_t has_observe;
    uint32_t observe;
    uint8_t has_block1;
    uint16_t block1_num;
    uint8_t block1_more;
    uint8_t block1_szx;
    uint8_t has_block2;
    uint16_t block2_num;
    uint8_t block2_more;
    uint8_t block2_szx;
    const uint8_t *payload;
    uint16_t payload_len;
} cp_out_t;

/** 解析结果。 */
typedef struct {
    uint8_t type;
    uint8_t code;
    uint16_t msg_id;
    uint8_t token_len;
    uint8_t token[ARKTCP_COAP_TOKEN_MAX];
    char path[ARKTCP_COAP_PATH_MAX];
    char query[ARKTCP_COAP_QUERY_MAX];
    char location_path[ARKTCP_COAP_PATH_MAX];
    uint16_t content_format;
    uint16_t accept;
    uint32_t observe;
    uint8_t has_block1;
    uint16_t block1_num;
    uint8_t block1_more;
    uint8_t block1_szx;
    uint8_t has_block2;
    uint16_t block2_num;
    uint8_t block2_more;
    uint8_t block2_szx;
    const uint8_t *payload;
    uint16_t payload_len;
} cp_in_t;

typedef struct {
    uint8_t used;
    uint16_t msg_id;
    arktcp_ip4_addr_t addr;
    uint16_t port;
    uint32_t last_ms;
    uint16_t resp_len;
    uint8_t resp[ARKTCP_CFG_COAP_DEDUP_BUF];
} cp_dedup_t;

typedef struct {
    uint8_t used;
    arktcp_ip4_addr_t addr;
    uint16_t port;
    uint8_t token_len;
    uint8_t token[ARKTCP_COAP_TOKEN_MAX];
    char path[ARKTCP_COAP_PATH_MAX];
    uint32_t seq;
    uint32_t last_ms;
} cp_obs_t;

typedef struct {
    uint8_t used;
    arktcp_ip4_addr_t addr;
    uint16_t port;
    uint16_t len;
    uint8_t buf[ARKTCP_CFG_COAP_BLOCK_BUF];
} cp_block_t;

typedef struct {
    uint8_t running;
    arktcp_udp_pcb_t *pcb;
    arktcp_coap_handler_fn handler;
    void *arg;
    uint16_t next_mid;
    arktcp_coap_stats_t stats;
    cp_dedup_t dedup[ARKTCP_CFG_COAP_DEDUP];
    cp_obs_t obs[ARKTCP_CFG_COAP_OBSERVERS];
    cp_block_t block;
} cp_srv_t;

#define CP_CLI_IDLE     0u
#define CP_CLI_WAIT_ACK 1u
#define CP_CLI_WAIT_RESP 2u

struct arktcp_coap_client_req {
    uint8_t used;
    uint8_t state;
    arktcp_ip4_addr_t dst;
    uint16_t port;
    uint8_t method;
    uint16_t msg_id;
    uint8_t token_len;
    uint8_t token[ARKTCP_COAP_TOKEN_MAX];
    char path[ARKTCP_COAP_PATH_MAX];
    char query[ARKTCP_COAP_QUERY_MAX];
    uint8_t tx_id;
    uint8_t payload[ARKTCP_CFG_COAP_CLIENT_BUF];
    uint16_t payload_len;
    uint16_t content_format;
    uint16_t accept;
    uint8_t has_observe;
    uint32_t observe;
    uint8_t retries;
    uint32_t next_ms;
    uint32_t deadline_ms;
    char resp_location[ARKTCP_COAP_PATH_MAX];
    uint16_t resp_content_format;
    arktcp_coap_resp_fn cb;
    void *arg;
};

/** 外部传输通道（id 0 保留给内置 UDP）。 */
typedef struct {
    arktcp_coap_tx_fn tx;
    void *arg;
} cp_tx_t;

static cp_srv_t g_srv;
static struct arktcp_coap_client_req g_cli[ARKTCP_CFG_COAP_CLIENTS];
static arktcp_udp_pcb_t *g_cli_pcb;
static cp_tx_t g_tx[ARKTCP_CFG_COAP_TRANSPORTS];
static uint8_t g_srv_tx_id;
static uint8_t cp_buf[ARKTCP_CFG_COAP_BUF];

/* ---------------------------------------------------------------- */
/* 工具                                                              */
/* ---------------------------------------------------------------- */
static uint32_t cp_now(void)
{
    return arktcp_port_now_ms();
}

static int cp_reached(uint32_t now, uint32_t when)
{
    return (int32_t)(now - when) >= 0;
}

static uint16_t cp_seg_len(const char *s, char sep)
{
    uint16_t n = 0;
    while (s[n] != '\0' && s[n] != sep) {
        n++;
    }
    return n;
}

static void cp_path_append(char *buf, uint16_t cap, const uint8_t *seg,
                           uint16_t len)
{
    uint16_t cur = (uint16_t)strlen(buf);
    if (cur > 0u) {
        if (cur + 1u < cap) {
            buf[cur++] = '/';
        }
    }
    while (len > 0u && cur + 1u < cap) {
        buf[cur++] = (char)*seg++;
        len--;
    }
    buf[cur] = '\0';
}

static void cp_query_append(char *buf, uint16_t cap, const uint8_t *seg,
                            uint16_t len)
{
    uint16_t cur = (uint16_t)strlen(buf);
    if (cur > 0u) {
        if (cur + 1u < cap) {
            buf[cur++] = '&';
        }
    }
    while (len > 0u && cur + 1u < cap) {
        buf[cur++] = (char)*seg++;
        len--;
    }
    buf[cur] = '\0';
}

static int cp_opt_uint(const uint8_t *v, uint16_t len, uint32_t *out)
{
    uint32_t r = 0;
    uint16_t i;
    if (len > 4u) {
        return 0;
    }
    for (i = 0; i < len; i++) {
        r = (r << 8) | v[i];
    }
    *out = r;
    return 1;
}

/* ---------------------------------------------------------------- */
/* 解码                                                              */
/* ---------------------------------------------------------------- */
static int cp_parse(const uint8_t *buf, uint16_t len, cp_in_t *o)
{
    uint16_t off = 4u;
    uint32_t num = 0;
    uint16_t tkl;

    if (len < 4u || (buf[0] & 0xC0u) != 0x40u) {
        return 0;
    }
    o->type = (uint8_t)((buf[0] >> 4) & 0x03u);
    tkl = (uint16_t)(buf[0] & 0x0Fu);
    if (tkl > ARKTCP_COAP_TOKEN_MAX) {
        return 0;
    }
    o->code = buf[1];
    o->msg_id = (uint16_t)(((uint16_t)buf[2] << 8) | buf[3]);
    if ((uint32_t)off + tkl > len) {
        return 0;
    }
    o->token_len = (uint8_t)tkl;
    memset(o->token, 0, sizeof(o->token));
    memcpy(o->token, buf + off, tkl);
    off = (uint16_t)(off + tkl);

    o->path[0] = '\0';
    o->query[0] = '\0';
    o->location_path[0] = '\0';
    o->content_format = ARKTCP_COAP_NO_UINT;
    o->accept = ARKTCP_COAP_NO_UINT;
    o->observe = ARKTCP_COAP_NO_OBS;
    o->has_block1 = 0;
    o->has_block2 = 0;
    o->payload = NULL;
    o->payload_len = 0;

    while (off < len) {
        uint8_t b = buf[off++];
        uint16_t delta;
        uint16_t vlen;
        const uint8_t *v;

        if (b == 0xFFu) {
            o->payload = buf + off;
            o->payload_len = (uint16_t)(len - off);
            return 1;
        }
        delta = (uint16_t)(b >> 4);
        vlen = (uint16_t)(b & 0x0Fu);
        if (delta == 13u) {
            if (off >= len) {
                return 0;
            }
            delta = (uint16_t)(buf[off] + 13u);
            off++;
        } else if (delta == 14u) {
            if ((uint32_t)off + 2u > len) {
                return 0;
            }
            delta = (uint16_t)(((uint16_t)buf[off] << 8 | buf[off + 1]) + 269u);
            off = (uint16_t)(off + 2u);
        } else if (delta == 15u) {
            return 0;
        }
        if (vlen == 13u) {
            if (off >= len) {
                return 0;
            }
            vlen = (uint16_t)(buf[off] + 13u);
            off++;
        } else if (vlen == 14u) {
            if ((uint32_t)off + 2u > len) {
                return 0;
            }
            vlen = (uint16_t)(((uint16_t)buf[off] << 8 | buf[off + 1]) + 269u);
            off = (uint16_t)(off + 2u);
        } else if (vlen == 15u) {
            return 0;
        }
        if ((uint32_t)off + vlen > len) {
            return 0;
        }
        v = buf + off;
        num += delta;
        switch (num) {
        case ARKTCP_COAP_OPT_URI_PATH:
            cp_path_append(o->path, ARKTCP_COAP_PATH_MAX, v, vlen);
            break;
        case ARKTCP_COAP_OPT_URI_QUERY:
            cp_query_append(o->query, ARKTCP_COAP_QUERY_MAX, v, vlen);
            break;
        case ARKTCP_COAP_OPT_LOCATION_PATH:
            cp_path_append(o->location_path, ARKTCP_COAP_PATH_MAX, v, vlen);
            break;
        case ARKTCP_COAP_OPT_CONTENT_FORMAT: {
            uint32_t x = 0;
            if (cp_opt_uint(v, vlen, &x)) {
                o->content_format = (uint16_t)x;
            }
            break;
        }
        case ARKTCP_COAP_OPT_ACCEPT: {
            uint32_t x = 0;
            if (cp_opt_uint(v, vlen, &x)) {
                o->accept = (uint16_t)x;
            }
            break;
        }
        case ARKTCP_COAP_OPT_OBSERVE: {
            uint32_t x = 0;
            if (cp_opt_uint(v, vlen, &x)) {
                o->observe = x;
            }
            break;
        }
        case ARKTCP_COAP_OPT_BLOCK1:
        case ARKTCP_COAP_OPT_BLOCK2: {
            uint32_t x = 0;
            if (cp_opt_uint(v, vlen, &x)) {
                if (num == ARKTCP_COAP_OPT_BLOCK1) {
                    o->has_block1 = 1;
                    o->block1_num = (uint16_t)(x >> 4);
                    o->block1_more = (uint8_t)((x >> 3) & 1u);
                    o->block1_szx = (uint8_t)(x & 7u);
                } else {
                    o->has_block2 = 1;
                    o->block2_num = (uint16_t)(x >> 4);
                    o->block2_more = (uint8_t)((x >> 3) & 1u);
                    o->block2_szx = (uint8_t)(x & 7u);
                }
            }
            break;
        }
        default:
            break;
        }
        off = (uint16_t)(off + vlen);
    }
    return 1;
}

/* ---------------------------------------------------------------- */
/* 编码                                                              */
/* ---------------------------------------------------------------- */
/** 写选项 delta/length 的扩展字节，返回 nibble 值（<0 表示放不下）。 */
static int cp_put_ext(uint8_t *out, uint16_t cap, uint16_t *off, uint16_t v)
{
    if (v < 13u) {
        return (int)v;
    }
    if (v < 269u) {
        if (*off >= cap) {
            return -1;
        }
        out[(*off)++] = (uint8_t)(v - 13u);
        return 13;
    }
    if ((uint32_t)*off + 2u > cap) {
        return -1;
    }
    v = (uint16_t)(v - 269u);
    out[(*off)++] = (uint8_t)(v >> 8);
    out[(*off)++] = (uint8_t)v;
    return 14;
}

static int cp_put_opt(uint8_t *out, uint16_t cap, uint16_t *off,
                      uint16_t *last, uint16_t num, const void *val,
                      uint16_t vlen)
{
    uint16_t delta = (uint16_t)(num - *last);
    uint16_t o = (uint16_t)(*off + 1u);
    int dn;
    int ln;

    if (*off >= cap) {
        return 0;
    }
    dn = cp_put_ext(out, cap, &o, delta);
    if (dn < 0) {
        return 0;
    }
    ln = cp_put_ext(out, cap, &o, vlen);
    if (ln < 0) {
        return 0;
    }
    if ((uint32_t)o + vlen > cap) {
        return 0;
    }
    out[*off] = (uint8_t)(((uint8_t)dn << 4) | (uint8_t)ln);
    if (vlen > 0u && val != NULL) {
        memcpy(out + o, val, vlen);
    }
    *off = (uint16_t)(o + vlen);
    *last = num;
    return 1;
}

static uint8_t cp_uint_bytes(uint8_t *b, uint32_t v)
{
    if (v == 0u) {
        return 0;
    }
    if (v <= 0xFFu) {
        b[0] = (uint8_t)v;
        return 1;
    }
    if (v <= 0xFFFFu) {
        b[0] = (uint8_t)(v >> 8);
        b[1] = (uint8_t)v;
        return 2;
    }
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
    return 4;
}

static uint16_t cp_encode(uint8_t *out, uint16_t cap, const cp_out_t *m)
{
    uint16_t off = 4u;
    uint16_t last = 0u;
    uint8_t v[8];
    uint8_t vlen;

    if (cap < 4u || m->token_len > ARKTCP_COAP_TOKEN_MAX) {
        return 0;
    }
    memset(out, 0, 4u);
    out[0] = (uint8_t)(0x40u | ((m->type & 0x03u) << 4) | m->token_len);
    out[1] = m->code;
    out[2] = (uint8_t)(m->msg_id >> 8);
    out[3] = (uint8_t)m->msg_id;
    if ((uint32_t)off + m->token_len > cap) {
        return 0;
    }
    memcpy(out + off, m->token, m->token_len);
    off = (uint16_t)(off + m->token_len);

    if (m->has_observe) {
        vlen = cp_uint_bytes(v, m->observe);
        if (!cp_put_opt(out, cap, &off, &last, ARKTCP_COAP_OPT_OBSERVE, v, vlen)) {
            return 0;
        }
    }
    if (m->path != NULL) {
        const char *s = m->path;
        while (*s != '\0') {
            uint16_t sl;
            if (*s == '/') {
                s++;
                continue;
            }
            sl = cp_seg_len(s, '/');
            if (!cp_put_opt(out, cap, &off, &last, ARKTCP_COAP_OPT_URI_PATH, s, sl)) {
                return 0;
            }
            s += sl;
        }
    }
    if (m->content_format != ARKTCP_COAP_NO_UINT) {
        vlen = cp_uint_bytes(v, m->content_format);
        if (!cp_put_opt(out, cap, &off, &last, ARKTCP_COAP_OPT_CONTENT_FORMAT,
                        v, vlen)) {
            return 0;
        }
    }
    if (m->query != NULL && m->query[0] != '\0') {
        const char *s = m->query;
        while (*s != '\0') {
            uint16_t sl;
            if (*s == '&') {
                s++;
                continue;
            }
            sl = cp_seg_len(s, '&');
            if (!cp_put_opt(out, cap, &off, &last, ARKTCP_COAP_OPT_URI_QUERY, s, sl)) {
                return 0;
            }
            s += sl;
        }
    }
    if (m->accept != ARKTCP_COAP_NO_UINT) {
        vlen = cp_uint_bytes(v, m->accept);
        if (!cp_put_opt(out, cap, &off, &last, ARKTCP_COAP_OPT_ACCEPT, v, vlen)) {
            return 0;
        }
    }
    if (m->has_block2) {
        uint32_t x = (uint32_t)m->block2_num << 4;
        x |= (uint32_t)((m->block2_more & 1u) << 3);
        x |= (uint32_t)(m->block2_szx & 7u);
        vlen = cp_uint_bytes(v, x);
        if (!cp_put_opt(out, cap, &off, &last, ARKTCP_COAP_OPT_BLOCK2, v, vlen)) {
            return 0;
        }
    }
    if (m->has_block1) {
        uint32_t x = (uint32_t)m->block1_num << 4;
        x |= (uint32_t)((m->block1_more & 1u) << 3);
        x |= (uint32_t)(m->block1_szx & 7u);
        vlen = cp_uint_bytes(v, x);
        if (!cp_put_opt(out, cap, &off, &last, ARKTCP_COAP_OPT_BLOCK1, v, vlen)) {
            return 0;
        }
    }
    if (m->payload_len > 0u && m->payload != NULL) {
        if ((uint32_t)off + 1u + m->payload_len > cap) {
            return 0;
        }
        out[off++] = 0xFFu;
        memcpy(out + off, m->payload, m->payload_len);
        off = (uint16_t)(off + m->payload_len);
    }
    return off;
}

/* ---------------------------------------------------------------- */
/* 服务端：去重 / 观察者                                             */
/* ---------------------------------------------------------------- */
static cp_dedup_t *cp_dedup_find(const arktcp_ip4_addr_t *addr, uint16_t port,
                                 uint16_t msg_id)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_COAP_DEDUP; i++) {
        cp_dedup_t *d = &g_srv.dedup[i];
        if (d->used != 0u && d->msg_id == msg_id && d->port == port &&
            ARKTCP_IP4_ADDR_EQ(&d->addr, addr)) {
            return d;
        }
    }
    return NULL;
}

static void cp_dedup_store(const arktcp_ip4_addr_t *addr, uint16_t port,
                           uint16_t msg_id, const uint8_t *resp,
                           uint16_t len, uint32_t now)
{
    cp_dedup_t *d = cp_dedup_find(addr, port, msg_id);
    uint8_t i;
    if (len > ARKTCP_CFG_COAP_DEDUP_BUF) {
        return;                    /* 超长响应不缓存，重复请求重新处理 */
    }
    if (d == NULL) {
        for (i = 0; i < ARKTCP_CFG_COAP_DEDUP; i++) {
            if (g_srv.dedup[i].used == 0u) {
                d = &g_srv.dedup[i];
                break;
            }
        }
    }
    if (d == NULL) {
        /* 槽位耗尽：替换最旧的一项 */
        d = &g_srv.dedup[0];
        for (i = 1; i < ARKTCP_CFG_COAP_DEDUP; i++) {
            if ((int32_t)(g_srv.dedup[i].last_ms - d->last_ms) < 0) {
                d = &g_srv.dedup[i];
            }
        }
    }
    d->used = 1;
    d->msg_id = msg_id;
    d->addr = *addr;
    d->port = port;
    d->last_ms = now;
    d->resp_len = len;
    memcpy(d->resp, resp, len);
}

static cp_obs_t *cp_obs_find(const arktcp_ip4_addr_t *addr, uint16_t port,
                             const char *path)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_COAP_OBSERVERS; i++) {
        cp_obs_t *o = &g_srv.obs[i];
        if (o->used != 0u && o->port == port && ARKTCP_IP4_ADDR_EQ(&o->addr, addr) &&
            strcmp(o->path, path) == 0) {
            return o;
        }
    }
    return NULL;
}

static cp_obs_t *cp_obs_add(const arktcp_ip4_addr_t *addr, uint16_t port,
                            const char *path, const uint8_t *token,
                            uint8_t token_len)
{
    cp_obs_t *o = cp_obs_find(addr, port, path);
    uint8_t i;
    if (o == NULL) {
        for (i = 0; i < ARKTCP_CFG_COAP_OBSERVERS; i++) {
            if (g_srv.obs[i].used == 0u) {
                o = &g_srv.obs[i];
                break;
            }
        }
    }
    if (o == NULL) {
        return NULL;
    }
    o->used = 1;
    o->addr = *addr;
    o->port = port;
    o->token_len = token_len;
    memcpy(o->token, token, token_len);
    (void)strncpy(o->path, path, ARKTCP_COAP_PATH_MAX - 1u);
    o->path[ARKTCP_COAP_PATH_MAX - 1u] = '\0';
    o->seq = 0;
    o->last_ms = cp_now();
    return o;
}

static void cp_obs_remove(const arktcp_ip4_addr_t *addr, uint16_t port,
                          const char *path)
{
    cp_obs_t *o = cp_obs_find(addr, port, path);
    if (o != NULL) {
        o->used = 0;
    }
}

/* ---------------------------------------------------------------- */
/* 发送：内置 UDP 或外部传输                                        */
/* ---------------------------------------------------------------- */
/**
 * 把一段已编码的 CoAP 报文交给传输层。tx_id 为 0 时走内置 UDP（pcb 可为
 * 客户端或服务端 PCB），否则调用注册的外部传输函数。
 */
static int cp_send_raw(arktcp_udp_pcb_t *pcb, uint8_t tx_id,
                       const uint8_t *buf, uint16_t len,
                       const arktcp_ip4_addr_t *dst, uint16_t port)
{
    if (tx_id != 0u) {
        if (tx_id >= (uint8_t)ARKTCP_CFG_COAP_TRANSPORTS ||
            g_tx[tx_id].tx == NULL) {
            return 0;
        }
        return g_tx[tx_id].tx(g_tx[tx_id].arg, dst, port, buf, len) ==
                       ARKTCP_ERR_OK ? 1 : 0;
    }
    if (pcb == NULL) {
        return 0;
    }
    {
        arktcp_pbuf_t *p = arktcp_pbuf_alloc_ram(len);

        if (p == NULL) {
            return 0;
        }
        memcpy(p->payload, buf, len);
        p->len = len;
        p->tot_len = len;
        if (arktcp_udp_sendto(pcb, p, dst, port) != ARKTCP_ERR_OK) {
            return 0;
        }
    }
    return 1;
}

/* ---------------------------------------------------------------- */
/* 服务端：发送                                                      */
/* ---------------------------------------------------------------- */
static int cp_srv_send(const cp_out_t *m, const arktcp_ip4_addr_t *dst,
                       uint16_t port, uint8_t *cache, uint16_t *cache_len)
{
    uint16_t len = cp_encode(cp_buf, (uint16_t)sizeof(cp_buf), m);

    if (len == 0u) {
        g_srv.stats.errors++;
        return 0;
    }
    if (!cp_send_raw(g_srv.pcb, g_srv_tx_id, cp_buf, len, dst, port)) {
        g_srv.stats.errors++;
        return 0;
    }
    if (cache != NULL && cache_len != NULL) {
        memcpy(cache, cp_buf, len);
        *cache_len = len;
    }
    return 1;
}

/** 编码并发送空 ACK / RST（无 token、无选项）到指定传输。 */
static int cp_send_control_raw(uint8_t type, uint16_t msg_id,
                               const arktcp_ip4_addr_t *dst, uint16_t port,
                               arktcp_udp_pcb_t *pcb, uint8_t tx_id)
{
    cp_out_t m;
    uint16_t len;

    memset(&m, 0, sizeof(m));
    m.type = type;
    m.code = 0;
    m.msg_id = msg_id;
    m.content_format = ARKTCP_COAP_NO_UINT;
    m.accept = ARKTCP_COAP_NO_UINT;
    len = cp_encode(cp_buf, (uint16_t)sizeof(cp_buf), &m);
    if (len == 0u) {
        g_srv.stats.errors++;
        return 0;
    }
    if (!cp_send_raw(pcb, tx_id, cp_buf, len, dst, port)) {
        g_srv.stats.errors++;
        return 0;
    }
    return 1;
}

/** 服务端发送空 ACK / RST。 */
static void cp_send_control(uint8_t type, uint16_t msg_id,
                            const arktcp_ip4_addr_t *dst, uint16_t port)
{
    (void)cp_send_control_raw(type, msg_id, dst, port, g_srv.pcb,
                              g_srv_tx_id);
}

/* ---------------------------------------------------------------- */
/* 服务端：请求处理                                                  */
/* ---------------------------------------------------------------- */
static void cp_handle(const cp_in_t *rq, const arktcp_ip4_addr_t *addr,
                      uint16_t port)
{
    arktcp_coap_req_t view;
    arktcp_coap_resp_t rsp;
    cp_out_t out;
    const uint8_t *body = rq->payload;
    uint16_t body_len = rq->payload_len;
    uint32_t now = cp_now();

    g_srv.stats.requests++;
    memset(&view, 0, sizeof(view));
    view.src = *addr;
    view.src_port = port;
    view.type = rq->type;
    view.code = rq->code;
    view.msg_id = rq->msg_id;
    view.token_len = rq->token_len;
    memcpy(view.token, rq->token, rq->token_len);
    memcpy(view.path, rq->path, sizeof(view.path));
    memcpy(view.query, rq->query, sizeof(view.query));
    view.content_format = rq->content_format;
    view.accept = rq->accept;
    view.observe = rq->observe;
    view.has_block1 = rq->has_block1;
    view.block1_num = rq->block1_num;
    view.block1_more = rq->block1_more;
    view.block1_szx = rq->block1_szx;
    view.has_block2 = rq->has_block2;
    view.block2_num = rq->block2_num;
    view.block2_more = rq->block2_more;
    view.block2_szx = rq->block2_szx;

    memset(&out, 0, sizeof(out));
    out.type = (rq->type == ARKTCP_COAP_TYPE_CON) ? ARKTCP_COAP_TYPE_ACK
                                                  : ARKTCP_COAP_TYPE_NON;
    out.msg_id = (rq->type == ARKTCP_COAP_TYPE_CON) ? rq->msg_id
                                                    : g_srv.next_mid++;
    out.token_len = rq->token_len;
    memcpy(out.token, rq->token, rq->token_len);
    out.content_format = ARKTCP_COAP_NO_UINT;
    out.accept = ARKTCP_COAP_NO_UINT;

    /* Block1：非末块只回 2.31 Continue，末块把重组结果交给 handler */
    if (rq->has_block1) {
        uint16_t bsz = (uint16_t)(16u << (rq->block1_szx & 7u));
        uint32_t off = (uint32_t)rq->block1_num * bsz;

        if ((uint32_t)off + body_len > ARKTCP_CFG_COAP_BLOCK_BUF) {
            out.code = ARKTCP_COAP_413_TOO_LARGE;
            goto send;
        }
        if (rq->block1_num == 0u) {
            g_srv.block.len = 0;
            g_srv.block.used = 1;
            g_srv.block.addr = *addr;
            g_srv.block.port = port;
        }
        if (g_srv.block.used == 0u || off != g_srv.block.len ||
            !ARKTCP_IP4_ADDR_EQ(&g_srv.block.addr, addr) ||
            g_srv.block.port != port) {
            g_srv.block.used = 0;
            out.code = ARKTCP_COAP_400_BAD_REQUEST;
            goto send;
        }
        if (body_len > 0u) {
            memcpy(g_srv.block.buf + off, body, body_len);
        }
        g_srv.block.len = (uint16_t)(off + body_len);
        if (rq->block1_more != 0u) {
            out.code = ARKTCP_COAP_231_CONTINUE;
            out.has_block1 = 1;
            out.block1_num = rq->block1_num;
            out.block1_more = 1;
            out.block1_szx = rq->block1_szx;
            goto send;
        }
        body = g_srv.block.buf;
        body_len = g_srv.block.len;
        g_srv.block.used = 0;
    }

    memset(&rsp, 0, sizeof(rsp));
    rsp.code = ARKTCP_COAP_205_CONTENT;
    rsp.content_format = ARKTCP_COAP_NO_UINT;
    rsp.payload = NULL;
    rsp.payload_len = 0;

    if (g_srv.handler == NULL) {
        rsp.code = ARKTCP_COAP_404_NOT_FOUND;
        rsp.payload = NULL;
        rsp.payload_len = 0;
    } else {
        view.payload = body;
        view.payload_len = body_len;
        if (g_srv.handler(&view, &rsp, g_srv.arg) != 0) {
            rsp.code = ARKTCP_COAP_500_INTERNAL;
            rsp.payload = NULL;
            rsp.payload_len = 0;
            rsp.content_format = ARKTCP_COAP_NO_UINT;
        }
    }

    out.code = rsp.code;
    out.content_format = rsp.content_format;

    /* Observe 登记 / 注销（仅成功响应） */
    if (rq->observe != ARKTCP_COAP_NO_OBS && rsp.code < 128u) {
        if (rq->observe == 0u) {
            cp_obs_t *o = cp_obs_add(addr, port, rq->path, rq->token,
                                     rq->token_len);
            if (o != NULL) {
                out.has_observe = 1;
                out.observe = o->seq;
            }
        } else {
            cp_obs_remove(addr, port, rq->path);
        }
    }

    /* Block2：响应体超出块大小或客户端显式请求分块时按请求切片 */
    {
        uint32_t bsz;
        uint32_t off;

        if (rq->has_block2) {
            bsz = (uint32_t)16u << (rq->block2_szx & 7u);
        } else {
            bsz = ARKTCP_CFG_COAP_BLOCK_SIZE;
        }
        if (bsz == 0u) {
            bsz = 64u;
        }
        if (rsp.payload_len > 0u && rsp.payload == NULL) {
            rsp.payload_len = 0;
        }
        if (rq->has_block2 || (uint32_t)rsp.payload_len > bsz) {
            uint32_t num = rq->has_block2 ? (uint32_t)rq->block2_num : 0u;
            uint32_t more;
            uint8_t szx = 0;

            off = num * bsz;
            if (off >= (uint32_t)rsp.payload_len && rsp.payload_len > 0u) {
                out.code = ARKTCP_COAP_400_BAD_REQUEST;
                out.payload = NULL;
                out.payload_len = 0;
                goto send;
            }
            more = (off + bsz < (uint32_t)rsp.payload_len) ? 1u : 0u;
            while ((((uint32_t)16u) << szx) < bsz && szx < 6u) {
                szx++;
            }
            out.has_block2 = 1;
            out.block2_num = (uint16_t)num;
            out.block2_more = (uint8_t)more;
            out.block2_szx = szx;
            out.payload = (const uint8_t *)rsp.payload + off;
            out.payload_len = (uint16_t)((uint32_t)rsp.payload_len - off > bsz
                                             ? bsz
                                             : (uint32_t)rsp.payload_len - off);
            goto send;
        }
    }

    out.payload = (const uint8_t *)rsp.payload;
    out.payload_len = rsp.payload_len;

send:
    {
        uint8_t cache[ARKTCP_CFG_COAP_DEDUP_BUF];
        uint16_t cache_len = 0;
        uint8_t ok;

        if (rq->type == ARKTCP_COAP_TYPE_CON) {
            ok = (uint8_t)cp_srv_send(&out, addr, port, cache, &cache_len);
        } else {
            ok = (uint8_t)cp_srv_send(&out, addr, port, NULL, NULL);
        }
        if (ok != 0u) {
            g_srv.stats.responses++;
            if (rq->type == ARKTCP_COAP_TYPE_CON && cache_len > 0u) {
                cp_dedup_store(addr, port, rq->msg_id, cache, cache_len, now);
            }
        }
    }
}

/** 服务端输入核心：无论报文来自 UDP PCB 还是外部传输（如 DTLS）。 */
static void cp_srv_input(const arktcp_ip4_addr_t *addr, uint16_t port,
                         const uint8_t *buf, uint16_t len)
{
    cp_in_t rq;

    if (!cp_parse(buf, len, &rq)) {
        g_srv.stats.errors++;
        return;
    }
    if (rq.type == ARKTCP_COAP_TYPE_ACK || rq.type == ARKTCP_COAP_TYPE_RST) {
        return;                    /* 本端不主动发 CON，忽略确认类报文 */
    }
    if (rq.code == 0u || rq.code > ARKTCP_COAP_DELETE) {
        /* 无法识别的 code：CON 回 RST，NON 丢弃 */
        if (rq.type == ARKTCP_COAP_TYPE_CON) {
            cp_send_control(ARKTCP_COAP_TYPE_RST, rq.msg_id, addr, port);
        } else {
            g_srv.stats.errors++;
        }
        return;
    }
    if (rq.type == ARKTCP_COAP_TYPE_CON) {
        cp_dedup_t *d = cp_dedup_find(addr, port, rq.msg_id);
        if (d != NULL) {
            g_srv.stats.duplicates++;
            if (d->resp_len > 0u) {
                (void)cp_send_raw(g_srv.pcb, g_srv_tx_id, d->resp,
                                  d->resp_len, addr, port);
            }
            return;
        }
    }
    cp_handle(&rq, addr, port);
}

/* ---------------------------------------------------------------- */
/* 客户端                                                            */
/* ---------------------------------------------------------------- */
/* 服务端 UDP PCB 回调：只做 pbuf 拷贝，转交 cp_srv_input。 */
static void cp_server_recv(void *arg, arktcp_udp_pcb_t *pcb,
                           arktcp_pbuf_t *p, const arktcp_ip4_addr_t *addr,
                           uint16_t port)
{
    uint16_t len;
    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(pcb);

    if (p->tot_len > (uint16_t)sizeof(cp_buf)) {
        g_srv.stats.errors++;
        arktcp_pbuf_free(p);
        return;
    }
    len = p->tot_len;
    (void)arktcp_pbuf_copy_partial(p, cp_buf, len, 0);
    arktcp_pbuf_free(p);
    cp_srv_input(addr, port, cp_buf, len);
}

/* ---------------------------------------------------------------- */
/* 客户端输入                                                        */
/* ---------------------------------------------------------------- */
static void cp_client_recv(void *arg, arktcp_udp_pcb_t *pcb,
                           arktcp_pbuf_t *p, const arktcp_ip4_addr_t *addr,
                           uint16_t port);

static int cp_cli_ensure_pcb(void)
{
    if (g_cli_pcb != NULL) {
        return 1;
    }
    g_cli_pcb = arktcp_udp_new();
    if (g_cli_pcb == NULL) {
        return 0;
    }
    arktcp_udp_recv(g_cli_pcb, cp_client_recv, NULL);
    if (arktcp_udp_bind(g_cli_pcb, NULL, 0) != ARKTCP_ERR_OK) {
        arktcp_udp_remove(g_cli_pcb);
        g_cli_pcb = NULL;
        return 0;
    }
    return 1;
}

static void cp_cli_release(arktcp_coap_client_req_t *r)
{
    r->used = 0;
    r->state = CP_CLI_IDLE;
    r->payload_len = 0;
    r->cb = NULL;
    r->arg = NULL;
}

static void cp_cli_finish(arktcp_coap_client_req_t *r, int err, uint8_t code,
                          const uint8_t *payload, uint16_t len)
{
    arktcp_coap_resp_fn cb = r->cb;
    void *arg = r->arg;
    cp_cli_release(r);
    if (cb != NULL) {
        cb(r, err, code, payload, len, arg);
    }
}

static arktcp_err_t cp_cli_transmit(arktcp_coap_client_req_t *r)
{
    cp_out_t m;
    uint16_t len;

    if (r->tx_id == 0u && !cp_cli_ensure_pcb()) {
        return ARKTCP_ERR_MEM;
    }
    memset(&m, 0, sizeof(m));
    m.type = ARKTCP_COAP_TYPE_CON;
    m.code = r->method;
    m.msg_id = r->msg_id;
    m.token_len = r->token_len;
    memcpy(m.token, r->token, r->token_len);
    m.path = r->path;
    m.query = r->query[0] != '\0' ? r->query : NULL;
    m.content_format = r->payload_len > 0u ? r->content_format
                                           : ARKTCP_COAP_NO_UINT;
    m.accept = r->accept;
    m.has_observe = r->has_observe;
    m.observe = r->observe;
    m.payload = r->payload_len > 0u ? r->payload : NULL;
    m.payload_len = r->payload_len;

    len = cp_encode(cp_buf, (uint16_t)sizeof(cp_buf), &m);
    if (len == 0u) {
        return ARKTCP_ERR_BUF;
    }
    if (!cp_send_raw(g_cli_pcb, r->tx_id, cp_buf, len, &r->dst, r->port)) {
        return ARKTCP_ERR_RTE;
    }
    return ARKTCP_ERR_OK;
}

/** 客户端输入核心：无论报文来自 UDP PCB 还是外部传输（如 DTLS）。 */
static void cp_cli_input(const arktcp_ip4_addr_t *addr, uint16_t port,
                         const uint8_t *buf, uint16_t len)
{
    cp_in_t msg;
    uint8_t i;

    if (!cp_parse(buf, len, &msg)) {
        return;
    }
    for (i = 0; i < ARKTCP_CFG_COAP_CLIENTS; i++) {
        arktcp_coap_client_req_t *r = &g_cli[i];
        if (r->used == 0u || r->port != port ||
            !ARKTCP_IP4_ADDR_EQ(&r->dst, addr)) {
            continue;
        }
        if ((msg.type == ARKTCP_COAP_TYPE_ACK ||
             msg.type == ARKTCP_COAP_TYPE_RST) &&
            msg.msg_id == r->msg_id && r->state == CP_CLI_WAIT_ACK) {
            if (msg.type == ARKTCP_COAP_TYPE_RST) {
                g_srv.stats.client_rst++;
                cp_cli_finish(r, ARKTCP_ERR_RST, 0, NULL, 0);
                return;
            }
            if (msg.code == 0u) {
                /* 空 ACK：对端已收下，等待独立响应 */
                r->state = CP_CLI_WAIT_RESP;
                r->deadline_ms = cp_now() + ARKTCP_CFG_COAP_EXCHANGE_MS;
                return;
            }
        }
        if (msg.code >= 64u && msg.token_len == r->token_len &&
            memcmp(msg.token, r->token, r->token_len) == 0) {
            uint8_t code = msg.code;
            const uint8_t *body = msg.payload;
            uint16_t blen = msg.payload_len;
            (void)strncpy(r->resp_location, msg.location_path,
                          ARKTCP_COAP_PATH_MAX - 1u);
            r->resp_location[ARKTCP_COAP_PATH_MAX - 1u] = '\0';
            r->resp_content_format = msg.content_format;
            if (msg.type == ARKTCP_COAP_TYPE_CON) {
                (void)cp_send_control_raw(ARKTCP_COAP_TYPE_ACK, msg.msg_id,
                                          addr, port, g_cli_pcb, r->tx_id);
            }
            cp_cli_finish(r, 0, code, body, blen);
            return;
        }
    }
}

/** 客户端 UDP PCB 回调：只做 pbuf 拷贝，转交 cp_cli_input。 */
static void cp_client_recv(void *arg, arktcp_udp_pcb_t *pcb,
                           arktcp_pbuf_t *p, const arktcp_ip4_addr_t *addr,
                           uint16_t port)
{
    uint16_t len;
    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(pcb);

    if (p->tot_len > (uint16_t)sizeof(cp_buf)) {
        arktcp_pbuf_free(p);
        return;
    }
    len = p->tot_len;
    (void)arktcp_pbuf_copy_partial(p, cp_buf, len, 0);
    arktcp_pbuf_free(p);
    cp_cli_input(addr, port, cp_buf, len);
}

arktcp_coap_client_req_t *arktcp_coap_request(const arktcp_ip4_addr_t *dst,
                                              uint16_t port, uint8_t method,
                                              const char *path,
                                              arktcp_coap_resp_fn cb,
                                              void *arg)
{
    uint8_t i;
    arktcp_coap_client_req_t *r = NULL;

    if (dst == NULL || path == NULL || method < ARKTCP_COAP_GET ||
        method > ARKTCP_COAP_DELETE) {
        return NULL;
    }
    if (cp_seg_len(path, '\0') >= ARKTCP_COAP_PATH_MAX) {
        return NULL;
    }
    for (i = 0; i < ARKTCP_CFG_COAP_CLIENTS; i++) {
        if (g_cli[i].used == 0u) {
            r = &g_cli[i];
            break;
        }
    }
    if (r == NULL) {
        return NULL;
    }
    memset(r, 0, sizeof(*r));
    r->used = 1;
    r->dst = *dst;
    r->port = (port == 0u) ? ARKTCP_COAP_PORT : port;
    r->method = method;
    r->msg_id = (uint16_t)arktcp_next_id();
    r->token_len = 2;
    r->token[0] = (uint8_t)(r->msg_id >> 8);
    r->token[1] = (uint8_t)(r->msg_id ^ 0x5Au);
    (void)strncpy(r->path, path, ARKTCP_COAP_PATH_MAX - 1u);
    r->content_format = ARKTCP_COAP_CT_TEXT;
    r->accept = ARKTCP_COAP_NO_UINT;
    r->cb = cb;
    r->arg = arg;
    return r;
}

arktcp_err_t arktcp_coap_request_payload(arktcp_coap_client_req_t *req,
                                         const void *data, uint16_t len,
                                         uint16_t content_format)
{
    if (req == NULL || req->state != CP_CLI_IDLE || req->used == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (len > (uint16_t)sizeof(req->payload)) {
        return ARKTCP_ERR_MEM;
    }
    if (len > 0u && data != NULL) {
        memcpy(req->payload, data, len);
    }
    req->payload_len = len;
    req->content_format = content_format;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_coap_request_accept(arktcp_coap_client_req_t *req,
                                        uint16_t content_format)
{
    if (req == NULL || req->used == 0u || req->state != CP_CLI_IDLE) {
        return ARKTCP_ERR_VAL;
    }
    req->accept = content_format;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_coap_request_query(arktcp_coap_client_req_t *req,
                                       const char *query)
{
    if (req == NULL || query == NULL || req->used == 0u ||
        req->state != CP_CLI_IDLE) {
        return ARKTCP_ERR_VAL;
    }
    if (cp_seg_len(query, '\0') >= ARKTCP_COAP_QUERY_MAX) {
        return ARKTCP_ERR_MEM;
    }
    (void)strncpy(req->query, query, ARKTCP_COAP_QUERY_MAX - 1u);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_coap_request_observe(arktcp_coap_client_req_t *req,
                                         uint32_t value)
{
    if (req == NULL || req->used == 0u || req->state != CP_CLI_IDLE) {
        return ARKTCP_ERR_VAL;
    }
    req->has_observe = 1;
    req->observe = value;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_coap_request_send(arktcp_coap_client_req_t *req)
{
    arktcp_err_t err;

    if (req == NULL || req->used == 0u || req->state != CP_CLI_IDLE) {
        return ARKTCP_ERR_VAL;
    }
    err = cp_cli_transmit(req);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    req->state = CP_CLI_WAIT_ACK;
    req->retries = 0;
    req->next_ms = cp_now() + ARKTCP_CFG_COAP_ACK_TIMEOUT_MS;
    g_srv.stats.client_sent++;
    return ARKTCP_ERR_OK;
}

void arktcp_coap_request_cancel(arktcp_coap_client_req_t *req)
{
    if (req != NULL && req->used != 0u) {
        cp_cli_release(req);
    }
}

/* ---------------------------------------------------------------- */
/* 定时                                                              */
/* ---------------------------------------------------------------- */
void arktcp_coap_tmr(uint32_t now_ms)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_COAP_CLIENTS; i++) {
        arktcp_coap_client_req_t *r = &g_cli[i];
        if (r->used == 0u) {
            continue;
        }
        if (r->state == CP_CLI_WAIT_ACK) {
            if (!cp_reached(now_ms, r->next_ms)) {
                continue;
            }
            if (r->retries >= ARKTCP_CFG_COAP_MAX_RETRANSMIT) {
                g_srv.stats.client_timeout++;
                cp_cli_finish(r, ARKTCP_ERR_TIMEOUT, 0, NULL, 0);
                continue;
            }
            if (cp_cli_transmit(r) != ARKTCP_ERR_OK) {
                g_srv.stats.client_timeout++;
                cp_cli_finish(r, ARKTCP_ERR_RTE, 0, NULL, 0);
                continue;
            }
            r->retries++;
            g_srv.stats.client_retrans++;
            r->next_ms = now_ms +
                         ((uint32_t)ARKTCP_CFG_COAP_ACK_TIMEOUT_MS << (r->retries));
        } else if (r->state == CP_CLI_WAIT_RESP) {
            if (cp_reached(now_ms, r->deadline_ms)) {
                g_srv.stats.client_timeout++;
                cp_cli_finish(r, ARKTCP_ERR_TIMEOUT, 0, NULL, 0);
            }
        } else {
            cp_cli_release(r);
        }
    }

    for (i = 0; i < ARKTCP_CFG_COAP_DEDUP; i++) {
        cp_dedup_t *d = &g_srv.dedup[i];
        if (d->used != 0u && cp_reached(now_ms, d->last_ms + ARKTCP_CFG_COAP_DEDUP_MS)) {
            d->used = 0;
            d->resp_len = 0;
        }
    }
    for (i = 0; i < ARKTCP_CFG_COAP_OBSERVERS; i++) {
        cp_obs_t *o = &g_srv.obs[i];
        if (o->used != 0u && cp_reached(now_ms, o->last_ms + ARKTCP_CFG_COAP_OBSERVE_MS)) {
            o->used = 0;
        }
    }
}

/* ---------------------------------------------------------------- */
/* 对外                                                              */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_coap_init(void)
{
    memset(&g_srv, 0, sizeof(g_srv));
    memset(g_cli, 0, sizeof(g_cli));
    memset(g_tx, 0, sizeof(g_tx));
    g_cli_pcb = NULL;
    g_srv_tx_id = 0u;
    g_srv.next_mid = 0x1000u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_coap_set_transport(uint8_t id, arktcp_coap_tx_fn tx,
                                       void *arg)
{
    if (id == 0u || id >= (uint8_t)ARKTCP_CFG_COAP_TRANSPORTS) {
        return ARKTCP_ERR_VAL;
    }
    g_tx[id].tx = tx;
    g_tx[id].arg = arg;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_coap_request_transport(arktcp_coap_client_req_t *req,
                                           uint8_t id)
{
    if (req == NULL || req->used == 0u || req->state != CP_CLI_IDLE) {
        return ARKTCP_ERR_VAL;
    }
    if (id != 0u &&
        (id >= (uint8_t)ARKTCP_CFG_COAP_TRANSPORTS || g_tx[id].tx == NULL)) {
        return ARKTCP_ERR_VAL;
    }
    req->tx_id = id;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_coap_start_transport(uint8_t id,
                                         arktcp_coap_handler_fn handler,
                                         void *arg)
{
    if (id == 0u || id >= (uint8_t)ARKTCP_CFG_COAP_TRANSPORTS ||
        g_tx[id].tx == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (g_srv.pcb != NULL) {
        arktcp_udp_remove(g_srv.pcb);
        g_srv.pcb = NULL;
    }
    memset(g_srv.dedup, 0, sizeof(g_srv.dedup));
    memset(g_srv.obs, 0, sizeof(g_srv.obs));
    memset(&g_srv.block, 0, sizeof(g_srv.block));
    g_srv.handler = handler;
    g_srv.arg = arg;
    g_srv_tx_id = id;
    g_srv.running = 1;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_coap_client_input(const arktcp_ip4_addr_t *src,
                                      uint16_t port, const uint8_t *buf,
                                      uint16_t len)
{
    if (src == NULL || (buf == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    cp_cli_input(src, port, buf, len);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_coap_server_input(const arktcp_ip4_addr_t *src,
                                      uint16_t port, const uint8_t *buf,
                                      uint16_t len)
{
    if (src == NULL || (buf == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    if (g_srv.running == 0u) {
        return ARKTCP_ERR_CLSD;
    }
    cp_srv_input(src, port, buf, len);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_coap_start(uint16_t port, arktcp_coap_handler_fn handler,
                               void *arg)
{
    arktcp_udp_pcb_t *pcb;

    if (port == 0u) {
        port = (uint16_t)ARKTCP_CFG_COAP_PORT;
    }
    if (g_srv.pcb != NULL) {
        arktcp_udp_remove(g_srv.pcb);
        g_srv.pcb = NULL;
    }
    memset(g_srv.dedup, 0, sizeof(g_srv.dedup));
    memset(g_srv.obs, 0, sizeof(g_srv.obs));
    memset(&g_srv.block, 0, sizeof(g_srv.block));

    pcb = arktcp_udp_new();
    if (pcb == NULL) {
        return ARKTCP_ERR_MEM;
    }
    arktcp_udp_recv(pcb, cp_server_recv, NULL);
    {
        arktcp_ip4_addr_t any;
        ARKTCP_IP4_ADDR_ANY(&any);
        if (arktcp_udp_bind(pcb, &any, port) != ARKTCP_ERR_OK) {
            arktcp_udp_remove(pcb);
            return ARKTCP_ERR_USE;
        }
    }
    g_srv.pcb = pcb;
    g_srv.handler = handler;
    g_srv.arg = arg;
    g_srv_tx_id = 0u;
    g_srv.running = 1;
    return ARKTCP_ERR_OK;
}

void arktcp_coap_stop(void)
{
    if (g_srv.pcb != NULL) {
        arktcp_udp_remove(g_srv.pcb);
        g_srv.pcb = NULL;
    }
    g_srv.running = 0;
    g_srv.handler = NULL;
    g_srv_tx_id = 0u;
    memset(g_srv.obs, 0, sizeof(g_srv.obs));
    memset(&g_srv.block, 0, sizeof(g_srv.block));
}

int arktcp_coap_running(void)
{
    return g_srv.running != 0u;
}

uint16_t arktcp_coap_observer_count(void)
{
    uint16_t n = 0;
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_COAP_OBSERVERS; i++) {
        if (g_srv.obs[i].used != 0u) {
            n++;
        }
    }
    return n;
}

int arktcp_coap_notify(const char *path, const void *payload,
                       uint16_t payload_len, uint16_t content_format)
{
    cp_out_t m;
    uint8_t i;
    int sent = 0;
    uint16_t dport = 0;
    arktcp_ip4_addr_t daddr;

    if (path == NULL || g_srv.running == 0u) {
        return 0;
    }
    for (i = 0; i < ARKTCP_CFG_COAP_OBSERVERS; i++) {
        cp_obs_t *o = &g_srv.obs[i];
        if (o->used == 0u || strcmp(o->path, path) != 0) {
            continue;
        }
        memset(&m, 0, sizeof(m));
        o->seq++;
        m.type = ARKTCP_COAP_TYPE_NON;
        m.code = ARKTCP_COAP_205_CONTENT;
        m.msg_id = g_srv.next_mid++;
        m.token_len = o->token_len;
        memcpy(m.token, o->token, o->token_len);
        m.path = NULL;
        m.content_format = content_format;
        m.accept = ARKTCP_COAP_NO_UINT;
        m.has_observe = 1;
        m.observe = o->seq;
        m.payload = (const uint8_t *)payload;
        m.payload_len = payload_len;
        daddr = o->addr;
        dport = o->port;
        if (cp_srv_send(&m, &daddr, dport, NULL, NULL)) {
            g_srv.stats.notifications++;
            sent++;
        }
        o->last_ms = cp_now();
    }
    return sent;
}

void arktcp_coap_stats(arktcp_coap_stats_t *out)
{
    if (out != NULL) {
        *out = g_srv.stats;
    }
}

void arktcp_coap_reset_stats(void)
{
    memset(&g_srv.stats, 0, sizeof(g_srv.stats));
}

const char *arktcp_coap_resp_location(const arktcp_coap_client_req_t *req)
{
    if (req == NULL) {
        return NULL;
    }
    return req->resp_location;
}

uint16_t arktcp_coap_resp_content_format(const arktcp_coap_client_req_t *req)
{
    if (req == NULL) {
        return ARKTCP_COAP_NO_UINT;
    }
    return req->resp_content_format;
}

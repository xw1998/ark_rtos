/**
* @file arktcp_http.c
* @brief HTTP/1.1 客户端实现（GET/HEAD/POST + Content-Length/chunked）。
*
* 状态机：
*   CONNECT -> HEADER -> (BODY | CHUNK | CLOSE) -> DONE
* 头部在 hdr 缓冲里逐段查找 CRLFCRLF；找到后解析状态行与关键首部，
* 头部之后的剩余字节立即作为响应体处理，不丢字节。
*/
#include "arktcp_priv.h"
#include "arktcp_http.h"
#include "arktcp_tcp.h"
/* 重定向时要用 DNS 解析主机名：tcp.h 不转出它的声明，缺这一行在
 * GCC 14+ 上是硬错误（C99 只把它当警告，本仓库宿主机测试曾因此漏过去）。 */
#include "arktcp_dns.h"

#include <string.h>

#define HT_CONNECT 1u
#define HT_HEADER  2u
#define HT_BODY    3u
#define HT_CHUNK   4u
#define HT_CLOSE   5u
#define HT_DONE    6u
#define HT_REDIRECT 7u

/* chunked 解析子状态 */
#define CH_SIZE  0u
#define CH_EXT   1u
#define CH_LF    2u
#define CH_DATA  3u
#define CH_CRLF  4u

typedef struct {
    uint8_t used;
    uint8_t state;
    uint8_t is_head;
    uint8_t chunk_state;
    uint32_t deadline_ms;
    uint32_t body_left;      /* Content-Length 剩余 */
    uint32_t chunk_left;
    uint32_t chunk_size;
    uint16_t hdr_len;
    uint16_t tx_len;
    uint16_t tx_off;
    arktcp_ip4_addr_t server;
    uint16_t port;
    char hdr[ARKTCP_CFG_HTTP_HDR_MAX];
    char tx[ARKTCP_CFG_HTTP_HDR_MAX];
    arktcp_tcp_pcb_t *pcb;
    arktcp_http_resp_t resp;
    arktcp_http_hdr_cb_t on_hdr;
    arktcp_http_body_cb_t on_body;
    arktcp_http_done_cb_t on_done;
    void *arg;
    /* keep-alive / 重定向 */
    uint8_t keep_alive;
    uint8_t follow;
    uint8_t redirects;
    uint8_t max_redirects;
    uint8_t reused;
    uint8_t waiting_dns;
    uint8_t redirect_now;
    uint8_t abort_guard;
    char host[ARKTCP_CFG_HTTP_HOST_MAX];
    char path[ARKTCP_CFG_HTTP_PATH_MAX];
    char method[8];
    char loc[ARKTCP_CFG_HTTP_HDR_MAX];
    uint16_t loc_len;
    char extra_hdrs[ARKTCP_CFG_HTTP_HDR_MAX];
    void *body_ptr;
    uint16_t body_len;
    arktcp_http_opts_t opts;
} http_slot_t;

static http_slot_t g_http[ARKTCP_CFG_HTTP_MAX];
static arktcp_http_stats_t g_http_stats;

static arktcp_err_t ht_recv(void *arg, arktcp_tcp_pcb_t *pcb, arktcp_err_t err);
static arktcp_err_t ht_sent(void *arg, arktcp_tcp_pcb_t *pcb, uint16_t space);
static void ht_err(void *arg, arktcp_err_t err);
static void ht_finish(http_slot_t *s, arktcp_err_t err);

#if ARKTCP_CFG_HTTP_KEEPALIVE
typedef struct {
    uint8_t used;
    arktcp_ip4_addr_t server;
    uint16_t port;
    arktcp_tcp_pcb_t *pcb;
    uint32_t idle_ms;
} http_conn_t;

static http_conn_t g_conn[ARKTCP_CFG_HTTP_KEEP_MAX];

static void ht_pool_drop(http_conn_t *c)
{
    if (c->pcb != NULL) {
        arktcp_tcp_pcb_t *p = c->pcb;
        c->pcb = NULL;
        (void)arktcp_tcp_abort(p);
    }
    c->used = 0;
}
#endif

/* ---------------------------------------------------------------- */
/* 小工具：字符串追加                                                */
/* ---------------------------------------------------------------- */
static int ht_app(char *buf, uint16_t cap, uint16_t *pos, const char *s)
{
    uint16_t n = (uint16_t)strlen(s);

    if ((uint32_t)*pos + n + 1u > cap) {
        return -1;
    }
    memcpy(&buf[*pos], s, n);
    *pos = (uint16_t)(*pos + n);
    buf[*pos] = '\0';
    return 0;
}

static int ht_app_u32(char *buf, uint16_t cap, uint16_t *pos, uint32_t v)
{
    char tmp[11];
    uint8_t i = 0;

    do {
        tmp[i++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v > 0u && i < sizeof(tmp));
    if ((uint32_t)*pos + i + 1u > cap) {
        return -1;
    }
    while (i > 0u) {
        buf[(*pos)++] = tmp[--i];
    }
    buf[*pos] = '\0';
    return 0;
}

static arktcp_err_t ht_body_emit(http_slot_t *s, const uint8_t *data,
                                 uint16_t len)
{
    if (s->on_body == NULL || len == 0u) {
        return ARKTCP_ERR_OK;
    }
    g_http_stats.bytes += len;
    return s->on_body(s->arg, data, len);
}

#if ARKTCP_CFG_HTTP_KEEPALIVE
static arktcp_err_t ht_pool_recv(void *arg, arktcp_tcp_pcb_t *pcb,
                                 arktcp_err_t err)
{
    http_conn_t *c = (http_conn_t *)arg;

    ARKTCP_UNUSED(pcb);
    if (err == ARKTCP_ERR_OK || err == ARKTCP_ERR_INPROGRESS) {
        err = ARKTCP_ERR_ABRT;
    }
    ht_pool_drop(c);
    return ARKTCP_ERR_ABRT;
}

static arktcp_err_t ht_pool_sent(void *arg, arktcp_tcp_pcb_t *pcb,
                                 uint16_t space)
{
    ARKTCP_UNUSED(arg);
    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(space);
    return ARKTCP_ERR_OK;
}

static void ht_pool_err(void *arg, arktcp_err_t err)
{
    http_conn_t *c = (http_conn_t *)arg;

    ARKTCP_UNUSED(err);
    c->pcb = NULL;
    c->used = 0;
}

/* 把连接放进空闲池；成功返回 1（连接所有权已转交池）。 */
static int ht_pool_put(http_slot_t *s, arktcp_tcp_pcb_t *pcb)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_HTTP_KEEP_MAX; i++) {
        http_conn_t *c = &g_conn[i];
        if (c->used) {
            continue;
        }
        c->used = 1;
        c->server = s->server;
        c->port = s->port;
        c->pcb = pcb;
        c->idle_ms = arktcp_port_now_ms();
        arktcp_tcp_recv_cb(pcb, ht_pool_recv, c);
        arktcp_tcp_sent_cb(pcb, ht_pool_sent, c);
        arktcp_tcp_err_cb(pcb, ht_pool_err, c);
        return 1;
    }
    return 0;
}

/* 从池里取出匹配连接（所有权转回调用者）。 */
static arktcp_tcp_pcb_t *ht_pool_take(const arktcp_ip4_addr_t *server,
                                      uint16_t port)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_HTTP_KEEP_MAX; i++) {
        http_conn_t *c = &g_conn[i];
        arktcp_tcp_pcb_t *pcb;

        if (!c->used || c->pcb == NULL) {
            continue;
        }
        if (c->server.addr != server->addr || c->port != port) {
            continue;
        }
        if (arktcp_tcp_state(c->pcb) != ARKTCP_TCP_ESTABLISHED) {
            ht_pool_drop(c);
            continue;
        }
        pcb = c->pcb;
        c->pcb = NULL;
        c->used = 0;
        return pcb;
    }
    return NULL;
}
#endif /* ARKTCP_CFG_HTTP_KEEPALIVE */

static void ht_finish(http_slot_t *s, arktcp_err_t err)
{
    arktcp_http_done_cb_t cb = s->on_done;
    void *arg = s->arg;
    arktcp_http_resp_t resp = s->resp;
    arktcp_tcp_pcb_t *pcb = s->pcb;
    uint8_t prev_state = s->state;
    int keep = 0;


    if (err != ARKTCP_ERR_OK && s->state != HT_DONE) {
        g_http_stats.errors++;
    }
#if ARKTCP_CFG_HTTP_KEEPALIVE
    if (err == ARKTCP_ERR_OK && s->keep_alive && pcb != NULL &&
        prev_state != HT_CLOSE && !s->resp.conn_close &&
        s->resp.http_minor >= 1 &&
        arktcp_tcp_state(pcb) == ARKTCP_TCP_ESTABLISHED) {
        keep = ht_pool_put(s, pcb);
    }
#endif
    /* 先摘除槽位再 abort：abort 会同步回调 err，避免重入二次 finish */
    s->state = HT_DONE;
    s->pcb = NULL;
    s->used = 0;
    s->on_done = NULL;
    s->on_hdr = NULL;
    s->on_body = NULL;
    if (pcb != NULL && !keep) {
        (void)arktcp_tcp_abort(pcb);
    }
    if (cb != NULL) {
        cb(err, &resp, arg);
    }
}

/* ---------------------------------------------------------------- */
/* 响应头部解析                                                      */
/* ---------------------------------------------------------------- */
static int ht_name_eq(const char *a, uint16_t alen, const char *b)
{
    uint16_t i;
    uint16_t blen = (uint16_t)strlen(b);

    if (alen != blen) {
        return 0;
    }
    for (i = 0; i < alen; i++) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) {
            return 0;
        }
    }
    return 1;
}

static int ht_value_has(const char *v, uint16_t vlen, const char *needle)
{
    uint16_t i;
    uint16_t n = (uint16_t)strlen(needle);

    if (vlen < n) {
        return 0;
    }
    for (i = 0; i + n <= vlen; i++) {
        uint16_t k;
        for (k = 0; k < n; k++) {
            char ca = v[i + k];
            char cb = needle[k];
            if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
            if (ca != cb) {
                break;
            }
        }
        if (k == n) {
            return 1;
        }
    }
    return 0;
}

static arktcp_err_t ht_parse_header(http_slot_t *s, uint16_t len)
{
    uint16_t pos = 0;
    uint16_t i;

    memset(&s->resp, 0, sizeof(s->resp));
    s->resp.content_length = ARKTCP_HTTP_LEN_UNKNOWN;

    /* 状态行：HTTP/1.x DDD ... */
    if (len < 12u || memcmp(s->hdr, "HTTP/", 5u) != 0) {
        return ARKTCP_ERR_BUF;
    }
    s->resp.http_minor = (uint8_t)(s->hdr[7] - '0');
    s->resp.status = (uint16_t)((s->hdr[9] - '0') * 100 +
                                (s->hdr[10] - '0') * 10 +
                                (s->hdr[11] - '0'));
    while (pos + 2u <= len && !(s->hdr[pos] == '\r' && s->hdr[pos + 1u] == '\n')) {
        pos++;
    }
    pos = (uint16_t)(pos + 2u);

    while (pos + 2u <= len) {
        uint16_t line_end = pos;
        uint16_t colon;
        uint16_t name_len;
        uint16_t vlen;
        const char *val;

        if (s->hdr[pos] == '\r' && s->hdr[pos + 1u] == '\n') {
            break;                                /* 头部结束 */
        }
        while (line_end + 2u <= len &&
               !(s->hdr[line_end] == '\r' && s->hdr[line_end + 1u] == '\n')) {
            line_end++;
        }
        colon = pos;
        while (colon < line_end && s->hdr[colon] != ':') {
            colon++;
        }
        if (colon < line_end) {
            name_len = (uint16_t)(colon - pos);
            val = &s->hdr[colon + 1u];
            vlen = (uint16_t)(line_end - colon - 1u);
            while (vlen > 0u && (*val == ' ' || *val == '\t')) {
                val++;
                vlen--;
            }
            if (ht_name_eq(&s->hdr[pos], name_len, "Content-Length")) {
                uint32_t v = 0;
                for (i = 0; i < vlen && val[i] >= '0' && val[i] <= '9'; i++) {
                    v = v * 10u + (uint32_t)(val[i] - '0');
                }
                s->resp.content_length = v;
            } else if (ht_name_eq(&s->hdr[pos], name_len,
                                  "Transfer-Encoding")) {
                if (ht_value_has(val, vlen, "chunked")) {
                    s->resp.chunked = 1;
                }
            } else if (ht_name_eq(&s->hdr[pos], name_len, "Connection")) {
                if (ht_value_has(val, vlen, "close")) {
                    s->resp.conn_close = 1;
                }
            } else if (ht_name_eq(&s->hdr[pos], name_len, "Location")) {
                uint16_t ncopy = vlen;
                if (ncopy >= sizeof(s->loc)) {
                    ncopy = (uint16_t)(sizeof(s->loc) - 1u);
                }
                memcpy(s->loc, val, ncopy);
                s->loc[ncopy] = '\0';
                s->loc_len = ncopy;
            }
        }
        pos = (uint16_t)(line_end + 2u);
    }

    if (s->follow && s->redirects < s->max_redirects && s->loc_len > 0u &&
        s->resp.status >= 300u && s->resp.status < 400u) {
        s->redirect_now = 1u;
        return ARKTCP_ERR_INPROGRESS;             /* 交给 ht_redirect 处理 */
    }
    if (s->on_hdr != NULL) {
        if (s->on_hdr(s->arg, &s->resp) < 0) {
            return ARKTCP_ERR_ABRT;
        }
    }
    if (s->is_head || (s->resp.content_length == 0u && !s->resp.chunked)) {
        return ARKTCP_ERR_OK;                     /* 无响应体 */
    }
    if (s->resp.chunked) {
        s->state = HT_CHUNK;
        s->chunk_state = CH_SIZE;
        s->chunk_size = 0;
    } else if (s->resp.content_length != ARKTCP_HTTP_LEN_UNKNOWN) {
        s->state = HT_BODY;
        s->body_left = s->resp.content_length;
    } else {
        s->state = HT_CLOSE;
    }
    return ARKTCP_ERR_INPROGRESS;                 /* 还有响应体 */
}

/* ---------------------------------------------------------------- */
/* 响应体处理                                                        */
/* ---------------------------------------------------------------- */
static arktcp_err_t ht_feed_chunk(http_slot_t *s, const uint8_t *b, uint16_t len)
{
    uint16_t i = 0;

    while (i < len) {
        switch (s->chunk_state) {
        case CH_SIZE: {
            char c = (char)b[i];
            if (c == '\r') {
                s->chunk_state = CH_LF;
                i++;
            } else if (c == '\n') {
                if (s->chunk_size == 0u) {
                    return ARKTCP_ERR_OK;         /* 末块：结束 */
                }
                s->chunk_left = s->chunk_size;
                s->chunk_size = 0;
                s->chunk_state = CH_DATA;
                i++;
            } else if (c == ';') {
                s->chunk_state = CH_EXT;
                i++;
            } else {
                uint8_t v;
                if (c >= '0' && c <= '9') {
                    v = (uint8_t)(c - '0');
                } else if (c >= 'a' && c <= 'f') {
                    v = (uint8_t)(c - 'a' + 10);
                } else if (c >= 'A' && c <= 'F') {
                    v = (uint8_t)(c - 'A' + 10);
                } else {
                    return ARKTCP_ERR_BUF;
                }
                s->chunk_size = (s->chunk_size << 4) | v;
                i++;
            }
            break;
        }
        case CH_EXT:
            if (b[i] == '\n') {
                if (s->chunk_size == 0u) {
                    return ARKTCP_ERR_OK;
                }
                s->chunk_left = s->chunk_size;
                s->chunk_size = 0;
                s->chunk_state = CH_DATA;
            }
            i++;
            break;
        case CH_LF:
            if (b[i] != '\n') {
                return ARKTCP_ERR_BUF;
            }
            if (s->chunk_size == 0u) {
                return ARKTCP_ERR_OK;
            }
            s->chunk_left = s->chunk_size;
            s->chunk_size = 0;
            s->chunk_state = CH_DATA;
            i++;
            break;
        case CH_DATA: {
            uint16_t n = (uint16_t)(len - i);
            arktcp_err_t e;
            if ((uint32_t)n > s->chunk_left) {
                n = (uint16_t)s->chunk_left;
            }
            e = ht_body_emit(s, &b[i], n);
            if (e != ARKTCP_ERR_OK) {
                return e;
            }
            s->chunk_left -= n;
            i = (uint16_t)(i + n);
            if (s->chunk_left == 0u) {
                s->chunk_state = CH_CRLF;
            }
            break;
        }
        case CH_CRLF:
            if (b[i] == '\r') {
                i++;
            } else if (b[i] == '\n') {
                s->chunk_state = CH_SIZE;
                i++;
            } else {
                return ARKTCP_ERR_BUF;
            }
            break;
        default:
            return ARKTCP_ERR_BUF;
        }
    }
    return ARKTCP_ERR_INPROGRESS;
}

static arktcp_err_t ht_feed(http_slot_t *s, const uint8_t *data, uint16_t len)
{
    if (len == 0u) {
        return ARKTCP_ERR_INPROGRESS;
    }
    if (s->state == HT_BODY) {
        uint16_t n = len;
        arktcp_err_t e;
        if ((uint32_t)n > s->body_left) {
            n = (uint16_t)s->body_left;
        }
        e = ht_body_emit(s, data, n);
        if (e != ARKTCP_ERR_OK) {
            return e;
        }
        s->body_left -= n;
        return (s->body_left == 0u) ? ARKTCP_ERR_OK : ARKTCP_ERR_INPROGRESS;
    }
    if (s->state == HT_CHUNK) {
        return ht_feed_chunk(s, data, len);
    }
    if (s->state == HT_CLOSE) {
        /* 关闭定界：数据只是响应体的一部分，结束要等对端 FIN */
        arktcp_err_t e = ht_body_emit(s, data, len);
        return (e == ARKTCP_ERR_OK) ? ARKTCP_ERR_INPROGRESS : e;
    }
    return ARKTCP_ERR_INPROGRESS;
}

/* ---------------------------------------------------------------- */
/* 发送请求                                                          */
/* ---------------------------------------------------------------- */
static arktcp_err_t ht_flush_tx(http_slot_t *s)
{
    while (s->tx_off < s->tx_len) {
        int n = arktcp_tcp_write(s->pcb, &s->tx[s->tx_off],
                                 (uint16_t)(s->tx_len - s->tx_off),
                                 ARKTCP_TCP_WRITE_FLAG_COPY);
        if (n <= 0) {
            return ARKTCP_ERR_MEM;
        }
        s->tx_off = (uint16_t)(s->tx_off + n);
    }
    arktcp_tcp_output(s->pcb);
    return ARKTCP_ERR_OK;
}

static arktcp_err_t ht_send_request_prepare(http_slot_t *s,
                                            const char *method,
                                    const char *host, const char *path,
                                    const char *extra_hdrs,
                                    const void *body, uint16_t body_len)
{
    uint16_t pos = 0;

    s->tx[0] = '\0';
    if (ht_app(s->tx, sizeof(s->tx), &pos, method) != 0 ||
        ht_app(s->tx, sizeof(s->tx), &pos, " ") != 0 ||
        ht_app(s->tx, sizeof(s->tx), &pos, path) != 0 ||
        ht_app(s->tx, sizeof(s->tx), &pos, " HTTP/1.1\r\nHost: ") != 0 ||
        ht_app(s->tx, sizeof(s->tx), &pos, host) != 0 ||
        ht_app(s->tx, sizeof(s->tx), &pos, "\r\nUser-Agent: arktcp/1.0\r\n"
                                            "Accept: */*\r\n") != 0 ||
        ht_app(s->tx, sizeof(s->tx), &pos,
               s->keep_alive ? "Connection: keep-alive\r\n"
                             : "Connection: close\r\n") != 0) {
        return ARKTCP_ERR_MEM;
    }
    if (extra_hdrs != NULL && *extra_hdrs != '\0') {
        if (ht_app(s->tx, sizeof(s->tx), &pos, extra_hdrs) != 0) {
            return ARKTCP_ERR_MEM;
        }
    }
    if (body != NULL && body_len > 0u) {
        if (ht_app(s->tx, sizeof(s->tx), &pos, "Content-Length: ") != 0 ||
            ht_app_u32(s->tx, sizeof(s->tx), &pos, body_len) != 0 ||
            ht_app(s->tx, sizeof(s->tx), &pos, "\r\n") != 0) {
            return ARKTCP_ERR_MEM;
        }
    }
    if (ht_app(s->tx, sizeof(s->tx), &pos, "\r\n") != 0) {
        return ARKTCP_ERR_MEM;
    }
    if (body != NULL && body_len > 0u) {
        if ((uint32_t)pos + body_len + 1u > sizeof(s->tx)) {
            return ARKTCP_ERR_MEM;
        }
        memcpy(&s->tx[pos], body, body_len);
        pos = (uint16_t)(pos + body_len);
        s->tx[pos] = '\0';
    }
    s->tx_len = pos;
    s->tx_off = 0;
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 连接建立与重定向                                                  */
/* ---------------------------------------------------------------- */
static void ht_start(http_slot_t *s)
{
    arktcp_err_t err = ARKTCP_ERR_OK;
    arktcp_tcp_pcb_t *pcb = NULL;

    s->deadline_ms = arktcp_port_now_ms();

    if (ht_send_request_prepare(s, s->method, s->host, s->path,
                                (s->extra_hdrs[0] != '\0') ? s->extra_hdrs
                                                          : NULL,
                                s->body_ptr, s->body_len) != ARKTCP_ERR_OK) {
        ht_finish(s, ARKTCP_ERR_MEM);
        return;
    }
#if ARKTCP_CFG_HTTP_KEEPALIVE
    if (s->keep_alive) {
        pcb = ht_pool_take(&s->server, s->port);
    }
#endif
    if (pcb != NULL) {
        s->pcb = pcb;
        s->reused = 1u;
        arktcp_tcp_recv_cb(pcb, ht_recv, s);
        arktcp_tcp_err_cb(pcb, ht_err, s);
        arktcp_tcp_sent_cb(pcb, ht_sent, s);
        s->state = HT_HEADER;
        s->hdr_len = 0;
        if (ht_flush_tx(s) != ARKTCP_ERR_OK) {
            ht_finish(s, ARKTCP_ERR_MEM);
        }
        return;
    }
    s->pcb = arktcp_tcp_new();
    if (s->pcb == NULL) {
        ht_finish(s, ARKTCP_ERR_MEM);
        return;
    }
    s->reused = 0;
    arktcp_tcp_recv_cb(s->pcb, ht_recv, s);
    arktcp_tcp_err_cb(s->pcb, ht_err, s);
    arktcp_tcp_sent_cb(s->pcb, ht_sent, s);
    s->state = HT_CONNECT;
    err = arktcp_tcp_connect(s->pcb, &s->server, s->port);
    if (err != ARKTCP_ERR_OK && err != ARKTCP_ERR_INPROGRESS) {
        ht_finish(s, err);
    }
}

/* 解析 Location：相对路径、http:// 绝对 URL；https:// 不支持。
 * 返回 1 表示主机名需保持原样（同源），0 表示 host/port 已更新，-1 失败。 */
static int ht_loc_parse(http_slot_t *s, char *host, uint16_t host_cap,
                        uint16_t *port, char *path, uint16_t path_cap)
{
    const char *p = s->loc;
    uint16_t n = s->loc_len;
    uint16_t i = 0;
    uint16_t hi = 0;
    uint16_t pi = 0;
    int same_origin = 1;

    host[0] = '\0';
    path[0] = '\0';
    if (n >= 8u && strncmp(p, "https://", 8u) == 0) {
        return -1;
    }
    if (n >= 7u && strncmp(p, "http://", 7u) == 0) {
        i = 7;
        same_origin = 0;
    } else if (n >= 1u && p[0] == '/') {
        /* 同源相对路径 */
        while (i < n && pi + 1u < path_cap) {
            path[pi++] = p[i++];
        }
        path[pi] = '\0';
        if (host_cap > 0u) {
            uint16_t k = 0;
            while (s->host[k] != '\0' && k + 1u < host_cap) {
                host[k] = s->host[k];
                k++;
            }
            host[k] = '\0';
        }
        return 1;
    } else {
        return -1;
    }

    /* authority：host[:port] */
    while (i < n && p[i] != '/' && p[i] != ':') {
        if (hi + 1u < host_cap) {
            host[hi++] = p[i];
        }
        i++;
    }
    host[hi] = '\0';
    if (i < n && p[i] == ':') {
        uint32_t v = 0;
        i++;
        while (i < n && p[i] >= '0' && p[i] <= '9') {
            v = v * 10u + (uint32_t)(p[i] - '0');
            i++;
        }
        if (v > 0u && v <= 65535u) {
            *port = (uint16_t)v;
        }
    }
    if (i < n && p[i] == '/') {
        while (i < n && pi + 1u < path_cap) {
            path[pi++] = p[i++];
        }
    } else {
        if (path_cap > 1u) {
            path[pi++] = '/';
        }
    }
    path[pi] = '\0';
    return same_origin;
}

static void ht_dns_cb(const char *name, const arktcp_ip4_addr_t *addr,
                      void *arg)
{
    http_slot_t *s = (http_slot_t *)arg;

    ARKTCP_UNUSED(name);
    if (s == NULL || !s->used) {
        return;
    }
    s->waiting_dns = 0;
    if (addr == NULL) {
        ht_finish(s, ARKTCP_ERR_RTE);
        return;
    }
    s->server = *addr;
    ht_start(s);
}

static void ht_redirect(http_slot_t *s)
{
    char nh[ARKTCP_CFG_HTTP_HOST_MAX];
    char np[ARKTCP_CFG_HTTP_PATH_MAX];
    char oldhost[ARKTCP_CFG_HTTP_HOST_MAX];
    uint16_t nport = s->port;
    arktcp_err_t err;
    int r;

    s->redirect_now = 0u;
    s->loc[s->loc_len] = '\0';
    memcpy(oldhost, s->host, sizeof(oldhost));
    oldhost[sizeof(oldhost) - 1u] = '\0';

    r = ht_loc_parse(s, nh, sizeof(nh), &nport, np, sizeof(np));
    if (r < 0 || nh[0] == '\0') {
        ht_finish(s, ARKTCP_ERR_VAL);
        return;
    }
    /* 303 与 301/302 的非 GET/HEAD 请求改为 GET、丢弃请求体 */
    if ((s->resp.status == 303u || s->resp.status == 301u ||
         s->resp.status == 302u) &&
        strcmp(s->method, "GET") != 0 && strcmp(s->method, "HEAD") != 0) {
        memcpy(s->method, "GET", 4);
        s->body_ptr = NULL;
        s->body_len = 0u;
    }
    s->redirects++;

    /* 关闭旧连接（不触发完成回调） */
    if (s->pcb != NULL) {
        arktcp_tcp_pcb_t *p = s->pcb;
        s->pcb = NULL;
        s->abort_guard = 1u;
        (void)arktcp_tcp_abort(p);
        s->abort_guard = 0u;
    }

    memcpy(s->host, nh, sizeof(nh));
    memcpy(s->path, np, sizeof(np));
    s->port = nport;
    s->hdr_len = 0;
    s->loc_len = 0;

    if (r == 1 || strcmp(nh, oldhost) == 0) {
        s->state = HT_CONNECT;
        ht_start(s);
        return;
    }
    /* 需要解析新主机名（先尝试 IPv4 点分字面量） */
    {
        uint32_t ip = 0;
        int ok = 1;
        uint8_t part = 0;
        uint32_t oct = 0;
        uint16_t k;
        for (k = 0; nh[k] != '\0'; k++) {
            char ch = nh[k];
            if (ch >= '0' && ch <= '9') {
                oct = oct * 10u + (uint32_t)(ch - '0');
                if (oct > 255u) {
                    ok = 0;
                    break;
                }
            } else if (ch == '.') {
                if (part >= 3u) {
                    ok = 0;
                    break;
                }
                ip = (ip << 8) | oct;
                oct = 0;
                part++;
            } else {
                ok = 0;
                break;
            }
        }
        if (ok && part == 3u) {
            ip = (ip << 8) | oct;
            s->server.addr = ip;
            s->state = HT_CONNECT;
            ht_start(s);
            return;
        }
    }
    s->state = HT_CONNECT;
    s->waiting_dns = 1u;
    err = arktcp_dns_gethostbyname(nh, NULL, ht_dns_cb, s);
    if (err != ARKTCP_ERR_OK && err != ARKTCP_ERR_INPROGRESS) {
        s->waiting_dns = 0u;
        ht_finish(s, err);
    }
}

/* ---------------------------------------------------------------- */
/* 事件回调                                                          */
/* ---------------------------------------------------------------- */
static arktcp_err_t ht_recv(void *arg, arktcp_tcp_pcb_t *pcb,
                            arktcp_err_t err)
{
    http_slot_t *s = (http_slot_t *)arg;
    int n;

    ARKTCP_UNUSED(pcb);
    if (s == NULL || !s->used) {
        return ARKTCP_ERR_OK;
    }
    if (s->abort_guard) {
        return ARKTCP_ERR_OK;
    }
    if (s->state == HT_CONNECT) {
        if (arktcp_tcp_state(s->pcb) == ARKTCP_TCP_ESTABLISHED) {
            s->state = HT_HEADER;
            s->hdr_len = 0;
            if (ht_flush_tx(s) != ARKTCP_ERR_OK) {
                ht_finish(s, ARKTCP_ERR_MEM);
                return ARKTCP_ERR_ABRT;
            }
        }
        return ARKTCP_ERR_OK;
    }
    if (err != ARKTCP_ERR_OK && err != ARKTCP_ERR_INPROGRESS) {
        ht_finish(s, err);
        return ARKTCP_ERR_OK;
    }
    for (;;) {
        arktcp_err_t e;

        if (s->state == HT_HEADER) {
            uint16_t space = (uint16_t)(sizeof(s->hdr) - 1u - s->hdr_len);
            uint16_t start = s->hdr_len;
            uint16_t i;
            uint16_t body_start = 0;

            if (space == 0u) {
                ht_finish(s, ARKTCP_ERR_BUF);
                return ARKTCP_ERR_OK;
            }
            n = arktcp_tcp_read(s->pcb, &s->hdr[start], space);
            if (n <= 0) {
                break;
            }
            arktcp_tcp_recved(s->pcb, (uint16_t)n);
            s->hdr_len = (uint16_t)(s->hdr_len + n);
            s->hdr[s->hdr_len] = '\0';
            for (i = 0; i + 3u < s->hdr_len; i++) {
                if (s->hdr[i] == '\r' && s->hdr[i + 1u] == '\n' &&
                    s->hdr[i + 2u] == '\r' && s->hdr[i + 3u] == '\n') {
                    body_start = (uint16_t)(i + 4u);
                    break;
                }
            }
            if (body_start == 0u) {
                continue;
            }
            {
                uint16_t raw = s->hdr_len;
                uint16_t hlen = body_start;
                uint16_t extra = (uint16_t)(raw - hlen);
                char save = s->hdr[hlen];
                arktcp_err_t pr;

                s->hdr[hlen] = '\0';
                pr = ht_parse_header(s, hlen);
                s->hdr[hlen] = save;
                if (pr == ARKTCP_ERR_INPROGRESS && s->redirect_now) {
                    /* 不能在 TCP 输入回调栈内 abort 本 pcb：延到定时器执行 */
                    s->redirect_now = 0u;
                    s->state = HT_REDIRECT;
                    return ARKTCP_ERR_OK;
                }
                if (pr == ARKTCP_ERR_OK) {
                    ht_finish(s, ARKTCP_ERR_OK);
                    return ARKTCP_ERR_OK;
                }
                if (pr != ARKTCP_ERR_INPROGRESS) {
                    ht_finish(s, pr);
                    return ARKTCP_ERR_OK;
                }
                /* 头部之后的多余字节属于响应体 */
                if (extra > 0u) {
                    e = ht_feed(s, (const uint8_t *)&s->hdr[hlen], extra);
                    if (e == ARKTCP_ERR_OK) {
                        ht_finish(s, ARKTCP_ERR_OK);
                        return ARKTCP_ERR_OK;
                    }
                    if (e != ARKTCP_ERR_INPROGRESS) {
                        ht_finish(s, e);
                        return ARKTCP_ERR_OK;
                    }
                }
            }
            continue;
        }

        /* 响应体阶段 */
        {
            uint8_t buf[ARKTCP_CFG_HTTP_BODY_CHUNK];
            n = arktcp_tcp_read(s->pcb, buf, (uint16_t)sizeof(buf));
            if (n <= 0) {
                break;
            }
            arktcp_tcp_recved(s->pcb, (uint16_t)n);
            e = ht_feed(s, buf, (uint16_t)n);
            if (e == ARKTCP_ERR_OK) {
                ht_finish(s, ARKTCP_ERR_OK);
                return ARKTCP_ERR_OK;
            }
            if (e != ARKTCP_ERR_INPROGRESS) {
                ht_finish(s, e);
                return ARKTCP_ERR_OK;
            }
        }
    }

    /* 对端关闭：无长度信息的响应以关闭为结束 */
    if (arktcp_tcp_state(s->pcb) == ARKTCP_TCP_CLOSE_WAIT) {
        if (s->state == HT_CLOSE) {
            ht_finish(s, ARKTCP_ERR_OK);
        } else if (s->state == HT_HEADER) {
            ht_finish(s, ARKTCP_ERR_BUF);
        }
        return ARKTCP_ERR_OK;
    }
    return ARKTCP_ERR_OK;
}

static arktcp_err_t ht_sent(void *arg, arktcp_tcp_pcb_t *pcb, uint16_t space)
{
    http_slot_t *s = (http_slot_t *)arg;

    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(space);
    if (s == NULL || !s->used) {
        return ARKTCP_ERR_OK;
    }
    if (s->state == HT_CONNECT || s->state == HT_HEADER) {
        (void)ht_flush_tx(s);
    }
    return ARKTCP_ERR_OK;
}

static void ht_err(void *arg, arktcp_err_t err)
{
    http_slot_t *s = (http_slot_t *)arg;

    if (s == NULL || !s->used) {
        return;
    }
    if (s->abort_guard) {
        s->pcb = NULL;
        return;
    }
    s->pcb = NULL;
    ht_finish(s, err);
}

arktcp_err_t arktcp_http_init(void)
{
#if ARKTCP_CFG_HTTP_KEEPALIVE
    memset(g_conn, 0, sizeof(g_conn));
#endif
    memset(g_http, 0, sizeof(g_http));
    memset(&g_http_stats, 0, sizeof(g_http_stats));
    return ARKTCP_ERR_OK;
}

void arktcp_http_stats(arktcp_http_stats_t *out)
{
    if (out != NULL) {
        *out = g_http_stats;
    }
}

int arktcp_http_busy(void)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_HTTP_MAX; i++) {
        if (g_http[i].used) {
            return 1;
        }
    }
    return 0;
}

arktcp_err_t arktcp_http_request_ex(const arktcp_ip4_addr_t *server,
                                    uint16_t port, const char *method,
                                    const char *host, const char *path,
                                    const char *extra_hdrs,
                                    const void *body, uint16_t body_len,
                                    const arktcp_http_opts_t *opts,
                                    arktcp_http_hdr_cb_t on_hdr,
                                    arktcp_http_body_cb_t on_body,
                                    arktcp_http_done_cb_t on_done, void *arg)
{
    uint8_t i;
    http_slot_t *s = NULL;
    uint16_t host_len;
    uint16_t path_len;

    if (server == NULL || method == NULL || host == NULL || path == NULL) {
        return ARKTCP_ERR_VAL;
    }
    host_len = (uint16_t)strlen(host);
    path_len = (uint16_t)strlen(path);
    if (host_len == 0u || host_len >= ARKTCP_CFG_HTTP_HOST_MAX ||
        path_len >= ARKTCP_CFG_HTTP_PATH_MAX) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_HTTP_MAX; i++) {
        if (!g_http[i].used) {
            s = &g_http[i];
            break;
        }
    }
    if (s == NULL) {
        return ARKTCP_ERR_MEM;
    }
    memset(s, 0, sizeof(*s));
    s->used = 1;
    s->server = *server;
    s->port = (port != 0u) ? port : ARKTCP_HTTP_PORT;
    s->on_hdr = on_hdr;
    s->on_body = on_body;
    s->on_done = on_done;
    s->arg = arg;
    s->is_head = (strcmp(method, "HEAD") == 0) ? 1u : 0u;
    s->deadline_ms = arktcp_port_now_ms();
    memcpy(s->host, host, host_len + 1u);
    memcpy(s->path, path, path_len + 1u);
    /* 方法名超出 8 字节（如自定义）截断为 GET 语义 */
    if (strlen(method) < sizeof(s->method)) {
        memcpy(s->method, method, strlen(method) + 1u);
    } else {
        memcpy(s->method, "GET", 4);
    }
    if (extra_hdrs != NULL && *extra_hdrs != '\0') {
        uint16_t n = (uint16_t)strlen(extra_hdrs);
        if (n >= sizeof(s->extra_hdrs)) {
            return ARKTCP_ERR_MEM;
        }
        memcpy(s->extra_hdrs, extra_hdrs, n + 1u);
    }
    s->body_ptr = (body != NULL && body_len > 0u) ? (void *)body : NULL;
    s->body_len = (body != NULL) ? body_len : 0u;
    if (opts != NULL) {
        s->opts = *opts;
        s->keep_alive = opts->keep_alive ? 1u : 0u;
        s->max_redirects = opts->max_redirects;
    }
#if !ARKTCP_CFG_HTTP_KEEPALIVE
    s->keep_alive = 0u;
#endif
    s->follow = s->max_redirects > 0u ? 1u : 0u;

    g_http_stats.requests++;
    ht_start(s);
    if (!s->used) {
        return ARKTCP_ERR_CONN;   /* 立刻失败（组包/建连失败） */
    }
    return ARKTCP_ERR_INPROGRESS;
}

arktcp_err_t arktcp_http_request(const arktcp_ip4_addr_t *server, uint16_t port,
                                 const char *method, const char *host,
                                 const char *path, const char *extra_hdrs,
                                 const void *body, uint16_t body_len,
                                 arktcp_http_hdr_cb_t on_hdr,
                                 arktcp_http_body_cb_t on_body,
                                 arktcp_http_done_cb_t on_done, void *arg)
{
    return arktcp_http_request_ex(server, port, method, host, path, extra_hdrs,
                                  body, body_len, NULL, on_hdr, on_body,
                                  on_done, arg);
}

arktcp_err_t arktcp_http_get_ex(const arktcp_ip4_addr_t *server, uint16_t port,
                                const char *host, const char *path,
                                const arktcp_http_opts_t *opts,
                                arktcp_http_hdr_cb_t on_hdr,
                                arktcp_http_body_cb_t on_body,
                                arktcp_http_done_cb_t on_done, void *arg)
{
    return arktcp_http_request_ex(server, port, "GET", host, path, NULL, NULL,
                                  0u, opts, on_hdr, on_body, on_done, arg);
}

arktcp_err_t arktcp_http_get(const arktcp_ip4_addr_t *server, uint16_t port,
                             const char *host, const char *path,
                             arktcp_http_hdr_cb_t on_hdr,
                             arktcp_http_body_cb_t on_body,
                             arktcp_http_done_cb_t on_done, void *arg)
{
    return arktcp_http_request(server, port, "GET", host, path, NULL, NULL, 0u,
                               on_hdr, on_body, on_done, arg);
}

uint16_t arktcp_http_conn_idle(void)
{
#if ARKTCP_CFG_HTTP_KEEPALIVE
    uint8_t i;
    uint16_t n = 0;
    for (i = 0; i < ARKTCP_CFG_HTTP_KEEP_MAX; i++) {
        if (g_conn[i].used) {
            n++;
        }
    }
    return n;
#else
    return 0;
#endif
}

void arktcp_http_conn_close(void)
{
#if ARKTCP_CFG_HTTP_KEEPALIVE
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_HTTP_KEEP_MAX; i++) {
        if (g_conn[i].used) {
            ht_pool_drop(&g_conn[i]);
        }
    }
#endif
}

void arktcp_http_abort(void)
{
    uint8_t i;
    arktcp_http_conn_close();
    for (i = 0; i < ARKTCP_CFG_HTTP_MAX; i++) {
        if (g_http[i].used) {
            if (g_http[i].pcb != NULL) {
                (void)arktcp_tcp_abort(g_http[i].pcb);
                g_http[i].pcb = NULL;
            }
            g_http[i].used = 0;
        }
    }
}

void arktcp_http_tmr(uint32_t now_ms)
{
    uint8_t i;
#if ARKTCP_CFG_HTTP_KEEPALIVE
    for (i = 0; i < ARKTCP_CFG_HTTP_KEEP_MAX; i++) {
        http_conn_t *c = &g_conn[i];
        if (!c->used) {
            continue;
        }
        if ((uint32_t)(now_ms - c->idle_ms) >= ARKTCP_CFG_HTTP_KEEP_IDLE_MS) {
            ht_pool_drop(c);
        }
    }
#endif
    for (i = 0; i < ARKTCP_CFG_HTTP_MAX; i++) {
        http_slot_t *s = &g_http[i];
        if (!s->used) {
            continue;
        }
        if (s->state == HT_REDIRECT) {
            ht_redirect(s);
            if (!s->used) {
                continue;
            }
        }
        if ((uint32_t)(now_ms - s->deadline_ms) >= ARKTCP_CFG_HTTP_TIMEOUT_MS) {
            g_http_stats.timeouts++;
            ht_finish(s, ARKTCP_ERR_TIMEOUT);
        }
    }
}

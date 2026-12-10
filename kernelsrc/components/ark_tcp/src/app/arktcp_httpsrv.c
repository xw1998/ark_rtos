/**
* @file arktcp_httpsrv.c
* @brief HTTP/1.1 服务端实现（静态槽位、GET/HEAD、keep-alive）。
*
* 每个连接持有一块请求缓冲与一块响应缓冲；响应头在本地构造，body 放得进
* 响应缓冲时整体拷贝，放不下时直接引用应用提供的指针（应用需保证 body 在
* 响应发送完成前有效）。写队列满时保留偏移量，靠 sent 回调继续推送。
*/
#include "arktcp_priv.h"
#include "arktcp_httpsrv.h"
#include "arktcp_tcp.h"
#include "arktcp_util.h"

#include <string.h>

#if ARKTCP_CFG_HTTPSRV

#define HS_MAX_CONNS ARKTCP_CFG_HTTPSRV_CONNS

/* 连接槽状态 */
#define HS_FREE    0u
#define HS_ACTIVE  1u
#define HS_CLOSING 2u

typedef struct {
    arktcp_tcp_pcb_t *pcb;
    uint8_t used;
    uint8_t close_after;
    uint16_t req_len;
    uint32_t idle_ms;
    uint16_t tx_len;      /* 响应头/整包长度（resp 内） */
    uint16_t tx_off;
    const uint8_t *body;  /* 放不进 resp 时的外部 body */
    uint32_t body_len;
    uint32_t body_off;
    uint8_t req[ARKTCP_CFG_HTTPSRV_REQ_BUF];
    uint8_t resp[ARKTCP_CFG_HTTPSRV_RESP_BUF];
} hs_conn_t;

static hs_conn_t g_hs[HS_MAX_CONNS];
static arktcp_tcp_pcb_t *g_hs_listen;
static arktcp_httpsrv_handler_fn g_hs_handler;
static void *g_hs_handler_arg;
static arktcp_httpsrv_stats_t g_hs_stats;
static uint8_t g_hs_ready;

/* ---------------------------------------------------------------- */
/* 小工具                                                            */
/* ---------------------------------------------------------------- */
static uint16_t hs_utoa(uint32_t v, char *out)
{
    char tmp[10];
    uint16_t n = 0;
    uint16_t i;

    if (v == 0u) {
        out[0] = '0';
        return 1;
    }
    while (v > 0u && n < (uint16_t)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (char)(v % 10u));
        v /= 10u;
    }
    for (i = 0; i < n; i++) {
        out[i] = tmp[n - 1u - i];
    }
    return n;
}

static int hs_put(uint8_t *buf, uint16_t cap, uint16_t *pos, const char *s)
{
    uint16_t n = arktcp_strnlen(s, 0xFFFFu);

    if ((uint32_t)*pos + n > cap) {
        return 0;
    }
    memcpy(&buf[*pos], s, n);
    *pos = (uint16_t)(*pos + n);
    return 1;
}

static int hs_put_u32(uint8_t *buf, uint16_t cap, uint16_t *pos, uint32_t v)
{
    char num[10];
    uint16_t n = hs_utoa(v, num);

    if ((uint32_t)*pos + n > cap) {
        return 0;
    }
    memcpy(&buf[*pos], num, n);
    *pos = (uint16_t)(*pos + n);
    return 1;
}

static const char *hs_reason(uint16_t status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 413: return "Payload Too Large";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default:  return "OK";
    }
}

static int hs_ci_prefix(const char *s, const char *end, const char *lit)
{
    while (*lit != '\0') {
        char a;

        if (s >= end) {
            return 0;
        }
        a = *s;
        if (a >= 'A' && a <= 'Z') {
            a = (char)(a - 'A' + 'a');
        }
        if (a != *lit) {
            return 0;
        }
        s++;
        lit++;
    }
    return 1;
}

static int hs_ci_contains(const char *s, const char *end, const char *lit)
{
    while (s < end) {
        if (hs_ci_prefix(s, end, lit)) {
            return 1;
        }
        s++;
    }
    return 0;
}

/* 找到头部结束位置（空行之后），返回 1 表示已完整。 */
static int hs_find_hdr_end(const uint8_t *b, uint16_t n, uint16_t *end)
{
    uint16_t i;
    int prev_nl = 0;

    for (i = 0; i < n; i++) {
        if (b[i] == '\n') {
            if (prev_nl) {
                *end = (uint16_t)(i + 1u);
                return 1;
            }
            prev_nl = 1;
        } else if (b[i] != '\r') {
            prev_nl = 0;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* 连接槽管理                                                        */
/* ---------------------------------------------------------------- */
static void hs_conn_free(hs_conn_t *c)
{
    c->pcb = NULL;
    c->used = HS_FREE;
    c->close_after = 0;
    c->req_len = 0;
    c->tx_len = 0;
    c->tx_off = 0;
    c->body = NULL;
    c->body_len = 0;
    c->body_off = 0;
}

static int hs_conn_active(const hs_conn_t *c)
{
    return c->used == HS_ACTIVE && c->pcb != NULL;
}

static void hs_flush(hs_conn_t *c);

/* 发送最小 500（构造失败时的兜底）。 */
static void hs_send_minimal(hs_conn_t *c)
{
    static const char msg[] = "HTTP/1.1 500 Internal Server Error\r\n"
                              "Content-Length: 0\r\nConnection: close\r\n\r\n";
    uint16_t n = (uint16_t)(sizeof(msg) - 1u);

    if (n > sizeof(c->resp)) {
        n = sizeof(c->resp);
    }
    memcpy(c->resp, msg, n);
    c->tx_len = n;
    c->tx_off = 0;
    c->body = NULL;
    c->body_len = 0;
    c->body_off = 0;
    c->close_after = 1;
    g_hs_stats.errors++;
    hs_flush(c);
}

static void hs_flush(hs_conn_t *c)
{
    if (c->pcb == NULL || c->used != HS_ACTIVE) {
        return;
    }
    while (c->tx_off < c->tx_len) {
        int n = arktcp_tcp_write(c->pcb, &c->resp[c->tx_off],
                                 (uint16_t)(c->tx_len - c->tx_off), 0);
        if (n <= 0) {
            return;
        }
        c->tx_off = (uint16_t)(c->tx_off + (uint16_t)n);
        g_hs_stats.bytes_out += (uint32_t)n;
    }
    while (c->body_off < c->body_len) {
        uint32_t remain = c->body_len - c->body_off;
        uint16_t chunk = remain > 0xFFFFu ? 0xFFFFu : (uint16_t)remain;
        int n = arktcp_tcp_write(c->pcb, c->body + c->body_off, chunk, 0);
        if (n <= 0) {
            return;
        }
        c->body_off += (uint32_t)n;
        g_hs_stats.bytes_out += (uint32_t)n;
    }

    c->tx_len = 0;
    c->tx_off = 0;
    c->body = NULL;
    c->body_len = 0;
    c->body_off = 0;
    g_hs_stats.responses++;

    if (c->close_after) {
        arktcp_tcp_pcb_t *pcb = c->pcb;
        c->pcb = NULL;
        c->used = HS_CLOSING;
        if (arktcp_tcp_close(pcb) == NULL) {
            hs_conn_free(c);
        }
    } else {
        c->idle_ms = arktcp_port_now_ms();
    }
}

/* 构造并发送响应。 */
static void hs_respond(hs_conn_t *c, int is_head, uint16_t status,
                       const char *content_type, const void *body,
                       uint32_t body_len, int keep_alive,
                       const char *extra_headers)
{
    uint16_t cap = (uint16_t)sizeof(c->resp);
    uint16_t pos = 0;
    uint32_t send_len = is_head ? 0u : body_len;

    if (content_type == NULL) {
        content_type = "text/plain";
    }
    if (body == NULL) {
        send_len = 0;
    }

    if (!hs_put(c->resp, cap, &pos, "HTTP/1.1 ") ||
        !hs_put_u32(c->resp, cap, &pos, status) ||
        !hs_put(c->resp, cap, &pos, " ") ||
        !hs_put(c->resp, cap, &pos, hs_reason(status)) ||
        !hs_put(c->resp, cap, &pos, "\r\nServer: ArkTCP/1.0\r\nContent-Type: ") ||
        !hs_put(c->resp, cap, &pos, content_type) ||
        !hs_put(c->resp, cap, &pos, "\r\nContent-Length: ") ||
        !hs_put_u32(c->resp, cap, &pos, body_len) ||
        !hs_put(c->resp, cap, &pos, "\r\nConnection: ") ||
        !hs_put(c->resp, cap, &pos, keep_alive ? "keep-alive" : "close") ||
        !hs_put(c->resp, cap, &pos, "\r\n")) {
        hs_send_minimal(c);
        return;
    }
    if (extra_headers != NULL && extra_headers[0] != '\0') {
        if (!hs_put(c->resp, cap, &pos, extra_headers)) {
            hs_send_minimal(c);
            return;
        }
    }
    if (!hs_put(c->resp, cap, &pos, "\r\n")) {
        hs_send_minimal(c);
        return;
    }

    if (send_len > 0u) {
        if (send_len <= (uint32_t)(cap - pos)) {
            memcpy(&c->resp[pos], body, send_len);
            pos = (uint16_t)(pos + (uint16_t)send_len);
            c->body = NULL;
            c->body_len = 0;
            c->body_off = 0;
            c->tx_len = pos;
        } else {
            c->body = (const uint8_t *)body;
            c->body_len = send_len;
            c->body_off = 0;
            c->tx_len = pos;
        }
    } else {
        c->body = NULL;
        c->body_len = 0;
        c->body_off = 0;
        c->tx_len = pos;
    }
    c->tx_off = 0;
    c->close_after = keep_alive ? 0 : 1;
    if (status >= 400u) {
        g_hs_stats.errors++;
    }
    hs_flush(c);
}

/* ---------------------------------------------------------------- */
/* 请求处理                                                          */
/* ---------------------------------------------------------------- */
static int hs_parse_keep_alive(const char *version, const char *hdr,
                               uint16_t hdr_len)
{
    const char *end = hdr + hdr_len;
    const char *line = hdr;
    int keep = 0;

    if (version != NULL && arktcp_strnlen(version, 8u) == 8u &&
        version[5] == '1' && version[7] == '1') {
        keep = 1;
    }

    while (line < end) {
        const char *eol = line;
        const char *colon;

        while (eol < end && *eol != '\n') {
            eol++;
        }
        colon = line;
        while (colon < eol && *colon != ':') {
            colon++;
        }
        if (colon < eol &&
            hs_ci_prefix(line, colon, "connection") &&
            (uint16_t)(colon - line) == 10u) {
            const char *v = colon + 1;
            if (hs_ci_contains(v, eol, "close")) {
                keep = 0;
            } else if (hs_ci_contains(v, eol, "keep-alive")) {
                keep = 1;
            }
        }
        if (eol >= end) {
            break;
        }
        line = eol + 1;
    }
    return keep;
}

static void hs_process(hs_conn_t *c)
{
    while (hs_conn_active(c)) {
        uint16_t he = 0;
        uint16_t line_end;
        uint16_t i;
        char *sp1;
        char *sp2;
        char *method;
        char *target;
        char *version;
        char *query;
        char *qmark;
        int is_head = 0;
        int keep;
        arktcp_httpsrv_resp_t resp;
        int handled = 0;

        /* 上一响应尚未发完：等 sent 回调继续 */
        if (c->tx_len > c->tx_off || c->body_off < c->body_len) {
            return;
        }
        if (!hs_find_hdr_end(c->req, c->req_len, &he)) {
            if (c->req_len >= (uint16_t)sizeof(c->req)) {
                /* 头部过大，无法继续解析 */
                g_hs_stats.requests++;
                hs_respond(c, 0, 431, "text/plain", NULL, 0, 0, NULL);
                c->req_len = 0;
            }
            return;
        }

        /* 请求行就地切分 */
        i = 0;
        while (i < he && c->req[i] != '\n') {
            i++;
        }
        line_end = i;
        while (line_end > 0u && c->req[line_end - 1u] == '\r') {
            line_end--;
        }
        method = (char *)c->req;
        c->req[line_end] = '\0';

        sp1 = strchr(method, ' ');
        target = NULL;
        version = NULL;
        if (sp1 != NULL) {
            *sp1 = '\0';
            target = sp1 + 1;
            sp2 = strchr(target, ' ');
            if (sp2 != NULL) {
                *sp2 = '\0';
                version = sp2 + 1;
            }
        }

        /* 头部区域（请求行之后，he 之前） */
        keep = hs_parse_keep_alive(version,
                                   (i < he) ? (const char *)&c->req[i + 1u] : "",
                                   (uint16_t)(he > i + 1u ? he - i - 1u : 0u));

        g_hs_stats.requests++;

        if (target == NULL || version == NULL ||
            target[0] != '/' ||
            !(version[0] == 'H' && version[1] == 'T' && version[2] == 'T' &&
              version[3] == 'P' && version[4] == '/')) {
            hs_respond(c, 0, 400, "text/plain", "Bad Request", 11, 0, NULL);
        } else if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0) {
            g_hs_stats.others++;
            hs_respond(c, 0, 501, "text/plain", "Not Implemented", 15, 0,
                       "Allow: GET, HEAD\r\n");
        } else {
            is_head = (strcmp(method, "HEAD") == 0) ? 1 : 0;
            if (is_head) {
                g_hs_stats.heads++;
            } else {
                g_hs_stats.gets++;
            }
            query = (char *)"";
            qmark = strchr(target, '?');
            if (qmark != NULL) {
                *qmark = '\0';
                query = qmark + 1;
            }

            memset(&resp, 0, sizeof(resp));
            resp.status = 200;
            resp.content_type = "text/plain";
            resp.keep_alive = keep;
            if (g_hs_handler != NULL) {
                handled = g_hs_handler(method, target, query, g_hs_handler_arg,
                                       &resp);
            }
            if (!handled) {
                resp.status = 404;
                resp.content_type = "text/plain";
                resp.body = "Not Found";
                resp.body_len = 9u;
                resp.keep_alive = keep;
                resp.extra_headers = NULL;
            }
            hs_respond(c, is_head, resp.status, resp.content_type, resp.body,
                       resp.body_len, resp.keep_alive, resp.extra_headers);
        }

        /* 消费已解析的请求 */
        if (he < c->req_len) {
            memmove(c->req, &c->req[he], (size_t)(c->req_len - he));
            c->req_len = (uint16_t)(c->req_len - he);
        } else {
            c->req_len = 0;
        }

        /* 连接已关闭或响应仍在排队：交给回调继续 */
        if (c->used != HS_ACTIVE || c->tx_len > c->tx_off ||
            c->body_off < c->body_len) {
            return;
        }
        if (c->req_len == 0u) {
            return;
        }
    }
}

/* ---------------------------------------------------------------- */
/* TCP 回调                                                          */
/* ---------------------------------------------------------------- */
static arktcp_err_t hs_recv_cb(void *arg, arktcp_tcp_pcb_t *pcb,
                               arktcp_err_t err)
{
    hs_conn_t *c = (hs_conn_t *)arg;

    if (c == NULL) {
        return err;
    }
    if (err != ARKTCP_ERR_OK) {
        hs_conn_free(c);
        return err;
    }
    if (c->used != HS_ACTIVE || c->pcb != pcb) {
        return ARKTCP_ERR_OK;
    }

    for (;;) {
        int n;

        if (c->req_len >= (uint16_t)sizeof(c->req)) {
            break;
        }
        n = arktcp_tcp_read(pcb, &c->req[c->req_len],
                            (uint16_t)(sizeof(c->req) - c->req_len));
        if (n <= 0) {
            break;
        }
        arktcp_tcp_recved(pcb, (uint16_t)n);
        c->req_len = (uint16_t)(c->req_len + (uint16_t)n);
    }
    c->idle_ms = arktcp_port_now_ms();
    hs_process(c);
    return ARKTCP_ERR_OK;
}

static arktcp_err_t hs_sent_cb(void *arg, arktcp_tcp_pcb_t *pcb,
                               uint16_t space)
{
    hs_conn_t *c = (hs_conn_t *)arg;

    (void)pcb;
    (void)space;
    if (c == NULL || c->used != HS_ACTIVE) {
        return ARKTCP_ERR_OK;
    }
    hs_flush(c);
    hs_process(c);
    return ARKTCP_ERR_OK;
}

static void hs_err_cb(void *arg, arktcp_err_t err)
{
    hs_conn_t *c = (hs_conn_t *)arg;

    (void)err;
    if (c != NULL) {
        hs_conn_free(c);
    }
}

static arktcp_err_t hs_poll_cb(void *arg, arktcp_tcp_pcb_t *pcb)
{
    hs_conn_t *c = (hs_conn_t *)arg;
    uint32_t now;

    if (c == NULL || c->used != HS_ACTIVE || c->pcb != pcb) {
        return ARKTCP_ERR_OK;
    }
    now = arktcp_port_now_ms();
    if ((uint32_t)(now - c->idle_ms) >= ARKTCP_CFG_HTTPSRV_IDLE_MS) {
        c->pcb = NULL;
        c->used = HS_CLOSING;
        (void)arktcp_tcp_abort(pcb);
        hs_conn_free(c);
    }
    return ARKTCP_ERR_OK;
}

static arktcp_err_t hs_accept_cb(void *arg, arktcp_tcp_pcb_t *newpcb,
                                 arktcp_err_t err)
{
    uint16_t i;
    hs_conn_t *c = NULL;

    (void)arg;
    if (err != ARKTCP_ERR_OK || newpcb == NULL) {
        return ARKTCP_ERR_OK;
    }
    for (i = 0; i < HS_MAX_CONNS; i++) {
        if (g_hs[i].used == HS_FREE) {
            c = &g_hs[i];
            break;
        }
    }
    if (c == NULL) {
        /* 连接槽耗尽：直接复位 */
        (void)arktcp_tcp_abort(newpcb);
        return ARKTCP_ERR_OK;
    }

    hs_conn_free(c);
    c->pcb = newpcb;
    c->used = HS_ACTIVE;
    c->idle_ms = arktcp_port_now_ms();

    arktcp_tcp_recv_cb(newpcb, hs_recv_cb, c);
    arktcp_tcp_sent_cb(newpcb, hs_sent_cb, c);
    arktcp_tcp_err_cb(newpcb, hs_err_cb, c);
    arktcp_tcp_poll_cb(newpcb, hs_poll_cb, c);
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 公共接口                                                          */
/* ---------------------------------------------------------------- */
void arktcp_httpsrv_set_handler(arktcp_httpsrv_handler_fn fn, void *arg)
{
    g_hs_handler = fn;
    g_hs_handler_arg = arg;
}

arktcp_err_t arktcp_httpsrv_init(void)
{
    uint16_t i;

    /* 可重复调用：完整复位连接池与监听状态（底层 TCP 池被整体重置后，
     * 旧的 pcb 指针已失效，必须一并丢弃）。 */
    for (i = 0; i < HS_MAX_CONNS; i++) {
        hs_conn_free(&g_hs[i]);
    }
    g_hs_listen = NULL;
    g_hs_handler = NULL;
    g_hs_handler_arg = NULL;
    memset(&g_hs_stats, 0, sizeof(g_hs_stats));
    g_hs_ready = 1;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_httpsrv_start(uint16_t port)
{
    arktcp_tcp_pcb_t *pcb;
    arktcp_err_t err;

    if (!g_hs_ready) {
        err = arktcp_httpsrv_init();
        if (err != ARKTCP_ERR_OK) {
            return err;
        }
    }
    if (g_hs_listen != NULL) {
        return ARKTCP_ERR_OK;
    }
    if (port == 0u) {
        port = (uint16_t)ARKTCP_CFG_HTTPSRV_PORT;
    }

    pcb = arktcp_tcp_new();
    if (pcb == NULL) {
        return ARKTCP_ERR_MEM;
    }
    err = arktcp_tcp_bind(pcb, NULL, port);
    if (err != ARKTCP_ERR_OK) {
        (void)arktcp_tcp_abort(pcb);
        return err;
    }
    arktcp_tcp_accept(pcb, hs_accept_cb, NULL);
    err = arktcp_tcp_listen(pcb);
    if (err != ARKTCP_ERR_OK) {
        (void)arktcp_tcp_abort(pcb);
        return err;
    }
    g_hs_listen = pcb;
    return ARKTCP_ERR_OK;
}

void arktcp_httpsrv_stop(void)
{
    uint16_t i;

    if (g_hs_listen != NULL) {
        arktcp_tcp_pcb_t *pcb = g_hs_listen;
        g_hs_listen = NULL;
        (void)arktcp_tcp_close(pcb);
    }
    for (i = 0; i < HS_MAX_CONNS; i++) {
        hs_conn_t *c = &g_hs[i];
        if (c->pcb != NULL) {
            arktcp_tcp_pcb_t *pcb = c->pcb;
            c->pcb = NULL;
            c->used = HS_CLOSING;
            (void)arktcp_tcp_abort(pcb);
        }
        hs_conn_free(c);
    }
}

int arktcp_httpsrv_running(void)
{
    return g_hs_listen != NULL ? 1 : 0;
}

uint16_t arktcp_httpsrv_conns(void)
{
    uint16_t i;
    uint16_t n = 0;

    for (i = 0; i < HS_MAX_CONNS; i++) {
        if (g_hs[i].used != HS_FREE) {
            n++;
        }
    }
    return n;
}

void arktcp_httpsrv_stats(arktcp_httpsrv_stats_t *out)
{
    if (out != NULL) {
        *out = g_hs_stats;
    }
}

void arktcp_httpsrv_reset_stats(void)
{
    memset(&g_hs_stats, 0, sizeof(g_hs_stats));
}

#endif /* ARKTCP_CFG_HTTPSRV */

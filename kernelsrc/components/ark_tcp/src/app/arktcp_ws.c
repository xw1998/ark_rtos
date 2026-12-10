/**
* @file arktcp_ws.c
* @brief WebSocket 客户端（RFC 6455）实现：握手 + 帧收发 + 分片重组。
*/
#include "arktcp_ws.h"

#if ARKTCP_CFG_WS

#include <string.h>

#include "arktcp_port.h"
#include "arktcp_tcp.h"
#include "arktcp_util.h"

/* 帧头固定部分：2 字节 + 最多 8 字节扩展长度 + 4 字节掩码 */
#define WS_HDR_MAX 14u
/* 控制帧载荷上限（RFC 6455 §5.5） */
#define WS_CTRL_MAX 125u

struct arktcp_ws_conn {
    uint8_t used;
    uint8_t state;
    uint8_t hs_done;      /**< 已发出握手请求 */
    uint8_t opcode;       /**< 正在重组的消息操作码（0 = 无） */
    uint8_t close_sent;
    uint16_t port;
    uint16_t msg_len;     /**< 重组进度 */
    uint16_t close_code;  /**< 收到/发出的关闭码 */
    uint32_t last_rx_ms;
    uint32_t start_ms;    /**< 连接发起时刻（握手超时用） */
    uint32_t ping_ms;     /**< 上次发 Ping 时刻 */
    arktcp_err_t err;
    arktcp_tcp_pcb_t *pcb;
    arktcp_ip4_addr_t server;
    char host[ARKTCP_CFG_WS_URI_MAX];
    char path[ARKTCP_CFG_WS_URI_MAX];
    char key_b64[ARKTCP_WS_KEY_B64_LEN + 1];
    char accept_b64[ARKTCP_WS_ACCEPT_B64_LEN + 1];
    uint8_t rx[ARKTCP_CFG_WS_RX_BUF];
    uint16_t rx_len;
    uint8_t msg[ARKTCP_CFG_WS_MSG_BUF];
    arktcp_ws_open_fn on_open;
    arktcp_ws_msg_fn on_msg;
    arktcp_ws_close_fn on_close;
    void *arg;
};

static struct arktcp_ws_conn g_conns[ARKTCP_CFG_WS_CONNS];
static arktcp_ws_stats_t g_stats;
static uint8_t g_tx_scratch[ARKTCP_CFG_WS_TX_BUF];

static void ws_tcp_err_cb(void *arg, arktcp_err_t err);
static arktcp_err_t ws_tcp_recv_cb(void *arg, arktcp_tcp_pcb_t *pcb,
                                   arktcp_err_t err);
static void ws_check_connected(struct arktcp_ws_conn *c);
static void ws_rx_process(struct arktcp_ws_conn *c);
static arktcp_err_t ws_send_frame(struct arktcp_ws_conn *c, uint8_t fin,
                                  uint8_t opcode, const void *data,
                                  uint16_t len);
static arktcp_err_t ws_send_handshake(struct arktcp_ws_conn *c);
static void ws_finish(struct arktcp_ws_conn *c, uint16_t code,
                      arktcp_err_t err, int notify);

/* ---------------------------------------------------------------- */
/* 小工具                                                            */
/* ---------------------------------------------------------------- */
static uint32_t ws_now(void)
{
    return arktcp_port_now_ms();
}

static int ws_reached(uint32_t now, uint32_t when)
{
    return (int32_t)(now - when) >= 0;
}

/** 追加字符串，可容纳返回 1，否则 0。 */
static int ws_puts(char *buf, uint16_t cap, uint16_t *pos, const char *s)
{
    uint16_t n = arktcp_strnlen(s, cap);
    if ((uint32_t)*pos + n >= (uint32_t)cap) {
        return 0;
    }
    memcpy(&buf[*pos], s, n);
    *pos = (uint16_t)(*pos + n);
    buf[*pos] = '\0';
    return 1;
}

static char ws_lower(char ch)
{
    return (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
}

/** 前缀忽略大小写比较。 */
static int ws_prefix_ci(const char *s, const char *pfx, uint16_t n)
{
    uint16_t i;

    for (i = 0; i < n; i++) {
        if (s[i] == '\0' || ws_lower(s[i]) != ws_lower(pfx[i])) {
            return 0;
        }
    }
    return 1;
}

/* ---------------------------------------------------------------- */
/* 生命周期                                                          */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_ws_init(void)
{
    memset(g_conns, 0, sizeof(g_conns));
    memset(&g_stats, 0, sizeof(g_stats));
    return ARKTCP_ERR_OK;
}

void arktcp_ws_reset_stats(void)
{
    memset(&g_stats, 0, sizeof(g_stats));
}

const arktcp_ws_stats_t *arktcp_ws_stats(void)
{
    return &g_stats;
}

uint16_t arktcp_ws_active(void)
{
    uint16_t i;
    uint16_t n = 0;

    for (i = 0; i < ARKTCP_CFG_WS_CONNS; i++) {
        if (g_conns[i].used != 0u) {
            n++;
        }
    }
    return n;
}

arktcp_ws_state_t arktcp_ws_state(const arktcp_ws_conn_t *c)
{
    if (c == NULL || c->used == 0u) {
        return ARKTCP_WS_CLOSED;
    }
    return (arktcp_ws_state_t)c->state;
}

/**
* @brief 关闭 TCP 并释放槽位。
* @param notify 1 = 触发 on_close 回调
*/
static void ws_finish(struct arktcp_ws_conn *c, uint16_t code,
                      arktcp_err_t err, int notify)
{
    arktcp_ws_close_fn cb;
    void *arg;

    if (c == NULL || c->used == 0u) {
        return;
    }
    if (c->pcb != NULL) {
        (void)arktcp_tcp_close(c->pcb);
        c->pcb = NULL;
    }
    c->state = ARKTCP_WS_CLOSED;
    c->err = err;
    c->close_sent = 1;
    c->close_code = code;
    cb = c->on_close;
    arg = c->arg;
    c->used = 0;
    c->rx_len = 0;
    c->msg_len = 0;
    c->opcode = 0;
    c->on_open = NULL;
    c->on_msg = NULL;
    c->on_close = NULL;
    c->arg = NULL;
    if (err != ARKTCP_ERR_OK) {
        g_stats.errors++;
    }
    if (notify != 0 && cb != NULL) {
        cb(c, code, err, arg);
    }
}

/** 协议错误：发 Close(code) 后断开。 */
static void ws_fail(struct arktcp_ws_conn *c, uint16_t code)
{
    if (c->used == 0u) {
        return;
    }
    if (c->state == ARKTCP_WS_OPEN && c->close_sent == 0u) {
        uint8_t buf[2];
        buf[0] = (uint8_t)(code >> 8);
        buf[1] = (uint8_t)(code & 0xFFu);
        (void)ws_send_frame(c, 1, ARKTCP_WS_OP_CLOSE, buf, 2);
        c->close_sent = 1;
    }
    ws_finish(c, code, ARKTCP_ERR_BUF, 1);
}

/* ---------------------------------------------------------------- */
/* 发送                                                              */
/* ---------------------------------------------------------------- */
/**
* @brief 发送一帧：帧头与掩码后的载荷分两次 write，中间用 MORE 标志衔接。
*/
static arktcp_err_t ws_send_frame(struct arktcp_ws_conn *c, uint8_t fin,
                                  uint8_t opcode, const void *data,
                                  uint16_t len)
{
    uint8_t hdr[WS_HDR_MAX];
    uint8_t mask[4];
    uint16_t hlen;
    uint16_t i;
    uint32_t m;
    int ret;

    if (c == NULL || c->used == 0u || c->pcb == NULL) {
        return ARKTCP_ERR_CONN;
    }
    if (c->state != ARKTCP_WS_OPEN && c->state != ARKTCP_WS_CLOSING) {
        return ARKTCP_ERR_CONN;
    }

    hdr[0] = (uint8_t)((fin != 0u ? 0x80u : 0x00u) | (opcode & 0x0Fu));
    if (len < 126u) {
        hdr[1] = (uint8_t)(0x80u | (uint8_t)len);
        hlen = 2;
    } else {
        hdr[1] = (uint8_t)(0x80u | 126u);
        hdr[2] = (uint8_t)(len >> 8);
        hdr[3] = (uint8_t)(len & 0xFFu);
        hlen = 4;
    }
    m = arktcp_rand();
    mask[0] = (uint8_t)(m >> 24);
    mask[1] = (uint8_t)(m >> 16);
    mask[2] = (uint8_t)(m >> 8);
    mask[3] = (uint8_t)m;
    memcpy(&hdr[hlen], mask, 4);
    hlen = (uint16_t)(hlen + 4u);

    ret = arktcp_tcp_write(c->pcb, hdr, hlen,
                           ARKTCP_TCP_WRITE_FLAG_COPY |
                               ARKTCP_TCP_WRITE_FLAG_MORE);
    if (ret != (int)hlen) {
        return ARKTCP_ERR_MEM;
    }

    /* 载荷分块掩码后写入，避免额外整块拷贝 */
    i = 0;
    while (i < len) {
        uint16_t n = (uint16_t)(len - i);
        uint16_t k;
        uint8_t more;

        if (n > (uint16_t)sizeof(g_tx_scratch)) {
            n = (uint16_t)sizeof(g_tx_scratch);
        }
        more = (uint8_t)(((uint32_t)i + n < len) ? ARKTCP_TCP_WRITE_FLAG_MORE
                                                 : 0u);
        for (k = 0; k < n; k++) {
            g_tx_scratch[k] = (uint8_t)(((const uint8_t *)data)[i + k] ^
                                        mask[(i + k) & 3u]);
        }
        ret = arktcp_tcp_write(c->pcb, g_tx_scratch, n,
                               (uint8_t)(ARKTCP_TCP_WRITE_FLAG_COPY | more));
        if (ret != (int)n) {
            return ARKTCP_ERR_MEM;
        }
        i = (uint16_t)(i + n);
    }
    arktcp_tcp_output(c->pcb);
    g_stats.frames_tx++;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_ws_send(arktcp_ws_conn_t *c, uint8_t opcode,
                            const void *data, uint16_t len)
{
    if (c == NULL || c->used == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (len > 0u && data == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (opcode != ARKTCP_WS_OP_TEXT && opcode != ARKTCP_WS_OP_BIN &&
        opcode != ARKTCP_WS_OP_CONT) {
        return ARKTCP_ERR_VAL;
    }
    return ws_send_frame(c, 1, opcode, data, len);
}

arktcp_err_t arktcp_ws_send_text(arktcp_ws_conn_t *c, const char *s)
{
    uint16_t n;

    if (s == NULL) {
        return ARKTCP_ERR_VAL;
    }
    n = arktcp_strnlen(s, 0xFFFFu);
    return arktcp_ws_send(c, ARKTCP_WS_OP_TEXT, s, n);
}

arktcp_err_t arktcp_ws_ping(arktcp_ws_conn_t *c, const void *data,
                            uint16_t len)
{
    if (c == NULL || c->used == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (len > WS_CTRL_MAX || (len > 0u && data == NULL)) {
        return ARKTCP_ERR_VAL;
    }
    if (ws_send_frame(c, 1, ARKTCP_WS_OP_PING, data, len) != ARKTCP_ERR_OK) {
        return ARKTCP_ERR_CONN;
    }
    g_stats.pings++;
    c->ping_ms = ws_now();
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_ws_close(arktcp_ws_conn_t *c, uint16_t code,
                             const char *reason)
{
    uint8_t buf[WS_CTRL_MAX] = { 0 };
    uint16_t n = 0;

    if (c == NULL || c->used == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (c->state == ARKTCP_WS_OPEN && c->close_sent == 0u) {
        if (code != 0u) {
            buf[0] = (uint8_t)(code >> 8);
            buf[1] = (uint8_t)(code & 0xFFu);
            n = 2;
            if (reason != NULL) {
                uint16_t rl = arktcp_strnlen(reason, 123u);
                memcpy(&buf[2], reason, rl);
                n = (uint16_t)(n + rl);
            }
        }
        (void)ws_send_frame(c, 1, ARKTCP_WS_OP_CLOSE, buf, n);
        c->close_sent = 1;
        c->close_code = code;
        g_stats.closes++;
    }
    ws_finish(c, code, ARKTCP_ERR_OK, 1);
    return ARKTCP_ERR_OK;
}

void arktcp_ws_abort(arktcp_ws_conn_t *c)
{
    if (c == NULL || c->used == 0u) {
        return;
    }
    if (c->pcb != NULL) {
        (void)arktcp_tcp_abort(c->pcb);
        c->pcb = NULL;
    }
    ws_finish(c, 0, ARKTCP_ERR_ABRT, 1);
}

/* ---------------------------------------------------------------- */
/* 握手                                                              */
/* ---------------------------------------------------------------- */
static arktcp_err_t ws_send_handshake(struct arktcp_ws_conn *c)
{
    char req[320];
    uint16_t pos = 0;
    const char *p;

    p = (c->path[0] != '\0') ? c->path : "/";
    req[0] = '\0';
    if (!ws_puts(req, sizeof(req), &pos, "GET ")) {
        return ARKTCP_ERR_MEM;
    }
    if (!ws_puts(req, sizeof(req), &pos, p)) {
        return ARKTCP_ERR_MEM;
    }
    if (!ws_puts(req, sizeof(req), &pos, " HTTP/1.1\r\nHost: ")) {
        return ARKTCP_ERR_MEM;
    }
    if (!ws_puts(req, sizeof(req), &pos, c->host)) {
        return ARKTCP_ERR_MEM;
    }
    if (!ws_puts(req, sizeof(req), &pos,
                 "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                 "Sec-WebSocket-Key: ")) {
        return ARKTCP_ERR_MEM;
    }
    if (!ws_puts(req, sizeof(req), &pos, c->key_b64)) {
        return ARKTCP_ERR_MEM;
    }
    if (!ws_puts(req, sizeof(req), &pos,
                 "\r\nSec-WebSocket-Version: 13\r\n\r\n")) {
        return ARKTCP_ERR_MEM;
    }
    if (arktcp_tcp_write(c->pcb, req, pos, ARKTCP_TCP_WRITE_FLAG_COPY) !=
        (int)pos) {
        return ARKTCP_ERR_MEM;
    }
    arktcp_tcp_output(c->pcb);
    c->hs_done = 1;
    c->state = ARKTCP_WS_HANDSHAKE;
    return ARKTCP_ERR_OK;
}

/** 主动打开时 TCP 建立完成的检测（协议栈不发 "连接成功" 回调，靠状态判定）。 */
static void ws_check_connected(struct arktcp_ws_conn *c)
{
    if (c->used == 0u || c->state != ARKTCP_WS_CONNECTING || c->pcb == NULL) {
        return;
    }
    if (arktcp_tcp_state(c->pcb) != ARKTCP_TCP_ESTABLISHED) {
        return;
    }
    if (ws_send_handshake(c) != ARKTCP_ERR_OK) {
        g_stats.open_fail++;
        ws_finish(c, 0, ARKTCP_ERR_MEM, 1);
    }
}

/**
* @brief 校验 101 响应头（自 rx[0..end] 含 "\r\n\r\n"）。
* @return 1 = 合法
*/
static int ws_check_handshake(struct arktcp_ws_conn *c, uint16_t end)
{
    uint16_t i;
    uint16_t line;

    if (end < 12u || c->rx[0] != 'H' || c->rx[1] != 'T' ||
        c->rx[2] != 'T' || c->rx[3] != 'P' || c->rx[4] != '/') {
        return 0;
    }
    /* 状态行：HTTP/1.x 101 */
    i = 5;
    while (i < end && c->rx[i] != ' ') {
        i++;
    }
    if (i + 4u > end) {
        return 0;
    }
    i++;
    if (c->rx[i] != '1' || c->rx[i + 1] != '0' || c->rx[i + 2] != '1') {
        return 0;
    }
    if (c->rx[i + 3] != ' ' && c->rx[i + 3] != '\r') {
        return 0;
    }

    /* 头部逐行找 Sec-WebSocket-Accept */
    line = 0;
    for (i = 0; i < end; i++) {
        if (c->rx[i] == '\n') {
            line = (uint16_t)(i + 1u);
            continue;
        }
        if (i != line) {
            continue;
        }
        if (ws_prefix_ci((const char *)&c->rx[i], "sec-websocket-accept:", 21)) {
            uint16_t v = (uint16_t)(i + 21u);
            uint16_t n = 0;
            while (v < end && (c->rx[v] == ' ' || c->rx[v] == '\t')) {
                v++;
            }
            while ((uint16_t)(v + n) < end && c->rx[v + n] != '\r' &&
                   c->rx[v + n] != '\n' && c->rx[v + n] != ' ') {
                n++;
            }
            if (n != ARKTCP_WS_ACCEPT_B64_LEN) {
                return 0;
            }
            return memcmp(&c->rx[v], c->accept_b64, n) == 0 ? 1 : 0;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* 接收                                                              */
/* ---------------------------------------------------------------- */
/** 交付一条完整消息。 */
static arktcp_err_t ws_deliver(struct arktcp_ws_conn *c, uint8_t opcode,
                               const uint8_t *data, uint16_t len)
{
    g_stats.msgs++;
    g_stats.msg_bytes += len;
    if (c->on_msg != NULL) {
        return c->on_msg(c, opcode, data, len, c->arg);
    }
    return ARKTCP_ERR_OK;
}

/** 处理一个控制帧。 */
static void ws_ctrl(struct arktcp_ws_conn *c, uint8_t opcode,
                    const uint8_t *payload, uint16_t plen)
{
    if (opcode == ARKTCP_WS_OP_CLOSE) {
        uint16_t code = 0;

        if (plen == 1u) {
            ws_fail(c, ARKTCP_WS_CLOSE_PROTO);
            return;
        }
        if (plen >= 2u) {
            code = (uint16_t)((payload[0] << 8) | payload[1]);
        }
        if (c->close_sent == 0u) {
            uint8_t echo[WS_CTRL_MAX] = { 0 };
            uint16_t n = 0;

            if (plen >= 2u) {
                echo[0] = payload[0];
                echo[1] = payload[1];
                n = 2;
            }
            (void)ws_send_frame(c, 1, ARKTCP_WS_OP_CLOSE, echo, n);
            c->close_sent = 1;
        }
        g_stats.closes++;
        ws_finish(c, code, ARKTCP_ERR_OK, 1);
        return;
    }
    if (opcode == ARKTCP_WS_OP_PING) {
        (void)ws_send_frame(c, 1, ARKTCP_WS_OP_PONG, payload, plen);
        return;
    }
    if (opcode == ARKTCP_WS_OP_PONG) {
        g_stats.pongs++;
        return;
    }
    ws_fail(c, ARKTCP_WS_CLOSE_PROTO);
}

/** 从 RX 缓冲中尽可能多地解析帧。 */
static void ws_rx_process(struct arktcp_ws_conn *c)
{
    for (;;) {
        uint8_t b0;
        uint8_t b1;
        uint8_t fin;
        uint8_t opcode;
        uint8_t masked;
        uint16_t off;
        uint32_t plen;
        uint8_t *payload;

        if (c->used == 0u) {
            return;
        }
        if (c->state == ARKTCP_WS_HANDSHAKE) {
            uint16_t i;
            int end = -1;

            for (i = 3; i < c->rx_len; i++) {
                if (c->rx[i - 3] == '\r' && c->rx[i - 2] == '\n' &&
                    c->rx[i - 1] == '\r' && c->rx[i] == '\n') {
                    end = (int)i;
                    break;
                }
            }
            if (end < 0) {
                if (c->rx_len >= (uint16_t)sizeof(c->rx)) {
                    g_stats.open_fail++;
                    ws_fail(c, ARKTCP_WS_CLOSE_TOOBIG);
                }
                return;
            }
            if (!ws_check_handshake(c, (uint16_t)end)) {
                g_stats.open_fail++;
                ws_finish(c, ARKTCP_WS_CLOSE_PROTO, ARKTCP_ERR_BUF, 1);
                return;
            }
            {
                uint16_t used = (uint16_t)(end + 1);
                memmove(c->rx, &c->rx[used], (size_t)(c->rx_len - used));
                c->rx_len = (uint16_t)(c->rx_len - used);
            }
            c->state = ARKTCP_WS_OPEN;
            c->last_rx_ms = ws_now();
            c->ping_ms = c->last_rx_ms;
            g_stats.opens++;
            if (c->on_open != NULL) {
                c->on_open(c, c->arg);
            }
            continue;
        }
        if (c->state != ARKTCP_WS_OPEN && c->state != ARKTCP_WS_CLOSING) {
            return;
        }
        if (c->rx_len < 2u) {
            return;
        }
        b0 = c->rx[0];
        b1 = c->rx[1];
        fin = (uint8_t)((b0 >> 7) & 1u);
        opcode = (uint8_t)(b0 & 0x0Fu);
        masked = (uint8_t)((b1 >> 7) & 1u);
        plen = (uint32_t)(b1 & 0x7Fu);
        off = 2;
        if ((b0 & 0x70u) != 0u) { /* RSV 位未协商扩展，必须为 0 */
            ws_fail(c, ARKTCP_WS_CLOSE_PROTO);
            return;
        }
        if (plen == 126u) {
            if (c->rx_len < 4u) {
                return;
            }
            plen = (uint32_t)(((uint16_t)c->rx[2] << 8) | c->rx[3]);
            off = 4;
        } else if (plen == 127u) {
            uint8_t k;
            if (c->rx_len < 10u) {
                return;
            }
            for (k = 2; k < 6; k++) {
                if (c->rx[k] != 0u) {
                    ws_fail(c, ARKTCP_WS_CLOSE_TOOBIG);
                    return;
                }
            }
            plen = ((uint32_t)c->rx[6] << 24) | ((uint32_t)c->rx[7] << 16) |
                   ((uint32_t)c->rx[8] << 8) | (uint32_t)c->rx[9];
            off = 10;
        }
        if (masked != 0u) {
            /* 服务端帧不得掩码 */
            ws_fail(c, ARKTCP_WS_CLOSE_PROTO);
            return;
        }
        if (plen > 0xFFFFu) {
            ws_fail(c, ARKTCP_WS_CLOSE_TOOBIG);
            return;
        }
        if ((uint32_t)c->rx_len < (uint32_t)off + plen) {
            return; /* 帧未收全 */
        }
        payload = &c->rx[off];

        if (opcode >= 0x8u) {
            if (fin == 0u || plen > WS_CTRL_MAX) {
                ws_fail(c, ARKTCP_WS_CLOSE_PROTO);
                return;
            }
            ws_ctrl(c, opcode, payload, (uint16_t)plen);
        } else if (opcode == ARKTCP_WS_OP_CONT ||
                   opcode == ARKTCP_WS_OP_TEXT || opcode == ARKTCP_WS_OP_BIN) {
            if (opcode == ARKTCP_WS_OP_CONT) {
                if (c->opcode == 0u) {
                    ws_fail(c, ARKTCP_WS_CLOSE_PROTO);
                    return;
                }
            } else {
                if (c->opcode != 0u) {
                    ws_fail(c, ARKTCP_WS_CLOSE_PROTO);
                    return;
                }
                c->opcode = opcode;
                c->msg_len = 0;
            }
            if ((uint32_t)c->msg_len + plen > sizeof(c->msg)) {
                ws_fail(c, ARKTCP_WS_CLOSE_TOOBIG);
                return;
            }
            if (plen > 0u) {
                memcpy(&c->msg[c->msg_len], payload, plen);
                c->msg_len = (uint16_t)(c->msg_len + (uint16_t)plen);
            }
            if (fin != 0u) {
                uint8_t msg_op = c->opcode;
                uint16_t msg_len = c->msg_len;

                c->opcode = 0;
                c->msg_len = 0;
                if (c->used == 0u) {
                    return;
                }
                if (ws_deliver(c, msg_op, c->msg, msg_len) < 0) {
                    ws_fail(c, ARKTCP_WS_CLOSE_PROTO);
                    return;
                }
            }
        } else {
            ws_fail(c, ARKTCP_WS_CLOSE_PROTO);
            return;
        }
        if (c->used == 0u) {
            return;
        }
        {
            uint32_t used = (uint32_t)off + plen;
            memmove(c->rx, &c->rx[used], (size_t)((uint32_t)c->rx_len - used));
            c->rx_len = (uint16_t)((uint32_t)c->rx_len - used);
        }
        c->last_rx_ms = ws_now();
    }
}

static arktcp_err_t ws_tcp_recv_cb(void *arg, arktcp_tcp_pcb_t *pcb,
                                   arktcp_err_t err)
{
    struct arktcp_ws_conn *c = (struct arktcp_ws_conn *)arg;

    if (c == NULL || c->used == 0u) {
        return ARKTCP_ERR_OK;
    }
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    if (c->pcb != pcb) {
        return ARKTCP_ERR_OK;
    }
    ws_check_connected(c);
    if (c->used == 0u) {
        return ARKTCP_ERR_OK;
    }
    for (;;) {
        int n;

        if (c->rx_len >= (uint16_t)sizeof(c->rx)) {
            break;
        }
        n = arktcp_tcp_read(pcb, &c->rx[c->rx_len],
                            (uint16_t)(sizeof(c->rx) - c->rx_len));
        if (n <= 0) {
            break;
        }
        arktcp_tcp_recved(pcb, (uint16_t)n);
        c->rx_len = (uint16_t)(c->rx_len + (uint16_t)n);
    }
    ws_rx_process(c);
    return ARKTCP_ERR_OK;
}

static void ws_tcp_err_cb(void *arg, arktcp_err_t err)
{
    struct arktcp_ws_conn *c = (struct arktcp_ws_conn *)arg;

    if (c == NULL || c->used == 0u) {
        return;
    }
    c->pcb = NULL;
    if (err == ARKTCP_ERR_OK) {
        /* 连接建立成功：发出握手请求 */
        if (c->state == ARKTCP_WS_CONNECTING) {
            if (ws_send_handshake(c) != ARKTCP_ERR_OK) {
                g_stats.open_fail++;
                ws_finish(c, 0, ARKTCP_ERR_MEM, 1);
            }
        }
        return;
    }
    ws_finish(c, 0, err, 1);
}

/* ---------------------------------------------------------------- */
/* 公共接口                                                          */
/* ---------------------------------------------------------------- */
arktcp_ws_conn_t *arktcp_ws_connect(const arktcp_ip4_addr_t *server,
                                    uint16_t port, const char *host,
                                    const char *path,
                                    arktcp_ws_open_fn on_open,
                                    arktcp_ws_msg_fn on_msg,
                                    arktcp_ws_close_fn on_close, void *arg)
{
    struct arktcp_ws_conn *c = NULL;
    arktcp_tcp_pcb_t *pcb;
    uint8_t nonce[16];
    char keybuf[96];
    uint16_t i;
    arktcp_err_t rc;

    if (server == NULL || host == NULL) {
        return NULL;
    }
    if (port == 0u) {
        port = ARKTCP_WS_PORT;
    }
    for (i = 0; i < ARKTCP_CFG_WS_CONNS; i++) {
        if (g_conns[i].used == 0u) {
            c = &g_conns[i];
            break;
        }
    }
    if (c == NULL) {
        return NULL;
    }
    if (arktcp_strnlen(host, ARKTCP_CFG_WS_URI_MAX) >=
        (uint16_t)ARKTCP_CFG_WS_URI_MAX) {
        return NULL;
    }
    memset(c, 0, sizeof(*c));
    c->server = *server;
    c->port = port;
    memcpy(c->host, host, arktcp_strnlen(host, ARKTCP_CFG_WS_URI_MAX));
    c->host[arktcp_strnlen(host, ARKTCP_CFG_WS_URI_MAX)] = '\0';
    if (path != NULL) {
        uint16_t pl = arktcp_strnlen(path, ARKTCP_CFG_WS_URI_MAX);
        if (pl >= (uint16_t)ARKTCP_CFG_WS_URI_MAX) {
            return NULL;
        }
        memcpy(c->path, path, pl);
        c->path[pl] = '\0';
    }
    c->on_open = on_open;
    c->on_msg = on_msg;
    c->on_close = on_close;
    c->arg = arg;

    /* Sec-WebSocket-Key = base64(16 字节随机数) */
    for (i = 0; i < 16u; i += 4u) {
        uint32_t r = arktcp_rand();
        nonce[i] = (uint8_t)(r >> 24);
        nonce[i + 1] = (uint8_t)(r >> 16);
        nonce[i + 2] = (uint8_t)(r >> 8);
        nonce[i + 3] = (uint8_t)r;
    }
    if (arktcp_base64_encode(nonce, 16u, keybuf, sizeof(keybuf)) !=
        (int)ARKTCP_WS_KEY_B64_LEN) {
        return NULL;
    }
    memcpy(c->key_b64, keybuf, ARKTCP_WS_KEY_B64_LEN);
    c->key_b64[ARKTCP_WS_KEY_B64_LEN] = '\0';

    /* 期望的 Accept = base64(SHA1(key + GUID)) */
    {
        uint8_t digest[20];
        uint16_t n = ARKTCP_WS_KEY_B64_LEN;

        memcpy(keybuf, c->key_b64, n);
        memcpy(&keybuf[n], ARKTCP_WS_GUID, sizeof(ARKTCP_WS_GUID) - 1u);
        arktcp_sha1(keybuf, (uint32_t)(n + sizeof(ARKTCP_WS_GUID) - 1u),
                    digest);
        if (arktcp_base64_encode(digest, 20u, keybuf, sizeof(keybuf)) !=
            (int)ARKTCP_WS_ACCEPT_B64_LEN) {
            return NULL;
        }
        memcpy(c->accept_b64, keybuf, ARKTCP_WS_ACCEPT_B64_LEN);
        c->accept_b64[ARKTCP_WS_ACCEPT_B64_LEN] = '\0';
    }

    pcb = arktcp_tcp_new();
    if (pcb == NULL) {
        return NULL;
    }
    arktcp_tcp_set_nodelay(pcb, 1);
    arktcp_tcp_recv_cb(pcb, ws_tcp_recv_cb, c);
    arktcp_tcp_err_cb(pcb, ws_tcp_err_cb, c);
    c->pcb = pcb;
    c->used = 1;
    c->state = ARKTCP_WS_CONNECTING;
    c->start_ms = ws_now();
    c->last_rx_ms = c->start_ms;
    c->ping_ms = c->start_ms;
    g_stats.connects++;

    rc = arktcp_tcp_connect(pcb, server, port);
    if (rc != ARKTCP_ERR_INPROGRESS && rc != ARKTCP_ERR_OK) {
        (void)arktcp_tcp_abort(pcb);
        c->pcb = NULL;
        c->used = 0;
        return NULL;
    }
    if (rc == ARKTCP_ERR_OK) {
        if (ws_send_handshake(c) != ARKTCP_ERR_OK) {
            (void)arktcp_tcp_abort(pcb);
            c->pcb = NULL;
            c->used = 0;
            return NULL;
        }
    }
    return c;
}

void arktcp_ws_tmr(uint32_t now_ms)
{
    uint16_t i;

    for (i = 0; i < ARKTCP_CFG_WS_CONNS; i++) {
        struct arktcp_ws_conn *c = &g_conns[i];

        if (c->used == 0u) {
            continue;
        }
        if (c->state == ARKTCP_WS_CONNECTING) {
            ws_check_connected(c);
            if (c->used == 0u) {
                continue;
            }
        }
        if (c->state == ARKTCP_WS_CONNECTING || c->state == ARKTCP_WS_HANDSHAKE) {
            if (ws_reached(now_ms, c->start_ms + ARKTCP_CFG_WS_HANDSHAKE_MS)) {
                g_stats.open_fail++;
                ws_finish(c, 0, ARKTCP_ERR_TIMEOUT, 1);
            }
            continue;
        }
        if (c->state == ARKTCP_WS_OPEN && ARKTCP_CFG_WS_PING_MS > 0u) {
            if (ws_reached(now_ms, c->ping_ms + ARKTCP_CFG_WS_PING_MS)) {
                (void)arktcp_ws_ping(c, NULL, 0);
            }
        }
    }
}

#endif /* ARKTCP_CFG_WS */

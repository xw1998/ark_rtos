/**
* @file arktcp_telnet.c
* @brief Telnet 服务端实现（IAC 协商、行编辑、转义收发）。
*
* 每个会话持有：解析状态机、行缓冲、发送队列。发送采用「小环形队列 +
* 发送回调续推」的方式，保证在 TCP 发送缓冲满时不丢数据。
*/
#include "arktcp_priv.h"
#include "arktcp_telnet.h"
#include "arktcp_tcp.h"
#include "arktcp_util.h"

#include <string.h>

#if ARKTCP_CFG_TELNET

#define TN_MAX_SESS ARKTCP_CFG_TELNET_SESSIONS
#define TN_RX_MAX   ARKTCP_CFG_TELNET_RX_BUF
#define TN_LINE_MAX ARKTCP_CFG_TELNET_LINE_MAX
#define TN_TX_MAX   256u
#define TN_ECHO_MAX 64u

/* 解析状态 */
#define TN_ST_DATA    0u
#define TN_ST_IAC     1u
#define TN_ST_OPT     2u
#define TN_ST_SUB     3u
#define TN_ST_SUB_IAC 4u

struct arktcp_telnet_session {
    arktcp_tcp_pcb_t *pcb;
    uint8_t used;
    uint8_t closing;
    uint8_t pstate;
    uint8_t verb;
    uint8_t subopt;
    uint8_t sub_len;
    uint8_t sub[8];
    uint8_t saw_cr;
    uint16_t line_len;
    uint16_t tx_len;
    uint16_t tx_off;
    uint32_t idle_ms;
    uint16_t naws_w;
    uint16_t naws_h;
    uint8_t line[TN_LINE_MAX];
    uint8_t tx[TN_TX_MAX];
};

static struct arktcp_telnet_session g_tn[TN_MAX_SESS];
static arktcp_tcp_pcb_t *g_tn_listen;
static arktcp_telnet_open_fn g_tn_on_open;
static arktcp_telnet_data_fn g_tn_on_data;
static arktcp_telnet_close_fn g_tn_on_close;
static void *g_tn_arg;
static arktcp_telnet_stats_t g_tn_stats;
static uint8_t g_tn_ready;

/* ---------------------------------------------------------------- */
/* 发送                                                              */
/* ---------------------------------------------------------------- */
static void tn_flush(struct arktcp_telnet_session *s)
{
    while (s->tx_off < s->tx_len) {
        int n;

        if (s->pcb == NULL) {
            s->tx_off = 0;
            s->tx_len = 0;
            return;
        }
        n = arktcp_tcp_write(s->pcb, &s->tx[s->tx_off],
                             (uint16_t)(s->tx_len - s->tx_off), 0);
        if (n <= 0) {
            return;
        }
        s->tx_off = (uint16_t)(s->tx_off + (uint16_t)n);
        g_tn_stats.bytes_out += (uint32_t)n;
    }
    s->tx_off = 0;
    s->tx_len = 0;
}

/* 把 data（0xFF 双写转义）排入发送队列；不足空间时先冲刷再试。 */
static int tn_queue(struct arktcp_telnet_session *s, const uint8_t *data,
                    uint16_t len)
{
    uint16_t i;
    uint16_t need = len;

    if (s == NULL || s->used == 0u || s->closing != 0u) {
        return -1;
    }
    for (i = 0; i < len; i++) {
        if (data[i] == ARKTCP_TELNET_IAC) {
            need++;
        }
    }
    if ((uint32_t)s->tx_len + need > TN_TX_MAX) {
        tn_flush(s);
        if ((uint32_t)s->tx_len + need > TN_TX_MAX) {
            return -1;
        }
    }
    for (i = 0; i < len; i++) {
        s->tx[s->tx_len++] = data[i];
        if (data[i] == ARKTCP_TELNET_IAC) {
            s->tx[s->tx_len++] = ARKTCP_TELNET_IAC;
        }
    }
    tn_flush(s);
    return (int)len;
}

/* 分块投递：单次排队不超过半个发送缓冲，超出部分循环排入。
 * 返回已接受的字节数；发送缓冲暂满时提前返回已接受量（>=0）。 */
static int tn_send_chunked(struct arktcp_telnet_session *s,
                           const uint8_t *data, uint16_t len)
{
    uint16_t off = 0;

    while (off < len) {
        uint16_t chunk = (uint16_t)(len - off);
        int r;

        if (chunk > (uint16_t)(TN_TX_MAX / 2u)) {
            chunk = (uint16_t)(TN_TX_MAX / 2u);
        }
        r = tn_queue(s, &data[off], chunk);
        if (r < 0) {
            break;
        }
        off = (uint16_t)(off + (uint16_t)r);
    }
    if (off == 0u && len > 0u) {
        return -1;
    }
    return (int)off;
}

static void tn_cmd(struct arktcp_telnet_session *s, uint8_t verb, uint8_t opt)
{
    uint8_t b[3];

    b[0] = ARKTCP_TELNET_IAC;
    b[1] = verb;
    b[2] = opt;
    (void)tn_queue(s, b, 3u);
}

/* ---------------------------------------------------------------- */
/* 会话生命周期                                                      */
/* ---------------------------------------------------------------- */
static void tn_conn_free(struct arktcp_telnet_session *s)
{
    s->pcb = NULL;
    s->used = 0u;
    s->closing = 0u;
    s->pstate = TN_ST_DATA;
    s->verb = 0u;
    s->subopt = 0u;
    s->sub_len = 0u;
    s->saw_cr = 0u;
    s->line_len = 0u;
    s->tx_len = 0u;
    s->tx_off = 0u;
    s->idle_ms = 0u;
    s->naws_w = 0u;
    s->naws_h = 0u;
}

/* 行模式回显缓冲：把逐字节回显攒成整块再交给 tn_queue，
 * 避免每个字符一次 tcp_write 产生大量单字节段。 */
static void tn_echo_add(struct arktcp_telnet_session *s, uint8_t *buf,
                        uint16_t *used, const uint8_t *data, uint16_t len)
{
    if ((uint32_t)*used + len > (uint32_t)TN_ECHO_MAX) {
        if (*used > 0u) {
            (void)tn_queue(s, buf, *used);
            *used = 0u;
        }
    }
    if (len > TN_ECHO_MAX) {
        (void)tn_queue(s, data, len);
        return;
    }
    memcpy(&buf[*used], data, len);
    *used = (uint16_t)(*used + len);
}

static void tn_deliver(struct arktcp_telnet_session *s, const uint8_t *data,
                       uint16_t len)
{
    if (len == 0u) {
        return;
    }
    g_tn_stats.bytes_in += (uint32_t)len;
#if ARKTCP_CFG_TELNET_LINE_MODE
    {
        uint16_t i;
        uint8_t echo[TN_ECHO_MAX];
        uint16_t echo_len = 0u;

        for (i = 0; i < len; i++) {
            uint8_t ch = data[i];

            if (ch == '\r') {
                s->saw_cr = 1u;
                if (g_tn_on_data != NULL) {
                    g_tn_on_data(s, s->line, s->line_len, g_tn_arg);
                }
                g_tn_stats.lines++;
                s->line_len = 0u;
                tn_echo_add(s, echo, &echo_len, (const uint8_t *)"\r\n", 2u);
                continue;
            }
            if (ch == '\n') {
                if (s->saw_cr != 0u) {
                    s->saw_cr = 0u;   /* CRLF：已经提交过 */
                    continue;
                }
                if (g_tn_on_data != NULL) {
                    g_tn_on_data(s, s->line, s->line_len, g_tn_arg);
                }
                g_tn_stats.lines++;
                s->line_len = 0u;
                tn_echo_add(s, echo, &echo_len, (const uint8_t *)"\r\n", 2u);
                continue;
            }
            s->saw_cr = 0u;
            if (ch == 0x7Fu || ch == 0x08u) {
                if (s->line_len > 0u) {
                    s->line_len--;
                    tn_echo_add(s, echo, &echo_len,
                                (const uint8_t *)"\b \b", 3u);
                }
                continue;
            }
            if (ch == 0x03u) {                 /* ^C：丢弃当前行 */
                s->line_len = 0u;
                tn_echo_add(s, echo, &echo_len, (const uint8_t *)"^C\r\n", 4u);
                continue;
            }
            if (ch < 0x20u) {
                continue;                      /* 其它控制字符忽略 */
            }
            if (s->line_len >= (uint16_t)(TN_LINE_MAX - 1u)) {
                tn_echo_add(s, echo, &echo_len, (const uint8_t *)"\a", 1u);
                continue;
            }
            s->line[s->line_len++] = ch;
            tn_echo_add(s, echo, &echo_len, &ch, 1u);  /* 本地回显 */
        }
        if (echo_len > 0u) {
            (void)tn_queue(s, echo, echo_len);
        }
    }
#else
    g_tn_stats.msgs++;
    if (g_tn_on_data != NULL) {
        g_tn_on_data(s, data, len, g_tn_arg);
    }
#endif
}

static void tn_close(struct arktcp_telnet_session *s, int abortive)
{
    arktcp_tcp_pcb_t *pcb;

    if (s == NULL || s->used == 0u) {
        return;
    }
    pcb = s->pcb;
    g_tn_stats.closes++;
    s->pcb = NULL;
    s->used = 0u;
    s->closing = 1u;
    s->tx_len = 0u;
    s->tx_off = 0u;
    if (pcb != NULL) {
        if (abortive) {
            (void)arktcp_tcp_abort(pcb);
        } else if (arktcp_tcp_close(pcb) == NULL) {
            /* 已经关闭 */
        }
    }
    if (g_tn_on_close != NULL) {
        g_tn_on_close(s, g_tn_arg);
    }
    tn_conn_free(s);
}

/* ---------------------------------------------------------------- */
/* 解析与协商                                                        */
/* ---------------------------------------------------------------- */
static int tn_opt_supported(uint8_t opt)
{
    if (opt == ARKTCP_TELNET_OPT_SGA) {
        return 1;
    }
#if ARKTCP_CFG_TELNET_LINE_MODE
    if (opt == ARKTCP_TELNET_OPT_ECHO) {
        return 1;
    }
#endif
    return 0;
}

static void tn_handle_verb(struct arktcp_telnet_session *s, uint8_t verb,
                           uint8_t opt)
{
    switch (verb) {
    case ARKTCP_TELNET_DO:
        if (tn_opt_supported(opt)) {
            tn_cmd(s, ARKTCP_TELNET_WILL, opt);
        } else {
            tn_cmd(s, ARKTCP_TELNET_WONT, opt);
        }
        break;
    case ARKTCP_TELNET_DONT:
        tn_cmd(s, ARKTCP_TELNET_WONT, opt);
        break;
    case ARKTCP_TELNET_WILL:
        if (opt == ARKTCP_TELNET_OPT_SGA || opt == ARKTCP_TELNET_OPT_TTYPE ||
            opt == ARKTCP_TELNET_OPT_NAWS) {
            tn_cmd(s, ARKTCP_TELNET_DO, opt);
        } else {
            tn_cmd(s, ARKTCP_TELNET_DONT, opt);
        }
        break;
    case ARKTCP_TELNET_WONT:
    default:
        tn_cmd(s, ARKTCP_TELNET_DONT, opt);
        break;
    }
}

static void tn_sub_done(struct arktcp_telnet_session *s)
{
    if (s->subopt == ARKTCP_TELNET_OPT_NAWS && s->sub_len == 4u) {
        s->naws_w = (uint16_t)(((uint16_t)s->sub[0] << 8) | s->sub[1]);
        s->naws_h = (uint16_t)(((uint16_t)s->sub[2] << 8) | s->sub[3]);
    }
    s->sub_len = 0u;
}

/* 处理一块已读入的原始字节，返回是否需要继续读。 */
static void tn_feed(struct arktcp_telnet_session *s, const uint8_t *buf,
                    uint16_t len)
{
    uint16_t i = 0;
    uint8_t out[TN_RX_MAX] = { 0 };
    uint16_t out_len = 0;

    while (i < len) {
        uint8_t b = buf[i++];

        switch (s->pstate) {
        case TN_ST_DATA:
            if (b == ARKTCP_TELNET_IAC) {
                s->pstate = TN_ST_IAC;
            } else if (out_len < (uint16_t)sizeof(out)) {
                out[out_len++] = b;
            }
            break;
        case TN_ST_IAC:
            if (b == ARKTCP_TELNET_IAC) {
                s->pstate = TN_ST_DATA;
                if (out_len < (uint16_t)sizeof(out)) {
                    out[out_len++] = ARKTCP_TELNET_IAC;
                }
            } else if (b == ARKTCP_TELNET_DO || b == ARKTCP_TELNET_DONT ||
                       b == ARKTCP_TELNET_WILL || b == ARKTCP_TELNET_WONT) {
                s->verb = b;
                s->pstate = TN_ST_OPT;
            } else if (b == ARKTCP_TELNET_SB) {
                s->subopt = 0u;
                s->sub_len = 0u;
                s->pstate = TN_ST_SUB;
            } else {
                /* 单字节命令（NOP/GA/DM 等）忽略 */
                s->pstate = TN_ST_DATA;
            }
            break;
        case TN_ST_OPT:
            tn_handle_verb(s, s->verb, b);
            s->pstate = TN_ST_DATA;
            break;
        case TN_ST_SUB:
            if (b == ARKTCP_TELNET_IAC) {
                s->pstate = TN_ST_SUB_IAC;
            } else if (s->subopt == 0u && s->sub_len == 0u) {
                s->subopt = b;             /* 子协商首个字节是选项号 */
                s->sub_len = 0u;
            } else if (s->sub_len < (uint8_t)sizeof(s->sub)) {
                s->sub[s->sub_len++] = b;
            }
            break;
        case TN_ST_SUB_IAC:
        default:
            if (b == ARKTCP_TELNET_SE) {
                tn_sub_done(s);
                s->pstate = TN_ST_DATA;
            } else if (b == ARKTCP_TELNET_IAC) {
                if (s->sub_len < (uint8_t)sizeof(s->sub)) {
                    s->sub[s->sub_len++] = ARKTCP_TELNET_IAC;
                }
                s->pstate = TN_ST_SUB;
            } else {
                s->pstate = TN_ST_SUB;
            }
            break;
        }
    }
    tn_deliver(s, out, out_len);
}

/* ---------------------------------------------------------------- */
/* TCP 回调                                                          */
/* ---------------------------------------------------------------- */
static arktcp_err_t tn_recv_cb(void *arg, arktcp_tcp_pcb_t *pcb,
                               arktcp_err_t err)
{
    struct arktcp_telnet_session *s = (struct arktcp_telnet_session *)arg;
    uint8_t buf[TN_RX_MAX];

    if (s == NULL || s->used == 0u || s->pcb != pcb) {
        return ARKTCP_ERR_OK;
    }
    if (err != ARKTCP_ERR_OK) {
        tn_close(s, 1);
        return ARKTCP_ERR_OK;
    }
    for (;;) {
        int n = arktcp_tcp_read(pcb, buf, (uint16_t)sizeof(buf));

        if (n <= 0) {
            break;
        }
        arktcp_tcp_recved(pcb, (uint16_t)n);
        s->idle_ms = arktcp_port_now_ms();
        tn_feed(s, buf, (uint16_t)n);
        if (s->used == 0u) {
            break;
        }
    }
    return ARKTCP_ERR_OK;
}

static arktcp_err_t tn_sent_cb(void *arg, arktcp_tcp_pcb_t *pcb,
                               uint16_t space)
{
    struct arktcp_telnet_session *s = (struct arktcp_telnet_session *)arg;

    (void)pcb;
    (void)space;
    if (s == NULL || s->used == 0u) {
        return ARKTCP_ERR_OK;
    }
    tn_flush(s);
    return ARKTCP_ERR_OK;
}

static void tn_err_cb(void *arg, arktcp_err_t err)
{
    struct arktcp_telnet_session *s = (struct arktcp_telnet_session *)arg;

    (void)err;
    if (s != NULL && s->used != 0u) {
        g_tn_stats.errors++;
        tn_close(s, 1);
    }
}

static arktcp_err_t tn_poll_cb(void *arg, arktcp_tcp_pcb_t *pcb)
{
    struct arktcp_telnet_session *s = (struct arktcp_telnet_session *)arg;
    uint32_t now;

    if (s == NULL || s->used == 0u || s->pcb != pcb) {
        return ARKTCP_ERR_OK;
    }
    tn_flush(s);
#if ARKTCP_CFG_TELNET_IDLE_MS > 0
    now = arktcp_port_now_ms();
    if ((uint32_t)(now - s->idle_ms) >= (uint32_t)ARKTCP_CFG_TELNET_IDLE_MS) {
        tn_close(s, 1);
    }
#else
    (void)now;
#endif
    return ARKTCP_ERR_OK;
}

static arktcp_err_t tn_accept_cb(void *arg, arktcp_tcp_pcb_t *newpcb,
                                 arktcp_err_t err)
{
    struct arktcp_telnet_session *s = NULL;
    uint16_t i;

    (void)arg;
    if (err != ARKTCP_ERR_OK || newpcb == NULL) {
        return ARKTCP_ERR_OK;
    }
    for (i = 0; i < TN_MAX_SESS; i++) {
        if (g_tn[i].used == 0u) {
            s = &g_tn[i];
            break;
        }
    }
    if (s == NULL) {
        g_tn_stats.rejects++;
        (void)arktcp_tcp_abort(newpcb);
        return ARKTCP_ERR_OK;
    }

    tn_conn_free(s);
    s->pcb = newpcb;
    s->used = 1u;
    s->closing = 0u;
    s->idle_ms = arktcp_port_now_ms();
    g_tn_stats.accepts++;

    arktcp_tcp_recv_cb(newpcb, tn_recv_cb, s);
    arktcp_tcp_sent_cb(newpcb, tn_sent_cb, s);
    arktcp_tcp_err_cb(newpcb, tn_err_cb, s);
    arktcp_tcp_poll_cb(newpcb, tn_poll_cb, s);

    /* 初始协商 */
    tn_cmd(s, ARKTCP_TELNET_WILL, ARKTCP_TELNET_OPT_SGA);
#if ARKTCP_CFG_TELNET_LINE_MODE
    tn_cmd(s, ARKTCP_TELNET_WILL, ARKTCP_TELNET_OPT_ECHO);
#else
    tn_cmd(s, ARKTCP_TELNET_WONT, ARKTCP_TELNET_OPT_ECHO);
#endif
    g_tn_stats.opens++;
    if (g_tn_on_open != NULL) {
        g_tn_on_open(s, g_tn_arg);
    }
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 公共接口                                                          */
/* ---------------------------------------------------------------- */
void arktcp_telnet_set_handler(arktcp_telnet_open_fn on_open,
                               arktcp_telnet_data_fn on_data,
                               arktcp_telnet_close_fn on_close, void *arg)
{
    g_tn_on_open = on_open;
    g_tn_on_data = on_data;
    g_tn_on_close = on_close;
    g_tn_arg = arg;
}

arktcp_err_t arktcp_telnet_init(void)
{
    uint16_t i;

    for (i = 0; i < TN_MAX_SESS; i++) {
        tn_conn_free(&g_tn[i]);
    }
    g_tn_listen = NULL;
    memset(&g_tn_stats, 0, sizeof(g_tn_stats));
    g_tn_ready = 1u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_telnet_start(uint16_t port)
{
    arktcp_tcp_pcb_t *pcb;
    arktcp_err_t err;

    if (g_tn_ready == 0u) {
        err = arktcp_telnet_init();
        if (err != ARKTCP_ERR_OK) {
            return err;
        }
    }
    if (g_tn_listen != NULL) {
        return ARKTCP_ERR_OK;
    }
    if (port == 0u) {
        port = (uint16_t)ARKTCP_CFG_TELNET_PORT;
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
    arktcp_tcp_accept(pcb, tn_accept_cb, NULL);
    err = arktcp_tcp_listen(pcb);
    if (err != ARKTCP_ERR_OK) {
        (void)arktcp_tcp_abort(pcb);
        return err;
    }
    g_tn_listen = pcb;
    return ARKTCP_ERR_OK;
}

void arktcp_telnet_stop(void)
{
    uint16_t i;

    if (g_tn_listen != NULL) {
        arktcp_tcp_pcb_t *pcb = g_tn_listen;

        g_tn_listen = NULL;
        (void)arktcp_tcp_close(pcb);
    }
    for (i = 0; i < TN_MAX_SESS; i++) {
        if (g_tn[i].used != 0u) {
            tn_close(&g_tn[i], 1);
        }
    }
}

int arktcp_telnet_running(void)
{
    return g_tn_listen != NULL ? 1 : 0;
}

int arktcp_telnet_send(arktcp_telnet_session_t *s, const void *data,
                       uint16_t len)
{
    if (data == NULL && len > 0u) {
        return -1;
    }
    return tn_send_chunked(s, (const uint8_t *)data, len);
}

int arktcp_telnet_puts(arktcp_telnet_session_t *s, const char *str)
{
    if (str == NULL) {
        return -1;
    }
    return tn_send_chunked(s, (const uint8_t *)str,
                           (uint16_t)arktcp_strnlen(str, 0xFFFFu));
}

void arktcp_telnet_close(arktcp_telnet_session_t *s)
{
    if (s != NULL && s->used != 0u) {
        tn_flush(s);
        tn_close(s, 1);
    }
}

uint16_t arktcp_telnet_active(void)
{
    uint16_t i;
    uint16_t n = 0u;

    for (i = 0; i < TN_MAX_SESS; i++) {
        if (g_tn[i].used != 0u) {
            n++;
        }
    }
    return n;
}

void arktcp_telnet_stats(arktcp_telnet_stats_t *out)
{
    if (out != NULL) {
        *out = g_tn_stats;
    }
}

void arktcp_telnet_reset_stats(void)
{
    memset(&g_tn_stats, 0, sizeof(g_tn_stats));
}

void arktcp_telnet_tmr(uint32_t now_ms)
{
    uint16_t i;

#if ARKTCP_CFG_TELNET_IDLE_MS > 0
    for (i = 0; i < TN_MAX_SESS; i++) {
        struct arktcp_telnet_session *s = &g_tn[i];

        if (s->used != 0u &&
            (uint32_t)(now_ms - s->idle_ms) >= (uint32_t)ARKTCP_CFG_TELNET_IDLE_MS) {
            tn_close(s, 1);
        }
    }
#else
    (void)now_ms;
    (void)i;
#endif
}

#else /* !ARKTCP_CFG_TELNET */

void arktcp_telnet_set_handler(arktcp_telnet_open_fn on_open,
                               arktcp_telnet_data_fn on_data,
                               arktcp_telnet_close_fn on_close, void *arg)
{
    (void)on_open; (void)on_data; (void)on_close; (void)arg;
}
arktcp_err_t arktcp_telnet_init(void) { return ARKTCP_ERR_OK; }
arktcp_err_t arktcp_telnet_start(uint16_t port) { (void)port; return ARKTCP_ERR_OK; }
void arktcp_telnet_stop(void) { }
int arktcp_telnet_running(void) { return 0; }
int arktcp_telnet_send(arktcp_telnet_session_t *s, const void *data, uint16_t len)
{
    (void)s; (void)data; (void)len; return -1;
}
int arktcp_telnet_puts(arktcp_telnet_session_t *s, const char *str)
{
    (void)s; (void)str; return -1;
}
void arktcp_telnet_close(arktcp_telnet_session_t *s) { (void)s; }
uint16_t arktcp_telnet_active(void) { return 0u; }
void arktcp_telnet_stats(arktcp_telnet_stats_t *out) { (void)out; }
void arktcp_telnet_reset_stats(void) { }
void arktcp_telnet_tmr(uint32_t now_ms) { (void)now_ms; }

#endif /* ARKTCP_CFG_TELNET */

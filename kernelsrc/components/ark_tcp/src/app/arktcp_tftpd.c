/**
* @file arktcp_tftpd.c
* @brief TFTP 服务端实现（RFC 1350 + 选项协商），见 arktcp_tftpd.h。
*/
#include "arktcp_priv.h"
#include "arktcp_tftpd.h"
#include "arktcp_udp.h"

#include <string.h>

#define TFD_OP_RRQ   1u
#define TFD_OP_WRQ   2u
#define TFD_OP_DATA  3u
#define TFD_OP_ACK   4u
#define TFD_OP_ERROR 5u
#define TFD_OP_OACK  6u

#define TFD_ERR_NOTFOUND 1u
#define TFD_ERR_ACCESS   2u
#define TFD_ERR_DISK     3u
#define TFD_ERR_ILLEGAL  4u
#define TFD_ERR_TID      5u

#define TFD_ST_TX 1u   /* 本端发 DATA，等 ACK */
#define TFD_ST_RX 2u   /* 本端收 DATA，回 ACK */

typedef struct {
    uint8_t used;
    uint8_t state;
    uint8_t retries;
    uint8_t netascii;
    uint8_t rx_pend_cr;
    uint8_t pend_valid;
    uint8_t pend_byte;
    uint8_t in_eof;
    uint8_t tx_started;
    uint16_t blksize;
    uint16_t block;         /* 最近发送/已确认的块号 */
    uint16_t last_len;
    uint16_t timeout_ms;
    uint16_t peer_port;
    uint32_t total;
    uint32_t read_off;
    uint32_t next_tx_ms;
    arktcp_ip4_addr_t peer;
    void *h;
    arktcp_udp_pcb_t *pcb;
    uint16_t in_len;
    uint16_t in_pos;
    uint8_t inbuf[ARKTCP_CFG_TFTPD_BLKSIZE];
    uint8_t txbuf[4u + ARKTCP_CFG_TFTPD_BLKSIZE];
    uint8_t rxbuf[4u + ARKTCP_CFG_TFTPD_BLKSIZE];
} tfd_slot_t;

static tfd_slot_t g_tfd[ARKTCP_CFG_TFTPD_MAX];
static arktcp_tftpd_stats_t g_tfd_stats;
static arktcp_udp_pcb_t *g_tfd_listen;
static arktcp_tftpd_open_cb_t g_tfd_open;
static arktcp_tftpd_read_cb_t g_tfd_read;
static arktcp_tftpd_write_cb_t g_tfd_write;
static arktcp_tftpd_close_cb_t g_tfd_close;

static void tfd_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                     const arktcp_ip4_addr_t *addr, uint16_t port);

static uint16_t tfd_rb16(const uint8_t *b)
{
    return (uint16_t)(((uint16_t)b[0] << 8) | b[1]);
}

static void tfd_wb16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v >> 8);
    b[1] = (uint8_t)v;
}

static void tfd_slot_close(tfd_slot_t *s, int err)
{
    arktcp_tftpd_close_cb_t cb = g_tfd_close;

    if (s->pcb != NULL) {
        arktcp_udp_remove(s->pcb);
        s->pcb = NULL;
    }
    if (err != 0) {
        g_tfd_stats.errors++;
    }
    if (cb != NULL && s->h != NULL) {
        cb(s->h, err, s->total);
    }
    memset(s, 0, sizeof(*s));
}

/* 发送整包（内部使用 arktcp_udp_send，载荷会被拷贝进 pbuf）。 */
static arktcp_err_t tfd_send(tfd_slot_t *s, const uint8_t *buf, uint16_t len)
{
    if (s->pcb == NULL) {
        return ARKTCP_ERR_VAL;
    }
    return arktcp_udp_send(s->pcb, buf, len);
}

static void tfd_send_error(tfd_slot_t *s, uint8_t code, const char *msg)
{
    uint8_t buf[4u + 64u];
    uint16_t n = 0;

    tfd_wb16(buf, TFD_OP_ERROR);
    buf[2] = 0;
    buf[3] = code;
    n = 4;
    if (msg != NULL) {
        while (n < (uint16_t)(sizeof(buf) - 1u) && *msg != '\0') {
            buf[n++] = (uint8_t)*msg++;
        }
    }
    buf[n++] = 0;
    (void)tfd_send(s, buf, n);
    g_tfd_stats.errors++;
}

/* netascii 编码：LF -> CRLF，CR -> CR NUL（跨块用 pend_*）。 */
static int tfd_encode_next(tfd_slot_t *s, uint8_t *out, uint16_t max)
{
    uint16_t n = 0;

    while (n < max) {
        uint8_t c;

        if (s->pend_valid != 0u) {
            out[n++] = s->pend_byte;
            s->pend_valid = 0u;
            continue;
        }
        if (s->in_pos >= s->in_len) {
            int got;

            if (s->in_eof != 0u || g_tfd_read == NULL) {
                s->in_eof = 1u;
                break;
            }
            got = g_tfd_read(s->h, s->read_off, s->inbuf,
                             (uint16_t)(ARKTCP_CFG_TFTPD_BLKSIZE > 0xFFFFu
                                            ? 0xFFFFu
                                            : ARKTCP_CFG_TFTPD_BLKSIZE));
            if (got < 0) {
                return -1;
            }
            if (got == 0) {
                s->in_eof = 1u;
                break;
            }
            if ((uint32_t)got > ARKTCP_CFG_TFTPD_BLKSIZE) {
                got = (int)ARKTCP_CFG_TFTPD_BLKSIZE;
            }
            s->read_off += (uint32_t)got;
            s->in_len = (uint16_t)got;
            s->in_pos = 0u;
            continue;
        }
        c = s->inbuf[s->in_pos++];
        if (c == '\n') {
            out[n++] = '\r';
            if (n < max) {
                out[n++] = '\n';
            } else {
                s->pend_byte = '\n';
                s->pend_valid = 1u;
            }
        } else if (c == '\r') {
            out[n++] = '\r';
            if (n < max) {
                out[n++] = 0u;
            } else {
                s->pend_byte = 0u;
                s->pend_valid = 1u;
            }
        } else {
            out[n++] = c;
        }
    }
    return (int)n;
}

/* netascii 解码（原地）：CRLF -> LF，CR NUL -> CR。 */
static uint16_t tfd_decode_netascii(tfd_slot_t *s, uint8_t *buf, uint16_t len)
{
    uint16_t i;
    uint16_t w = 0;

    for (i = 0; i < len; i++) {
        uint8_t c = buf[i];

        if (s->rx_pend_cr != 0u) {
            s->rx_pend_cr = 0u;
            if (c == '\n') {
                buf[w++] = '\n';
                continue;
            }
            buf[w++] = '\r';
            if (c == 0u) {
                continue;
            }
        }
        if (c == '\r') {
            s->rx_pend_cr = 1u;
        } else {
            buf[w++] = c;
        }
    }
    return w;
}

/* 组装并发送下一个 DATA 块。返回 1 表示已发送，0 表示已到文件尾（发空块后
 * 由 ACK 收尾），<0 表示读失败。 */
static int tfd_send_next(tfd_slot_t *s)
{
    int n;
    uint16_t off;

    s->block = (uint16_t)(s->block + 1u);
    tfd_wb16(&s->txbuf[0], TFD_OP_DATA);
    tfd_wb16(&s->txbuf[2], s->block);
    if (s->netascii != 0u) {
        n = tfd_encode_next(s, &s->txbuf[4], s->blksize);
    } else if (g_tfd_read != NULL) {
        n = g_tfd_read(s->h, s->read_off, &s->txbuf[4], s->blksize);
    } else {
        n = 0;
    }
    if (n < 0) {
        return -1;
    }
    if ((uint32_t)n > s->blksize) {
        n = (int)s->blksize;
    }
    off = (uint16_t)(4u + (uint16_t)n);
    s->last_len = (uint16_t)n;
    if (s->netascii == 0u) {
        s->read_off += (uint32_t)n;
    }
    s->next_tx_ms = arktcp_port_now_ms() +
                    (uint32_t)(s->timeout_ms != 0u ? s->timeout_ms
                                                   : ARKTCP_CFG_TFTPD_TIMEOUT_MS);
    s->retries = 0;
    s->tx_started = 1u;
    (void)tfd_send(s, s->txbuf, off);
    return 1;
}

/* 收到 ACK：确认后取下一块；到文件尾则结束会话。 */
static void tfd_handle_ack(tfd_slot_t *s, uint16_t block)
{
    if (s->state != TFD_ST_TX) {
        return;
    }
    if (s->tx_started == 0u) {
        /* 仅发出 OACK：客户端 ACK 0 表示开始接收 DATA1 */
        if (block == 0u && tfd_send_next(s) < 0) {
            tfd_send_error(s, TFD_ERR_DISK, "read failed");
            tfd_slot_close(s, -1);
        }
        return;
    }
    if (block != s->block) {
        return;   /* 重复/越界 ACK 忽略 */
    }
    g_tfd_stats.blocks++;
    s->total += s->last_len;
    if (s->last_len < s->blksize) {
        g_tfd_stats.bytes += s->total;
        tfd_slot_close(s, 0);
        return;
    }
    if (tfd_send_next(s) < 0) {
        tfd_send_error(s, TFD_ERR_DISK, "read failed");
        tfd_slot_close(s, -1);
    }
}

/* 收到 DATA：按序落盘并回 ACK，重复块重发 ACK。 */
static void tfd_handle_data(tfd_slot_t *s, uint16_t block, uint16_t dlen)
{
    uint16_t w = dlen;

    if (s->state != TFD_ST_RX) {
        return;
    }
    if (block == (uint16_t)(s->block)) {
        /* 重复块：ACK 丢了，重发上一块的 ACK */
        uint8_t ack[4];
        tfd_wb16(ack, TFD_OP_ACK);
        tfd_wb16(&ack[2], s->block);
        (void)tfd_send(s, ack, 4);
        return;
    }
    if (block != (uint16_t)(s->block + 1u)) {
        return;   /* 乱序：丢弃 */
    }
    if (s->netascii != 0u) {
        w = tfd_decode_netascii(s, &s->rxbuf[4], dlen);
    }
    if (w > 0u && g_tfd_write != NULL) {
        if (g_tfd_write(s->h, s->total, &s->rxbuf[4], w) < 0) {
            tfd_send_error(s, TFD_ERR_DISK, "write failed");
            tfd_slot_close(s, -1);
            return;
        }
    }
    s->total += w;
    s->block = block;
    g_tfd_stats.blocks++;
    {
        uint8_t ack[4];
        tfd_wb16(ack, TFD_OP_ACK);
        tfd_wb16(&ack[2], block);
        s->next_tx_ms = arktcp_port_now_ms() +
                        (uint32_t)(s->timeout_ms != 0u
                                       ? s->timeout_ms
                                       : ARKTCP_CFG_TFTPD_TIMEOUT_MS);
        s->retries = 0;
        (void)tfd_send(s, ack, 4);
    }
    if (dlen < s->blksize) {
        g_tfd_stats.bytes += s->total;
        tfd_slot_close(s, 0);
    }
}

static void tfd_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                     const arktcp_ip4_addr_t *addr, uint16_t port)
{
    tfd_slot_t *s = (tfd_slot_t *)arg;
    uint16_t n;
    uint16_t opcode;

    (void)pcb;
    if (s == NULL || s->used == 0u) {
        arktcp_pbuf_free(p);
        return;
    }
    if (addr == NULL || addr->addr != s->peer.addr || port != s->peer_port) {
        /* 未知传输 ID：回 ERROR 5 后丢弃 */
        arktcp_pbuf_free(p);
        return;
    }
    n = arktcp_pbuf_totlen(p);
    if (n < 4u) {
        arktcp_pbuf_free(p);
        return;
    }
    if (n > (uint16_t)sizeof(s->rxbuf)) {
        n = (uint16_t)sizeof(s->rxbuf);
    }
    n = arktcp_pbuf_copy_partial(p, s->rxbuf, n, 0);
    arktcp_pbuf_free(p);
    opcode = tfd_rb16(s->rxbuf);
    if (opcode == TFD_OP_DATA) {
        tfd_handle_data(s, tfd_rb16(&s->rxbuf[2]), (uint16_t)(n - 4u));
    } else if (opcode == TFD_OP_ACK && n >= 4u) {
        tfd_handle_ack(s, tfd_rb16(&s->rxbuf[2]));
    } else if (opcode == TFD_OP_ERROR) {
        tfd_slot_close(s, -1);
    }
    /* OACK 只在客户端侧出现，服务端忽略 */
}

/* 在 69 端口收到 RRQ/WRQ：解析文件名/模式/选项，建会话。 */
static void tfd_listen_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                            const arktcp_ip4_addr_t *addr, uint16_t port)
{
    uint8_t buf[ARKTCP_TFTPD_NAME_MAX + 96u];
    char name[ARKTCP_TFTPD_NAME_MAX + 1u];
    uint16_t n;
    uint16_t op;
    uint16_t pos = 0;
    uint16_t k = 0;
    tfd_slot_t *s = NULL;
    void *h = NULL;
    uint32_t size = 0;
    uint16_t blksize = ARKTCP_CFG_TFTPD_BLKSIZE;
    uint16_t timeout_ms = ARKTCP_CFG_TFTPD_TIMEOUT_MS;
    uint32_t tsize = 0;
    uint8_t have_blksize = 0u;
    uint8_t have_timeout = 0u;
    uint8_t have_tsize = 0u;
    uint8_t netascii = 0u;
    int write_mode;
    uint16_t i;

    (void)arg;
    (void)pcb;
    n = arktcp_pbuf_totlen(p);
    if (n > (uint16_t)sizeof(buf)) {
        n = (uint16_t)sizeof(buf);
    }
    n = arktcp_pbuf_copy_partial(p, buf, n, 0);
    arktcp_pbuf_free(p);
    if (n < 4u) {
        return;
    }
    op = tfd_rb16(buf);
    if (op != TFD_OP_RRQ && op != TFD_OP_WRQ) {
        return;
    }
    write_mode = (op == TFD_OP_WRQ);
    g_tfd_stats.requests++;

    /* filename */
    pos = 2u;
    while (pos < n && buf[pos] != 0u && k < ARKTCP_TFTPD_NAME_MAX) {
        name[k++] = (char)buf[pos++];
    }
    name[k] = '\0';
    if (pos < n && buf[pos] == 0u) {
        pos++;
    }
    if (k == 0u) {
        return;
    }
    /* mode */
    k = 0;
    while (pos < n && buf[pos] != 0u && k < 16u) {
        if (buf[pos] == 'i' || buf[pos] == 'I') {
            netascii = 1u;
        }
        k++;
        pos++;
    }
    if (pos < n && buf[pos] == 0u) {
        pos++;
    }
    /* options */
    while (pos + 1u < n) {
        char opt[16];
        char val[16];
        uint16_t oi = 0;
        uint16_t vi = 0;

        while (pos < n && buf[pos] != 0u && oi < (uint16_t)(sizeof(opt) - 1u)) {
            opt[oi++] = (char)buf[pos++];
        }
        opt[oi] = '\0';
        if (pos < n && buf[pos] == 0u) {
            pos++;
        }
        while (pos < n && buf[pos] != 0u && vi < (uint16_t)(sizeof(val) - 1u)) {
            val[vi++] = (char)buf[pos++];
        }
        val[vi] = '\0';
        if (pos < n && buf[pos] == 0u) {
            pos++;
        }
        if (oi == 0u) {
            break;
        }
        if (strcmp(opt, "blksize") == 0) {
            uint32_t v = 0;

            for (i = 0; i < vi; i++) {
                if (val[i] < '0' || val[i] > '9') {
                    break;
                }
                v = v * 10u + (uint32_t)(val[i] - '0');
            }
            if (v >= 8u && v <= ARKTCP_CFG_TFTPD_BLKSIZE) {
                blksize = (uint16_t)v;
                have_blksize = 1u;
            }
        } else if (strcmp(opt, "timeout") == 0) {
            uint32_t v = 0;

            for (i = 0; i < vi; i++) {
                if (val[i] < '0' || val[i] > '9') {
                    break;
                }
                v = v * 10u + (uint32_t)(val[i] - '0');
            }
            if (v >= 1u && v <= 255u) {
                timeout_ms = (uint16_t)(v * 1000u);
                have_timeout = 1u;
            }
        } else if (strcmp(opt, "tsize") == 0) {
            uint32_t v = 0;

            for (i = 0; i < vi; i++) {
                if (val[i] < '0' || val[i] > '9') {
                    break;
                }
                v = v * 10u + (uint32_t)(val[i] - '0');
            }
            tsize = v;
            have_tsize = 1u;
        }
    }

    /* 找空闲槽位 */
    for (i = 0; i < (uint16_t)ARKTCP_CFG_TFTPD_MAX; i++) {
        if (g_tfd[i].used == 0u) {
            s = &g_tfd[i];
            break;
        }
    }
    if (s == NULL) {
        return;   /* 槽位耗尽：静默丢弃，客户端会重试 */
    }
    if (g_tfd_open != NULL) {
        int rc = g_tfd_open(name, write_mode, addr, &h, &size);
        if (rc != 0) {
            /* 借用一个临时 PCB 回 ERROR */
            arktcp_udp_pcb_t *tmp = arktcp_udp_new();
            arktcp_ip4_addr_t any;

            memset(&any, 0, sizeof(any));
            if (tmp != NULL && arktcp_udp_bind(tmp, &any, 0) == ARKTCP_ERR_OK &&
                arktcp_udp_connect(tmp, addr, port) == ARKTCP_ERR_OK) {
                uint8_t e[4u + 20u];
                const char *m = rc == -1 ? "file not found" : "access violation";
                uint8_t ml = (uint8_t)(rc == -1 ? 14 : 16);
                tfd_wb16(e, TFD_OP_ERROR);
                e[2] = 0;
                e[3] = (uint8_t)(rc == -1 ? TFD_ERR_NOTFOUND : TFD_ERR_ACCESS);
                memcpy(&e[4], m, ml);
                e[4 + ml] = 0;
                (void)arktcp_udp_send(tmp, e, (uint16_t)(5u + ml));
            }
            if (tmp != NULL) {
                arktcp_udp_remove(tmp);
            }
            g_tfd_stats.errors++;
            return;
        }
    }

    memset(s, 0, sizeof(*s));
    s->pcb = arktcp_udp_new();
    if (s->pcb == NULL) {
        if (g_tfd_close != NULL && h != NULL) {
            g_tfd_close(h, -1, 0);
        }
        return;
    }
    {
        arktcp_ip4_addr_t any;

        memset(&any, 0, sizeof(any));
        if (arktcp_udp_bind(s->pcb, &any, 0) != ARKTCP_ERR_OK ||
            arktcp_udp_connect(s->pcb, addr, port) != ARKTCP_ERR_OK) {
            arktcp_udp_remove(s->pcb);
            s->pcb = NULL;
            if (g_tfd_close != NULL && h != NULL) {
                g_tfd_close(h, -1, 0);
            }
            return;
        }
    }
    s->used = 1u;
    s->h = h;
    s->peer = *addr;
    s->peer_port = port;
    s->blksize = blksize;
    s->netascii = netascii;
    s->timeout_ms = timeout_ms;
    s->total = 0;
    s->block = 0;
    arktcp_udp_recv(s->pcb, tfd_recv, s);

    if (have_blksize != 0u || have_timeout != 0u || have_tsize != 0u) {
        /* OACK：回显协商后的值 */
        uint8_t o[64];
        uint16_t w = 0;
        char tmp[12];
        uint8_t tl = 0;

        memset(tmp, 0, sizeof(tmp));
        tfd_wb16(o, TFD_OP_OACK);
        w = 2;
        if (have_blksize != 0u) {
            memcpy(&o[w], "blksize", 8);
            w = (uint16_t)(w + 8u);
            tl = 0;
            {
                uint16_t v = blksize;
                char r[6];
                uint8_t ri = 0;
                do {
                    r[ri++] = (char)('0' + (v % 10u));
                    v = (uint16_t)(v / 10u);
                } while (v != 0u && ri < 5u);
                while (ri > 0u) {
                    tmp[tl++] = r[--ri];
                }
            }
            memcpy(&o[w], tmp, tl);
            w = (uint16_t)(w + tl);
            o[w++] = 0;
        }
        if (have_timeout != 0u) {
            uint16_t secs = (uint16_t)(timeout_ms / 1000u);
            memcpy(&o[w], "timeout", 7);
            w = (uint16_t)(w + 7u);
            tl = 0;
            tmp[tl++] = (char)('0' + (secs / 100u) % 10u);
            tmp[tl++] = (char)('0' + (secs / 10u) % 10u);
            tmp[tl++] = (char)('0' + secs % 10u);
            memcpy(&o[w], tmp, tl);
            w = (uint16_t)(w + tl);
            o[w++] = 0;
        }
        if (have_tsize != 0u) {
            uint32_t v = write_mode ? tsize : size;
            char r[12];
            uint8_t ri = 0;

            memcpy(&o[w], "tsize", 5);
            w = (uint16_t)(w + 5u);
            do {
                r[ri++] = (char)('0' + (v % 10u));
                v /= 10u;
            } while (v != 0u && ri < 11u);
            while (ri > 0u) {
                o[w++] = (uint8_t)r[--ri];
            }
            o[w++] = 0;
        }
        s->state = write_mode ? TFD_ST_RX : TFD_ST_TX;
        s->next_tx_ms = arktcp_port_now_ms() + (uint32_t)s->timeout_ms;
        (void)tfd_send(s, o, w);
        return;
    }

    if (write_mode) {
        uint8_t ack[4];
        tfd_wb16(ack, TFD_OP_ACK);
        tfd_wb16(&ack[2], 0);
        s->state = TFD_ST_RX;
        (void)tfd_send(s, ack, 4);
    } else {
        s->state = TFD_ST_TX;
        if (tfd_send_next(s) < 0) {
            tfd_send_error(s, TFD_ERR_DISK, "read failed");
            tfd_slot_close(s, -1);
        }
    }
}

void arktcp_tftpd_set_handlers(arktcp_tftpd_open_cb_t on_open,
                               arktcp_tftpd_read_cb_t on_read,
                               arktcp_tftpd_write_cb_t on_write,
                               arktcp_tftpd_close_cb_t on_close)
{
    g_tfd_open = on_open;
    g_tfd_read = on_read;
    g_tfd_write = on_write;
    g_tfd_close = on_close;
}

arktcp_err_t arktcp_tftpd_init(void)
{
    memset(g_tfd, 0, sizeof(g_tfd));
    memset(&g_tfd_stats, 0, sizeof(g_tfd_stats));
    g_tfd_listen = NULL;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_tftpd_start(uint16_t port)
{
    arktcp_ip4_addr_t any;

    if (g_tfd_listen != NULL) {
        return ARKTCP_ERR_OK;
    }
    if (port == 0u) {
        port = (uint16_t)ARKTCP_TFTPD_PORT;
    }
    memset(&any, 0, sizeof(any));
    g_tfd_listen = arktcp_udp_new();
    if (g_tfd_listen == NULL) {
        return ARKTCP_ERR_MEM;
    }
    if (arktcp_udp_bind(g_tfd_listen, &any, port) != ARKTCP_ERR_OK) {
        arktcp_udp_remove(g_tfd_listen);
        g_tfd_listen = NULL;
        return ARKTCP_ERR_USE;
    }
    arktcp_udp_recv(g_tfd_listen, tfd_listen_recv, NULL);
    return ARKTCP_ERR_OK;
}

void arktcp_tftpd_stop(void)
{
    uint16_t i;

    if (g_tfd_listen != NULL) {
        arktcp_udp_remove(g_tfd_listen);
        g_tfd_listen = NULL;
    }
    for (i = 0; i < (uint16_t)ARKTCP_CFG_TFTPD_MAX; i++) {
        if (g_tfd[i].used != 0u) {
            arktcp_udp_remove(g_tfd[i].pcb);
            g_tfd[i].pcb = NULL;
            if (g_tfd_close != NULL && g_tfd[i].h != NULL) {
                g_tfd_close(g_tfd[i].h, -1, g_tfd[i].total);
            }
            memset(&g_tfd[i], 0, sizeof(g_tfd[i]));
        }
    }
}

int arktcp_tftpd_running(void)
{
    return g_tfd_listen != NULL ? 1 : 0;
}

void arktcp_tftpd_tmr(uint32_t now_ms)
{
    uint16_t i;

    for (i = 0; i < (uint16_t)ARKTCP_CFG_TFTPD_MAX; i++) {
        tfd_slot_t *s = &g_tfd[i];

        if (s->used == 0u) {
            continue;
        }
        if ((int32_t)(now_ms - s->next_tx_ms) < 0) {
            continue;
        }
        if (s->retries >= (uint8_t)ARKTCP_CFG_TFTPD_RETRY) {
            if (s->state == TFD_ST_RX) {
                tfd_send_error(s, TFD_ERR_ILLEGAL, "timeout");
            }
            tfd_slot_close(s, -1);
            continue;
        }
        s->retries++;
        g_tfd_stats.retrans++;
        s->next_tx_ms = now_ms + (uint32_t)s->timeout_ms;
        if (s->state == TFD_ST_TX) {
            (void)tfd_send(s, s->txbuf, (uint16_t)(4u + s->last_len));
        } else {
            uint8_t ack[4];
            tfd_wb16(ack, TFD_OP_ACK);
            tfd_wb16(&ack[2], s->block);
            (void)tfd_send(s, ack, 4);
        }
    }
}

void arktcp_tftpd_stats(arktcp_tftpd_stats_t *out)
{
    if (out != NULL) {
        *out = g_tfd_stats;
    }
}

void arktcp_tftpd_reset_stats(void)
{
    memset(&g_tfd_stats, 0, sizeof(g_tfd_stats));
}

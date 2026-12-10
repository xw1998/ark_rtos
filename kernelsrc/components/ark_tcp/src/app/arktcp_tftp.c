/**
* @file arktcp_tftp.c
* @brief TFTP 客户端实现（RFC 1350 + 2347/2348/2349 选项协商）。
*
* 状态机：
*   GET: RRQ -> (OACK -> ACK0) -> DATA(1..N) -> ACK(N) … -> 末块 ACK -> 完成
*   PUT: WRQ -> (OACK/ACK0) -> DATA(1..N) <- ACK(N) … -> 末块 ACK -> 完成
*
* 说明：
*   - 上传时最后发送的块内容保存在槽位里，超时可直接重发，无需重新取数；
*   - 下载时对重复块（我方 ACK 丢失）只重发 ACK，不重复交付；
*   - 所有缓冲来自 pbuf 池 + 静态槽位，不使用堆。
*/
#include "arktcp_priv.h"
#include "arktcp_tftp.h"
#include "arktcp_udp.h"

#include <string.h>

#define TFTP_OP_RRQ   1u
#define TFTP_OP_WRQ   2u
#define TFTP_OP_DATA  3u
#define TFTP_OP_ACK   4u
#define TFTP_OP_ERROR 5u
#define TFTP_OP_OACK  6u

#define TFTP_STATE_RRQ   1u   /* 已发 RRQ，等待 OACK / DATA1 */
#define TFTP_STATE_GDATA 2u   /* 已对齐块号，等待 DATA */
#define TFTP_STATE_WRQ   3u   /* 已发 WRQ，等待 OACK / ACK0 */
#define TFTP_STATE_ACK   4u   /* 已发 DATA，等待 ACK */

typedef struct {
    uint8_t used;
    uint8_t state;
    uint8_t retries;
    uint16_t block;         /* 期望/已发的块号 */
    uint16_t blksize;       /* 协商后的块大小 */
    uint16_t last_len;      /* 最近一次发送/接收的载荷长度 */
    uint32_t next_tx_ms;
    uint32_t total;
    arktcp_ip4_addr_t peer;
    uint16_t peer_port;
    char filename[ARKTCP_TFTP_NAME_MAX];
    arktcp_udp_pcb_t *pcb;
    arktcp_tftp_data_cb_t on_data;
    arktcp_tftp_read_cb_t on_read;
    arktcp_tftp_done_cb_t on_done;
    void *arg;
    uint8_t last_data[ARKTCP_CFG_TFTP_BLKSIZE];
    uint8_t rx_data[ARKTCP_CFG_TFTP_BLKSIZE];
    /* netascii / 选项状态 */
    uint8_t netascii;        /* 1 = netascii 模式 */
    uint8_t rx_pend_cr;      /* 下载：上一块末尾遇到 CR，待下一字节 */
    uint8_t in_eof;          /* 上传：取数回调已返回 0 */
    uint8_t pend_valid;      /* 上传：有跨块的待输出字节 */
    uint8_t pend_byte;
    uint8_t inbuf[ARKTCP_CFG_TFTP_BLKSIZE];  /* 上传原始输入暂存 */
    uint16_t in_len;
    uint16_t in_pos;
    uint16_t req_blksize;    /* 请求的块大小（0 = 默认） */
    uint16_t req_timeout_s;  /* 请求的 timeout（0 = 默认 2） */
    uint32_t req_tsize;      /* 上传声明 / 下载回填 */
    arktcp_tftp_opts_t *opts;  /* 下载：回填 tsize 用 */
} tftp_slot_t;

static tftp_slot_t g_tftp[ARKTCP_CFG_TFTP_MAX];
static arktcp_tftp_stats_t g_tftp_stats;

static uint16_t tftp_rb16(const uint8_t *b)
{
    return (uint16_t)(((uint16_t)b[0] << 8) | (uint16_t)b[1]);
}

static void tftp_wb16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v >> 8);
    b[1] = (uint8_t)v;
}

static void tftp_release(tftp_slot_t *s)
{
    if (s->pcb != NULL) {
        arktcp_udp_remove(s->pcb);
        s->pcb = NULL;
    }
    s->used = 0;
    s->on_done = NULL;
    s->on_data = NULL;
    s->on_read = NULL;
}

static void tftp_finish(tftp_slot_t *s, arktcp_err_t err)
{
    arktcp_tftp_done_cb_t cb = s->on_done;
    void *arg = s->arg;
    uint32_t total = s->total;

    if (err != ARKTCP_ERR_OK) {
        g_tftp_stats.errors++;
    }
    tftp_release(s);
    if (cb != NULL) {
        cb(err, total, arg);
    }
}

/* 发送 UDP 载荷（内部拷贝到 pbuf，发送后 pbuf 归协议栈管理）。 */
static arktcp_err_t tftp_send(tftp_slot_t *s, const void *data, uint16_t len)
{
    arktcp_pbuf_t *p = arktcp_pbuf_alloc_pool_hdr(28);
    arktcp_err_t err;

    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    if (len > p->size) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_MEM;
    }
    if (len > 0u) {
        memcpy(p->payload, data, len);
        p->len = len;
        p->tot_len = len;
    } else {
        p->len = 0;
        p->tot_len = 0;
    }
    err = arktcp_udp_sendto(s->pcb, p, &s->peer, s->peer_port);
    if (err == ARKTCP_ERR_OK) {
        s->next_tx_ms = arktcp_port_now_ms() + ARKTCP_CFG_TFTP_TIMEOUT_MS;
    }
    return err;
}

static uint16_t tftp_u16_to_str(uint16_t v, char *out)
{
    char tmp[6];
    uint16_t i = 0;
    uint16_t n = 0;

    do {
        tmp[i++] = (char)('0' + (v % 10u));
        v = (uint16_t)(v / 10u);
    } while (v > 0u && i < sizeof(tmp));
    while (i > 0u) {
        out[n++] = tmp[--i];
    }
    out[n] = '\0';
    return n;
}

/* 组装并发送请求（RRQ/WRQ），带 blksize 与 timeout 选项。 */
static arktcp_err_t tftp_send_request(tftp_slot_t *s, uint8_t op)
{
    char buf[ARKTCP_TFTP_NAME_MAX + 40u];
    uint16_t pos;
    uint16_t nlen = (uint16_t)strlen(s->filename);
    uint16_t n;
    arktcp_err_t err;

    if (nlen == 0u || nlen >= ARKTCP_TFTP_NAME_MAX) {
        return ARKTCP_ERR_VAL;
    }
    memset(buf, 0, sizeof(buf));
    tftp_wb16((uint8_t *)buf, op);
    pos = 2;
    memcpy(&buf[pos], s->filename, nlen);
    pos = (uint16_t)(pos + nlen + 1u);
    {
        const char *mode = s->netascii ? "netascii" : "octet";
        uint16_t mlen = (uint16_t)strlen(mode);
        memcpy(&buf[pos], mode, mlen);
        pos = (uint16_t)(pos + mlen + 1u);
    }
    memcpy(&buf[pos], "blksize", 8u);
    pos = (uint16_t)(pos + 8u);
    {
        uint16_t v = s->req_blksize ? s->req_blksize : ARKTCP_CFG_TFTP_BLKSIZE;
        if (v < 8u) {
            v = 8u;
        }
        if (v > 65464u) {
            v = 65464u;
        }
        s->blksize = v;
        n = tftp_u16_to_str(v, &buf[pos]);
        pos = (uint16_t)(pos + n + 1u);
    }
    memcpy(&buf[pos], "timeout", 8u);
    pos = (uint16_t)(pos + 8u);
    n = tftp_u16_to_str(s->req_timeout_s ? s->req_timeout_s : 2u, &buf[pos]);
    pos = (uint16_t)(pos + n + 1u);
    /* tsize：RRQ 填 0，WRQ 填声明长度 */
    memcpy(&buf[pos], "tsize", 6u);
    pos = (uint16_t)(pos + 6u);
    if (op == TFTP_OP_RRQ) {
        buf[pos++] = '0';
        buf[pos++] = '\0';
    } else {
        char tmp[11];
        uint32_t v = s->req_tsize;
        uint16_t k = 0;
        uint16_t j;
        do {
            tmp[k++] = (char)('0' + (v % 10u));
            v /= 10u;
        } while (v > 0u && k < sizeof(tmp));
        for (j = 0; j < k; j++) {
            buf[pos++] = tmp[k - 1u - j];
        }
        buf[pos++] = '\0';
    }

    s->state = (op == TFTP_OP_RRQ) ? TFTP_STATE_RRQ : TFTP_STATE_WRQ;
    s->block = 0;
    g_tftp_stats.requests++;
    err = tftp_send(s, buf, pos);
    return err;
}

static void tftp_send_ack(tftp_slot_t *s, uint16_t block)
{
    uint8_t buf[4];
    tftp_wb16(buf, TFTP_OP_ACK);
    tftp_wb16(&buf[2], block);
    (void)tftp_send(s, buf, 4u);
}

/* 发送指定块（载荷取自 data，长度 n）。 */
static arktcp_err_t tftp_transmit_block(tftp_slot_t *s, uint16_t block,
                                        const uint8_t *data, uint16_t n)
{
    arktcp_pbuf_t *p = arktcp_pbuf_alloc_pool_hdr(28);
    arktcp_err_t err;

    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    if ((uint16_t)(4u + n) > p->size) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_MEM;
    }
    tftp_wb16(p->payload, TFTP_OP_DATA);
    tftp_wb16(&p->payload[2], block);
    if (n > 0u) {
        memcpy(&p->payload[4], data, n);
    }
    p->len = (uint16_t)(4u + n);
    p->tot_len = p->len;
    err = arktcp_udp_sendto(s->pcb, p, &s->peer, s->peer_port);
    if (err == ARKTCP_ERR_OK) {
        s->next_tx_ms = arktcp_port_now_ms() + ARKTCP_CFG_TFTP_TIMEOUT_MS;
        g_tftp_stats.requests++;
    }
    return err;
}

/*
 * 上传侧 netascii 编码：LF -> CRLF，CR -> CRNUL。
 * 输出写入 out（最多 max 字节），跨块的第二个字节用 pend_* 保存。
 * 返回写入字节数；<0 表示取数回调报错。
 */
static int tftp_encode_next(tftp_slot_t *s, uint8_t *out, uint16_t max)
{
    uint16_t n = 0u;

    while (n < max) {
        uint8_t c;

        if (s->pend_valid) {
            out[n++] = s->pend_byte;
            s->pend_valid = 0u;
            continue;
        }
        if (s->in_pos >= s->in_len) {
            int got;
            if (s->in_eof) {
                break;
            }
            if (s->on_read == NULL) {
                s->in_eof = 1u;
                break;
            }
            got = s->on_read(s->arg, s->inbuf, s->blksize);
            if (got < 0) {
                return -1;
            }
            if (got == 0) {
                s->in_eof = 1u;
                break;
            }
            if ((uint16_t)got > s->blksize) {
                got = (int)s->blksize;
            }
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

/* 读取并发送下一个 DATA 块（块号 +1）。 */
static arktcp_err_t tftp_send_next(tftp_slot_t *s)
{
    int n = 0;

    if (s->netascii) {
        n = tftp_encode_next(s, s->last_data, s->blksize);
        if (n < 0) {
            tftp_finish(s, ARKTCP_ERR_ABRT);
            return ARKTCP_ERR_ABRT;
        }
    } else if (s->on_read != NULL) {
        n = s->on_read(s->arg, s->last_data, s->blksize);
        if (n < 0) {
            tftp_finish(s, ARKTCP_ERR_ABRT);
            return ARKTCP_ERR_ABRT;
        }
        if ((uint16_t)n > s->blksize) {
            n = (int)s->blksize;
        }
    }
    s->block++;
    s->last_len = (uint16_t)n;
    s->state = TFTP_STATE_ACK;
    return tftp_transmit_block(s, s->block, s->last_data, s->last_len);
}

static void tftp_parse_oack(tftp_slot_t *s, const uint8_t *b, uint16_t len)
{
    uint16_t pos = 2;

    while (pos < len) {
        const char *key = (const char *)&b[pos];
        uint16_t klen = (uint16_t)strlen(key);
        const char *val;
        uint16_t vlen;
        uint32_t v = 0;
        uint16_t i;

        if (klen == 0u || (uint16_t)(pos + klen + 1u) >= len) {
            break;
        }
        pos = (uint16_t)(pos + klen + 1u);
        val = (const char *)&b[pos];
        vlen = (uint16_t)strlen(val);
        if ((uint16_t)(pos + vlen + 1u) > len) {
            break;
        }
        pos = (uint16_t)(pos + vlen + 1u);
        for (i = 0; i < vlen; i++) {
            if (val[i] < '0' || val[i] > '9') {
                v = 0;
                break;
            }
            v = v * 10u + (uint32_t)(val[i] - '0');
        }
        if (strcmp(key, "blksize") == 0 && v >= 8u) {
            if (v > ARKTCP_CFG_TFTP_BLKSIZE) {
                v = ARKTCP_CFG_TFTP_BLKSIZE;
            }
            s->blksize = (uint16_t)v;
        } else if (strcmp(key, "timeout") == 0) {
            if (v >= 1u && v <= 255u) {
                s->req_timeout_s = (uint16_t)v;
            }
        } else if (strcmp(key, "tsize") == 0) {
            s->req_tsize = v;
            if (s->opts != NULL) {
                s->opts->tsize = v;
            }
        }
    }
}

/*
 * 下载侧 netascii 解码（原地进行，输出不长于输入）：
 * CRLF -> LF，CRNUL -> CR，其它原样；跨块 CR 由 rx_pend_cr 承接。
 */
static uint16_t tftp_decode_netascii(tftp_slot_t *s, uint8_t *buf, uint16_t len)
{
    uint16_t i;
    uint16_t w = 0u;

    for (i = 0u; i < len; i++) {
        uint8_t c = buf[i];

        if (s->rx_pend_cr) {
            s->rx_pend_cr = 0u;
            if (c == '\n') {
                buf[w++] = '\n';
                continue;
            }
            buf[w++] = '\r';
            if (c == 0u) {
                continue;
            }
            /* 非 CRLF/CRNUL：CR 已输出，继续按普通字节处理 c */
        }
        if (c == '\r') {
            s->rx_pend_cr = 1u;
        } else {
            buf[w++] = c;
        }
    }
    return w;
}

static void tftp_handle_data(tftp_slot_t *s, uint16_t block, uint16_t dlen)
{
    uint16_t dlen_raw = dlen;
    uint8_t *rx = s->rx_data;

    if (s->netascii) {
        dlen = tftp_decode_netascii(s, s->rx_data, dlen);
        rx = s->rx_data;
    }
    if (s->state == TFTP_STATE_RRQ) {
        /* 服务器未协商选项、直接发 DATA1 */
        s->state = TFTP_STATE_GDATA;
        s->block = 0;
    }
    if (s->state != TFTP_STATE_GDATA) {
        return;
    }
    if (block == s->block) {
        /* 重复块（我方 ACK 丢失）：重发 ACK，不重复交付 */
        tftp_send_ack(s, block);
        s->retries = 0;
        return;
    }
    if (block != (uint16_t)(s->block + 1u)) {
        return;
    }
    if (s->on_data != NULL) {
        if (s->on_data(s->arg, rx, dlen) < 0) {
            tftp_send_ack(s, block);
            tftp_finish(s, ARKTCP_ERR_ABRT);
            return;
        }
    }
    s->block = block;
    s->total += dlen;
    g_tftp_stats.blocks++;
    s->retries = 0;
    tftp_send_ack(s, block);
    if (dlen_raw < s->blksize) {
        g_tftp_stats.bytes += s->total;
        tftp_finish(s, ARKTCP_ERR_OK);
    }
}

static void tftp_handle_ack(tftp_slot_t *s, uint16_t block)
{
    if (s->state == TFTP_STATE_WRQ) {
        if (block != 0u) {
            return;
        }
        s->retries = 0;
        (void)tftp_send_next(s);
        return;
    }
    if (s->state != TFTP_STATE_ACK) {
        return;
    }
    if (block != s->block) {
        return;
    }
    s->retries = 0;
    s->total += s->last_len;
    g_tftp_stats.blocks++;
    if (s->last_len < s->blksize) {
        g_tftp_stats.bytes += s->total;
        tftp_finish(s, ARKTCP_ERR_OK);
        return;
    }
    (void)tftp_send_next(s);
}

static void tftp_handle_oack(tftp_slot_t *s, const uint8_t *b, uint16_t len)
{
    tftp_parse_oack(s, b, len);
    s->retries = 0;
    if (s->state == TFTP_STATE_RRQ) {
        s->state = TFTP_STATE_GDATA;
        s->block = 0;
        tftp_send_ack(s, 0);
    } else if (s->state == TFTP_STATE_WRQ) {
        (void)tftp_send_next(s);
    }
}

static void tftp_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                      const arktcp_ip4_addr_t *addr, uint16_t port)
{
    tftp_slot_t *s = (tftp_slot_t *)arg;
    uint8_t hdr[4];
    uint8_t obuf[96];
    uint16_t len;
    uint16_t op;
    uint16_t dlen;
    uint16_t olen = 0;

    ARKTCP_UNUSED(pcb);
    if (s == NULL || p == NULL || !s->used) {
        arktcp_pbuf_free(p);
        return;
    }
    len = p->tot_len;
    if (len < 4u || arktcp_pbuf_copy_partial(p, hdr, 4u, 0) != 4u) {
        arktcp_pbuf_free(p);
        return;
    }
    op = tftp_rb16(hdr);
    /* 服务器数据通道来自另一端口：记录为对端 */
    if (op != TFTP_OP_ACK && addr != NULL && port != 0u) {
        s->peer = *addr;
        s->peer_port = port;
    }

    if (op == TFTP_OP_DATA) {
        dlen = (uint16_t)(len - 4u);
        if (dlen > s->blksize || dlen > sizeof(s->rx_data) ||
            arktcp_pbuf_copy_partial(p, s->rx_data, dlen, 4u) != dlen) {
            arktcp_pbuf_free(p);
            g_tftp_stats.errors++;
            tftp_finish(s, ARKTCP_ERR_BUF);
            return;
        }
        arktcp_pbuf_free(p);
        tftp_handle_data(s, tftp_rb16(&hdr[2]), dlen);
        return;
    }
    if (op == TFTP_OP_OACK) {
        olen = len;
        if (olen > sizeof(obuf)) {
            olen = (uint16_t)sizeof(obuf);
        }
        (void)arktcp_pbuf_copy_partial(p, obuf, olen, 0);
    }
    arktcp_pbuf_free(p);

    if (op == TFTP_OP_ERROR) {
        tftp_finish(s, ARKTCP_ERR_ABRT);
    } else if (op == TFTP_OP_ACK) {
        tftp_handle_ack(s, tftp_rb16(&hdr[2]));
    } else if (op == TFTP_OP_OACK) {
        tftp_handle_oack(s, obuf, olen);
    }
}

arktcp_err_t arktcp_tftp_init(void)
{
    memset(g_tftp, 0, sizeof(g_tftp));
    memset(&g_tftp_stats, 0, sizeof(g_tftp_stats));
    return ARKTCP_ERR_OK;
}

void arktcp_tftp_stats(arktcp_tftp_stats_t *out)
{
    if (out != NULL) {
        *out = g_tftp_stats;
    }
}

int arktcp_tftp_busy(void)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_TFTP_MAX; i++) {
        if (g_tftp[i].used) {
            return 1;
        }
    }
    return 0;
}

static tftp_slot_t *tftp_alloc(const arktcp_ip4_addr_t *server, uint16_t port,
                               const char *filename,
                               const arktcp_tftp_opts_t *opts)
{
    uint8_t i;
    tftp_slot_t *s = NULL;

    if (server == NULL || filename == NULL || *filename == '\0') {
        return NULL;
    }
    if (strlen(filename) >= ARKTCP_TFTP_NAME_MAX) {
        return NULL;
    }
    for (i = 0; i < ARKTCP_CFG_TFTP_MAX; i++) {
        if (!g_tftp[i].used) {
            s = &g_tftp[i];
            break;
        }
    }
    if (s == NULL) {
        return NULL;
    }
    memset(s, 0, sizeof(*s));
    s->pcb = arktcp_udp_new();
    if (s->pcb == NULL) {
        return NULL;
    }
    s->used = 1;
    s->peer = *server;
    s->peer_port = (port != 0u) ? port : ARKTCP_TFTP_PORT;
    if (opts != NULL) {
        s->req_blksize = opts->blksize;
        s->req_timeout_s = opts->timeout_s;
        s->req_tsize = opts->tsize;
        s->netascii = opts->netascii ? 1u : 0u;
    }
    s->blksize = s->req_blksize ? s->req_blksize : ARKTCP_CFG_TFTP_BLKSIZE;
    if (s->blksize < 8u) {
        s->blksize = 8u;
    }
    if (s->blksize > ARKTCP_CFG_TFTP_BLKSIZE) {
        s->blksize = ARKTCP_CFG_TFTP_BLKSIZE;
    }
    memcpy(s->filename, filename, strlen(filename) + 1u);
    arktcp_udp_recv(s->pcb, tftp_recv, s);
    return s;
}

arktcp_err_t arktcp_tftp_get_ex(const arktcp_ip4_addr_t *server, uint16_t port,
                                const char *filename,
                                arktcp_tftp_opts_t *opts,
                                arktcp_tftp_data_cb_t on_data,
                                arktcp_tftp_done_cb_t on_done, void *arg)
{
    tftp_slot_t *s = tftp_alloc(server, port, filename, opts);
    arktcp_err_t err;

    if (s == NULL) {
        return ARKTCP_ERR_MEM;
    }
    s->on_data = on_data;
    s->on_done = on_done;
    s->arg = arg;
    s->opts = opts;
    s->retries = 0;
    err = tftp_send_request(s, TFTP_OP_RRQ);
    if (err != ARKTCP_ERR_OK) {
        tftp_release(s);
        return err;
    }
    return ARKTCP_ERR_INPROGRESS;
}

arktcp_err_t arktcp_tftp_get(const arktcp_ip4_addr_t *server, uint16_t port,
                             const char *filename,
                             arktcp_tftp_data_cb_t on_data,
                             arktcp_tftp_done_cb_t on_done, void *arg)
{
    return arktcp_tftp_get_ex(server, port, filename, NULL, on_data,
                              on_done, arg);
}

arktcp_err_t arktcp_tftp_put_ex(const arktcp_ip4_addr_t *server, uint16_t port,
                                const char *filename,
                                const arktcp_tftp_opts_t *opts,
                                arktcp_tftp_read_cb_t on_read,
                                arktcp_tftp_done_cb_t on_done, void *arg)
{
    tftp_slot_t *s = tftp_alloc(server, port, filename, opts);
    arktcp_err_t err;

    if (s == NULL) {
        return ARKTCP_ERR_MEM;
    }
    s->on_read = on_read;
    s->on_done = on_done;
    s->arg = arg;
    s->retries = 0;
    err = tftp_send_request(s, TFTP_OP_WRQ);
    if (err != ARKTCP_ERR_OK) {
        tftp_release(s);
        return err;
    }
    /* 若服务器未回 OACK，DATA1 直接用默认块大小；此处无需额外动作 */
    if (s->state == TFTP_STATE_WRQ && s->req_tsize == 0u) {
        /* 不声明长度：协议仍按块尾短块结束 */
    }
    return ARKTCP_ERR_INPROGRESS;
}

arktcp_err_t arktcp_tftp_put(const arktcp_ip4_addr_t *server, uint16_t port,
                             const char *filename,
                             arktcp_tftp_read_cb_t on_read,
                             arktcp_tftp_done_cb_t on_done, void *arg)
{
    return arktcp_tftp_put_ex(server, port, filename, NULL, on_read,
                              on_done, arg);
}

void arktcp_tftp_abort(void)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_TFTP_MAX; i++) {
        if (g_tftp[i].used) {
            tftp_release(&g_tftp[i]);
        }
    }
}

void arktcp_tftp_tmr(uint32_t now_ms)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_TFTP_MAX; i++) {
        tftp_slot_t *s = &g_tftp[i];
        if (!s->used) {
            continue;
        }
        if ((int32_t)(now_ms - s->next_tx_ms) < 0) {
            continue;
        }
        if (s->retries >= ARKTCP_CFG_TFTP_MAX_RETRY) {
            tftp_finish(s, ARKTCP_ERR_TIMEOUT);
            continue;
        }
        s->retries++;
        g_tftp_stats.retrans++;
        if (s->state == TFTP_STATE_RRQ) {
            (void)tftp_send_request(s, TFTP_OP_RRQ);
        } else if (s->state == TFTP_STATE_WRQ) {
            (void)tftp_send_request(s, TFTP_OP_WRQ);
        } else if (s->state == TFTP_STATE_GDATA) {
            tftp_send_ack(s, s->block);
            s->next_tx_ms = now_ms + ARKTCP_CFG_TFTP_TIMEOUT_MS;
        } else if (s->state == TFTP_STATE_ACK) {
            (void)tftp_transmit_block(s, s->block, s->last_data, s->last_len);
        }
    }
}

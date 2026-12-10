/**
* @file arktcp_syslog.c
* @brief syslog 客户端（RFC 5424/3164 over UDP）与服务端（RFC 5426）实现。
*
* 客户端只做「拼报文 + 排队 + 重传」，不依赖 printf、不分配内存：
*   - 报文格式：`<PRI>1 NILVALUE HOSTNAME APP-NAME PROCID MSGID SD MSG`
*     （PROCID/MSGID/SD 固定 NILVALUE `-`，时间戳默认也是 `-`）；
*   - ABNF 里的 HEADER 字段禁止空格与 '='，写入前统一过滤成 '_'，
*     保证对端解析不会错位；
*   - 重传次数/间隔由 ARKTCP_CFG_SYSLOG_RETRY / _RETRY_MS 控制，
*     UDP 无确认，这里的「重传」只是尽力而为。
*
* 服务端解析同时兼容 RFC 5424 与 RFC 3164（无版本号、`Mmm dd hh:mm:ss`）：
* 版本号位置出现数字即按 5424 解析，否则按 3164 处理。
*/
#include "arktcp_priv.h"
#include "arktcp_syslog.h"
#include "arktcp_udp.h"

#include <string.h>

#define SL_MSG_MAX   ARKTCP_CFG_SYSLOG_MSG_MAX
#define SL_NAME_MAX  ARKTCP_CFG_SYSLOG_NAME_MAX
#define SL_QUEUE     ARKTCP_CFG_SYSLOG_QUEUE
#define SL_RETRY     ARKTCP_CFG_SYSLOG_RETRY
#define SL_RETRY_MS  ARKTCP_CFG_SYSLOG_RETRY_MS

/* 报文上限：包头约 96 字节 + 消息体 */
#define SL_WIRE_MAX  (SL_MSG_MAX + 96u)

typedef struct {
    uint8_t used;
    uint8_t sev;
    uint8_t retries;
    uint16_t len;
    uint32_t next_ms;
    uint8_t buf[SL_MSG_MAX];
} sl_entry_t;

static sl_entry_t g_sl_q[SL_QUEUE];
static arktcp_ip4_addr_t g_sl_server;
static uint16_t g_sl_port = (uint16_t)ARKTCP_SYSLOG_PORT;
static uint8_t g_sl_server_set;
static uint8_t g_sl_facility = (uint8_t)ARKTCP_SYSLOG_USER;
static char g_sl_app[SL_NAME_MAX] = "arktcp";
static char g_sl_host[SL_NAME_MAX] = "arktcp";
static arktcp_udp_pcb_t *g_sl_pcb;
static arktcp_syslog_stats_t g_sl_stats;

/* 服务端状态 */
static arktcp_udp_pcb_t *g_sl_srv_pcb;
static uint16_t g_sl_srv_port;
static arktcp_syslog_rx_cb_t g_sl_srv_cb;
static void *g_sl_srv_arg;
static arktcp_syslog_srv_stats_t g_sl_srv_stats;

/* ---------------------------------------------------------------- */
/* 客户端                                                            */
/* ---------------------------------------------------------------- */

/** HEADER 字段净化：空格/'=' 替换为 '_'，不可见字符替换为 '?'。 */
static void sl_sanitize(char *dst, uint16_t max, const char *src)
{
    uint16_t i = 0;

    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    while (src[i] != '\0' && (uint16_t)(i + 1u) < max) {
        char c = src[i];

        if (c == ' ' || c == '=' || c == '"' || c == ']') {
            c = '_';
        } else if ((uint8_t)c < 0x21u || (uint8_t)c > 0x7Eu) {
            c = '?';
        }
        dst[i] = c;
        i++;
    }
    dst[i] = '\0';
}

static void sl_free_entry(sl_entry_t *e)
{
    e->used = 0;
    e->retries = 0;
    e->len = 0;
}

arktcp_err_t arktcp_syslog_init(void)
{
    uint16_t i;

    for (i = 0; i < (uint16_t)SL_QUEUE; i++) {
        sl_free_entry(&g_sl_q[i]);
    }
    g_sl_server_set = 0;
    g_sl_facility = (uint8_t)ARKTCP_SYSLOG_USER;
    memcpy(g_sl_app, "arktcp", 7);
    memcpy(g_sl_host, "arktcp", 7);
    memset(&g_sl_stats, 0, sizeof(g_sl_stats));
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_syslog_set_server(const arktcp_ip4_addr_t *ip,
                                      uint16_t port)
{
    if (ip == NULL) {
        g_sl_server_set = 0;
        return ARKTCP_ERR_OK;
    }
    g_sl_server = *ip;
    g_sl_port = port != 0u ? port : (uint16_t)ARKTCP_SYSLOG_PORT;
    g_sl_server_set = 1;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_syslog_set_facility(uint8_t facility)
{
    if (facility > (uint8_t)ARKTCP_SYSLOG_LOCAL7) {
        return ARKTCP_ERR_VAL;
    }
    g_sl_facility = facility;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_syslog_set_appname(const char *name)
{
    if (name == NULL) {
        return ARKTCP_ERR_VAL;
    }
    sl_sanitize(g_sl_app, (uint16_t)SL_NAME_MAX, name);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_syslog_set_hostname(const char *name)
{
    if (name == NULL) {
        return ARKTCP_ERR_VAL;
    }
    sl_sanitize(g_sl_host, (uint16_t)SL_NAME_MAX, name);
    return ARKTCP_ERR_OK;
}

/** 追加字符串，返回新的写入位置；空间不足时截断。 */
static uint16_t sl_put(uint8_t *buf, uint16_t off, uint16_t max,
                       const char *s, uint16_t len)
{
    uint16_t i;

    for (i = 0; i < len && off < max; i++) {
        buf[off++] = (uint8_t)s[i];
    }
    return off;
}

/** 拼一条 RFC 5424 报文：<PRI>1 - host app - - - msg */
static uint16_t sl_build(uint8_t sev, const uint8_t *msg, uint16_t len,
                         uint8_t *out, uint16_t max)
{
    uint8_t pri = (uint8_t)((g_sl_facility << 3) | (sev & 0x07u));
    uint16_t off = 0;
    char num[4];

    out[off++] = '<';
    if (pri >= 100u) {
        num[0] = (char)('0' + (pri / 100u));
        num[1] = (char)('0' + ((pri / 10u) % 10u));
        num[2] = (char)('0' + (pri % 10u));
        off = sl_put(out, off, max, num, 3);
    } else if (pri >= 10u) {
        num[0] = (char)('0' + (pri / 10u));
        num[1] = (char)('0' + (pri % 10u));
        off = sl_put(out, off, max, num, 2);
    } else {
        num[0] = (char)('0' + pri);
        off = sl_put(out, off, max, num, 1);
    }
    out[off++] = '>';
    off = sl_put(out, off, max, "1 - ", 4);
    off = sl_put(out, off, max, g_sl_host, (uint16_t)strlen(g_sl_host));
    out[off++] = ' ';
    off = sl_put(out, off, max, g_sl_app, (uint16_t)strlen(g_sl_app));
    off = sl_put(out, off, max, " - - - ", 7);
    off = sl_put(out, off, max, (const char *)msg, len);
    return off;
}

arktcp_err_t arktcp_syslog_send(uint8_t severity, const char *msg)
{
    if (msg == NULL) {
        return ARKTCP_ERR_VAL;
    }
    return arktcp_syslog_send_bin(severity, (const uint8_t *)msg,
                                  (uint16_t)strlen(msg));
}

arktcp_err_t arktcp_syslog_send_bin(uint8_t severity, const uint8_t *data,
                                    uint16_t len)
{
    uint16_t i;

    if (severity > (uint8_t)ARKTCP_SYSLOG_DEBUG) {
        return ARKTCP_ERR_VAL;
    }
    if (data == NULL && len > 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (!g_sl_server_set) {
        g_sl_stats.errors++;
        return ARKTCP_ERR_VAL;
    }
    if (len > (uint16_t)SL_MSG_MAX) {
        len = (uint16_t)SL_MSG_MAX;          /* 截断而不是丢弃 */
    }
    for (i = 0; i < (uint16_t)SL_QUEUE; i++) {
        if (g_sl_q[i].used == 0u) {
            break;
        }
    }
    if (i == (uint16_t)SL_QUEUE) {
        g_sl_stats.dropped++;
        return ARKTCP_ERR_MEM;
    }
    g_sl_q[i].used = 1;
    g_sl_q[i].sev = severity;
    g_sl_q[i].retries = 0;
    g_sl_q[i].len = len;
    g_sl_q[i].next_ms = arktcp_port_now_ms();
    if (len > 0u) {
        memcpy(g_sl_q[i].buf, data, len);
    }
    g_sl_stats.queued++;
    return ARKTCP_ERR_OK;
}

void arktcp_syslog_stats(arktcp_syslog_stats_t *out)
{
    if (out != NULL) {
        *out = g_sl_stats;
    }
}

void arktcp_syslog_reset_stats(void)
{
    memset(&g_sl_stats, 0, sizeof(g_sl_stats));
}

/** 真正把一条报文丢给 UDP；返回 OK 表示已交给 IP 层。 */
static arktcp_err_t sl_tx(const sl_entry_t *e)
{
    uint8_t wire[SL_WIRE_MAX];
    uint16_t len;

    if (g_sl_pcb == NULL) {
        g_sl_pcb = arktcp_udp_new();
        if (g_sl_pcb == NULL) {
            return ARKTCP_ERR_MEM;
        }
    }
    arktcp_pbuf_t *p;

    len = sl_build(e->sev, e->buf, e->len, wire, (uint16_t)sizeof(wire));
    p = arktcp_pbuf_alloc_ram(len);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    memcpy(p->payload, wire, len);
    return arktcp_udp_sendto(g_sl_pcb, p, &g_sl_server, g_sl_port);
}

void arktcp_syslog_tmr(void)
{
    uint32_t now = arktcp_port_now_ms();
    uint16_t i;

    for (i = 0; i < (uint16_t)SL_QUEUE; i++) {
        sl_entry_t *e = &g_sl_q[i];

        if (e->used == 0u) {
            continue;
        }
        if ((int32_t)(now - e->next_ms) < 0) {
            continue;                        /* 未到重传时刻 */
        }
        if (sl_tx(e) == ARKTCP_ERR_OK) {
            g_sl_stats.sent++;
            sl_free_entry(e);
            continue;
        }
        e->retries++;
        g_sl_stats.retries++;
        if (e->retries >= (uint8_t)SL_RETRY) {
            g_sl_stats.errors++;
            sl_free_entry(e);
        } else {
            e->next_ms = now + (uint32_t)SL_RETRY_MS;
        }
    }
}

/* ---------------------------------------------------------------- */
/* 服务端                                                            */
/* ---------------------------------------------------------------- */

#define SL_SRV_BUF ARKTCP_CFG_SYSLOG_SRV_BUF

/** 解析 PRI，返回 '>' 之后的位置；非法返回 0。 */
static uint16_t sl_parse_pri(const char *s, uint16_t len, uint8_t *pri)
{
    uint16_t i = 1;
    uint16_t v = 0;
    uint8_t digits = 0;

    if (len < 3u || s[0] != '<') {
        return 0;
    }
    while (i < len && s[i] >= '0' && s[i] <= '9') {
        v = (uint16_t)(v * 10u + (uint16_t)(s[i] - '0'));
        if (v > 191u) {
            return 0;
        }
        digits++;
        i++;
    }
    if (digits == 0u || i >= len || s[i] != '>') {
        return 0;
    }
    *pri = (uint8_t)v;
    return (uint16_t)(i + 1u);
}

/** 取下一个以空格分隔的字段：返回字段起点，*next 指向字段之后。 */
static const char *sl_field(const char *s, uint16_t len, uint16_t *pos,
                            uint16_t *flen)
{
    uint16_t start = *pos;

    while (start < len && s[start] == ' ') {
        start++;
    }
    if (start >= len) {
        *pos = start;
        *flen = 0;
        return NULL;
    }
    *flen = 0;
    while ((uint16_t)(start + *flen) < len && s[start + *flen] != ' ') {
        (*flen)++;
    }
    *pos = (uint16_t)(start + *flen);
    return &s[start];
}

static void sl_srv_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                        const arktcp_ip4_addr_t *addr, uint16_t port)
{
    char buf[SL_SRV_BUF + 1u];
    uint16_t n;
    uint16_t pos = 0;
    uint16_t flen = 0;
    uint8_t pri = 0;
    const char *f;
    arktcp_syslog_msg_t m;

    (void)arg;
    (void)pcb;
    g_sl_srv_stats.rx++;
    n = arktcp_pbuf_totlen(p);
    if (n > (uint16_t)SL_SRV_BUF) {
        n = (uint16_t)SL_SRV_BUF;
    }
    n = arktcp_pbuf_copy_partial(p, buf, n, 0);
    arktcp_pbuf_free(p);
    buf[n] = '\0';

    pos = sl_parse_pri(buf, n, &pri);
    if (pos == 0u) {
        g_sl_srv_stats.malformed++;
        return;
    }
    memset(&m, 0, sizeof(m));
    m.pri = pri;
    m.facility = (uint8_t)(pri >> 3);
    m.severity = (uint8_t)(pri & 0x07u);
    if (addr != NULL) {
        m.src = *addr;
    }
    m.src_port = port;

    /* 5424: 版本号是纯数字且紧跟空格 */
    if (pos < n && buf[pos] >= '0' && buf[pos] <= '9') {
        f = sl_field(buf, n, &pos, &flen);
        m.version = "1";
        f = sl_field(buf, n, &pos, &flen);
        m.timestamp = f;                       /* NILVALUE 为 "-" */
        f = sl_field(buf, n, &pos, &flen);
        m.hostname = f;
        f = sl_field(buf, n, &pos, &flen);
        m.appname = f;
        f = sl_field(buf, n, &pos, &flen);
        m.procid = f;
        f = sl_field(buf, n, &pos, &flen);
        m.msgid = f;
        /* STRUCTURED-DATA：只有 NILVALUE 形式可直接定位消息 */
        f = sl_field(buf, n, &pos, &flen);
        if (f != NULL && flen == 1u && f[0] == '-') {
            while (pos < n && buf[pos] == ' ') {
                pos++;
            }
            m.msg = pos < n ? &buf[pos] : NULL;
        } else {
            m.msg = NULL;
        }
    } else {
        /* RFC 3164: "Mmm dd hh:mm:ss host tag: msg" */
        f = sl_field(buf, n, &pos, &flen);
        m.timestamp = f;
        f = sl_field(buf, n, &pos, &flen);
        f = sl_field(buf, n, &pos, &flen);
        f = sl_field(buf, n, &pos, &flen);
        m.hostname = f;
        while (pos < n && buf[pos] == ' ') {
            pos++;
        }
        m.msg = pos < n ? &buf[pos] : NULL;
    }
    g_sl_srv_stats.parsed++;
    if (g_sl_srv_cb != NULL) {
        g_sl_srv_cb(&m, g_sl_srv_arg);
    }
}

void arktcp_syslog_srv_set_handler(arktcp_syslog_rx_cb_t cb, void *arg)
{
    g_sl_srv_cb = cb;
    g_sl_srv_arg = arg;
}

arktcp_err_t arktcp_syslog_srv_start(uint16_t port)
{
    arktcp_ip4_addr_t any;

    if (g_sl_srv_pcb != NULL) {
        return ARKTCP_ERR_OK;
    }
    if (port == 0u) {
        port = (uint16_t)ARKTCP_SYSLOG_PORT;
    }
    memset(&any, 0, sizeof(any));
    g_sl_srv_pcb = arktcp_udp_new();
    if (g_sl_srv_pcb == NULL) {
        return ARKTCP_ERR_MEM;
    }
    if (arktcp_udp_bind(g_sl_srv_pcb, &any, port) != ARKTCP_ERR_OK) {
        arktcp_udp_remove(g_sl_srv_pcb);
        g_sl_srv_pcb = NULL;
        return ARKTCP_ERR_USE;
    }
    arktcp_udp_recv(g_sl_srv_pcb, sl_srv_recv, NULL);
    g_sl_srv_port = port;
    return ARKTCP_ERR_OK;
}

void arktcp_syslog_srv_stop(void)
{
    if (g_sl_srv_pcb != NULL) {
        arktcp_udp_remove(g_sl_srv_pcb);
        g_sl_srv_pcb = NULL;
    }
    g_sl_srv_port = 0;
}

int arktcp_syslog_srv_running(void)
{
    return g_sl_srv_pcb != NULL ? 1 : 0;
}

void arktcp_syslog_srv_stats(arktcp_syslog_srv_stats_t *out)
{
    if (out != NULL) {
        *out = g_sl_srv_stats;
    }
}

void arktcp_syslog_srv_reset_stats(void)
{
    memset(&g_sl_srv_stats, 0, sizeof(g_sl_srv_stats));
}

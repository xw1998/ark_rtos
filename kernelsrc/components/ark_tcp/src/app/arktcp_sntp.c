/**
* @file arktcp_sntp.c
* @brief SNTP 客户端实现（RFC 4330，IPv4 单播）。
*
* 时间换算全部走整数：
*   - NTP 秒字段 32 位、小数部分 32 位（2^-32 秒）；
*   - 小数部分转毫秒用 f / 4294967（2^32/1000 取整），误差 < 1ms；
*   - 偏移计算只用两个服务器时间戳（T2 接收、T3 发送）与本地往返时延，
*     避免把本地时钟表示成 NTP 格式（本地时钟可能尚未校准）。
*/
#include "arktcp_priv.h"
#include "arktcp_sntp.h"
#include "arktcp_udp.h"

#include <string.h>

#define SNTP_PKT_LEN 48u
/* 2^32 / 1000 = 4294967.296 */
#define SNTP_FRAC_PER_MS 4294967u

typedef struct {
    uint8_t used;
    uint8_t retries;
    uint32_t next_tx_ms;
    uint32_t t1_ms;              /* 本次请求发出时的本地毫秒 */
    uint8_t tx_ts[8];            /* 本次请求的 transmit 时间戳（应答须回填） */
    arktcp_ip4_addr_t server;
    arktcp_udp_pcb_t *pcb;
    arktcp_sntp_cb_t cb;
    void *arg;
} sntp_req_t;

static sntp_req_t g_sntp[ARKTCP_CFG_SNTP_MAX_REQ];
static arktcp_ip4_addr_t g_sntp_server;
static uint8_t g_sntp_server_set;
static arktcp_sntp_stats_t g_sntp_stats;
static char g_sntp_kod[4];
static uint8_t g_sntp_kod_valid;

/* 基准：本地 local_ms 时刻的 NTP 时间为 (ntp_sec, ntp_ms) */
static uint8_t g_sntp_valid;
static uint32_t g_sntp_ntp_sec;
static uint32_t g_sntp_ntp_ms;
static uint32_t g_sntp_local_ms;

static uint32_t sntp_rb32(const uint8_t *b)
{
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static void sntp_wb32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
}

static void sntp_release(sntp_req_t *q)
{
    if (q->pcb != NULL) {
        arktcp_udp_remove(q->pcb);
        q->pcb = NULL;
    }
    q->used = 0;
    q->cb = NULL;
    q->arg = NULL;
}

static void sntp_fail(sntp_req_t *q, arktcp_err_t err)
{
    arktcp_sntp_cb_t cb = q->cb;
    void *arg = q->arg;

    sntp_release(q);
    if (cb != NULL) {
        cb(err, NULL, arg);
    }
}

arktcp_err_t arktcp_sntp_init(void)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_SNTP_MAX_REQ; i++) {
        g_sntp[i].used = 0;
        g_sntp[i].pcb = NULL;
    }
    memset(&g_sntp_server, 0, sizeof(g_sntp_server));
    g_sntp_server_set = 0;
    g_sntp_valid = 0;
    memset(&g_sntp_stats, 0, sizeof(g_sntp_stats));
    memset(g_sntp_kod, 0, sizeof(g_sntp_kod));
    g_sntp_kod_valid = 0;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_sntp_set_server(const arktcp_ip4_addr_t *ip)
{
    if (ip == NULL) {
        return ARKTCP_ERR_VAL;
    }
    g_sntp_server = *ip;
    g_sntp_server_set = 1;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_sntp_get_server(arktcp_ip4_addr_t *ip)
{
    if (ip == NULL) {
        return ARKTCP_ERR_VAL;
    }
    *ip = g_sntp_server;
    return g_sntp_server_set ? ARKTCP_ERR_OK : ARKTCP_ERR_VAL;
}

void arktcp_sntp_stats(arktcp_sntp_stats_t *out)
{
    if (out != NULL) {
        *out = g_sntp_stats;
    }
}

arktcp_err_t arktcp_sntp_last_kod(char code[4])
{
    if (code == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (!g_sntp_kod_valid) {
        return ARKTCP_ERR_NOTFOUND;
    }
    memcpy(code, g_sntp_kod, 4u);
    return ARKTCP_ERR_OK;
}

int arktcp_sntp_valid(void)
{
    return g_sntp_valid ? 1 : 0;
}

static void sntp_send(sntp_req_t *q, uint32_t now_ms)
{
    uint8_t pkt[SNTP_PKT_LEN];
    uint32_t frac;

    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x1Bu;        /* LI=0, VN=3, Mode=3 (client) */
    /* 用本地毫秒伪造 transmit 时间戳，仅用于与应答配对 */
    /* 高位置 1：保证任何时刻都不会产生全零 originate（便于拒绝伪造应答） */
    sntp_wb32(&pkt[40], (now_ms / 1000u) | 0x80000000u);
    frac = (now_ms % 1000u) * SNTP_FRAC_PER_MS;
    sntp_wb32(&pkt[44], frac);
    memcpy(q->tx_ts, &pkt[40], sizeof(q->tx_ts));

    q->t1_ms = now_ms;
    q->next_tx_ms = now_ms + ARKTCP_CFG_SNTP_TIMEOUT_MS;
    g_sntp_stats.requests++;
    (void)arktcp_udp_send(q->pcb, pkt, (uint16_t)sizeof(pkt));
}

static void sntp_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                      const arktcp_ip4_addr_t *addr, uint16_t port)
{
    sntp_req_t *q = (sntp_req_t *)arg;
    uint8_t buf[SNTP_PKT_LEN];
    const uint8_t *b;
    uint16_t avail = 0;
    uint32_t t4_ms;
    uint32_t rtt_ms;
    uint32_t s2;
    uint32_t s3;
    uint32_t frac2_ms;
    uint32_t f2;
    int32_t off_ms;
    uint32_t sec;
    uint8_t stratum;
    arktcp_sntp_result_t res;

    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(addr);
    ARKTCP_UNUSED(port);
    if (q == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return;
    }
    if (p->tot_len < SNTP_PKT_LEN) {
        arktcp_pbuf_free(p);
        g_sntp_stats.rejects++;
        return;
    }
    b = arktcp_pbuf_get_contiguous(p, 0, &avail);
    if (b == NULL || avail < SNTP_PKT_LEN) {
        if (arktcp_pbuf_copy_partial(p, buf, SNTP_PKT_LEN, 0) != SNTP_PKT_LEN) {
            arktcp_pbuf_free(p);
            g_sntp_stats.rejects++;
            return;
        }
        b = buf;
    }
    t4_ms = arktcp_port_now_ms();

    /* Mode 必须为 4（server），VN 3/4 */
    if ((b[0] & 0x07u) != 4u || ((b[0] >> 3) & 0x07u) < 3u) {
        arktcp_pbuf_free(p);
        g_sntp_stats.rejects++;
        return;
    }
    /* originate 时间戳必须与本端发出的一致 */
    if (memcmp(&b[24], q->tx_ts, sizeof(q->tx_ts)) != 0) {
        arktcp_pbuf_free(p);
        g_sntp_stats.rejects++;
        return;
    }
    stratum = b[1];
    /* stratum 0 = kiss-o'-death（参考标识为 4 字节代码），16 = 未同步 */
    if (stratum == 0u) {
        memcpy(g_sntp_kod, &b[12], 4u);
        g_sntp_kod_valid = 1u;
        arktcp_pbuf_free(p);
        g_sntp_stats.kod++;
        sntp_fail(q, ARKTCP_ERR_USE);
        return;
    }
    if (stratum > 15u) {
        arktcp_pbuf_free(p);
        g_sntp_stats.rejects++;
        sntp_fail(q, ARKTCP_ERR_VAL);
        return;
    }
    s2 = sntp_rb32(&b[32]);          /* T2 服务器接收时间 */
    f2 = sntp_rb32(&b[36]);
    s3 = sntp_rb32(&b[40]);          /* T3 服务器发送时间 */
    arktcp_pbuf_free(p);

    /* 服务器内部处理时间不应为负或过长（>2s 视为异常） */
    if ((int32_t)(s3 - s2) < 0 || (int32_t)(s3 - s2) > 2) {
        g_sntp_stats.rejects++;
        sntp_fail(q, ARKTCP_ERR_VAL);
        return;
    }

    rtt_ms = t4_ms - q->t1_ms;
    frac2_ms = f2 / SNTP_FRAC_PER_MS;

    /* 本地 t1 时刻的服务器时间 = T2 - rtt/2 */
    off_ms = (int32_t)frac2_ms - (int32_t)(rtt_ms / 2u);
    sec = s2;
    while (off_ms < 0) {
        off_ms += 1000;
        sec--;
    }
    while (off_ms >= 1000) {
        off_ms -= 1000;
        sec++;
    }

    g_sntp_ntp_sec = sec;
    g_sntp_ntp_ms = (uint32_t)off_ms;
    g_sntp_local_ms = q->t1_ms;
    g_sntp_valid = 1;
    g_sntp_stats.replies++;

    memset(&res, 0, sizeof(res));
    res.ntp_sec = sec;
    res.ntp_frac = g_sntp_ntp_ms * SNTP_FRAC_PER_MS;
    res.unix_sec = sec - ARKTCP_SNTP_UNIX_DELTA;
    res.delay_ms = rtt_ms;
    res.stratum = stratum;

    {
        arktcp_sntp_cb_t cb = q->cb;
        void *cb_arg = q->arg;
        sntp_release(q);
        if (cb != NULL) {
            cb(ARKTCP_ERR_OK, &res, cb_arg);
        }
    }
}

arktcp_err_t arktcp_sntp_start(arktcp_sntp_cb_t cb, void *arg)
{
    uint8_t i;
    sntp_req_t *q = NULL;
    uint32_t now_ms;
    arktcp_err_t err;

    if (!g_sntp_server_set) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_SNTP_MAX_REQ; i++) {
        if (!g_sntp[i].used) {
            q = &g_sntp[i];
            break;
        }
    }
    if (q == NULL) {
        return ARKTCP_ERR_MEM;
    }
    q->pcb = arktcp_udp_new();
    if (q->pcb == NULL) {
        return ARKTCP_ERR_MEM;
    }
    q->used = 1;
    q->retries = 0;
    q->cb = cb;
    q->arg = arg;
    q->server = g_sntp_server;
    arktcp_udp_recv(q->pcb, sntp_recv, q);
    err = arktcp_udp_connect(q->pcb, &q->server, ARKTCP_SNTP_PORT);
    if (err != ARKTCP_ERR_OK) {
        sntp_release(q);
        return err;
    }
    now_ms = arktcp_port_now_ms();
    sntp_send(q, now_ms);
    return ARKTCP_ERR_INPROGRESS;
}

void arktcp_sntp_abort(void)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_SNTP_MAX_REQ; i++) {
        if (g_sntp[i].used) {
            sntp_release(&g_sntp[i]);
        }
    }
}

void arktcp_sntp_tmr(uint32_t now_ms)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_SNTP_MAX_REQ; i++) {
        sntp_req_t *q = &g_sntp[i];
        if (!q->used || q->pcb == NULL) {
            continue;
        }
        if ((int32_t)(now_ms - q->next_tx_ms) < 0) {
            continue;
        }
        if (q->retries >= ARKTCP_CFG_SNTP_MAX_RETRY) {
            g_sntp_stats.timeouts++;
            sntp_fail(q, ARKTCP_ERR_TIMEOUT);
            continue;
        }
        q->retries++;
        sntp_send(q, now_ms);
    }
}

arktcp_err_t arktcp_sntp_now(uint32_t *unix_sec, uint32_t *ms)
{
    uint32_t elapsed;
    uint32_t total;

    if (!g_sntp_valid) {
        return ARKTCP_ERR_VAL;
    }
    elapsed = arktcp_port_now_ms() - g_sntp_local_ms;
    total = g_sntp_ntp_ms + elapsed;
    if (unix_sec != NULL) {
        *unix_sec = g_sntp_ntp_sec + (total / 1000u) - ARKTCP_SNTP_UNIX_DELTA;
    }
    if (ms != NULL) {
        *ms = total % 1000u;
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_sntp_base(uint32_t *ntp_sec, uint32_t *ntp_ms,
                              uint32_t *local_ms)
{
    if (!g_sntp_valid) {
        return ARKTCP_ERR_VAL;
    }
    if (ntp_sec != NULL) {
        *ntp_sec = g_sntp_ntp_sec;
    }
    if (ntp_ms != NULL) {
        *ntp_ms = g_sntp_ntp_ms;
    }
    if (local_ms != NULL) {
        *local_ms = g_sntp_local_ms;
    }
    return ARKTCP_ERR_OK;
}

/**
* @file arktcp_ntp.c
* @brief NTP/SNTP 服务端实现（IPv4 单播 UDP/123）。
*/
#include "arktcp_priv.h"
#include "arktcp_ntp.h"
#include "arktcp_udp.h"
#if ARKTCP_CFG_SNTP
#include "arktcp_sntp.h"
#endif

#include <string.h>

#if ARKTCP_CFG_NTP_SERVER

/* 2^32 / 1000 */
#define NTP_FRAC_PER_MS 4294967u

static arktcp_udp_pcb_t *g_ntp_pcb;
static uint8_t g_ntp_stratum = ARKTCP_CFG_NTP_STRATUM;
static uint8_t g_ntp_refid[4] = { 'L', 'O', 'C', 'L' };
static arktcp_ntp_time_fn g_ntp_fn;
static void *g_ntp_fn_arg;
static uint8_t g_ntp_base_valid;
static uint32_t g_ntp_base_sec;
static uint32_t g_ntp_base_frac;
static uint32_t g_ntp_base_local;
static arktcp_ntp_stats_t g_ntp_stats;
static uint32_t g_ntp_min_interval;
static uint8_t g_ntp_deny;
#if ARKTCP_CFG_NTP_RATE_TABLE > 0
typedef struct {
    uint8_t used;
    arktcp_ip4_addr_t ip;
    uint32_t last_ms;
} ntp_peer_t;
static ntp_peer_t g_ntp_peers[ARKTCP_CFG_NTP_RATE_TABLE];
#endif
static arktcp_udp_pcb_t *g_ntp_bcast_pcb;
static arktcp_ip4_addr_t g_ntp_bcast_dst;
static uint16_t g_ntp_bcast_port;
static uint32_t g_ntp_bcast_interval;
static uint32_t g_ntp_bcast_next;
static uint8_t g_ntp_bcast_on;

static uint32_t ntp_rd32(const uint8_t *b)
{
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static void ntp_wr32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
}

/* 取当前 NTP 时间；返回 0 表示时间源不可用 */
static int ntp_now(uint32_t *sec, uint32_t *frac)
{
    uint32_t now;
    uint32_t delta;
    uint32_t add_sec;
    uint32_t add_frac;

    if (g_ntp_fn != NULL) {
        g_ntp_fn(sec, frac, g_ntp_fn_arg);
        return 1;
    }
    if (!g_ntp_base_valid) {
        return 0;
    }
    now = arktcp_port_now_ms();
    delta = (uint32_t)(now - g_ntp_base_local);
    add_sec = delta / 1000u;
    add_frac = (delta % 1000u) * NTP_FRAC_PER_MS;
    *sec = g_ntp_base_sec + add_sec;
    *frac = g_ntp_base_frac + add_frac;
    if (*frac < g_ntp_base_frac) {      /* 小数进位 */
        (*sec)++;
    }
    return 1;
}

/* 填 receive/transmit 时间戳（无有效时间源时退化为本地单调毫秒） */
static void ntp_fill_stamps(uint8_t *rep, uint32_t now_ms)
{
    uint32_t sec = 0;
    uint32_t frac = 0;

    if (!ntp_now(&sec, &frac)) {
        sec = now_ms / 1000u;
        frac = (now_ms % 1000u) * NTP_FRAC_PER_MS;
    }
    ntp_wr32(&rep[32], sec);
    ntp_wr32(&rep[36], frac);
    ntp_wr32(&rep[40], sec);
    ntp_wr32(&rep[44], frac);
}

/* 组一条 KoD（Kiss-o'-Death）：stratum 0、LI=3、refid 为代码 */
static void ntp_build_kod(uint8_t *rep, const uint8_t *req, uint8_t vn,
                          const char code[4], uint32_t now_ms)
{
    memset(rep, 0, ARKTCP_NTP_PKT_LEN);
    rep[0] = (uint8_t)((3u << 6) |
                       ((vn & 0x07u) << 3) |
                       (((req[0] & 0x07u) == 3u) ? 4u : 2u));
    rep[1] = 0u;
    rep[2] = req[2];
    memcpy(&rep[12], code, 4u);
    memcpy(&rep[24], &req[40], 8u);
    ntp_fill_stamps(rep, now_ms);
}

#if ARKTCP_CFG_NTP_RATE_TABLE > 0
/* 返回 1 = 允许（并记录本次时间），0 = 超限 */
static int ntp_rate_allow(const arktcp_ip4_addr_t *addr, uint32_t now_ms)
{
    ntp_peer_t *slot = NULL;
    ntp_peer_t *victim = NULL;
    uint32_t i;

    if (addr == NULL) {
        return 1;
    }
    for (i = 0; i < ARKTCP_CFG_NTP_RATE_TABLE; i++) {
        ntp_peer_t *e = &g_ntp_peers[i];

        if (e->used != 0u && memcmp(&e->ip, addr, sizeof(*addr)) == 0) {
            if ((uint32_t)(now_ms - e->last_ms) < g_ntp_min_interval) {
                return 0;
            }
            e->last_ms = now_ms;
            return 1;
        }
        if (e->used == 0u && slot == NULL) {
            slot = e;
        }
        if (victim == NULL ||
            (int32_t)(e->last_ms - victim->last_ms) < 0) {
            victim = e;
        }
    }
    if (slot == NULL) {
        slot = victim;
    }
    slot->used = 1u;
    slot->ip = *addr;
    slot->last_ms = now_ms;
    return 1;
}
#endif

/* 发送一条报文；返回 1 = 已发出 */
static int ntp_send_pkt(arktcp_udp_pcb_t *pcb, const uint8_t *rep,
                        const arktcp_ip4_addr_t *addr, uint16_t port)
{
    arktcp_pbuf_t *q;

    if (addr == NULL) {
        return 0;
    }
    q = arktcp_pbuf_alloc_pool_hdr(28);
    if (q == NULL) {
        return 0;
    }
    if (arktcp_pbuf_append(q, rep, (uint16_t)ARKTCP_NTP_PKT_LEN) !=
        (uint16_t)ARKTCP_NTP_PKT_LEN) {
        arktcp_pbuf_free(q);
        return 0;
    }
    if (arktcp_udp_sendto(pcb, q, addr, port) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(q);
        return 0;
    }
    return 1;
}

static void ntp_recv(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                     const arktcp_ip4_addr_t *addr, uint16_t port)
{
    uint8_t req[ARKTCP_NTP_PKT_LEN];
    uint8_t rep[ARKTCP_NTP_PKT_LEN];
    uint8_t mode;
    uint8_t vn;
    uint8_t sync;
    uint32_t sec = 0;
    uint32_t frac = 0;
    uint32_t now_ms;

    ARKTCP_UNUSED(arg);

    if (p == NULL) {
        return;
    }
    if (p->tot_len < ARKTCP_NTP_PKT_LEN ||
        arktcp_pbuf_copy_partial(p, req, ARKTCP_NTP_PKT_LEN, 0) !=
            ARKTCP_NTP_PKT_LEN) {
        g_ntp_stats.rejects++;
        return;
    }
    arktcp_pbuf_free(p);

    mode = (uint8_t)(req[0] & 0x07u);
    vn = (uint8_t)((req[0] >> 3) & 0x07u);
    if (mode != 3u && mode != 1u) {
        g_ntp_stats.rejects++;
        return;
    }
    if (vn < 1u || vn > 4u) {
        g_ntp_stats.rejects++;
        return;
    }
    if (ntp_rd32(&req[40]) == 0u && ntp_rd32(&req[44]) == 0u) {
        /* transmit 为 0：报文未填充时间戳，视为非法 */
        g_ntp_stats.rejects++;
        return;
    }

    g_ntp_stats.requests++;
    now_ms = arktcp_port_now_ms();

    /* KoD：全局拒绝服务 */
    if (g_ntp_deny != 0u) {
        ntp_build_kod(rep, req, vn, ARKTCP_NTP_KOD_DENY, now_ms);
        g_ntp_stats.kods++;
        g_ntp_stats.denied++;
        (void)ntp_send_pkt(pcb, rep, addr, port);
        return;
    }
#if ARKTCP_CFG_NTP_RATE_TABLE > 0
    /* KoD：按源地址最小间隔限速 */
    if (g_ntp_min_interval != 0u && !ntp_rate_allow(addr, now_ms)) {
        ntp_build_kod(rep, req, vn, ARKTCP_NTP_KOD_RATE, now_ms);
        g_ntp_stats.kods++;
        g_ntp_stats.rate_limited++;
        (void)ntp_send_pkt(pcb, rep, addr, port);
        return;
    }
#endif

    sync = (uint8_t)(ntp_now(&sec, &frac) && g_ntp_stratum <= 15u);

    memset(rep, 0, sizeof(rep));
    rep[0] = (uint8_t)((sync ? 0u : 3u) << 6);           /* LI */
    rep[0] |= (uint8_t)((vn << 3) | (mode == 3u ? 4u : 2u));
    rep[1] = sync ? g_ntp_stratum : 16u;
    rep[2] = req[2];                                      /* poll 原样回填 */
    rep[3] = 0xECu;                                       /* precision = -20 */
    /* root delay / dispersion 用固定小值（<1ms / 16ms） */
    ntp_wr32(&rep[4], 0x00000001u);
    ntp_wr32(&rep[8], 0x00001000u);
    memcpy(&rep[12], g_ntp_refid, 4);

    /* reference / receive / transmit 时间戳 */
    if (sync) {
        ntp_wr32(&rep[16], sec);
        ntp_wr32(&rep[20], frac);
        ntp_wr32(&rep[32], sec);
        ntp_wr32(&rep[36], frac);
        ntp_wr32(&rep[40], sec);
        ntp_wr32(&rep[44], frac);
    } else {
        /* 未同步：reference 置 0，receive/transmit 仍给本地推进值（仅作占位） */
        ntp_wr32(&rep[32], now_ms / 1000u);
        ntp_wr32(&rep[36], (now_ms % 1000u) * NTP_FRAC_PER_MS);
        ntp_wr32(&rep[40], now_ms / 1000u);
        ntp_wr32(&rep[44], (now_ms % 1000u) * NTP_FRAC_PER_MS);
    }
    /* originate = 请求的 transmit */
    memcpy(&rep[24], &req[40], 8);

    if (ntp_send_pkt(pcb, rep, addr, port) != 0) {
        g_ntp_stats.replies++;
    }
}

arktcp_err_t arktcp_ntp_server_start(void)
{
    if (g_ntp_pcb != NULL) {
        return ARKTCP_ERR_OK;
    }
    g_ntp_pcb = arktcp_udp_new();
    if (g_ntp_pcb == NULL) {
        return ARKTCP_ERR_MEM;
    }
    if (arktcp_udp_bind(g_ntp_pcb, NULL, ARKTCP_NTP_PORT) != ARKTCP_ERR_OK) {
        arktcp_udp_remove(g_ntp_pcb);
        g_ntp_pcb = NULL;
        return ARKTCP_ERR_USE;
    }
    arktcp_udp_recv(g_ntp_pcb, ntp_recv, NULL);
    return ARKTCP_ERR_OK;
}

void arktcp_ntp_server_stop(void)
{
    if (g_ntp_pcb != NULL) {
        arktcp_udp_remove(g_ntp_pcb);
        g_ntp_pcb = NULL;
    }
}

int arktcp_ntp_server_running(void)
{
    return g_ntp_pcb != NULL;
}

void arktcp_ntp_server_set_stratum(uint8_t stratum)
{
    g_ntp_stratum = stratum;
}

void arktcp_ntp_server_set_refid(const char refid[4])
{
    if (refid != NULL) {
        memcpy(g_ntp_refid, refid, 4);
    }
}

void arktcp_ntp_server_set_time_fn(arktcp_ntp_time_fn fn, void *arg)
{
    g_ntp_fn = fn;
    g_ntp_fn_arg = arg;
}

arktcp_err_t arktcp_ntp_server_set_base(uint32_t ntp_sec, uint32_t ntp_frac,
                                        uint32_t local_ms)
{
    g_ntp_base_sec = ntp_sec;
    g_ntp_base_frac = ntp_frac;
    g_ntp_base_local = local_ms;
    g_ntp_base_valid = 1u;
    return ARKTCP_ERR_OK;
}

#if ARKTCP_CFG_SNTP
static void ntp_from_sntp(uint32_t *sec, uint32_t *frac, void *arg)
{
    uint32_t ntp_sec = 0;
    uint32_t ntp_ms = 0;
    uint32_t local_ms = 0;

    ARKTCP_UNUSED(arg);
    if (arktcp_sntp_base(&ntp_sec, &ntp_ms, &local_ms) == ARKTCP_ERR_OK) {
        uint32_t delta = (uint32_t)(arktcp_port_now_ms() - local_ms);

        *sec = ntp_sec + delta / 1000u;
        *frac = ntp_ms * NTP_FRAC_PER_MS + (delta % 1000u) * NTP_FRAC_PER_MS;
    } else {
        *sec = 0;
        *frac = 0;
    }
}
#endif

void arktcp_ntp_server_link_sntp(void)
{
#if ARKTCP_CFG_SNTP
    g_ntp_fn = ntp_from_sntp;
    g_ntp_fn_arg = NULL;
#endif
}

void arktcp_ntp_server_set_rate_limit(uint32_t min_interval_ms)
{
    g_ntp_min_interval = min_interval_ms;
}

void arktcp_ntp_server_set_deny(int deny)
{
    g_ntp_deny = (deny != 0) ? 1u : 0u;
}

arktcp_err_t arktcp_ntp_server_send_broadcast(void)
{
    uint8_t rep[ARKTCP_NTP_PKT_LEN];
    uint8_t sync;
    uint32_t sec = 0;
    uint32_t frac = 0;
    uint32_t now_ms;

    if (g_ntp_bcast_on == 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (g_ntp_bcast_pcb == NULL) {
        g_ntp_bcast_pcb = arktcp_udp_new();
        if (g_ntp_bcast_pcb == NULL) {
            return ARKTCP_ERR_MEM;
        }
    }
    now_ms = arktcp_port_now_ms();
    sync = (uint8_t)(ntp_now(&sec, &frac) && g_ntp_stratum <= 15u);

    memset(rep, 0, sizeof(rep));
    rep[0] = (uint8_t)(((sync != 0u ? 0u : 3u) << 6) | (4u << 3) |
                       ARKTCP_NTP_MODE_BROADCAST);
    rep[1] = (sync != 0u) ? g_ntp_stratum : 16u;
    rep[2] = 6u;                 /* poll = 64s，客户端据此调整轮询 */
    rep[3] = 0xECu;
    ntp_wr32(&rep[4], 0x00000001u);
    ntp_wr32(&rep[8], 0x00001000u);
    memcpy(&rep[12], g_ntp_refid, 4u);
    if (sync != 0u) {
        ntp_wr32(&rep[16], sec);
        ntp_wr32(&rep[20], frac);
    }
    ntp_fill_stamps(rep, now_ms);

    if (ntp_send_pkt(g_ntp_bcast_pcb, rep, &g_ntp_bcast_dst,
                     g_ntp_bcast_port) == 0) {
        return ARKTCP_ERR_RTE;
    }
    g_ntp_stats.broadcasts++;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_ntp_server_set_broadcast(const arktcp_ip4_addr_t *dst,
                                             uint16_t port,
                                             uint32_t interval_ms)
{
    if (dst == NULL) {
        arktcp_ntp_server_broadcast_stop();
        return ARKTCP_ERR_OK;
    }
    if (port == 0u || interval_ms < ARKTCP_CFG_NTP_BCAST_MIN_MS) {
        return ARKTCP_ERR_VAL;
    }
    g_ntp_bcast_dst = *dst;
    g_ntp_bcast_port = port;
    g_ntp_bcast_interval = interval_ms;
    g_ntp_bcast_next = arktcp_port_now_ms() + interval_ms;
    g_ntp_bcast_on = 1u;
    return ARKTCP_ERR_OK;
}

void arktcp_ntp_server_broadcast_stop(void)
{
    g_ntp_bcast_on = 0u;
    if (g_ntp_bcast_pcb != NULL) {
        arktcp_udp_remove(g_ntp_bcast_pcb);
        g_ntp_bcast_pcb = NULL;
    }
}

void arktcp_ntp_server_tmr(uint32_t now_ms)
{
    if (g_ntp_bcast_on == 0u) {
        return;
    }
    if ((int32_t)(now_ms - g_ntp_bcast_next) < 0) {
        return;
    }
    g_ntp_bcast_next = now_ms + g_ntp_bcast_interval;
    (void)arktcp_ntp_server_send_broadcast();
}

void arktcp_ntp_server_stats(arktcp_ntp_stats_t *out)
{
    if (out != NULL) {
        *out = g_ntp_stats;
    }
}

void arktcp_ntp_server_reset_stats(void)
{
    memset(&g_ntp_stats, 0, sizeof(g_ntp_stats));
}

#endif /* ARKTCP_CFG_NTP_SERVER */

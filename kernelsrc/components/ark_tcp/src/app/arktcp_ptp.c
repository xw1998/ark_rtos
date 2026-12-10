/**
* @file arktcp_ptp.c
* @brief IEEE 1588-2008 PTP 端节点实现（主/从，L2 + UDP）。
*
* 报文长度均按标准头 34 字节 + 消息体构造；时间戳为 48 位秒 + 32 位纳秒。
* 两步法：Sync 只带发送序号，实际发送时刻由随后的 Follow_Up 携带。
*/
#include "arktcp_priv.h"
#include "arktcp_ptp.h"
#include "arktcp_eth.h"
#include "arktcp_udp.h"
#include "arktcp_igmp.h"

#include <string.h>

#if ARKTCP_CFG_PTP

#define PTP_HDR_LEN 34u

/* 消息类型 */
#define PTP_SYNC       0u
#define PTP_DELAY_REQ  1u
#define PTP_FOLLOW_UP  8u
#define PTP_DELAY_RESP 9u
#define PTP_ANNOUNCE   11u

#define PTP_TS_LEN     10u
#define PTP_PORT_ID_LEN 10u

static const uint8_t ptp_mcast_mac[6] = { 0x01, 0x1B, 0x19, 0x00, 0x00, 0x00 };
static const arktcp_ip4_addr_t ptp_mcast_ip = { ARKTCP_IP4_MAKE(224, 0, 1, 129) };

typedef struct {
    uint8_t active;
    arktcp_netif_t *netif;
    arktcp_ptp_cfg_t cfg;
    arktcp_udp_pcb_t *pcb_event;
    arktcp_udp_pcb_t *pcb_general;
    uint8_t joined;

    uint32_t next_sync_ms;
    uint32_t next_announce_ms;
    uint32_t next_delay_ms;
    uint16_t seq_sync;
    uint16_t seq_announce;
    uint16_t seq_delay;

    int64_t offset_ns;
    int64_t path_delay_ns;
    int64_t t1_ns;
    int64_t t2_ns;
    int64_t t3_ns;
    uint8_t have_t1;
    uint8_t have_t2;
    uint8_t gm_valid;
    uint8_t gm_id[8];

    arktcp_ptp_offset_cb_t cb;
    void *cb_arg;
    arktcp_ptp_status_t st;
} ptp_t;

static ptp_t g_ptp;

static int64_t ptp_now_ns(void)
{
    return (int64_t)arktcp_port_now_ms() * 1000000LL;
}

int64_t arktcp_ptp_now_ns(void)
{
    return ptp_now_ns();
}

/* ---------------------------------------------------------------- */
/* 编解码                                                            */
/* ---------------------------------------------------------------- */
static void ts_put(uint8_t *b, int64_t ns)
{
    uint64_t v = (ns < 0) ? 0u : (uint64_t)ns;
    uint64_t sec = v / 1000000000ull;
    uint32_t nsec = (uint32_t)(v % 1000000000ull);
    uint8_t i;

    for (i = 0; i < 6u; i++) {
        b[i] = (uint8_t)(sec >> (8u * (5u - i)));
    }
    b[6] = (uint8_t)(nsec >> 24);
    b[7] = (uint8_t)(nsec >> 16);
    b[8] = (uint8_t)(nsec >> 8);
    b[9] = (uint8_t)nsec;
}

static int64_t ts_get(const uint8_t *b)
{
    uint64_t sec = 0u;
    uint32_t nsec = 0u;
    uint8_t i;

    for (i = 0; i < 6u; i++) {
        sec = (sec << 8) | b[i];
    }
    nsec = ((uint32_t)b[6] << 24) | ((uint32_t)b[7] << 16) |
           ((uint32_t)b[8] << 8) | b[9];
    return (int64_t)sec * 1000000000LL + (int64_t)nsec;
}

static uint16_t hdr_put(uint8_t *b, uint8_t type, uint16_t len, uint16_t seq,
                        uint8_t log_interval, int two_step)
{
    memset(b, 0, PTP_HDR_LEN);
    b[0] = type;
    b[1] = 2u;                              /* versionPTP */
    b[2] = (uint8_t)(len >> 8);
    b[3] = (uint8_t)(len & 0xFFu);
    b[4] = g_ptp.cfg.domain;
    b[6] = (uint8_t)(two_step ? 0x02u : 0u);
    memcpy(&b[20], g_ptp.cfg.clock_id, 8u); /* sourcePortIdentity */
    b[28] = 0u;
    b[29] = 1u;                             /* portNumber = 1 */
    b[30] = (uint8_t)(seq >> 8);
    b[31] = (uint8_t)(seq & 0xFFu);
    b[32] = (type == PTP_DELAY_REQ) ? 1u : 0u;
    b[33] = log_interval;
    return PTP_HDR_LEN;
}

static int msg_ok(const uint8_t *b, uint16_t len, uint16_t need)
{
    uint16_t mlen;

    if (len < PTP_HDR_LEN || (b[1] & 0x0Fu) != 2u) {
        return 0;
    }
    mlen = (uint16_t)(((uint16_t)b[2] << 8) | b[3]);
    if (mlen < PTP_HDR_LEN || mlen > len) {
        return 0;
    }
    if (b[4] != g_ptp.cfg.domain) {
        return 0;
    }
    return (uint16_t)(mlen - PTP_HDR_LEN) >= need ? 1 : 0;
}

/* ---------------------------------------------------------------- */
/* 发送                                                              */
/* ---------------------------------------------------------------- */
static void ptp_send(const uint8_t *msg, uint16_t len, uint16_t event_port)
{
    arktcp_ptp_cfg_t *c = &g_ptp.cfg;

    if ((c->transport & ARKTCP_PTP_TRANSPORT_L2) != 0u) {
        arktcp_pbuf_t *p = arktcp_pbuf_alloc_ram(len);

        if (p != NULL) {
            memcpy(p->payload, msg, len);
            p->len = len;
            p->tot_len = len;
            (void)arktcp_eth_output(g_ptp.netif, p, ptp_mcast_mac,
                                    (uint16_t)ARKTCP_PTP_ETHERTYPE);
        }
    }
    if ((c->transport & ARKTCP_PTP_TRANSPORT_UDP) != 0u) {
        arktcp_udp_pcb_t *pcb = event_port ? g_ptp.pcb_event
                                           : g_ptp.pcb_general;
        if (pcb != NULL) {
            arktcp_pbuf_t *p = arktcp_pbuf_alloc_ram(len);
            if (p != NULL) {
                memcpy(p->payload, msg, len);
                p->len = len;
                p->tot_len = len;
                (void)arktcp_udp_sendto(pcb, p, &ptp_mcast_ip,
                                        (uint16_t)(event_port
                                                       ? ARKTCP_PTP_EVENT_PORT
                                                       : ARKTCP_PTP_GENERAL_PORT));
            }
        }
    }
}

static void send_announce(void)
{
    uint8_t m[PTP_HDR_LEN + 30u];
    uint16_t n;

    n = hdr_put(m, PTP_ANNOUNCE, (uint16_t)sizeof(m), g_ptp.seq_announce++,
                1u, 0);
    ts_put(&m[n], ptp_now_ns());
    m[n + 10u] = (uint8_t)(g_ptp.cfg.utc_offset >> 8);
    m[n + 11u] = (uint8_t)(g_ptp.cfg.utc_offset & 0xFFu);
    m[n + 12u] = 0u;
    m[n + 13u] = g_ptp.cfg.priority1;
    m[n + 14u] = g_ptp.cfg.clock_class;
    m[n + 15u] = 0x8Fu;                     /* clockAccuracy: unknown */
    m[n + 16u] = 0xFEu;                     /* offsetScaledLogVariance */
    m[n + 17u] = 0xFFu;
    m[n + 18u] = g_ptp.cfg.priority2;
    memcpy(&m[n + 19u], g_ptp.cfg.clock_id, 8u);
    m[n + 27u] = 0u;
    m[n + 28u] = 0u;                        /* stepsRemoved */
    m[n + 29u] = 0x20u;                     /* timeSource: GPS */
    ptp_send(m, (uint16_t)sizeof(m), 0u);
    g_ptp.st.announces++;
}

static void send_sync(void)
{
    uint8_t m[PTP_HDR_LEN + PTP_TS_LEN];
    uint16_t n;

    n = hdr_put(m, PTP_SYNC, (uint16_t)sizeof(m), g_ptp.seq_sync, 0, 1);
    ts_put(&m[n], 0);
    ptp_send(m, (uint16_t)sizeof(m), 1u);
    g_ptp.st.syncs++;

    n = hdr_put(m, PTP_FOLLOW_UP, (uint16_t)sizeof(m), g_ptp.seq_sync, 0, 0);
    g_ptp.seq_sync++;
    ts_put(&m[n], ptp_now_ns());
    ptp_send(m, (uint16_t)sizeof(m), 0u);
}

static void send_delay_req(void)
{
    uint8_t m[PTP_HDR_LEN + PTP_TS_LEN];
    uint16_t n;

    n = hdr_put(m, PTP_DELAY_REQ, (uint16_t)sizeof(m), g_ptp.seq_delay++, 1, 0);
    ts_put(&m[n], 0);
    g_ptp.t3_ns = ptp_now_ns();
    ptp_send(m, (uint16_t)sizeof(m), 1u);
    g_ptp.st.delay_reqs++;
}

static void send_delay_resp(const uint8_t *req, const arktcp_ip4_addr_t *ip)
{
    uint8_t m[PTP_HDR_LEN + PTP_TS_LEN + PTP_PORT_ID_LEN];
    uint16_t n;
    uint16_t seq = (uint16_t)(((uint16_t)req[30] << 8) | req[31]);

    n = hdr_put(m, PTP_DELAY_RESP, (uint16_t)sizeof(m), seq, 1, 0);
    ts_put(&m[n], ptp_now_ns());
    memcpy(&m[n + 10u], &req[20], PTP_PORT_ID_LEN);
    if (ip != NULL && g_ptp.joined && g_ptp.pcb_general != NULL &&
        (g_ptp.cfg.transport & ARKTCP_PTP_TRANSPORT_UDP) != 0u) {
        arktcp_pbuf_t *p = arktcp_pbuf_alloc_ram((uint16_t)sizeof(m));
        if (p != NULL) {
            memcpy(p->payload, m, sizeof(m));
            p->len = (uint16_t)sizeof(m);
            p->tot_len = (uint16_t)sizeof(m);
            (void)arktcp_udp_sendto(g_ptp.pcb_general, p, ip,
                                    ARKTCP_PTP_GENERAL_PORT);
        }
    } else {
        ptp_send(m, (uint16_t)sizeof(m), 0u);
    }
    g_ptp.st.delay_resps++;
}

/* ---------------------------------------------------------------- */
/* 接收                                                              */
/* ---------------------------------------------------------------- */
static void on_follow_up(const uint8_t *m)
{
    g_ptp.t1_ns = ts_get(&m[PTP_HDR_LEN]);
    g_ptp.have_t1 = 1u;
    if (g_ptp.have_t2) {
        g_ptp.offset_ns = g_ptp.t2_ns - g_ptp.t1_ns;
        g_ptp.st.offset_ns = g_ptp.offset_ns;
        if (g_ptp.cb != NULL) {
            g_ptp.cb(g_ptp.offset_ns, g_ptp.cb_arg);
        }
    }
}

static void on_delay_resp(const uint8_t *m)
{
    int64_t t4 = ts_get(&m[PTP_HDR_LEN]);

    if (g_ptp.have_t1 && g_ptp.have_t2) {
        g_ptp.path_delay_ns = ((t4 - g_ptp.t3_ns) +
                               (g_ptp.t2_ns - g_ptp.t1_ns)) / 2;
        g_ptp.st.path_delay_ns = g_ptp.path_delay_ns;
    }
}

static void handle_msg(const uint8_t *m, uint16_t len,
                       const arktcp_ip4_addr_t *ip)
{
    uint8_t type;

    if (len < PTP_HDR_LEN || (m[1] & 0x0Fu) != 2u || m[4] != g_ptp.cfg.domain) {
        g_ptp.st.errors++;
        return;
    }
    type = (uint8_t)(m[0] & 0x0Fu);
    if (g_ptp.cfg.role == ARKTCP_PTP_ROLE_MASTER) {
        if (type == PTP_DELAY_REQ && msg_ok(m, len, 0u)) {
            send_delay_resp(m, ip);
        }
        return;
    }
    switch (type) {
    case PTP_SYNC:
        if (!msg_ok(m, len, PTP_TS_LEN)) {
            g_ptp.st.errors++;
            return;
        }
        g_ptp.st.syncs++;
        g_ptp.t2_ns = ptp_now_ns();
        g_ptp.have_t2 = 1u;
        g_ptp.have_t1 = 0u;
        if ((m[6] & 0x02u) == 0u) {         /* 单步 Sync */
            g_ptp.t1_ns = ts_get(&m[PTP_HDR_LEN]);
            g_ptp.have_t1 = 1u;
            g_ptp.offset_ns = g_ptp.t2_ns - g_ptp.t1_ns;
            g_ptp.st.offset_ns = g_ptp.offset_ns;
            if (g_ptp.cb != NULL) {
                g_ptp.cb(g_ptp.offset_ns, g_ptp.cb_arg);
            }
        }
        break;
    case PTP_FOLLOW_UP:
        if (!msg_ok(m, len, PTP_TS_LEN)) {
            g_ptp.st.errors++;
            return;
        }
        on_follow_up(m);
        break;
    case PTP_ANNOUNCE:
        if (!msg_ok(m, len, 30u)) {
            g_ptp.st.errors++;
            return;
        }
        memcpy(g_ptp.gm_id, &m[PTP_HDR_LEN + 19u], 8u);
        g_ptp.gm_valid = 1u;
        g_ptp.st.master_valid = 1u;
        memcpy(g_ptp.st.gm_id, g_ptp.gm_id, 8u);
        g_ptp.st.announces++;
        break;
    case PTP_DELAY_RESP:
        if (!msg_ok(m, len, PTP_TS_LEN + PTP_PORT_ID_LEN)) {
            g_ptp.st.errors++;
            return;
        }
        on_delay_resp(m);
        g_ptp.st.delay_resps++;
        break;
    default:
        break;
    }
}

/* ---------------------------------------------------------------- */
/* 传输回调                                                          */
/* ---------------------------------------------------------------- */
static void ptp_eth_rx(arktcp_netif_t *netif, arktcp_pbuf_t *p, void *arg)
{
    uint8_t buf[128];
    uint16_t len;

    (void)arg;
    if (!g_ptp.active || netif != g_ptp.netif || p == NULL) {
        arktcp_pbuf_free(p);
        return;
    }
    if (p->tot_len > sizeof(buf)) {
        g_ptp.st.errors++;
        arktcp_pbuf_free(p);
        return;
    }
    len = arktcp_pbuf_copy_partial(p, buf, p->tot_len, 0);
    arktcp_pbuf_free(p);
    handle_msg(buf, len, NULL);
}

static void ptp_udp_rx(void *arg, arktcp_udp_pcb_t *pcb, arktcp_pbuf_t *p,
                       const arktcp_ip4_addr_t *addr, uint16_t port)
{
    uint8_t buf[128];
    uint16_t len;

    (void)arg;
    (void)pcb;
    (void)port;
    if (!g_ptp.active || p == NULL) {
        arktcp_pbuf_free(p);
        return;
    }
    if (p->tot_len > sizeof(buf)) {
        g_ptp.st.errors++;
        arktcp_pbuf_free(p);
        return;
    }
    len = arktcp_pbuf_copy_partial(p, buf, p->tot_len, 0);
    arktcp_pbuf_free(p);
    handle_msg(buf, len, addr);
}

/* ---------------------------------------------------------------- */
/* 生命周期                                                          */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_ptp_init(void)
{
    memset(&g_ptp, 0, sizeof(g_ptp));
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_ptp_start(arktcp_netif_t *netif,
                              const arktcp_ptp_cfg_t *cfg)
{
    static const arktcp_ip4_addr_t any = { 0 };
    uint32_t now;

    if (netif == NULL || cfg == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if ((cfg->transport & ARKTCP_PTP_TRANSPORT_L2) == 0u &&
        (cfg->transport & ARKTCP_PTP_TRANSPORT_UDP) == 0u) {
        return ARKTCP_ERR_VAL;
    }
    arktcp_ptp_stop();

    g_ptp.cfg = *cfg;
    if (g_ptp.cfg.transport == 0u) {
        g_ptp.cfg.transport = ARKTCP_PTP_TRANSPORT_L2 | ARKTCP_PTP_TRANSPORT_UDP;
    }
    if (g_ptp.cfg.clock_class == 0u) {
        g_ptp.cfg.clock_class = 248u;
    }
    if (g_ptp.cfg.priority1 == 0u) {
        g_ptp.cfg.priority1 = 128u;
    }
    if (g_ptp.cfg.priority2 == 0u) {
        g_ptp.cfg.priority2 = 128u;
    }
    if (g_ptp.cfg.utc_offset == 0u) {
        g_ptp.cfg.utc_offset = 37u;
    }
    if (g_ptp.cfg.sync_interval_ms == 0u) {
        g_ptp.cfg.sync_interval_ms = 1000u;
    }
    if (g_ptp.cfg.announce_interval_ms == 0u) {
        g_ptp.cfg.announce_interval_ms = 2000u;
    }
    if (g_ptp.cfg.delay_req_interval_ms == 0u) {
        g_ptp.cfg.delay_req_interval_ms = 1000u;
    }
    {
        uint8_t all_zero = 1u;
        uint8_t i;
        for (i = 0; i < 8u; i++) {
            if (g_ptp.cfg.clock_id[i] != 0u) {
                all_zero = 0u;
                break;
            }
        }
        if (all_zero && netif->hwaddr_len >= 6u) {
            memcpy(g_ptp.cfg.clock_id, netif->hwaddr, 6u);
            g_ptp.cfg.clock_id[6] = 0xFFu;
            g_ptp.cfg.clock_id[7] = 0xFEu;
        }
    }
    g_ptp.netif = netif;

    if ((g_ptp.cfg.transport & ARKTCP_PTP_TRANSPORT_L2) != 0u) {
        (void)arktcp_eth_set_handler((uint16_t)ARKTCP_PTP_ETHERTYPE,
                                     ptp_eth_rx, NULL);
    }
    if ((g_ptp.cfg.transport & ARKTCP_PTP_TRANSPORT_UDP) != 0u) {
        struct {
            arktcp_udp_pcb_t **pcb;
            uint16_t port;
        } slots[2];
        uint8_t k;

        slots[0].pcb = &g_ptp.pcb_event;
        slots[0].port = (uint16_t)ARKTCP_PTP_EVENT_PORT;
        slots[1].pcb = &g_ptp.pcb_general;
        slots[1].port = (uint16_t)ARKTCP_PTP_GENERAL_PORT;
        for (k = 0; k < 2u; k++) {
            arktcp_udp_pcb_t *pcb = arktcp_udp_new();

            if (pcb == NULL ||
                arktcp_udp_bind(pcb, &any, slots[k].port) != ARKTCP_ERR_OK) {
                if (pcb != NULL) {
                    arktcp_udp_remove(pcb);
                }
                arktcp_ptp_stop();
                return ARKTCP_ERR_MEM;
            }
            arktcp_udp_recv(pcb, ptp_udp_rx, NULL);
            *slots[k].pcb = pcb;
        }
        if (arktcp_igmp_join(netif, &ptp_mcast_ip) == ARKTCP_ERR_OK) {
            g_ptp.joined = 1u;
        }
    }

    now = arktcp_port_now_ms();
    g_ptp.next_sync_ms = now + 100u;
    g_ptp.next_announce_ms = now + 200u;
    g_ptp.next_delay_ms = now + 100u;
    g_ptp.active = 1u;
    g_ptp.st.master_valid =
        (g_ptp.cfg.role == ARKTCP_PTP_ROLE_MASTER) ? 1u : 0u;
    return ARKTCP_ERR_OK;
}

void arktcp_ptp_stop(void)
{
    if (g_ptp.pcb_event != NULL) {
        arktcp_udp_remove(g_ptp.pcb_event);
        g_ptp.pcb_event = NULL;
    }
    if (g_ptp.pcb_general != NULL) {
        arktcp_udp_remove(g_ptp.pcb_general);
        g_ptp.pcb_general = NULL;
    }
    if (g_ptp.joined && g_ptp.netif != NULL) {
        (void)arktcp_igmp_leave(g_ptp.netif, &ptp_mcast_ip);
        g_ptp.joined = 0u;
    }
    (void)arktcp_eth_set_handler((uint16_t)ARKTCP_PTP_ETHERTYPE, NULL, NULL);
    g_ptp.active = 0u;
    g_ptp.netif = NULL;
    g_ptp.have_t1 = 0u;
    g_ptp.have_t2 = 0u;
    g_ptp.gm_valid = 0u;
    memset(&g_ptp.cfg, 0, sizeof(g_ptp.cfg));
}

int arktcp_ptp_running(void)
{
    return g_ptp.active ? 1 : 0;
}

arktcp_err_t arktcp_ptp_set_role(arktcp_ptp_role_t role)
{
    if (role != ARKTCP_PTP_ROLE_SLAVE && role != ARKTCP_PTP_ROLE_MASTER) {
        return ARKTCP_ERR_VAL;
    }
    if (!g_ptp.active) {
        return ARKTCP_ERR_USE;
    }
    if (g_ptp.cfg.role == role) {
        return ARKTCP_ERR_OK;
    }
    g_ptp.cfg.role = role;
    g_ptp.st.master_valid = (role == ARKTCP_PTP_ROLE_MASTER) ? 1u : 0u;
    if (role == ARKTCP_PTP_ROLE_SLAVE) {
        g_ptp.have_t1 = 0u;
        g_ptp.have_t2 = 0u;
    }
    return ARKTCP_ERR_OK;
}

arktcp_ptp_role_t arktcp_ptp_role(void)
{
    return g_ptp.cfg.role;
}

void arktcp_ptp_set_offset_cb(arktcp_ptp_offset_cb_t cb, void *arg)
{
    g_ptp.cb = cb;
    g_ptp.cb_arg = arg;
}

void arktcp_ptp_status(arktcp_ptp_status_t *out)
{
    if (out != NULL) {
        *out = g_ptp.st;
        out->offset_ns = g_ptp.offset_ns;
        out->path_delay_ns = g_ptp.path_delay_ns;
        out->master_valid = (g_ptp.cfg.role == ARKTCP_PTP_ROLE_MASTER)
                                ? 1u : (g_ptp.gm_valid ? 1u : 0u);
    }
}

void arktcp_ptp_tmr(uint32_t now_ms)
{
    if (!g_ptp.active) {
        return;
    }
    if (g_ptp.cfg.role == ARKTCP_PTP_ROLE_MASTER) {
        if ((int32_t)(now_ms - g_ptp.next_announce_ms) >= 0) {
            send_announce();
            g_ptp.next_announce_ms = now_ms + g_ptp.cfg.announce_interval_ms;
        }
        if ((int32_t)(now_ms - g_ptp.next_sync_ms) >= 0) {
            send_sync();
            g_ptp.next_sync_ms = now_ms + g_ptp.cfg.sync_interval_ms;
        }
    } else if ((int32_t)(now_ms - g_ptp.next_delay_ms) >= 0) {
        send_delay_req();
        g_ptp.next_delay_ms = now_ms + g_ptp.cfg.delay_req_interval_ms;
    }
}

#endif /* ARKTCP_CFG_PTP */

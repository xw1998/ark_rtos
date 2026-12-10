/**
* @file arktcp_dhcp.c
* @brief DHCP 客户端实现（RFC 2131 子集）。
*
* 状态迁移：
*   INIT --start--> SELECTING --OFFER--> REQUESTING --ACK--> BOUND
*   BOUND --T1--> RENEWING --T2--> REBINDING --ACK--> BOUND
*   任意 --NAK/超时--> INIT/OFF
*
* 资源：每个 netif 一个静态上下文 + 一个 UDP PCB（端口 68）。
* 所有超时都用毫秒时戳比较，不依赖调用频率。
*/
#include "arktcp_priv.h"
#include "arktcp_dhcp.h"
#include "arktcp_udp.h"
#include "arktcp_ip4.h"
#if ARKTCP_CFG_DNS
#include "arktcp_dns.h"
#endif
#include "arktcp_arp.h"

#include <string.h>

#define DHCP_SERVER_PORT 67u
#define DHCP_CLIENT_PORT 68u
#define DHCP_MAGIC       0x63825363u
#define DHCP_FIXED_LEN   236u
#define DHCP_MIN_LEN     300u
#define DHCP_OPT_OFF     240u

/* 消息类型 */
#define DHCPDISCOVER 1u
#define DHCPOFFER    2u
#define DHCPREQUEST  3u
#define DHCPDECLINE  4u
#define DHCPACK      5u
#define DHCPNAK      6u
#define DHCPRELEASE  7u
#define DHCPINFORM   8u

/* 选项号 */
#define OPT_PAD          0u
#define OPT_NETMASK      1u
#define OPT_ROUTER       3u
#define OPT_DNS          6u
#define OPT_HOSTNAME    12u
#define OPT_REQUEST_IP  50u
#define OPT_LEASE       51u
#define OPT_MSG_TYPE    53u
#define OPT_SERVER_ID   54u
#define OPT_PARAM_LIST  55u
#define OPT_MAX_SIZE    57u
#define OPT_T1          58u
#define OPT_T2          59u
#define OPT_CLIENT_ID   61u
#define OPT_ROUTE       121u
#define OPT_END        255u

#define DHCP_INITIAL_RTO_MS 4000u
#define DHCP_MAX_RTO_MS    64000u

typedef struct {
    uint8_t used;
    arktcp_netif_t *netif;
    arktcp_udp_pcb_t *pcb;
    arktcp_dhcp_state_t state;
    arktcp_dhcp_cb_t cb;
    void *cb_arg;

    uint32_t xid;
    uint32_t rto_ms;
    uint32_t next_tx_ms;
    uint8_t retries;

    arktcp_ip4_addr_t server_id;
    arktcp_ip4_addr_t offered_ip;

    arktcp_dhcp_lease_t lease;
    uint32_t t_bound_ms;
} dhcp_client_t;

static dhcp_client_t g_dhcp[ARKTCP_CFG_MAX_NETIF];

arktcp_err_t arktcp_dhcp_init(void)
{
    memset(g_dhcp, 0, sizeof(g_dhcp));
    return ARKTCP_ERR_OK;
}

static dhcp_client_t *dhcp_client(arktcp_netif_t *netif, int create)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_MAX_NETIF; i++) {
        if (g_dhcp[i].used && g_dhcp[i].netif == netif) {
            return &g_dhcp[i];
        }
    }
    if (!create) {
        return NULL;
    }
    for (i = 0; i < ARKTCP_CFG_MAX_NETIF; i++) {
        if (!g_dhcp[i].used) {
            memset(&g_dhcp[i], 0, sizeof(g_dhcp[i]));
            g_dhcp[i].used = 1;
            g_dhcp[i].netif = netif;
            g_dhcp[i].state = ARKTCP_DHCP_INIT;
            return &g_dhcp[i];
        }
    }
    return NULL;
}

static void dhcp_notify(dhcp_client_t *c, arktcp_dhcp_state_t st)
{
    c->state = st;
    if (c->cb != NULL) {
        c->cb(c->netif, st, c->cb_arg);
    }
}

static void dhcp_udp_recv(void *arg, arktcp_udp_pcb_t *pcb,
                            arktcp_pbuf_t *p,
                            const arktcp_ip4_addr_t *addr, uint16_t port)
{
    dhcp_client_t *c = (dhcp_client_t *)arg;
    ARKTCP_UNUSED(pcb);
    ARKTCP_UNUSED(port);
    if (c != NULL) {
        (void)arktcp_dhcp_input(c->netif, p, addr, NULL);
    } else {
        arktcp_pbuf_free(p);
    }
}

/* ---------------------------------------------------------------- */
/* 报文构造                                                          */
/* ---------------------------------------------------------------- */
static uint16_t dhcp_put_opt(uint8_t *o, uint16_t pos, uint8_t code,
                             const uint8_t *val, uint8_t len)
{
    o[pos++] = code;
    o[pos++] = len;
    if (len > 0u && val != NULL) {
        memcpy(&o[pos], val, len);
        pos = (uint16_t)(pos + len);
    }
    return pos;
}

static arktcp_pbuf_t *dhcp_build(dhcp_client_t *c, uint8_t msg_type,
                                 const arktcp_ip4_addr_t *ciaddr,
                                 const arktcp_ip4_addr_t *requested,
                                 int broadcast)
{
    arktcp_pbuf_t *p;
    uint8_t *b;
    uint16_t pos;
    static const uint8_t params[4] = { OPT_NETMASK, OPT_ROUTER, OPT_DNS,
                                       OPT_ROUTE };

    p = arktcp_pbuf_alloc_pool_hdr(28);
    if (p == NULL || DHCP_MIN_LEN > p->size) {
        arktcp_pbuf_free(p);
        return NULL;
    }
    b = p->payload;
    memset(b, 0, DHCP_MIN_LEN);

    b[0] = 1;                 /* BOOTREQUEST */
    b[1] = 1;                 /* 以太网 */
    b[2] = 6;                 /* 硬件地址长度 */
    b[3] = 0;                 /* hops */
    b[4] = (uint8_t)(c->xid >> 24);
    b[5] = (uint8_t)(c->xid >> 16);
    b[6] = (uint8_t)(c->xid >> 8);
    b[7] = (uint8_t)(c->xid);
    b[8] = 0; b[9] = 0;       /* secs */
    b[10] = broadcast ? 0x80 : 0x00;
    b[11] = 0;
    if (ciaddr != NULL) {
        b[12] = (uint8_t)(ciaddr->addr >> 24);
        b[13] = (uint8_t)(ciaddr->addr >> 16);
        b[14] = (uint8_t)(ciaddr->addr >> 8);
        b[15] = (uint8_t)(ciaddr->addr);
    }
    memcpy(&b[28], c->netif->hwaddr, 6);

    b[DHCP_FIXED_LEN + 0] = 0x63;
    b[DHCP_FIXED_LEN + 1] = 0x82;
    b[DHCP_FIXED_LEN + 2] = 0x53;
    b[DHCP_FIXED_LEN + 3] = 0x63;

    pos = DHCP_OPT_OFF;
    pos = dhcp_put_opt(b, pos, OPT_MSG_TYPE, &msg_type, 1);

    {
        uint8_t cid[7];
        cid[0] = 1;
        memcpy(&cid[1], c->netif->hwaddr, 6);
        pos = dhcp_put_opt(b, pos, OPT_CLIENT_ID, cid, 7);
    }
    pos = dhcp_put_opt(b, pos, OPT_PARAM_LIST, params, 4);
    {
        uint8_t msz[2];
        msz[0] = 0x05; msz[1] = 0xDC; /* 1500 */
        pos = dhcp_put_opt(b, pos, OPT_MAX_SIZE, msz, 2);
    }
    if (requested != NULL) {
        uint8_t rq[4];
        rq[0] = (uint8_t)(requested->addr >> 24);
        rq[1] = (uint8_t)(requested->addr >> 16);
        rq[2] = (uint8_t)(requested->addr >> 8);
        rq[3] = (uint8_t)(requested->addr);
        pos = dhcp_put_opt(b, pos, OPT_REQUEST_IP, rq, 4);
    }
    if (c->server_id.addr != 0u &&
        (msg_type == DHCPREQUEST || msg_type == DHCPDECLINE)) {
        uint8_t sid[4];
        sid[0] = (uint8_t)(c->server_id.addr >> 24);
        sid[1] = (uint8_t)(c->server_id.addr >> 16);
        sid[2] = (uint8_t)(c->server_id.addr >> 8);
        sid[3] = (uint8_t)(c->server_id.addr);
        pos = dhcp_put_opt(b, pos, OPT_SERVER_ID, sid, 4);
    }
    {
        static const uint8_t hostname[] = "arktcp";
        pos = dhcp_put_opt(b, pos, OPT_HOSTNAME, hostname,
                           (uint8_t)(sizeof(hostname) - 1u));
    }
    b[pos++] = OPT_END;

    p->len = DHCP_MIN_LEN;
    p->tot_len = DHCP_MIN_LEN;
    return p;
}

/* ---------------------------------------------------------------- */
/* 发送                                                              */
/* ---------------------------------------------------------------- */
static arktcp_err_t dhcp_send(dhcp_client_t *c, uint8_t msg_type,
                              const arktcp_ip4_addr_t *requested,
                              int to_server)
{
    arktcp_pbuf_t *p;
    arktcp_ip4_addr_t dst;
    arktcp_ip4_addr_t ciaddr;
    arktcp_ip4_addr_t zero;
    int broadcast;

    zero.addr = 0u;
    broadcast = 1;
    if (to_server && c->lease.ip.addr != 0u) {
        dst = c->server_id;
        ciaddr = c->netif->ip;
        broadcast = 0;
    } else {
        dst.addr = ARKTCP_IP4_ADDR_BROADCAST;
        ciaddr = zero;
    }
    p = dhcp_build(c, msg_type, &ciaddr, requested, broadcast);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    return arktcp_udp_sendto(c->pcb, p, &dst, DHCP_SERVER_PORT);
}

/* DHCPINFORM：客户端已有地址，只索取 netmask/gw/dns 等附加配置。
 * 目的地址为广播，ciaddr 携带当前地址，BROADCAST 标志不置位。 */
static arktcp_err_t dhcp_send_inform(dhcp_client_t *c)
{
    arktcp_pbuf_t *p;
    arktcp_ip4_addr_t dst;

    p = dhcp_build(c, DHCPINFORM, &c->netif->ip, NULL, 0);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    dst.addr = ARKTCP_IP4_ADDR_BROADCAST;
    return arktcp_udp_sendto(c->pcb, p, &dst, DHCP_SERVER_PORT);
}

static void dhcp_restart_discover(dhcp_client_t *c, uint32_t now_ms)
{
    c->rto_ms = DHCP_INITIAL_RTO_MS;
    c->retries = 0;
    c->next_tx_ms = now_ms;
    dhcp_notify(c, ARKTCP_DHCP_SELECTING);
}

/* ---------------------------------------------------------------- */
/* 解析                                                              */
/* ---------------------------------------------------------------- */
typedef struct {
    uint8_t msg_type;
    arktcp_ip4_addr_t server_id;
    arktcp_ip4_addr_t netmask;
    arktcp_ip4_addr_t router;
    arktcp_ip4_addr_t dns[ARKTCP_CFG_DNS_MAX_SERVERS];
    uint8_t dns_count;
    uint32_t lease_s;
    uint32_t t1_s;
    uint32_t t2_s;
    arktcp_ip4_addr_t default_gw;   /**< RFC 3442 默认路由（0.0.0.0/0） */
    uint8_t has_default_route;
} dhcp_parsed_t;

static void dhcp_parse_opts(const uint8_t *b, uint16_t len, dhcp_parsed_t *out)
{
    uint16_t i = DHCP_OPT_OFF;
    memset(out, 0, sizeof(*out));
    while (i < len) {
        uint8_t code = b[i++];
        uint8_t olen;
        if (code == OPT_PAD) {
            continue;
        }
        if (code == OPT_END || i >= len) {
            break;
        }
        olen = b[i++];
        if ((uint16_t)(i + olen) > len) {
            break;
        }
        switch (code) {
        case OPT_MSG_TYPE:
            if (olen >= 1u) out->msg_type = b[i];
            break;
        case OPT_SERVER_ID:
            if (olen >= 4u) {
                out->server_id.addr = ((uint32_t)b[i] << 24) |
                                      ((uint32_t)b[i + 1] << 16) |
                                      ((uint32_t)b[i + 2] << 8) | b[i + 3];
            }
            break;
        case OPT_NETMASK:
            if (olen >= 4u) {
                out->netmask.addr = ((uint32_t)b[i] << 24) |
                                    ((uint32_t)b[i + 1] << 16) |
                                    ((uint32_t)b[i + 2] << 8) | b[i + 3];
            }
            break;
        case OPT_ROUTER:
            if (olen >= 4u) {
                out->router.addr = ((uint32_t)b[i] << 24) |
                                   ((uint32_t)b[i + 1] << 16) |
                                   ((uint32_t)b[i + 2] << 8) | b[i + 3];
            }
            break;
        case OPT_DNS:
            {
                uint8_t n = (uint8_t)(olen / 4u);
                uint8_t k;
                for (k = 0; k < n && out->dns_count < ARKTCP_CFG_DNS_MAX_SERVERS; k++) {
                    const uint8_t *q = &b[i + k * 4];
                    out->dns[out->dns_count].addr =
                        ((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) |
                        ((uint32_t)q[2] << 8) | q[3];
                    out->dns_count++;
                }
            }
            break;
        case OPT_LEASE:
            if (olen >= 4u) {
                out->lease_s = ((uint32_t)b[i] << 24) | ((uint32_t)b[i + 1] << 16) |
                               ((uint32_t)b[i + 2] << 8) | b[i + 3];
            }
            break;
        case OPT_T1:
            if (olen >= 4u) {
                out->t1_s = ((uint32_t)b[i] << 24) | ((uint32_t)b[i + 1] << 16) |
                            ((uint32_t)b[i + 2] << 8) | b[i + 3];
            }
            break;
        case OPT_ROUTE:
            /* RFC 3442：前缀长度 + 有效字节 + 4 字节下一跳，可能有多条 */
            {
                uint16_t k = 0;
                while (k < olen) {
                    uint8_t plen = b[i + k];
                    uint8_t oct = (uint8_t)((plen + 7u) / 8u);
                    k++;
                    if ((uint16_t)(k + oct + 4u) > olen) {
                        break;
                    }
                    if (plen == 0u) {
                        const uint8_t *g = &b[i + k + oct];
                        out->default_gw.addr = ((uint32_t)g[0] << 24) |
                                               ((uint32_t)g[1] << 16) |
                                               ((uint32_t)g[2] << 8) | g[3];
                        out->has_default_route = 1;
                    }
                    k = (uint16_t)(k + oct + 4u);
                }
            }
            break;
        case OPT_T2:
            if (olen >= 4u) {
                out->t2_s = ((uint32_t)b[i] << 24) | ((uint32_t)b[i + 1] << 16) |
                            ((uint32_t)b[i + 2] << 8) | b[i + 3];
            }
            break;
        default:
            break;
        }
        i = (uint16_t)(i + olen);
    }
}

/* 把 DHCP 得到的 DNS 服务器写入解析器（可用 ARKTCP_CFG_DHCP_APPLY_DNS 关闭）。 */
static void dhcp_apply_dns(dhcp_client_t *c)
{
#if ARKTCP_CFG_DHCP_APPLY_DNS && ARKTCP_CFG_DNS
    uint8_t k;
    for (k = 0; k < ARKTCP_CFG_DNS_MAX_SERVERS; k++) {
        if (c->lease.dns[k].addr != 0u) {
            (void)arktcp_dns_set_server(k, &c->lease.dns[k]);
        }
    }
#else
    ARKTCP_UNUSED(c);
#endif
}

/* ---------------------------------------------------------------- */
/* 公共接口                                                          */
/* ---------------------------------------------------------------- */
void arktcp_dhcp_set_cb(arktcp_netif_t *netif, arktcp_dhcp_cb_t cb, void *arg)
{
    dhcp_client_t *c = dhcp_client(netif, 1);
    if (c == NULL) {
        return;
    }
    c->cb = cb;
    c->cb_arg = arg;
}

arktcp_err_t arktcp_dhcp_start(arktcp_netif_t *netif)
{
    dhcp_client_t *c;
    arktcp_ip4_addr_t zero;

    if (netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    c = dhcp_client(netif, 1);
    if (c == NULL) {
        return ARKTCP_ERR_MEM;
    }
    if (c->pcb == NULL) {
        c->pcb = arktcp_udp_new();
        if (c->pcb == NULL) {
            return ARKTCP_ERR_MEM;
        }
        zero.addr = 0u;
        if (arktcp_udp_bind(c->pcb, &zero, DHCP_CLIENT_PORT) != ARKTCP_ERR_OK) {
            arktcp_udp_remove(c->pcb);
            c->pcb = NULL;
            return ARKTCP_ERR_USE;
        }
        arktcp_udp_recv(c->pcb, dhcp_udp_recv, c);
    }
    c->xid = arktcp_rand();
    if (c->xid == 0u) {
        c->xid = 0x12345678u;
    }
    c->server_id.addr = 0u;
    c->lease.ip.addr = 0u;
    netif->flags |= ARKTCP_NETIF_FLAG_DHCP;
    zero.addr = 0u;
    arktcp_netif_set_addr(netif, &zero, &zero, &zero);
    dhcp_restart_discover(c, arktcp_port_now_ms());
    return ARKTCP_ERR_OK;
}

void arktcp_dhcp_stop(arktcp_netif_t *netif)
{
    dhcp_client_t *c = dhcp_client(netif, 0);
    if (c == NULL) {
        return;
    }
    if (c->pcb != NULL) {
        arktcp_udp_remove(c->pcb);
        c->pcb = NULL;
    }
    netif->flags &= (uint8_t)~ARKTCP_NETIF_FLAG_DHCP;
    dhcp_notify(c, ARKTCP_DHCP_OFF);
    c->used = 0;
    c->netif = NULL;
}

arktcp_err_t arktcp_dhcp_inform(arktcp_netif_t *netif)
{
    dhcp_client_t *c;
    arktcp_ip4_addr_t zero;

    if (netif == NULL || netif->ip.addr == 0u) {
        return ARKTCP_ERR_VAL;
    }
    c = dhcp_client(netif, 1);
    if (c == NULL) {
        return ARKTCP_ERR_MEM;
    }
    if (c->pcb == NULL) {
        c->pcb = arktcp_udp_new();
        if (c->pcb == NULL) {
            return ARKTCP_ERR_MEM;
        }
        zero.addr = 0u;
        if (arktcp_udp_bind(c->pcb, &zero, DHCP_CLIENT_PORT) != ARKTCP_ERR_OK) {
            arktcp_udp_remove(c->pcb);
            c->pcb = NULL;
            return ARKTCP_ERR_USE;
        }
        arktcp_udp_recv(c->pcb, dhcp_udp_recv, c);
    }
    c->xid = arktcp_rand();
    if (c->xid == 0u) {
        c->xid = 0x12345678u;
    }
    c->server_id.addr = 0u;
    c->offered_ip.addr = 0u;
    memset(&c->lease, 0, sizeof(c->lease));
    c->rto_ms = DHCP_INITIAL_RTO_MS;
    c->retries = 0;
    c->next_tx_ms = arktcp_port_now_ms();
    dhcp_notify(c, ARKTCP_DHCP_INFORMING);
    return dhcp_send_inform(c);
}

arktcp_err_t arktcp_dhcp_renew(arktcp_netif_t *netif)
{
    dhcp_client_t *c = dhcp_client(netif, 0);
    if (c == NULL || c->state != ARKTCP_DHCP_BOUND) {
        return ARKTCP_ERR_VAL;
    }
    c->rto_ms = DHCP_INITIAL_RTO_MS;
    c->retries = 0;
    c->next_tx_ms = arktcp_port_now_ms();
    dhcp_notify(c, ARKTCP_DHCP_RENEWING);
    return ARKTCP_ERR_OK;
}

void arktcp_dhcp_release(arktcp_netif_t *netif)
{
    dhcp_client_t *c = dhcp_client(netif, 0);
    if (c == NULL || c->pcb == NULL || c->lease.ip.addr == 0u) {
        return;
    }
    (void)dhcp_send(c, DHCPRELEASE, NULL, 1);
    c->lease.ip.addr = 0u;
    arktcp_dhcp_stop(netif);
}

arktcp_dhcp_state_t arktcp_dhcp_state(const arktcp_netif_t *netif)
{
    dhcp_client_t *c = dhcp_client((arktcp_netif_t *)netif, 0);
    return (c == NULL) ? ARKTCP_DHCP_OFF : c->state;
}

arktcp_err_t arktcp_dhcp_get_lease(const arktcp_netif_t *netif,
                                   arktcp_dhcp_lease_t *out)
{
    dhcp_client_t *c = dhcp_client((arktcp_netif_t *)netif, 0);
    if (c == NULL || out == NULL || c->lease.ip.addr == 0u) {
        return ARKTCP_ERR_VAL;
    }
    *out = c->lease;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_dhcp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip4_addr_t *src,
                               const arktcp_ip4_addr_t *dst)
{
    dhcp_client_t *c = dhcp_client(netif, 0);
    uint8_t buf[DHCP_MIN_LEN];
    dhcp_parsed_t info;
    arktcp_ip4_addr_t yiaddr;
    uint32_t xid;
    uint32_t now;

    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(src);
    if (c == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < DHCP_OPT_OFF) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    /* 报文可能短于 300 字节（仅含必需选项），按实际长度拷贝并补零 */
    {
        uint16_t clen = (p->tot_len < DHCP_MIN_LEN) ?
                        (uint16_t)p->tot_len : DHCP_MIN_LEN;
        memset(buf, 0, sizeof(buf));
        if (arktcp_pbuf_copy_partial(p, buf, clen, 0) != clen) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
    }
    arktcp_pbuf_free(p);

    if (buf[0] != 2 || buf[1] != 1 || buf[2] != 6) {
        return ARKTCP_ERR_BUF;
    }
    xid = ((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16) |
          ((uint32_t)buf[6] << 8) | buf[7];
    if (xid != c->xid) {
        return ARKTCP_ERR_OK;
    }
    if (buf[DHCP_FIXED_LEN + 0] != 0x63 || buf[DHCP_FIXED_LEN + 1] != 0x82 ||
        buf[DHCP_FIXED_LEN + 2] != 0x53 || buf[DHCP_FIXED_LEN + 3] != 0x63) {
        return ARKTCP_ERR_BUF;
    }
    yiaddr.addr = ((uint32_t)buf[16] << 24) | ((uint32_t)buf[17] << 16) |
                  ((uint32_t)buf[18] << 8) | buf[19];

    dhcp_parse_opts(buf, DHCP_MIN_LEN, &info);
    now = arktcp_port_now_ms();

    switch (info.msg_type) {
    case DHCPOFFER:
        if (c->state != ARKTCP_DHCP_SELECTING) {
            break;
        }
        c->server_id = info.server_id;
        c->offered_ip = yiaddr;
        c->retries = 0;
        c->rto_ms = DHCP_INITIAL_RTO_MS;
        c->next_tx_ms = now;
        dhcp_notify(c, ARKTCP_DHCP_REQUESTING);
        break;

    case DHCPACK:
        if (c->state == ARKTCP_DHCP_INFORMING) {
            /* INFORM 应答：只套用 netmask/gw/dns，保留原地址，不建立租约 */
            arktcp_ip4_addr_t mask = info.netmask;
            arktcp_ip4_addr_t gw = info.router;

#if ARKTCP_CFG_DHCP_CLASSLESS_ROUTE
            if (info.has_default_route && info.default_gw.addr != 0u) {
                gw = info.default_gw;
            }
#endif
            if (mask.addr == 0u) {
                mask.addr = ARKTCP_IP4_MAKE(255, 255, 255, 0);
            }
            arktcp_netif_set_addr(c->netif, &c->netif->ip, &mask, &gw);
            memset(&c->lease, 0, sizeof(c->lease));
            c->lease.ip = c->netif->ip;
            c->lease.netmask = mask;
            c->lease.gw = gw;
            memcpy(c->lease.dns, info.dns, sizeof(c->lease.dns));
            dhcp_apply_dns(c);
            if (c->pcb != NULL) {
                arktcp_udp_remove(c->pcb);
                c->pcb = NULL;
            }
            c->retries = 0;
            dhcp_notify(c, ARKTCP_DHCP_OFF);
            break;
        }
        if (c->state != ARKTCP_DHCP_REQUESTING &&
            c->state != ARKTCP_DHCP_RENEWING &&
            c->state != ARKTCP_DHCP_REBINDING) {
            break;
        }
        c->lease.ip = (c->offered_ip.addr != 0u) ? c->offered_ip : c->netif->ip;
        if (c->lease.ip.addr == 0u) {
            c->lease.ip = yiaddr;
        }
        c->lease.netmask = info.netmask;
        c->lease.gw = info.router;
        memset(c->lease.dns, 0, sizeof(c->lease.dns));
        memcpy(c->lease.dns, info.dns, sizeof(c->lease.dns));
        c->lease.lease_s = info.lease_s ? info.lease_s : 3600u;
        c->lease.t1_s = info.t1_s ? info.t1_s : c->lease.lease_s / 2u;
        c->lease.t2_s = info.t2_s ? info.t2_s : (c->lease.lease_s * 7u) / 8u;
#if ARKTCP_CFG_DHCP_CLASSLESS_ROUTE
        if (info.has_default_route && info.default_gw.addr != 0u) {
            c->lease.gw = info.default_gw;
        }
#endif
        if (c->lease.netmask.addr == 0u) {
            c->lease.netmask.addr = ARKTCP_IP4_MAKE(255, 255, 255, 0);
        }
        arktcp_netif_set_addr(c->netif, &c->lease.ip, &c->lease.netmask,
                              &c->lease.gw);
        dhcp_apply_dns(c);
#if ARKTCP_CFG_DHCP_ANNOUNCE
        /* 新地址上线：广播免费 ARP，刷新同网段邻居并可发现地址冲突 */
        (void)arktcp_arp_announce(c->netif);
#endif
        c->t_bound_ms = now;
        c->retries = 0;
        c->rto_ms = DHCP_INITIAL_RTO_MS;
        dhcp_notify(c, ARKTCP_DHCP_BOUND);
        break;

    case DHCPNAK:
        c->server_id.addr = 0u;
        c->offered_ip.addr = 0u;
        c->lease.ip.addr = 0u;
        {
            arktcp_ip4_addr_t zero;
            zero.addr = 0u;
            arktcp_netif_set_addr(c->netif, &zero, &zero, &zero);
        }
        dhcp_restart_discover(c, now);
        break;

    default:
        break;
    }
    return ARKTCP_ERR_OK;
}

void arktcp_dhcp_tmr(uint32_t now_ms)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_MAX_NETIF; i++) {
        dhcp_client_t *c = &g_dhcp[i];
        uint32_t elapsed_s;

        if (!c->used) {
            continue;
        }
        switch (c->state) {
        case ARKTCP_DHCP_SELECTING:
        case ARKTCP_DHCP_REQUESTING:
            if (c->pcb == NULL) {
                break;
            }
            if ((int32_t)(now_ms - c->next_tx_ms) >= 0) {
                if (c->retries >= ARKTCP_CFG_DHCP_MAX_RETRY) {
                    dhcp_notify(c, ARKTCP_DHCP_INIT);
                    break;
                }
                (void)dhcp_send(c,
                                (c->state == ARKTCP_DHCP_SELECTING) ?
                                DHCPDISCOVER : DHCPREQUEST,
                                (c->state == ARKTCP_DHCP_REQUESTING) ?
                                &c->offered_ip : NULL, 0);
                c->retries++;
                c->next_tx_ms = now_ms + c->rto_ms;
                c->rto_ms *= 2u;
                if (c->rto_ms > DHCP_MAX_RTO_MS) {
                    c->rto_ms = DHCP_MAX_RTO_MS;
                }
            }
            break;

        case ARKTCP_DHCP_INFORMING:
            if (c->pcb == NULL) {
                break;
            }
            if ((int32_t)(now_ms - c->next_tx_ms) >= 0) {
                if (c->retries >= ARKTCP_CFG_DHCP_MAX_RETRY) {
                    arktcp_udp_remove(c->pcb);
                    c->pcb = NULL;
                    dhcp_notify(c, ARKTCP_DHCP_OFF);
                    break;
                }
                (void)dhcp_send_inform(c);
                c->retries++;
                c->next_tx_ms = now_ms + c->rto_ms;
                c->rto_ms *= 2u;
                if (c->rto_ms > DHCP_MAX_RTO_MS) {
                    c->rto_ms = DHCP_MAX_RTO_MS;
                }
            }
            break;

        case ARKTCP_DHCP_BOUND:
        case ARKTCP_DHCP_RENEWING:
        case ARKTCP_DHCP_REBINDING:
            if (c->lease.ip.addr == 0u) {
                break;
            }
            elapsed_s = (uint32_t)((now_ms - c->t_bound_ms) / 1000u);
            if (elapsed_s >= c->lease.lease_s) {
                /* 租约到期：清空地址，重新发现 */
                arktcp_ip4_addr_t zero;
                zero.addr = 0u;
                arktcp_netif_set_addr(c->netif, &zero, &zero, &zero);
                c->lease.ip.addr = 0u;
                dhcp_restart_discover(c, now_ms);
                break;
            }
            if (c->state == ARKTCP_DHCP_BOUND && elapsed_s >= c->lease.t1_s) {
                c->retries = 0;
                c->rto_ms = DHCP_INITIAL_RTO_MS;
                c->next_tx_ms = now_ms;
                dhcp_notify(c, ARKTCP_DHCP_RENEWING);
            } else if (c->state == ARKTCP_DHCP_RENEWING &&
                       elapsed_s >= c->lease.t2_s) {
                c->retries = 0;
                c->rto_ms = DHCP_INITIAL_RTO_MS;
                c->next_tx_ms = now_ms;
                dhcp_notify(c, ARKTCP_DHCP_REBINDING);
            }
            if (c->state != ARKTCP_DHCP_BOUND &&
                (int32_t)(now_ms - c->next_tx_ms) >= 0) {
                if (c->retries >= ARKTCP_CFG_DHCP_MAX_RETRY) {
                    c->retries = 0;
                    c->next_tx_ms = now_ms + 5000u;
                    break;
                }
                (void)dhcp_send(c, DHCPREQUEST, &c->lease.ip,
                                c->state == ARKTCP_DHCP_RENEWING);
                c->retries++;
                c->next_tx_ms = now_ms + c->rto_ms;
                c->rto_ms *= 2u;
                if (c->rto_ms > DHCP_MAX_RTO_MS) {
                    c->rto_ms = DHCP_MAX_RTO_MS;
                }
            }
            break;

        default:
            break;
        }
    }
}

/**
* @file arktcp_coaps.c
* @brief CoAP over DTLS（coaps://）：DTLS 会话 + CoAP 外部传输粘合。
*
* 实现要点：
*   - 每个会话 = 一条已连接的 UDP socket + 一个 DTLS 通道（`arktcp_tls`）；
*   - 向 `arktcp_coap` 注册一个外部发送通道（`arktcp_coap_tx_fn`），
*     CoAP 报文 encode 完成后直接交给 DTLS；
*   - 收方向由 `arktcp_coaps_poll()` 驱动：读出 DTLS 明文后用
*     `arktcp_coap_client_input()` 回灌，保证 CoAP 侧的重传/去重逻辑不变；
*   - 全静态内存，会话表在编译期分配。
*/
#include "arktcp_priv.h"
#include "arktcp_coaps.h"
#include "arktcp_coap.h"
#include "arktcp_tls.h"
#include "arktcp_socket.h"

#include <string.h>

#if ARKTCP_CFG_COAPS && ARKTCP_CFG_COAP && ARKTCP_CFG_TLS

struct arktcp_coaps {
    uint8_t used;
    uint8_t tx_id;
    arktcp_sock_t fd;
    arktcp_tls_t *tls;
    arktcp_ip4_addr_t peer;
    uint16_t peer_port;
    uint8_t buf[ARKTCP_CFG_COAPS_BUF];
};

static struct arktcp_coaps g_coaps[ARKTCP_CFG_COAPS_SESSIONS];

/* 已占用的 CoAP 传输 id（1..ARKTCP_CFG_COAP_TRANSPORTS-1）。 */
static uint8_t g_tx_used[ARKTCP_CFG_COAP_TRANSPORTS];

/* ---------------------------------------------------------------- */
/* 传输通道：CoAP → DTLS                                             */
/* ---------------------------------------------------------------- */
static arktcp_err_t coaps_tx(void *arg, const arktcp_ip4_addr_t *dst,
                             uint16_t port, const uint8_t *buf, uint16_t len)
{
    struct arktcp_coaps *s = (struct arktcp_coaps *)arg;

    if (s == NULL || s->used == 0u || s->tls == NULL) {
        return ARKTCP_ERR_CLSD;
    }
    if (dst != NULL && (port != s->peer_port ||
                        !ARKTCP_IP4_ADDR_EQ(dst, &s->peer))) {
        return ARKTCP_ERR_RTE;      /* 会话只服务一个对端 */
    }
    if (arktcp_tls_write_all(s->tls, buf, len,
                             ARKTCP_CFG_COAPS_TX_MS) != (int)len) {
        return ARKTCP_ERR_RTE;
    }
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 会话生命周期                                                      */
/* ---------------------------------------------------------------- */
static void coaps_release(struct arktcp_coaps *s)
{
    if (s->tls != NULL) {
        arktcp_tls_close(s->tls);
        s->tls = NULL;
    }
    if (s->fd >= 0) {
        (void)arktcp_close(s->fd);
        s->fd = -1;
    }
    if (s->tx_id != 0u) {
        (void)arktcp_coap_set_transport(s->tx_id, NULL, NULL);
        if (s->tx_id < (uint8_t)ARKTCP_CFG_COAP_TRANSPORTS) {
            g_tx_used[s->tx_id] = 0u;
        }
        s->tx_id = 0u;
    }
    s->used = 0u;
}

arktcp_err_t arktcp_coaps_init(void)
{
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_COAPS_SESSIONS; i++) {
        g_coaps[i].used = 0u;
        g_coaps[i].tx_id = 0u;
        g_coaps[i].fd = -1;
        g_coaps[i].tls = NULL;
    }
    memset(g_tx_used, 0, sizeof(g_tx_used));
    return ARKTCP_ERR_OK;
}

arktcp_coaps_t *arktcp_coaps_connect(const arktcp_ip4_addr_t *dst,
                                     uint16_t port,
                                     const arktcp_coaps_cfg_t *cfg)
{
    struct arktcp_coaps *s = NULL;
    arktcp_tls_cfg_t tcfg;
    arktcp_tls_io_t io;
    uint8_t i;

    if (dst == NULL) {
        return NULL;
    }
    if (cfg != NULL && cfg->psk != NULL && cfg->psk_len == 0u) {
        return NULL;
    }
    if (port == 0u) {
        port = (uint16_t)ARKTCP_COAPS_PORT;
    }
    for (i = 0u; i < (uint8_t)ARKTCP_CFG_COAPS_SESSIONS; i++) {
        if (g_coaps[i].used == 0u) {
            s = &g_coaps[i];
            break;
        }
    }
    if (s == NULL) {
        return NULL;
    }
    memset(s, 0, sizeof(*s));
    s->fd = -1;

    /* 找一个空闲的 CoAP 传输 id。 */
    for (i = 1u; i < (uint8_t)ARKTCP_CFG_COAP_TRANSPORTS; i++) {
        if (g_tx_used[i] == 0u) {
            s->tx_id = i;
            break;
        }
    }
    if (s->tx_id == 0u) {
        return NULL;
    }

#if ARKTCP_CFG_TLS_BUILTIN
    if (cfg != NULL && cfg->psk != NULL) {
        if (arktcp_tls_builtin_set_psk(cfg->identity, cfg->psk,
                                       cfg->psk_len) != ARKTCP_ERR_OK) {
            return NULL;
        }
    }
#endif

    s->fd = arktcp_socket(ARKTCP_AF_INET, ARKTCP_SOCK_DGRAM, 0);
    if (s->fd < 0) {
        return NULL;
    }
    if (arktcp_bind(s->fd, NULL, (cfg != NULL) ? cfg->local_port : 0u) !=
        ARKTCP_ERR_OK) {
        (void)arktcp_close(s->fd);
        s->fd = -1;
        return NULL;
    }
    if (arktcp_connect(s->fd, dst, port) != ARKTCP_ERR_OK) {
        (void)arktcp_close(s->fd);
        s->fd = -1;
        return NULL;
    }

    memset(&tcfg, 0, sizeof(tcfg));
    tcfg.host = NULL;
    tcfg.port = port;
    tcfg.datagram = 1u;
    tcfg.verify = (cfg != NULL) ? cfg->verify : (uint8_t)ARKTCP_TLS_VERIFY_NONE;
    tcfg.handshake_ms = (cfg != NULL) ? cfg->handshake_ms : 0u;
    if (arktcp_tls_io_socket(s->fd, &io) != ARKTCP_ERR_OK) {
        (void)arktcp_close(s->fd);
        s->fd = -1;
        return NULL;
    }
    s->tls = arktcp_tls_connect(&tcfg, &io);
    if (s->tls == NULL) {
        (void)arktcp_close(s->fd);
        s->fd = -1;
        return NULL;
    }

    s->peer = *dst;
    s->peer_port = port;
    s->used = 1u;
    g_tx_used[s->tx_id] = 1u;
    if (arktcp_coap_set_transport(s->tx_id, coaps_tx, s) != ARKTCP_ERR_OK) {
        coaps_release(s);
        return NULL;
    }
    return s;
}

int arktcp_coaps_connected(const arktcp_coaps_t *s)
{
    return (s != NULL && s->used != 0u && s->tls != NULL) ? 1 : 0;
}

uint8_t arktcp_coaps_transport(const arktcp_coaps_t *s)
{
    return (s == NULL || s->used == 0u) ? 0u : s->tx_id;
}

const arktcp_ip4_addr_t *arktcp_coaps_peer(const arktcp_coaps_t *s)
{
    return (s == NULL || s->used == 0u) ? NULL : &s->peer;
}

int arktcp_coaps_poll(arktcp_coaps_t *s)
{
    int fed = 0;
    int guard;

    if (s == NULL || s->used == 0u || s->tls == NULL) {
        return 0;
    }
    for (guard = 0; guard < 16; guard++) {
        int n = arktcp_tls_read(s->tls, s->buf, (uint16_t)sizeof(s->buf));

        if (n <= 0) {
            break;                  /* 0 = 对端关闭，<0 = 暂无/错误 */
        }
        /* 按 CoAP Code 分流：1.x~4.x 是方法（下行请求）走服务端，
         * 其余（2.xx/4.xx/5.xx 响应与空报文）走客户端。 */
        if (n >= 2 && s->buf[1] >= ARKTCP_COAP_GET &&
            s->buf[1] <= ARKTCP_COAP_DELETE) {
            (void)arktcp_coap_server_input(&s->peer, s->peer_port, s->buf,
                                           (uint16_t)n);
        } else {
            (void)arktcp_coap_client_input(&s->peer, s->peer_port, s->buf,
                                           (uint16_t)n);
        }
        fed++;
    }
    return fed;
}

int arktcp_coaps_poll_all(void)
{
    int total = 0;
    uint8_t i;

    for (i = 0u; i < (uint8_t)ARKTCP_CFG_COAPS_SESSIONS; i++) {
        if (g_coaps[i].used != 0u) {
            total += arktcp_coaps_poll(&g_coaps[i]);
        }
    }
    return total;
}

arktcp_err_t arktcp_coaps_send(arktcp_coaps_t *s, const void *buf,
                               uint16_t len)
{
    if (s == NULL || s->used == 0u || s->tls == NULL) {
        return ARKTCP_ERR_CLSD;
    }
    return (arktcp_tls_write_all(s->tls, buf, len,
                                 ARKTCP_CFG_COAPS_TX_MS) == (int)len)
               ? ARKTCP_ERR_OK
               : ARKTCP_ERR_RTE;
}

void arktcp_coaps_close(arktcp_coaps_t *s)
{
    if (s != NULL && s->used != 0u) {
        coaps_release(s);
    }
}

#else /* 未启用 coaps */

arktcp_err_t arktcp_coaps_init(void)
{
    return ARKTCP_ERR_OK;
}

arktcp_coaps_t *arktcp_coaps_connect(const arktcp_ip4_addr_t *dst,
                                     uint16_t port,
                                     const arktcp_coaps_cfg_t *cfg)
{
    (void)dst;
    (void)port;
    (void)cfg;
    return NULL;
}

int arktcp_coaps_connected(const arktcp_coaps_t *s)
{
    (void)s;
    return 0;
}

uint8_t arktcp_coaps_transport(const arktcp_coaps_t *s)
{
    (void)s;
    return 0u;
}

const arktcp_ip4_addr_t *arktcp_coaps_peer(const arktcp_coaps_t *s)
{
    (void)s;
    return NULL;
}

int arktcp_coaps_poll(arktcp_coaps_t *s)
{
    (void)s;
    return 0;
}

int arktcp_coaps_poll_all(void)
{
    return 0;
}

arktcp_err_t arktcp_coaps_send(arktcp_coaps_t *s, const void *buf,
                               uint16_t len)
{
    (void)s;
    (void)buf;
    (void)len;
    return ARKTCP_ERR_CLSD;
}

void arktcp_coaps_close(arktcp_coaps_t *s)
{
    (void)s;
}

#endif /* ARKTCP_CFG_COAPS */

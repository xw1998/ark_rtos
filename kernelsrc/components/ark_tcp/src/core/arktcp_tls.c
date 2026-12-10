/**
* @file arktcp_tls.c
* @brief TLS / DTLS 安全通道抽象实现（后端可插拔，不含密码学）。
*/
#include "arktcp_tls.h"
#include "arktcp_cfg.h"
#include "arktcp_port.h"
#include <stdint.h>

#if ARKTCP_CFG_TLS

static const arktcp_tls_backend_t *g_tls_ops;
static void *g_tls_arg;

/* 自旋上限：防止移植层 now_ms 冻结（或 port_idle 空实现）时死等。 */
#define TLS_SPIN_LIMIT 1000000u

arktcp_err_t arktcp_tls_set_ops(const arktcp_tls_backend_t *ops, void *arg)
{
    if (ops != NULL) {
        if (ops->create == NULL || ops->handshake == NULL ||
            ops->write == NULL || ops->read == NULL || ops->close == NULL) {
            return ARKTCP_ERR_VAL;
        }
    }
    g_tls_ops = ops;
    g_tls_arg = arg;
    return ARKTCP_ERR_OK;
}

int arktcp_tls_ready(void)
{
    return g_tls_ops != NULL ? 1 : 0;
}

static int tls_deadline_passed(uint32_t deadline)
{
    return (int32_t)(arktcp_port_now_ms() - deadline) >= 0 ? 1 : 0;
}

arktcp_tls_t *arktcp_tls_connect(const arktcp_tls_cfg_t *cfg,
                                 const arktcp_tls_io_t *io)
{
    arktcp_tls_t *t;
    uint32_t timeout;
    uint32_t deadline;
    uint32_t spins = 0u;

    if (g_tls_ops == NULL || cfg == NULL || io == NULL ||
        io->send == NULL || io->recv == NULL) {
        return NULL;
    }
    if (cfg->verify != ARKTCP_TLS_VERIFY_NONE &&
        cfg->verify != ARKTCP_TLS_VERIFY_OPTIONAL &&
        cfg->verify != ARKTCP_TLS_VERIFY_REQUIRED) {
        return NULL;
    }
    timeout = cfg->handshake_ms != 0u ? cfg->handshake_ms
                                     : ARKTCP_CFG_TLS_HANDSHAKE_MS;
    t = g_tls_ops->create(cfg, io, g_tls_arg);
    if (t == NULL) {
        return NULL;
    }
    deadline = arktcp_port_now_ms() + timeout;
    for (;;) {
        arktcp_err_t err = g_tls_ops->handshake(t);

        if (err == ARKTCP_ERR_OK) {
            break;
        }
        if (err != ARKTCP_ERR_WOULDBLOCK && err != ARKTCP_ERR_INPROGRESS) {
            g_tls_ops->close(t);
            return NULL;
        }
        if (tls_deadline_passed(deadline) || ++spins > TLS_SPIN_LIMIT) {
            g_tls_ops->close(t);
            return NULL;
        }
        arktcp_port_idle(1u);
    }
    if (cfg->verify == ARKTCP_TLS_VERIFY_REQUIRED) {
        int v = (g_tls_ops->verify != NULL) ? g_tls_ops->verify(t) : -1;

        if (v != 1) {
            g_tls_ops->close(t);
            return NULL;
        }
    }
    return t;
}

void arktcp_tls_close(arktcp_tls_t *t)
{
    if (t != NULL && g_tls_ops != NULL && g_tls_ops->close != NULL) {
        g_tls_ops->close(t);
    }
}

int arktcp_tls_verified(arktcp_tls_t *t)
{
    if (t == NULL || g_tls_ops == NULL || g_tls_ops->verify == NULL) {
        return -1;
    }
    return g_tls_ops->verify(t);
}

int arktcp_tls_pending(arktcp_tls_t *t)
{
    int n;

    if (t == NULL || g_tls_ops == NULL || g_tls_ops->pending == NULL) {
        return 0;
    }
    n = g_tls_ops->pending(t);
    return n > 0 ? n : 0;
}

int arktcp_tls_write(arktcp_tls_t *t, const void *buf, uint16_t len)
{
    if (t == NULL || g_tls_ops == NULL) {
        return ARKTCP_ERR_CLSD;
    }
    if (buf == NULL && len > 0u) {
        return ARKTCP_ERR_VAL;
    }
    return g_tls_ops->write(t, (const uint8_t *)buf, len);
}

int arktcp_tls_read(arktcp_tls_t *t, void *buf, uint16_t len)
{
    if (t == NULL || g_tls_ops == NULL) {
        return ARKTCP_ERR_CLSD;
    }
    if (buf == NULL && len > 0u) {
        return ARKTCP_ERR_VAL;
    }
    return g_tls_ops->read(t, (uint8_t *)buf, len);
}

int arktcp_tls_write_all(arktcp_tls_t *t, const void *buf, uint16_t len,
                         uint32_t timeout_ms)
{
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t deadline;
    uint32_t spins = 0u;
    uint16_t off = 0;

    if (t == NULL || (buf == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    deadline = arktcp_port_now_ms() + timeout_ms;
    while (off < len) {
        int n = arktcp_tls_write(t, &p[off], (uint16_t)(len - off));

        if (n > 0) {
            off = (uint16_t)(off + (uint16_t)n);
            continue;
        }
        if (n != ARKTCP_ERR_WOULDBLOCK && n != ARKTCP_ERR_INPROGRESS) {
            return off > 0u ? (int)off : n;
        }
        if ((timeout_ms != 0u && tls_deadline_passed(deadline)) ||
            ++spins > TLS_SPIN_LIMIT) {
            return off > 0u ? (int)off : ARKTCP_ERR_TIMEOUT;
        }
        arktcp_port_idle(1u);
    }
    return (int)off;
}

int arktcp_tls_read_all(arktcp_tls_t *t, void *buf, uint16_t len,
                        uint32_t timeout_ms)
{
    uint8_t *p = (uint8_t *)buf;
    uint32_t deadline;
    uint32_t spins = 0u;
    uint16_t off = 0;

    if (t == NULL || (buf == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    deadline = arktcp_port_now_ms() + timeout_ms;
    while (off < len) {
        int n = arktcp_tls_read(t, &p[off], (uint16_t)(len - off));

        if (n > 0) {
            off = (uint16_t)(off + (uint16_t)n);
            continue;
        }
        if (n == 0) {
            return off > 0u ? (int)off : 0;   /* 对端关闭 */
        }
        if (n != ARKTCP_ERR_WOULDBLOCK && n != ARKTCP_ERR_INPROGRESS) {
            return off > 0u ? (int)off : n;
        }
        if ((timeout_ms != 0u && tls_deadline_passed(deadline)) ||
            ++spins > TLS_SPIN_LIMIT) {
            return off > 0u ? (int)off : ARKTCP_ERR_TIMEOUT;
        }
        arktcp_port_idle(1u);
    }
    return (int)off;
}

/* ---------------------------------------------------------------- */
/* socket 适配                                                       */
/* ---------------------------------------------------------------- */
static int tls_io_sock_send(void *ctx, const uint8_t *buf, uint16_t len)
{
    int fd = (int)(intptr_t)ctx;
    int n = arktcp_send(fd, buf, len);

    if (n == ARKTCP_ERR_WOULDBLOCK || n == ARKTCP_ERR_MEM) {
        return 0;                       /* 暂不可写，后端稍后重试 */
    }
    return n;
}

static int tls_io_sock_recv(void *ctx, uint8_t *buf, uint16_t len)
{
    int fd = (int)(intptr_t)ctx;
    int n = arktcp_recv(fd, buf, len);

    if (n == ARKTCP_ERR_INPROGRESS) {
        return ARKTCP_ERR_WOULDBLOCK;
    }
    return n;
}

arktcp_err_t arktcp_tls_io_socket(arktcp_sock_t fd, arktcp_tls_io_t *io)
{
    if (io == NULL || fd < 0) {
        return ARKTCP_ERR_VAL;
    }
    io->send = tls_io_sock_send;
    io->recv = tls_io_sock_recv;
    io->ctx = (void *)(intptr_t)fd;
    return ARKTCP_ERR_OK;
}

arktcp_tls_t *arktcp_tls_socket_connect(arktcp_sock_t fd,
                                        const arktcp_tls_cfg_t *cfg)
{
    arktcp_tls_io_t io;

    if (arktcp_tls_io_socket(fd, &io) != ARKTCP_ERR_OK) {
        return NULL;
    }
    return arktcp_tls_connect(cfg, &io);
}

#else /* !ARKTCP_CFG_TLS */

arktcp_err_t arktcp_tls_set_ops(const arktcp_tls_backend_t *ops, void *arg)
{
    (void)ops;
    (void)arg;
    return ARKTCP_ERR_VAL;
}

int arktcp_tls_ready(void)
{
    return 0;
}

arktcp_tls_t *arktcp_tls_connect(const arktcp_tls_cfg_t *cfg,
                                 const arktcp_tls_io_t *io)
{
    (void)cfg;
    (void)io;
    return NULL;
}

void arktcp_tls_close(arktcp_tls_t *t) { (void)t; }
int arktcp_tls_verified(arktcp_tls_t *t) { (void)t; return -1; }
int arktcp_tls_pending(arktcp_tls_t *t) { (void)t; return 0; }
int arktcp_tls_write(arktcp_tls_t *t, const void *buf, uint16_t len)
{
    (void)t; (void)buf; (void)len;
    return ARKTCP_ERR_CLSD;
}
int arktcp_tls_read(arktcp_tls_t *t, void *buf, uint16_t len)
{
    (void)t; (void)buf; (void)len;
    return ARKTCP_ERR_CLSD;
}
int arktcp_tls_write_all(arktcp_tls_t *t, const void *buf, uint16_t len,
                         uint32_t timeout_ms)
{
    (void)t; (void)buf; (void)len; (void)timeout_ms;
    return ARKTCP_ERR_CLSD;
}
int arktcp_tls_read_all(arktcp_tls_t *t, void *buf, uint16_t len,
                        uint32_t timeout_ms)
{
    (void)t; (void)buf; (void)len; (void)timeout_ms;
    return ARKTCP_ERR_CLSD;
}
arktcp_err_t arktcp_tls_io_socket(arktcp_sock_t fd, arktcp_tls_io_t *io)
{
    (void)fd; (void)io;
    return ARKTCP_ERR_VAL;
}
arktcp_tls_t *arktcp_tls_socket_connect(arktcp_sock_t fd,
                                        const arktcp_tls_cfg_t *cfg)
{
    (void)fd; (void)cfg;
    return NULL;
}

#endif /* ARKTCP_CFG_TLS */

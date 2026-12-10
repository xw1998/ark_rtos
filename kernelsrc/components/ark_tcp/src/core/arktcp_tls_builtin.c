/**
* @file arktcp_tls_builtin.c
* @brief 内置 TLS 1.2 / DTLS 1.2 客户端后端（PSK + AES-128-CCM）。
*
* 为什么内置 PSK 而不是证书套件：
*   - LwM2M / CoAPs 的生产部署默认使用 DTLS-PSK，航天与工业现场也普遍
*     使用预置密钥而非公共 PKI；证书链校验需要 RSA/ECDSA 大数运算与
*     X.509 解析，不适合塞进零依赖的协议栈内核；
*   - 需要证书模式时，注册 mbedTLS/wolfSSL 后端即可（接口完全相同）。
*
* 支持的密码套件（RFC 6655 + RFC 4279 + RFC 7251）：
*   - TLS_PSK_WITH_AES_128_CCM_8 (0xC0A8)，tag 8 字节，LwM2M 常用；
*   - TLS_PSK_WITH_AES_128_CCM   (0xC0A9)，tag 16 字节；
*   - TLS_ECDHE_ECDSA_WITH_AES_128_CCM_8 (0xC0AE)，证书模式（默认关闭）；
*   - TLS_ECDHE_ECDSA_WITH_AES_128_CCM   (0xC0AC)，证书模式（默认关闭）。
*
* 证书模式（arktcp_tls_builtin_set_cert(1)）走 ECDHE-P256 + 服务器证书链
* 校验（内置 X.509 + ECDSA 验签），证书与 CA 均支持从 flash 常量表注入。
*
* 已实现：记录层分段/重组、CCS、AEAD 加密记录、alert、close_notify、
* ClientHello(SNI/ALPN)、ServerHello、ServerKeyExchange(PSK hint)、
* ServerHelloDone、ClientKeyExchange、双向 Finished 校验、DTLS cookie
* 交换（HelloVerifyRequest）、DTLS epoch/sequence、握手重传、
* 部分读/部分写（适配单执行上下文事件驱动）。
*
* 明确未实现（记录在 docs/DEBTS.md）：RSA 证书套件、会话恢复与重协商、
* DTLS 握手消息分片重组（PSK/ECDSA 握手远小于 MTU，不会触发）、TLS 1.3。
*/
#include "arktcp_tls.h"
#include "arktcp_crypto.h"
#include "arktcp_cfg.h"
#include "arktcp_port.h"
#include "arktcp_util.h"
#include "arktcp_x509.h"

#if ARKTCP_CFG_TLS && ARKTCP_CFG_TLS_BUILTIN

#include <string.h>

/* ---------------------------------------------------------------- */
/* 常量与枚举                                                       */
/* ---------------------------------------------------------------- */
#define TLS_VERSION 0x0303u

#define TLS_REC_CCS   20u
#define TLS_REC_ALERT 21u
#define TLS_REC_HS    22u
#define TLS_REC_APP   23u

#define TLS_HS_CLIENT_HELLO  1u
#define TLS_HS_SERVER_HELLO  2u
#define TLS_HS_HELLO_VERIFY  3u
#define TLS_HS_CERTIFICATE   11u
#define TLS_HS_SERVER_KEY    12u
#define TLS_HS_SERVER_DONE   14u
#define TLS_HS_CLIENT_KEY    16u
#define TLS_HS_FINISHED      20u

#define TLS_ALERT_CLOSE_NOTIFY 0u
#define TLS_ALERT_FATAL        2u

#define TLS_SUITE_CCM_8 0xC0A8u
#define TLS_SUITE_CCM   0xC0A9u
#define TLS_SUITE_ECDHE_ECDSA_CCM_8 0xC0AEu
#define TLS_SUITE_ECDHE_ECDSA_CCM   0xC0ACu

/* 认证模式（由服务端选择的套件决定） */
#define TLS_AUTH_PSK   0u
#define TLS_AUTH_ECDSA 1u

/* named_curve：secp256r1 */
#define TLS_GROUP_SECP256R1 0x0017u
/* signature_algorithms：ecdsa_secp256r1_sha256 */
#define TLS_SIGALG_ECDSA_SHA256 0x0403u

enum {
    HS_IDLE = 0,
    HS_SEND_HELLO,
    HS_WAIT_SERVER,
    HS_SEND_FLIGHT,
    HS_WAIT_FINISHED,
    HS_DONE,
    HS_FAILED
};

/* ---------------------------------------------------------------- */
/* PSK 配置                                                         */
/* ---------------------------------------------------------------- */
static uint8_t g_psk[ARKTCP_CFG_TLS_PSK_MAX];
static uint16_t g_psk_len;
static char g_identity[ARKTCP_CFG_TLS_IDENTITY_MAX];

arktcp_err_t arktcp_tls_builtin_set_psk(const char *identity,
                                        const uint8_t *psk, uint16_t len)
{
    uint32_t n;

    if (len > ARKTCP_CFG_TLS_PSK_MAX || (psk == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    if (len == 0u) {
        memset(g_psk, 0, sizeof(g_psk));
        g_psk_len = 0u;
        g_identity[0] = '\0';
        return ARKTCP_ERR_OK;
    }
    if (identity != NULL) {
        n = (uint32_t)strlen(identity);
        if (n >= ARKTCP_CFG_TLS_IDENTITY_MAX) {
            return ARKTCP_ERR_VAL;
        }
        memcpy(g_identity, identity, n + 1u);
    } else {
        g_identity[0] = '\0';
    }
    memcpy(g_psk, psk, len);
    g_psk_len = len;
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 证书模式配置（进程级）                                            */
/* ---------------------------------------------------------------- */
static int g_cert_enabled;      /* 默认 0：保持既有 PSK-only 行为 */
static int64_t g_unix_time;     /* 0 = 未知，跳过有效期校验 */

arktcp_err_t arktcp_tls_builtin_set_cert(int enable)
{
#if ARKTCP_CFG_TLS_CERT
    g_cert_enabled = enable ? 1 : 0;
    return ARKTCP_ERR_OK;
#else
    (void)enable;
    return ARKTCP_ERR_VAL;
#endif
}

arktcp_err_t arktcp_tls_builtin_add_ca(const uint8_t *der, uint32_t len)
{
#if ARKTCP_CFG_TLS_CERT
    return arktcp_x509_add_ca(der, len) == 0 ? ARKTCP_ERR_OK : ARKTCP_ERR_VAL;
#else
    (void)der; (void)len;
    return ARKTCP_ERR_VAL;
#endif
}

void arktcp_tls_builtin_set_unix_time(int64_t sec)
{
    g_unix_time = sec;
}

/* ---------------------------------------------------------------- */
/* 会话结构                                                         */
/* ---------------------------------------------------------------- */
typedef struct tls_sess {
    arktcp_tls_io_t io;
    uint8_t in_use;
    uint8_t is_dtls;
    uint8_t state;
    uint8_t tag_len;
    uint8_t verified;
    uint8_t write_enc;          /* 已发送 CCS：写方向加密 */
    uint8_t read_enc;           /* 已收到 CCS：读方向加密 */
    uint8_t retries;
    uint32_t flight_ms;

    char host[ARKTCP_CFG_TLS_HOST_MAX];
    char alpn[ARKTCP_CFG_TLS_ALPN_MAX];

    uint8_t auth;               /* TLS_AUTH_PSK / TLS_AUTH_ECDSA */
    uint8_t verify_req;         /* 是否校验证书链（来自 cfg->verify） */
    uint8_t have_cert;
    uint16_t suite;

    uint8_t cookie[32];
    uint8_t cookie_len;

    /* 证书模式：本端临时 ECDHE 私钥/公钥点，对端证书公钥与临时公钥点 */
    uint8_t ec_priv[32];
    uint8_t ec_pub[65];
    uint8_t cert_pub[64];
    uint8_t peer_ec[65];

    uint8_t client_random[32];
    uint8_t server_random[32];
    uint8_t master[48];
    uint8_t key_c2s[16];
    uint8_t key_s2c[16];
    uint8_t iv_c2s[4];
    uint8_t iv_s2c[4];

    uint64_t seq_c2s;
    uint64_t seq_s2c;
    uint16_t epoch_c2s;
    uint16_t epoch_s2c;

    arktcp_sha256_t hs;
    uint16_t hs_seq_out;
    uint16_t hs_seq_in;

    uint8_t hs_rx[ARKTCP_CFG_TLS_HSBUF > 0 ? ARKTCP_CFG_TLS_HSBUF : 1];
    uint32_t hs_rx_len;

    uint8_t rx[ARKTCP_CFG_TLS_RXBUF];
    uint32_t rx_len;
    uint8_t pd[ARKTCP_CFG_TLS_RXBUF];
    uint32_t pd_len;
    uint32_t pd_off;
    uint8_t tx[ARKTCP_CFG_TLS_TXBUF];
    uint32_t tx_len;
    uint32_t tx_off;
    uint8_t flight[ARKTCP_CFG_TLS_TXBUF];
    uint32_t flight_len;
    uint8_t hello_built;        /* ClientHello 已构造并发入 flight */
    uint8_t flight_built;       /* 客户端飞行已构造并入 flight */
    uint8_t flight_queued;      /* 当前 flight 已拷入 tx（避免重复入队） */
} tls_sess_t;

struct arktcp_tls {
    tls_sess_t s;
};

static struct arktcp_tls g_pool[ARKTCP_CFG_TLS_MAX_SESSIONS];

/* ---------------------------------------------------------------- */
/* 工具                                                             */
/* ---------------------------------------------------------------- */
static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void put48(uint8_t *p, uint64_t v)
{
    p[0] = (uint8_t)(v >> 40);
    p[1] = (uint8_t)(v >> 32);
    p[2] = (uint8_t)(v >> 24);
    p[3] = (uint8_t)(v >> 16);
    p[4] = (uint8_t)(v >> 8);
    p[5] = (uint8_t)v;
}

static uint64_t get48(const uint8_t *p)
{
    return ((uint64_t)p[0] << 40) | ((uint64_t)p[1] << 32) |
           ((uint64_t)p[2] << 24) | ((uint64_t)p[3] << 16) |
           ((uint64_t)p[4] << 8) | (uint64_t)p[5];
}

static void put64(uint8_t *p, uint64_t v)
{
    put48(p, v >> 16);
    put16(&p[6], (uint16_t)v);
}

static void fill_random(uint8_t *p, uint32_t len)
{
    uint32_t i;

    for (i = 0; i < len; i += 4u) {
        uint32_t r = arktcp_rand();
        uint32_t n = (len - i) < 4u ? (len - i) : 4u;

        memcpy(&p[i], &r, n);
    }
}

/* 记录序号字节串：DTLS = epoch(2)||seq(6)，TLS = 8 字节 seq。 */
static void seq_bytes(const tls_sess_t *s, uint16_t epoch, uint64_t seq,
                      uint8_t out[8])
{
    if (s->is_dtls) {
        put16(&out[0], epoch);
        put48(&out[2], seq);
    } else {
        put64(out, seq);
    }
}

typedef struct {
    uint8_t *buf;
    uint32_t len;
    uint32_t cap;
} wbuf_t;

static int w_put(wbuf_t *w, const void *data, uint32_t len)
{
    if (len > w->cap - w->len) {
        return ARKTCP_ERR_MEM;
    }
    if (len > 0u) {
        memcpy(&w->buf[w->len], data, len);
        w->len += len;
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* 输出                                                             */
/* ---------------------------------------------------------------- */
static int out_flush(tls_sess_t *s)
{
    while (s->tx_off < s->tx_len) {
        int n = s->io.send(s->io.ctx, &s->tx[s->tx_off],
                           (uint16_t)(s->tx_len - s->tx_off));

        if (n > 0) {
            s->tx_off += (uint32_t)n;
            continue;
        }
        if (n == 0 || n == ARKTCP_ERR_WOULDBLOCK) {
            return ARKTCP_ERR_WOULDBLOCK;
        }
        s->state = HS_FAILED;
        return n < 0 ? n : ARKTCP_ERR_ABRT;
    }
    s->tx_len = 0u;
    s->tx_off = 0u;
    return 0;
}

/* 把当前 flight 入队（若尚未入队）并冲刷；重复调用不会重复发送。 */
static int flush_flight(tls_sess_t *s)
{
    int rc;

    if (!s->flight_queued) {
        if (s->flight_len == 0u || s->flight_len > sizeof(s->tx)) {
            return ARKTCP_ERR_BUF;
        }
        memcpy(s->tx, s->flight, s->flight_len);
        s->tx_len = s->flight_len;
        s->tx_off = 0u;
        s->flight_ms = arktcp_port_now_ms();
        s->flight_queued = 1u;
    }
    rc = out_flush(s);
    if (rc == 0) {
        s->flight_queued = 0u;      /* 已发完，允许下一飞行或 DTLS 重传 */
    }
    return rc;
}

/* 强制重发当前 flight（DTLS 重传 / HVR 后重发）。 */
static int send_flight(tls_sess_t *s)
{
    s->flight_queued = 0u;
    return flush_flight(s);
}

/* ---------------------------------------------------------------- */
/* transcript                                                       */
/* ---------------------------------------------------------------- */
static void hs_update(tls_sess_t *s, uint8_t type, uint16_t seq,
                      const uint8_t *body, uint32_t len)
{
    uint8_t hdr[12];
    uint32_t hl;

    hdr[0] = type;
    hdr[1] = (uint8_t)(len >> 16);
    hdr[2] = (uint8_t)(len >> 8);
    hdr[3] = (uint8_t)len;
    if (s->is_dtls) {
        put16(&hdr[4], seq);
        hdr[6] = 0u; hdr[7] = 0u; hdr[8] = 0u;
        hdr[9] = (uint8_t)(len >> 16);
        hdr[10] = (uint8_t)(len >> 8);
        hdr[11] = (uint8_t)len;
        hl = 12u;
    } else {
        hl = 4u;
    }
    arktcp_sha256_update(&s->hs, hdr, hl);
    if (len > 0u) {
        arktcp_sha256_update(&s->hs, body, len);
    }
}

static void hs_digest(const tls_sess_t *s, uint8_t out[32])
{
    arktcp_sha256_t tmp = s->hs;

    arktcp_sha256_final(&tmp, out);
}

/* ---------------------------------------------------------------- */
/* 记录构造                                                         */
/* ---------------------------------------------------------------- */
static uint32_t rec_hdr_len(const tls_sess_t *s)
{
    return s->is_dtls ? 13u : 5u;
}

/* 生成一条记录（明文或 AEAD），追加到 w。 */
static int emit_record(tls_sess_t *s, wbuf_t *w, uint8_t type,
                       const uint8_t *payload, uint32_t len, int enc)
{
    uint8_t hdr[13];
    uint8_t seqb[8];
    uint8_t aad[13];
    uint8_t nonce[12];
    uint32_t hl = rec_hdr_len(s);
    uint32_t body_len = enc ? (len + 8u + s->tag_len) : len;
    int rc;

    if (body_len > 0xFFFFu || hl + body_len > w->cap - w->len) {
        return ARKTCP_ERR_BUF;
    }
    hdr[0] = type;
    put16(&hdr[1], TLS_VERSION);
    if (s->is_dtls) {
        put16(&hdr[3], s->epoch_c2s);
        put48(&hdr[5], s->seq_c2s);
    }
    put16(&hdr[hl - 2u], (uint16_t)body_len);
    rc = w_put(w, hdr, hl);
    if (rc != 0) {
        return rc;
    }
    seq_bytes(s, s->epoch_c2s, s->seq_c2s, seqb);
    if (!enc) {
        rc = w_put(w, payload, len);
        if (rc == 0) {
            s->seq_c2s++;
        }
        return rc;
    }
    memcpy(nonce, s->iv_c2s, 4u);
    memcpy(&nonce[4], seqb, 8u);
    memcpy(&aad[0], seqb, 8u);
    aad[8] = type;
    put16(&aad[9], TLS_VERSION);
    put16(&aad[11], (uint16_t)len);
    rc = w_put(w, seqb, 8u);
    if (rc != 0) {
        return rc;
    }
    rc = arktcp_ccm_encrypt(s->key_c2s, 128u, nonce, aad, sizeof(aad),
                            payload, len, &w->buf[w->len], s->tag_len);
    if (rc != 0) {
        return ARKTCP_ERR_VAL;
    }
    w->len += len + s->tag_len;
    s->seq_c2s++;
    return 0;
}

/* ---------------------------------------------------------------- */
/* 握手消息构造                                                     */
/* ---------------------------------------------------------------- */
static int build_client_hello(tls_sess_t *s, uint8_t *body, uint32_t max,
                              uint32_t *body_len)
{
    uint32_t host_len = (uint32_t)strlen(s->host);
    uint32_t alpn_len = (uint32_t)strlen(s->alpn);
    uint32_t ext_off;
    uint32_t ext_total = 0u;
    uint32_t off = 0u;

    if (max < 160u) {
        return ARKTCP_ERR_BUF;
    }
    put16(&body[off], TLS_VERSION); off += 2u;
    fill_random(&body[off], 32u);
    memcpy(s->client_random, &body[off], 32u);
    off += 32u;
    body[off++] = 0u;
    if (s->is_dtls) {
        body[off++] = s->cookie_len;
        if (s->cookie_len > 0u) {
            memcpy(&body[off], s->cookie, s->cookie_len);
            off += s->cookie_len;
        }
    }
    {
        uint16_t suites[4];
        uint32_t ns = 0u;
        uint32_t i;

        if (g_cert_enabled) {
            suites[ns++] = TLS_SUITE_ECDHE_ECDSA_CCM_8;
            suites[ns++] = TLS_SUITE_ECDHE_ECDSA_CCM;
            if (g_psk_len > 0u) {
                suites[ns++] = TLS_SUITE_CCM_8;
                suites[ns++] = TLS_SUITE_CCM;
            }
            /* 生成临时 ECDHE 私钥（拒绝采样：0 < d < n） */
            {
                uint32_t tries = 0u;
                int ok = 0;

                while (tries < 32u && ok == 0) {
                    fill_random(s->ec_priv, 32u);
                    ok = (arktcp_p256_keypair(s->ec_priv, &s->ec_pub[1]) == 0);
                    tries++;
                }
                if (ok == 0) {
                    return ARKTCP_ERR_VAL;
                }
            }
            s->ec_pub[0] = 0x04u;
        } else {
            suites[ns++] = TLS_SUITE_CCM_8;
            suites[ns++] = TLS_SUITE_CCM;
        }
        if (off + 2u + ns * 2u > max) {
            return ARKTCP_ERR_BUF;
        }
        put16(&body[off], (uint16_t)(ns * 2u)); off += 2u;
        for (i = 0u; i < ns; i++) {
            put16(&body[off], suites[i]); off += 2u;
        }
    }
    body[off++] = 1u;
    body[off++] = 0u;

    ext_off = off;
    off += 2u;
    if (host_len > 0u) {
        if (off + 9u + host_len > max) {
            return ARKTCP_ERR_BUF;
        }
        put16(&body[off], 0u); off += 2u;
        put16(&body[off], (uint16_t)(host_len + 5u)); off += 2u;
        put16(&body[off], (uint16_t)(host_len + 3u)); off += 2u;
        body[off++] = 0u;
        put16(&body[off], (uint16_t)host_len); off += 2u;
        memcpy(&body[off], s->host, host_len); off += host_len;
        ext_total += host_len + 9u;
    }
    if (alpn_len > 0u) {
        if (off + 7u + alpn_len > max) {
            return ARKTCP_ERR_BUF;
        }
        put16(&body[off], 0x0010u); off += 2u;
        put16(&body[off], (uint16_t)(alpn_len + 3u)); off += 2u;
        put16(&body[off], (uint16_t)(alpn_len + 1u)); off += 2u;
        body[off++] = (uint8_t)alpn_len;
        memcpy(&body[off], s->alpn, alpn_len); off += alpn_len;
        ext_total += alpn_len + 7u;
    }
    if (g_cert_enabled) {
        /* supported_groups: secp256r1 */
        if (off + 8u > max) {
            return ARKTCP_ERR_BUF;
        }
        put16(&body[off], 0x000Au); off += 2u;
        put16(&body[off], 4u); off += 2u;
        put16(&body[off], 2u); off += 2u;
        put16(&body[off], TLS_GROUP_SECP256R1); off += 2u;
        ext_total += 8u;
        /* ec_point_formats: uncompressed */
        if (off + 6u > max) {
            return ARKTCP_ERR_BUF;
        }
        put16(&body[off], 0x000Bu); off += 2u;
        put16(&body[off], 2u); off += 2u;
        body[off++] = 1u;
        body[off++] = 0u;
        ext_total += 6u;
        /* signature_algorithms: ecdsa_secp256r1_sha256 */
        if (off + 8u > max) {
            return ARKTCP_ERR_BUF;
        }
        put16(&body[off], 0x000Du); off += 2u;
        put16(&body[off], 4u); off += 2u;
        put16(&body[off], 2u); off += 2u;
        put16(&body[off], TLS_SIGALG_ECDSA_SHA256); off += 2u;
        ext_total += 8u;
    }
    if (ext_total == 0u) {
        off = ext_off;
    } else {
        put16(&body[ext_off], (uint16_t)ext_total);
    }
    *body_len = off;
    return off > 250u ? ARKTCP_ERR_BUF : 0;
}

static int send_client_hello(tls_sess_t *s)
{
    uint8_t body[256];
    uint8_t msg[256 + 12];
    uint32_t body_len = 0u;
    uint32_t hl;
    uint32_t mlen;
    wbuf_t w;
    int rc;

    if (!s->hello_built) {
        rc = build_client_hello(s, body, sizeof(body), &body_len);
        if (rc != 0) {
            return rc;
        }
        arktcp_sha256_init(&s->hs);
        s->hs_seq_out = 0u;
        s->hs_seq_in = 0u;
        s->epoch_c2s = 0u;
        s->seq_c2s = 0u;
        hs_update(s, TLS_HS_CLIENT_HELLO, s->hs_seq_out++, body, body_len);

        hl = s->is_dtls ? 12u : 4u;
        mlen = hl + body_len;
        if (mlen > sizeof(msg)) {
            return ARKTCP_ERR_BUF;
        }
        msg[0] = TLS_HS_CLIENT_HELLO;
        msg[1] = (uint8_t)(body_len >> 16);
        msg[2] = (uint8_t)(body_len >> 8);
        msg[3] = (uint8_t)body_len;
        if (s->is_dtls) {
            put16(&msg[4], (uint16_t)(s->hs_seq_out - 1u));
            msg[6] = 0u; msg[7] = 0u; msg[8] = 0u;
            msg[9] = (uint8_t)(body_len >> 16);
            msg[10] = (uint8_t)(body_len >> 8);
            msg[11] = (uint8_t)body_len;
        }
        memcpy(&msg[hl], body, body_len);

        w.buf = s->flight;
        w.len = 0u;
        w.cap = sizeof(s->flight);
        rc = emit_record(s, &w, TLS_REC_HS, msg, mlen, 0);
        if (rc != 0) {
            return rc;
        }
        s->flight_len = w.len;
        s->hello_built = 1u;
        s->flight_queued = 0u;
    }
    return flush_flight(s);
}

static int send_client_flight(tls_sess_t *s)
{
    uint8_t pre[2 + ARKTCP_CFG_TLS_PSK_MAX + 2 + ARKTCP_CFG_TLS_PSK_MAX];
    uint8_t body[2 + 65];
    uint8_t kb[40];
    uint8_t seed[64];
    uint8_t hash[32];
    uint8_t verify[12];
    uint8_t ccs = 1u;
    uint8_t msg[96];
    uint32_t id_len = (uint32_t)strlen(g_identity);
    uint32_t hl = s->is_dtls ? 12u : 4u;
    uint32_t body_len;
    uint32_t pre_len;
    uint32_t mlen;
    wbuf_t w;
    int rc;

    if (s->flight_built) {
        return flush_flight(s);     /* 已构造，仅继续冲刷，避免重复入队/重算 */
    }

    if (s->auth == TLS_AUTH_PSK) {
        if (g_psk_len == 0u) {
            return ARKTCP_ERR_VAL;          /* 未配置 PSK */
        }
        if (id_len > ARKTCP_CFG_TLS_IDENTITY_MAX) {
            return ARKTCP_ERR_BUF;
        }
        body_len = 2u + id_len;
        put16(body, (uint16_t)id_len);
        if (id_len > 0u) {
            memcpy(&body[2], g_identity, id_len);
        }
        pre_len = 2u + g_psk_len + 2u + g_psk_len;
        put16(&pre[0], g_psk_len);
        memset(&pre[2], 0, g_psk_len);
        put16(&pre[2 + g_psk_len], g_psk_len);
        memcpy(&pre[4 + g_psk_len], g_psk, g_psk_len);
    } else {
        /* ECDHE：premaster = ECDH 共享点 X 坐标（32 字节） */
        if (s->peer_ec[0] != 0x04u) {
            return ARKTCP_ERR_VAL;
        }
        if (arktcp_p256_ecdh(s->ec_priv, &s->peer_ec[1], pre) != 0) {
            return ARKTCP_ERR_VAL;
        }
        pre_len = 32u;
        body_len = 1u + 65u;
        body[0] = 65u;
        memcpy(&body[1], s->ec_pub, 65u);
    }

    memcpy(seed, s->client_random, 32u);
    memcpy(&seed[32], s->server_random, 32u);
    if (arktcp_tls_prf_sha256(pre, pre_len, "master secret", seed, 64u,
                              s->master, 48u) != 0) {
        return ARKTCP_ERR_VAL;
    }
    memset(pre, 0, sizeof(pre));

    memcpy(seed, s->server_random, 32u);
    memcpy(&seed[32], s->client_random, 32u);
    if (arktcp_tls_prf_sha256(s->master, 48u, "key expansion", seed, 64u,
                              kb, sizeof(kb)) != 0) {
        return ARKTCP_ERR_VAL;
    }
    memcpy(s->key_c2s, &kb[0], 16u);
    memcpy(s->key_s2c, &kb[16], 16u);
    memcpy(s->iv_c2s, &kb[32], 4u);
    memcpy(s->iv_s2c, &kb[36], 4u);
    memset(kb, 0, sizeof(kb));

    w.buf = s->flight;
    w.len = 0u;
    w.cap = sizeof(s->flight);

    /* 1) ClientKeyExchange（明文记录，含 handshake 头） */
    hl = s->is_dtls ? 12u : 4u;
    mlen = hl + body_len;
    msg[0] = TLS_HS_CLIENT_KEY;
    msg[1] = (uint8_t)(body_len >> 16);
    msg[2] = (uint8_t)(body_len >> 8);
    msg[3] = (uint8_t)body_len;
    if (s->is_dtls) {
        put16(&msg[4], s->hs_seq_out);
        msg[6] = 0u; msg[7] = 0u; msg[8] = 0u;
        msg[9] = (uint8_t)(body_len >> 16);
        msg[10] = (uint8_t)(body_len >> 8);
        msg[11] = (uint8_t)body_len;
    }
    memcpy(&msg[hl], body, body_len);
    memset(body, 0, sizeof(body));
    hs_update(s, TLS_HS_CLIENT_KEY, s->hs_seq_out++, &msg[hl], body_len);
    rc = emit_record(s, &w, TLS_REC_HS, msg, mlen, 0);
    if (rc != 0) {
        return rc;
    }

    /* 2) CCS，随后记录加密 */
    rc = emit_record(s, &w, TLS_REC_CCS, &ccs, 1u, 0);
    if (rc != 0) {
        return rc;
    }
    s->write_enc = 1u;
    s->epoch_c2s = 1u;
    s->seq_c2s = 0u;

    /* 3) Finished */
    hs_digest(s, hash);
    if (arktcp_tls_prf_sha256(s->master, 48u, "client finished", hash, 32u,
                              verify, 12u) != 0) {
        return ARKTCP_ERR_VAL;
    }
    msg[0] = TLS_HS_FINISHED;
    msg[1] = 0u;
    msg[2] = 0u;
    msg[3] = 12u;
    if (s->is_dtls) {
        put16(&msg[4], s->hs_seq_out);
        msg[6] = 0u; msg[7] = 0u; msg[8] = 0u;
        msg[9] = 0u; msg[10] = 0u; msg[11] = 12u;
        memcpy(&msg[12], verify, 12u);
        mlen = 24u;
    } else {
        memcpy(&msg[4], verify, 12u);
        mlen = 16u;
    }
    hs_update(s, TLS_HS_FINISHED, s->hs_seq_out++, verify, 12u);
    rc = emit_record(s, &w, TLS_REC_HS, msg, mlen, 1);
    if (rc != 0) {
        return rc;
    }
    s->flight_len = w.len;
    s->flight_built = 1u;
    s->flight_queued = 0u;
    return flush_flight(s);
}

/* ---------------------------------------------------------------- */
/* 收到握手消息                                                     */
/* ---------------------------------------------------------------- */
static int on_server_hello(tls_sess_t *s, const uint8_t *body, uint32_t len)
{
    uint32_t off = 0u;
    uint16_t suite;

    if (len < 38u) {
        return ARKTCP_ERR_BUF;
    }
    if (get16(&body[off]) != TLS_VERSION) {
        return ARKTCP_ERR_VAL;
    }
    off += 2u;
    memcpy(s->server_random, &body[off], 32u);
    off += 32u;
    if (off >= len) {
        return ARKTCP_ERR_BUF;
    }
    off += 1u + (uint32_t)body[off];
    if (off + 3u > len) {
        return ARKTCP_ERR_BUF;
    }
    suite = get16(&body[off]);
    s->suite = suite;
    switch (suite) {
    case TLS_SUITE_CCM_8:
        s->tag_len = 8u;
        s->auth = TLS_AUTH_PSK;
        break;
    case TLS_SUITE_CCM:
        s->tag_len = 16u;
        s->auth = TLS_AUTH_PSK;
        break;
    case TLS_SUITE_ECDHE_ECDSA_CCM_8:
        if (g_cert_enabled == 0) {
            return ARKTCP_ERR_VAL;
        }
        s->tag_len = 8u;
        s->auth = TLS_AUTH_ECDSA;
        break;
    case TLS_SUITE_ECDHE_ECDSA_CCM:
        if (g_cert_enabled == 0) {
            return ARKTCP_ERR_VAL;
        }
        s->tag_len = 16u;
        s->auth = TLS_AUTH_ECDSA;
        break;
    default:
        return ARKTCP_ERR_VAL;
    }
    hs_update(s, TLS_HS_SERVER_HELLO, s->hs_seq_in++, body, len);
    return 0;
}

static int on_handshake_msg(tls_sess_t *s, uint8_t type,
                            const uint8_t *body, uint32_t len)
{
    switch (type) {
    case TLS_HS_HELLO_VERIFY:
        if (!s->is_dtls || len < 3u) {
            return ARKTCP_ERR_BUF;
        }
        if ((uint32_t)body[2] > sizeof(s->cookie) ||
            3u + (uint32_t)body[2] > len) {
            return ARKTCP_ERR_BUF;
        }
        s->cookie_len = body[2];
        if (s->cookie_len > 0u) {
            memcpy(s->cookie, &body[3], s->cookie_len);
        }
        s->state = HS_SEND_HELLO;
        s->retries = 0u;
        s->hello_built = 0u;        /* 带 cookie 重建 ClientHello */
        s->flight_queued = 0u;
        return 0;
    case TLS_HS_SERVER_HELLO:
        return on_server_hello(s, body, len);
    case TLS_HS_CERTIFICATE: {
        hs_update(s, type, s->hs_seq_in++, body, len);
        if (s->auth != TLS_AUTH_ECDSA) {
            return 0;                   /* PSK 模式忽略证书（不应出现） */
        }
        if (len < 6u) {
            return ARKTCP_ERR_BUF;
        }
        {
            uint32_t list = ((uint32_t)body[0] << 16) |
                            ((uint32_t)body[1] << 8) | body[2];
            uint32_t clen = ((uint32_t)body[3] << 16) |
                            ((uint32_t)body[4] << 8) | body[5];

            if (3u + list > len || 6u + clen > len) {
                return ARKTCP_ERR_BUF;
            }
#if ARKTCP_CFG_TLS_CERT
            {
                arktcp_x509_cert_t c;
                int64_t now = g_unix_time;

                if (arktcp_x509_parse(&body[6], clen, &c) != 0) {
                    return ARKTCP_ERR_VAL;
                }
                if (s->verify_req) {
                    if (arktcp_x509_verify_chain(&body[6], clen,
                                                 s->host[0] != '\0' ? s->host : NULL,
                                                 now) != 1) {
                        return ARKTCP_ERR_ABRT;
                    }
                }
                memcpy(s->cert_pub, c.pub, 64u);
                s->have_cert = 1u;
            }
#else
            (void)list;
            (void)clen;
            return ARKTCP_ERR_VAL;
#endif
        }
        return 0;
    }
    case TLS_HS_SERVER_KEY: {
        hs_update(s, type, s->hs_seq_in++, body, len);
        if (s->auth != TLS_AUTH_ECDSA) {
            return 0;                   /* PSK identity hint：无需处理 */
        }
        if (!s->have_cert) {
            return ARKTCP_ERR_VAL;      /* 缺证书的 ECDSA 握手非法 */
        }
        if (len < 5u + 65u + 4u || body[0] != 3u ||
            get16(&body[1]) != TLS_GROUP_SECP256R1 || body[3] != 65u) {
            return ARKTCP_ERR_VAL;
        }
        {
            uint32_t plen = 4u + 65u;   /* curve_type|named_curve|len|point */
            uint16_t sl;
            uint8_t dg[32];
            arktcp_sha256_t sh;

            if (get16(&body[plen]) != TLS_SIGALG_ECDSA_SHA256) {
                return ARKTCP_ERR_VAL;  /* 只支持 ecdsa_secp256r1_sha256 */
            }
            sl = get16(&body[plen + 2u]);
            if ((uint32_t)sl > len - plen - 4u || sl == 0u) {
                return ARKTCP_ERR_BUF;
            }
            memcpy(s->peer_ec, &body[4], 65u);
            /* 签名覆盖 client_random || server_random || ServerECDHParams */
            arktcp_sha256_init(&sh);
            arktcp_sha256_update(&sh, s->client_random, 32u);
            arktcp_sha256_update(&sh, s->server_random, 32u);
            arktcp_sha256_update(&sh, body, plen);
            arktcp_sha256_final(&sh, dg);
            if (arktcp_p256_ecdsa_verify(s->cert_pub, dg,
                                         &body[plen + 4u], sl) != 1) {
                return ARKTCP_ERR_ABRT;     /* 临时公钥被篡改 */
            }
        }
        return 0;
    }
    case TLS_HS_SERVER_DONE:
        hs_update(s, type, s->hs_seq_in++, body, len);
        s->state = HS_SEND_FLIGHT;
        return 0;
    case TLS_HS_FINISHED: {
        uint8_t hash[32];
        uint8_t want[12];

        if (len != 12u || s->state != HS_WAIT_FINISHED) {
            return ARKTCP_ERR_VAL;
        }
        hs_digest(s, hash);
        if (arktcp_tls_prf_sha256(s->master, 48u, "server finished", hash, 32u,
                                  want, 12u) != 0) {
            return ARKTCP_ERR_VAL;
        }
        if (arktcp_mem_equal_ct(want, body, 12u) != 1) {
            return ARKTCP_ERR_VAL;
        }
        hs_update(s, type, s->hs_seq_in++, body, len);
        s->state = HS_DONE;
        s->verified = 1u;
        return 0;
    }
    default:
        /* 握手完成后服务端可能追加 NewSessionTicket 等消息：忽略 */
        return s->state == HS_DONE ? 0 : ARKTCP_ERR_VAL;
    }
}

/* ---------------------------------------------------------------- */
/* 记录处理                                                         */
/* ---------------------------------------------------------------- */
static int on_alert(tls_sess_t *s, const uint8_t *p, uint32_t len)
{
    (void)s;
    if (len >= 2u && p[1] == TLS_ALERT_CLOSE_NOTIFY) {
        return ARKTCP_ERR_CLSD;
    }
    if (len >= 2u && p[0] == TLS_ALERT_FATAL) {
        return ARKTCP_ERR_ABRT;
    }
    return 0;
}

static int on_app_data(tls_sess_t *s, const uint8_t *p, uint32_t len)
{
    if (s->state != HS_DONE) {
        return ARKTCP_ERR_VAL;
    }
    if (s->pd_off > 0u) {
        memmove(s->pd, &s->pd[s->pd_off], s->pd_len - s->pd_off);
        s->pd_len -= s->pd_off;
        s->pd_off = 0u;
    }
    if (len > sizeof(s->pd) - s->pd_len) {
        return 1;                       /* 需要调用方先取走数据 */
    }
    if (len > 0u) {
        memcpy(&s->pd[s->pd_len], p, len);
        s->pd_len += len;
    }
    return 0;
}

/* 把记录中的握手字节喂入重组缓冲，按完整消息逐个分发。
 * TLS 允许一条握手消息跨多条记录；DTLS 不支持分片（frag_off/frag_len 必须完整）。 */
static int hs_feed(tls_sess_t *s, const uint8_t *p, uint32_t len)
{
    uint32_t hl = s->is_dtls ? 12u : 4u;

    if (len > sizeof(s->hs_rx) - s->hs_rx_len) {
        return ARKTCP_ERR_BUF;
    }
    if (len > 0u) {
        memcpy(&s->hs_rx[s->hs_rx_len], p, len);
        s->hs_rx_len += len;
    }
    for (;;) {
        uint32_t mlen;
        int rc;

        if (s->hs_rx_len < hl) {
            return 0;
        }
        mlen = ((uint32_t)s->hs_rx[1] << 16) |
               ((uint32_t)s->hs_rx[2] << 8) | s->hs_rx[3];
        if (s->is_dtls) {
            uint32_t frag_off = ((uint32_t)s->hs_rx[6] << 16) |
                                ((uint32_t)s->hs_rx[7] << 8) | s->hs_rx[8];
            uint32_t frag_len = ((uint32_t)s->hs_rx[9] << 16) |
                                ((uint32_t)s->hs_rx[10] << 8) | s->hs_rx[11];

            if (frag_off != 0u || frag_len != mlen) {
                return ARKTCP_ERR_VAL;      /* 不支持 DTLS 握手分片 */
            }
        }
        if (mlen > sizeof(s->hs_rx) - hl) {
            return ARKTCP_ERR_BUF;
        }
        if (s->hs_rx_len < hl + mlen) {
            return 0;                       /* 还需后续记录 */
        }
        rc = on_handshake_msg(s, s->hs_rx[0], &s->hs_rx[hl], mlen);
        if (rc != 0) {
            return rc;
        }
        memmove(s->hs_rx, &s->hs_rx[hl + mlen], s->hs_rx_len - hl - mlen);
        s->hs_rx_len -= hl + mlen;
    }
}

/* 处理一条完整记录。返回 0 继续，1 需要先排空应用数据，<0 失败。 */
static int on_record(tls_sess_t *s, uint8_t type, uint16_t epoch,
                     uint64_t seq, const uint8_t *payload, uint32_t len)
{
    uint8_t *plain;
    const uint8_t *p = payload;
    uint32_t plen = len;
    int enc = s->read_enc && type != TLS_REC_CCS;

    if (s->is_dtls && type != TLS_REC_CCS && epoch != s->epoch_s2c) {
        return ARKTCP_ERR_VAL;
    }
    if (enc) {
        uint8_t aad[13];
        uint8_t nonce[12];
        uint8_t seqb[8];
        uint32_t plain_len;

        if (len < 8u + s->tag_len) {
            return ARKTCP_ERR_BUF;
        }
        plain_len = len - 8u - s->tag_len;
        /* 就地解密：密文区在 rx 缓冲内可写，避免额外栈/静态缓冲 */
        plain = (uint8_t *)&payload[8];
        seq_bytes(s, epoch, seq, seqb);
        if (arktcp_mem_equal_ct(seqb, payload, 8u) != 1) {
            return ARKTCP_ERR_VAL;      /* 显式 nonce 与记录序号不符 */
        }
        memcpy(nonce, s->iv_s2c, 4u);
        memcpy(&nonce[4], seqb, 8u);
        memcpy(&aad[0], seqb, 8u);
        aad[8] = type;
        put16(&aad[9], TLS_VERSION);
        put16(&aad[11], (uint16_t)plain_len);
        if (arktcp_ccm_open(s->key_s2c, 128u, nonce, aad, sizeof(aad),
                            &payload[8], plain_len + s->tag_len, s->tag_len,
                            plain) != 0) {
            return ARKTCP_ERR_VAL;
        }
        p = plain;
        plen = plain_len;
        if (!s->is_dtls) {
            s->seq_s2c++;
        }
    }

    switch (type) {
    case TLS_REC_CCS:
        if (plen != 1u || p[0] != 1u) {
            return ARKTCP_ERR_VAL;
        }
        s->read_enc = 1u;
        s->epoch_s2c = 1u;
        s->seq_s2c = 0u;
        return 0;
    case TLS_REC_ALERT:
        return on_alert(s, p, plen);
    case TLS_REC_HS:
        return hs_feed(s, p, plen);
    case TLS_REC_APP:
        return on_app_data(s, p, plen);
    default:
        return ARKTCP_ERR_VAL;
    }
}

/* 解析 rx 中所有完整记录。返回 1 有进展，0 需要更多数据，<0 失败。 */
static int pump(tls_sess_t *s)
{
    int progressed = 0;

    for (;;) {
        uint32_t hl = rec_hdr_len(s);
        uint32_t len;
        uint8_t type;
        uint16_t epoch = 0u;
        uint64_t seq = 0u;
        int rc;

        if (s->rx_len < hl) {
            return progressed;
        }
        type = s->rx[0];
        len = get16(&s->rx[hl - 2u]);
        if (s->is_dtls) {
            epoch = get16(&s->rx[3]);
            seq = get48(&s->rx[5]);
        } else {
            seq = s->seq_s2c;
        }
        if (s->rx_len < hl + len) {
            return progressed;
        }
        rc = on_record(s, type, epoch, seq, &s->rx[hl], len);
        if (rc < 0) {
            return rc;
        }
        if (rc == 1) {
            return 1;                   /* 应用数据满，先排空 */
        }
        memmove(s->rx, &s->rx[hl + len], s->rx_len - hl - len);
        s->rx_len -= hl + len;
        progressed = 1;
    }
}

/* 从底层读更多字节。返回 1 有数据，0 暂不可读，<0 错误/关闭。 */
static int fill(tls_sess_t *s)
{
    int n;

    if (s->rx_len == sizeof(s->rx)) {
        return ARKTCP_ERR_BUF;
    }
    n = s->io.recv(s->io.ctx, &s->rx[s->rx_len],
                   (uint16_t)(sizeof(s->rx) - s->rx_len));
    if (n > 0) {
        s->rx_len += (uint32_t)n;
        return 1;
    }
    if (n == 0) {
        return ARKTCP_ERR_CLSD;
    }
    if (n == ARKTCP_ERR_WOULDBLOCK || n == ARKTCP_ERR_INPROGRESS) {
        return 0;
    }
    return n;
}

static int retransmit_due(tls_sess_t *s)
{
    if (!s->is_dtls || s->flight_len == 0u) {
        return 0;
    }
    if (s->retries >= ARKTCP_CFG_TLS_MAX_RETRANSMIT) {
        return 0;
    }
    return (int32_t)(arktcp_port_now_ms() - s->flight_ms) >=
           (int32_t)ARKTCP_CFG_TLS_RETRANSMIT_MS ? 1 : 0;
}

/* ---------------------------------------------------------------- */
/* 后端接口                                                         */
/* ---------------------------------------------------------------- */
static arktcp_tls_t *b_create(const arktcp_tls_cfg_t *cfg,
                              const arktcp_tls_io_t *io, void *arg)
{
    uint32_t i;
    tls_sess_t *s = NULL;
    uint32_t n;

    (void)arg;
    for (i = 0u; i < ARKTCP_CFG_TLS_MAX_SESSIONS; i++) {
        if (!g_pool[i].s.in_use) {
            s = &g_pool[i].s;
            break;
        }
    }
    if (s == NULL) {
        return NULL;
    }
    memset(s, 0, sizeof(*s));
    s->in_use = 1u;
    s->io = *io;
    s->is_dtls = cfg->datagram ? 1u : 0u;
    s->state = HS_IDLE;
    s->tag_len = 8u;
    s->host[0] = '\0';
    s->alpn[0] = '\0';
    if (cfg->host != NULL) {
        n = (uint32_t)strlen(cfg->host);
        if (n >= ARKTCP_CFG_TLS_HOST_MAX) {
            s->in_use = 0u;
            return NULL;
        }
        memcpy(s->host, cfg->host, n + 1u);
    }
    if (cfg->alpn != NULL) {
        n = (uint32_t)strlen(cfg->alpn);
        if (n >= ARKTCP_CFG_TLS_ALPN_MAX) {
            s->in_use = 0u;
            return NULL;
        }
        memcpy(s->alpn, cfg->alpn, n + 1u);
    }
    s->verify_req = cfg->verify ? 1u : 0u;
    s->auth = TLS_AUTH_PSK;
    s->hs_rx_len = 0u;
    s->state = HS_SEND_HELLO;
    s->rx_len = 0u;
    s->pd_len = 0u;
    s->pd_off = 0u;
    s->tx_len = 0u;
    s->tx_off = 0u;
    return (arktcp_tls_t *)&g_pool[i];
}

static arktcp_err_t b_handshake(arktcp_tls_t *t)
{
    tls_sess_t *s = &t->s;
    int guard = 0;

    if (s->state == HS_DONE) {
        return ARKTCP_ERR_OK;
    }
    if (s->state == HS_FAILED) {
        return ARKTCP_ERR_ABRT;
    }
    while (guard++ < 64) {
        int rc;

        if (s->state == HS_SEND_HELLO) {
            rc = send_client_hello(s);
            if (rc == ARKTCP_ERR_WOULDBLOCK) {
                return ARKTCP_ERR_WOULDBLOCK;   /* 下次继续冲刷 */
            }
            if (rc != 0) {
                s->state = HS_FAILED;
                return (arktcp_err_t)rc;
            }
            s->state = HS_WAIT_SERVER;
            continue;
        }
        if (s->state == HS_SEND_FLIGHT) {
            rc = send_client_flight(s);
            if (rc == ARKTCP_ERR_WOULDBLOCK) {
                return ARKTCP_ERR_WOULDBLOCK;
            }
            if (rc != 0) {
                s->state = HS_FAILED;
                return (arktcp_err_t)rc;
            }
            s->state = HS_WAIT_FINISHED;
            continue;
        }
        rc = pump(s);
        if (rc < 0) {
            s->state = HS_FAILED;
            return (arktcp_err_t)rc;
        }
        if (s->state == HS_DONE) {
            return ARKTCP_ERR_OK;
        }
        if (rc > 0) {
            continue;
        }
        rc = fill(s);
        if (rc < 0) {
            s->state = HS_FAILED;
            return (arktcp_err_t)rc;
        }
        if (rc > 0) {
            continue;
        }
        if (retransmit_due(s)) {
            s->retries++;
            (void)send_flight(s);
            continue;
        }
        return ARKTCP_ERR_WOULDBLOCK;
    }
    return ARKTCP_ERR_WOULDBLOCK;
}

static int b_write(arktcp_tls_t *t, const uint8_t *buf, uint16_t len)
{
    tls_sess_t *s = &t->s;
    uint16_t chunk;
    uint32_t max_plain;
    wbuf_t w;
    int rc;

    if (s->state != HS_DONE) {
        return ARKTCP_ERR_CLSD;
    }
    rc = out_flush(s);
    if (rc == ARKTCP_ERR_WOULDBLOCK) {
        return ARKTCP_ERR_WOULDBLOCK;
    }
    if (rc != 0) {
        return rc;
    }
    if (len == 0u) {
        return 0;
    }
    max_plain = sizeof(s->tx) - rec_hdr_len(s) - 8u - s->tag_len;
    if (max_plain > 1024u) {
        max_plain = 1024u;
    }
    chunk = len > max_plain ? (uint16_t)max_plain : len;
    w.buf = s->tx;
    w.len = 0u;
    w.cap = sizeof(s->tx);
    rc = emit_record(s, &w, TLS_REC_APP, buf, chunk, 1);
    if (rc != 0) {
        return rc;
    }
    s->tx_len = w.len;
    s->tx_off = 0u;
    rc = out_flush(s);
    if (rc == ARKTCP_ERR_WOULDBLOCK) {
        return (int)chunk;              /* 已接收，稍后由后续调用冲刷 */
    }
    if (rc != 0) {
        return rc;
    }
    return (int)chunk;
}

static int b_read(arktcp_tls_t *t, uint8_t *buf, uint16_t len)
{
    tls_sess_t *s = &t->s;
    int rc;
    uint32_t n;

    if (s->state == HS_FAILED) {
        return ARKTCP_ERR_ABRT;
    }
    if (s->state != HS_DONE) {
        return ARKTCP_ERR_CLSD;
    }
    if (s->pd_off < s->pd_len) {
        n = s->pd_len - s->pd_off;
        if (n > len) {
            n = len;
        }
        memcpy(buf, &s->pd[s->pd_off], n);
        s->pd_off += n;
        if (s->pd_off == s->pd_len) {
            s->pd_off = 0u;
            s->pd_len = 0u;
        }
        return (int)n;
    }
    rc = pump(s);
    if (rc < 0) {
        return rc;
    }
    if (s->pd_off < s->pd_len) {
        return b_read(t, buf, len);
    }
    rc = fill(s);
    if (rc < 0) {
        return rc;
    }
    if (rc == 0) {
        return ARKTCP_ERR_WOULDBLOCK;
    }
    rc = pump(s);
    if (rc < 0) {
        return rc;
    }
    if (s->pd_off < s->pd_len) {
        return b_read(t, buf, len);
    }
    return ARKTCP_ERR_WOULDBLOCK;
}

static int b_pending(arktcp_tls_t *t)
{
    tls_sess_t *s = &t->s;

    return (int)(s->pd_len - s->pd_off);
}

static int b_verify(arktcp_tls_t *t)
{
    return t->s.verified ? 1 : 0;
}

static void b_close(arktcp_tls_t *t)
{
    tls_sess_t *s = &t->s;

    if (s->state == HS_DONE) {
        static const uint8_t close_alert[2] = { 1u, TLS_ALERT_CLOSE_NOTIFY };
        wbuf_t w;

        w.buf = s->tx;
        w.len = 0u;
        w.cap = sizeof(s->tx);
        if (emit_record(s, &w, TLS_REC_ALERT, close_alert, 2u, 1) == 0) {
            s->tx_len = w.len;
            s->tx_off = 0u;
            (void)out_flush(s);
        }
    }
    memset(s, 0, sizeof(*s));
}

static const arktcp_tls_backend_t g_builtin_ops = {
    b_create,
    b_handshake,
    b_write,
    b_read,
    b_pending,
    b_verify,
    b_close
};

arktcp_err_t arktcp_tls_builtin_install(void)
{
    /* 幂等且可覆盖：应用先装内置后端、之后又注册自定义后端也是允许的。 */
    if (arktcp_tls_set_ops(&g_builtin_ops, NULL) != ARKTCP_ERR_OK) {
        return ARKTCP_ERR_VAL;
    }
    return ARKTCP_ERR_OK;
}

#else /* !(ARKTCP_CFG_TLS && ARKTCP_CFG_TLS_BUILTIN) */

arktcp_err_t arktcp_tls_builtin_set_psk(const char *identity,
                                        const uint8_t *psk, uint16_t len)
{
    (void)identity; (void)psk; (void)len;
    return ARKTCP_ERR_VAL;
}

arktcp_err_t arktcp_tls_builtin_set_cert(int enable)
{
    (void)enable;
    return ARKTCP_ERR_VAL;
}

arktcp_err_t arktcp_tls_builtin_add_ca(const uint8_t *der, uint32_t len)
{
    (void)der; (void)len;
    return ARKTCP_ERR_VAL;
}

void arktcp_tls_builtin_set_unix_time(int64_t sec)
{
    (void)sec;
}

arktcp_err_t arktcp_tls_builtin_install(void)
{
    return ARKTCP_ERR_VAL;
}

#endif

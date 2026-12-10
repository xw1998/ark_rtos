/**
* @file arktcp_ppp.c
* @brief PPP 拨号客户端实现（RFC 1661/1662、PAP/CHAP-MD5、IPCP、IPv6CP）。
*
* 设计要点：
*   - 字节流输入 `arktcp_ppp_input()`，HDLC 解帧状态机在内部；
*   - 输出经应用提供的 uart->write 回调，按小片冲刷，不使用大缓冲；
*   - 全部状态与缓冲静态分配，无 malloc、无浮点；
*   - 与内核无关：IP 报文直接交给 `arktcp_ip4_input/arktcp_ip6_input`。
*/
#include "arktcp_priv.h"
#include "arktcp_ppp.h"
#include "arktcp_ip4.h"
#include "arktcp_ip6.h"

#include <string.h>

#if ARKTCP_CFG_PPP

#ifndef ARKTCP_CFG_PPP_MTU
#define ARKTCP_CFG_PPP_MTU 1500
#endif
#ifndef ARKTCP_CFG_PPP_RX_BUF
#define ARKTCP_CFG_PPP_RX_BUF 1600
#endif
#ifndef ARKTCP_CFG_PPP_RETRY
#define ARKTCP_CFG_PPP_RETRY 10
#endif
#ifndef ARKTCP_CFG_PPP_RESTART_MS
#define ARKTCP_CFG_PPP_RESTART_MS 3000u
#endif
#ifndef ARKTCP_CFG_PPP_ECHO_MS
#define ARKTCP_CFG_PPP_ECHO_MS 30000u
#endif
#ifndef ARKTCP_CFG_PPP_ECHO_FAIL
#define ARKTCP_CFG_PPP_ECHO_FAIL 5
#endif
#ifndef ARKTCP_CFG_PPP_CHAP
#define ARKTCP_CFG_PPP_CHAP 1
#endif

/* ---------------- 协议常量 ---------------- */
#define PPP_ADDR        0xFFu
#define PPP_CTRL        0x03u
#define PPP_FLAG        0x7Eu
#define PPP_ESC         0x7Du
#define PPP_ESC_XOR     0x20u

#define PPP_PROTO_IP    0x0021u
#define PPP_PROTO_IPV6  0x0057u
#define PPP_PROTO_IPCP  0x8021u
#define PPP_PROTO_IPV6CP 0x8057u
#define PPP_PROTO_LCP   0xC021u
#define PPP_PROTO_PAP   0xC023u
#define PPP_PROTO_CHAP  0xC223u

/* LCP/IPCP 代码 */
#define PPP_CONF_REQ 1u
#define PPP_CONF_ACK 2u
#define PPP_CONF_NAK 3u
#define PPP_CONF_REJ 4u
#define PPP_TERM_REQ 5u
#define PPP_TERM_ACK 6u
#define PPP_CODE_REJ 7u
#define PPP_PROTO_REJ 8u
#define PPP_ECHO_REQ 9u
#define PPP_ECHO_REP 10u

/* LCP 选项 */
#define LCP_OPT_MRU     1u
#define LCP_OPT_ACCM    2u
#define LCP_OPT_AUTH    3u
#define LCP_OPT_MAGIC   5u
#define LCP_OPT_PFC     7u
#define LCP_OPT_ACFC    8u

/* IPCP 选项 */
#define IPCP_OPT_ADDR   3u
#define IPCP_OPT_DNS1   129u
#define IPCP_OPT_DNS2   131u

/* IPv6CP 选项 */
#define IPV6CP_OPT_IID  1u

#define CHAP_ALGO_MD5   5u

/* ---------------- 状态 ---------------- */
typedef struct {
    uint8_t active;
    uint8_t phase;
    arktcp_ppp_cfg_t cfg;
    arktcp_ppp_uart_t uart;
    arktcp_netif_t netif;
    uint8_t netif_added;

    uint8_t lcp_up;
    uint8_t auth_done;
    uint8_t ipcp_up;
    uint8_t ipv6cp_up;

    uint8_t peer_pfc;          /* 对端可接收压缩协议字段 */
    uint8_t peer_acfc;         /* 对端可接收压缩地址/控制字段 */
    uint8_t our_pfc;
    uint8_t our_acfc;
    uint8_t auth_peer_proto;   /* 对端要求本端使用的认证协议（0=无） */
    uint8_t auth_local_proto;  /* 本端要求对端使用的认证协议 */
    uint8_t chap_id;
    uint8_t chap_challenge[16];
    uint8_t chap_expected[16];
    uint8_t chap_have_expected;

    uint16_t peer_mru;
    uint32_t magic;
    uint32_t peer_magic;

    uint8_t lcp_id;
    uint8_t ipcp_id;
    uint8_t ipv6cp_id;
    uint8_t auth_id;

    uint8_t lcp_retries;
    uint8_t ipcp_retries;
    uint8_t ipv6cp_retries;
    uint8_t auth_retries;
    uint32_t restart_ms;
    uint32_t echo_ms;
    uint8_t echo_fails;

    arktcp_ip4_addr_t ip;
    arktcp_ip4_addr_t peer_ip;
    arktcp_ip4_addr_t dns1;
    arktcp_ip4_addr_t dns2;
    uint8_t ip_from_peer;
    uint8_t dns1_from_peer;
    uint8_t dns2_from_peer;

    uint16_t rx_len;
    uint8_t rx_escape;
    uint8_t rx_in_frame;
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t rx_errors;
    uint32_t crc_errors;

    /* 发送暂存 */
    uint16_t tx_len;
    uint16_t tx_fcs;
    uint8_t tx_chunk[64];
} ppp_t;

static ppp_t g_ppp;

static uint8_t g_rxbuf[ARKTCP_CFG_PPP_RX_BUF];
static uint8_t g_txip[ARKTCP_CFG_PPP_MTU];

/* ---------------- CRC（RFC 1662 附录 C） ---------------- */
static uint16_t fcs16_update(uint16_t fcs, uint8_t c)
{
    uint8_t i;

    fcs ^= c;
    for (i = 0; i < 8u; i++) {
        if ((fcs & 1u) != 0u) {
            fcs = (uint16_t)((fcs >> 1) ^ 0x8408u);
        } else {
            fcs = (uint16_t)(fcs >> 1);
        }
    }
    return fcs;
}

static uint16_t fcs16_calc(const uint8_t *p, uint16_t n)
{
    uint16_t fcs = 0xFFFFu;
    uint16_t i;

    for (i = 0; i < n; i++) {
        fcs = fcs16_update(fcs, p[i]);
    }
    return (uint16_t)(fcs ^ 0xFFFFu);
}

/* ---------------- 发送 ---------------- */
static void tx_put_raw_fcs(uint8_t c);

static void tx_flush(void)
{
    uint16_t off = 0;
    uint16_t guard = 0;

    while (off < g_ppp.tx_len) {
        int w = g_ppp.uart.write(g_ppp.uart.ctx, &g_ppp.tx_chunk[off],
                                 (uint16_t)(g_ppp.tx_len - off));

        if (w <= 0) {
            guard++;
            if (guard > 8u) {
                g_ppp.rx_errors++;
                break;
            }
            continue;
        }
        off = (uint16_t)(off + (uint16_t)w);
    }
    g_ppp.tx_len = 0;
}

static void tx_raw(uint8_t c)
{
    if (g_ppp.tx_len >= (uint16_t)sizeof(g_ppp.tx_chunk)) {
        tx_flush();
    }
    g_ppp.tx_chunk[g_ppp.tx_len++] = c;
}

static void tx_put(uint8_t c)
{
    g_ppp.tx_fcs = fcs16_update(g_ppp.tx_fcs, c);
    if (c < 0x20u || c == PPP_FLAG || c == PPP_ESC) {
        tx_raw(PPP_ESC);
        tx_raw((uint8_t)(c ^ PPP_ESC_XOR));
    } else {
        tx_raw(c);
    }
}

static void ppp_send(uint16_t proto, const uint8_t *payload, uint16_t plen,
                     int compressible)
{
    uint16_t i;

    if (!g_ppp.active) {
        return;
    }
    g_ppp.tx_len = 0;
    g_ppp.tx_fcs = 0xFFFFu;
    tx_raw(PPP_FLAG);
    if (!(compressible && g_ppp.peer_acfc)) {
        tx_put(PPP_ADDR);
        tx_put(PPP_CTRL);
    }
    if (!(compressible && g_ppp.peer_pfc && (proto < 0x0100u))) {
        tx_put((uint8_t)(proto >> 8));
    }
    tx_put((uint8_t)(proto & 0xFFu));
    for (i = 0; i < plen; i++) {
        tx_put(payload[i]);
    }
    g_ppp.tx_fcs ^= 0xFFFFu;
    tx_put_raw_fcs((uint8_t)(g_ppp.tx_fcs & 0xFFu));
    tx_put_raw_fcs((uint8_t)(g_ppp.tx_fcs >> 8));
    tx_raw(PPP_FLAG);
    tx_flush();
    g_ppp.tx_frames++;
}

/* FCS 字节不再参与校验 */
static void tx_put_raw_fcs(uint8_t c)
{
    if (c < 0x20u || c == PPP_FLAG || c == PPP_ESC) {
        tx_raw(PPP_ESC);
        tx_raw((uint8_t)(c ^ PPP_ESC_XOR));
    } else {
        tx_raw(c);
    }
}

/* ---------------- 发送辅助：协商报文 ---------------- */
static void send_lcp(uint8_t code, uint8_t id, const uint8_t *opts,
                     uint16_t olen)
{
    uint8_t buf[96];
    uint16_t o = 0;

    if (olen + 4u > sizeof(buf)) {
        return;
    }
    buf[o++] = code;
    buf[o++] = id;
    buf[o++] = (uint8_t)((olen + 4u) >> 8);
    buf[o++] = (uint8_t)((olen + 4u) & 0xFFu);
    if (olen > 0u) {
        memcpy(&buf[o], opts, olen);
        o = (uint16_t)(o + olen);
    }
    ppp_send(PPP_PROTO_LCP, buf, o, 1);
}

static uint16_t lcp_build_conf(uint8_t *o)
{
    uint16_t n = 0;

    o[n++] = LCP_OPT_MRU;
    o[n++] = 4u;
    o[n++] = (uint8_t)(g_ppp.cfg.mru >> 8);
    o[n++] = (uint8_t)(g_ppp.cfg.mru & 0xFFu);
    o[n++] = LCP_OPT_ACCM;
    o[n++] = 6u;
    o[n++] = 0u;
    o[n++] = 0u;
    o[n++] = 0u;
    o[n++] = 0u;
    o[n++] = LCP_OPT_MAGIC;
    o[n++] = 6u;
    o[n++] = (uint8_t)(g_ppp.magic >> 24);
    o[n++] = (uint8_t)(g_ppp.magic >> 16);
    o[n++] = (uint8_t)(g_ppp.magic >> 8);
    o[n++] = (uint8_t)(g_ppp.magic);
    if (g_ppp.cfg.auth == ARKTCP_PPP_AUTH_PAP) {
        o[n++] = LCP_OPT_AUTH;
        o[n++] = 4u;
        o[n++] = (uint8_t)(PPP_PROTO_PAP >> 8);
        o[n++] = (uint8_t)(PPP_PROTO_PAP & 0xFFu);
    } else if (g_ppp.cfg.auth == ARKTCP_PPP_AUTH_CHAP) {
        o[n++] = LCP_OPT_AUTH;
        o[n++] = 5u;
        o[n++] = (uint8_t)(PPP_PROTO_CHAP >> 8);
        o[n++] = (uint8_t)(PPP_PROTO_CHAP & 0xFFu);
        o[n++] = CHAP_ALGO_MD5;
    }
    o[n++] = LCP_OPT_PFC;
    o[n++] = 2u;
    o[n++] = LCP_OPT_ACFC;
    o[n++] = 2u;
    return n;
}

static void send_lcp_conf_req(void)
{
    uint8_t o[64];
    uint16_t n = lcp_build_conf(o);

    g_ppp.lcp_id++;
    send_lcp(PPP_CONF_REQ, g_ppp.lcp_id, o, n);
    g_ppp.restart_ms = arktcp_port_now_ms();
}

/* 通用控制协议报文（IPCP/IPv6CP 共用）。 */
static void cp_send(uint16_t proto, uint8_t code, uint8_t id,
                    const uint8_t *opts, uint16_t olen)
{
    uint8_t buf[96];
    uint16_t o = 0;

    if (olen + 4u > sizeof(buf)) {
        return;
    }
    buf[o++] = code;
    buf[o++] = id;
    buf[o++] = (uint8_t)((olen + 4u) >> 8);
    buf[o++] = (uint8_t)((olen + 4u) & 0xFFu);
    if (olen > 0u) {
        memcpy(&buf[o], opts, olen);
        o = (uint16_t)(o + olen);
    }
    ppp_send(proto, buf, o, 1);
}

static void ipcp_send(uint8_t code, uint8_t id, const uint8_t *opts,
                      uint16_t olen)
{
    cp_send(PPP_PROTO_IPCP, code, id, opts, olen);
}

static void ipcp_send_conf_req(void)
{
    uint8_t o[32];
    uint16_t n = 0;

    o[n++] = IPCP_OPT_ADDR;
    o[n++] = 6u;
    o[n++] = (uint8_t)(g_ppp.ip.addr >> 24);
    o[n++] = (uint8_t)(g_ppp.ip.addr >> 16);
    o[n++] = (uint8_t)(g_ppp.ip.addr >> 8);
    o[n++] = (uint8_t)(g_ppp.ip.addr);
    o[n++] = IPCP_OPT_DNS1;
    o[n++] = 6u;
    o[n++] = (uint8_t)(g_ppp.dns1.addr >> 24);
    o[n++] = (uint8_t)(g_ppp.dns1.addr >> 16);
    o[n++] = (uint8_t)(g_ppp.dns1.addr >> 8);
    o[n++] = (uint8_t)(g_ppp.dns1.addr);
    o[n++] = IPCP_OPT_DNS2;
    o[n++] = 6u;
    o[n++] = (uint8_t)(g_ppp.dns2.addr >> 24);
    o[n++] = (uint8_t)(g_ppp.dns2.addr >> 16);
    o[n++] = (uint8_t)(g_ppp.dns2.addr >> 8);
    o[n++] = (uint8_t)(g_ppp.dns2.addr);
    g_ppp.ipcp_id++;
    ipcp_send(PPP_CONF_REQ, g_ppp.ipcp_id, o, n);
    g_ppp.restart_ms = arktcp_port_now_ms();
}

static void ipv6cp_send_conf_req(void)
{
    uint8_t b[12];
    uint16_t n = 0;

    b[n++] = IPV6CP_OPT_IID;
    b[n++] = 10u;
    b[n++] = (uint8_t)(g_ppp.magic >> 24);
    b[n++] = (uint8_t)(g_ppp.magic >> 16);
    b[n++] = (uint8_t)(g_ppp.magic >> 8);
    b[n++] = (uint8_t)(g_ppp.magic);
    b[n++] = 0u;
    b[n++] = 0u;
    b[n++] = 0u;
    b[n++] = 0u;
    g_ppp.ipv6cp_id++;
    cp_send(PPP_PROTO_IPV6CP, PPP_CONF_REQ, g_ppp.ipv6cp_id, b, n);
    g_ppp.restart_ms = arktcp_port_now_ms();
}

/* ---------------- PAP / CHAP ---------------- */
static void pap_send(uint8_t code, uint8_t id, const char *msg)
{
    uint8_t buf[128];
    uint16_t o = 0;
    uint16_t ulen = (uint16_t)strlen(g_ppp.cfg.user != NULL ? g_ppp.cfg.user : "");
    uint16_t plen = (uint16_t)strlen(g_ppp.cfg.pass != NULL ? g_ppp.cfg.pass : "");
    uint16_t mlen = (uint16_t)strlen(msg != NULL ? msg : "");

    if (ulen > 64u) {
        ulen = 64u;
    }
    if (plen > 32u) {
        plen = 32u;
    }
    if (mlen > 32u) {
        mlen = 32u;
    }
    if (4u + 1u + ulen + 1u + plen + mlen > sizeof(buf)) {
        return;
    }
    buf[o++] = code;
    buf[o++] = id;
    buf[o++] = 0u; /* 长度稍后填 */
    buf[o++] = 0u;
    buf[o++] = (uint8_t)ulen;
    memcpy(&buf[o], g_ppp.cfg.user, ulen);
    o = (uint16_t)(o + ulen);
    buf[o++] = (uint8_t)plen;
    memcpy(&buf[o], g_ppp.cfg.pass, plen);
    o = (uint16_t)(o + plen);
    if (mlen > 0u) {
        memcpy(&buf[o], msg, mlen);
        o = (uint16_t)(o + mlen);
    }
    buf[2] = (uint8_t)(o >> 8);
    buf[3] = (uint8_t)(o & 0xFFu);
    ppp_send(PPP_PROTO_PAP, buf, o, 1);
}

#if ARKTCP_CFG_PPP_CHAP
/* 精简 MD5（RFC 1321），只用于 CHAP 摘要。 */
typedef struct {
    uint32_t h[4];
    uint32_t len;
    uint8_t buf[64];
    uint16_t n;
} md5_t;

static uint32_t md5_rol(uint32_t x, uint8_t c)
{
    return (x << c) | (x >> (32u - c));
}

static void md5_step(md5_t *m)
{
    static const uint32_t K[64] = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
        0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
        0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
        0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
        0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
        0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
        0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
        0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
        0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
        0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
        0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
        0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
        0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
        0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
        0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
        0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
    };
    static const uint8_t S[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
    };
    uint32_t w[16];
    uint32_t a = m->h[0], b = m->h[1], c = m->h[2], d = m->h[3];
    uint8_t i;

    for (i = 0; i < 16u; i++) {
        w[i] = (uint32_t)m->buf[i * 4u] |
               ((uint32_t)m->buf[i * 4u + 1u] << 8) |
               ((uint32_t)m->buf[i * 4u + 2u] << 16) |
               ((uint32_t)m->buf[i * 4u + 3u] << 24);
    }
    for (i = 0; i < 64u; i++) {
        uint32_t f;
        uint8_t g;

        if (i < 16u) {
            f = (b & c) | ((~b) & d);
            g = i;
        } else if (i < 32u) {
            f = (d & b) | ((~d) & c);
            g = (uint8_t)((5u * i + 1u) & 15u);
        } else if (i < 48u) {
            f = b ^ c ^ d;
            g = (uint8_t)((3u * i + 5u) & 15u);
        } else {
            f = c ^ (b | (~d));
            g = (uint8_t)((7u * i) & 15u);
        }
        f = f + a + K[i] + w[g];
        a = d;
        d = c;
        c = b;
        b = b + md5_rol(f, S[i]);
    }
    m->h[0] += a;
    m->h[1] += b;
    m->h[2] += c;
    m->h[3] += d;
    m->n = 0;
}

static void md5_init(md5_t *m)
{
    m->h[0] = 0x67452301u;
    m->h[1] = 0xefcdab89u;
    m->h[2] = 0x98badcfeu;
    m->h[3] = 0x10325476u;
    m->len = 0;
    m->n = 0;
}

static void md5_update(md5_t *m, const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t i;

    for (i = 0; i < len; i++) {
        m->buf[m->n++] = p[i];
        if (m->n >= 64u) {
            md5_step(m);
        }
    }
    m->len += len;
}

static void md5_final(md5_t *m, uint8_t out[16])
{
    uint32_t bits = m->len * 8u;
    uint8_t pad = 0x80u;
    uint8_t zero = 0u;
    uint8_t i;

    md5_update(m, &pad, 1u);
    while (m->n != 56u) {
        md5_update(m, &zero, 1u);
    }
    for (i = 0; i < 4u; i++) {
        uint8_t b = (uint8_t)(bits >> (8u * i));

        md5_update(m, &b, 1u);
    }
    for (i = 0; i < 4u; i++) {
        md5_update(m, &zero, 1u);
    }
    for (i = 0; i < 16u; i++) {
        out[i] = (uint8_t)(m->h[i / 4u] >> (8u * (i % 4u)));
    }
}

#endif /* ARKTCP_CFG_PPP_CHAP */

static void chap_send(uint8_t code, uint8_t id, const uint8_t *val,
                      uint16_t vlen)
{
    uint8_t buf[96];
    uint16_t ulen = (uint16_t)strlen(g_ppp.cfg.user != NULL ? g_ppp.cfg.user : "");
    uint16_t o = 0;
    uint16_t need = 4u + 1u + ulen + vlen;

    if (ulen > 64u) {
        ulen = 64u;
    }
    if (need > sizeof(buf)) {
        return;
    }
    buf[o++] = code;
    buf[o++] = id;
    buf[o++] = (uint8_t)(need >> 8);
    buf[o++] = (uint8_t)(need & 0xFFu);
    buf[o++] = (uint8_t)ulen;
    memcpy(&buf[o], g_ppp.cfg.user, ulen);
    o = (uint16_t)(o + ulen);
    if (vlen > 0u) {
        memcpy(&buf[o], val, vlen);
        o = (uint16_t)(o + vlen);
    }
    ppp_send(PPP_PROTO_CHAP, buf, o, 1);
}

#if ARKTCP_CFG_PPP_CHAP
static void chap_digest(uint8_t id, const uint8_t *chal, uint16_t clen,
                        const char *secret, uint8_t out[16])
{
    md5_t m;

    md5_init(&m);
    md5_update(&m, &id, 1u);
    md5_update(&m, secret, (uint32_t)strlen(secret != NULL ? secret : ""));
    md5_update(&m, chal, clen);
    md5_final(&m, out);
}
#endif

/* ---------------- 接收状态机 ---------------- */
static void ppp_handle_frame(uint16_t proto, uint8_t *payload, uint16_t len);

void arktcp_ppp_input(const uint8_t *data, uint16_t len)
{
    uint16_t i;

    if (!g_ppp.active || data == NULL) {
        return;
    }
    for (i = 0; i < len; i++) {
        uint8_t c = data[i];

        if (c == PPP_FLAG) {
            if (g_ppp.rx_in_frame && g_ppp.rx_len >= 2u) {
                uint16_t fcs = fcs16_calc(g_rxbuf, g_ppp.rx_len);

                if (fcs == (uint16_t)~0xF0B8u) {
                    uint16_t off = 0;
                    uint16_t proto;
                    uint8_t pfc = 0;

                    if (g_ppp.rx_len >= 2u && g_rxbuf[0] == PPP_ADDR &&
                        g_rxbuf[1] == PPP_CTRL && g_ppp.our_acfc) {
                        off = 2u;
                    }
                    if (off < g_ppp.rx_len) {
                        if ((g_rxbuf[off] & 1u) != 0u && g_ppp.our_pfc) {
                            proto = g_rxbuf[off++];
                            pfc = 1;
                        } else if (off + 1u < g_ppp.rx_len) {
                            proto = (uint16_t)((g_rxbuf[off] << 8) |
                                               g_rxbuf[off + 1u]);
                            off = (uint16_t)(off + 2u);
                        } else {
                            proto = 0u;
                        }
                        (void)pfc;
                        if (off <= g_ppp.rx_len - 2u && proto != 0u) {
                            g_ppp.rx_frames++;
                            ppp_handle_frame(proto, &g_rxbuf[off],
                                             (uint16_t)(g_ppp.rx_len - 2u -
                                                        off));
                        } else {
                            g_ppp.rx_errors++;
                        }
                    } else {
                        g_ppp.rx_errors++;
                    }
                } else {
                    g_ppp.crc_errors++;
                }
            }
            g_ppp.rx_in_frame = 0u;
            g_ppp.rx_len = 0;
            g_ppp.rx_escape = 0u;
            continue;
        }
        if (c == PPP_ESC) {
            g_ppp.rx_escape = 1u;
            continue;
        }
        if (g_ppp.rx_escape) {
            c = (uint8_t)(c ^ PPP_ESC_XOR);
            g_ppp.rx_escape = 0u;
        }
        if (!g_ppp.rx_in_frame) {
            g_ppp.rx_in_frame = 1u;
            g_ppp.rx_len = 0;
        }
        if (g_ppp.rx_len < (uint16_t)sizeof(g_rxbuf)) {
            g_rxbuf[g_ppp.rx_len++] = c;
        } else {
            g_ppp.rx_errors++;
            g_ppp.rx_in_frame = 0u;
        }
    }
}

/* ---------------- 链路输出 ---------------- */
static arktcp_err_t ppp_linkoutput(arktcp_netif_t *netif, arktcp_pbuf_t *p)
{
    uint16_t n;
    uint16_t proto;
    uint8_t v;

    (void)netif;
    if (p == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (!g_ppp.ipcp_up) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_IF;
    }
    if (p->tot_len > sizeof(g_txip)) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    n = arktcp_pbuf_copy_partial(p, g_txip, p->tot_len, 0);
    arktcp_pbuf_free(p);
    if (n < 1u) {
        return ARKTCP_ERR_BUF;
    }
    v = (uint8_t)(g_txip[0] >> 4);
    if (v == 4u) {
        proto = PPP_PROTO_IP;
    } else if (v == 6u) {
        proto = PPP_PROTO_IPV6;
    } else {
        return ARKTCP_ERR_AFNOSUPPORT;
    }
    if (g_ppp.peer_mru != 0u && n > g_ppp.peer_mru) {
        return ARKTCP_ERR_BUF;
    }
    ppp_send(proto, g_txip, n, 1);
    return ARKTCP_ERR_OK;
}

/* ---------------- IPCP ---------------- */
static void ipcp_up(void)
{
    arktcp_ip4_addr_t mask;
    arktcp_ip4_addr_t gw;

    if (g_ppp.ipcp_up) {
        return;
    }
    g_ppp.ipcp_up = 1u;
    g_ppp.phase = ARKTCP_PPP_PHASE_UP;
    /* 点对点链路：对端永远在链路上，掩码 0 让路由回落到本接口 */
    ARKTCP_IP4_ADDR(&mask, 0, 0, 0, 0);
    gw = g_ppp.peer_ip;
    arktcp_netif_set_addr(&g_ppp.netif, &g_ppp.ip, &mask, &gw);
    (void)arktcp_netif_set_up(&g_ppp.netif);
    g_ppp.netif.flags |= ARKTCP_NETIF_FLAG_LINK_UP;
}

static void ipcp_input(const uint8_t *d, uint16_t len)
{
    uint8_t code;
    uint8_t id;
    const uint8_t *opts;
    uint16_t olen;

    if (len < 4u) {
        g_ppp.rx_errors++;
        return;
    }
    code = d[0];
    id = d[1];
    olen = (uint16_t)((((uint16_t)d[2] << 8) | d[3]) - 4u);
    if ((uint16_t)(olen + 4u) > len) {
        g_ppp.rx_errors++;
        return;
    }
    opts = &d[4];

    switch (code) {
    case PPP_CONF_REQ: {
        uint8_t ack[64];
        uint16_t i = 0;
        uint16_t o = 0;
        uint8_t bad = 0;

        while (i + 2u <= olen) {
            uint8_t t = opts[i];
            uint8_t l = opts[i + 1u];

            if (l < 2u || (uint16_t)(i + l) > olen) {
                bad = 1u;
                break;
            }
            if (t == IPCP_OPT_ADDR && l == 6u) {
                g_ppp.peer_ip.addr = ((uint32_t)opts[i + 2u] << 24) |
                                     ((uint32_t)opts[i + 3u] << 16) |
                                     ((uint32_t)opts[i + 4u] << 8) |
                                     opts[i + 5u];
            }
            if (o + l <= sizeof(ack)) {
                memcpy(&ack[o], &opts[i], l);
                o = (uint16_t)(o + l);
            }
            i = (uint16_t)(i + l);
        }
        if (bad) {
            return;
        }
        if (g_ppp.peer_ip.addr == 0u) {
            uint8_t nak[6];
            arktcp_ip4_addr_t fb;
            ARKTCP_IP4_ADDR(&fb, 10, 64, 64, 1);
            nak[0] = IPCP_OPT_ADDR;
            nak[1] = 6u;
            nak[2] = (uint8_t)(fb.addr >> 24);
            nak[3] = (uint8_t)(fb.addr >> 16);
            nak[4] = (uint8_t)(fb.addr >> 8);
            nak[5] = (uint8_t)fb.addr;
            g_ppp.peer_ip = fb;
            ipcp_send(PPP_CONF_NAK, id, nak, sizeof(nak));
            return;
        }
        ipcp_send(PPP_CONF_ACK, id, ack, o);
        if (!g_ppp.ipcp_up) {
            ipcp_up();
        }
        break;
    }
    case PPP_CONF_ACK:
        if (!g_ppp.ipcp_up) {
            ipcp_up();
        }
        break;
    case PPP_CONF_NAK: {
        uint16_t i = 0;
        uint8_t changed = 0;

        while (i + 2u <= olen) {
            uint8_t t = opts[i];
            uint8_t l = opts[i + 1u];

            if (l < 2u || (uint16_t)(i + l) > olen) {
                break;
            }
            if (l == 6u) {
                arktcp_ip4_addr_t v;
                v.addr = ((uint32_t)opts[i + 2u] << 24) |
                         ((uint32_t)opts[i + 3u] << 16) |
                         ((uint32_t)opts[i + 4u] << 8) | opts[i + 5u];
                if (t == IPCP_OPT_ADDR && v.addr != g_ppp.ip.addr) {
                    g_ppp.ip = v;
                    g_ppp.ip_from_peer = 1u;
                    changed = 1u;
                } else if (t == IPCP_OPT_DNS1 && v.addr != g_ppp.dns1.addr) {
                    g_ppp.dns1 = v;
                    g_ppp.dns1_from_peer = 1u;
                    changed = 1u;
                } else if (t == IPCP_OPT_DNS2 && v.addr != g_ppp.dns2.addr) {
                    g_ppp.dns2 = v;
                    g_ppp.dns2_from_peer = 1u;
                    changed = 1u;
                }
            }
            i = (uint16_t)(i + l);
        }
        if (changed) {
            ipcp_send_conf_req();
        }
        break;
    }
    case PPP_CONF_REJ: {
        uint16_t i = 0;
        uint8_t changed = 0;

        while (i + 2u <= olen) {
            uint8_t t = opts[i];
            uint8_t l = opts[i + 1u];

            if (l < 2u || (uint16_t)(i + l) > olen) {
                break;
            }
            if (t == IPCP_OPT_DNS1 && !g_ppp.dns1_from_peer) {
                g_ppp.dns1.addr = 0u;
                changed = 1u;
            } else if (t == IPCP_OPT_DNS2 && !g_ppp.dns2_from_peer) {
                g_ppp.dns2.addr = 0u;
                changed = 1u;
            }
            i = (uint16_t)(i + l);
        }
        if (changed) {
            ipcp_send_conf_req();
        }
        break;
    }
    case PPP_TERM_REQ:
        ipcp_send(PPP_TERM_ACK, id, NULL, 0);
        g_ppp.ipcp_up = 0u;
        g_ppp.phase = ARKTCP_PPP_PHASE_TERMINATE;
        break;
    case PPP_TERM_ACK:
        g_ppp.phase = ARKTCP_PPP_PHASE_TERMINATE;
        break;
    default:
        break;
    }
}

/* ---------------- IPv6CP ---------------- */
static void ipv6cp_input(const uint8_t *d, uint16_t len)
{
    uint8_t code;

    if (len < 4u) {
        return;
    }
    code = d[0];
    if (code == PPP_TERM_REQ) {
        cp_send(PPP_PROTO_IPV6CP, PPP_TERM_ACK, d[1], NULL, 0);
        g_ppp.ipv6cp_up = 0u;
        return;
    }
    if (code == PPP_CONF_REQ) {
        cp_send(PPP_PROTO_IPV6CP, PPP_CONF_ACK, d[1], &d[4],
                (uint16_t)(len - 4u));
        g_ppp.ipv6cp_up = 1u;
        return;
    }
    if (code == PPP_CONF_ACK) {
#if ARKTCP_CFG_IP6
        arktcp_ip6_addr_t ll;
        uint8_t iid[8];
        uint8_t i;

        iid[0] = (uint8_t)(g_ppp.magic >> 24);
        iid[1] = (uint8_t)(g_ppp.magic >> 16);
        iid[2] = (uint8_t)(g_ppp.magic >> 8);
        iid[3] = (uint8_t)(g_ppp.magic);
        iid[4] = 0u;
        iid[5] = 0u;
        iid[6] = 0u;
        iid[7] = 0u;
        iid[0] ^= 0x02u; /* 翻转 universal/local 位 */
        memset(&ll, 0, sizeof(ll));
        ll.b[0] = 0xFEu;
        ll.b[1] = 0x80u;
        for (i = 0; i < 8u; i++) {
            ll.b[8u + i] = iid[i];
        }
        (void)arktcp_netif_ip6_add(&g_ppp.netif, &ll, 64u);
#endif
        g_ppp.ipv6cp_up = 1u;
        return;
    }
}

/* ---------------- LCP ---------------- */
static void lcp_start_network(void)
{
    g_ppp.phase = ARKTCP_PPP_PHASE_NETWORK;
    g_ppp.ipcp_retries = 0;
    ipcp_send_conf_req();
    if (g_ppp.cfg.ipv6) {
        ipv6cp_send_conf_req();
    }
}

static void lcp_apply_nak(const uint8_t *opts, uint16_t olen)
{
    uint16_t i = 0;

    while (i + 2u <= olen) {
        uint8_t t = opts[i];
        uint8_t l = opts[i + 1u];

        if (l < 2u || (uint16_t)(i + l) > olen) {
            break;
        }
        if (t == LCP_OPT_MAGIC && l == 6u) {
            uint32_t v = ((uint32_t)opts[i + 2u] << 24) |
                         ((uint32_t)opts[i + 3u] << 16) |
                         ((uint32_t)opts[i + 4u] << 8) | opts[i + 5u];
            if (v != g_ppp.magic) {
                g_ppp.magic = v ^ 0x5A5A5A5Au;
            }
        }
        if (t == LCP_OPT_AUTH && l >= 4u) {
            uint16_t proto = (uint16_t)((opts[i + 2u] << 8) | opts[i + 3u]);
            if (proto == PPP_PROTO_PAP) {
                g_ppp.cfg.auth = ARKTCP_PPP_AUTH_PAP;
            } else if (proto == PPP_PROTO_CHAP) {
                g_ppp.cfg.auth = ARKTCP_PPP_AUTH_CHAP;
            }
        }
        i = (uint16_t)(i + l);
    }
}

static void lcp_apply_rej(const uint8_t *opts, uint16_t olen)
{
    uint16_t i = 0;

    while (i + 2u <= olen) {
        uint8_t t = opts[i];
        uint8_t l = opts[i + 1u];

        if (l < 2u || (uint16_t)(i + l) > olen) {
            break;
        }
        if (t == LCP_OPT_AUTH) {
            g_ppp.cfg.auth = ARKTCP_PPP_AUTH_NONE;
            g_ppp.auth_local_proto = 0u;
        } else if (t == LCP_OPT_PFC) {
            g_ppp.our_pfc = 0u;
        } else if (t == LCP_OPT_ACFC) {
            g_ppp.our_acfc = 0u;
        }
        i = (uint16_t)(i + l);
    }
}

static void lcp_start_auth(void);

static void lcp_conf_req(const uint8_t *opts, uint16_t olen, uint8_t id)
{
    uint8_t ack[96];
    uint8_t rejbuf[96];
    uint16_t i = 0;
    uint16_t o = 0;
    uint16_t ro = 0;

    memset(ack, 0, sizeof(ack));

    while (i + 2u <= olen) {
        uint8_t t = opts[i];
        uint8_t l = opts[i + 1u];
        uint8_t keep = 1u;

        if (l < 2u || (uint16_t)(i + l) > olen) {
            break;
        }
        if (t == LCP_OPT_MRU && l == 4u) {
            g_ppp.peer_mru = (uint16_t)((opts[i + 2u] << 8) | opts[i + 3u]);
        } else if (t == LCP_OPT_AUTH && l >= 4u) {
            uint16_t proto = (uint16_t)((opts[i + 2u] << 8) | opts[i + 3u]);

            g_ppp.auth_peer_proto = (proto == PPP_PROTO_PAP)
                                        ? ARKTCP_PPP_AUTH_PAP
                                        : ARKTCP_PPP_AUTH_CHAP;
            if (g_ppp.cfg.user == NULL || g_ppp.cfg.pass == NULL) {
                keep = 0u;
            }
        } else if (t == LCP_OPT_MAGIC && l == 6u) {
            g_ppp.peer_magic = ((uint32_t)opts[i + 2u] << 24) |
                               ((uint32_t)opts[i + 3u] << 16) |
                               ((uint32_t)opts[i + 4u] << 8) | opts[i + 5u];
            if (g_ppp.peer_magic == g_ppp.magic) {
                uint8_t nb[6];
                uint32_t nm = g_ppp.magic ^ 0xA5A5A5A5u;

                nb[0] = LCP_OPT_MAGIC;
                nb[1] = 6u;
                nb[2] = (uint8_t)(nm >> 24);
                nb[3] = (uint8_t)(nm >> 16);
                nb[4] = (uint8_t)(nm >> 8);
                nb[5] = (uint8_t)nm;
                send_lcp(PPP_CONF_NAK, id, nb, sizeof(nb));
                return;
            }
        } else if (t == LCP_OPT_PFC && l == 2u) {
            g_ppp.peer_pfc = 1u;
        } else if (t == LCP_OPT_ACFC && l == 2u) {
            g_ppp.peer_acfc = 1u;
        } else if (t != LCP_OPT_ACCM) {
            keep = 0u;
        }
        if (keep) {
            if (o + l <= sizeof(ack)) {
                memcpy(&ack[o], &opts[i], l);
                o = (uint16_t)(o + l);
            }
        } else if (ro + l <= sizeof(rejbuf)) {
            memcpy(&rejbuf[ro], &opts[i], l);
            ro = (uint16_t)(ro + l);
        }
        i = (uint16_t)(i + l);
    }
    if (ro > 0u) {
        send_lcp(PPP_CONF_REJ, id, rejbuf, ro);
        return;
    }
    send_lcp(PPP_CONF_ACK, id, ack, o);
    /* 对端在本端 LCP 已 up 后才请求认证：此时启动认证流程。 */
    if (g_ppp.lcp_up && g_ppp.auth_peer_proto != ARKTCP_PPP_AUTH_NONE &&
        g_ppp.phase != ARKTCP_PPP_PHASE_AUTH) {
        lcp_start_auth();
    }
}

/* 对端要求本端认证：本端作为被认证方向对端出示凭据。 */
static void lcp_start_auth(void)
{
    g_ppp.phase = ARKTCP_PPP_PHASE_AUTH;
    if (g_ppp.auth_peer_proto == ARKTCP_PPP_AUTH_PAP) {
        g_ppp.auth_id++;
        pap_send(1u, g_ppp.auth_id, "");
    }
    /* CHAP：等待对端 Challenge */
}

/* 本端要求对端认证：CHAP 主动发 Challenge，PAP 等待对端 AuthReq。 */
static void lcp_start_authenticate_peer(void)
{
    g_ppp.phase = ARKTCP_PPP_PHASE_AUTH;
#if ARKTCP_CFG_PPP_CHAP
    if (g_ppp.cfg.auth == ARKTCP_PPP_AUTH_CHAP) {
        uint8_t i;
        uint32_t v = g_ppp.magic;

        g_ppp.chap_id++;
        for (i = 0; i < 16u; i++) {
            v = v * 1103515245u + 12345u;
            g_ppp.chap_challenge[i] = (uint8_t)(v >> 16);
        }
        chap_send(1u, g_ppp.chap_id, g_ppp.chap_challenge, 16u);
        chap_digest(g_ppp.chap_id, g_ppp.chap_challenge, 16u, g_ppp.cfg.pass,
                    g_ppp.chap_expected);
        g_ppp.chap_have_expected = 1u;
    }
#endif
}

static void lcp_input(const uint8_t *d, uint16_t len)
{
    uint8_t code;
    uint8_t id;
    uint16_t olen;

    if (len < 4u) {
        g_ppp.rx_errors++;
        return;
    }
    code = d[0];
    id = d[1];
    olen = (uint16_t)((((uint16_t)d[2] << 8) | d[3]) - 4u);
    if ((uint16_t)(olen + 4u) > len) {
        g_ppp.rx_errors++;
        return;
    }

    switch (code) {
    case PPP_CONF_REQ:
        lcp_conf_req(&d[4], olen, id);
        break;
    case PPP_CONF_ACK:
        if (!g_ppp.lcp_up) {
            g_ppp.lcp_up = 1u;
            g_ppp.lcp_retries = 0;
            if (g_ppp.auth_peer_proto != ARKTCP_PPP_AUTH_NONE) {
                lcp_start_auth();
            } else if (g_ppp.cfg.auth != ARKTCP_PPP_AUTH_NONE) {
                lcp_start_authenticate_peer();
            } else {
                lcp_start_network();
            }
        }
        break;
    case PPP_CONF_NAK:
        lcp_apply_nak(&d[4], olen);
        send_lcp_conf_req();
        break;
    case PPP_CONF_REJ:
        lcp_apply_rej(&d[4], olen);
        send_lcp_conf_req();
        break;
    case PPP_TERM_REQ:
        send_lcp(PPP_TERM_ACK, id, NULL, 0);
        g_ppp.phase = ARKTCP_PPP_PHASE_TERMINATE;
        g_ppp.lcp_up = 0u;
        break;
    case PPP_TERM_ACK:
        g_ppp.phase = ARKTCP_PPP_PHASE_TERMINATE;
        g_ppp.lcp_up = 0u;
        break;
    case PPP_ECHO_REQ:
        send_lcp(PPP_ECHO_REP, id, &d[4], olen >= 4u ? 4u : olen);
        break;
    case PPP_ECHO_REP:
        g_ppp.echo_fails = 0u;
        break;
    default:
        break;
    }
}

/* ---------------- 认证输入 ---------------- */
static void pap_input(const uint8_t *d, uint16_t len)
{
    uint8_t code;

    if (len < 4u) {
        return;
    }
    code = d[0];
    if (code == 1u) { /* Authenticate-Request：本端作为认证方校验凭据 */
        uint8_t ulen;

        if (len < 5u) {
            return;
        }
        ulen = d[4];
        uint8_t plen;
        uint8_t ok = 1u;

        if ((uint16_t)(5u + ulen) > len) {
            return;
        }
        plen = d[5u + ulen];
        if ((uint16_t)(6u + ulen + plen) > len) {
            return;
        }
        if (g_ppp.cfg.user != NULL &&
            strlen(g_ppp.cfg.user) == ulen &&
            memcmp(&d[5], g_ppp.cfg.user, ulen) != 0) {
            ok = 0u;
        }
        if (g_ppp.cfg.pass != NULL &&
            strlen(g_ppp.cfg.pass) == plen &&
            memcmp(&d[6u + ulen], g_ppp.cfg.pass, plen) != 0) {
            ok = 0u;
        }
        pap_send(ok ? 2u : 3u, d[1], ok ? "ok" : "denied");
        if (ok) {
            g_ppp.auth_done = 1u;
            lcp_start_network();
        } else {
            g_ppp.phase = ARKTCP_PPP_PHASE_TERMINATE;
        }
    } else if (code == 2u) { /* Ack */
        g_ppp.auth_done = 1u;
        lcp_start_network();
    } else if (code == 3u) { /* Nak */
        g_ppp.phase = ARKTCP_PPP_PHASE_TERMINATE;
    }
}

static void chap_input(const uint8_t *d, uint16_t len)
{
    uint8_t code;
    uint8_t id;
    uint8_t vlen = 0u;
    const uint8_t *val = NULL;

    if (len < 4u) {
        return;
    }
    code = d[0];
    id = d[1];
    if (len >= 5u) {
        vlen = d[4];
        val = &d[5];
        if ((uint16_t)(5u + vlen) > len) {
            return;
        }
    }

#if ARKTCP_CFG_PPP_CHAP
    if (code == 1u) { /* Challenge：作为被认证方回应 */
        uint8_t out[16];

        chap_digest(id, val, vlen, g_ppp.cfg.pass, out);
        chap_send(2u, id, out, 16u);
        return;
    }
    if (code == 2u) { /* Response：作为认证方校验 */
        uint8_t expect[16];
        uint8_t diff = 0u;
        uint8_t i;

        if (!g_ppp.chap_have_expected || vlen != 16u) {
            chap_send(4u, id, NULL, 0);
            g_ppp.phase = ARKTCP_PPP_PHASE_TERMINATE;
            return;
        }
        chap_digest(id, g_ppp.chap_challenge, 16u, g_ppp.cfg.pass, expect);
        for (i = 0; i < 16u; i++) {
            diff |= (uint8_t)(expect[i] ^ val[i]);
        }
        if (diff == 0u) {
            chap_send(3u, id, NULL, 0);
            g_ppp.auth_done = 1u;
            lcp_start_network();
        } else {
            chap_send(4u, id, NULL, 0);
            g_ppp.phase = ARKTCP_PPP_PHASE_TERMINATE;
        }
        return;
    }
    if (code == 3u) { /* Success */
        g_ppp.auth_done = 1u;
        lcp_start_network();
        return;
    }
    if (code == 4u) { /* Failure */
        g_ppp.phase = ARKTCP_PPP_PHASE_TERMINATE;
        return;
    }
#else
    (void)code;
    (void)id;
    (void)vlen;
    (void)val;
#endif
}

/* ---------------- 帧分发 ---------------- */
static void ppp_handle_frame(uint16_t proto, uint8_t *payload, uint16_t len)
{
    if (proto == PPP_PROTO_LCP) {
        lcp_input(payload, len);
        return;
    }
    if (g_ppp.phase < ARKTCP_PPP_PHASE_AUTH && proto != PPP_PROTO_PAP &&
        proto != PPP_PROTO_CHAP) {
        return;
    }
    if (proto == PPP_PROTO_PAP) {
        pap_input(payload, len);
        return;
    }
    if (proto == PPP_PROTO_CHAP) {
        chap_input(payload, len);
        return;
    }
    if (proto == PPP_PROTO_IPCP) {
        ipcp_input(payload, len);
        return;
    }
    if (proto == PPP_PROTO_IPV6CP) {
        ipv6cp_input(payload, len);
        return;
    }
    if (proto == PPP_PROTO_IP && g_ppp.ipcp_up) {
        arktcp_pbuf_t *p = arktcp_pbuf_alloc_ram(len);

        if (p == NULL) {
            g_ppp.rx_errors++;
            return;
        }
        memcpy(p->payload, payload, len);
        p->len = len;
        p->tot_len = len;
        (void)arktcp_ip4_input(&g_ppp.netif, p);
        return;
    }
#if ARKTCP_CFG_IP6
    if (proto == PPP_PROTO_IPV6 && g_ppp.ipv6cp_up) {
        arktcp_pbuf_t *p = arktcp_pbuf_alloc_ram(len);

        if (p == NULL) {
            g_ppp.rx_errors++;
            return;
        }
        memcpy(p->payload, payload, len);
        p->len = len;
        p->tot_len = len;
        (void)arktcp_ip6_input(&g_ppp.netif, p);
        return;
    }
#endif
}

/* ---------------- 生命周期 ---------------- */
arktcp_err_t arktcp_ppp_init(void)
{
    if (g_ppp.netif_added && g_ppp.active) {
        arktcp_netif_remove(&g_ppp.netif);
    }
    memset(&g_ppp, 0, sizeof(g_ppp));
    return ARKTCP_ERR_OK;
}

arktcp_netif_t *arktcp_ppp_open(const arktcp_ppp_cfg_t *cfg,
                                const arktcp_ppp_uart_t *uart)
{
    static const uint8_t mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x50 };

    if (cfg == NULL || uart == NULL || uart->write == NULL) {
        return NULL;
    }
    if (g_ppp.active) {
        arktcp_ppp_close();
    }
    memset(&g_ppp, 0, sizeof(g_ppp));
    g_ppp.cfg = *cfg;
    g_ppp.uart = *uart;
    if (g_ppp.cfg.mru == 0u) {
        g_ppp.cfg.mru = ARKTCP_CFG_PPP_MTU;
    }
    if (g_ppp.cfg.echo_interval_ms == 0u) {
        g_ppp.cfg.echo_interval_ms = ARKTCP_CFG_PPP_ECHO_MS;
    }
    if (g_ppp.cfg.echo_max_fail == 0u) {
        g_ppp.cfg.echo_max_fail = ARKTCP_CFG_PPP_ECHO_FAIL;
    }
    g_ppp.magic = 0x12340000u ^ arktcp_port_now_ms();
    if (g_ppp.magic == 0u) {
        g_ppp.magic = 0xA5A50001u;
    }
    g_ppp.ip = g_ppp.cfg.local_ip;
    g_ppp.dns1 = g_ppp.cfg.dns1;
    g_ppp.dns2 = g_ppp.cfg.dns2;
    g_ppp.auth_local_proto = g_ppp.cfg.auth;
    g_ppp.our_pfc = 1u;
    g_ppp.our_acfc = 1u;

    if (arktcp_netif_add(&g_ppp.netif, mac, 6, ppp_linkoutput, NULL) == NULL) {
        return NULL;
    }
    g_ppp.netif_added = 1u;
    g_ppp.netif.mtu = g_ppp.cfg.mru;
    g_ppp.netif.flags |= ARKTCP_NETIF_FLAG_PPP;
    g_ppp.active = 1u;
    g_ppp.phase = ARKTCP_PPP_PHASE_ESTABLISH;
    send_lcp_conf_req();
    return &g_ppp.netif;
}

void arktcp_ppp_close(void)
{
    if (!g_ppp.active) {
        return;
    }
    if (g_ppp.lcp_up) {
        send_lcp(PPP_TERM_REQ, ++g_ppp.lcp_id, NULL, 0);
    }
    if (g_ppp.netif_added) {
        arktcp_netif_remove(&g_ppp.netif);
        g_ppp.netif_added = 0u;
    }
    g_ppp.active = 0u;
    g_ppp.phase = ARKTCP_PPP_PHASE_DEAD;
    g_ppp.lcp_up = 0u;
    g_ppp.ipcp_up = 0u;
    g_ppp.auth_done = 0u;
}

void arktcp_ppp_tmr(uint32_t now_ms)
{
    uint32_t elapsed;

    if (!g_ppp.active) {
        return;
    }
    elapsed = now_ms - g_ppp.restart_ms;

    if (g_ppp.phase == ARKTCP_PPP_PHASE_ESTABLISH) {
        if (elapsed >= ARKTCP_CFG_PPP_RESTART_MS) {
            if (g_ppp.lcp_retries >= ARKTCP_CFG_PPP_RETRY) {
                g_ppp.phase = ARKTCP_PPP_PHASE_DEAD;
                return;
            }
            g_ppp.lcp_retries++;
            send_lcp_conf_req();
        }
        return;
    }
    if (g_ppp.phase == ARKTCP_PPP_PHASE_NETWORK) {
        if (elapsed >= ARKTCP_CFG_PPP_RESTART_MS) {
            if (g_ppp.ipcp_retries >= ARKTCP_CFG_PPP_RETRY) {
                g_ppp.phase = ARKTCP_PPP_PHASE_TERMINATE;
                return;
            }
            g_ppp.ipcp_retries++;
            ipcp_send_conf_req();
        }
        return;
    }
    if (g_ppp.phase == ARKTCP_PPP_PHASE_UP) {
        if ((int32_t)(now_ms - g_ppp.echo_ms) >= 0) {
            uint8_t magic[4];

            g_ppp.echo_ms = now_ms + g_ppp.cfg.echo_interval_ms;
            magic[0] = (uint8_t)(g_ppp.magic >> 24);
            magic[1] = (uint8_t)(g_ppp.magic >> 16);
            magic[2] = (uint8_t)(g_ppp.magic >> 8);
            magic[3] = (uint8_t)(g_ppp.magic);
            send_lcp(PPP_ECHO_REQ, ++g_ppp.lcp_id, magic, sizeof(magic));
            g_ppp.echo_fails++;
            if (g_ppp.echo_fails > g_ppp.cfg.echo_max_fail) {
                g_ppp.phase = ARKTCP_PPP_PHASE_TERMINATE;
            }
        }
    }
}

int arktcp_ppp_is_up(void)
{
    return (g_ppp.active && g_ppp.phase == ARKTCP_PPP_PHASE_UP) ? 1 : 0;
}

arktcp_netif_t *arktcp_ppp_netif(void)
{
    return g_ppp.active ? &g_ppp.netif : NULL;
}

void arktcp_ppp_status(arktcp_ppp_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->phase = g_ppp.phase;
    out->lcp_up = g_ppp.lcp_up;
    out->auth_done = g_ppp.auth_done;
    out->ipcp_up = g_ppp.ipcp_up;
    out->ip = g_ppp.ip;
    out->peer_ip = g_ppp.peer_ip;
    out->dns1 = g_ppp.dns1;
    out->dns2 = g_ppp.dns2;
    out->rx_frames = g_ppp.rx_frames;
    out->tx_frames = g_ppp.tx_frames;
    out->rx_errors = g_ppp.rx_errors;
    out->crc_errors = g_ppp.crc_errors;
    out->echo_fail = g_ppp.echo_fails;
}

#endif /* ARKTCP_CFG_PPP */

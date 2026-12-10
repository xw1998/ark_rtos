/**
* @file arktcp_util.c
* @brief 无状态工具实现。
*/
#include "arktcp_util.h"
#include "arktcp_pbuf.h"
#include "arktcp_port.h"

#include <string.h>

/* ---------------------------------------------------------------- */
/* Internet 校验和                                                   */
/* ---------------------------------------------------------------- */
uint16_t arktcp_csum(const void *data, uint32_t len, uint32_t sum)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t acc = sum;

    while (len > 1u) {
        acc += (uint32_t)((uint16_t)p[0] << 8) | (uint16_t)p[1];
        p += 2;
        len -= 2u;
        /* 防止 32 位累加溢出（每 16 位最多 65535，2^32/65535 后回绕，
         * 及时折叠可保证不丢进位） */
        if (acc & 0x80000000u) {
            acc = (acc & 0xFFFFu) + (acc >> 16);
        }
    }
    if (len & 1u) {
        acc += (uint32_t)((uint16_t)p[0] << 8);
    }
    while (acc >> 16) {
        acc = (acc & 0xFFFFu) + (acc >> 16);
    }
    return (uint16_t)(~acc & 0xFFFFu);
}

uint32_t arktcp_csum_pseudo(const arktcp_ip4_addr_t *src,
                            const arktcp_ip4_addr_t *dst,
                            uint8_t proto, uint16_t len)
{
    uint32_t sum = 0;
    sum += (src->addr >> 16) & 0xFFFFu;
    sum += src->addr & 0xFFFFu;
    sum += (dst->addr >> 16) & 0xFFFFu;
    sum += dst->addr & 0xFFFFu;
    sum += (uint32_t)proto;
    sum += (uint32_t)len;
    return sum;
}

uint16_t arktcp_csum_pbuf(const arktcp_pbuf_t *p, uint32_t sum)
{
    uint32_t acc = sum;
    const arktcp_pbuf_t *q;
    int odd = 0;
    uint8_t oddb = 0;

    for (q = p; q != NULL; q = q->next) {
        uint32_t len = q->len;
        const uint8_t *d = q->payload;
        while (len > 0u) {
            if (!odd) {
                oddb = *d++;
                odd = 1;
            } else {
                acc += (uint32_t)((uint16_t)oddb << 8) | (uint16_t)(*d++);
                odd = 0;
                if (acc & 0x80000000u) {
                    acc = (acc & 0xFFFFu) + (acc >> 16);
                }
            }
            len--;
        }
    }
    if (odd) {
        acc += (uint32_t)((uint16_t)oddb << 8);
    }
    while (acc >> 16) {
        acc = (acc & 0xFFFFu) + (acc >> 16);
    }
    return (uint16_t)(~acc & 0xFFFFu);
}

/* ---------------------------------------------------------------- */
/* CRC32（ISO-HDLC，多项式 0xEDB88320，反射实现）                     */
/* ---------------------------------------------------------------- */
uint32_t arktcp_crc32(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    uint32_t i;
    int b;

    for (i = 0; i < len; i++) {
        crc ^= p[i];
        for (b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
    }
    return ~crc;
}

/* ---------------------------------------------------------------- */
/* 随机数：xorshift32，仅用于 ISN/端口选择，不用于安全用途            */
/* ---------------------------------------------------------------- */
static uint32_t g_rand_state = 0x12345678u;

void arktcp_rand_seed(uint32_t seed)
{
    if (seed == 0u) {
        seed = 0x9E3779B9u;
    }
    g_rand_state = seed;
}

uint32_t arktcp_rand(void)
{
    uint32_t x = g_rand_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rand_state = x;
    return x;
}

static uint32_t g_next_id = 1u;

uint32_t arktcp_next_id(void)
{
    return g_next_id++;
}

/* ---------------------------------------------------------------- */
/* 地址辅助                                                          */
/* ---------------------------------------------------------------- */
int arktcp_ip4_addr_on_link(const arktcp_ip4_addr_t *addr,
                            const arktcp_ip4_addr_t *netif_ip,
                            const arktcp_ip4_addr_t *netmask)
{
    return ((addr->addr & netmask->addr) == (netif_ip->addr & netmask->addr)) ? 1 : 0;
}

int arktcp_ip4_addr_is_broadcast(const arktcp_ip4_addr_t *addr,
                                 const arktcp_ip4_addr_t *netif_ip,
                                 const arktcp_ip4_addr_t *netmask)
{
    if (addr->addr == ARKTCP_IP4_ADDR_BROADCAST) {
        return 1;
    }
    if (addr->addr == 0u) {
        return 0;
    }
    /* 定向广播：主机位全 1 且网络位匹配 */
    if ((addr->addr & ~netmask->addr) == ~netmask->addr &&
        (addr->addr & netmask->addr) == (netif_ip->addr & netmask->addr)) {
        return 1;
    }
    return 0;
}

uint16_t arktcp_strnlen(const char *s, uint16_t max)
{
    uint16_t n = 0;
    if (s == NULL) {
        return 0;
    }
    while (n < max && s[n] != '\0') {
        n++;
    }
    return n;
}

int arktcp_ip4_addr_is_multicast(const arktcp_ip4_addr_t *addr)
{
    return (addr != NULL && (addr->addr >> 28) == 0xEu) ? 1 : 0;
}

void arktcp_ip4_multicast_mac(const arktcp_ip4_addr_t *addr, uint8_t *mac)
{
    if (addr == NULL || mac == NULL) {
        return;
    }
    mac[0] = 0x01;
    mac[1] = 0x00;
    mac[2] = 0x5E;
    mac[3] = (uint8_t)((addr->addr >> 16) & 0x7Fu);
    mac[4] = (uint8_t)((addr->addr >> 8) & 0xFFu);
    mac[5] = (uint8_t)(addr->addr & 0xFFu);
}

/* ---------------------------------------------------------------- */
/* SHA-1（RFC 3174）与 Base64：WebSocket 握手摘要与编码用             */
/* ---------------------------------------------------------------- */
#define SHA1_ROL(v, n) (((v) << (n)) | ((v) >> (32 - (n))))

static void sha1_block(uint32_t h[5], const uint8_t blk[64])
{
    uint32_t w[80];
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
    uint32_t e;
    uint32_t t;
    uint32_t i;

    for (i = 0; i < 16; i++) {
        w[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) |
               ((uint32_t)blk[i * 4 + 2] << 8) | (uint32_t)blk[i * 4 + 3];
    }
    for (i = 16; i < 80; i++) {
        w[i] = SHA1_ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4];
    for (i = 0; i < 80; i++) {
        uint32_t f;
        uint32_t k;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        t = SHA1_ROL(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = SHA1_ROL(b, 30);
        b = a;
        a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

void arktcp_sha1(const void *data, uint32_t len, uint8_t out[20])
{
    uint32_t h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u,
                      0xC3D2E1F0u };
    const uint8_t *p = (const uint8_t *)data;
    uint8_t tail[128];
    uint32_t i;
    uint32_t rem;
    uint8_t *lp;

    for (i = 0; i + 64u <= len; i += 64u) {
        sha1_block(h, &p[i]);
    }
    rem = len - i;
    memset(tail, 0, sizeof(tail));
    if (rem > 0u) {
        memcpy(tail, &p[i], rem);
    }
    tail[rem] = 0x80u;
    /* 长度以 64 位大端写在最后 8 字节；rem>=56 时多占一块 */
    lp = (rem >= 56u) ? &tail[120] : &tail[56];
    {
        uint64_t bits = (uint64_t)len * 8u;

        lp[0] = (uint8_t)(bits >> 56);
        lp[1] = (uint8_t)(bits >> 48);
        lp[2] = (uint8_t)(bits >> 40);
        lp[3] = (uint8_t)(bits >> 32);
        lp[4] = (uint8_t)(bits >> 24);
        lp[5] = (uint8_t)(bits >> 16);
        lp[6] = (uint8_t)(bits >> 8);
        lp[7] = (uint8_t)bits;
    }
    sha1_block(h, tail);
    if (rem >= 56u) {
        sha1_block(h, &tail[64]);
    }
    for (i = 0; i < 5u; i++) {
        out[i * 4] = (uint8_t)(h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)h[i];
    }
}

static const char g_b64_tab[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int arktcp_base64_encode(const uint8_t *in, uint32_t inlen, char *out,
                         uint32_t cap)
{
    uint32_t need = ((inlen + 2u) / 3u) * 4u;
    uint32_t i;
    uint32_t o = 0;

    if (out == NULL || (in == NULL && inlen > 0u)) {
        return -1;
    }
    if (cap < need + 1u) {
        return -1;
    }
    for (i = 0; i + 2u < inlen; i += 3u) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) |
                     (uint32_t)in[i + 2];
        out[o++] = g_b64_tab[(v >> 18) & 0x3Fu];
        out[o++] = g_b64_tab[(v >> 12) & 0x3Fu];
        out[o++] = g_b64_tab[(v >> 6) & 0x3Fu];
        out[o++] = g_b64_tab[v & 0x3Fu];
    }
    if (i < inlen) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = g_b64_tab[(v >> 18) & 0x3Fu];
        if (i + 1u < inlen) {
            v |= (uint32_t)in[i + 1] << 8;
            out[o++] = g_b64_tab[(v >> 12) & 0x3Fu];
            out[o++] = g_b64_tab[(v >> 6) & 0x3Fu];
            out[o++] = '=';
        } else {
            out[o++] = g_b64_tab[(v >> 12) & 0x3Fu];
            out[o++] = '=';
            out[o++] = '=';
        }
    }
    out[o] = '\0';
    return (int)o;
}

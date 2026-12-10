/**
* @file arktcp_sha256.c
* @brief SHA-256（FIPS 180-4）、HMAC-SHA256（RFC 2104）、TLS 1.2 PRF（RFC 5246）。
*/
#include "arktcp_crypto.h"

#if ARKTCP_CFG_CRYPTO

#include <string.h>

static const uint32_t s_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

#define ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(arktcp_sha256_t *ctx, const uint8_t *p)
{
    uint32_t w[64];
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
    uint32_t e;
    uint32_t f;
    uint32_t g;
    uint32_t h;
    uint32_t i;

    for (i = 0; i < 16u; i++) {
        w[i] = ((uint32_t)p[4u * i] << 24) | ((uint32_t)p[4u * i + 1u] << 16) |
               ((uint32_t)p[4u * i + 2u] << 8) | (uint32_t)p[4u * i + 3u];
    }
    for (i = 16u; i < 64u; i++) {
        uint32_t s0 = ROTR(w[i - 15u], 7) ^ ROTR(w[i - 15u], 18) ^ (w[i - 15u] >> 3);
        uint32_t s1 = ROTR(w[i - 2u], 17) ^ ROTR(w[i - 2u], 19) ^ (w[i - 2u] >> 10);

        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    a = ctx->h[0]; b = ctx->h[1]; c = ctx->h[2]; d = ctx->h[3];
    e = ctx->h[4]; f = ctx->h[5]; g = ctx->h[6]; h = ctx->h[7];
    for (i = 0; i < 64u; i++) {
        uint32_t s1 = ROTR(e, 6) ^ ROTR(e, 11) ^ ROTR(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + s_k[i] + w[i];
        uint32_t s0 = ROTR(a, 2) ^ ROTR(a, 13) ^ ROTR(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;

        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->h[0] += a; ctx->h[1] += b; ctx->h[2] += c; ctx->h[3] += d;
    ctx->h[4] += e; ctx->h[5] += f; ctx->h[6] += g; ctx->h[7] += h;
}

void arktcp_sha256_init(arktcp_sha256_t *ctx)
{
    ctx->h[0] = 0x6a09e667u; ctx->h[1] = 0xbb67ae85u;
    ctx->h[2] = 0x3c6ef372u; ctx->h[3] = 0xa54ff53au;
    ctx->h[4] = 0x510e527fu; ctx->h[5] = 0x9b05688cu;
    ctx->h[6] = 0x1f83d9abu; ctx->h[7] = 0x5be0cd19u;
    ctx->total = 0u;
    ctx->buf_len = 0u;
}

void arktcp_sha256_update(arktcp_sha256_t *ctx, const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;

    if (ctx == NULL || (data == NULL && len > 0u)) {
        return;
    }
    ctx->total += len;
    while (len > 0u) {
        uint32_t n = ARKTCP_SHA256_BLOCK - ctx->buf_len;

        if (n > len) {
            n = len;
        }
        memcpy(&ctx->buf[ctx->buf_len], p, n);
        ctx->buf_len += n;
        p += n;
        len -= n;
        if (ctx->buf_len == ARKTCP_SHA256_BLOCK) {
            sha256_block(ctx, ctx->buf);
            ctx->buf_len = 0u;
        }
    }
}

void arktcp_sha256_final(arktcp_sha256_t *ctx, uint8_t out[ARKTCP_SHA256_LEN])
{
    uint64_t bits = ctx->total * 8u;
    uint8_t pad[8];
    uint32_t i;
    static const uint8_t one = 0x80u;
    static const uint8_t zero = 0x00u;

    arktcp_sha256_update(ctx, &one, 1u);
    while (ctx->buf_len != 56u) {
        arktcp_sha256_update(ctx, &zero, 1u);
    }
    for (i = 0; i < 8u; i++) {
        pad[i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    /* 直接写入缓冲并压块，避免修改 total 影响其他用途 */
    memcpy(&ctx->buf[56], pad, 8u);
    sha256_block(ctx, ctx->buf);
    ctx->buf_len = 0u;
    for (i = 0; i < 8u; i++) {
        out[4u * i + 0u] = (uint8_t)(ctx->h[i] >> 24);
        out[4u * i + 1u] = (uint8_t)(ctx->h[i] >> 16);
        out[4u * i + 2u] = (uint8_t)(ctx->h[i] >> 8);
        out[4u * i + 3u] = (uint8_t)ctx->h[i];
    }
}

void arktcp_sha256(const void *data, uint32_t len,
                   uint8_t out[ARKTCP_SHA256_LEN])
{
    arktcp_sha256_t ctx;

    arktcp_sha256_init(&ctx);
    arktcp_sha256_update(&ctx, data, len);
    arktcp_sha256_final(&ctx, out);
}

void arktcp_hmac_sha256_init(arktcp_hmac_sha256_t *ctx,
                             const uint8_t *key, uint32_t key_len)
{
    uint8_t k[ARKTCP_SHA256_BLOCK];
    uint8_t pad[ARKTCP_SHA256_BLOCK];
    uint32_t i;

    memset(k, 0, sizeof(k));
    if (key_len > ARKTCP_SHA256_BLOCK) {
        arktcp_sha256(key, key_len, k);
    } else if (key_len > 0u) {
        memcpy(k, key, key_len);
    }
    for (i = 0; i < ARKTCP_SHA256_BLOCK; i++) {
        pad[i] = (uint8_t)(k[i] ^ 0x36u);
    }
    arktcp_sha256_init(&ctx->inner);
    arktcp_sha256_update(&ctx->inner, pad, ARKTCP_SHA256_BLOCK);
    for (i = 0; i < ARKTCP_SHA256_BLOCK; i++) {
        pad[i] = (uint8_t)(k[i] ^ 0x5cu);
    }
    arktcp_sha256_init(&ctx->outer);
    arktcp_sha256_update(&ctx->outer, pad, ARKTCP_SHA256_BLOCK);
    memcpy(ctx->pad, pad, sizeof(pad));
    memset(k, 0, sizeof(k));
}

void arktcp_hmac_sha256_update(arktcp_hmac_sha256_t *ctx,
                               const void *data, uint32_t len)
{
    arktcp_sha256_update(&ctx->inner, data, len);
}

void arktcp_hmac_sha256_final(arktcp_hmac_sha256_t *ctx,
                              uint8_t out[ARKTCP_SHA256_LEN])
{
    uint8_t inner[ARKTCP_SHA256_LEN];

    arktcp_sha256_final(&ctx->inner, inner);
    arktcp_sha256_update(&ctx->outer, inner, sizeof(inner));
    arktcp_sha256_final(&ctx->outer, out);
    memset(inner, 0, sizeof(inner));
}

void arktcp_hmac_sha256(const uint8_t *key, uint32_t key_len,
                        const void *msg, uint32_t msg_len,
                        uint8_t out[ARKTCP_SHA256_LEN])
{
    arktcp_hmac_sha256_t ctx;

    arktcp_hmac_sha256_init(&ctx, key, key_len);
    arktcp_hmac_sha256_update(&ctx, msg, msg_len);
    arktcp_hmac_sha256_final(&ctx, out);
}

int arktcp_tls_prf_sha256(const uint8_t *secret, uint32_t secret_len,
                          const char *label,
                          const uint8_t *seed, uint32_t seed_len,
                          uint8_t *out, uint32_t out_len)
{
    uint8_t a[ARKTCP_SHA256_LEN];
    uint8_t tmp[ARKTCP_SHA256_LEN];
    uint8_t lbl[64];
    uint32_t lbl_len;
    arktcp_hmac_sha256_t h;
    uint32_t off = 0u;

    if (secret == NULL || label == NULL || out == NULL ||
        (seed == NULL && seed_len > 0u)) {
        return -1;
    }
    lbl_len = (uint32_t)strlen(label);
    if (lbl_len >= sizeof(lbl)) {
        return -1;
    }
    memcpy(lbl, label, lbl_len);

    /* A(1) = HMAC(secret, label || seed) */
    arktcp_hmac_sha256_init(&h, secret, secret_len);
    arktcp_hmac_sha256_update(&h, lbl, lbl_len);
    arktcp_hmac_sha256_update(&h, seed, seed_len);
    arktcp_hmac_sha256_final(&h, a);

    while (off < out_len) {
        uint32_t n;

        /* out += HMAC(secret, A(i) || label || seed) */
        arktcp_hmac_sha256_init(&h, secret, secret_len);
        arktcp_hmac_sha256_update(&h, a, sizeof(a));
        arktcp_hmac_sha256_update(&h, lbl, lbl_len);
        arktcp_hmac_sha256_update(&h, seed, seed_len);
        arktcp_hmac_sha256_final(&h, tmp);
        n = out_len - off;
        if (n > ARKTCP_SHA256_LEN) {
            n = ARKTCP_SHA256_LEN;
        }
        memcpy(&out[off], tmp, n);
        off += n;

        /* A(i+1) = HMAC(secret, A(i)) */
        arktcp_hmac_sha256_init(&h, secret, secret_len);
        arktcp_hmac_sha256_update(&h, a, sizeof(a));
        arktcp_hmac_sha256_final(&h, a);
    }
    memset(tmp, 0, sizeof(tmp));
    memset(a, 0, sizeof(a));
    return 0;
}

int arktcp_mem_equal_ct(const void *a, const void *b, uint32_t len)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    uint8_t diff = 0u;
    uint32_t i;

    for (i = 0; i < len; i++) {
        diff |= (uint8_t)(pa[i] ^ pb[i]);
    }
    return diff == 0u ? 1 : 0;
}

#else /* !ARKTCP_CFG_CRYPTO */

typedef int arktcp_sha256_unused_t;

#endif /* ARKTCP_CFG_CRYPTO */

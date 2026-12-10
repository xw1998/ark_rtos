/**
* @file arktcp_ccm.c
* @brief AES-CCM AEAD（RFC 3610），固定 L=3（12 字节 nonce），标签 8/16 字节。
*
* TLS 1.2 的 AES-CCM 密码套件（RFC 6655）使用 12 字节 nonce
* （4 字节 salt + 8 字节显式 nonce），因此 L = 15 - 12 = 3。
*/
#include "arktcp_crypto.h"

#if ARKTCP_CFG_CRYPTO

#include <string.h>

#define CCM_BLOCK 16u

/* 计算完整 16 字节 CBC-MAC。aad_len 必须 < 0xFF00（本栈 AAD 为 13 字节）。 */
static int ccm_mac(const arktcp_aes_t *aes, const uint8_t nonce[12],
                   uint8_t tag_len,
                   const uint8_t *aad, uint32_t aad_len,
                   const uint8_t *data, uint32_t data_len,
                   uint8_t tag[CCM_BLOCK])
{
    uint8_t x[CCM_BLOCK];
    uint8_t b[CCM_BLOCK];
    uint32_t i;
    uint32_t off;

    /* B0：Adata 标志 + M'=(M-2)/2 + L-1=2 */
    memset(b, 0, sizeof(b));
    b[0] = (uint8_t)((aad_len > 0u ? 0x40u : 0x00u) |
                     (uint8_t)(((tag_len - 2u) / 2u) << 3) | 2u);
    memcpy(&b[1], nonce, 12u);
    b[13] = (uint8_t)(data_len >> 16);
    b[14] = (uint8_t)(data_len >> 8);
    b[15] = (uint8_t)data_len;
    arktcp_aes_encrypt_block(aes, b, x);

    if (aad_len > 0u) {
        if (aad_len >= 0xFF00u) {
            return -1;
        }
        memset(b, 0, sizeof(b));
        b[0] = (uint8_t)(aad_len >> 8);
        b[1] = (uint8_t)aad_len;
        for (i = 0; i < 14u && i < aad_len; i++) {
            b[2u + i] = aad[i];
        }
        for (i = 0; i < CCM_BLOCK; i++) {
            b[i] ^= x[i];
        }
        arktcp_aes_encrypt_block(aes, b, x);
        off = 14u;
        while (off < aad_len) {
            uint32_t n = aad_len - off;

            if (n > CCM_BLOCK) {
                n = CCM_BLOCK;
            }
            memset(b, 0, sizeof(b));
            memcpy(b, &aad[off], n);
            for (i = 0; i < CCM_BLOCK; i++) {
                b[i] ^= x[i];
            }
            arktcp_aes_encrypt_block(aes, b, x);
            off += n;
        }
    }

    off = 0u;
    while (off < data_len) {
        uint32_t n = data_len - off;

        if (n > CCM_BLOCK) {
            n = CCM_BLOCK;
        }
        memset(b, 0, sizeof(b));
        memcpy(b, &data[off], n);
        for (i = 0; i < CCM_BLOCK; i++) {
            b[i] ^= x[i];
        }
        arktcp_aes_encrypt_block(aes, b, x);
        off += n;
    }
    memcpy(tag, x, CCM_BLOCK);
    memset(x, 0, sizeof(x));
    memset(b, 0, sizeof(b));
    return 0;
}

/* 生成计数器块 A_i 并加密，得到 16 字节密钥流。 */
static void ccm_ctr_block(const arktcp_aes_t *aes, const uint8_t nonce[12],
                          uint32_t i, uint8_t ks[CCM_BLOCK])
{
    uint8_t a[CCM_BLOCK];

    a[0] = 2u;                  /* L-1 = 2 */
    memcpy(&a[1], nonce, 12u);
    a[13] = (uint8_t)(i >> 16);
    a[14] = (uint8_t)(i >> 8);
    a[15] = (uint8_t)i;
    arktcp_aes_encrypt_block(aes, a, ks);
}

static void ccm_ctr_xor(const arktcp_aes_t *aes, const uint8_t nonce[12],
                        const uint8_t *in, uint32_t len, uint8_t *out)
{
    uint8_t ks[CCM_BLOCK];
    uint32_t ctr = 1u;
    uint32_t off = 0u;
    uint32_t i;

    while (off < len) {
        uint32_t n = len - off;

        if (n > CCM_BLOCK) {
            n = CCM_BLOCK;
        }
        ccm_ctr_block(aes, nonce, ctr++, ks);
        for (i = 0; i < n; i++) {
            out[off + i] = (uint8_t)(in[off + i] ^ ks[i]);
        }
        off += n;
    }
    memset(ks, 0, sizeof(ks));
}

static int ccm_setup(arktcp_aes_t *aes, const uint8_t *key, uint16_t key_bits,
                     uint8_t tag_len)
{
    if (key == NULL || (tag_len != 8u && tag_len != 16u)) {
        return -1;
    }
    return arktcp_aes_setkey(aes, key, key_bits);
}

int arktcp_ccm_encrypt(const uint8_t *key, uint16_t key_bits,
                       const uint8_t nonce[ARKTCP_CCM_NONCE_LEN],
                       const uint8_t *aad, uint32_t aad_len,
                       const uint8_t *plain, uint32_t plain_len,
                       uint8_t *out, uint8_t tag_len)
{
    arktcp_aes_t aes;
    uint8_t mac[CCM_BLOCK];
    uint8_t s0[CCM_BLOCK];
    uint32_t i;

    if (ccm_setup(&aes, key, key_bits, tag_len) != 0 || nonce == NULL ||
        (aad == NULL && aad_len > 0u) ||
        (plain == NULL && plain_len > 0u) || out == NULL) {
        return -1;
    }
    if (plain_len > 0xFFFFFFu) {
        return -1;
    }
    if (ccm_mac(&aes, nonce, tag_len, aad, aad_len, plain, plain_len, mac) != 0) {
        return -1;
    }
    ccm_ctr_xor(&aes, nonce, plain, plain_len, out);
    ccm_ctr_block(&aes, nonce, 0u, s0);
    for (i = 0; i < tag_len; i++) {
        out[plain_len + i] = (uint8_t)(mac[i] ^ s0[i]);
    }
    memset(mac, 0, sizeof(mac));
    memset(s0, 0, sizeof(s0));
    return 0;
}

int arktcp_ccm_decrypt(const uint8_t *key, uint16_t key_bits,
                       const uint8_t nonce[ARKTCP_CCM_NONCE_LEN],
                       const uint8_t *aad, uint32_t aad_len,
                       const uint8_t *in, uint32_t in_len,
                       const uint8_t *tag, uint8_t tag_len,
                       uint8_t *out)
{
    arktcp_aes_t aes;
    uint8_t mac[CCM_BLOCK];
    uint8_t s0[CCM_BLOCK];
    uint8_t want[CCM_BLOCK];
    uint32_t i;
    int ok;

    if (ccm_setup(&aes, key, key_bits, tag_len) != 0 || nonce == NULL ||
        tag == NULL || (aad == NULL && aad_len > 0u) ||
        (in == NULL && in_len > 0u) || out == NULL) {
        return -1;
    }
    if (in_len > 0xFFFFFFu) {
        return -1;
    }
    ccm_ctr_xor(&aes, nonce, in, in_len, out);
    if (ccm_mac(&aes, nonce, tag_len, aad, aad_len, out, in_len, mac) != 0) {
        memset(out, 0, in_len);
        return -1;
    }
    ccm_ctr_block(&aes, nonce, 0u, s0);
    memset(want, 0, sizeof(want));
    for (i = 0; i < tag_len; i++) {
        want[i] = (uint8_t)(mac[i] ^ s0[i]);
    }
    ok = arktcp_mem_equal_ct(want, tag, tag_len);
    if (ok != 1) {
        memset(out, 0, in_len);
    }
    memset(mac, 0, sizeof(mac));
    memset(s0, 0, sizeof(s0));
    memset(want, 0, sizeof(want));
    return ok == 1 ? 0 : -1;
}

int arktcp_ccm_open(const uint8_t *key, uint16_t key_bits,
                    const uint8_t nonce[ARKTCP_CCM_NONCE_LEN],
                    const uint8_t *aad, uint32_t aad_len,
                    const uint8_t *buf, uint32_t in_len, uint8_t tag_len,
                    uint8_t *out)
{
    if (buf == NULL || in_len < tag_len) {
        return -1;
    }
    return arktcp_ccm_decrypt(key, key_bits, nonce, aad, aad_len,
                              buf, in_len - tag_len,
                              &buf[in_len - tag_len], tag_len, out);
}

#else /* !ARKTCP_CFG_CRYPTO */

typedef int arktcp_ccm_unused_t;

#endif /* ARKTCP_CFG_CRYPTO */

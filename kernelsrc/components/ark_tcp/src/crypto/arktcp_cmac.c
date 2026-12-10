/**
* @file arktcp_cmac.c
* @brief AES-CMAC（NIST SP 800-38B），SMP 与 LoRaWAN 共用。
*
* 只依赖 AES-128/256 单块加密；纯函数、无状态、无动态内存。
*/
#include "arktcp_crypto.h"

#if ARKTCP_CFG_CRYPTO

#include <string.h>

/** 左移一位（大端 128 位），返回移出的最高位。 */
static uint8_t cmac_shift_left(uint8_t out[16], const uint8_t in[16])
{
    uint8_t i;
    uint8_t carry = (uint8_t)(in[0] >> 7);
    for (i = 0; i < 15u; i++) {
        out[i] = (uint8_t)((in[i] << 1) | (in[i + 1u] >> 7));
    }
    out[15] = (uint8_t)(in[15] << 1);
    return carry;
}

int arktcp_aes_cmac(const uint8_t *key, uint16_t key_bits,
                    const uint8_t *msg, uint32_t len, uint8_t out[16])
{
    arktcp_aes_t ctx;
    uint8_t zero[16];
    uint8_t l[16];
    uint8_t k1[16];
    uint8_t k2[16];
    uint8_t x[16];
    uint8_t blk[16];
    uint32_t n;
    uint32_t i;
    uint32_t j;
    uint32_t last_len;
    int complete;

    if (key == NULL || out == NULL) {
        return -1;
    }
    if (len > 0u && msg == NULL) {
        return -1;
    }
    if (arktcp_aes_setkey(&ctx, key, key_bits) != 0) {
        return -1;
    }

    memset(zero, 0, sizeof(zero));
    arktcp_aes_encrypt_block(&ctx, zero, l);

    (void)cmac_shift_left(k1, l);
    if ((l[0] & 0x80u) != 0u) {
        k1[15] ^= 0x87u;
    }
    (void)cmac_shift_left(k2, k1);
    if ((k1[0] & 0x80u) != 0u) {
        k2[15] ^= 0x87u;
    }

    /* 完整块数（不含最后一块）与最后一块长度 */
    n = (len + 15u) / 16u;
    if (n == 0u) {
        n = 1u;
    }
    complete = (len != 0u && (len % 16u) == 0u);
    last_len = complete ? 16u : (len % 16u);

    memset(x, 0, sizeof(x));
    for (i = 0; i + 1u < n; i++) {
        for (j = 0; j < 16u; j++) {
            x[j] ^= msg[i * 16u + j];
        }
        arktcp_aes_encrypt_block(&ctx, x, x);
    }

    memset(blk, 0, sizeof(blk));
    if (complete) {
        memcpy(blk, &msg[(n - 1u) * 16u], 16u);
        for (j = 0; j < 16u; j++) {
            blk[j] ^= k1[j];
        }
    } else {
        if (last_len > 0u) {
            memcpy(blk, &msg[(n - 1u) * 16u], last_len);
        }
        blk[last_len] = 0x80u;
        for (j = 0; j < 16u; j++) {
            blk[j] ^= k2[j];
        }
    }
    for (j = 0; j < 16u; j++) {
        x[j] ^= blk[j];
    }
    arktcp_aes_encrypt_block(&ctx, x, out);
    return 0;
}

#else /* !ARKTCP_CFG_CRYPTO */

/* 无加密后端时提供可链接的零功能桩：SMP/LoRaWAN 代码在关闭 CRYPTO 时
   仍会引用本符号，必须返回错误而不是让链接失败。 */
int arktcp_aes_cmac(const uint8_t *key, uint16_t key_bits,
                    const uint8_t *msg, uint32_t len, uint8_t out[16])
{
    (void)key; (void)key_bits; (void)msg; (void)len; (void)out;
    return -1;
}

#endif /* ARKTCP_CFG_CRYPTO */

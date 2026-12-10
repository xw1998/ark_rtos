/**
* @file arktcp_crypto.h
* @brief 内置密码学原语（AES / SHA-256 / HMAC / CCM / TLS 1.2 PRF）。
*
* 设计原则（与协议栈其余部分一致）：
*   - 纯 C99、零外部依赖、无动态内存、无浮点、无数据相关分支以外的秘密相关分支
*     （AES-Sbox 查表，属常见折中；如需抗缓存计时攻击请改用位置换实现）；
*   - 所有函数都是可重入的，状态由调用方提供的上下文结构持有；
*   - 失败一律返回 <0 且不写出部分结果（缓冲区可能被清零）。
*
* 用途：
*   - `arktcp_tls_builtin` 内置 TLS/DTLS 后端（PSK + AES-128-CCM）；
*   - 移植层也可直接用这些原语实现安全启动摘要、消息认证等。
*
* 总开关：`ARKTCP_CFG_CRYPTO=0` 时整个模块不编译（对应 .c 文件为空的存根）。
*/
#ifndef ARKTCP_CRYPTO_H
#define ARKTCP_CRYPTO_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- */
/* AES（128 / 256 位密钥，单块加密 + CTR 计数器模式）                  */
/* ---------------------------------------------------------------- */
/** AES 上下文。rk 为扩展密钥（AES-128 用前 44 字，AES-256 用 60 字）。 */
typedef struct arktcp_aes {
    uint32_t rk[60];
    uint8_t rounds;             /**< 10 = AES-128，14 = AES-256 */
} arktcp_aes_t;

/** 设置密钥。key_bits 只接受 128 或 256；其他值返回 -1。 */
int arktcp_aes_setkey(arktcp_aes_t *ctx, const uint8_t *key, uint16_t key_bits);

/** 单块加密（16 字节）。 */
void arktcp_aes_encrypt_block(const arktcp_aes_t *ctx,
                              const uint8_t in[16], uint8_t out[16]);

/**
 * CTR 模式原地加/解密：counter 为 16 字节初值（最后一 32 位按大端自增）。
 * 加解密相同；len 任意长度。counter 会被推进，调用方可连续加密多段。
 */
void arktcp_aes_ctr(const arktcp_aes_t *ctx, uint8_t counter[16],
                    uint8_t *buf, uint32_t len);

/* ---------------------------------------------------------------- */
/* SHA-256                                                          */
/* ---------------------------------------------------------------- */
#define ARKTCP_SHA256_LEN 32u
#define ARKTCP_SHA256_BLOCK 64u

typedef struct arktcp_sha256 {
    uint32_t h[8];
    uint64_t total;             /**< 已处理字节数 */
    uint8_t buf[ARKTCP_SHA256_BLOCK];
    uint32_t buf_len;
} arktcp_sha256_t;

void arktcp_sha256_init(arktcp_sha256_t *ctx);
void arktcp_sha256_update(arktcp_sha256_t *ctx, const void *data, uint32_t len);
void arktcp_sha256_final(arktcp_sha256_t *ctx, uint8_t out[ARKTCP_SHA256_LEN]);
/** 一次性摘要。 */
void arktcp_sha256(const void *data, uint32_t len,
                   uint8_t out[ARKTCP_SHA256_LEN]);

/* ---------------------------------------------------------------- */
/* HMAC-SHA256                                                      */
/* ---------------------------------------------------------------- */
void arktcp_hmac_sha256(const uint8_t *key, uint32_t key_len,
                        const void *msg, uint32_t msg_len,
                        uint8_t out[ARKTCP_SHA256_LEN]);

/** 增量 HMAC（长消息或流式场景）。 */
typedef struct arktcp_hmac_sha256 {
    arktcp_sha256_t inner;
    arktcp_sha256_t outer;
    uint8_t pad[ARKTCP_SHA256_BLOCK];
} arktcp_hmac_sha256_t;

void arktcp_hmac_sha256_init(arktcp_hmac_sha256_t *ctx,
                             const uint8_t *key, uint32_t key_len);
void arktcp_hmac_sha256_update(arktcp_hmac_sha256_t *ctx,
                               const void *data, uint32_t len);
void arktcp_hmac_sha256_final(arktcp_hmac_sha256_t *ctx,
                              uint8_t out[ARKTCP_SHA256_LEN]);

/* ---------------------------------------------------------------- */
/* TLS 1.2 PRF（P_SHA256，RFC 5246 §5）                              */
/* ---------------------------------------------------------------- */
/**
 * 计算 PRF(secret, label, seed) 的前 out_len 字节。
 * label 为 NUL 结尾 ASCII 字符串（内部按 label_len + seed 拼接）。
 * @return 0 成功，<0 参数错误。
 */
int arktcp_tls_prf_sha256(const uint8_t *secret, uint32_t secret_len,
                          const char *label,
                          const uint8_t *seed, uint32_t seed_len,
                          uint8_t *out, uint32_t out_len);

/* ---------------------------------------------------------------- */
/* AES-CCM（RFC 3610），TLS 记录层用 L=3（12 字节 nonce）             */
/* ---------------------------------------------------------------- */
#define ARKTCP_CCM_NONCE_LEN 12u

/**
 * CCM 加密（AEAD）：输出为密文（与明文等长）+ tag_len 字节认证标签。
 * 支持 tag_len = 8 / 16；key_bits = 128 / 256。
 * @return 0 成功，<0 参数错误。
 */
int arktcp_ccm_encrypt(const uint8_t *key, uint16_t key_bits,
                       const uint8_t nonce[ARKTCP_CCM_NONCE_LEN],
                       const uint8_t *aad, uint32_t aad_len,
                       const uint8_t *plain, uint32_t plain_len,
                       uint8_t *out, uint8_t tag_len);

/**
 * CCM 解密 + 认证：in 为密文，tag 为独立给出的认证标签。
 * 认证失败返回 -1 且不写出明文（输出缓冲先清零）。
 */
int arktcp_ccm_decrypt(const uint8_t *key, uint16_t key_bits,
                       const uint8_t nonce[ARKTCP_CCM_NONCE_LEN],
                       const uint8_t *aad, uint32_t aad_len,
                       const uint8_t *in, uint32_t in_len,
                       const uint8_t *tag, uint8_t tag_len,
                       uint8_t *out);

/**
 * 便利封装：密文后紧跟 tag（TLS 记录格式），一次性完成解密与认证。
 * `buf` 含 in_len 字节密文 + tag_len 字节标签。
 */
int arktcp_ccm_open(const uint8_t *key, uint16_t key_bits,
                    const uint8_t nonce[ARKTCP_CCM_NONCE_LEN],
                    const uint8_t *aad, uint32_t aad_len,
                    const uint8_t *buf, uint32_t in_len, uint8_t tag_len,
                    uint8_t *out);

/** 常量时间比较：相等返回 1，否则 0（用于比较标签/MAC）。 */
int arktcp_mem_equal_ct(const void *a, const void *b, uint32_t len);

/* ---------------------------------------------------------------- */
/* AES-CMAC（NIST SP 800-38B）                                       */
/* ---------------------------------------------------------------- */
/**
 * 计算 AES-CMAC。key_bits 只接受 128 / 256；len 为 0 时按单块空消息处理
 * （SMP 的 f4/f5/f6/g2 与 LoRaWAN MIC 都依赖这一语义）。
 * @return 0 成功，<0 参数错误。
 */
int arktcp_aes_cmac(const uint8_t *key, uint16_t key_bits,
                    const uint8_t *msg, uint32_t len, uint8_t out[16]);

/* ---------------------------------------------------------------- */
/* NIST P-256（secp256r1）ECDH                                       */
/* ---------------------------------------------------------------- */
/**
 * 由 32 字节大端私钥求公钥（未压缩点 X||Y，各 32 字节大端）。
 * 私钥必须满足 0 < d < n，否则返回 -1。
 */
int arktcp_p256_keypair(const uint8_t priv[32], uint8_t pub[64]);

/**
 * ECDH：shared_x = (d * Q).x，32 字节大端。
 * Q 不在曲线上或为无穷远点时返回 -1。
 */
int arktcp_p256_ecdh(const uint8_t priv[32], const uint8_t peer_pub[64],
                     uint8_t out_x[32]);

/** 校验公钥点是否在曲线上（1 = 合法，0 = 非法）。 */
int arktcp_p256_valid_pub(const uint8_t pub[64]);

/* ---------------------------------------------------------------- */
/* NIST P-256 ECDSA（TLS / X.509 证书验证）                          */
/* ---------------------------------------------------------------- */
/**
 * 验证 ECDSA 签名（DER 编码的 SEQUENCE{r,s}，只支持 SHA-256 摘要输入）。
 * @param pub     公钥 X||Y（各 32 字节大端，不含 0x04 前缀）
 * @param hash    消息的 SHA-256 摘要
 * @param sig_der DER 编码签名
 * @param sig_len 签名长度
 * @return 1 有效，0 无效，<0 参数/格式错误。
 */
int arktcp_p256_ecdsa_verify(const uint8_t pub[64], const uint8_t hash[32],
                             const uint8_t *sig_der, uint32_t sig_len);

/**
 * 生成 ECDSA 签名（DER 编码，SHA-256 摘要输入）。
 * 说明：nonce 取自 arktcp_rand()，用于测试/服务端角色；生产环境若需
 * 严格常量时间与 RFC 6979 确定性 nonce，请替换为专用实现。
 * @param sig_out 至少 80 字节
 * @return 0 成功，<0 失败。
 */
int arktcp_p256_ecdsa_sign(const uint8_t priv[32], const uint8_t hash[32],
                           uint8_t *sig_out, uint32_t *sig_len);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_CRYPTO_H */

/**
* @file arktcp_x509.h
* @brief 内置 X.509 v3 证书解析、名称匹配与 ECDSA(P-256/SHA-256) 链校验。
*
* 目标：让内置 TLS 后端在不依赖 OpenSSL/mbedTLS 的前提下完成服务器证书
* 认证（RFC 5280 + RFC 6125 主机名校验 + RFC 3279 ECDSA 签名）。
*
* 设计约束与协议栈其余部分一致：纯 C99、零外部依赖、无动态内存、无浮点。
* 证书与 CA 均以调用方持有的 DER 缓冲为准（只保存指针，不复制数据），
* 因此缓冲必须在整个 TLS 会话期间有效（通常为常量表）。
*
* 支持的算法范围（航天级子集，够用即止）：
*   - 公钥：id-ecPublicKey + prime256v1（P-256，未压缩点）；
*   - 签名：ecdsa-with-SHA256（1.2.840.10045.4.3.2）；
*   - 时间：UTCTime / GeneralizedTime（均要求 Z 结尾，秒精度）；
*   - 名称：subjectAltName 的 dNSName（优先）与 subject 的 CN（回退），
*     通配符仅允许出现在最左侧且只匹配单个标签（"*" 不匹配 "."）。
*
* 不支持的项（P-384/P-521、RSA、SHA-1 签名、证书吊销、名称约束、
* 策略映射等）按"校验失败"处理，不会静默放行。
*/
#ifndef ARKTCP_X509_H
#define ARKTCP_X509_H

#include "arktcp_types.h"
#include "arktcp_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

#if ARKTCP_CFG_X509

/** 解析结果（所有指针指向调用方提供的 DER 缓冲内部）。 */
typedef struct arktcp_x509_cert {
    const uint8_t *tbs;         /**< TBSCertificate 的完整 DER（含头）。 */
    uint32_t tbs_len;
    const uint8_t *sig;         /**< signatureValue 的 DER 内容（ECDSA-Sig-Value）。 */
    uint32_t sig_len;
    const uint8_t *pub;         /**< 未压缩公钥点 X || Y（64 字节，不含 0x04）。 */
    uint32_t pub_len;
    const uint8_t *issuer;      /**< issuer Name 的完整 DER。 */
    uint32_t issuer_len;
    const uint8_t *subject;     /**< subject Name 的完整 DER。 */
    uint32_t subject_len;
    int64_t not_before;         /**< 生效时间（Unix 秒，UTC）。 */
    int64_t not_after;          /**< 失效时间（Unix 秒，UTC）。 */
    uint8_t is_ca;              /**< basicConstraints 中 cA=TRUE 时为 1。 */
    int path_len;               /**< basicConstraints pathLen；-1 表示未限制。 */
    uint8_t has_san;            /**< 证书带 subjectAltName 扩展。 */
} arktcp_x509_cert_t;

/**
 * 解析 DER 证书。成功返回 0 并填充 out；格式/不支持算法返回 <0。
 * 只解析不校验签名。
 */
int arktcp_x509_parse(const uint8_t *der, uint32_t len, arktcp_x509_cert_t *out);

/** 校验有效期：now_sec 落在 [not_before, not_after] 内返回 1，否则 0。 */
int arktcp_x509_check_time(const arktcp_x509_cert_t *cert, int64_t now_sec);

/**
 * 主机名匹配（RFC 6125）：存在 SAN dNSName 时只匹配 SAN，否则回退 CN。
 * 返回 1 匹配，0 不匹配。
 */
int arktcp_x509_match_host(const arktcp_x509_cert_t *cert, const char *host);

/**
 * 用 CA 公钥（64 字节 X||Y）校验本证书的签名。
 * 返回 1 有效，0 无效，<0 参数/算法不支持。
 */
int arktcp_x509_verify_sig(const arktcp_x509_cert_t *cert,
                           const uint8_t ca_pub[64]);

/** 注册可信 CA（只保存 DER 指针）。成功返回 0；表满返回 <0。 */
int arktcp_x509_add_ca(const uint8_t *der, uint32_t len);

/** 清空可信 CA 表。 */
void arktcp_x509_clear_ca(void);

/**
 * 完整链校验：叶证书 -> 可信 CA（可经中间 CA）。
 * 依次校验：DER 解析、有效期、主机名、签名链、CA 标志与 pathLen。
 * 返回 1 通过，0 失败，<0 参数错误。
 */
int arktcp_x509_verify_chain(const uint8_t *leaf_der, uint32_t leaf_len,
                             const char *host, int64_t now_sec);

#else /* !ARKTCP_CFG_X509 */

int arktcp_x509_parse(const uint8_t *der, uint32_t len, void *out);
int arktcp_x509_verify_chain(const uint8_t *leaf_der, uint32_t leaf_len,
                             const char *host, int64_t now_sec);

#endif /* ARKTCP_CFG_X509 */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_X509_H */

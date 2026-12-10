/**
* @file arktcp_x509.c
* @brief X.509 v3 证书解析 / 名称匹配 / ECDSA(P-256/SHA-256) 链校验实现。
*
* 解析全部为"游标 + 边界检查"的线性扫描，任何畸形输入（超长长度域、
* 越界内容、嵌套过深）都返回 <0，不会读越界、不做递归。
*/
#include "arktcp_crypto.h"
#include "arktcp_x509.h"
#include "arktcp_cfg.h"

#if ARKTCP_CFG_X509

#include <string.h>

/* ---------------------------------------------------------------- */
/* DER 基础解析                                                      */
/* ---------------------------------------------------------------- */

/**
 * 读一个 TLV 头。
 * @param p     缓冲起点
 * @param avail 可用字节
 * @param tag   输出 tag
 * @param hdr   输出头长
 * @param clen  输出内容长度
 * @param total 输出整体长度（hdr + clen）
 * @return 0 成功，<0 格式错误或越界。
 */
static int der_hdr(const uint8_t *p, uint32_t avail, uint8_t *tag,
                   uint32_t *hdr, uint32_t *clen, uint32_t *total)
{
    uint32_t h;
    uint32_t n;

    if (avail < 2u) {
        return -1;
    }
    *tag = p[0];
    if ((p[1] & 0x80u) == 0u) {
        h = 2u;
        n = p[1];
    } else {
        uint32_t cnt = p[1] & 0x7Fu;
        uint32_t i;
        uint32_t v = 0u;

        if (cnt == 0u || cnt > 3u || avail < 2u + cnt) {
            return -1;
        }
        for (i = 0u; i < cnt; i++) {
            v = (v << 8) | p[2u + i];
        }
        if (v < 0x80u) {            /* 非最短长度编码，拒绝（防歧义） */
            return -1;
        }
        h = 2u + cnt;
        n = v;
    }
    if (h > avail || n > avail - h) {
        return -1;
    }
    *hdr = h;
    *clen = n;
    if (total != NULL) {
        *total = h + n;
    }
    return 0;
}

/* 从缓冲中取一个期望 tag 的 TLV，返回内容指针与长度，并推进 *off。 */
static int der_next(const uint8_t *buf, uint32_t len, uint32_t *off,
                    uint8_t want, const uint8_t **content, uint32_t *clen)
{
    uint8_t tag;
    uint32_t hdr;
    uint32_t n;
    uint32_t total;

    if (*off >= len) {
        return -1;
    }
    if (der_hdr(buf + *off, len - *off, &tag, &hdr, &n, &total) < 0) {
        return -1;
    }
    if (want != 0u && tag != want) {
        return -1;
    }
    if (content != NULL) {
        *content = buf + *off + hdr;
    }
    if (clen != NULL) {
        *clen = n;
    }
    *off += total;
    return 0;
}

/* 判断 OID 内容是否等于给定字节串 */
static int oid_is(const uint8_t *p, uint32_t len, const uint8_t *want,
                  uint32_t want_len)
{
    return len == want_len && memcmp(p, want, want_len) == 0;
}

/* ECDSA with SHA-256：1.2.840.10045.4.3.2 */
static const uint8_t c_oid_ecdsa_sha256[] = {
    0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02
};
/* id-ecPublicKey：1.2.840.10045.2.1 */
static const uint8_t c_oid_ec_pubkey[] = {
    0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01
};
/* prime256v1：1.2.840.10045.3.1.7 */
static const uint8_t c_oid_prime256v1[] = {
    0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07
};
/* subjectAltName：2.5.29.17 */
static const uint8_t c_oid_san[] = { 0x55, 0x1D, 0x11 };
/* basicConstraints：2.5.29.19 */
static const uint8_t c_oid_basic[] = { 0x55, 0x1D, 0x13 };
/* CN：2.5.4.3 */
static const uint8_t c_oid_cn[] = { 0x55, 0x04, 0x03 };

/* ---------------------------------------------------------------- */
/* 时间                                                              */
/* ---------------------------------------------------------------- */

/* 公历日期 -> 距 1970-01-01 的天数（Howard Hinnant 算法） */
static int64_t days_from_civil(int y, unsigned m, unsigned d)
{
    int64_t era;
    unsigned yoe;
    unsigned doy;
    unsigned doe;

    y -= (m <= 2u) ? 1 : 0;
    era = (int64_t)((y >= 0 ? y : y - 399) / 400);
    yoe = (unsigned)((int64_t)y - era * 400);
    doy = (153u * (m + (m > 2u ? (unsigned)-3 : 9u)) + 2u) / 5u + d - 1u;
    doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static int is_leap(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

static int parse_2d(const uint8_t *p)
{
    return (p[0] - '0') * 10 + (p[1] - '0');
}

static int time_to_sec(const uint8_t *p, uint32_t len, int64_t *out)
{
    int y;
    int mo;
    int d;
    int hh;
    int mm;
    int ss;
    int64_t days;

    if (len == 13u && p[12] == 'Z') {          /* UTCTime YYMMDDHHMMSSZ */
        int yy = parse_2d(p);

        y = (yy >= 50) ? 1900 + yy : 2000 + yy;
        mo = parse_2d(p + 2);
        d = parse_2d(p + 4);
        hh = parse_2d(p + 6);
        mm = parse_2d(p + 8);
        ss = parse_2d(p + 10);
    } else if (len == 15u && p[14] == 'Z') {   /* GeneralizedTime YYYYMMDDHHMMSSZ */
        y = parse_2d(p) * 100 + parse_2d(p + 2);
        mo = parse_2d(p + 4);
        d = parse_2d(p + 6);
        hh = parse_2d(p + 8);
        mm = parse_2d(p + 10);
        ss = parse_2d(p + 12);
    } else {
        return -1;
    }
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || hh > 23 || mm > 59 || ss > 60) {
        return -1;
    }
    {
        static const uint8_t mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        uint8_t dim = mdays[mo - 1];

        if (mo == 2 && is_leap(y)) {
            dim = 29u;
        }
        if (d > dim) {
            return -1;
        }
    }
    days = days_from_civil(y, (unsigned)mo, (unsigned)d);
    *out = days * 86400 + (int64_t)hh * 3600 + (int64_t)mm * 60 + ss;
    return 0;
}

/* ---------------------------------------------------------------- */
/* 名称与扩展                                                        */
/* ---------------------------------------------------------------- */

/* 在 Name（RDNSequence）中查找第一个 CN 的字符串值 */
static int name_find_cn(const uint8_t *name, uint32_t len,
                        const uint8_t **out, uint32_t *out_len)
{
    uint32_t off = 0u;
    const uint8_t *rdns;
    uint32_t rdns_len;

    if (der_next(name, len, &off, 0x30u, &rdns, &rdns_len) < 0) {
        return -1;
    }
    off = 0u;
    while (off < rdns_len) {
        const uint8_t *set;
        uint32_t set_len;
        uint32_t soff = 0u;

        if (der_next(rdns, rdns_len, &off, 0x31u, &set, &set_len) < 0) {
            return -1;
        }
        while (soff < set_len) {
            const uint8_t *ava;
            uint32_t ava_len;
            uint32_t aoff = 0u;
            const uint8_t *oid;
            uint32_t oid_len;
            uint8_t tag;
            uint32_t hdr;
            uint32_t vlen;

            if (der_next(set, set_len, &soff, 0x30u, &ava, &ava_len) < 0) {
                return -1;
            }
            if (der_next(ava, ava_len, &aoff, 0x06u, &oid, &oid_len) < 0) {
                return -1;
            }
            if (aoff >= ava_len) {
                return -1;
            }
            if (der_hdr(ava + aoff, ava_len - aoff, &tag, &hdr, &vlen, NULL) < 0) {
                return -1;
            }
            if (oid_is(oid, oid_len, c_oid_cn, sizeof(c_oid_cn))) {
                if (tag != 0x0Cu && tag != 0x13u && tag != 0x16u && tag != 0x14u) {
                    return -1;
                }
                *out = ava + aoff + hdr;
                *out_len = vlen;
                return 1;
            }
            aoff += hdr + vlen;
        }
    }
    return 0;
}

/* 域名模式匹配：仅允许最左侧单个 "*" 标签 */
static int dns_match(const uint8_t *pat, uint32_t plen, const char *host)
{
    uint32_t hlen = (uint32_t)strlen(host);
    uint32_t i;

    if (plen == 0u || hlen == 0u) {
        return 0;
    }
    if (pat[0] == '*' && plen > 2u && pat[1] == '.') {
        /* 通配符匹配剩余部分，且左侧标签必须存在且不含 '.' */
        uint32_t rest = plen - 1u;      /* ".example.com" */

        if (hlen <= rest || hlen - rest > 63u) {
            return 0;
        }
        {
            uint32_t left = hlen - rest;
            uint32_t k;

            for (k = 0u; k < left; k++) {
                if (host[k] == '.') {
                    return 0;
                }
            }
        }
        for (i = 1u; i < plen; i++) {
            uint8_t a = pat[i];
            uint8_t b = (uint8_t)host[hlen - rest + i - 1u];

            if (a >= 'A' && a <= 'Z') {
                a = (uint8_t)(a + 32);
            }
            if (b >= 'A' && b <= 'Z') {
                b = (uint8_t)(b + 32);
            }
            if (a != b) {
                return 0;
            }
        }
        return 1;
    }
    if (plen == hlen) {
        for (i = 0u; i < plen; i++) {
            uint8_t a = pat[i];
            uint8_t b = (uint8_t)host[i];

            if (a >= 'A' && a <= 'Z') {
                a = (uint8_t)(a + 32);
            }
            if (b >= 'A' && b <= 'Z') {
                b = (uint8_t)(b + 32);
            }
            if (a != b) {
                return 0;
            }
        }
        return 1;
    }
    return 0;
}

/* 遍历 SAN 扩展内容（GeneralNames SEQUENCE），匹配 dNSName */
static int san_match(const uint8_t *san, uint32_t len, const char *host)
{
    uint32_t off = 0u;
    const uint8_t *seq;
    uint32_t seq_len;

    if (der_next(san, len, &off, 0x30u, &seq, &seq_len) < 0) {
        return -1;
    }
    off = 0u;
    while (off < seq_len) {
        uint8_t tag;
        uint32_t hdr;
        uint32_t vlen;
        const uint8_t *v;

        if (der_hdr(seq + off, seq_len - off, &tag, &hdr, &vlen, NULL) < 0) {
            return -1;
        }
        v = seq + off + hdr;
        if (tag == 0x82u && dns_match(v, vlen, host)) {
            return 1;
        }
        off += hdr + vlen;
    }
    return 0;
}

/* 解析 extensions（[3] 的内容 = SEQUENCE OF Extension） */
static int parse_extensions(const uint8_t *ext, uint32_t len,
                            arktcp_x509_cert_t *out)
{
    uint32_t off = 0u;
    const uint8_t *seq;
    uint32_t seq_len;

    if (der_next(ext, len, &off, 0x30u, &seq, &seq_len) < 0) {
        return -1;
    }
    off = 0u;
    while (off < seq_len) {
        const uint8_t *e;
        uint32_t e_len;
        uint32_t eoff = 0u;
        const uint8_t *oid;
        uint32_t oid_len;

        if (der_next(seq, seq_len, &off, 0x30u, &e, &e_len) < 0) {
            return -1;
        }
        if (der_next(e, e_len, &eoff, 0x06u, &oid, &oid_len) < 0) {
            return -1;
        }
        if (eoff < e_len && e[eoff] == 0x01u) {     /* critical BOOLEAN */
            uint8_t tag;
            uint32_t hdr;
            uint32_t vlen;

            if (der_hdr(e + eoff, e_len - eoff, &tag, &hdr, &vlen, NULL) < 0) {
                return -1;
            }
            eoff += hdr + vlen;
        }
        if (eoff >= e_len) {
            return -1;
        }
        {
            uint8_t tag;
            uint32_t hdr;
            uint32_t vlen;
            const uint8_t *val;

            if (der_hdr(e + eoff, e_len - eoff, &tag, &hdr, &vlen, NULL) < 0) {
                return -1;
            }
            if (tag != 0x04u) {
                return -1;
            }
            val = e + eoff + hdr;

            if (oid_is(oid, oid_len, c_oid_san, sizeof(c_oid_san))) {
                out->has_san = 1u;
            } else if (oid_is(oid, oid_len, c_oid_basic, sizeof(c_oid_basic))) {
                /* SEQUENCE { cA BOOLEAN DEFAULT FALSE, pathLen INTEGER OPTIONAL } */
                uint32_t boff = 0u;
                const uint8_t *bs;
                uint32_t bs_len;

                if (der_next(val, vlen, &boff, 0x30u, &bs, &bs_len) < 0) {
                    return -1;
                }
                boff = 0u;
                if (boff < bs_len && bs[boff] == 0x01u) {
                    uint8_t t2;
                    uint32_t h2;
                    uint32_t l2;

                    if (der_hdr(bs + boff, bs_len - boff, &t2, &h2, &l2, NULL) < 0) {
                        return -1;
                    }
                    if (l2 == 1u && (bs[boff + h2] & 0xFFu) != 0u) {
                        out->is_ca = 1u;
                    }
                    boff += h2 + l2;
                }
                if (boff < bs_len && bs[boff] == 0x02u) {
                    uint8_t t2;
                    uint32_t h2;
                    uint32_t l2;
                    uint32_t k;
                    int v = 0;

                    if (der_hdr(bs + boff, bs_len - boff, &t2, &h2, &l2, NULL) < 0) {
                        return -1;
                    }
                    if (l2 > 4u) {
                        return -1;
                    }
                    for (k = 0u; k < l2; k++) {
                        v = (v << 8) | bs[boff + h2 + k];
                    }
                    out->path_len = v;
                }
            }
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* 解析                                                              */
/* ---------------------------------------------------------------- */

int arktcp_x509_parse(const uint8_t *der, uint32_t len, arktcp_x509_cert_t *out)
{
    uint32_t off = 0u;
    const uint8_t *cert;
    uint32_t cert_len;
    const uint8_t *tbs;
    uint32_t tbs_len;
    const uint8_t *sig_alg;
    uint32_t sig_alg_len;
    const uint8_t *sig_bits;
    uint32_t sig_bits_len;
    uint32_t toff = 0u;

    if (der == NULL || out == NULL) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->path_len = -1;

    /* Certificate ::= SEQUENCE { tbs, sigAlg, sigValue } */
    if (der_next(der, len, &off, 0x30u, &cert, &cert_len) < 0) {
        return -1;
    }
    {
        uint32_t coff = 0u;
        uint8_t tag;
        uint32_t hdr;
        uint32_t vlen;

        /* tbsCertificate（记录完整 DER：头 + 内容） */
        if (coff >= cert_len) {
            return -1;
        }
        if (der_hdr(cert + coff, cert_len - coff, &tag, &hdr, &vlen, NULL) < 0) {
            return -1;
        }
        out->tbs = cert + coff;
        out->tbs_len = hdr + vlen;
        tbs = cert + coff + hdr;
        tbs_len = vlen;
        coff += out->tbs_len;

        /* signatureAlgorithm */
        if (der_next(cert, cert_len, &coff, 0x30u, &sig_alg, &sig_alg_len) < 0) {
            return -1;
        }
        {
            uint32_t aoff = 0u;
            const uint8_t *oid;
            uint32_t oid_len;

            if (der_next(sig_alg, sig_alg_len, &aoff, 0x06u, &oid, &oid_len) < 0) {
                return -1;
            }
            if (!oid_is(oid, oid_len, c_oid_ecdsa_sha256,
                        sizeof(c_oid_ecdsa_sha256))) {
                return -2;      /* 不支持的签名算法 */
            }
        }

        /* signatureValue BIT STRING（首字节 unused bits 必须为 0） */
        if (der_next(cert, cert_len, &coff, 0x03u, &sig_bits, &sig_bits_len) < 0) {
            return -1;
        }
        if (sig_bits_len < 2u || sig_bits[0] != 0u) {
            return -1;
        }
        out->sig = sig_bits + 1;
        out->sig_len = sig_bits_len - 1u;
    }

    /* TBSCertificate 逐项 */
    if (toff < tbs_len && tbs[toff] == 0xA0u) {         /* version */
        const uint8_t *v;
        uint32_t vl;

        if (der_next(tbs, tbs_len, &toff, 0xA0u, &v, &vl) < 0) {
            return -1;
        }
    }
    if (der_next(tbs, tbs_len, &toff, 0x02u, NULL, NULL) < 0) {  /* serial */
        return -1;
    }
    if (der_next(tbs, tbs_len, &toff, 0x30u, NULL, NULL) < 0) {  /* signature */
        return -1;
    }
    {
        const uint8_t *v;
        uint32_t vl;
        uint32_t start = toff;

        if (der_next(tbs, tbs_len, &toff, 0x30u, &v, &vl) < 0) { /* issuer */
            return -1;
        }
        out->issuer = tbs + start;
        out->issuer_len = toff - start;
    }
    {
        const uint8_t *v;
        uint32_t vl;
        uint32_t voff = 0u;
        uint8_t tag;
        uint32_t hdr;
        uint32_t vlen;

        if (der_next(tbs, tbs_len, &toff, 0x30u, &v, &vl) < 0) { /* validity */
            return -1;
        }
        if (der_hdr(v, vl, &tag, &hdr, &vlen, NULL) < 0) {
            return -1;
        }
        if (tag != 0x17u && tag != 0x18u) {
            return -1;
        }
        if (time_to_sec(v + hdr, vlen, &out->not_before) < 0) {
            return -1;
        }
        voff = hdr + vlen;
        if (der_hdr(v + voff, vl - voff, &tag, &hdr, &vlen, NULL) < 0) {
            return -1;
        }
        if (tag != 0x17u && tag != 0x18u) {
            return -1;
        }
        if (time_to_sec(v + voff + hdr, vlen, &out->not_after) < 0) {
            return -1;
        }
    }
    {
        const uint8_t *v;
        uint32_t vl;
        uint32_t start = toff;

        if (der_next(tbs, tbs_len, &toff, 0x30u, &v, &vl) < 0) { /* subject */
            return -1;
        }
        out->subject = tbs + start;
        out->subject_len = toff - start;
    }
    {
        const uint8_t *spki;
        uint32_t spki_len;
        uint32_t soff = 0u;
        const uint8_t *alg;
        uint32_t alg_len;
        const uint8_t *bits;
        uint32_t bits_len;

        if (der_next(tbs, tbs_len, &toff, 0x30u, &spki, &spki_len) < 0) {
            return -1;
        }
        if (der_next(spki, spki_len, &soff, 0x30u, &alg, &alg_len) < 0) {
            return -1;
        }
        {
            uint32_t aoff = 0u;
            const uint8_t *oid;
            uint32_t oid_len;
            const uint8_t *curve;
            uint32_t curve_len;

            if (der_next(alg, alg_len, &aoff, 0x06u, &oid, &oid_len) < 0) {
                return -1;
            }
            if (!oid_is(oid, oid_len, c_oid_ec_pubkey, sizeof(c_oid_ec_pubkey))) {
                return -2;
            }
            if (der_next(alg, alg_len, &aoff, 0x06u, &curve, &curve_len) < 0) {
                return -2;
            }
            if (!oid_is(curve, curve_len, c_oid_prime256v1,
                        sizeof(c_oid_prime256v1))) {
                return -2;
            }
        }
        if (der_next(spki, spki_len, &soff, 0x03u, &bits, &bits_len) < 0) {
            return -1;
        }
        if (bits_len != 66u || bits[0] != 0u || bits[1] != 0x04u) {
            return -1;
        }
        out->pub = bits + 2;
        out->pub_len = 64u;
    }
    /* 可选 [3] extensions */
    while (toff < tbs_len) {
        uint8_t tag;
        uint32_t hdr;
        uint32_t vlen;
        const uint8_t *v;

        if (der_hdr(tbs + toff, tbs_len - toff, &tag, &hdr, &vlen, NULL) < 0) {
            return -1;
        }
        v = tbs + toff + hdr;
        if (tag == 0xA3u) {
            if (parse_extensions(v, vlen, out) < 0) {
                return -1;
            }
        }
        toff += hdr + vlen;
    }

    if (out->not_after < out->not_before) {
        return -1;
    }
    return 0;
}

int arktcp_x509_check_time(const arktcp_x509_cert_t *cert, int64_t now_sec)
{
    if (cert == NULL) {
        return 0;
    }
    return (now_sec >= cert->not_before && now_sec <= cert->not_after) ? 1 : 0;
}

int arktcp_x509_match_host(const arktcp_x509_cert_t *cert, const char *host)
{
    if (cert == NULL || host == NULL) {
        return 0;
    }
    /* 有 SAN 时只认 SAN（RFC 6125 §6.4.4） */
    if (cert->has_san) {
        const uint8_t *tbs = cert->tbs;
        uint32_t tbs_len = cert->tbs_len;
        uint32_t hdr;
        uint32_t vlen;
        uint8_t tag;
        uint32_t p = 0u;

        /* 复用 parse 路径重新定位 [3]：逐项跳过，遇到 0xA3 解析 SAN */
        if (der_hdr(tbs, tbs_len, &tag, &hdr, &vlen, NULL) < 0) {
            return 0;
        }
        (void)tag;
        p = hdr;
        while (p < hdr + vlen) {
            uint8_t t2;
            uint32_t h2;
            uint32_t l2;

            if (der_hdr(tbs + p, hdr + vlen - p, &t2, &h2, &l2, NULL) < 0) {
                return 0;
            }
            if (t2 == 0xA3u) {
                /* 内容 = SEQUENCE OF Extension，找 SAN 的 OCTET STRING */
                const uint8_t *ext = tbs + p + h2;
                uint32_t ext_len = l2;
                uint32_t eoff = 0u;
                const uint8_t *seq;
                uint32_t seq_len;

                if (der_next(ext, ext_len, &eoff, 0x30u, &seq, &seq_len) < 0) {
                    return 0;
                }
                eoff = 0u;
                while (eoff < seq_len) {
                    const uint8_t *e;
                    uint32_t e_len;
                    uint32_t xoff = 0u;
                    const uint8_t *oid;
                    uint32_t oid_len;

                    if (der_next(seq, seq_len, &eoff, 0x30u, &e, &e_len) < 0) {
                        return 0;
                    }
                    if (der_next(e, e_len, &xoff, 0x06u, &oid, &oid_len) < 0) {
                        return 0;
                    }
                    if (xoff < e_len && e[xoff] == 0x01u) {
                        uint8_t t3;
                        uint32_t h3;
                        uint32_t l3;

                        if (der_hdr(e + xoff, e_len - xoff, &t3, &h3, &l3, NULL) < 0) {
                            return 0;
                        }
                        xoff += h3 + l3;
                    }
                    if (xoff >= e_len) {
                        return 0;
                    }
                    {
                        uint8_t t3;
                        uint32_t h3;
                        uint32_t l3;

                        if (der_hdr(e + xoff, e_len - xoff, &t3, &h3, &l3, NULL) < 0) {
                            return 0;
                        }
                        if (t3 != 0x04u) {
                            return 0;
                        }
                        if (oid_is(oid, oid_len, c_oid_san, sizeof(c_oid_san))) {
                            int r = san_match(e + xoff + h3, l3, host);

                            return (r == 1) ? 1 : 0;
                        }
                    }
                }
                return 0;
            }
            p += h2 + l2;
        }
        return 0;
    }
    {
        const uint8_t *cn;
        uint32_t cn_len;
        int r = name_find_cn(cert->subject, cert->subject_len, &cn, &cn_len);

        if (r != 1) {
            return 0;
        }
        return dns_match(cn, cn_len, host);
    }
}

int arktcp_x509_verify_sig(const arktcp_x509_cert_t *cert,
                           const uint8_t ca_pub[64])
{
    uint8_t hash[32];

    if (cert == NULL || ca_pub == NULL || cert->tbs == NULL || cert->sig == NULL) {
        return -1;
    }
    arktcp_sha256(cert->tbs, cert->tbs_len, hash);
    return arktcp_p256_ecdsa_verify(ca_pub, hash, cert->sig, cert->sig_len);
}

/* ---------------------------------------------------------------- */
/* 可信 CA 表与链校验                                                */
/* ---------------------------------------------------------------- */

static const uint8_t *g_ca_der[ARKTCP_CFG_X509_MAX_CA];
static uint32_t g_ca_len[ARKTCP_CFG_X509_MAX_CA];
static uint8_t g_ca_count;

int arktcp_x509_add_ca(const uint8_t *der, uint32_t len)
{
    if (der == NULL || len == 0u) {
        return -1;
    }
    if (g_ca_count >= (uint8_t)ARKTCP_CFG_X509_MAX_CA) {
        return -1;
    }
    g_ca_der[g_ca_count] = der;
    g_ca_len[g_ca_count] = len;
    g_ca_count++;
    return 0;
}

void arktcp_x509_clear_ca(void)
{
    g_ca_count = 0u;
}

/* 在 CA 表中找“subject == issuer”的证书，并校验签名 */
static int find_issuer(const arktcp_x509_cert_t *cur, arktcp_x509_cert_t *ca_out)
{
    uint8_t i;

    for (i = 0u; i < g_ca_count; i++) {
        arktcp_x509_cert_t ca;
        uint8_t pub[64];

        if (arktcp_x509_parse(g_ca_der[i], g_ca_len[i], &ca) != 0) {
            continue;
        }
        if (ca.subject_len != cur->issuer_len ||
            memcmp(ca.subject, cur->issuer, cur->issuer_len) != 0) {
            continue;
        }
        memcpy(pub, ca.pub, 64u);
        if (arktcp_p256_valid_pub(pub) != 1) {
            continue;
        }
        if (arktcp_x509_verify_sig(cur, pub) != 1) {
            continue;
        }
        *ca_out = ca;
        return 1;
    }
    return 0;
}

int arktcp_x509_verify_chain(const uint8_t *leaf_der, uint32_t leaf_len,
                             const char *host, int64_t now_sec)
{
    arktcp_x509_cert_t cur;
    uint8_t depth = 0u;
    uint8_t intermediates = 0u;

    if (leaf_der == NULL || leaf_len == 0u) {
        return -1;
    }
    if (arktcp_x509_parse(leaf_der, leaf_len, &cur) != 0) {
        return 0;
    }
    if (!arktcp_x509_check_time(&cur, now_sec)) {
        return 0;
    }
    if (host != NULL && arktcp_x509_match_host(&cur, host) != 1) {
        return 0;
    }
    for (;;) {
        arktcp_x509_cert_t ca;

        if (depth++ >= (uint8_t)ARKTCP_CFG_X509_MAX_DEPTH) {
            return 0;
        }
        if (!find_issuer(&cur, &ca)) {
            return 0;
        }
        /* 签发者必须是 CA；pathLen 约束中间 CA 数量 */
        if (ca.is_ca != 1u) {
            return 0;
        }
        if (ca.path_len >= 0 && (int)intermediates > ca.path_len) {
            return 0;
        }
        if (!arktcp_x509_check_time(&ca, now_sec)) {
            return 0;
        }
        /* 自签名根：再验一次自身签名，确认根证书未被伪造 */
        if (ca.issuer_len == ca.subject_len &&
            memcmp(ca.issuer, ca.subject, ca.subject_len) == 0) {
            uint8_t pub[64];

            memcpy(pub, ca.pub, 64u);
            return (arktcp_x509_verify_sig(&ca, pub) == 1) ? 1 : 0;
        }
        intermediates++;
        cur = ca;
    }
}

#else /* !ARKTCP_CFG_X509 */

#include <stddef.h>

int arktcp_x509_parse(const uint8_t *der, uint32_t len, void *out)
{
    (void)der;
    (void)len;
    (void)out;
    return -1;
}

int arktcp_x509_verify_chain(const uint8_t *leaf_der, uint32_t leaf_len,
                             const char *host, int64_t now_sec)
{
    (void)leaf_der;
    (void)leaf_len;
    (void)host;
    (void)now_sec;
    return -1;
}

#endif /* ARKTCP_CFG_X509 */

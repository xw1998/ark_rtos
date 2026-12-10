/**
* @file arktcp_inet.c
* @brief 地址字符串转换（手写实现，不依赖 libc 的 inet_* / sprintf）。
*/
#include "arktcp.h"
#include "arktcp_inet.h"

#include <string.h>

#if ARKTCP_CFG_INET_UTIL

/* ---------------------------------------------------------------- */
/* 工具                                                              */
/* ---------------------------------------------------------------- */
static int inet_hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return (int)(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return (int)(c - 'a') + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return (int)(c - 'A') + 10;
    }
    return -1;
}

/* 8 位无符号转十进制（无 sprintf），返回写入字符数 */
static int inet_u8_dec(char *dst, uint8_t v)
{
    char tmp[3];
    int n = 0;
    int i;

    if (v >= 100u) {
        tmp[n++] = (char)('0' + (v / 100u));
        v = (uint8_t)(v % 100u);
        tmp[n++] = (char)('0' + (v / 10u));
        tmp[n++] = (char)('0' + (v % 10u));
    } else if (v >= 10u) {
        tmp[n++] = (char)('0' + (v / 10u));
        tmp[n++] = (char)('0' + (v % 10u));
    } else {
        tmp[n++] = (char)('0' + v);
    }
    for (i = 0; i < n; i++) {
        dst[i] = tmp[i];
    }
    return n;
}

/* 16 位十六进制（小写，无前导 0），返回写入字符数 */
static int inet_u16_hex(char *dst, uint16_t v)
{
    static const char hex[] = "0123456789abcdef";
    char tmp[4];
    int n = 0;
    int i;

    if (v == 0u) {
        dst[0] = '0';
        return 1;
    }
    while (v != 0u) {
        tmp[n++] = hex[v & 0xFu];
        v = (uint16_t)(v >> 4);
    }
    for (i = 0; i < n; i++) {
        dst[i] = tmp[n - 1 - i];
    }
    return n;
}

/* ---------------------------------------------------------------- */
/* IPv4                                                              */
/* ---------------------------------------------------------------- */
static int inet_pton4(const char *src, uint8_t *dst)
{
    const char *p = src;
    uint32_t val = 0;
    int digits = 0;
    int n = 0;

    if (p == NULL) {
        return 0;
    }
    for (;;) {
        if (*p >= '0' && *p <= '9') {
            if (digits == 0) {
                val = 0;
            }
            if (++digits > 3) {
                return 0;
            }
            val = val * 10u + (uint32_t)(*p - '0');
            if (val > 255u) {
                return 0;
            }
            p++;
        } else if (*p == '.') {
            if (digits == 0 || n >= 3) {
                return 0;
            }
            dst[n++] = (uint8_t)val;
            digits = 0;
            p++;
        } else if (*p == '\0') {
            if (digits == 0 || n != 3) {
                return 0;
            }
            dst[n] = (uint8_t)val;
            return 1;
        } else {
            return 0;
        }
    }
}

static const char *inet_ntop4(const uint8_t *src, char *dst, uint32_t size)
{
    uint32_t need = 15u + 1u;   /* "255.255.255.255" + NUL */
    int pos = 0;
    int i;

    if (src == NULL || dst == NULL || size < need) {
        return NULL;
    }
    for (i = 0; i < 4; i++) {
        if (i != 0) {
            dst[pos++] = '.';
        }
        pos += inet_u8_dec(dst + pos, src[i]);
    }
    dst[pos] = '\0';
    return dst;
}

/* ---------------------------------------------------------------- */
/* IPv6                                                              */
/* ---------------------------------------------------------------- */
static int inet_pton6(const char *src, uint8_t *out)
{
    uint16_t groups[8];
    int ngroups = 0;
    int compress_at = -1;
    const char *p = src;
    int i;

    if (src == NULL || *src == '\0') {
        return 0;
    }
    if (*p == ':') {
        if (p[1] != ':') {
            return 0;
        }
        compress_at = 0;
        p += 2;
        if (*p == '\0') {
            memset(out, 0, 16);
            return 1;
        }
    }
    while (*p != '\0') {
        /* 先尝试把剩余部分当 IPv4 尾段（含 3 个点） */
        {
            const char *r = p;
            int dots = 0;
            while (*r != '\0' &&
                   (*r == '.' || (*r >= '0' && *r <= '9'))) {
                if (*r == '.') {
                    dots++;
                }
                r++;
            }
            if (dots == 3) {
                uint8_t v4[4];
                if (!inet_pton4(p, v4) || ngroups > 6) {
                    return 0;
                }
                groups[ngroups++] = (uint16_t)(((uint16_t)v4[0] << 8) | v4[1]);
                groups[ngroups++] = (uint16_t)(((uint16_t)v4[2] << 8) | v4[3]);
                p = r;
                break;
            }
        }
        {
            uint32_t val = 0;
            int digits = 0;
            while (*p != '\0' && *p != ':') {
                int hv = inet_hexval(*p);
                if (hv < 0) {
                    return 0;
                }
                val = (val << 4) | (uint32_t)hv;
                if (++digits > 4) {
                    return 0;
                }
                p++;
            }
            if (digits == 0 || ngroups >= 8) {
                return 0;
            }
            groups[ngroups++] = (uint16_t)val;
        }
        if (*p == ':') {
            p++;
            if (*p == ':') {
                if (compress_at >= 0) {
                    return 0;
                }
                compress_at = ngroups;
                p++;
                if (*p == '\0') {
                    break;
                }
            } else if (*p == '\0') {
                return 0;   /* 尾随单个冒号非法 */
            }
        } else {
            break;
        }
    }
    if (compress_at < 0) {
        if (ngroups != 8) {
            return 0;
        }
        for (i = 0; i < 8; i++) {
            out[2 * i] = (uint8_t)(groups[i] >> 8);
            out[2 * i + 1] = (uint8_t)(groups[i] & 0xFFu);
        }
    } else {
        int tail = ngroups - compress_at;
        if (ngroups > 7) {
            return 0;   /* 压缩位置至少要为 1 组留空 */
        }
        memset(out, 0, 16);
        for (i = 0; i < compress_at; i++) {
            out[2 * i] = (uint8_t)(groups[i] >> 8);
            out[2 * i + 1] = (uint8_t)(groups[i] & 0xFFu);
        }
        for (i = 0; i < tail; i++) {
            int gi = compress_at + i;
            int oi = 8 - tail + i;
            out[2 * oi] = (uint8_t)(groups[gi] >> 8);
            out[2 * oi + 1] = (uint8_t)(groups[gi] & 0xFFu);
        }
    }
    return 1;
}

static const char *inet_ntop6(const uint8_t *src, char *dst, uint32_t size)
{
    uint16_t groups[8];
    int best_base = -1;
    int best_len = 0;
    int cur_base = -1;
    int cur_len = 0;
    uint32_t pos = 0;
    int i;

    if (src == NULL || dst == NULL || size < 4u) {
        return NULL;
    }
    for (i = 0; i < 8; i++) {
        groups[i] = (uint16_t)(((uint16_t)src[2 * i] << 8) | src[2 * i + 1]);
    }
    /* 找最长零串（RFC 5952：长度 ≥2 才压缩，取最长、等长取最前） */
    for (i = 0; i < 8; i++) {
        if (groups[i] == 0u) {
            if (cur_base < 0) {
                cur_base = i;
                cur_len = 0;
            }
            cur_len++;
            if (cur_len > best_len) {
                best_len = cur_len;
                best_base = cur_base;
            }
        } else {
            cur_base = -1;
            cur_len = 0;
        }
    }
    if (best_len < 2) {
        best_base = -1;
        best_len = 0;
    }

    for (i = 0; i < 8; i++) {
        if (i == best_base) {
            if (pos + 2u >= size) {
                return NULL;
            }
            dst[pos++] = ':';
            dst[pos++] = ':';
            i += best_len - 1;
            continue;
        }
        if (pos > 0u && dst[pos - 1u] != ':') {
            if (pos + 1u >= size) {
                return NULL;
            }
            dst[pos++] = ':';
        }
        if (pos + 4u >= size) {
            return NULL;
        }
        pos += (uint32_t)inet_u16_hex(dst + pos, groups[i]);
    }
    dst[pos] = '\0';
    return dst;
}

/* ---------------------------------------------------------------- */
/* 公共 API                                                          */
/* ---------------------------------------------------------------- */
int arktcp_inet_pton(int af, const char *src, void *dst)
{
    if (src == NULL || dst == NULL) {
        return 0;
    }
    if (af == ARKTCP_AF_INET) {
        /* arktcp_ip4_addr_t.addr 保存的是网络序数值（大端语义），
         * 与 BSD 把 4 字节原样写入内存不同，这里按数值组装。 */
        uint8_t b[4];
        uint32_t v;

        if (!inet_pton4(src, b)) {
            return 0;
        }
        v = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
            ((uint32_t)b[2] << 8) | (uint32_t)b[3];
        memcpy(dst, &v, sizeof(v));
        return 1;
    }
#if ARKTCP_CFG_IP6
    if (af == ARKTCP_AF_INET6) {
        return inet_pton6(src, (uint8_t *)dst);
    }
#endif
    return -1;
}

const char *arktcp_inet_ntop(int af, const void *src, char *dst, uint32_t size)
{
    if (src == NULL || dst == NULL) {
        return NULL;
    }
    if (af == ARKTCP_AF_INET) {
        uint32_t v;
        uint8_t b[4];

        memcpy(&v, src, sizeof(v));
        b[0] = (uint8_t)(v >> 24);
        b[1] = (uint8_t)(v >> 16);
        b[2] = (uint8_t)(v >> 8);
        b[3] = (uint8_t)v;
        return inet_ntop4(b, dst, size);
    }
#if ARKTCP_CFG_IP6
    if (af == ARKTCP_AF_INET6) {
        return inet_ntop6((const uint8_t *)src, dst, size);
    }
#endif
    return NULL;
}

uint32_t arktcp_inet_addr(const char *cp)
{
    uint8_t b[4];

    if (!inet_pton4(cp, b)) {
        return ARKTCP_INADDR_NONE;
    }
    return (((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
            ((uint32_t)b[2] << 8) | (uint32_t)b[3]);
}

#else /* !ARKTCP_CFG_INET_UTIL */

int arktcp_inet_pton(int af, const char *src, void *dst)
{
    ARKTCP_UNUSED(af);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    return -1;
}

const char *arktcp_inet_ntop(int af, const void *src, char *dst, uint32_t size)
{
    ARKTCP_UNUSED(af);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(size);
    return NULL;
}

uint32_t arktcp_inet_addr(const char *cp)
{
    ARKTCP_UNUSED(cp);
    return ARKTCP_INADDR_NONE;
}

#endif /* ARKTCP_CFG_INET_UTIL */

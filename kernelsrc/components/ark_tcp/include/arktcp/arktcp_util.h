/**
* @file arktcp_util.h
* @brief 字节序、校验和、位操作等无状态工具。
*/
#ifndef ARKTCP_UTIL_H
#define ARKTCP_UTIL_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 16 位字节序翻转 */
static inline uint16_t arktcp_swap16(uint16_t x)
{
    return (uint16_t)((uint16_t)(x << 8) | (uint16_t)(x >> 8));
}

/** 32 位字节序翻转 */
static inline uint32_t arktcp_swap32(uint32_t x)
{
    return ((x & 0x000000FFu) << 24) |
           ((x & 0x0000FF00u) << 8)  |
           ((x & 0x00FF0000u) >> 8)  |
           ((x & 0xFF000000u) >> 24);
}

/** 本机是否为小端（编译期无法完全确定时用运行期常量） */
static inline int arktcp_is_little_endian(void)
{
    const uint16_t v = 0x0102u;
    return (*(const uint8_t *)&v == 0x02u) ? 1 : 0;
}

static inline uint16_t arktcp_htons(uint16_t x)
{
    return arktcp_is_little_endian() ? arktcp_swap16(x) : x;
}
static inline uint16_t arktcp_ntohs(uint16_t x) { return arktcp_htons(x); }
static inline uint32_t arktcp_htonl(uint32_t x)
{
    return arktcp_is_little_endian() ? arktcp_swap32(x) : x;
}
static inline uint32_t arktcp_ntohl(uint32_t x) { return arktcp_htonl(x); }

/** IP 地址结构辅助 */
static inline uint32_t arktcp_ip4_get_u32(const arktcp_ip4_addr_t *a)
{
    return a->addr;
}
static inline void arktcp_ip4_set_u32(arktcp_ip4_addr_t *a, uint32_t v)
{
    a->addr = v;
}

/** 32 位循环冗余校验（CRC-32/ISO-HDLC，仅调试/文件传输用，热路径不用） */
uint32_t arktcp_crc32(const void *data, uint32_t len);

/** SHA-1 摘要（RFC 3174），out 为 20 字节。WebSocket 握手与摘要类协议用。 */
void arktcp_sha1(const void *data, uint32_t len, uint8_t out[20]);

/**
* @brief Base64 编码（RFC 4648 标准字母表，带 '=' 填充）。
* @return 写入的字符数（不含结尾 0）；cap 不足或参数非法返回 -1。
*/
int arktcp_base64_encode(const uint8_t *in, uint32_t inlen, char *out,
                         uint32_t cap);

/** Internet 校验和：数据按 16 位大端累加，返回可填入头部的值。
 *  传入的 sum 允许非 0，用于伪首部累加（见 arktcp_csum_pseudo）。 */
uint16_t arktcp_csum(const void *data, uint32_t len, uint32_t sum);

/** 计算伪首部累加值（src/dst 为网络序，proto 为协议号） */
uint32_t arktcp_csum_pseudo(const arktcp_ip4_addr_t *src,
                            const arktcp_ip4_addr_t *dst,
                            uint8_t proto, uint16_t len);

/** 对 pbuf 链计算校验和（payload 按链顺序拼接） */
struct arktcp_pbuf;
uint16_t arktcp_csum_pbuf(const struct arktcp_pbuf *p, uint32_t sum);

/** 安全字符串长度（不含结尾 0），最多扫描 max */
uint16_t arktcp_strnlen(const char *s, uint16_t max);

/** 判断地址是否为本网段（netmask 为网络序） */
int arktcp_ip4_addr_on_link(const arktcp_ip4_addr_t *addr,
                            const arktcp_ip4_addr_t *netif_ip,
                            const arktcp_ip4_addr_t *netmask);

/** 判断是否广播地址（受 netif 掩码约束） */
int arktcp_ip4_addr_is_broadcast(const arktcp_ip4_addr_t *addr,
                                 const arktcp_ip4_addr_t *netif_ip,
                                 const arktcp_ip4_addr_t *netmask);

/** 是否组播地址（224.0.0.0/4） */
int arktcp_ip4_addr_is_multicast(const arktcp_ip4_addr_t *addr);

/** 组播 IPv4 地址到以太网 MAC 的映射（01:00:5e + 低 23 位） */
void arktcp_ip4_multicast_mac(const arktcp_ip4_addr_t *addr, uint8_t *mac);

/** 生成伪随机 32 位（ISN 等使用；种子由 port 提供） */
uint32_t arktcp_rand(void);
void arktcp_rand_seed(uint32_t seed);

/** 单调递增计数器（用于 RTT/调试） */
uint32_t arktcp_next_id(void);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_UTIL_H */

/**
* @file arktcp_types.h
* @brief 基础类型与 IP 地址表示。
*
* 地址统一使用网络字节序（大端）保存在 uint32_t 中：
*   192.168.1.10 -> 0x0A01A8C0（内存中 C0 A8 01 0A）
* 这样协议头可以直接按网络上收发的字节流解释，不需要在收发热路径上
* 反复做字节序转换。
*/
#ifndef ARKTCP_TYPES_H
#define ARKTCP_TYPES_H

#include "arktcp_cfg.h"

#if ARKTCP_CFG_USE_STDINT
#include <stdint.h>
#else
typedef unsigned char  uint8_t;
typedef signed char    int8_t;
typedef unsigned short uint16_t;
typedef signed short   int16_t;
typedef unsigned int   uint32_t;
typedef signed int     int32_t;
typedef unsigned long  uintptr_t;
#endif

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t  arktcp_u8_t;
typedef uint16_t arktcp_u16_t;
typedef uint32_t arktcp_u32_t;
typedef int8_t   arktcp_s8_t;
typedef int16_t  arktcp_s16_t;
typedef int32_t  arktcp_s32_t;

/** 协议栈错误码。所有返回 arktcp_err_t 的接口都只使用下列值。 */
typedef enum {
    ARKTCP_ERR_OK      = 0,   /**< 成功 */
    ARKTCP_ERR_MEM     = -1,  /**< 内存/缓冲不足，调用方应背压后重试 */
    ARKTCP_ERR_BUF     = -2,  /**< 报文格式错误/长度不符 */
    ARKTCP_ERR_VAL     = -3,  /**< 参数非法 */
    ARKTCP_ERR_RTE     = -4,  /**< 无可达路由 */
    ARKTCP_ERR_INPROGRESS = -5, /**< 操作进行中（非阻塞 connect 等） */
    ARKTCP_ERR_WOULDBLOCK = -6, /**< 当前不能立即完成 */
    ARKTCP_ERR_ABRT    = -7,  /**< 连接被本地/对端复位 */
    ARKTCP_ERR_RST     = -8,  /**< 收到 RST */
    ARKTCP_ERR_CLSD    = -9,  /**< 连接已关闭 */
    ARKTCP_ERR_CONN    = -10, /**< 未连接 */
    ARKTCP_ERR_TIMEOUT = -11, /**< 超时 */
    ARKTCP_ERR_USE     = -12, /**< 地址/端口已被占用 */
    ARKTCP_ERR_IF      = -13, /**< 网卡错误 */
    ARKTCP_ERR_AFNOSUPPORT = -14, /**< 地址族不支持 */
    ARKTCP_ERR_NOTFOUND = -15, /**< 表项不存在 */
    ARKTCP_ERR_FULL    = -16  /**< 表满 */
} arktcp_err_t;

/** IPv4 地址（网络字节序） */
typedef struct arktcp_ip4_addr {
    uint32_t addr;
} arktcp_ip4_addr_t;

#define ARKTCP_IP4_ADDR_ANY_VAL 0x00000000u

/** 由四个十进制字节构造网络序地址值 */
#define ARKTCP_IP4_MAKE(a, b, c, d) \
    ((((uint32_t)(a) & 0xFFu) << 24) | (((uint32_t)(b) & 0xFFu) << 16) | \
     (((uint32_t)(c) & 0xFFu) << 8)  |  ((uint32_t)(d) & 0xFFu))

#define ARKTCP_IP4_ADDR(ipaddr, a, b, c, d) \
    do { (ipaddr)->addr = ARKTCP_IP4_MAKE(a, b, c, d); } while (0)

#define ARKTCP_IP4_ADDR_ANY(ipaddr) ((ipaddr)->addr = 0u)

/** 判断两个地址是否相等（网络序直接比较） */
#define ARKTCP_IP4_ADDR_EQ(a, b) ((a)->addr == (b)->addr)

/** 广播地址 255.255.255.255 */
#define ARKTCP_IP4_ADDR_BROADCAST 0xFFFFFFFFu

/** 取地址四个字节 */
#define ARKTCP_IP4_OCTET1(x) ((uint8_t)((x) >> 24))
#define ARKTCP_IP4_OCTET2(x) ((uint8_t)((x) >> 16))
#define ARKTCP_IP4_OCTET3(x) ((uint8_t)((x) >> 8))
#define ARKTCP_IP4_OCTET4(x) ((uint8_t)((x)))

/** IPv6 地址：16 字节网络序原始形态（b[0] 是地址最高字节）。 */
#define ARKTCP_IP6_ADDR_LEN 16

typedef struct arktcp_ip6_addr {
    uint8_t b[ARKTCP_IP6_ADDR_LEN];
} arktcp_ip6_addr_t;

/** 链路层地址最大长度（以太网 6） */
#define ARKTCP_HWADDR_MAX_LEN 8

/** 协议号 */
#define ARKTCP_IP_PROTO_ICMP 1
#define ARKTCP_IP_PROTO_TCP  6
#define ARKTCP_IP_PROTO_UDP  17
#define ARKTCP_IP_PROTO_IGMP 2
#define ARKTCP_IP_PROTO_ICMP6 58

/** 网卡标志 */
#define ARKTCP_NETIF_FLAG_UP        0x01u
#define ARKTCP_NETIF_FLAG_LINK_UP   0x02u
#define ARKTCP_NETIF_FLAG_BROADCAST 0x04u
#define ARKTCP_NETIF_FLAG_ETHARP    0x08u
#define ARKTCP_NETIF_FLAG_DHCP      0x10u
#define ARKTCP_NETIF_FLAG_ADDR_CONFLICT 0x20u /**< 收到他人冒用本机地址的 ARP */
#define ARKTCP_NETIF_FLAG_PROMISC   0x40u /**< 混杂模式：不过滤目的 MAC */
#define ARKTCP_NETIF_FLAG_LOOPBACK  0x80u /**< 回环网卡 */
#define ARKTCP_NETIF_FLAG_PPP       0x100u /**< 点对点链路：无以太头，跳过 ARP/NDP */

/** 通用布尔 */
#ifndef ARKTCP_TRUE
#define ARKTCP_TRUE  1
#define ARKTCP_FALSE 0
#endif

/** 编译期断言（C99 兼容写法） */
#define ARKTCP_STATIC_ASSERT(name, cond) \
    typedef char arktcp_static_assert_##name[(cond) ? 1 : -1]

#define ARKTCP_UNUSED(x) ((void)(x))

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_TYPES_H */

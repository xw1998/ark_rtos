/**
* @file arktcp_netcfg.h
* @brief 网卡配置的序列化与恢复（net_config 持久化）。
*
* 用途：把当前网卡的 MAC、IPv4 地址/掩码/网关、MTU、VLAN 与上下线状态
* 序列化成一段自带魔数、版本与 CRC32 校验的字节流，应用可写入 Flash/EEPROM
* 或文件，下次上电后调用 arktcp_netcfg_load() 恢复。
*
* 说明：
*  - 只做「配置」的持久化，不保存 ARP/NDP/路由等运行时状态；
*  - 恢复按网卡链表顺序与条目顺序一一对应，MAC 只用于校验一致性，
*    不会改写硬件地址（硬件地址以驱动为准）；
*  - 字节流小端显式序列化，跨平台/跨编译器一致。
*/
#ifndef ARKTCP_NETCFG_H
#define ARKTCP_NETCFG_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_NETCFG_MAGIC     0x46434E41u  /**< "ANCF"（小端读为 41 4E 43 46） */
#define ARKTCP_NETCFG_VERSION   1u
#define ARKTCP_NETCFG_HDR_LEN   8u           /**< magic+version+count+rsvd */
#define ARKTCP_NETCFG_ENTRY_LEN (4u + 4u + 8u + 12u + ARKTCP_CFG_NETIF_NAME_MAX)
#define ARKTCP_NETCFG_CRC_LEN   4u

/** 每条目标志位 */
#define ARKTCP_NETCFG_F_UP      0x01u
#define ARKTCP_NETCFG_F_DHCP    0x02u
#define ARKTCP_NETCFG_F_LOOPBACK 0x04u

#if ARKTCP_CFG_NETCFG

/** 序列化缓冲所需最大字节数（按配置上限计算）。 */
size_t arktcp_netcfg_max_size(void);

/** 把当前网卡配置序列化到 buf（cap 为容量）。
 *  out_len 返回实际写入字节数；缓冲不足返回 ARKTCP_ERR_MEM。 */
arktcp_err_t arktcp_netcfg_save(void *buf, uint32_t cap, uint32_t *out_len);

/** 从字节流恢复网卡配置。
 *  校验失败返回 ARKTCP_ERR_BUF；按条目顺序应用到网卡链表前 count 个网卡。 */
arktcp_err_t arktcp_netcfg_load(const void *buf, uint32_t len);

/** 计算 CRC32（与 zlib/以太网 CRC32 相同的多项式，初值/结果取反）。 */
uint32_t arktcp_netcfg_crc32(const void *data, uint32_t len);

#else /* !ARKTCP_CFG_NETCFG */

static inline size_t arktcp_netcfg_max_size(void) { return 0u; }
static inline arktcp_err_t arktcp_netcfg_save(void *buf, uint32_t cap,
                                              uint32_t *out_len)
{
    ARKTCP_UNUSED(buf); ARKTCP_UNUSED(cap);
    if (out_len != NULL) { *out_len = 0u; }
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_err_t arktcp_netcfg_load(const void *buf, uint32_t len)
{
    ARKTCP_UNUSED(buf); ARKTCP_UNUSED(len);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline uint32_t arktcp_netcfg_crc32(const void *data, uint32_t len)
{
    ARKTCP_UNUSED(data); ARKTCP_UNUSED(len);
    return 0u;
}

#endif /* ARKTCP_CFG_NETCFG */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_NETCFG_H */

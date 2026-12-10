/**
* @file arktcp_eth.h
* @brief 以太网 II 帧收发与 ARP 协议。
*/
#ifndef ARKTCP_ETH_H
#define ARKTCP_ETH_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_ETH_HDR_LEN   14
#define ARKTCP_ETH_ADDR_LEN  6

#define ARKTCP_ETH_TYPE_IP   0x0800
#define ARKTCP_ETH_TYPE_ARP  0x0806
#define ARKTCP_ETH_TYPE_VLAN 0x8100
#define ARKTCP_ETH_TYPE_IPV6 0x86DD
#define ARKTCP_ETH_TYPE_PTP  0x88F7

#define ARKTCP_ETH_BROADCAST { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF }

/** 输入一整帧（payload 从以太网头开始），由 netif_input 调用。 */
arktcp_err_t arktcp_eth_input(arktcp_netif_t *netif, arktcp_pbuf_t *p);

/** 输出：p 的 payload 已指向以太网头位置（调用方预留了 14 字节），
 *  函数填写目的/源 MAC 与类型后交给 linkoutput。成功后 p 被释放。 */
arktcp_err_t arktcp_eth_output(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const uint8_t *dst_mac, uint16_t type);

/** 自定义以太网类型处理器：p 的 payload 指向上层头（以太网头已剥除），
 *  处理完由回调负责释放 p。 */
typedef void (*arktcp_eth_type_handler_t)(arktcp_netif_t *netif,
                                          arktcp_pbuf_t *p, void *arg);

/** 注册/注销指定以太网类型的处理器（不占用 ARP/IP 等内置类型）。
 *  传入 fn=NULL 表示注销。返回 ERR_MEM 表示表满。 */
arktcp_err_t arktcp_eth_set_handler(uint16_t type,
                                    arktcp_eth_type_handler_t fn, void *arg);

/** 比较 MAC */
int arktcp_eth_addr_eq(const uint8_t *a, const uint8_t *b);
int arktcp_eth_addr_is_broadcast(const uint8_t *a);
int arktcp_eth_addr_is_group(const uint8_t *a);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_ETH_H */

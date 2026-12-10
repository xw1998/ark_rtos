/**
* @file arktcp_icmp.h
* @brief ICMPv4：echo 应答、目的不可达/超时差错分发。
*/
#ifndef ARKTCP_ICMP_H
#define ARKTCP_ICMP_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_ICMP_TYPE_ECHO_REPLY   0
#define ARKTCP_ICMP_TYPE_DEST_UNREACH 3
#define ARKTCP_ICMP_TYPE_SRC_QUENCH   4
#define ARKTCP_ICMP_TYPE_REDIRECT     5
#define ARKTCP_ICMP_TYPE_ECHO_REQUEST 8
#define ARKTCP_ICMP_TYPE_TIME_EXCEED  11
#define ARKTCP_ICMP_TYPE_PARAM_PROB   12

/** 输入 ICMP 报文（payload 从 ICMP 头开始） */
arktcp_err_t arktcp_icmp_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip4_addr_t *src,
                               const arktcp_ip4_addr_t *dst);

/** 主动发送 echo 请求（ping）。返回 OK 表示已发出。 */
arktcp_err_t arktcp_icmp_echo_request(arktcp_netif_t *netif,
                                      const arktcp_ip4_addr_t *dst,
                                      uint16_t id, uint16_t seq,
                                      const void *data, uint16_t len);

/** 发送 ICMP 差错报文（type/code），负载为原始 IP 报文的头部 + 8 字节。
 *  mtu 仅对 type 3 code 4（需要分片）有效，0 表示未知。
 *  自动遵守 RFC 1122：目标为 0/广播/组播、原报文为 ICMP 时不发送。
 *  orig 为收到的原始 IP 报文（payload 指向 IP 头）。 */
arktcp_err_t arktcp_icmp_send_error(arktcp_netif_t *netif,
                                    const arktcp_ip4_addr_t *dst,
                                    uint8_t type, uint8_t code,
                                    uint16_t mtu,
                                    const arktcp_pbuf_t *orig);

/** 回 ICMP 超时（type 11 code 0）。 */
arktcp_err_t arktcp_icmp_time_exceeded(arktcp_netif_t *netif,
                                      const arktcp_ip4_addr_t *dst,
                                      const arktcp_pbuf_t *orig);

/** 回 ICMP 需要分片（type 3 code 4），mtu 为出口 MTU。 */
arktcp_err_t arktcp_icmp_frag_needed(arktcp_netif_t *netif,
                                     const arktcp_ip4_addr_t *dst,
                                     uint16_t mtu,
                                     const arktcp_pbuf_t *orig);

/** ping 应答回调（可选注册）。 */
typedef void (*arktcp_icmp_echo_reply_fn)(const arktcp_ip4_addr_t *from,
                                          uint16_t id, uint16_t seq,
                                          const uint8_t *data, uint16_t len);
void arktcp_icmp_set_echo_reply_cb(arktcp_icmp_echo_reply_fn cb);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_ICMP_H */

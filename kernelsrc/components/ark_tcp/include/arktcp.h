/**
* @file arktcp.h
* @brief Ark TCP 统一入口头文件。应用只需包含本文件。
*
* 最小使用流程（裸机主循环）：
*   arktcp_init();
*   arktcp_netif_add(&g_netif, mac, 6, my_linkoutput, &g_eth);
*   arktcp_netif_set_addr(...); arktcp_netif_set_up(...);
*   for (;;) {
*       eth_poll(&g_eth);                 // 驱动收帧 -> arktcp_netif_input
*       arktcp_tmr();                     // 250ms 节拍
*       app_poll();                       // 处理 socket / 回调
*   }
*
* 线程模型见 arktcp_port.h：核心是单上下文事件驱动，所有调用需串行。
*/
#ifndef ARKTCP_H
#define ARKTCP_H

#include "arktcp_cfg.h"
#include "arktcp_types.h"
#include "arktcp_util.h"
#include "arktcp_filter.h"
#include "arktcp_pbuf.h"
#include "arktcp_ringbuf.h"
#include "arktcp_port.h"
#include "arktcp_log.h"
#include "arktcp_netif.h"
#include "arktcp_eth.h"
#include "arktcp_arp.h"
#include "arktcp_autoip.h"
#include "arktcp_ip4.h"
#include "arktcp_nat.h"
#include "arktcp_route.h"
#include "arktcp_ip6.h"
#include "arktcp_ndp.h"
#include "arktcp_icmp6.h"
#include "arktcp_mld.h"
#include "arktcp_mroute6.h"
#include "arktcp_plpmtud.h"
#include "arktcp_udp6.h"
#include "arktcp_icmp.h"
#include "arktcp_igmp.h"
#include "arktcp_udp.h"
#include "arktcp_tcp.h"
#include "arktcp_dhcp.h"
#include "arktcp_dhcps.h"
#include "arktcp_httpsrv.h"
#include "arktcp_coap.h"
#include "arktcp_coaps.h"
#include "arktcp_lwm2m.h"
#include "arktcp_ws.h"
#include "arktcp_telnet.h"
#include "arktcp_tls.h"
#include "arktcp_crypto.h"
#include "arktcp_syslog.h"
#include "arktcp_shell.h"
#include "arktcp_dhcp6.h"
#include "arktcp_dhcp6s.h"
#include "arktcp_ptp.h"
#include "arktcp_ppp.h"
#include "arktcp_dns.h"
#include "arktcp_sntp.h"
#include "arktcp_ntp.h"
#include "arktcp_tftp.h"
#include "arktcp_tftpd.h"
#include "arktcp_http.h"
#include "arktcp_mqtt.h"
#include "arktcp_mdns.h"
#include "arktcp_rip.h"
#include "arktcp_snmp.h"
#include "arktcp_netstat.h"
#include "arktcp_pcap.h"
#include "arktcp_netcfg.h"
#include "arktcp_pm.h"
#include "arktcp_ieee802154.h"
#include "arktcp_6lowpan.h"
#include "arktcp_rpl.h"
#include "arktcp_isotp.h"
#include "arktcp_wifi.h"
#include "arktcp_lorawan.h"
#include "arktcp_ble.h"
#if ARKTCP_CFG_SOCKET_API
#include "arktcp_socket.h"
#endif
#include "arktcp_inet.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_VERSION_MAJOR 0
#define ARKTCP_VERSION_MINOR 1
#define ARKTCP_VERSION_PATCH 0

/** 定时器建议调用周期（毫秒）。必须小于 TCP 最小 RTO/2。 */
#define ARKTCP_TMR_INTERVAL_MS 250

/** 全局初始化（幂等）。所有子模块都会被初始化。 */
arktcp_err_t arktcp_init(void);

/** 周期定时器，建议每 ARKTCP_TMR_INTERVAL_MS 调用一次。
 *  内部按毫秒时间自行判断慢速/快速定时任务，重复调用无副作用。 */
void arktcp_tmr(void);

/** 处理平台层登记的待处理事件（如 ISR 收帧标志），可每轮主循环调用。 */
void arktcp_poll(void);

/** 时钟被大幅调整（校时/复位）后调用，重置 tmr 时间基线。 */
void arktcp_tmr_reset(void);

/** 版本字符串 */
const char *arktcp_version_string(void);

/** 全局统计快照 */
typedef struct {
    uint32_t rx_packets;
    uint32_t tx_packets;
    uint32_t rx_drop;
    uint32_t tx_drop;
} arktcp_stats_t;
void arktcp_stats(arktcp_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_H */

/**
* @file arktcp_init.c
* @brief 协议栈统一初始化、时钟节拍与全局统计。
*
* 设计要点：
*   - 初始化幂等：重复调用不会重复分配或清零运行中的连接；
*   - 定时器入口只用「毫秒时戳」判断是否到点，调用频率高于建议值也不会
*     加快重传节奏，低于建议值只会让事件延后，不会错乱；
*   - 不创建任何任务/线程，完全由调用方驱动，便于裸机移植。
*/
#include "arktcp.h"
#include "arktcp_priv.h"

#if ARKTCP_CFG_STATS
uint32_t arktcp_stat_rx_drop;
uint32_t arktcp_stat_tx_drop;
#endif

extern arktcp_err_t arktcp_eth_init(void);
extern arktcp_err_t arktcp_ip4_init(void);
#if ARKTCP_CFG_IGMP
extern arktcp_err_t arktcp_igmp_init(void);
#endif
#if ARKTCP_CFG_IP6
extern arktcp_err_t arktcp_ip6_init(void);
#if ARKTCP_CFG_MLD
extern arktcp_err_t arktcp_mld_init(void);
#endif
extern arktcp_err_t arktcp_ndp_init(void);
extern arktcp_err_t arktcp_udp6_init(void);
#endif

static uint8_t g_arktcp_ready;
static uint32_t g_last_tmr_ms;
static uint32_t g_last_poll_ms;

arktcp_err_t arktcp_init(void)
{
    arktcp_err_t err;

    if (g_arktcp_ready) {
        return ARKTCP_ERR_OK;
    }

    err = arktcp_pbuf_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    err = arktcp_eth_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    err = arktcp_arp_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    err = arktcp_ip4_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#if ARKTCP_CFG_IGMP
    err = arktcp_igmp_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_IP6
    err = arktcp_ip6_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    err = arktcp_ndp_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    err = arktcp_udp6_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#if ARKTCP_CFG_MLD
    err = arktcp_mld_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
    err = arktcp_plpmtud_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
    err = arktcp_udp_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    err = arktcp_tcp_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#if ARKTCP_CFG_DHCP
    err = arktcp_dhcp_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_DHCPS
    err = arktcp_dhcps_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_DHCP6 && ARKTCP_CFG_IP6
    err = arktcp_dhcp6_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
    err = arktcp_ptp_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#if ARKTCP_CFG_PPP
    err = arktcp_ppp_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_DHCP6S && ARKTCP_CFG_IP6
    err = arktcp_dhcp6s_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_DNS
    err = arktcp_dns_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_HTTP
    err = arktcp_http_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_TFTP
    err = arktcp_tftp_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_TFTPD
    err = arktcp_tftpd_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_MQTT
    err = arktcp_mqtt_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_HTTPSRV
    err = arktcp_httpsrv_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_COAP
    err = arktcp_coap_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_LWM2M && ARKTCP_CFG_COAP
    err = arktcp_lwm2m_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_COAPS && ARKTCP_CFG_COAP && ARKTCP_CFG_TLS
    err = arktcp_coaps_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_TLS && ARKTCP_CFG_TLS_BUILTIN
    /* 注册内置 TLS/DTLS 后端；应用随后用 arktcp_tls_builtin_set_psk()
     * 配置凭据，或注册自己的后端覆盖它。 */
    (void)arktcp_tls_builtin_install();
#endif
#if ARKTCP_CFG_WS
    err = arktcp_ws_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_TELNET
    err = arktcp_telnet_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_SNMP
    err = arktcp_snmp_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_MDNS
    err = arktcp_mdns_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_RIP
    err = arktcp_rip_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_SNTP
    err = arktcp_sntp_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_SYSLOG
    err = arktcp_syslog_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif
#if ARKTCP_CFG_SOCKET_API
    err = arktcp_socket_init();
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
#endif

#if ARKTCP_CFG_STATS
    arktcp_stat_rx_drop = 0;
    arktcp_stat_tx_drop = 0;
#endif
    g_last_tmr_ms = arktcp_port_now_ms();
    g_last_poll_ms = g_last_tmr_ms;
    g_arktcp_ready = 1;
    return ARKTCP_ERR_OK;
}

void arktcp_tmr(void)
{
    uint32_t now;

    if (!g_arktcp_ready) {
        /* 未初始化时不要把 g_last_tmr_ms 留在 0，避免首次 tmr 出现巨大差值 */
        g_last_tmr_ms = arktcp_port_now_ms();
        return;
    }

    now = arktcp_port_now_ms();
    if ((int32_t)(now - g_last_tmr_ms) < 0) {
        /* 时钟回拨（RTC 校时或宿主测试重置）：
         * 重新对齐基线，并让本次 tmr 立即执行，避免所有定时器被饿死。 */
        g_last_tmr_ms = (uint32_t)(now - ARKTCP_TMR_INTERVAL_MS);
    }
    if ((uint32_t)(now - g_last_tmr_ms) < ARKTCP_TMR_INTERVAL_MS) {
        return;
    }
    g_last_tmr_ms = now;

#if ARKTCP_CFG_LOOPIF
    arktcp_loopif_process();
#endif

    arktcp_arp_tmr(now);
    arktcp_ip4_reass_tmr(now);
#if ARKTCP_CFG_IGMP
    arktcp_igmp_tmr(now);
#endif
#if ARKTCP_CFG_IP6
    arktcp_ndp_tmr(now);
#if ARKTCP_CFG_MLD
    arktcp_mld_tmr(now);
#endif
#if ARKTCP_CFG_IP6_REASS
    arktcp_ip6_reass_tmr(now);
#endif
    arktcp_plpmtud_tmr(now);
#endif
    arktcp_udp_tmr(now);
    arktcp_tcp_tmr(now);
#if ARKTCP_CFG_AUTOIP
    arktcp_autoip_tmr(now);
#endif
#if ARKTCP_CFG_DHCP
    arktcp_dhcp_tmr(now);
#endif
#if ARKTCP_CFG_DHCPS
    arktcp_dhcps_tmr(now);
#endif
#if ARKTCP_CFG_DHCP6 && ARKTCP_CFG_IP6
    arktcp_dhcp6_tmr(now);
#endif
    arktcp_ptp_tmr(now);
#if ARKTCP_CFG_PPP
    arktcp_ppp_tmr(now);
#endif
#if ARKTCP_CFG_DHCP6S && ARKTCP_CFG_IP6
    arktcp_dhcp6s_tmr(now);
#endif
#if ARKTCP_CFG_DNS
    arktcp_dns_tmr(now);
#endif
#if ARKTCP_CFG_SNTP
    arktcp_sntp_tmr(now);
#endif
#if ARKTCP_CFG_NTP_SERVER
    arktcp_ntp_server_tmr(now);
#endif
#if ARKTCP_CFG_SYSLOG
    arktcp_syslog_tmr();
#endif
#if ARKTCP_CFG_TFTP
    arktcp_tftp_tmr(now);
#endif
#if ARKTCP_CFG_TFTPD
    arktcp_tftpd_tmr(now);
#endif
#if ARKTCP_CFG_HTTP
    arktcp_http_tmr(now);
#endif
#if ARKTCP_CFG_MQTT
    arktcp_mqtt_tmr(now);
#endif
#if ARKTCP_CFG_MDNS
    arktcp_mdns_tmr(now);
#endif
#if ARKTCP_CFG_RIP
    arktcp_rip_tmr(now);
#endif
#if ARKTCP_CFG_COAP
    arktcp_coap_tmr(now);
#endif
#if ARKTCP_CFG_LWM2M && ARKTCP_CFG_COAP
    arktcp_lwm2m_tmr(now);
#endif
#if ARKTCP_CFG_COAPS && ARKTCP_CFG_COAP && ARKTCP_CFG_TLS
    (void)arktcp_coaps_poll_all();
#endif
#if ARKTCP_CFG_WS
    arktcp_ws_tmr(now);
#endif
#if ARKTCP_CFG_TELNET
    arktcp_telnet_tmr(now);
#endif
}

void arktcp_tmr_reset(void)
{
    g_last_tmr_ms = arktcp_port_now_ms();
}

uint32_t arktcp_tmr_remaining_ms(void)
{
    uint32_t now;
    uint32_t elapsed;

    if (!g_arktcp_ready) {
        return 0u;
    }
    now = arktcp_port_now_ms();
    if ((int32_t)(now - g_last_tmr_ms) < 0) {
        return 0u;
    }
    elapsed = (uint32_t)(now - g_last_tmr_ms);
    if (elapsed >= ARKTCP_TMR_INTERVAL_MS) {
        return 0u;
    }
    return (uint32_t)ARKTCP_TMR_INTERVAL_MS - elapsed;
}

void arktcp_poll(void)
{
    arktcp_netif_t *n;

    if (!g_arktcp_ready) {
        return;
    }
    g_last_poll_ms = arktcp_port_now_ms();

#if ARKTCP_CFG_LOOPIF
    arktcp_loopif_process();
#endif

    /* 如果驱动把收帧放进待处理队列并在 ISR 里置标志，这里统一消费，
     * 保证 arktcp_netif_input 始终在协议栈上下文执行。 */
    for (n = arktcp_netif_list(); n != NULL; n = n->next) {
        (void)arktcp_netif_tx_poll(n);
        if (arktcp_port_link_rx_pending(n->state)) {
            /* 具体取帧由驱动在 port 中实现；这里只提供挂钩点。 */
        }
    }
}

const char *arktcp_version_string(void)
{
    return "ark tcp 0.1.0";
}

void arktcp_stats(arktcp_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    out->rx_packets = 0;
    out->tx_packets = 0;
    out->rx_drop = 0;
    out->tx_drop = 0;
    {
        arktcp_netif_t *n;
        for (n = arktcp_netif_list(); n != NULL; n = n->next) {
            out->rx_packets += n->stats.rx_packets;
            out->tx_packets += n->stats.tx_packets;
            out->rx_drop += n->stats.rx_drop;
            out->tx_drop += n->stats.tx_drop;
        }
    }
#if ARKTCP_CFG_STATS
    out->rx_drop += arktcp_stat_rx_drop;
    out->tx_drop += arktcp_stat_tx_drop;
#endif
}

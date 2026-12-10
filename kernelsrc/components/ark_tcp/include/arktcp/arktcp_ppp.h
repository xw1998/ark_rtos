/**
* @file arktcp_ppp.h
* @brief PPP（Point-to-Point Protocol，RFC 1661/1662）拨号客户端。
*
* 支持的协商与认证：
*   - LCP：MRU、ACCM、Magic-Number、PFC/ACFC 压缩、认证协议协商、
*     Echo-Request/Reply、Terminate；
*   - PAP（RFC 1334）与 CHAP-MD5（RFC 1994），本端既可作为被认证方
*     （响应对端的 Auth-Req/Challenge），也可要求对端认证；
*   - IPCP（RFC 1332）：IP-Address 与 DNS 服务器选项，地址可由对端分配；
*   - IPv6CP（RFC 5072）：接口标识协商，链路本地地址自动生成。
*
* 传输层与平台无关：应用把串口收到的原始字节交给 `arktcp_ppp_input()`，
* 协议栈通过 `arktcp_ppp_uart_t::write` 输出已加 HDLC 帧的字节流。没有任何
* 动态内存分配，所有缓冲与状态为静态。
*
* 典型用法：
* @code
*   arktcp_ppp_cfg_t cfg = { 0 };
*   arktcp_ppp_uart_t uart = { my_uart_write, my_uart_ctx };
*   cfg.user = "user"; cfg.pass = "pass";
*   arktcp_init();
*   arktcp_ppp_open(&cfg, &uart);
*   // 串口接收中断/任务里：arktcp_ppp_input(buf, len);
*   // 主循环：arktcp_poll();（内部会调用 arktcp_ppp_tmr）
* @endcode
*/
#ifndef ARKTCP_PPP_H
#define ARKTCP_PPP_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/** PPP 协商阶段（与 RFC 1661 状态机对应）。 */
#define ARKTCP_PPP_PHASE_DEAD      0u  /**< 未启动 */
#define ARKTCP_PPP_PHASE_ESTABLISH 1u  /**< LCP 协商中 */
#define ARKTCP_PPP_PHASE_AUTH      2u  /**< 认证中 */
#define ARKTCP_PPP_PHASE_NETWORK   3u  /**< IPCP/IPv6CP 协商中 */
#define ARKTCP_PPP_PHASE_UP        4u  /**< 链路可用 */
#define ARKTCP_PPP_PHASE_TERMINATE 5u  /**< 正在关闭 */

/** 认证协议选择。 */
#define ARKTCP_PPP_AUTH_NONE 0u
#define ARKTCP_PPP_AUTH_PAP  1u
#define ARKTCP_PPP_AUTH_CHAP 2u
#define ARKTCP_PPP_AUTH_ANY  0xFFu /**< 接受对端选择的任意协议（不主动要求） */

/** 串口输出回调：返回实际写入的字节数；0 表示忙（下次重试），负值表示错误。 */
typedef int (*arktcp_ppp_write_fn)(void *ctx, const uint8_t *buf, uint16_t len);

typedef struct arktcp_ppp_uart {
    arktcp_ppp_write_fn write;
    void *ctx;
} arktcp_ppp_uart_t;

/** 启动参数（成员为 0 时取默认值）。 */
typedef struct arktcp_ppp_cfg {
    const char *user;              /**< PAP/CHAP 用户名 */
    const char *pass;              /**< PAP/CHAP 密码 */
    uint8_t auth;                  /**< 要求对端使用的认证协议；0 = 不要求 */
    uint16_t mru;                  /**< 本端可接收的最大净荷，默认 1500 */
    arktcp_ip4_addr_t local_ip;    /**< 期望的本地地址；0 = 由 IPCP 分配 */
    arktcp_ip4_addr_t dns1;        /**< 期望的首选 DNS；0 = 由 IPCP 分配 */
    arktcp_ip4_addr_t dns2;        /**< 期望的备用 DNS；0 = 由 IPCP 分配 */
    uint32_t echo_interval_ms;     /**< LCP Echo 周期，0 = 使用默认 30000 */
    uint8_t echo_max_fail;         /**< 连续多少個 Echo 无应答判定链路失效，默认 5 */
    uint8_t ipv6;                 /**< 1 = 同时协商 IPv6CP */
} arktcp_ppp_cfg_t;

/** 运行状态快照。 */
typedef struct arktcp_ppp_status {
    uint8_t phase;                 /**< ARKTCP_PPP_PHASE_xxx */
    uint8_t lcp_up;
    uint8_t auth_done;
    uint8_t ipcp_up;
    arktcp_ip4_addr_t ip;          /**< 本端地址（协商完成后有效） */
    arktcp_ip4_addr_t peer_ip;     /**< 对端地址 */
    arktcp_ip4_addr_t dns1;
    arktcp_ip4_addr_t dns2;
    uint32_t rx_frames;            /**< 收到的完整 PPP 帧 */
    uint32_t tx_frames;            /**< 发出的 PPP 帧 */
    uint32_t rx_errors;            /**< 帧格式/协商错误 */
    uint32_t crc_errors;           /**< FCS 错误 */
    uint32_t echo_fail;            /**< 连续 Echo 失败计数 */
} arktcp_ppp_status_t;

/** 重置 PPP 状态（关闭链路，不涉及 netif）。 */
arktcp_err_t arktcp_ppp_init(void);

/** 启动 PPP 并创建/上线 netif。返回 netif，失败 NULL。
 *  同一时刻只支持一条 PPP 链路。 */
arktcp_netif_t *arktcp_ppp_open(const arktcp_ppp_cfg_t *cfg,
                                const arktcp_ppp_uart_t *uart);

/** 关闭链路（发送 Terminate-Request，移除 netif）。 */
void arktcp_ppp_close(void);

/** 喂入串口收到的原始字节（可任意分片）。 */
void arktcp_ppp_input(const uint8_t *data, uint16_t len);

/** 周期处理（重传、Echo、超时）。`arktcp_tmr()` 会自动调用。 */
void arktcp_ppp_tmr(uint32_t now_ms);

/** 链路是否可用（LCP+认证+IPCP 全部完成）。 */
int arktcp_ppp_is_up(void);

/** 当前 PPP 网卡（未启动时为 NULL）。 */
arktcp_netif_t *arktcp_ppp_netif(void);

/** 读取状态快照。 */
void arktcp_ppp_status(arktcp_ppp_status_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_PPP_H */

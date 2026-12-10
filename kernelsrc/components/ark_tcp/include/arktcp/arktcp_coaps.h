/**
* @file arktcp_coaps.h
* @brief CoAP over DTLS（coaps://，RFC 7252 §9.1 / RFC 6347）。
*
* 能力：
*   - 把 CoAP 客户端报文经 DTLS 1.2（PSK 或已注册的 TLS 后端）加密发送，
*     并把收到的 DTLS 明文回灌给 CoAP 客户端状态机；
*   - 每个会话独占一条已连接的 UDP socket 与一个 DTLS 通道，会话数由
*     `ARKTCP_CFG_COAPS_SESSIONS` 决定（默认 1）；
*   - 与 CoAP 的耦合只有两点：向 `arktcp_coap` 注册一个外部传输通道
*     （`arktcp_coap_set_transport`），以及用 `arktcp_coap_client_input()`
*     注入解密后的报文，因此不侵入 CoAP 实现。
*
* 典型用法（客户端）：
* @code
*   arktcp_coaps_cfg_t cfg;
*   memset(&cfg, 0, sizeof(cfg));
*   cfg.psk = key; cfg.psk_len = sizeof(key);
*   cfg.identity = "urn:imei:123";
*
*   arktcp_coaps_t *s = arktcp_coaps_connect(&server, 5684, &cfg);
*   // 之后该服务器的所有 CoAP 请求都走 DTLS：
*   arktcp_coap_client_req_t *r = arktcp_coap_request(&server, 5684,
*                                   ARKTCP_COAP_POST, "rd", cb, NULL);
*   arktcp_coap_request_transport(r, arktcp_coaps_transport(s));
*   arktcp_coap_request_send(r);
*   // 主循环里轮询收包：
*   arktcp_coaps_poll(s);
* @endcode
*
* LwM2M：把 `arktcp_lwm2m_cfg_t.secure` 置 1 后，`arktcp_lwm2m_start()`
* 会自动建立 coaps 会话并让注册/更新/注销请求走 DTLS。
*
* 说明：
*   - 依赖 `ARKTCP_CFG_TLS`；PSK 凭据通过内置后端
*     （`arktcp_tls_builtin_set_psk()`）配置，若应用已注册自己的后端，
*     则由该后端决定握手方式；
*   - 会话建立（含握手）是同步的，与 `arktcp_tls_connect()` 一致；
*   - 纯静态内存：会话、收发缓冲都在编译期分配。
*/
#ifndef ARKTCP_COAPS_H
#define ARKTCP_COAPS_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/** CoAP over DTLS 默认端口。 */
#define ARKTCP_COAPS_PORT 5684u

/** 建立 coaps 会话的配置。 */
typedef struct arktcp_coaps_cfg {
    const char *identity;   /**< PSK identity（可为 NULL） */
    const uint8_t *psk;     /**< PSK 密钥；NULL = 使用后端已配置的凭据 */
    uint16_t psk_len;       /**< 密钥长度（1..ARKTCP_CFG_TLS_PSK_MAX） */
    uint16_t local_port;    /**< 本地 UDP 端口（0 = 由协议栈分配） */
    uint8_t verify;         /**< arktcp_tls_verify_t；PSK 通常为 0 */
    uint32_t handshake_ms;  /**< 握手超时（0 = ARKTCP_CFG_TLS_HANDSHAKE_MS） */
} arktcp_coaps_cfg_t;

/** coaps 会话句柄（不透明）。 */
typedef struct arktcp_coaps arktcp_coaps_t;

/** 初始化/复位（幂等；`arktcp_init()` 已调用）。 */
arktcp_err_t arktcp_coaps_init(void);

/**
 * 建立到 dst:port 的 coaps 会话（含 DTLS 握手）。
 * 返回会话句柄；失败返回 NULL（已释放内部资源）。
 */
arktcp_coaps_t *arktcp_coaps_connect(const arktcp_ip4_addr_t *dst,
                                     uint16_t port,
                                     const arktcp_coaps_cfg_t *cfg);

/** 会话是否已建立。 */
int arktcp_coaps_connected(const arktcp_coaps_t *s);

/** 该会话在 CoAP 中的传输 id（传给 arktcp_coap_request_transport）。 */
uint8_t arktcp_coaps_transport(const arktcp_coaps_t *s);

/** 对端地址；未知返回 NULL。 */
const arktcp_ip4_addr_t *arktcp_coaps_peer(const arktcp_coaps_t *s);

/**
 * 轮询该会话：把已到达的 DTLS 记录解密并注入 CoAP 客户端。
 * 返回本次注入的报文数。
 */
int arktcp_coaps_poll(arktcp_coaps_t *s);

/** 轮询所有会话；返回注入报文总数。 */
int arktcp_coaps_poll_all(void);

/** 直接经该会话发送一段明文（一般由 CoAP 传输回调使用）。 */
arktcp_err_t arktcp_coaps_send(arktcp_coaps_t *s, const void *buf,
                               uint16_t len);

/** 关闭会话并释放传输 id（不回调）。 */
void arktcp_coaps_close(arktcp_coaps_t *s);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_COAPS_H */

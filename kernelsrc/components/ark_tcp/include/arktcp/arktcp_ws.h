/**
* @file arktcp_ws.h
* @brief WebSocket 客户端（RFC 6455）：握手、文本/二进制帧、分片、Ping/Pong、关闭。
*
* 设计：
*   - 单执行上下文事件驱动，全部静态内存，无 malloc、无浮点；
*   - 握手请求由本模块构造（Sec-WebSocket-Key = base64(16 字节随机数)），
*     并校验服务端返回的 Sec-WebSocket-Accept = base64(SHA1(key + GUID))；
*   - 客户端发出的数据帧/控制帧一律掩码（RFC 6455 §5.3）；
*     服务端发来的帧若带掩码，视为协议错误（1002）并断开；
*   - 接收侧按字节累积解析，支持 16 位/64 位扩展长度与跨帧分片重组；
*   - Ping 自动回 Pong、Close 自动回 Close 并释放连接槽位；
*   - 可选心跳（ARKTCP_CFG_WS_PING_MS>0）：空闲到点主动发 Ping；
*   - 不做 permessage-deflate 扩展；TLS 由传输层（arktcp_tls）提供。
*
* 用法：
* @code
*   arktcp_ws_connect(&srv, 80, "example.com", "/chat", on_open, on_msg,
*                     on_close, arg);
*   // on_open 里可以 arktcp_ws_send_text(c, "hello");
* @endcode
*
* 回调都在协议栈上下文执行，不得阻塞。
*/
#ifndef ARKTCP_WS_H
#define ARKTCP_WS_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 默认端口（ws://） */
#define ARKTCP_WS_PORT 80u
/** 握手固定 GUID（RFC 6455 §1.3） */
#define ARKTCP_WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
/** Sec-WebSocket-Key / Accept 的 base64 长度（不含结尾 0） */
#define ARKTCP_WS_KEY_B64_LEN 24
#define ARKTCP_WS_ACCEPT_B64_LEN 28

/** 帧操作码 */
#define ARKTCP_WS_OP_CONT  0x0u
#define ARKTCP_WS_OP_TEXT  0x1u
#define ARKTCP_WS_OP_BIN   0x2u
#define ARKTCP_WS_OP_CLOSE 0x8u
#define ARKTCP_WS_OP_PING  0x9u
#define ARKTCP_WS_OP_PONG  0xAu

/** 常用关闭码 */
#define ARKTCP_WS_CLOSE_NORMAL    1000u
#define ARKTCP_WS_CLOSE_GOINGAWAY 1001u
#define ARKTCP_WS_CLOSE_PROTO     1002u
#define ARKTCP_WS_CLOSE_TOOBIG    1009u

/** 连接状态 */
typedef enum {
    ARKTCP_WS_CLOSED = 0,
    ARKTCP_WS_CONNECTING,  /**< TCP 三次握手进行中 */
    ARKTCP_WS_HANDSHAKE,   /**< 已发出 Upgrade 请求，等待 101 响应 */
    ARKTCP_WS_OPEN,        /**< 握手完成，可收发数据帧 */
    ARKTCP_WS_CLOSING      /**< 已发 Close，等待对端/超时 */
} arktcp_ws_state_t;

/** 连接对象（内部结构对调用方不透明） */
typedef struct arktcp_ws_conn arktcp_ws_conn_t;

/** 握手成功回调。 */
typedef void (*arktcp_ws_open_fn)(arktcp_ws_conn_t *c, void *arg);
/** 完整消息回调（分片已重组）。opcode 为 TEXT 或 BIN。返回负值中止连接。 */
typedef arktcp_err_t (*arktcp_ws_msg_fn)(arktcp_ws_conn_t *c, uint8_t opcode,
                                         const uint8_t *data, uint16_t len,
                                         void *arg);
/** 连接结束回调（每个连接恰好一次）。code 为关闭码，异常关闭时为 0。 */
typedef void (*arktcp_ws_close_fn)(arktcp_ws_conn_t *c, uint16_t code,
                                   arktcp_err_t err, void *arg);

/** 统计 */
typedef struct {
    uint32_t connects;    /**< 发起连接次数 */
    uint32_t opens;       /**< 握手成功次数 */
    uint32_t open_fail;   /**< 握手失败/超时次数 */
    uint32_t msgs;        /**< 收到完整消息数 */
    uint32_t msg_bytes;   /**< 收到消息总字节 */
    uint32_t frames_tx;   /**< 发出帧数 */
    uint32_t pings;       /**< 发出 Ping 数 */
    uint32_t pongs;       /**< 收到 Pong 数 */
    uint32_t closes;      /**< 正常关闭次数 */
    uint32_t errors;      /**< 协议错误/异常断开次数 */
} arktcp_ws_stats_t;

/** 初始化（幂等）。 */
arktcp_err_t arktcp_ws_init(void);

/**
* @brief 发起 WebSocket 连接。
* @param server   服务器地址
* @param port     端口（0 表示 ARKTCP_WS_PORT）
* @param host     Host 首部值（不可为 NULL，不含端口也可）
* @param path     请求目标（如 "/chat"，可为 NULL 表示 "/"）
* @param on_open  握手成功回调，可为 NULL
* @param on_msg   消息回调，可为 NULL（此时数据被丢弃）
* @param on_close 结束回调，可为 NULL
* @return 连接对象；槽位用尽或参数非法返回 NULL。
*/
arktcp_ws_conn_t *arktcp_ws_connect(const arktcp_ip4_addr_t *server,
                                    uint16_t port, const char *host,
                                    const char *path,
                                    arktcp_ws_open_fn on_open,
                                    arktcp_ws_msg_fn on_msg,
                                    arktcp_ws_close_fn on_close, void *arg);

/** 发送一帧（opcode 为 TEXT/BIN/CONT；非 0 长度自动按需分片不做）。 */
arktcp_err_t arktcp_ws_send(arktcp_ws_conn_t *c, uint8_t opcode,
                           const void *data, uint16_t len);

/** 发送文本消息（UTF-8 不校验）。 */
arktcp_err_t arktcp_ws_send_text(arktcp_ws_conn_t *c, const char *s);

/** 发送 Ping（0~125 字节载荷，可为 NULL）。 */
arktcp_err_t arktcp_ws_ping(arktcp_ws_conn_t *c, const void *data,
                            uint16_t len);

/**
* @brief 主动关闭：发 Close 帧后关闭 TCP（不等对端 Close）。
* @param code 关闭码（0 表示不带状态码）
* @param reason 关闭原因（<=123 字节，可为 NULL）
* @return OK 表示已发送；连接对象随后失效（on_close 在本次调用内触发）。
*/
arktcp_err_t arktcp_ws_close(arktcp_ws_conn_t *c, uint16_t code,
                             const char *reason);

/** 立即中止（不握手，直接 RST）并释放槽位。 */
void arktcp_ws_abort(arktcp_ws_conn_t *c);

/** 查询连接状态（c 可为 NULL）。 */
arktcp_ws_state_t arktcp_ws_state(const arktcp_ws_conn_t *c);

/** 已用槽位数。 */
uint16_t arktcp_ws_active(void);

/** 统计接口。 */
const arktcp_ws_stats_t *arktcp_ws_stats(void);
void arktcp_ws_reset_stats(void);

/** 周期任务（毫秒时间戳，由协议栈主循环调用）。 */
void arktcp_ws_tmr(uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_WS_H */

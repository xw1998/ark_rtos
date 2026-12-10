/**
* @file arktcp_http.h
* @brief HTTP/1.1 客户端（RFC 7230 子集）：GET/HEAD/POST，Content-Length 与
*        chunked 传输编码，Connection: close。
*
* 设计：
*   - 请求由调用方给定 method/host/path/额外首部/可选 body；
*   - 响应头部在内部缓冲（ARKTCP_CFG_HTTP_HDR_MAX）中逐字节解析，
*     认出状态行、Content-Length、Transfer-Encoding: chunked、Connection；
*   - 响应体按块回调交付，不做整体缓存（适合大文件与低 RAM）；
*   - 整个会话有活动超时（ARKTCP_CFG_HTTP_TIMEOUT_MS），超时即中止；
*   - 支持 keep-alive 连接复用（响应可完整定界且对端不要求 close 时保留连接）；
*   - 支持 3xx 重定向自动跟随（相对路径与 http:// 绝对 URL，可跨主机解析）；
*   - 不支持 TLS/HTTP2。
*
* 回调都在协议栈上下文执行，不得阻塞。
*/
#ifndef ARKTCP_HTTP_H
#define ARKTCP_HTTP_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_HTTP_PORT 80u
/** content_length 未知（chunked 或靠连接关闭判定） */
#define ARKTCP_HTTP_LEN_UNKNOWN 0xFFFFFFFFu

typedef struct {
    uint16_t status;          /**< 状态码，如 200 */
    uint16_t http_minor;      /**< HTTP/1.x 的 x */
    uint8_t chunked;          /**< 1 = Transfer-Encoding: chunked */
    uint8_t conn_close;       /**< 1 = 对端声明 Connection: close */
    uint32_t content_length;  /**< 头中的 Content-Length，未知为 LEN_UNKNOWN */
} arktcp_http_resp_t;

/** 响应体回调；data 的有效期仅在本次调用内。返回负值中止请求。 */
typedef arktcp_err_t (*arktcp_http_body_cb_t)(void *arg, const uint8_t *data,
                                              uint16_t len);
/** 响应头解析完成回调（此时 resp 已填好）；返回负值中止。 */
typedef arktcp_err_t (*arktcp_http_hdr_cb_t)(void *arg,
                                             const arktcp_http_resp_t *resp);
/** 结束回调：err=OK 表示响应完整收完。 */
typedef void (*arktcp_http_done_cb_t)(arktcp_err_t err,
                                      const arktcp_http_resp_t *resp,
                                      void *arg);

/** 初始化（幂等）。 */
arktcp_err_t arktcp_http_init(void);

/**
* @brief 发起请求。
* @param server     服务器地址
* @param port       端口（0 表示 80）
* @param method     "GET"/"HEAD"/"POST" 等
* @param host       Host 首部值（可含端口），不可为 NULL
* @param path       请求目标（如 "/index.html"）
* @param extra_hdrs 追加首部（每行以 CRLF 结尾），可为 NULL
* @param body       请求体，可为 NULL
* @param body_len   请求体长度
* @return ERR_INPROGRESS 表示已发起。
*/
arktcp_err_t arktcp_http_request(const arktcp_ip4_addr_t *server, uint16_t port,
                                 const char *method, const char *host,
                                 const char *path, const char *extra_hdrs,
                                 const void *body, uint16_t body_len,
                                 arktcp_http_hdr_cb_t on_hdr,
                                 arktcp_http_body_cb_t on_body,
                                 arktcp_http_done_cb_t on_done, void *arg);

/** 单次请求选项。 */
typedef struct {
    uint8_t keep_alive;     /**< 1 = 请求复用连接（默认关闭） */
    uint8_t max_redirects;  /**< 0 = 不跟随重定向；>0 为该请求的跟随上限 */
} arktcp_http_opts_t;

/** 带选项的请求（opts 可为 NULL，等价于 keep_alive=0、不跟随重定向）。 */
arktcp_err_t arktcp_http_request_ex(const arktcp_ip4_addr_t *server,
                                    uint16_t port, const char *method,
                                    const char *host, const char *path,
                                    const char *extra_hdrs,
                                    const void *body, uint16_t body_len,
                                    const arktcp_http_opts_t *opts,
                                    arktcp_http_hdr_cb_t on_hdr,
                                    arktcp_http_body_cb_t on_body,
                                    arktcp_http_done_cb_t on_done, void *arg);

/** 带选项的 GET（可跟随重定向、可复用连接）。 */
arktcp_err_t arktcp_http_get_ex(const arktcp_ip4_addr_t *server, uint16_t port,
                                const char *host, const char *path,
                                const arktcp_http_opts_t *opts,
                                arktcp_http_hdr_cb_t on_hdr,
                                arktcp_http_body_cb_t on_body,
                                arktcp_http_done_cb_t on_done, void *arg);

/** 当前空闲（keep-alive）连接数。 */
uint16_t arktcp_http_conn_idle(void);

/** 关闭所有空闲连接。 */
void arktcp_http_conn_close(void);

/** GET 便捷封装。 */
arktcp_err_t arktcp_http_get(const arktcp_ip4_addr_t *server, uint16_t port,
                             const char *host, const char *path,
                             arktcp_http_hdr_cb_t on_hdr,
                             arktcp_http_body_cb_t on_body,
                             arktcp_http_done_cb_t on_done, void *arg);

/** 取消全部请求（不回调）。 */
void arktcp_http_abort(void);

/** 是否有请求在进行。 */
int arktcp_http_busy(void);

/** 定时器（内部已挂到 arktcp_tmr）。 */
void arktcp_http_tmr(uint32_t now_ms);

typedef struct {
    uint32_t requests;
    uint32_t responses;
    uint32_t timeouts;
    uint32_t errors;
    uint32_t bytes;       /**< 已交付的响应体字节数 */
} arktcp_http_stats_t;
void arktcp_http_stats(arktcp_http_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_HTTP_H */

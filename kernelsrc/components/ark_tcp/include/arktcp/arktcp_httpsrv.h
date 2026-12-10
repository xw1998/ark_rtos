/**
* @file arktcp_httpsrv.h
* @brief HTTP/1.1 服务端（RFC 7230/7231 的服务器侧最小实现）。
*
* 设计：
*   - 监听 TCP 端口（默认 80），每个连接一个静态槽位，不分配堆内存。
*   - 请求行与头部按 \r\n（也接受裸 \n）切分，支持 GET/HEAD，其它方法
*     回 501 并在应答后关闭连接。
*   - 响应内容由应用回调提供：回调拿到方法、路径、查询串，填写状态码、
*     Content-Type 与 body；返回 1 表示已处理，返回 0 由服务端回 404。
*   - HTTP/1.1 默认 keep-alive，HTTP/1.0 默认关闭；两者都可被
*     `Connection` 头覆盖。响应总是带 Content-Length 定界。
*   - 请求/响应共用一块静态缓冲；body 放得下时整体拷贝，放不下时直接
*     引用回调提供的指针（此时 body 必须在响应发送完成前保持有效）。
*
* 使用：
*   arktcp_httpsrv_set_handler(my_handler, NULL);
*   arktcp_httpsrv_start(80);
*   // my_handler 里填写 resp 字段并 return 1。
*
* 限制：不做 TLS（HTTPS 由移植层在 TLS 上再跑本模块）、不做分块请求体、
*       不做 HTTP/2、不做 ServeDir 之类的文件系统映射（由回调自行读取）。
*/
#ifndef ARKTCP_HTTPSRV_H
#define ARKTCP_HTTPSRV_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_HTTPSRV_PORT 80u

/** 应用回调填写的响应描述。 */
typedef struct {
    uint16_t status;          /**< 状态码，默认 200 */
    const char *content_type; /**< Content-Type，NULL 时用 text/plain */
    const void *body;         /**< 响应体；NULL 表示无 body */
    uint32_t body_len;        /**< 响应体长度（HEAD 时只用于 Content-Length） */
    int keep_alive;           /**< 1 = 应答后保持连接；0 = 关闭 */
    const char *extra_headers;/**< 追加头（如 "Cache-Control: no-store\r\n"） */
} arktcp_httpsrv_resp_t;

/** 请求处理回调。
 *  @param method  "GET" 或 "HEAD"
 *  @param path    路径（不含查询串），以 '/' 开头
 *  @param query   查询串（'?' 之后），无则为空串
 *  @return 1 = 已处理（使用 resp 内容）；0 = 未找到，服务端回 404
 *  @note  path/query 指向协议栈内部缓冲，仅在回调期间有效。 */
typedef int (*arktcp_httpsrv_handler_fn)(const char *method,
                                         const char *path,
                                         const char *query,
                                         void *arg,
                                         arktcp_httpsrv_resp_t *resp);

/** 注册请求处理回调；fn 为 NULL 时所有请求回 404。 */
void arktcp_httpsrv_set_handler(arktcp_httpsrv_handler_fn fn, void *arg);

/** 初始化（幂等）。 */
arktcp_err_t arktcp_httpsrv_init(void);

/** 启动监听。port=0 使用 ARKTCP_CFG_HTTPSRV_PORT。重复调用幂等。 */
arktcp_err_t arktcp_httpsrv_start(uint16_t port);

/** 停止监听并中止所有连接。 */
void arktcp_httpsrv_stop(void);

/** 是否正在监听（1/0）。 */
int arktcp_httpsrv_running(void);

/** 当前活动连接数。 */
uint16_t arktcp_httpsrv_conns(void);

typedef struct {
    uint32_t requests;   /**< 收到的完整请求数 */
    uint32_t gets;       /**< GET 请求数 */
    uint32_t heads;      /**< HEAD 请求数 */
    uint32_t others;     /**< 其它方法（501）数 */
    uint32_t responses;  /**< 已发送的响应数 */
    uint32_t errors;     /**< 4xx/5xx 响应数 */
    uint32_t bytes_out;  /**< 已发送的响应字节数 */
} arktcp_httpsrv_stats_t;

void arktcp_httpsrv_stats(arktcp_httpsrv_stats_t *out);
void arktcp_httpsrv_reset_stats(void);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_HTTPSRV_H */

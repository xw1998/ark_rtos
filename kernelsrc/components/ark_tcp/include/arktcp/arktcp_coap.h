/**
* @file arktcp_coap.h
* @brief CoAP（RFC 7252）客户端与服务端，含 Observe（RFC 7641）与
*        Block1/Block2 分块（RFC 7959）。
*
* 设计：
*   - 纯静态内存：服务端一个 UDP PCB、观察者表、去重表、Block1 重组缓冲；
*     客户端请求槽位（`ARKTCP_CFG_COAP_CLIENTS`）各自保存路径与载荷；
*   - 单实例服务端：一个 handler 接管所有资源，由应用按 path 分派；
*   - CON 请求由服务端回 piggyback ACK（同一 Message ID），NON 请求回新的
*     NON 响应；重复的 CON 请求命中服务端去重表时重发缓存响应，不再调用
*     handler（幂等）；
*   - 客户端 CON 请求按 ACK_TIMEOUT 指数退避重传（2s/4s/8s/16s，共
*     `ARKTCP_CFG_COAP_MAX_RETRANSMIT` 次），收到空 ACK 后等待独立响应，
*     收到 RST 或耗尽重传后回调错误；
*   - Observe：服务端在 GET 响应中携带 Observe 选项并登记观察者，之后
*     `arktcp_coap_notify()` 按资源路径向所有观察者推送 NON 通知（序号递增）。
*
* 用法（服务端）：
*   static int my_handler(const arktcp_coap_req_t *req,
*                         arktcp_coap_resp_t *resp, void *arg)
*   {
*       if (strcmp(req->path, "hello") == 0) {
*           resp->payload = "world";
*           resp->payload_len = 5;
*           return 0;
*       }
*       resp->code = ARKTCP_COAP_404_NOT_FOUND;
*       return 0;
*   }
*   arktcp_coap_start(ARKTCP_COAP_PORT, my_handler, NULL);
*
* 用法（客户端）：
*   arktcp_coap_client_req_t *r = arktcp_coap_request(&dst, ARKTCP_COAP_PORT,
*                                  ARKTCP_COAP_GET, "hello", cb, NULL);
*   arktcp_coap_request_send(r);
*
* 路径写法：不带前导 '/'，层级用 '/'，例如 "sensors/temp"；查询串用
* "k=v&k2=v2"，由 `arktcp_coap_request_query()` 或服务端解析得到。
*/
#ifndef ARKTCP_COAP_H
#define ARKTCP_COAP_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 默认 CoAP 端口 */
#define ARKTCP_COAP_PORT 5683u

/** 报文类型 */
#define ARKTCP_COAP_TYPE_CON 0u
#define ARKTCP_COAP_TYPE_NON 1u
#define ARKTCP_COAP_TYPE_ACK 2u
#define ARKTCP_COAP_TYPE_RST 3u

/** 方法码（Code 字段的低 5 位） */
#define ARKTCP_COAP_GET    1u
#define ARKTCP_COAP_POST   2u
#define ARKTCP_COAP_PUT    3u
#define ARKTCP_COAP_DELETE 4u

/** 响应码（class.detail 的 8 位编码） */
#define ARKTCP_COAP_201_CREATED        65u
#define ARKTCP_COAP_202_DELETED        66u
#define ARKTCP_COAP_203_VALID          67u
#define ARKTCP_COAP_204_CHANGED        68u
#define ARKTCP_COAP_205_CONTENT        69u
#define ARKTCP_COAP_231_CONTINUE       95u
#define ARKTCP_COAP_400_BAD_REQUEST    128u
#define ARKTCP_COAP_401_UNAUTHORIZED   129u
#define ARKTCP_COAP_402_BAD_OPTION     130u
#define ARKTCP_COAP_403_FORBIDDEN      131u
#define ARKTCP_COAP_404_NOT_FOUND      132u
#define ARKTCP_COAP_405_METHOD         133u
#define ARKTCP_COAP_406_NOT_ACCEPTABLE 134u
#define ARKTCP_COAP_412_PRECONDITION   140u
#define ARKTCP_COAP_413_TOO_LARGE      141u
#define ARKTCP_COAP_415_UNSUPPORTED_CF 143u
#define ARKTCP_COAP_500_INTERNAL       160u
#define ARKTCP_COAP_501_NOT_IMPL       161u
#define ARKTCP_COAP_503_UNAVAILABLE    163u

/** 选项号 */
#define ARKTCP_COAP_OPT_IF_MATCH       1u
#define ARKTCP_COAP_OPT_URI_HOST       3u
#define ARKTCP_COAP_OPT_ETAG           4u
#define ARKTCP_COAP_OPT_IF_NONE_MATCH  5u
#define ARKTCP_COAP_OPT_OBSERVE        6u
#define ARKTCP_COAP_OPT_URI_PORT       7u
#define ARKTCP_COAP_OPT_LOCATION_PATH  8u
#define ARKTCP_COAP_OPT_URI_PATH       11u
#define ARKTCP_COAP_OPT_CONTENT_FORMAT 12u
#define ARKTCP_COAP_OPT_MAX_AGE        14u
#define ARKTCP_COAP_OPT_URI_QUERY      15u
#define ARKTCP_COAP_OPT_ACCEPT         17u
#define ARKTCP_COAP_OPT_LOCATION_QUERY 20u
#define ARKTCP_COAP_OPT_BLOCK2         23u
#define ARKTCP_COAP_OPT_BLOCK1         27u
#define ARKTCP_COAP_OPT_SIZE2          28u
#define ARKTCP_COAP_OPT_PROXY_URI      35u
#define ARKTCP_COAP_OPT_PROXY_SCHEME   39u
#define ARKTCP_COAP_OPT_SIZE1          60u

/** 常用 Content-Format */
#define ARKTCP_COAP_CT_TEXT   0u   /**< text/plain;charset=utf-8 */
#define ARKTCP_COAP_CT_LINK   40u  /**< application/link-format */
#define ARKTCP_COAP_CT_XML    41u  /**< application/xml */
#define ARKTCP_COAP_CT_OCTETS 42u  /**< application/octet-stream */
#define ARKTCP_COAP_CT_EXI    47u
#define ARKTCP_COAP_CT_JSON   50u  /**< application/json */
#define ARKTCP_COAP_CT_CBOR   60u  /**< application/cbor */

/** 无该选项时的哨兵值 */
#define ARKTCP_COAP_NO_UINT  0xFFFFu
#define ARKTCP_COAP_NO_OBS   0xFFFFFFFFu

#define ARKTCP_COAP_TOKEN_MAX 8
#define ARKTCP_COAP_PATH_MAX  64
#define ARKTCP_COAP_QUERY_MAX 64

/** 解析后的请求视图（服务端 handler 入参；字段只读）。 */
typedef struct arktcp_coap_req {
    arktcp_ip4_addr_t src;             /**< 对端地址 */
    uint16_t src_port;                 /**< 对端端口 */
    uint8_t  type;                     /**< CON / NON */
    uint8_t  code;                     /**< 方法码 */
    uint16_t msg_id;
    uint8_t  token_len;
    uint8_t  token[ARKTCP_COAP_TOKEN_MAX];
    char     path[ARKTCP_COAP_PATH_MAX];   /**< "a/b"，无前导 '/' */
    char     query[ARKTCP_COAP_QUERY_MAX]; /**< "k=v&k2=v2" */
    uint16_t content_format;           /**< 无则为 ARKTCP_COAP_NO_UINT */
    uint16_t accept;                   /**< 无则为 ARKTCP_COAP_NO_UINT */
    uint32_t observe;                  /**< 无则 ARKTCP_COAP_NO_OBS；0=注册 1=注销 */
    uint8_t  has_block1;
    uint16_t block1_num;
    uint8_t  block1_more;
    uint8_t  block1_szx;
    uint8_t  has_block2;
    uint16_t block2_num;
    uint8_t  block2_more;
    uint8_t  block2_szx;
    const uint8_t *payload;            /**< 指向协议栈临时缓冲，回调返回后失效 */
    uint16_t payload_len;
} arktcp_coap_req_t;

/** 处理结果（由应用填充，未填字段取默认值）。 */
typedef struct arktcp_coap_resp {
    uint16_t code;              /**< 默认 2.05 Content */
    uint16_t content_format;    /**< ARKTCP_COAP_NO_UINT 表示不发送 */
    const void *payload;        /**< 本次发送期间必须有效 */
    uint16_t payload_len;
    uint32_t max_age;           /**< 0 = 不发送 Max-Age */
} arktcp_coap_resp_t;

/** 服务端资源回调。返回 0 表示按 resp 应答；非 0 表示内部错误（回 5.00）。 */
typedef int (*arktcp_coap_handler_fn)(const arktcp_coap_req_t *req,
                                      arktcp_coap_resp_t *resp, void *arg);

/** 统计 */
typedef struct arktcp_coap_stats {
    uint32_t requests;      /**< 服务端收到的请求（含重复） */
    uint32_t responses;     /**< 服务端发出的响应 */
    uint32_t duplicates;    /**< 命中去重表重发缓存的次数 */
    uint32_t errors;        /**< 解析失败/无法应答 */
    uint32_t notifications; /**< Observe 通知发送数 */
    uint32_t client_sent;   /**< 客户端发出的请求 */
    uint32_t client_retrans;/**< 客户端重传次数 */
    uint32_t client_timeout;/**< 客户端超时次数 */
    uint32_t client_rst;    /**< 客户端收到 RST 次数 */
} arktcp_coap_stats_t;

/** 初始化（幂等；arktcp_init() 已调用）。可重复调用以完整复位。 */
arktcp_err_t arktcp_coap_init(void);

/** 启动服务端：监听 port（0 表示 ARKTCP_CFG_COAP_PORT）。 */
arktcp_err_t arktcp_coap_start(uint16_t port, arktcp_coap_handler_fn handler,
                               void *arg);

/** 停止服务端并清空观察者。 */
void arktcp_coap_stop(void);

/** 服务端是否运行。 */
int arktcp_coap_running(void);

/** 观察者数量。 */
uint16_t arktcp_coap_observer_count(void);

/** 向 path 的所有观察者推送通知，返回发送数。payload 仅本次调用期间有效。 */
int arktcp_coap_notify(const char *path, const void *payload,
                       uint16_t payload_len, uint16_t content_format);

/** 取统计。 */
void arktcp_coap_stats(arktcp_coap_stats_t *out);

/** 清空统计。 */
void arktcp_coap_reset_stats(void);

/** 定时入口（由 arktcp_tmr 调用）。 */
void arktcp_coap_tmr(uint32_t now_ms);

/* ---------------------------------------------------------------- */
/* 客户端                                                            */
/* ---------------------------------------------------------------- */

typedef struct arktcp_coap_client_req arktcp_coap_client_req_t;

/** 响应回调：err 为 0 时 code/payload 有效；err 非 0 时表示失败。 */
typedef void (*arktcp_coap_resp_fn)(arktcp_coap_client_req_t *req, int err,
                                    uint8_t code, const uint8_t *payload,
                                    uint16_t payload_len, void *arg);

/** 分配一个客户端请求槽位；失败返回 NULL。slot 满后需等待回调/超时释放。 */
arktcp_coap_client_req_t *arktcp_coap_request(const arktcp_ip4_addr_t *dst,
                                              uint16_t port, uint8_t method,
                                              const char *path,
                                              arktcp_coap_resp_fn cb,
                                              void *arg);

/** 设置请求载荷（拷贝进槽位缓冲；len 超容量返回 ERR_MEM）。 */
arktcp_err_t arktcp_coap_request_payload(arktcp_coap_client_req_t *req,
                                         const void *data, uint16_t len,
                                         uint16_t content_format);

/** 设置 Accept 选项。 */
arktcp_err_t arktcp_coap_request_accept(arktcp_coap_client_req_t *req,
                                        uint16_t content_format);

/** 设置查询串（如 "k=v"，拷贝）。 */
arktcp_err_t arktcp_coap_request_query(arktcp_coap_client_req_t *req,
                                       const char *query);

/** 设置 Observe（0 = 注册，1 = 注销）。 */
arktcp_err_t arktcp_coap_request_observe(arktcp_coap_client_req_t *req,
                                         uint32_t value);

/** 发送请求（CON）。成功后槽位保持到回调或超时。 */
arktcp_err_t arktcp_coap_request_send(arktcp_coap_client_req_t *req);

/** 取消请求并释放槽位（不回调）。 */
void arktcp_coap_request_cancel(arktcp_coap_client_req_t *req);

/* ---------------------------------------------------------------- */
/* 外部传输（如 DTLS/coaps）：把 CoAP 报文交给自定义收发通道          */
/* ---------------------------------------------------------------- */
/**
 * 外部发送函数：把 buf/len（完整的 CoAP 报文）发给 dst:port。
 * 返回 ARKTCP_ERR_OK 表示已交付传输层。
 */
typedef arktcp_err_t (*arktcp_coap_tx_fn)(void *arg,
                                          const arktcp_ip4_addr_t *dst,
                                          uint16_t port, const uint8_t *buf,
                                          uint16_t len);

/**
 * 注册外部传输通道，id 取值 1..ARKTCP_CFG_COAP_TRANSPORTS-1（0 保留给
 * 内置 UDP）。id 已注册时覆盖；tx 传 NULL 表示注销该 id。
 */
arktcp_err_t arktcp_coap_set_transport(uint8_t id, arktcp_coap_tx_fn tx,
                                       void *arg);

/** 让指定客户端请求使用外部传输 id（0 = 内置 UDP）。须在 send 前调用。 */
arktcp_err_t arktcp_coap_request_transport(arktcp_coap_client_req_t *req,
                                           uint8_t id);

/**
 * 服务端改用外部传输 id 发送响应/通知，且不创建 UDP PCB
 * （收到的报文由 arktcp_coap_server_input() 注入）。须在 start 之前调用。
 */
arktcp_err_t arktcp_coap_start_transport(uint8_t id,
                                         arktcp_coap_handler_fn handler,
                                         void *arg);

/** 把外部通道收到的数据报注入客户端（匹配请求槽位并完成回调）。 */
arktcp_err_t arktcp_coap_client_input(const arktcp_ip4_addr_t *src,
                                     uint16_t port, const uint8_t *buf,
                                     uint16_t len);

/** 把外部通道收到的数据报注入服务端（去重 + 调用 handler）。 */
arktcp_err_t arktcp_coap_server_input(const arktcp_ip4_addr_t *src,
                                     uint16_t port, const uint8_t *buf,
                                     uint16_t len);

/** 响应 Location-Path（仅在响应回调内调用有效；无则空串；NULL 安全）。 */
const char *arktcp_coap_resp_location(const arktcp_coap_client_req_t *req);

/** 响应 Content-Format（仅在响应回调内有效；无则 ARKTCP_COAP_NO_UINT）。 */
uint16_t arktcp_coap_resp_content_format(const arktcp_coap_client_req_t *req);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_COAP_H */

/**
* @file arktcp_mqtt.h
* @brief MQTT 客户端：协议级别 3.1.1（默认）与 5.0。QoS0/QoS1/QoS2 收，
*        QoS0/QoS1 发，订阅/退订，保活心跳，遗嘱消息，用户名口令；v5 侧
*        支持属性（会话过期间隔、接收上限、最大报文、主题别名、用户属性、
*        遗嘱延迟等）、原因码、订阅选项（No Local / RAP / Retain Handling）、
*        共享订阅 `$share/<group>/<filter>`。
*
* 设计：
*   - 单连接、单执行上下文，报文在内部缓冲（ARKTCP_CFG_MQTT_TX_BUF /
*     _RX_BUF）里序列化与还原，不做动态分配；
*   - 收方向的报文按「固定头 + 变长剩余长度」增量解析，粘包/半包都能处理；
*   - QoS1 发出的报文在 ARKTCP_CFG_MQTT_INFLIGHT 个槽位里留备份，
*     超过 ARKTCP_CFG_MQTT_RETRY_MS 未收到 PUBACK 则以 DUP 重发，
*     重发次数用尽后回调连接错误；备份缓冲小于报文时不重传（只等应答）；
*   - 保活：空闲半个 keepalive 发 PINGREQ，整周期无 PINGRESP 判超时；
*   - clean_session=0 时，收到 CONNACK 后自动重订已登记的主题。
*
* 回调都在协议栈上下文执行，不得阻塞。
*/
#ifndef ARKTCP_MQTT_H
#define ARKTCP_MQTT_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_MQTT_PORT 1883u

/* 协议级别 */
#define ARKTCP_MQTT_V311 4u
#define ARKTCP_MQTT_V5   5u

/* MQTT 5 原因码（常用子集） */
#define ARKTCP_MQTT_RC_SUCCESS              0x00u
#define ARKTCP_MQTT_RC_NO_MATCHING_SUBS     0x10u
#define ARKTCP_MQTT_RC_NO_SUBSCRIPTION      0x11u
#define ARKTCP_MQTT_RC_UNSPECIFIED          0x80u
#define ARKTCP_MQTT_RC_MALFORMED            0x81u
#define ARKTCP_MQTT_RC_PROTOCOL_ERROR       0x82u
#define ARKTCP_MQTT_RC_IMPL_SPECIFIC        0x83u
#define ARKTCP_MQTT_RC_UNSUPPORTED_PROTO    0x84u
#define ARKTCP_MQTT_RC_BAD_CLIENT_ID        0x85u
#define ARKTCP_MQTT_RC_BAD_CREDENTIALS      0x86u
#define ARKTCP_MQTT_RC_NOT_AUTHORIZED       0x87u
#define ARKTCP_MQTT_RC_SERVER_UNAVAILABLE   0x88u
#define ARKTCP_MQTT_RC_SERVER_BUSY          0x89u
#define ARKTCP_MQTT_RC_BANNED               0x8Au
#define ARKTCP_MQTT_RC_BAD_AUTH             0x8Cu
#define ARKTCP_MQTT_RC_KEEPALIVE_TIMEOUT    0x8Du
#define ARKTCP_MQTT_RC_SESSION_TAKEN        0x8Eu
#define ARKTCP_MQTT_RC_TOPIC_FILTER_INVALID 0x8Fu
#define ARKTCP_MQTT_RC_TOPIC_INVALID        0x90u
#define ARKTCP_MQTT_RC_PACKET_ID_IN_USE     0x91u
#define ARKTCP_MQTT_RC_PACKET_TOO_LARGE     0x95u
#define ARKTCP_MQTT_RC_QUOTA_EXCEEDED       0x97u
#define ARKTCP_MQTT_RC_PAYLOAD_FORMAT       0x99u
#define ARKTCP_MQTT_RC_RETAIN_NOT_SUPPORTED 0x9Au
#define ARKTCP_MQTT_RC_QOS_NOT_SUPPORTED    0x9Bu
#define ARKTCP_MQTT_RC_SHARED_NOT_SUPPORTED 0x9Eu

/* CONNACK 返回码 */
#define ARKTCP_MQTT_ACCEPTED          0x00u
#define ARKTCP_MQTT_BAD_PROTO_VER     0x01u
#define ARKTCP_MQTT_ID_REJECTED       0x02u
#define ARKTCP_MQTT_SERVER_UNAVAILABLE 0x03u
#define ARKTCP_MQTT_BAD_CREDENTIALS   0x04u
#define ARKTCP_MQTT_NOT_AUTHORIZED    0x05u

/** 收到的消息；topic/payload 只在回调期间有效。 */
typedef struct {
    uint8_t qos;              /**< 0/1/2 */
    uint8_t retain;           /**< 保留标志 */
    uint8_t dup;              /**< 重发标志 */
    uint16_t packet_id;       /**< QoS>0 时的报文标识 */
    const char *topic;        /**< 主题（不以 0 结尾，按 topic_len 取） */
    uint16_t topic_len;
    const uint8_t *payload;   /**< 载荷 */
    uint16_t payload_len;
    uint8_t ver;              /**< 报文来自的协议级别（4/5） */
    uint16_t topic_alias;     /**< v5 主题别名（0 = 无） */
    uint32_t subscription_id; /**< v5 订阅标识（0 = 无） */
    const uint8_t *props;     /**< v5 属性块原始字节（可为 NULL） */
    uint16_t props_len;
} arktcp_mqtt_msg_t;

/** v5 CONNECT / 遗嘱属性；字段为 0 或 NULL 表示不发送该项。 */
typedef struct {
    uint32_t session_expiry;  /**< 会话过期间隔（秒，property 0x11） */
    uint16_t receive_maximum; /**< 客户端接收上限（0x21） */
    uint32_t max_packet_size; /**< 最大报文尺寸（0x27） */
    uint16_t topic_alias_max; /**< 客户端愿意接受的最大主题别名（0x22） */
    uint8_t request_response_info;  /**< 0x19，0/1 */
    uint8_t request_problem_info;   /**< 0x17，0xFF = 不发送 */
    uint32_t will_delay;      /**< 遗嘱延迟（秒，遗嘱属性 0x18） */
    const char *user_key;     /**< 用户属性键（0x26），NULL = 不发送 */
    const char *user_val;     /**< 用户属性值 */
} arktcp_mqtt_props_t;

/** v5 发布选项；全 0 / NULL 表示用最简形式。 */
typedef struct {
    uint16_t topic_alias;     /**< 主题别名（0x23），0 = 不使用 */
    uint32_t message_expiry;  /**< 消息过期间隔（秒，0x02） */
    uint8_t payload_format;   /**< 0x01，0xFF = 不发送（0 = 未指定 / 1 = UTF-8） */
    const char *content_type;      /**< 0x03 */
    const char *response_topic;    /**< 0x08 */
    const uint8_t *correlation;    /**< 0x09 相关数据 */
    uint16_t correlation_len;
} arktcp_mqtt_pub_opts_t;

/** v5 订阅选项。 */
typedef struct {
    uint8_t no_local;         /**< 不回送自己发布的消息 */
    uint8_t retain_as_published; /**< 保留发布时的 Retain 标志 */
    uint8_t retain_handling;  /**< 0 = 总是发送保留消息；1 = 仅新订阅；2 = 不发送 */
} arktcp_mqtt_sub_opts_t;

typedef struct {
    uint32_t connects;        /**< 发起的连接次数 */
    uint32_t connacks;        /**< 收到的 CONNACK 次数 */
    uint32_t pubs_in;         /**< 收到的 PUBLISH 数 */
    uint32_t pubs_out;        /**< 发出的 PUBLISH 数 */
    uint32_t pings;           /**< 发出的 PINGREQ 数 */
    uint32_t retransmits;     /**< QoS1 重传次数 */
    uint32_t errors;          /**< 异常次数 */
    uint32_t subacks;         /**< 收到的 SUBACK 数 */
    uint32_t unsubacks;       /**< 收到的 UNSUBACK 数 */
    uint8_t last_suback_reason;   /**< 最近一次 SUBACK 的原因码（v5） */
    uint8_t last_unsuback_reason; /**< 最近一次 UNSUBACK 的原因码（v5） */
} arktcp_mqtt_stats_t;

/** 连接状态回调：connected=1 表示 CONNACK 成功；0 表示失败或连接断开。 */
typedef void (*arktcp_mqtt_conn_cb_t)(void *arg, int connected,
                                      arktcp_err_t err);
/** 消息回调。 */
typedef void (*arktcp_mqtt_msg_cb_t)(void *arg,
                                     const arktcp_mqtt_msg_t *msg);

/** 初始化（幂等，会清空已有会话）。 */
arktcp_err_t arktcp_mqtt_init(void);

/**
* @brief 连接服务器并发起 CONNECT。
* @param server       服务器地址
* @param port         端口（0 = 1883）
* @param client_id    客户端标识（不可为 NULL）
* @param user         用户名，可为 NULL
* @param pass         口令，可为 NULL（user 为 NULL 时忽略）
* @param will_topic   遗嘱主题，可为 NULL
* @param will_msg     遗嘱载荷，可为 NULL
* @param will_len     遗嘱载荷长度
* @param will_qos     遗嘱 QoS（0/1/2）
* @param will_retain  遗嘱保留标志（0/1）
* @param clean_session 1 = 清理会话
* @param keepalive_s  保活秒数（0 = 不发心跳，须与服务端一致）
* @param on_conn      连接状态回调，可为 NULL
* @param on_msg       消息回调，可为 NULL
* @param arg          回调私有参数
* @return ERR_INPROGRESS 表示已发起；其它错误表示立即失败
*/
arktcp_err_t arktcp_mqtt_connect(const arktcp_ip4_addr_t *server, uint16_t port,
                                 const char *client_id, const char *user,
                                 const char *pass, const char *will_topic,
                                 const uint8_t *will_msg, uint16_t will_len,
                                 uint8_t will_qos, uint8_t will_retain,
                                 uint8_t clean_session, uint16_t keepalive_s,
                                 arktcp_mqtt_conn_cb_t on_conn,
                                 arktcp_mqtt_msg_cb_t on_msg, void *arg);

/**
* @brief 带协议级别与 v5 属性的连接入口。
* @param version  ARKTCP_MQTT_V311（4）或 ARKTCP_MQTT_V5（5）
* @param props    v5 属性，可为 NULL（仅 v5 生效）
* 其余参数与 arktcp_mqtt_connect() 相同；clean_session 在 v5 中即 Clean Start。
*/
arktcp_err_t arktcp_mqtt_connect_ex(const arktcp_ip4_addr_t *server,
                                    uint16_t port, uint8_t version,
                                    const char *client_id, const char *user,
                                    const char *pass, const char *will_topic,
                                    const uint8_t *will_msg, uint16_t will_len,
                                    uint8_t will_qos, uint8_t will_retain,
                                    uint8_t clean_session, uint16_t keepalive_s,
                                    const arktcp_mqtt_props_t *props,
                                    arktcp_mqtt_conn_cb_t on_conn,
                                    arktcp_mqtt_msg_cb_t on_msg, void *arg);

/** 发送 DISCONNECT 并关闭连接。 */
arktcp_err_t arktcp_mqtt_disconnect(void);

/** 立即中止（不发 DISCONNECT）。 */
void arktcp_mqtt_abort(void);

/** 1 = 已收到 CONNACK 成功。 */
int arktcp_mqtt_is_connected(void);

/**
* @brief 订阅主题；QoS 会被夹到 0..1。
* @return >0 报文标识；<0 错误码
*/
int arktcp_mqtt_subscribe(const char *topic, uint8_t qos);

/** v5 订阅：可带订阅选项（No Local / RAP / Retain Handling）。 */
int arktcp_mqtt_subscribe_ex(const char *topic, uint8_t qos,
                             const arktcp_mqtt_sub_opts_t *opts);

/** 共享订阅 `$share/<group>/<filter>`（v5；v3.1.1 服务端多支持该语法）。 */
int arktcp_mqtt_shared_subscribe(const char *group, const char *topic,
                                 uint8_t qos);

/** 退订主题。返回 >0 报文标识；<0 错误码。 */
int arktcp_mqtt_unsubscribe(const char *topic);

/**
* @brief 发布消息。
* @param qos 0/1（>1 按 1 处理）
* @return QoS0 返回 0；QoS1 返回报文标识；<0 错误码
*/
int arktcp_mqtt_publish(const char *topic, const void *payload, uint16_t len,
                        uint8_t qos, uint8_t retain);

/** v5 发布：可带主题别名、消息过期、内容类型、响应主题、相关数据。 */
int arktcp_mqtt_publish_ex(const char *topic, const void *payload,
                           uint16_t len, uint8_t qos, uint8_t retain,
                           const arktcp_mqtt_pub_opts_t *opts);

/** 周期处理：保活心跳、QoS1 重传、连接超时。 */
void arktcp_mqtt_tmr(uint32_t now_ms);

/** 读取统计。 */
void arktcp_mqtt_stats(arktcp_mqtt_stats_t *out);

/** 当前协议级别（4 = 3.1.1，5 = 5.0；未连接时返回 0）。 */
uint8_t arktcp_mqtt_version(void);

/** v5 原因码文本（v3 返回空串）。 */
const char *arktcp_mqtt_reason_str(uint8_t rc);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_MQTT_H */

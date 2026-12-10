/**
* @file arktcp_syslog.h
* @brief syslog 客户端（RFC 5424 over UDP，可降级 RFC 3164 格式）与
*        syslog 服务端（RFC 5426，UDP/514 收报文并解析）。
*
* 设计：
*   - 客户端为「异步排队 + 重传」：`arktcp_syslog_send()` 只入队，
*     由 `arktcp_tmr` 驱动的 `arktcp_syslog_tmr()` 发出并重传，不阻塞
*     调用方（日志调用常出现在中断上下文或错误路径上）；
*   - 队列满时直接丢弃并计入 `dropped`，绝不阻塞、绝不分配内存；
*   - 报文默认 RFC 5424：`<PRI>1 - <hostname> <appname> - - - <msg>`，
*     无 RTC 的系统里时间戳写 NILVALUE `-`（RFC 5424 §6.2.3 允许）；
*     `ARKTCP_CFG_SYSLOG_BSD=1` 时改为 RFC 3164：`<PRI>Mmm dd hh:mm:ss host tag: msg`，
*     需要应用提供时间字符串；
*   - 服务端只做「收 + 解析 + 回调」，不落盘、不转发（存储策略交给应用）。
*
* 使用：
*   arktcp_syslog_set_server(&host_ip, 514);
*   arktcp_syslog_set_appname("sensor");
*   arktcp_syslog_send(ARKTCP_SYSLOG_ERR, "flash write failed");
*
* 限制：客户端只支持 IPv4 单播；不做 TLS（RFC 5425）；不做 RFC 5424
*       STRUCTURED-DATA 的写入（固定 NILVALUE），服务端会原样跳过 SD。
*/
#ifndef ARKTCP_SYSLOG_H
#define ARKTCP_SYSLOG_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_SYSLOG_PORT 514u

/** 严重级别（RFC 5424 §6.2.1）。 */
typedef enum {
    ARKTCP_SYSLOG_EMERG = 0,
    ARKTCP_SYSLOG_ALERT = 1,
    ARKTCP_SYSLOG_CRIT = 2,
    ARKTCP_SYSLOG_ERR = 3,
    ARKTCP_SYSLOG_WARNING = 4,
    ARKTCP_SYSLOG_NOTICE = 5,
    ARKTCP_SYSLOG_INFO = 6,
    ARKTCP_SYSLOG_DEBUG = 7
} arktcp_syslog_sev_t;

/** 设施码（RFC 5424 §6.2.1）。 */
typedef enum {
    ARKTCP_SYSLOG_KERN = 0,
    ARKTCP_SYSLOG_USER = 1,
    ARKTCP_SYSLOG_MAIL = 2,
    ARKTCP_SYSLOG_DAEMON = 3,
    ARKTCP_SYSLOG_AUTH = 4,
    ARKTCP_SYSLOG_SYSLOG = 5,
    ARKTCP_SYSLOG_LPR = 6,
    ARKTCP_SYSLOG_NEWS = 7,
    ARKTCP_SYSLOG_UUCP = 8,
    ARKTCP_SYSLOG_CRON = 9,
    ARKTCP_SYSLOG_AUTHPRIV = 10,
    ARKTCP_SYSLOG_FTP = 11,
    ARKTCP_SYSLOG_LOCAL0 = 16,
    ARKTCP_SYSLOG_LOCAL1 = 17,
    ARKTCP_SYSLOG_LOCAL2 = 18,
    ARKTCP_SYSLOG_LOCAL3 = 19,
    ARKTCP_SYSLOG_LOCAL4 = 20,
    ARKTCP_SYSLOG_LOCAL5 = 21,
    ARKTCP_SYSLOG_LOCAL6 = 22,
    ARKTCP_SYSLOG_LOCAL7 = 23
} arktcp_syslog_fac_t;

/** 客户端统计。 */
typedef struct {
    uint32_t queued;    /**< 累计入队 */
    uint32_t sent;      /**< 累计成功发出 */
    uint32_t retries;   /**< 重传次数 */
    uint32_t dropped;   /**< 队列满丢弃 */
    uint32_t errors;    /**< 发送失败（无 PCB / 发送错误） */
} arktcp_syslog_stats_t;

/* ---------------------------------------------------------------- */
/* 客户端                                                            */
/* ---------------------------------------------------------------- */
/** 初始化（幂等）：清空队列与统计，不建立 socket。 */
arktcp_err_t arktcp_syslog_init(void);

/** 设置服务器；port 为 0 时用 514。未设置服务器时 send 直接失败。 */
arktcp_err_t arktcp_syslog_set_server(const arktcp_ip4_addr_t *ip,
                                      uint16_t port);

/** 设置设施码（默认 USER），非法值返回 ERR_VAL。 */
arktcp_err_t arktcp_syslog_set_facility(uint8_t facility);

/** 设置 APP-NAME（默认 "arktcp"），最长 ARKTCP_CFG_SYSLOG_NAME_MAX。 */
arktcp_err_t arktcp_syslog_set_appname(const char *name);

/** 设置 HOSTNAME（默认 "arktcp"），最长 ARKTCP_CFG_SYSLOG_NAME_MAX。 */
arktcp_err_t arktcp_syslog_set_hostname(const char *name);

/** 入队一条日志；msg 为 NUL 结尾字符串（不含换行）。
 *  返回 ERR_MEM 表示队列满（该条已被丢弃并计数）。 */
arktcp_err_t arktcp_syslog_send(uint8_t severity, const char *msg);

/** 同上，但显式给长度（允许消息内出现 '\0' 之外任意字节，不做转义）。 */
arktcp_err_t arktcp_syslog_send_bin(uint8_t severity, const uint8_t *data,
                                    uint16_t len);

/** 取统计快照（out 可为 NULL）。 */
void arktcp_syslog_stats(arktcp_syslog_stats_t *out);

/** 清零统计。 */
void arktcp_syslog_reset_stats(void);

/** 周期任务：冲刷队列与重传（由 arktcp_tmr 调用）。 */
void arktcp_syslog_tmr(void);

/* ---------------------------------------------------------------- */
/* 服务端（接收端）                                                  */
/* ---------------------------------------------------------------- */
/** 解析后的一条报文视图：所有字符串指针指向内部临时缓冲，
 *  只在回调期间有效，长度按 RFC 5424 的定义给出（可能为 NILVALUE "-"）。 */
typedef struct {
    uint8_t pri;          /**< 0..191 */
    uint8_t facility;     /**< pri >> 3 */
    uint8_t severity;     /**< pri & 7 */
    const char *version;  /**< "1" 或 NULL（RFC 3164） */
    const char *timestamp;
    const char *hostname;
    const char *appname;
    const char *procid;
    const char *msgid;
    const char *msg;      /**< 可能为 NULL */
    arktcp_ip4_addr_t src;
    uint16_t src_port;
} arktcp_syslog_msg_t;

typedef void (*arktcp_syslog_rx_cb_t)(const arktcp_syslog_msg_t *msg,
                                      void *arg);

typedef struct {
    uint32_t rx;         /**< 收到的报文数 */
    uint32_t parsed;     /**< 解析成功并回调 */
    uint32_t malformed;  /**< PRI 缺失/非法被丢弃 */
} arktcp_syslog_srv_stats_t;

/** 设置接收回调。 */
void arktcp_syslog_srv_set_handler(arktcp_syslog_rx_cb_t cb, void *arg);

/** 启动服务端；port 为 0 时用 514。重复调用无副作用。 */
arktcp_err_t arktcp_syslog_srv_start(uint16_t port);

/** 停止服务端并释放 socket。 */
void arktcp_syslog_srv_stop(void);

/** 是否在监听。 */
int arktcp_syslog_srv_running(void);

void arktcp_syslog_srv_stats(arktcp_syslog_srv_stats_t *out);

void arktcp_syslog_srv_reset_stats(void);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_SYSLOG_H */

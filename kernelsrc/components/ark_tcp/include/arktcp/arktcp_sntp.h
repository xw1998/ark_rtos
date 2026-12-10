/**
* @file arktcp_sntp.h
* @brief SNTP 客户端（RFC 4330，IPv4 单播，无认证）。
*
* 设计：
*   - 请求固定 48 字节，VN=3/Mode=3（client），响应须为 Mode=4；
*   - 用 originate 时间戳匹配应答，拒绝伪造/串包；
*   - 重传 ARKTCP_CFG_SNTP_MAX_RETRY 次，间隔 ARKTCP_CFG_SNTP_TIMEOUT_MS；
*   - 全部整数运算（秒 + 千分位毫秒），不依赖浮点，不使用 64 位算术；
*   - 同步结果以「本地单调毫秒 → NTP 时间」的基准保存，之后可用
*     arktcp_sntp_now() 外推出当前时间，无需每次联网。
*
* 使用：
*   arktcp_sntp_set_server(&ntp_ip);
*   arktcp_sntp_start(on_time, NULL);   // 异步；也可传 NULL 回调只更新内部时钟
*
* 限制：仅支持 NTP 纪元 0（1900-2036）；不做 KoD 速率限制协商、
*       不做 IPv6 传输、不做加密认证。
*/
#ifndef ARKTCP_SNTP_H
#define ARKTCP_SNTP_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_SNTP_PORT 123u
/** NTP 纪元（1900-01-01）与 Unix 纪元（1970-01-01）的秒差 */
#define ARKTCP_SNTP_UNIX_DELTA 2208988800u

/** 解析结果。 */
typedef struct {
    uint32_t ntp_sec;   /**< NTP 纪元秒 */
    uint32_t ntp_frac;  /**< 小数部分（2^-32 秒） */
    uint32_t unix_sec;  /**< Unix 纪元秒（= ntp_sec - 2208988800） */
    uint32_t delay_ms;  /**< 往返时延估计（毫秒） */
    uint8_t stratum;    /**< 服务器层级 1..15 */
} arktcp_sntp_result_t;

/** 同步完成回调：err 为 OK 时 res 有效。 */
typedef void (*arktcp_sntp_cb_t)(arktcp_err_t err,
                                 const arktcp_sntp_result_t *res, void *arg);

/** 初始化（幂等）。 */
arktcp_err_t arktcp_sntp_init(void);

/** 设置服务器地址（必须调用，默认无服务器）。 */
arktcp_err_t arktcp_sntp_set_server(const arktcp_ip4_addr_t *ip);
arktcp_err_t arktcp_sntp_get_server(arktcp_ip4_addr_t *ip);

/** 发起一次同步。返回 ERR_INPROGRESS 表示已发出；回调可为 NULL。 */
arktcp_err_t arktcp_sntp_start(arktcp_sntp_cb_t cb, void *arg);

/** 取消所有挂起请求（不回调）。 */
void arktcp_sntp_abort(void);

/** 是否已有有效同步结果。 */
int arktcp_sntp_valid(void);

/** 取当前时间（基于最近一次同步外推）。无有效结果返回 ARKTCP_ERR_VAL。 */
arktcp_err_t arktcp_sntp_now(uint32_t *unix_sec, uint32_t *ms);

/** 最近一次同步的基准（便于调用方自己换算）。 */
arktcp_err_t arktcp_sntp_base(uint32_t *ntp_sec, uint32_t *ntp_ms,
                              uint32_t *local_ms);

/** 定时器（内部已挂到 arktcp_tmr，每 250ms 节拍）。 */
void arktcp_sntp_tmr(uint32_t now_ms);

typedef struct {
    uint32_t requests;   /**< 发出的请求数（含重传） */
    uint32_t replies;    /**< 接受的应答数 */
    uint32_t timeouts;   /**< 重试耗尽次数 */
    uint32_t rejects;    /**< 被丢弃的异常应答数 */
    uint32_t kod;        /**< 收到的 KoD（Kiss-o'-Death）应答数 */
} arktcp_sntp_stats_t;
void arktcp_sntp_stats(arktcp_sntp_stats_t *out);

/** 取最近一次 KoD 的 4 字节参考标识（如 "RATE"/"DENY"）。
 *  尚无 KoD 时返回 ARKTCP_ERR_NOTFOUND。 */
arktcp_err_t arktcp_sntp_last_kod(char code[4]);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_SNTP_H */

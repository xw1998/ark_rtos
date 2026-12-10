/**
* @file arktcp_ntp.h
* @brief NTP/SNTP 服务端（RFC 5905 的服务器侧最小实现，IPv4 单播 UDP/123）。
*
* 设计：
*   - 收到 Mode 3（client）请求时回 Mode 4（server）应答；Mode 1（symmetric
*     active）回 Mode 2；其它模式丢弃。
*   - 应答回填 originate（请求的 transmit）、receive、transmit 三个时间戳，
*     客户端可用它们做往返时延与偏移计算。
*   - 时间源可插拔：默认用 `arktcp_ntp_server_set_base()` 设置的基准，
*     也可用 `arktcp_ntp_server_link_sntp()` 直接复用 SNTP 客户端的同步结果；
*     没有有效时间源时回 LI=3 / stratum=16（未同步），不伪造时间。
*   - 全部整数运算（秒 + 2^-32 秒小数），不依赖浮点。
*
* 使用：
*   arktcp_ntp_server_link_sntp();     // 或 set_base(...)
*   arktcp_ntp_server_set_stratum(2);
*   arktcp_ntp_server_start();         // 绑定 UDP/123
*
*   - KoD（Kiss-o'-Death）：可选的按源 IP 最小请求间隔，超限回复 RATE；
*     也可整体拒绝对外服务，回复 DENY。默认关闭（min_interval=0）。
*   - 广播/多播服务端：按固定间隔向指定目的地址/端口发送 Mode 5 报文
*     （BROADCAST），供客户端被动同步。默认关闭。
*
* 限制：不做 NTP 认证（MAC/autokey）、不实现 NTPv5。
*/
#ifndef ARKTCP_NTP_H
#define ARKTCP_NTP_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_NTP_PORT 123u
#define ARKTCP_NTP_PKT_LEN 48u
/** NTP 模式：3=client 4=server 5=broadcast */
#define ARKTCP_NTP_MODE_BROADCAST 5u
/** KoD（Kiss-o'-Death）参考标识 */
#define ARKTCP_NTP_KOD_RATE "RATE"
#define ARKTCP_NTP_KOD_DENY "DENY"

/** 自定义时间源：返回当前 NTP 时间（1900 纪元秒 + 2^-32 秒小数）。 */
typedef void (*arktcp_ntp_time_fn)(uint32_t *ntp_sec, uint32_t *ntp_frac,
                                   void *arg);

/** 启动服务端（绑定 UDP/123）。重复调用幂等。 */
arktcp_err_t arktcp_ntp_server_start(void);

/** 停止服务端并释放端口。 */
void arktcp_ntp_server_stop(void);

int arktcp_ntp_server_running(void);

/** 设置 stratum（1..15 表示已同步，>=16 表示未同步）。 */
void arktcp_ntp_server_set_stratum(uint8_t stratum);

/** 设置参考标识（4 字节 ASCII，默认 "LOCL"）。 */
void arktcp_ntp_server_set_refid(const char refid[4]);

/** 设置自定义时间源；fn 为 NULL 时恢复默认基准。 */
void arktcp_ntp_server_set_time_fn(arktcp_ntp_time_fn fn, void *arg);

/** 直接设置基准：local_ms 时刻对应 NTP 时间 ntp_sec.ntp_frac。 */
arktcp_err_t arktcp_ntp_server_set_base(uint32_t ntp_sec, uint32_t ntp_frac,
                                        uint32_t local_ms);

/** 复用 SNTP 客户端的同步结果作为时间源（每次应答时实时外推）。 */
void arktcp_ntp_server_link_sntp(void);

/** 按源地址限制最小请求间隔（毫秒）。0 = 关闭（默认）。
 *  超限时回 KoD RATE，不返回时间。 */
void arktcp_ntp_server_set_rate_limit(uint32_t min_interval_ms);

/** 1 = 拒绝对外服务：所有请求回 KoD DENY。默认 0。 */
void arktcp_ntp_server_set_deny(int deny);

/** 配置广播/多播服务端并启动定时发送。
 *  dst 为广播或组播地址，port 为客户端监听端口（通常 123），
 *  interval_ms 为发送间隔（最小 1000ms）。dst 为 NULL 时停止。 */
arktcp_err_t arktcp_ntp_server_set_broadcast(const arktcp_ip4_addr_t *dst,
                                             uint16_t port,
                                             uint32_t interval_ms);
void arktcp_ntp_server_broadcast_stop(void);

/** 立即发送一条 Mode 5 广播报文（未配置广播地址时返回 ERR_VAL）。 */
arktcp_err_t arktcp_ntp_server_send_broadcast(void);

/** 定时器：驱动广播发送；由 arktcp_tmr() 调用。 */
void arktcp_ntp_server_tmr(uint32_t now_ms);

typedef struct {
    uint32_t requests;   /**< 收到的合法请求数 */
    uint32_t replies;    /**< 已发送的应答数 */
    uint32_t rejects;    /**< 丢弃的非法/不支持报文数 */
    uint32_t kods;       /**< 发出的 KoD 应答数（RATE + DENY） */
    uint32_t rate_limited; /**< 因速率限制发出的 RATE 数 */
    uint32_t denied;     /**< 因全局拒绝发出的 DENY 数 */
    uint32_t broadcasts; /**< 已发送的广播报文数 */
} arktcp_ntp_stats_t;
void arktcp_ntp_server_stats(arktcp_ntp_stats_t *out);
void arktcp_ntp_server_reset_stats(void);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_NTP_H */

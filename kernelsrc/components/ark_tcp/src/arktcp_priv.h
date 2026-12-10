/**
* @file arktcp_priv.h
* @brief 协议栈内部共享定义（不对外发布）。
*/
#ifndef ARKTCP_PRIV_H
#define ARKTCP_PRIV_H

#include "arktcp_types.h"
#include "arktcp_cfg.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"
#include "arktcp_port.h"
#include "arktcp_util.h"
#include "arktcp_log.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- */
/* 日志与断言                                                        */
/* ---------------------------------------------------------------- */
#if ARKTCP_CFG_LOG_LEVEL > 0
void arktcp_logf(int level, const char *fmt, ...);
#define ARKTCP_LOG(lvl, ...) do { if ((lvl) <= ARKTCP_CFG_LOG_LEVEL) arktcp_logf((lvl), __VA_ARGS__); } while (0)
#else
#define ARKTCP_LOG(lvl, ...) do { } while (0)
#endif

#if ARKTCP_CFG_ASSERT
#define ARKTCP_ASSERT(expr) do { \
    if (!(expr)) { \
        arktcp_port_assert_failed(#expr, __FILE__, __LINE__); \
    } \
} while (0)
#else
#define ARKTCP_ASSERT(expr) do { } while (0)
#endif

/* ---------------------------------------------------------------- */
/* 统计                                                              */
/* ---------------------------------------------------------------- */
#if ARKTCP_CFG_STATS
extern uint32_t arktcp_stat_rx_drop;
extern uint32_t arktcp_stat_tx_drop;
#define ARKTCP_STAT_INC(x) ((x)++)
#else
#define ARKTCP_STAT_INC(x) do { } while (0)
#endif

/* ---------------------------------------------------------------- */
/* 无符号 32 位序列号比较（RFC 1982）                                */
/* ---------------------------------------------------------------- */
static inline int arktcp_seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static inline int arktcp_seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }
static inline int arktcp_seq_gt(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }
static inline int arktcp_seq_ge(uint32_t a, uint32_t b) { return (int32_t)(a - b) >= 0; }

/* ---------------------------------------------------------------- */
/* 各协议的初始化/定时入口                                            */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_eth_init(void);
arktcp_err_t arktcp_ip4_init(void);
void arktcp_ip4_tmr(uint32_t now_ms);
void arktcp_udp_tmr(uint32_t now_ms);

/** 内部：把已解析的 ICMP 差错交给传输层 */
void arktcp_icmp_dispatch_error(arktcp_netif_t *netif,
                                const arktcp_ip4_addr_t *src,
                                uint8_t proto,
                                uint32_t info32);

/* ---------------------------------------------------------------- */
/* netif 内部：发送链路帧                                             */
/* ---------------------------------------------------------------- */
arktcp_err_t arktcp_netif_link_output(arktcp_netif_t *netif, arktcp_pbuf_t *p);

/** 内部：触发网卡事件回调（无回调时为空操作）。 */
void arktcp_netif_emit(arktcp_netif_t *netif, uint32_t ev);

#if ARKTCP_CFG_PACKET_SOCKET
/** 内部：AF_PACKET 原始帧 tap（在协议分发前调用，借用 pbuf）。 */
void arktcp_packet_input(arktcp_netif_t *netif, arktcp_pbuf_t *p);
#endif

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_PRIV_H */

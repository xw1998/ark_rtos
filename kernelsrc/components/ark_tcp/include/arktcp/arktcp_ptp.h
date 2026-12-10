/**
* @file arktcp_ptp.h
* @brief IEEE 1588-2008 PTP（精确时间协议）端节点，支持主/从角色。
*
* 覆盖的报文：Announce、Sync、Follow_Up（两步法）、Delay_Req、Delay_Resp。
* 传输：
*   - L2（以太网类型 0x88F7，目的 MAC 01:1B:19:00:00:00）；
*   - UDP/IPv4（事件口 319、通用口 320，组播 224.0.1.129）。
* 角色：
*   - MASTER：周期性发送 Announce 与 Sync+Follow_Up，收到 Delay_Req 回
*     Delay_Resp（携带接收时间戳并回显请求端口标识）；
*   - SLAVE：接收 Announce 学习祖父时钟，处理 Sync/Follow_Up 计算主从
*     偏移，周期性发 Delay_Req 并按 Delay_Resp 计算路径延迟。
*
* 时间基准默认取 `arktcp_port_now_ms()`（毫秒精度）：协议内部以 ns 表示，
* 因此秒级偏移可测、亚毫秒精度取决于移植层时钟。应用可通过回调读取
* 最近一次偏移自行校正本地时钟。
*
* 限制：单域（domain 0..255 仅匹配）、不支持 BMCA 选主（角色由应用指定）、
* 不支持透明时钟/边界时钟、不支持单步 Sync、不做频率驯服。
*/
#ifndef ARKTCP_PTP_H
#define ARKTCP_PTP_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_PTP_ETHERTYPE    0x88F7
#define ARKTCP_PTP_EVENT_PORT   319u
#define ARKTCP_PTP_GENERAL_PORT 320u

/** 传输方式位掩码。 */
#define ARKTCP_PTP_TRANSPORT_L2  0x01u
#define ARKTCP_PTP_TRANSPORT_UDP 0x02u

typedef enum {
    ARKTCP_PTP_ROLE_SLAVE = 0,
    ARKTCP_PTP_ROLE_MASTER = 1
} arktcp_ptp_role_t;

/** 启动参数（成员为 0 时取默认值）。 */
typedef struct arktcp_ptp_cfg {
    arktcp_ptp_role_t role;         /**< 默认 SLAVE */
    uint8_t domain;                 /**< 域号，默认 0 */
    uint8_t transport;              /**< 传输位掩码，默认 L2|UDP */
    uint8_t clock_id[8];            /**< 本地时钟标识；全 0 时用网卡 MAC 派生 */
    uint8_t clock_class;            /**< 默认 248（从时钟） */
    uint8_t priority1;              /**< 默认 128 */
    uint8_t priority2;              /**< 默认 128 */
    uint16_t utc_offset;            /**< 默认 37（2017 起 TAI-UTC） */
    uint32_t sync_interval_ms;      /**< 主：Sync 周期，默认 1000 */
    uint32_t announce_interval_ms;  /**< 主：Announce 周期，默认 2000 */
    uint32_t delay_req_interval_ms; /**< 从：Delay_Req 周期，默认 1000 */
} arktcp_ptp_cfg_t;

/** 运行状态快照。 */
typedef struct arktcp_ptp_status {
    uint8_t master_valid;           /**< 已收到 Announce（从）或本机为主 */
    uint8_t gm_id[8];               /**< 祖父时钟标识 */
    int64_t offset_ns;              /**< 最近主从偏移（主 - 本机），从角色有效 */
    int64_t path_delay_ns;          /**< 最近路径延迟 */
    uint32_t syncs;                 /**< 收到/发出的 Sync 数 */
    uint32_t announces;
    uint32_t delay_reqs;
    uint32_t delay_resps;
    uint32_t errors;                /**< 格式/校验错误 */
} arktcp_ptp_status_t;

/** 偏移更新回调（每次算出新偏移时调用）。 */
typedef void (*arktcp_ptp_offset_cb_t)(int64_t offset_ns, void *arg);

#if ARKTCP_CFG_PTP

arktcp_err_t arktcp_ptp_init(void);

/** 启动 PTP 端节点。重复调用先停止旧实例。 */
arktcp_err_t arktcp_ptp_start(arktcp_netif_t *netif,
                              const arktcp_ptp_cfg_t *cfg);
void arktcp_ptp_stop(void);
int arktcp_ptp_running(void);

/** 运行中切换角色（主/从），保留配置与时钟标识。 */
arktcp_err_t arktcp_ptp_set_role(arktcp_ptp_role_t role);
arktcp_ptp_role_t arktcp_ptp_role(void);

void arktcp_ptp_set_offset_cb(arktcp_ptp_offset_cb_t cb, void *arg);

void arktcp_ptp_status(arktcp_ptp_status_t *out);

/** 本地时间（ns，基于移植层毫秒时钟）。 */
int64_t arktcp_ptp_now_ns(void);

/** 定时器：主发 Announce/Sync，从发 Delay_Req。由 arktcp_tmr() 调用。 */
void arktcp_ptp_tmr(uint32_t now_ms);

#else /* !ARKTCP_CFG_PTP */

static inline arktcp_err_t arktcp_ptp_init(void) { return ARKTCP_ERR_OK; }
static inline arktcp_err_t arktcp_ptp_start(arktcp_netif_t *netif,
                                            const arktcp_ptp_cfg_t *cfg)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(cfg);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline void arktcp_ptp_stop(void) { }
static inline int arktcp_ptp_running(void) { return 0; }
static inline arktcp_err_t arktcp_ptp_set_role(arktcp_ptp_role_t role)
{
    ARKTCP_UNUSED(role);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_ptp_role_t arktcp_ptp_role(void)
{
    return ARKTCP_PTP_ROLE_SLAVE;
}
static inline void arktcp_ptp_set_offset_cb(arktcp_ptp_offset_cb_t cb,
                                            void *arg)
{
    ARKTCP_UNUSED(cb);
    ARKTCP_UNUSED(arg);
}
static inline void arktcp_ptp_status(arktcp_ptp_status_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
}
static inline int64_t arktcp_ptp_now_ns(void) { return 0; }
static inline void arktcp_ptp_tmr(uint32_t now_ms)
{
    ARKTCP_UNUSED(now_ms);
}

#endif /* ARKTCP_CFG_PTP */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_PTP_H */

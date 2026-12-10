/**
* @file arktcp_lorawan.h
* @brief LoRaWAN 1.0.x / 1.1 Class A（OTAA/ABP、确认/非确认上下行、Rejoin）。
*
* 1.1 增量（通过 `arktcp_lorawan_set_version()` 切换，默认 1.0.x 行为不变）：
*   - NwkKey/AppKey 双根密钥，Join-Accept 用 NwkKey 解密与校验 MIC；
*   - 由 JoinNonce/NetID/DevNonce 派生 FNwkSIntKey/SNwkSIntKey/
*     NwkSEncKey/AppSKey 四个会话密钥；
*   - 数据帧双密钥 MIC（FNwkSIntKey 前 2 字节 + SNwkSIntKey 后 2 字节）；
*   - FPort=0 的 MAC 载荷用 NwkSEncKey 加解密；
*   - Rejoin-request type 0/1（RJcount0/RJcount1）。
*
* 设计要点：
*   - 只做 MAC 层语义：帧编解码、密钥派生、MIC、载荷加解密、Class A 的
*     RX1/RX2 收窗与重传；射频、区域参数（频点/占空比/数据速率）由驱动与
*     应用决定；
*   - AES-128 与 AES-CMAC 通过回调注入，协议栈不含密码学实现；
*   - 静态内存、无任务、无 malloc：状态由 `arktcp_lorawan_input()` 与
*     `arktcp_lorawan_tmr()` 推进。
*/
#ifndef ARKTCP_LORAWAN_H
#define ARKTCP_LORAWAN_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- */
/* 常量                                                              */
/* ---------------------------------------------------------------- */

/** MType（MHDR 高 3 位）。 */
#define ARKTCP_LORAWAN_JOIN_REQUEST   0u
#define ARKTCP_LORAWAN_JOIN_ACCEPT    1u
#define ARKTCP_LORAWAN_UNCONF_UP      2u
#define ARKTCP_LORAWAN_UNCONF_DOWN    3u
#define ARKTCP_LORAWAN_CONF_UP        4u
#define ARKTCP_LORAWAN_CONF_DOWN      5u
#define ARKTCP_LORAWAN_REJOIN_REQUEST 6u
#define ARKTCP_LORAWAN_PROPRIETARY    7u

/** 协议版本。 */
#define ARKTCP_LORAWAN_VERSION_1_0 0u
#define ARKTCP_LORAWAN_VERSION_1_1 1u

/** FCtrl 位。 */
#define ARKTCP_LORAWAN_FCTRL_ADR        0x80u
#define ARKTCP_LORAWAN_FCTRL_ADRACKREQ  0x40u
#define ARKTCP_LORAWAN_FCTRL_ACK        0x20u
#define ARKTCP_LORAWAN_FCTRL_CLASSB     0x10u
#define ARKTCP_LORAWAN_FCTRL_FOPTSLEN   0x0Fu

/** 方向位（MIC/加解密的 Dir 字段）。 */
#define ARKTCP_LORAWAN_DIR_UP   0u
#define ARKTCP_LORAWAN_DIR_DOWN 1u

/** 最大 FOpts 与 FRMPayload 长度（LoRaWAN 1.0：FRMPayload <= 242）。 */
#define ARKTCP_LORAWAN_FOPTS_MAX   15u
#define ARKTCP_LORAWAN_PAYLOAD_MAX 242u

/** 状态。 */
#define ARKTCP_LORAWAN_IDLE     0u
#define ARKTCP_LORAWAN_JOINING  1u
#define ARKTCP_LORAWAN_WAIT_RX  2u
#define ARKTCP_LORAWAN_FAILED   3u

/** 默认 RX1/RX2 延时（毫秒），即 RX1Delay=1 s。 */
#define ARKTCP_LORAWAN_RX1_MS 1000u
#define ARKTCP_LORAWAN_RX2_MS 2000u

/* ---------------------------------------------------------------- */
/* 数据结构                                                          */
/* ---------------------------------------------------------------- */

/** 密码学注入（AES-128 ECB 与 AES-CMAC）。 */
typedef struct {
    arktcp_err_t (*encrypt)(void *arg, const uint8_t key[16],
                            const uint8_t in[16], uint8_t out[16]);
    /** 可选：AES-128 ECB 解密（仅 Join Accept 需要）。 */
    arktcp_err_t (*decrypt)(void *arg, const uint8_t key[16],
                            const uint8_t in[16], uint8_t out[16]);
    arktcp_err_t (*cmac)(void *arg, const uint8_t key[16],
                         const uint8_t *data, uint16_t len, uint8_t out[16]);
    /** 可选：DevNonce 随机源（为 NULL 时用内部递增计数）。 */
    void (*random)(void *arg, uint8_t *buf, uint16_t len);
} arktcp_lorawan_crypto_t;

/** 驱动注入。 */
typedef struct {
    /** 发送一帧（不含前导码/CRC，PHY 负载）。 */
    arktcp_err_t (*tx)(void *arg, const uint8_t *frame, uint8_t len);
    /** 可选：通知驱动打开收窗（window 1=RX1，2=RX2）。 */
    void (*rx_window)(void *arg, uint8_t window, uint32_t delay_ms);
} arktcp_lorawan_driver_t;

/** 解析后的数据帧。 */
typedef struct {
    uint8_t mtype;
    uint8_t major;
    uint8_t dev_addr[4];
    uint32_t fcnt;
    uint8_t fctrl;
    uint8_t fopts_len;
    const uint8_t *fopts;
    uint8_t fport;
    const uint8_t *payload;
    uint8_t payload_len;
} arktcp_lorawan_frame_t;

/** 解析后的 Join Accept（1.1 中 app_nonce 即 JoinNonce 字段）。 */
typedef struct {
    uint8_t app_nonce[3];
    uint8_t net_id[3];
    uint8_t dev_addr[4];
    uint8_t dl_settings;
    uint8_t rx_delay;
    uint8_t cf_list[16];
    uint8_t has_cf_list;
} arktcp_lorawan_join_accept_t;

/** 1.1 会话密钥集合。 */
typedef struct {
    uint8_t fnwk_sint_key[16];
    uint8_t snwk_sint_key[16];
    uint8_t nwk_enc_key[16];
    uint8_t app_skey[16];
} arktcp_lorawan_keys_t;

/** 统计。 */
typedef struct {
    uint32_t join_req;
    uint32_t join_accept;
    uint32_t uplinks;
    uint32_t confirmed;
    uint32_t downlinks;
    uint32_t acks;
    uint32_t mic_errors;
    uint32_t retries;
    uint32_t timeouts;
    uint32_t dropped;
    uint32_t rejoin_req;
    uint32_t rejoin_accept;
} arktcp_lorawan_stats_t;

/** 实例。 */
typedef struct {
    const arktcp_lorawan_driver_t *drv;
    void *drv_arg;
    const arktcp_lorawan_crypto_t *crypto;
    void *crypto_arg;
    /** 下行交付回调：port、数据、确认位。 */
    void (*rx)(void *arg, uint8_t port, const uint8_t *data, uint8_t len,
               int confirmed);
    void *rx_arg;

    uint8_t app_eui[8];
    uint8_t dev_eui[8];
    uint8_t app_key[16];
    uint8_t nwk_key[16];        /* 1.1 根密钥；1.0 时与 app_key 相同 */
    uint8_t dev_addr[4];
    uint8_t net_id[3];          /* Join Accept 中的 NetID（Rejoin type 0 用） */
    uint8_t nwk_skey[16];       /* 1.0：NwkSKey；1.1：FNwkSIntKey 的别名 */
    uint8_t app_skey[16];
    uint8_t snwk_sint_key[16];  /* 1.1 */
    uint8_t nwk_enc_key[16];    /* 1.1 */
    uint8_t version;            /* ARKTCP_LORAWAN_VERSION_* */
    uint8_t tx_dr;              /* 1.1 MIC B1 的 TxDataRate，由驱动设置 */
    uint8_t rx_dr;              /* 1.1 下行 MIC 校验用 DR */
    uint16_t conf_up_fcnt;      /* 1.1：待确认的确认上行 FCnt 高 16 位 */
    uint16_t conf_down_fcnt;    /* 1.1：待确认的确认下行 FCnt 高 16 位 */
    uint8_t rj_count0[2];
    uint8_t rj_count1[2];

    uint32_t fcnt_up;
    uint32_t fcnt_down;
    uint16_t dev_nonce;
    uint8_t joined;
    uint8_t state;
    uint8_t retries;
    uint8_t ack_pending;
    uint8_t rx1_delay_ms;

    uint32_t deadline_ms;
    uint32_t tx_ms;

    uint8_t txbuf[ARKTCP_CFG_LORAWAN_FRAME_MAX];
    uint8_t txlen;
    uint8_t tx_pending;
    uint8_t pending_port;
    uint8_t pending_len;
    uint8_t pending_confirmed;
    uint8_t pending[ARKTCP_LORAWAN_PAYLOAD_MAX];

    arktcp_lorawan_stats_t stats;
} arktcp_lorawan_t;

/* ---------------------------------------------------------------- */
/* 生命周期                                                          */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_lorawan_init(arktcp_lorawan_t *lw,
                                 const arktcp_lorawan_driver_t *drv,
                                 void *drv_arg,
                                 const arktcp_lorawan_crypto_t *crypto,
                                 void *crypto_arg);

/** 设置 OTAA 凭据（AppEUI/DevEUI 为线上小端序，AppKey 16 字节）。 */
arktcp_err_t arktcp_lorawan_set_otaa(arktcp_lorawan_t *lw,
                                     const uint8_t app_eui[8],
                                     const uint8_t dev_eui[8],
                                     const uint8_t app_key[16]);

/** 设置 1.1 OTAA 双根密钥（JoinEUI/DevEUI 线上小端序，NwkKey/AppKey 各 16 字节）。 */
arktcp_err_t arktcp_lorawan_set_otaa_keys(arktcp_lorawan_t *lw,
                                          const uint8_t join_eui[8],
                                          const uint8_t dev_eui[8],
                                          const uint8_t nwk_key[16],
                                          const uint8_t app_key[16]);

/** 选择协议版本（默认 1.0.x）。1.1 需同时用 set_otaa_keys 配置双根密钥。 */
arktcp_err_t arktcp_lorawan_set_version(arktcp_lorawan_t *lw, uint8_t version);

/** 通知当前收发数据速率（1.1 MIC 的 B1.TxDataRate；默认 0）。 */
void arktcp_lorawan_set_dr(arktcp_lorawan_t *lw, uint8_t tx_dr, uint8_t rx_dr);

/** 直接注入 1.1 ABP 会话（四个会话密钥，跳过 OTAA）。 */
arktcp_err_t arktcp_lorawan_set_session_11(arktcp_lorawan_t *lw,
                                           const uint8_t dev_addr[4],
                                           const arktcp_lorawan_keys_t *keys,
                                           uint32_t fcnt_up,
                                           uint32_t fcnt_down);

/** 发送 Rejoin-request。type 0 用 NetID，type 1 用 JoinEUI；MIC 用 NwkKey。 */
arktcp_err_t arktcp_lorawan_rejoin(arktcp_lorawan_t *lw, uint8_t type,
                                   uint32_t now_ms);

/** 直接注入 ABP 会话（跳过 OTAA）。 */
arktcp_err_t arktcp_lorawan_set_session(arktcp_lorawan_t *lw,
                                        const uint8_t dev_addr[4],
                                        const uint8_t nwk_skey[16],
                                        const uint8_t app_skey[16],
                                        uint32_t fcnt_up,
                                        uint32_t fcnt_down);

/** 注册下行回调。 */
void arktcp_lorawan_set_rx_cb(arktcp_lorawan_t *lw,
                              void (*rx)(void *, uint8_t, const uint8_t *,
                                         uint8_t, int),
                              void *arg);

/** 发起 OTAA 入网（发送 Join Request）。 */
arktcp_err_t arktcp_lorawan_join(arktcp_lorawan_t *lw, uint32_t now_ms);

/**
* 发送上行。
* @param port 应用端口（1..223）
* @param data 载荷（不超过 ARKTCP_LORAWAN_PAYLOAD_MAX）
* @param len  载荷长度（0 表示纯 MAC 上行）
* @param confirmed 非 0 表示 Confirmed Up，需要 ACK
*/
arktcp_err_t arktcp_lorawan_send(arktcp_lorawan_t *lw, uint8_t port,
                                 const uint8_t *data, uint8_t len,
                                 int confirmed, uint32_t now_ms);

/** 驱动送入一帧（不含 PHY 前导码）。 */
arktcp_err_t arktcp_lorawan_input(arktcp_lorawan_t *lw, const uint8_t *frame,
                                  uint8_t len);

/** 周期推进：收窗结束、确认超时重传。 */
void arktcp_lorawan_tmr(arktcp_lorawan_t *lw, uint32_t now_ms);

uint8_t arktcp_lorawan_state(const arktcp_lorawan_t *lw);
const char *arktcp_lorawan_state_str(uint8_t state);
const arktcp_lorawan_stats_t *arktcp_lorawan_get_stats(
    const arktcp_lorawan_t *lw);

/* ---------------------------------------------------------------- */
/* 帧与密码学工具（可单独使用/测试）                                  */
/* ---------------------------------------------------------------- */

/** 构造 Join Request（23 字节）；不含 MIC 计算。返回帧长。 */
int arktcp_lorawan_build_join_request(uint8_t *out, uint16_t cap,
                                      const uint8_t app_eui[8],
                                      const uint8_t dev_eui[8],
                                      uint16_t dev_nonce);

/** 解析并解密 Join Accept；MIC 由 `arktcp_lorawan_join_accept_mic` 单独校验。 */
arktcp_err_t arktcp_lorawan_parse_join_accept(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t app_key[16],
    const uint8_t *frame, uint8_t len, arktcp_lorawan_join_accept_t *out);

/** 1.1：由 NwkKey/AppKey/JoinNonce/NetID/DevNonce 派生四个会话密钥。 */
arktcp_err_t arktcp_lorawan_derive_keys_11(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t nwk_key[16],
    const uint8_t app_key[16], const uint8_t join_nonce[3],
    const uint8_t net_id[3], uint16_t dev_nonce, arktcp_lorawan_keys_t *out);

/** 1.1：数据帧双密钥 MIC（conf_fcnt 取被确认帧计数的低 16 位，tx_dr 为数据速率）。 */
arktcp_err_t arktcp_lorawan_data_mic_11(
    const arktcp_lorawan_crypto_t *cr, void *arg,
    const uint8_t fnwk_sint_key[16], const uint8_t snwk_sint_key[16],
    uint8_t dir, const uint8_t dev_addr[4], uint32_t fcnt,
    uint16_t conf_fcnt, uint8_t tx_dr, const uint8_t *frame, uint16_t len,
    uint8_t out[4]);

/** 构造 Rejoin-request（type 0 为 18 字节，type 1 为 23 字节），不含 MIC。 */
int arktcp_lorawan_build_rejoin(uint8_t *out, uint16_t cap, uint8_t type,
                                const uint8_t net_id[3],
                                const uint8_t join_eui[8],
                                const uint8_t dev_eui[8],
                                const uint8_t rj_count[2]);

/** Rejoin-request 的 MIC（cmac(NwkKey, MHDR|...|RJcount) 前 4 字节）。 */
arktcp_err_t arktcp_lorawan_rejoin_mic(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t nwk_key[16],
    const uint8_t *frame, uint16_t len, uint8_t out[4]);

/** 由 AppKey/AppNonce/NetID/DevNonce 派生 NwkSKey 与 AppSKey。 */
arktcp_err_t arktcp_lorawan_derive_keys(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t app_key[16],
    const uint8_t app_nonce[3], const uint8_t net_id[3], uint16_t dev_nonce,
    uint8_t nwk_skey[16], uint8_t app_skey[16]);

/** 计算数据帧 MIC 的前 4 字节（frame 从 MHDR 起到 FRMPayload 末尾）。 */
arktcp_err_t arktcp_lorawan_data_mic(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t nwk_skey[16],
    uint8_t dir, const uint8_t dev_addr[4], uint32_t fcnt,
    const uint8_t *frame, uint16_t len, uint8_t out[4]);

/** Join Request 的 MIC（cmac(AppKey, MHDR|AppEUI|DevEUI|DevNonce) 前 4 字节）。 */
arktcp_err_t arktcp_lorawan_join_mic(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t app_key[16],
    const uint8_t *frame, uint16_t len, uint8_t out[4]);

/** 载荷加/解密（原地）。key 为 AppSKey/NwkSKey，len 为 FRMPayload 长度。 */
arktcp_err_t arktcp_lorawan_crypt_payload(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t key[16],
    uint8_t dir, const uint8_t dev_addr[4], uint32_t fcnt, uint8_t *buf,
    uint8_t len);

/** 构造数据帧（不含 MIC），返回帧长；out 至少 1+7+15+1+len。 */
int arktcp_lorawan_build_data(uint8_t *out, uint16_t cap, uint8_t mtype,
                              const uint8_t dev_addr[4], uint32_t fcnt,
                              uint8_t fctrl, const uint8_t *fopts,
                              uint8_t fopts_len, uint8_t port,
                              const uint8_t *payload, uint8_t len);

/** 解析数据帧（不做 MIC 校验与解密）。 */
arktcp_err_t arktcp_lorawan_parse_data(const uint8_t *frame, uint8_t len,
                                       arktcp_lorawan_frame_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_LORAWAN_H */

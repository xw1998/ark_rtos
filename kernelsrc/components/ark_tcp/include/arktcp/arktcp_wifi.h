/**
* @file arktcp_wifi.h
* @brief IEEE 802.11 STA 管理平面（扫描 / Open 认证 / 关联 / WPA2-PSK 四次握手）
*        与数据帧封装。
*
* 设计要点：
*   - 只做管理平面的「帧语义 + 状态机」，射频、速率选择、CSMA/CA、加密引擎
*     全部由驱动与密码学回调注入，符合裸机/其他 RTOS 的移植要求；
*   - 静态内存、无任务、无 malloc：状态推进只由 `arktcp_wifi_input()` 与
*     `arktcp_wifi_tmr()` 驱动；
*   - PMK/PTK 派生与 MIC 计算通过 `arktcp_wifi_crypto_t` 注入，协议栈本身
*     不含 SHA-1/PRF 实现，也不保存明文口令以外的密钥材料（口令可为 NULL，
*     此时要求外部先注入 PMK）；
*   - 数据面：`arktcp_wifi_linkoutput()` 把以太网帧封装成 802.11 数据帧，
*     `arktcp_wifi_input()` 把收到的数据帧还原成以太网帧交给 netif。
*/
#ifndef ARKTCP_WIFI_H
#define ARKTCP_WIFI_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"
#include "arktcp_wifi11.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- */
/* 常量                                                              */
/* ---------------------------------------------------------------- */

/** SSID 最大长度（802.11 规定 32 字节，不含结尾 NUL）。 */
#define ARKTCP_WIFI_SSID_MAX      32u
/** 口令最大长度（WPA2-PSK 为 8..63 个 ASCII 字符）。 */
#define ARKTCP_WIFI_PASS_MAX      63u
/** 管理帧固定头长度（3 地址，无 QoS/HT Control）。 */
#define ARKTCP_WIFI_MGMT_HDR_LEN  24u
/** 数据帧固定头长度（3 地址）。 */
#define ARKTCP_WIFI_DATA_HDR_LEN  24u
/** LLC/SNAP 头长度。 */
#define ARKTCP_WIFI_SNAP_LEN      8u
/** 以太网类型偏移（SNAP 之后）。 */
#define ARKTCP_WIFI_SNAP_ETH_TYPE 6u

/** 状态机。 */
#define ARKTCP_WIFI_IDLE       0u  /**< 未连接 */
#define ARKTCP_WIFI_SCANNING   1u  /**< 扫描中 */
#define ARKTCP_WIFI_AUTHING    2u  /**< 已发认证请求，等待认证响应 */
#define ARKTCP_WIFI_ASSOCING   3u  /**< 已发关联请求，等待关联响应 */
#define ARKTCP_WIFI_HANDSHAKE  4u  /**< 关联完成，等待 EAPOL 四次握手 */
#define ARKTCP_WIFI_CONNECTED  5u  /**< 已连接（PTK 已安装） */
#define ARKTCP_WIFI_FAILED     6u  /**< 连接失败，等待 disconnect 复位 */

/** 管理帧 subtype（Frame Control 高 4 位）。 */
#define ARKTCP_WIFI_ST_ASSOC_REQ    0x00u
#define ARKTCP_WIFI_ST_ASSOC_RESP   0x10u
#define ARKTCP_WIFI_ST_REASSOC_REQ  0x20u
#define ARKTCP_WIFI_ST_REASSOC_RESP 0x30u
#define ARKTCP_WIFI_ST_PROBE_REQ    0x40u
#define ARKTCP_WIFI_ST_PROBE_RESP   0x50u
#define ARKTCP_WIFI_ST_BEACON       0x80u
#define ARKTCP_WIFI_ST_AUTH         0xB0u
#define ARKTCP_WIFI_ST_DEAUTH       0xC0u
#define ARKTCP_WIFI_ST_ACTION       0xD0u

/** 帧类型。 */
#define ARKTCP_WIFI_TYPE_MGMT  0u
#define ARKTCP_WIFI_TYPE_CTRL  1u
#define ARKTCP_WIFI_TYPE_DATA  2u

/** 认证算法（Open System）。 */
#define ARKTCP_WIFI_AUTH_OPEN  0u

/** 信息元素 ID。 */
#define ARKTCP_WIFI_IE_SSID    0u
#define ARKTCP_WIFI_IE_DS      3u
#define ARKTCP_WIFI_IE_RSN     48u

/** EAPOL-Key key_info 位。 */
#define ARKTCP_WIFI_KEY_VERSION_MASK 0x0007u
#define ARKTCP_WIFI_KEY_PAIRWISE     0x0008u
#define ARKTCP_WIFI_KEY_INSTALL      0x0040u
#define ARKTCP_WIFI_KEY_ACK          0x0080u
#define ARKTCP_WIFI_KEY_MIC          0x0100u
#define ARKTCP_WIFI_KEY_SECURE       0x0200u
#define ARKTCP_WIFI_KEY_ERROR        0x0400u
#define ARKTCP_WIFI_KEY_REQUEST      0x0800u
#define ARKTCP_WIFI_KEY_ENCRYPTED    0x1000u

/** EAPOL 类型：EAP-Packet=0，EAPOL-Key=3。 */
#define ARKTCP_WIFI_EAPOL_KEY 3u

/** 密码套件（RSN IE 中的 selector 末字节）。 */
#define ARKTCP_WIFI_CIPHER_NONE  0u
#define ARKTCP_WIFI_CIPHER_WEP40 1u
#define ARKTCP_WIFI_CIPHER_TKIP  2u
#define ARKTCP_WIFI_CIPHER_CCMP  4u
#define ARKTCP_WIFI_AKM_PSK      2u   /**< 00-0F-AC:2 */
#define ARKTCP_WIFI_AKM_PSK_SHA256 6u /**< 00-0F-AC:6 */

/* ---------------------------------------------------------------- */
/* 数据结构                                                          */
/* ---------------------------------------------------------------- */

/** 扫描到的 BSS。 */
typedef struct {
    uint8_t bssid[6];
    uint8_t ssid[ARKTCP_WIFI_SSID_MAX + 1u];
    uint8_t ssid_len;
    uint8_t channel;
    int8_t rssi;
    uint8_t privacy;          /**< Beacon/ProbeResp 的 Privacy 位 */
    uint8_t group_cipher;     /**< ARKTCP_WIFI_CIPHER_* */
    uint8_t pairwise_cipher;  /**< 取 RSN IE 第一项 */
    uint8_t akm;              /**< ARKTCP_WIFI_AKM_* */
} arktcp_wifi_bss_t;

/** 统计。 */
typedef struct {
    uint32_t scans;
    uint32_t beacons;
    uint32_t auth_req;
    uint32_t auth_resp;
    uint32_t assoc_req;
    uint32_t assoc_resp;
    uint32_t eapol_tx;
    uint32_t eapol_rx;
    uint32_t handshake_ok;
    uint32_t handshake_fail;
    uint32_t mic_errors;
    uint32_t data_rx;
    uint32_t data_tx;
    uint32_t qos_rx;      /**< 收到的 QoS 数据帧 */
    uint32_t amsdu_rx;    /**< 展开的 A-MSDU 子帧 */
    uint32_t dropped;
    uint32_t timeouts;
} arktcp_wifi_stats_t;

/** 解析后的 EAPOL-Key 描述（data 指向原始帧内部）。 */
typedef struct {
    uint8_t  desc_type;     /**< 2 = RSN */
    uint16_t key_info;
    uint16_t key_len;
    uint8_t  replay[8];
    uint8_t  nonce[32];
    uint8_t  mic[16];
    const uint8_t *data;    /**< key data（可能为 NULL） */
    uint16_t data_len;
    uint16_t mic_off;       /**< MIC 字段在原始帧中的偏移 */
} arktcp_wifi_eapol_t;

/** 驱动注入接口。所有回调可为 NULL（表示不支持）。 */
typedef struct {
    /** 启动扫描；驱动随后通过 `arktcp_wifi_scan_add()` 逐个上报结果。 */
    arktcp_err_t (*scan_start)(void *arg);
    /** 发送一整帧 802.11（不含 FCS）。 */
    arktcp_err_t (*tx)(void *arg, const uint8_t *frame, uint16_t len);
    /** 切信道（可空）。 */
    arktcp_err_t (*set_channel)(void *arg, uint8_t channel);
} arktcp_wifi_driver_t;

/** 密码学注入接口（WPA2-PSK：PBKDF2 + PRF-512 + HMAC-SHA1 MIC）。 */
typedef struct {
    /** 口令 + SSID -> PMK（32 字节）。 */
    arktcp_err_t (*derive_pmk)(void *arg, const char *pass, uint8_t pass_len,
                               const uint8_t *ssid, uint8_t ssid_len,
                               uint8_t pmk[32]);
    /** PMK + AA/SPA + ANonce/SNonce -> PTK（48 字节：KCK|KEK|TK）。 */
    arktcp_err_t (*derive_ptk)(void *arg, const uint8_t pmk[32],
                               const uint8_t aa[6], const uint8_t spa[6],
                               const uint8_t anonce[32],
                               const uint8_t snonce[32], uint8_t ptk[48]);
    /** 以 KCK 计算 16 字节 MIC（对整帧、MIC 字段置 0）。 */
    arktcp_err_t (*mic)(void *arg, const uint8_t kck[16],
                        const uint8_t *data, uint16_t len, uint8_t out[16]);
    /** 可选：填充随机数（SNonce）。为 NULL 时使用内部混合兜底。 */
    void (*random)(void *arg, uint8_t *buf, uint16_t len);
} arktcp_wifi_crypto_t;

/** STA 实例。 */
typedef struct {
    const arktcp_wifi_driver_t *drv;
    void *drv_arg;
    const arktcp_wifi_crypto_t *crypto;
    void *crypto_arg;
    arktcp_netif_t *netif;
    uint8_t own_mac[6];

    uint8_t state;
    uint8_t retries;
    uint8_t scan_active;
    uint32_t timer_ms;
    uint32_t deadline_ms;

    uint8_t bssid[6];
    uint8_t channel;
    uint8_t ssid[ARKTCP_WIFI_SSID_MAX + 1u];
    uint8_t ssid_len;
    char pass[ARKTCP_WIFI_PASS_MAX + 1u];
    uint8_t pass_len;
    uint8_t use_pmk;          /**< 1 = 使用外部注入的 pmk，忽略 pass */
    uint8_t secured;          /**< 1 = 目标 BSS 需要 WPA2 四次握手 */
    uint8_t pmk[32];
    uint8_t ptk[48];
    uint8_t anonce[32];
    uint8_t snonce[32];
    uint8_t replay[8];
    uint8_t key_installed;

    uint8_t txbuf[ARKTCP_CFG_WIFI_FRAME_MAX]; /**< 最近一次发送帧（重传用） */
    uint16_t txlen;

#if ARKTCP_CFG_WIFI_11N
    uint8_t qos_enabled;      /**< 1 = 数据面使用 QoS Data 帧 */
    uint8_t tid;              /**< 发送优先级 0..15 */
    uint8_t agg_buf[ARKTCP_CFG_WIFI_AMPDU_BUF]; /**< A-MPDU 聚合缓冲 */
#endif

    uint8_t bss_count;
    arktcp_wifi_bss_t bss[ARKTCP_CFG_WIFI_BSS_MAX];

    arktcp_wifi_stats_t stats;
} arktcp_wifi_t;

/* ---------------------------------------------------------------- */
/* 生命周期与状态                                                    */
/* ---------------------------------------------------------------- */

/** 初始化实例（清零并绑定驱动/密码学回调）。返回 NULL 参数错误。 */
arktcp_err_t arktcp_wifi_init(arktcp_wifi_t *w,
                              const arktcp_wifi_driver_t *drv, void *drv_arg,
                              const arktcp_wifi_crypto_t *crypto,
                              void *crypto_arg, arktcp_netif_t *netif,
                              const uint8_t own_mac[6]);

/** 预置 PMK（跳过口令派生，便于企业级/测试场景）。 */
arktcp_err_t arktcp_wifi_set_pmk(arktcp_wifi_t *w, const uint8_t pmk[32]);

/** 启动扫描。驱动若提供 scan_start 则调用之，否则等待
 *  `arktcp_wifi_scan_add()` 由外部逐个填入。 */
arktcp_err_t arktcp_wifi_scan(arktcp_wifi_t *w, uint32_t now_ms);

/** 驱动/外部上报一条扫描结果（按 RSSI 降序插入，同 BSSID 去重覆盖）。 */
arktcp_err_t arktcp_wifi_scan_add(arktcp_wifi_t *w, const arktcp_wifi_bss_t *b);

/** 结束扫描（驱动调用）。 */
void arktcp_wifi_scan_done(arktcp_wifi_t *w);

uint8_t arktcp_wifi_bss_count(const arktcp_wifi_t *w);
const arktcp_wifi_bss_t *arktcp_wifi_bss(const arktcp_wifi_t *w, uint8_t idx);

/** 连接指定 SSID（pass 可为 NULL 表示开放网络或已 set_pmk）。 */
arktcp_err_t arktcp_wifi_connect(arktcp_wifi_t *w, const char *ssid,
                                 const char *pass, uint32_t now_ms);

/** 断开并回到 IDLE。 */
arktcp_err_t arktcp_wifi_disconnect(arktcp_wifi_t *w);

/** 驱动送入一整帧 802.11（不含 FCS）。 */
arktcp_err_t arktcp_wifi_input(arktcp_wifi_t *w, const uint8_t *frame,
                               uint16_t len);

#if ARKTCP_CFG_WIFI_11N
/** 打开/关闭 QoS 数据帧发送（tid 为发送优先级，0..15）。
 *  默认关闭，关闭时数据面仍是 3 地址普通数据帧。 */
arktcp_err_t arktcp_wifi_set_qos(arktcp_wifi_t *w, uint8_t tid,
                                 uint8_t enable);

/** 以 A-MPDU 形式发送 n 个以太网帧（n <= ARKTCP_CFG_WIFI_AMPDU_MAX）。
 *  每帧封装为 QoS Data 帧，再整体聚合成一个 PSDU 交给驱动 tx，
 *  成功后释放这 n 个 pbuf。 */
arktcp_err_t arktcp_wifi11_linkoutput_ampdu(arktcp_wifi_t *w,
                                            arktcp_pbuf_t *const *ps,
                                            uint8_t n);
#endif

/** 周期推进（超时重传、握手超时）。 */
void arktcp_wifi_tmr(arktcp_wifi_t *w, uint32_t now_ms);

uint8_t arktcp_wifi_state(const arktcp_wifi_t *w);
const char *arktcp_wifi_state_str(uint8_t state);
const arktcp_wifi_stats_t *arktcp_wifi_get_stats(const arktcp_wifi_t *w);

/** 供 netif_add 使用的 linkoutput：把以太网帧封装成 802.11 数据帧。 */
arktcp_err_t arktcp_wifi_linkoutput(arktcp_netif_t *netif, arktcp_pbuf_t *p);

/* ---------------------------------------------------------------- */
/* 帧编解码（可单独使用/测试）                                        */
/* ---------------------------------------------------------------- */

/** 解析 Beacon / Probe Response 为 BSS（含 RSN IE）。 */
arktcp_err_t arktcp_wifi_parse_beacon(const uint8_t *frame, uint16_t len,
                                      arktcp_wifi_bss_t *out);

/** 解析 RSN IE（body，不含 ID/Len）。 */
arktcp_err_t arktcp_wifi_parse_rsn(const uint8_t *ie, uint8_t len,
                                   arktcp_wifi_bss_t *out);

/** 构造认证请求（Open System，seq=1）。返回帧长。 */
int arktcp_wifi_build_auth(uint8_t *out, uint16_t cap,
                           const uint8_t bssid[6], const uint8_t sta[6],
                           uint16_t seq);

/** 解析认证响应；status 为 0 表示成功。 */
arktcp_err_t arktcp_wifi_parse_auth(const uint8_t *frame, uint16_t len,
                                    uint16_t *status);

/** 构造关联请求（含 SSID、DS 参数、RSN IE）。返回帧长。 */
int arktcp_wifi_build_assoc_req(uint8_t *out, uint16_t cap,
                                const uint8_t bssid[6], const uint8_t sta[6],
                                const uint8_t *ssid, uint8_t ssid_len,
                                uint8_t channel);

/** 解析关联响应；status 与 aid 输出。 */
arktcp_err_t arktcp_wifi_parse_assoc_resp(const uint8_t *frame, uint16_t len,
                                          uint16_t *status, uint16_t *aid);

/** 解析 EAPOL-Key 帧（完整 802.11 帧，含 24 字节管理头）。 */
arktcp_err_t arktcp_wifi_eapol_parse(const uint8_t *frame, uint16_t len,
                                     arktcp_wifi_eapol_t *out);

/** 构造 EAPOL-Key 帧（含 24 字节管理头）。mic_off 返回 MIC 字段偏移
 *  （可为 NULL）。返回帧长。 */
int arktcp_wifi_eapol_build(uint8_t *out, uint16_t cap,
                            const uint8_t dst[6], const uint8_t src[6],
                            uint16_t key_info, const uint8_t replay[8],
                            const uint8_t nonce[32], const uint8_t *data,
                            uint16_t data_len, uint16_t *mic_off);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_WIFI_H */

/**
* @file arktcp_wifi11.h
* @brief IEEE 802.11n/ac 帧层：HT/VHT 能力元素编解码、QoS 数据帧、
*        A-MSDU / A-MPDU 聚合与解聚合、Block Ack 会话状态。
*
* 设计要点：
*   - 纯编解码与状态机：不碰射频、不碰加密引擎、不分配内存，所有缓冲由
*     调用方提供，可在裸机与任意 RTOS 上使用；
*   - 帧布局严格按 802.11-2016（HT Capabilities 元素 26 字节、VHT
*     Capabilities 元素 12 字节、A-MSDU 子帧 14 字节头、A-MPDU 分隔符
*     4 字节）实现，字段偏移与位定义见本文常量；
*   - A-MPDU 分隔符的 CRC-8（多项式 0x07、初值 0xFF）覆盖 16 位
*     「MPDU Length(14) + 保留(2)」字段，签名固定 0x4E；
*   - Block Ack 只做压缩位图（8 字节 / 64 位窗口），评分板按「前导已确认
*     位推进 SSN」的方式推进窗口。
*/
#ifndef ARKTCP_WIFI11_H
#define ARKTCP_WIFI11_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- */
/* 常量                                                              */
/* ---------------------------------------------------------------- */

/** 信息元素 ID。 */
#define ARKTCP_WIFI11_IE_HT_CAP   45u
#define ARKTCP_WIFI11_IE_HT_OP    61u
#define ARKTCP_WIFI11_IE_VHT_CAP  191u
#define ARKTCP_WIFI11_IE_VHT_OP   192u

/** 元素 body 长度（不含 ID/Len）。 */
#define ARKTCP_WIFI11_HT_CAP_LEN   26u
#define ARKTCP_WIFI11_VHT_CAP_LEN  12u
#define ARKTCP_WIFI11_VHT_OP_LEN   5u

/** HT Capabilities Info 位定义。 */
#define ARKTCP_WIFI11_HT_LDPC        0x0001u
#define ARKTCP_WIFI11_HT_40MHZ       0x0002u
#define ARKTCP_WIFI11_HT_SGI20       0x0020u
#define ARKTCP_WIFI11_HT_SGI40       0x0040u
#define ARKTCP_WIFI11_HT_GF          0x0010u
#define ARKTCP_WIFI11_HT_TX_STBC     0x0080u
#define ARKTCP_WIFI11_HT_MAX_AMSDU   0x0800u  /**< 1 = 7935 字节 */
#define ARKTCP_WIFI11_HT_DSSS_40     0x2000u
#define ARKTCP_WIFI11_HT_40_INTOL    0x4000u
#define ARKTCP_WIFI11_HT_LSIG_TXOP   0x8000u

/** A-MPDU Parameters 位定义。 */
#define ARKTCP_WIFI11_AMPDU_EXP_MASK   0x03u
#define ARKTCP_WIFI11_AMPDU_SPACING_SHIFT 2u
#define ARKTCP_WIFI11_AMPDU_SPACING_MASK  0x1Cu

/** VHT Capabilities Info 位定义。 */
#define ARKTCP_WIFI11_VHT_MAX_MPDU_MASK 0x00000003u
#define ARKTCP_WIFI11_VHT_WIDTH_SHIFT   2u
#define ARKTCP_WIFI11_VHT_WIDTH_MASK    0x0000000Cu
#define ARKTCP_WIFI11_VHT_LDPC          0x00000010u
#define ARKTCP_WIFI11_VHT_SGI80         0x00000020u
#define ARKTCP_WIFI11_VHT_SGI160        0x00000040u
#define ARKTCP_WIFI11_VHT_TX_STBC       0x00000080u

/** VHT Supported MCS/NSS Set 中每档 NSS 的 2 位编码：3 表示不支持。 */
#define ARKTCP_WIFI11_VHT_NSS_UNSUP 3u

/** 数据帧 subtype（FC 字节 0 高位）。 */
#define ARKTCP_WIFI11_ST_DATA     0x00u
#define ARKTCP_WIFI11_ST_QOS_DATA 0x80u
#define ARKTCP_WIFI11_ST_BA       0x90u  /**< BlockAck 控制帧 */

/** QoS Control：ACK 策略。 */
#define ARKTCP_WIFI11_ACK_NORMAL 0u
#define ARKTCP_WIFI11_ACK_NOACK  1u
#define ARKTCP_WIFI11_ACK_BA     3u

/** A-MPDU 分隔符。 */
#define ARKTCP_WIFI11_DELIM_LEN   4u
#define ARKTCP_WIFI11_DELIM_SIG   0x4Eu
#define ARKTCP_WIFI11_MPDU_MAX    0x3FFFu

/** Block Ack Action 类别与动作（802.11-2016 9.6.28）。 */
#define ARKTCP_WIFI11_ACTION_BA  3u
#define ARKTCP_WIFI11_ADDBA_REQ  0u
#define ARKTCP_WIFI11_ADDBA_RESP 1u
#define ARKTCP_WIFI11_DELBA      2u

/** 压缩 Block Ack 位图字节数（64 位窗口）。 */
#define ARKTCP_WIFI11_BA_BITMAP_LEN 8u

/* ---------------------------------------------------------------- */
/* 数据结构                                                          */
/* ---------------------------------------------------------------- */

/** 解析后的 HT Capabilities 元素。 */
typedef struct {
    uint16_t cap_info;
    uint8_t  ampdu_params;
    uint8_t  mcs[16];        /**< Supported MCS Set，原样 16 字节 */
    uint16_t ext_cap;
    uint32_t txbf_cap;
    uint8_t  asel;
} arktcp_wifi11_ht_cap_t;

/** 解析后的 VHT Capabilities 元素。 */
typedef struct {
    uint32_t cap_info;
    uint16_t rx_mcs_map;
    uint16_t rx_highest;
    uint16_t tx_mcs_map;
    uint16_t tx_highest;
} arktcp_wifi11_vht_cap_t;

/** BSS 的 HT/VHT 能力摘要（用于速率/聚合决策）。 */
typedef struct {
    uint8_t present;        /**< 1 = 带 HT Capabilities 元素 */
    uint8_t channel_width;  /**< 0=20, 1=40, 2=80, 3=160 MHz */
    uint8_t sgi;            /**< 1 = 支持短保护间隔 */
    uint8_t ampdu;          /**< Max A-MPDU exponent（0..3） */
    uint8_t max_amsdu;      /**< 0 = 3839 字节，1 = 7935 字节 */
    uint8_t vht;            /**< 1 = 带 VHT Capabilities 元素 */
    uint8_t vht_width;      /**< 0=80, 1=160, 2=80+80 */
    uint8_t ht_mcs;         /**< 最高可用 HT MCS 索引，0xFF = 未知 */
    uint8_t nss;            /**< 最低公共 VHT NSS（0..8），0 = 未知 */
} arktcp_wifi11_info_t;

/** A-MSDU 子帧（构造用）。 */
typedef struct {
    const uint8_t *dst;   /**< 6 字节 DA */
    const uint8_t *src;   /**< 6 字节 SA */
    const uint8_t *data;  /**< MSDU 载荷（从 EtherType/Length 开始） */
    uint16_t len;
} arktcp_wifi11_msdu_t;

/** A-MSDU 解析游标。 */
typedef struct {
    const uint8_t *buf;
    uint16_t off;
    uint16_t len;
} arktcp_wifi11_amsdu_iter_t;

/** A-MPDU 解析游标。 */
typedef struct {
    const uint8_t *buf;
    uint16_t off;
    uint16_t len;
} arktcp_wifi11_ampdu_iter_t;

/** Block Ack 会话（发起方评分板，压缩位图）。 */
typedef struct {
    uint8_t  tid;
    uint8_t  valid;
    uint8_t  dialog;
    uint16_t win;        /**< 窗口大小（MPDU 数，1..64） */
    uint16_t ssn;        /**< 期望的下一个序号 */
    uint32_t bitmap_lo;  /**< 最近一次 BA 位图低 32 位（bit0 = ssn） */
    uint32_t bitmap_hi;
} arktcp_wifi11_ba_t;

/** 解析后的 Block Ack Action 帧。 */
typedef struct {
    uint8_t  category;
    uint8_t  action;
    uint8_t  dialog;
    uint8_t  initiator;
    uint8_t  tid;
    uint16_t status;
    uint16_t ssn;
    uint16_t win;
    uint16_t reason;
} arktcp_wifi11_ba_action_t;

/* ---------------------------------------------------------------- */
/* HT / VHT 元素编解码                                               */
/* ---------------------------------------------------------------- */

/** 构造 HT Capabilities 元素（ID + Len + 26 字节）。返回元素总长 28。 */
int arktcp_wifi11_build_ht_cap(uint8_t *out, uint16_t cap,
                               const arktcp_wifi11_ht_cap_t *ht);

/** 解析 HT Capabilities 元素 body（不含 ID/Len），len 必须为 26。 */
arktcp_err_t arktcp_wifi11_parse_ht_cap(const uint8_t *ie, uint16_t len,
                                        arktcp_wifi11_ht_cap_t *out);

/** 构造 VHT Capabilities 元素（ID + Len + 12 字节）。返回 14。 */
int arktcp_wifi11_build_vht_cap(uint8_t *out, uint16_t cap,
                                const arktcp_wifi11_vht_cap_t *vht);

/** 解析 VHT Capabilities 元素 body，len 必须为 12。 */
arktcp_err_t arktcp_wifi11_parse_vht_cap(const uint8_t *ie, uint16_t len,
                                         arktcp_wifi11_vht_cap_t *out);

/** 从 Beacon/Probe Response 完整帧中提取 HT/VHT 能力摘要。
 *  帧长不足（< 36 字节）或元素长度非法返回 `ARKTCP_ERR_VAL`；
 *  没有 HT 元素时 `present = 0` 且返回 `ARKTCP_ERR_OK`。 */
arktcp_err_t arktcp_wifi11_parse_bss_ies(const uint8_t *frame, uint16_t len,
                                         arktcp_wifi11_info_t *out);

/** 由 HT/VHT 能力推导摘要（供上层比较/决策，也可单独测试）。 */
arktcp_err_t arktcp_wifi11_summarize(const arktcp_wifi11_ht_cap_t *ht,
                                     const arktcp_wifi11_vht_cap_t *vht,
                                     arktcp_wifi11_info_t *out);

/* ---------------------------------------------------------------- */
/* QoS 数据帧                                                        */
/* ---------------------------------------------------------------- */

/** 构造 QoS Data 帧（含 2 字节 QoS Control，ht_ctrl 非 NULL 时再加 4 字节
 *  HT Control 并置 Order 位）。body 为 LLC/SNAP 起的负载。
 *  返回帧长，参数非法返回负值。 */
int arktcp_wifi11_build_qos_data(uint8_t *out, uint16_t cap,
                                 const uint8_t ra[6], const uint8_t ta[6],
                                 const uint8_t da[6], uint8_t to_ds,
                                 uint8_t tid, uint8_t ack_policy,
                                 uint8_t amsdu_present,
                                 const uint8_t ht_ctrl[4],
                                 const uint8_t *body, uint16_t body_len);

/** 解析 QoS Data 帧头，body 指向 LLC/SNAP 起的负载。 */
arktcp_err_t arktcp_wifi11_parse_qos_data(const uint8_t *frame, uint16_t len,
                                          uint8_t *tid, uint8_t *ack_policy,
                                          uint8_t *amsdu_present,
                                          uint8_t *to_ds,
                                          const uint8_t **body,
                                          uint16_t *body_len);

/** 判定一帧是否为 QoS Data（type=2、subtype 高位 0x80）。 */
uint8_t arktcp_wifi11_is_qos_data(const uint8_t *frame, uint16_t len);

/* ---------------------------------------------------------------- */
/* A-MSDU                                                            */
/* ---------------------------------------------------------------- */

/** 构造 A-MSDU（无 QoS 头，纯子帧串）。返回总长，容量不足返回负值。 */
int arktcp_wifi11_build_amsdu(uint8_t *out, uint16_t cap,
                              const arktcp_wifi11_msdu_t *subs, uint8_t n);

/** 开始遍历 A-MSDU。 */
arktcp_err_t arktcp_wifi11_amsdu_begin(arktcp_wifi11_amsdu_iter_t *it,
                                       const uint8_t *buf, uint16_t len);

/** 取下一个子帧；末尾返回 `ARKTCP_ERR_NOTFOUND`，格式错误返回
 *  `ARKTCP_ERR_VAL`。输出 DA/SA 指向 A-MSDU 内部缓冲。 */
arktcp_err_t arktcp_wifi11_amsdu_next(arktcp_wifi11_amsdu_iter_t *it,
                                      const uint8_t **dst,
                                      const uint8_t **src,
                                      const uint8_t **data,
                                      uint16_t *dlen);

/* ---------------------------------------------------------------- */
/* A-MPDU                                                            */
/* ---------------------------------------------------------------- */

/** 构造 A-MPDU：每个 MPDU 前置 4 字节分隔符并补齐到 4 字节边界。
 *  pad 填 0。返回总长，容量不足返回负值。 */
int arktcp_wifi11_build_ampdu(uint8_t *out, uint16_t cap,
                              const uint8_t *const *mpdus,
                              const uint16_t *lens, uint8_t n);

/** 开始遍历 A-MPDU。 */
arktcp_err_t arktcp_wifi11_ampdu_begin(arktcp_wifi11_ampdu_iter_t *it,
                                       const uint8_t *buf, uint16_t len);

/** 取下一个 MPDU；末尾返回 `ARKTCP_ERR_NOTFOUND`，分隔符非法
 *  （签名/CRC/长度越界）返回 `ARKTCP_ERR_VAL`。 */
arktcp_err_t arktcp_wifi11_ampdu_next(arktcp_wifi11_ampdu_iter_t *it,
                                      const uint8_t **mpdu,
                                      uint16_t *mlen);

/** 计算分隔符前 3 字节对应的 CRC-8（多项式 0x07、初值 0xFF）。 */
uint8_t arktcp_wifi11_delim_crc(uint16_t mpdu_len);

/* ---------------------------------------------------------------- */
/* Block Ack                                                         */
/* ---------------------------------------------------------------- */

/** 初始化评分板（win 会被限制在 1..64）。 */
void arktcp_wifi11_ba_init(arktcp_wifi11_ba_t *ba, uint8_t tid,
                           uint16_t ssn, uint16_t win);

/** 构造 ADDBA Request（Action 管理帧，含 24 字节头）。返回帧长。 */
int arktcp_wifi11_build_addba_req(uint8_t *out, uint16_t cap,
                                  const uint8_t dst[6], const uint8_t src[6],
                                  const uint8_t bssid[6], uint8_t dialog,
                                  uint8_t tid, uint16_t win, uint16_t ssn);

/** 构造 ADDBA Response（status 0 表示接受）。返回帧长。 */
int arktcp_wifi11_build_addba_resp(uint8_t *out, uint16_t cap,
                                   const uint8_t dst[6], const uint8_t src[6],
                                   const uint8_t bssid[6], uint8_t dialog,
                                   uint16_t status, uint8_t tid,
                                   uint16_t win, uint16_t ssn);

/** 构造 DELBA（initiator=1 表示本端发起）。返回帧长。 */
int arktcp_wifi11_build_delba(uint8_t *out, uint16_t cap,
                              const uint8_t dst[6], const uint8_t src[6],
                              const uint8_t bssid[6], uint8_t initiator,
                              uint8_t tid, uint16_t reason);

/** 解析 ADDBA/DELBA Action 帧（完整 802.11 管理帧）。 */
arktcp_err_t arktcp_wifi11_parse_ba_action(const uint8_t *frame,
                                           uint16_t len,
                                           arktcp_wifi11_ba_action_t *out);

/** 构造压缩 BlockAck 控制帧（subtype 9，位图 8 字节）。返回帧长。 */
int arktcp_wifi11_build_ba(uint8_t *out, uint16_t cap, const uint8_t ra[6],
                           const uint8_t ta[6], uint8_t tid, uint16_t ssn,
                           const uint8_t bitmap[8]);

/** 解析 BlockAck 控制帧；非法返回 `ARKTCP_ERR_VAL`。 */
arktcp_err_t arktcp_wifi11_parse_ba(const uint8_t *frame, uint16_t len,
                                    uint8_t *tid, uint16_t *ssn,
                                    uint8_t bitmap[8]);

/** 应用一次收到的 BA：把位图与当前窗口对齐，未确认的序号写入 lost[]
 *  （最多 max_lost 个），随后按「前导已确认位」推进 ssn。
 *  返回写入 lost 的个数；ba 无效返回 0。 */
uint8_t arktcp_wifi11_ba_apply(arktcp_wifi11_ba_t *ba, uint16_t ssn,
                               uint32_t lo, uint32_t hi, uint16_t *lost,
                               uint8_t max_lost);

/* 与 STA 实例接线的两个入口（`arktcp_wifi_set_qos` /
 * `arktcp_wifi11_linkoutput_ampdu`）声明在 `arktcp_wifi.h`，
 * 因为它们的参数类型是 `arktcp_wifi_t`。 */


#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_WIFI11_H */

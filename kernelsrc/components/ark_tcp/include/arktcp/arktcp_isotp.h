/**
* @file arktcp_isotp.h
* @brief ISO 15765-2（ISO-TP）传输协议：CAN / CAN FD 上的分段传输。
*
* 覆盖能力：
*   - 单帧（SF）、首帧（FF）、连续帧（CF）、流控帧（FC）四种 PCI；
*   - 经典 CAN（8 字节数据段）与 CAN FD（最长 64 字节）两种帧长；
*   - FF 的 12 位长度与转义形式（0x1000 + 32 位长度）；
*   - 接收侧按 BlockSize / STmin 回送 FC（CTS / WAIT / OVFLW），CF 序号校验；
*   - 发送侧等待 FC，按对端 BS/STmin 连续发送，支持 WAIT 计数与 OVFLW；
*   - N_Bs / N_Cr 超时（默认 1000 ms）与 WAIT 次数上限。
*
* 不做的事：CAN 控制器驱动、CAN ID 过滤与映射、CAN FD 的 DLC 取值策略与
* 填充字节的内容约定、多通道复用（每个实例一条 PDU 通道）、ISO 15765-2
* 2016 版的 CAN FD 扩展流控参数（WFTmax / STmin 的微秒档按 0 ms 处理）。
* 发送缓冲是**借用**的：`arktcp_isotp_send()` 返回后缓冲必须保持有效，
* 直到 `arktcp_isotp_busy()` 返回 0，或调用 `arktcp_isotp_abort()` 终止。
*
* 无动态内存、无任务、无浮点：收发全部由 `arktcp_isotp_input()` 与
* `arktcp_isotp_tmr()` 驱动，可直接用于裸机与任意 RTOS。
*/
#ifndef ARKTCP_ISOTP_H
#define ARKTCP_ISOTP_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** PCI 类型（首字节高 4 位）。 */
#define ARKTCP_ISOTP_PCI_SF 0u   /**< 单帧 */
#define ARKTCP_ISOTP_PCI_FF 1u   /**< 首帧 */
#define ARKTCP_ISOTP_PCI_CF 2u   /**< 连续帧 */
#define ARKTCP_ISOTP_PCI_FC 3u   /**< 流控帧 */

/** 流控状态（FS）。 */
#define ARKTCP_ISOTP_FS_CTS   0u /**< 继续发送 */
#define ARKTCP_ISOTP_FS_WAIT  1u /**< 等待 */
#define ARKTCP_ISOTP_FS_OVFLW 2u /**< 接收方缓冲不足 */

/** 经典 CAN 与 CAN FD 的单帧最大载荷（不含 PCI 字节）。 */
#define ARKTCP_ISOTP_SF_MAX_CLASSIC 7u
#define ARKTCP_ISOTP_SF_MAX_FD      62u

/** 协议允许的最大 PDU 长度（12 位长度之外仍需应用层约定上限）。 */
#define ARKTCP_ISOTP_MAX_PDU 4095u

/** 实例状态。 */
#define ARKTCP_ISOTP_IDLE    0u
#define ARKTCP_ISOTP_WAIT_FC 1u
#define ARKTCP_ISOTP_TX_CF   2u
#define ARKTCP_ISOTP_RX_CF   3u

/** 统计计数。 */
typedef struct {
    uint32_t pdu_tx;        /**< 成功发出的完整 PDU */
    uint32_t pdu_rx;        /**< 成功收齐的完整 PDU */
    uint32_t sf_tx;
    uint32_t sf_rx;
    uint32_t ff_tx;
    uint32_t ff_rx;
    uint32_t cf_tx;
    uint32_t cf_rx;
    uint32_t fc_sent;
    uint32_t fc_recv;
    uint32_t timeouts;      /**< N_Bs / N_Cr 超时 */
    uint32_t overflows;     /**< 接收缓冲不足 / 收到 OVFLW */
    uint32_t seq_errors;    /**< CF 序号错误 */
    uint32_t bad;           /**< 长度或 PCI 非法的帧 */
} arktcp_isotp_stats_t;

/** 发送一帧 CAN 数据（含 PCI）。返回 OK 表示已交给驱动。 */
typedef arktcp_err_t (*arktcp_isotp_tx_fn)(void *arg, const uint8_t *data,
                                           uint8_t len, uint8_t is_fd);
/** 收齐一个完整 PDU 时回调；数据在实例接收缓冲中，回调期间有效。 */
typedef void (*arktcp_isotp_rx_fn)(void *arg, const uint8_t *data, uint16_t len);

/** 一个 ISO-TP 通道（对应一对 CAN ID）。 */
typedef struct arktcp_isotp {
    arktcp_isotp_tx_fn tx;   /**< 发送一帧 */
    arktcp_isotp_rx_fn rx;   /**< 完整 PDU 到达 */
    void *arg;               /**< 回调上下文 */
    uint8_t *rxbuf;          /**< 接收缓冲（调用方提供） */
    uint16_t rxcap;          /**< 接收缓冲容量 */
    const uint8_t *txbuf;    /**< 借用的待发数据 */
    uint16_t txlen;          /**< 待发总长 */
    uint16_t tx_off;         /**< 已发偏移 */
    uint16_t rx_len;         /**< 本次 PDU 总长（FF 声明） */
    uint16_t rx_got;         /**< 已收字节 */
    uint32_t next_ms;        /**< 下一帧最早发送时刻 */
    uint32_t deadline_ms;    /**< N_Bs / N_Cr 超时时刻 */
    uint8_t state;           /**< IDLE / WAIT_FC / TX_CF / RX_CF */
    uint8_t is_fd;           /**< 1 = CAN FD（64 字节数据段） */
    uint8_t seq;             /**< 发送侧下一个 CF 序号 */
    uint8_t bs;              /**< 对端要求的块大小（0 = 不限） */
    uint8_t bs_left;         /**< 本块剩余可发帧数 */
    uint8_t stmin_ms;        /**< 对端要求的帧间隔（毫秒） */
    uint8_t wait_count;      /**< 已收到的 WAIT 次数 */
    uint8_t rx_seq;          /**< 接收侧期望的 CF 序号 */
    uint8_t rx_bs;           /**< 本机回送的块大小 */
    uint8_t rx_stmin_ms;     /**< 本机回送的 STmin */
    uint8_t rx_block;        /**< 本块已收帧数 */
    arktcp_isotp_stats_t stats;
} arktcp_isotp_t;

/** 初始化。`tx` 与 `rxbuf` 必填；`rx` 可为 NULL（只发不回调）。 */
arktcp_err_t arktcp_isotp_init(arktcp_isotp_t *t, arktcp_isotp_tx_fn tx,
                               arktcp_isotp_rx_fn rx, void *arg,
                               uint8_t *rxbuf, uint16_t rxcap, uint8_t is_fd);

/** 发送一个 PDU。len 为 0 或超过 `ARKTCP_ISOTP_MAX_PDU` 返回 ERR_VAL；
 *  上一次传输未结束时返回 ERR_USE；驱动拒收首帧返回 ERR_WOULDBLOCK（可重试）。 */
arktcp_err_t arktcp_isotp_send(arktcp_isotp_t *t, const uint8_t *data,
                               uint16_t len, uint32_t now_ms);

/** 输入一帧 CAN 数据（含 PCI）。返回 OK 表示已处理。 */
arktcp_err_t arktcp_isotp_input(arktcp_isotp_t *t, const uint8_t *data,
                                uint8_t len, uint32_t now_ms);

/** 定时：推进 CF 发送、检查 N_Bs / N_Cr 超时。 */
void arktcp_isotp_tmr(arktcp_isotp_t *t, uint32_t now_ms);

/** 1 = 传输进行中（发送缓冲仍被借用）。 */
int arktcp_isotp_busy(const arktcp_isotp_t *t);

/** 中止当前传输（回到 IDLE，解除缓冲借用）。 */
void arktcp_isotp_abort(arktcp_isotp_t *t);

/** 统计快照（只读）。 */
const arktcp_isotp_stats_t *arktcp_isotp_get_stats(const arktcp_isotp_t *t);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_ISOTP_H */

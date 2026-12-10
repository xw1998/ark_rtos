/**
* @file arktcp_isotp.c
* @brief ISO 15765-2（ISO-TP）分段传输实现：经典 CAN 与 CAN FD。
*
* 设计要点：
*   - 每个实例一条 PDU 通道，收发状态互斥（发送中用 WAIT_FC/TX_CF，
*     接收中用 RX_CF），不会同时占用两个缓冲；
*   - 发送缓冲借用调用方指针，不发完不释放，避免大 PDU 的额外拷贝；
*   - 驱动返回错误时**不推进**偏移与序号，下一拍 `arktcp_isotp_tmr()` 重试；
*   - 所有出帧都按通道帧长（8 或 64）补齐，符合 CAN 数据段定长要求。
*/
#include "arktcp_priv.h"
#include "arktcp_isotp.h"

#include <string.h>

#define ISOTP_CLASSIC_LEN 8u
#define ISOTP_FD_LEN      64u
#define ISOTP_SF_FD_EXT   0x00u  /**< CAN FD 长单帧的 PCI 首字节 */

static uint8_t frame_len(const arktcp_isotp_t *t)
{
    return (t->is_fd != 0u) ? (uint8_t)ISOTP_FD_LEN : (uint8_t)ISOTP_CLASSIC_LEN;
}

/** STmin 换算：0x00-0x7F 毫秒；0xF1-0xF9 为 100-900 微秒，按 0 ms 处理；
 *  其余保留值按 0x7F（127 ms）处理，符合 ISO 15765-2 的下限要求。 */
static uint8_t stmin_to_ms(uint8_t stmin)
{
    if (stmin <= 0x7Fu) {
        return stmin;
    }
    if (stmin >= 0xF1u && stmin <= 0xF9u) {
        return 0u;
    }
    return 0x7Fu;
}

static arktcp_err_t emit(arktcp_isotp_t *t, const uint8_t *data, uint8_t len)
{
    if (t->tx == NULL) {
        return ARKTCP_ERR_IF;
    }
    return t->tx(t->arg, data, len, t->is_fd);
}

static void send_fc(arktcp_isotp_t *t, uint8_t fs)
{
    uint8_t f[3];

    f[0] = (uint8_t)((ARKTCP_ISOTP_PCI_FC << 4) | (fs & 0x0Fu));
    f[1] = t->rx_bs;
    f[2] = t->rx_stmin_ms;
    if (emit(t, f, 3u) == ARKTCP_ERR_OK) {
        t->stats.fc_sent++;
    }
}

static void deliver(arktcp_isotp_t *t)
{
    uint16_t len = t->rx_len;

    t->state = ARKTCP_ISOTP_IDLE;
    t->rx_got = 0u;
    t->rx_len = 0u;
    t->rx_block = 0u;
    t->stats.pdu_rx++;
    if (t->rx != NULL) {
        t->rx(t->arg, t->rxbuf, len);
    }
}

static void finish_tx(arktcp_isotp_t *t)
{
    t->state = ARKTCP_ISOTP_IDLE;
    t->stats.pdu_tx++;
    t->txbuf = NULL;
    t->txlen = 0u;
    t->tx_off = 0u;
    t->bs = 0u;
    t->bs_left = 0u;
    t->stmin_ms = 0u;
    t->wait_count = 0u;
}

/** 发送连续帧：直到发完、块用尽、时间未到或驱动忙。 */
static void tx_continue(arktcp_isotp_t *t, uint32_t now_ms)
{
    uint8_t flen = frame_len(t);
    uint8_t cap = (uint8_t)(flen - 1u);

    while (t->state == ARKTCP_ISOTP_TX_CF && t->tx_off < t->txlen) {
        uint8_t f[ISOTP_FD_LEN];
        uint16_t left = (uint16_t)(t->txlen - t->tx_off);
        uint8_t n = (left > (uint16_t)cap) ? cap : (uint8_t)left;

        if (t->bs != 0u && t->bs_left == 0u) {
            /* 本块发完，等对端下一个流控帧 */
            t->state = ARKTCP_ISOTP_WAIT_FC;
            t->deadline_ms = now_ms + ARKTCP_CFG_ISOTP_TIMEOUT_MS;
            return;
        }
        if ((int32_t)(now_ms - t->next_ms) < 0) {
            return;   /* STmin 未到 */
        }
        f[0] = (uint8_t)((ARKTCP_ISOTP_PCI_CF << 4) | (t->seq & 0x0Fu));
        memcpy(&f[1], &t->txbuf[t->tx_off], (size_t)n);
        if (n < cap) {
            memset(&f[1 + n], 0, (size_t)(cap - n));
        }
        if (emit(t, f, flen) != ARKTCP_ERR_OK) {
            return;   /* 驱动忙：下一拍重试，偏移与序号不推进 */
        }
        t->stats.cf_tx++;
        t->seq = (uint8_t)((t->seq + 1u) & 0x0Fu);
        t->tx_off = (uint16_t)(t->tx_off + n);
        if (t->bs != 0u) {
            t->bs_left--;
        }
        t->next_ms = now_ms + t->stmin_ms;
    }
    if (t->state == ARKTCP_ISOTP_TX_CF && t->tx_off >= t->txlen) {
        finish_tx(t);
    }
}

arktcp_err_t arktcp_isotp_init(arktcp_isotp_t *t, arktcp_isotp_tx_fn tx,
                               arktcp_isotp_rx_fn rx, void *arg,
                               uint8_t *rxbuf, uint16_t rxcap, uint8_t is_fd)
{
    if (t == NULL || tx == NULL || rxbuf == NULL || rxcap == 0u) {
        return ARKTCP_ERR_VAL;
    }
    memset(t, 0, sizeof(*t));
    t->tx = tx;
    t->rx = rx;
    t->arg = arg;
    t->rxbuf = rxbuf;
    t->rxcap = rxcap;
    t->is_fd = (uint8_t)((is_fd != 0u) ? 1u : 0u);
    t->rx_bs = ARKTCP_CFG_ISOTP_FC_BS;
    t->rx_stmin_ms = ARKTCP_CFG_ISOTP_FC_STMIN;
    t->state = ARKTCP_ISOTP_IDLE;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_isotp_send(arktcp_isotp_t *t, const uint8_t *data,
                               uint16_t len, uint32_t now_ms)
{
    uint8_t flen;
    uint8_t sf_max;
    uint8_t f[ISOTP_FD_LEN];

    if (t == NULL || data == NULL || len == 0u ||
        len > (uint16_t)ARKTCP_ISOTP_MAX_PDU) {
        return ARKTCP_ERR_VAL;
    }
    if (t->state != ARKTCP_ISOTP_IDLE) {
        return ARKTCP_ERR_USE;
    }
    flen = frame_len(t);
    sf_max = (t->is_fd != 0u) ? (uint8_t)ARKTCP_ISOTP_SF_MAX_FD
                              : (uint8_t)ARKTCP_ISOTP_SF_MAX_CLASSIC;
    memset(f, 0, sizeof(f));

    if (len <= (uint16_t)sf_max) {
        if (t->is_fd != 0u && len > 7u) {
            f[0] = ISOTP_SF_FD_EXT;
            f[1] = (uint8_t)len;
            memcpy(&f[2], data, (size_t)len);
        } else {
            f[0] = (uint8_t)((ARKTCP_ISOTP_PCI_SF << 4) | (uint8_t)len);
            memcpy(&f[1], data, (size_t)len);
        }
        if (emit(t, f, flen) != ARKTCP_ERR_OK) {
            return ARKTCP_ERR_WOULDBLOCK;
        }
        t->stats.sf_tx++;
        t->stats.pdu_tx++;
        return ARKTCP_ERR_OK;
    }

    /* 首帧：先填好再交驱动，驱动忙时实例状态不变 */
    if (len <= 0x0FFFu) {
        f[0] = (uint8_t)((ARKTCP_ISOTP_PCI_FF << 4) | (uint8_t)(len >> 8));
        f[1] = (uint8_t)(len & 0xFFu);
        memcpy(&f[2], data, (size_t)(flen - 2u));
        t->tx_off = (uint16_t)(flen - 2u);
    } else {
        f[0] = (uint8_t)(ARKTCP_ISOTP_PCI_FF << 4);
        f[1] = 0u;
        f[2] = (uint8_t)((uint32_t)len >> 24);
        f[3] = (uint8_t)((uint32_t)len >> 16);
        f[4] = (uint8_t)((uint32_t)len >> 8);
        f[5] = (uint8_t)len;
        memcpy(&f[6], data, (size_t)(flen - 6u));
        t->tx_off = (uint16_t)(flen - 6u);
    }
    if (emit(t, f, flen) != ARKTCP_ERR_OK) {
        t->tx_off = 0u;
        return ARKTCP_ERR_WOULDBLOCK;
    }
    t->stats.ff_tx++;
    t->txbuf = data;
    t->txlen = len;
    t->seq = 1u;
    t->bs = 0u;
    t->bs_left = 0u;
    t->stmin_ms = 0u;
    t->wait_count = 0u;
    t->state = ARKTCP_ISOTP_WAIT_FC;
    t->deadline_ms = now_ms + ARKTCP_CFG_ISOTP_TIMEOUT_MS;
    return ARKTCP_ERR_OK;
}

static arktcp_err_t input_sf(arktcp_isotp_t *t, const uint8_t *data,
                             uint8_t len)
{
    uint16_t plen = (uint16_t)(data[0] & 0x0Fu);
    uint16_t off = 1u;

    if (plen == 0u) {
        /* CAN FD 扩展单帧：长度在第二字节 */
        if (t->is_fd == 0u || len < 2u) {
            t->stats.bad++;
            return ARKTCP_ERR_VAL;
        }
        plen = data[1];
        off = 2u;
    }
    if (plen == 0u || (uint16_t)(off + plen) > len) {
        t->stats.bad++;
        return ARKTCP_ERR_VAL;
    }
    if (plen > t->rxcap) {
        t->stats.overflows++;
        return ARKTCP_ERR_MEM;
    }
    memcpy(t->rxbuf, &data[off], (size_t)plen);
    t->rx_len = plen;
    t->rx_got = plen;
    t->stats.sf_rx++;
    deliver(t);
    return ARKTCP_ERR_OK;
}

static arktcp_err_t input_ff(arktcp_isotp_t *t, const uint8_t *data,
                             uint8_t len, uint32_t now_ms)
{
    uint32_t plen;
    uint16_t off;

    if (len < 2u) {
        t->stats.bad++;
        return ARKTCP_ERR_VAL;
    }
    plen = (uint32_t)(((uint16_t)(data[0] & 0x0Fu) << 8) | (uint16_t)data[1]);
    if (plen == 0u) {
        if (len < 6u) {
            t->stats.bad++;
            return ARKTCP_ERR_VAL;
        }
        plen = ((uint32_t)data[2] << 24) | ((uint32_t)data[3] << 16) |
               ((uint32_t)data[4] << 8) | (uint32_t)data[5];
        off = 6u;
    } else {
        off = 2u;
    }
    t->stats.ff_rx++;
    if (plen > (uint32_t)t->rxcap) {
        t->stats.overflows++;
        send_fc(t, ARKTCP_ISOTP_FS_OVFLW);
        return ARKTCP_ERR_MEM;
    }
    if (plen <= (uint32_t)(len - off)) {
        /* 首帧即装完：容忍并直接交付 */
        memcpy(t->rxbuf, &data[off], (size_t)plen);
        t->rx_len = (uint16_t)plen;
        t->rx_got = (uint16_t)plen;
        deliver(t);
        return ARKTCP_ERR_OK;
    }
    memcpy(t->rxbuf, &data[off], (size_t)(len - off));
    t->rx_len = (uint16_t)plen;
    t->rx_got = (uint16_t)(len - off);
    t->rx_seq = 1u;
    t->rx_block = 0u;
    t->state = ARKTCP_ISOTP_RX_CF;
    t->deadline_ms = now_ms + ARKTCP_CFG_ISOTP_TIMEOUT_MS;
    send_fc(t, ARKTCP_ISOTP_FS_CTS);
    return ARKTCP_ERR_OK;
}

static arktcp_err_t input_cf(arktcp_isotp_t *t, const uint8_t *data,
                             uint8_t len, uint32_t now_ms)
{
    uint8_t seq = (uint8_t)(data[0] & 0x0Fu);
    uint16_t n;
    uint16_t left;

    if (t->state != ARKTCP_ISOTP_RX_CF || len < 1u) {
        t->stats.bad++;
        return ARKTCP_ERR_VAL;
    }
    if (seq != t->rx_seq) {
        t->stats.seq_errors++;
        t->state = ARKTCP_ISOTP_IDLE;
        t->rx_got = 0u;
        t->rx_len = 0u;
        return ARKTCP_ERR_VAL;
    }
    left = (uint16_t)(t->rx_len - t->rx_got);
    n = (uint16_t)(len - 1u);
    if (n > left) {
        n = left;
    }
    memcpy(&t->rxbuf[t->rx_got], &data[1], (size_t)n);
    t->rx_got = (uint16_t)(t->rx_got + n);
    t->rx_seq = (uint8_t)((t->rx_seq + 1u) & 0x0Fu);
    t->rx_block = (uint8_t)(t->rx_block + 1u);
    t->stats.cf_rx++;
    t->deadline_ms = now_ms + ARKTCP_CFG_ISOTP_TIMEOUT_MS;
    if (t->rx_got >= t->rx_len) {
        deliver(t);
        return ARKTCP_ERR_OK;
    }
    if (t->rx_bs != 0u && t->rx_block >= t->rx_bs) {
        t->rx_block = 0u;
        send_fc(t, ARKTCP_ISOTP_FS_CTS);
    }
    return ARKTCP_ERR_OK;
}

static arktcp_err_t input_fc(arktcp_isotp_t *t, const uint8_t *data,
                             uint8_t len, uint32_t now_ms)
{
    uint8_t fs;

    if (len < 3u) {
        t->stats.bad++;
        return ARKTCP_ERR_VAL;
    }
    t->stats.fc_recv++;
    if (t->state != ARKTCP_ISOTP_WAIT_FC) {
        return ARKTCP_ERR_OK;   /* 迟到的流控帧：忽略 */
    }
    fs = (uint8_t)(data[0] & 0x0Fu);
    if (fs == ARKTCP_ISOTP_FS_CTS) {
        t->bs = data[1];
        t->bs_left = data[1];
        t->stmin_ms = stmin_to_ms(data[2]);
        t->wait_count = 0u;
        t->state = ARKTCP_ISOTP_TX_CF;
        t->next_ms = now_ms;
        tx_continue(t, now_ms);
        return ARKTCP_ERR_OK;
    }
    if (fs == ARKTCP_ISOTP_FS_WAIT) {
        t->wait_count = (uint8_t)(t->wait_count + 1u);
        if (t->wait_count > (uint8_t)ARKTCP_CFG_ISOTP_WAIT_MAX) {
            t->stats.timeouts++;
            arktcp_isotp_abort(t);
            return ARKTCP_ERR_TIMEOUT;
        }
        t->deadline_ms = now_ms + ARKTCP_CFG_ISOTP_TIMEOUT_MS;
        return ARKTCP_ERR_OK;
    }
    if (fs == ARKTCP_ISOTP_FS_OVFLW) {
        t->stats.overflows++;
        arktcp_isotp_abort(t);
        return ARKTCP_ERR_MEM;
    }
    t->stats.bad++;
    return ARKTCP_ERR_VAL;
}

arktcp_err_t arktcp_isotp_input(arktcp_isotp_t *t, const uint8_t *data,
                                uint8_t len, uint32_t now_ms)
{
    uint8_t flen;

    if (t == NULL || data == NULL || len == 0u) {
        return ARKTCP_ERR_VAL;
    }
    flen = frame_len(t);
    if (len > flen) {
        len = flen;   /* 驱动可能按 DLC 给出更大缓冲，多出的填充忽略 */
    }
    switch (data[0] >> 4) {
    case ARKTCP_ISOTP_PCI_SF:
        return input_sf(t, data, len);
    case ARKTCP_ISOTP_PCI_FF:
        return input_ff(t, data, len, now_ms);
    case ARKTCP_ISOTP_PCI_CF:
        return input_cf(t, data, len, now_ms);
    case ARKTCP_ISOTP_PCI_FC:
        return input_fc(t, data, len, now_ms);
    default:
        t->stats.bad++;
        return ARKTCP_ERR_VAL;
    }
}

void arktcp_isotp_tmr(arktcp_isotp_t *t, uint32_t now_ms)
{
    if (t == NULL) {
        return;
    }
    if (t->state == ARKTCP_ISOTP_WAIT_FC) {
        if ((int32_t)(now_ms - t->deadline_ms) >= 0) {
            t->stats.timeouts++;
            arktcp_isotp_abort(t);
        }
        return;
    }
    if (t->state == ARKTCP_ISOTP_RX_CF) {
        if ((int32_t)(now_ms - t->deadline_ms) >= 0) {
            t->stats.timeouts++;
            t->state = ARKTCP_ISOTP_IDLE;
            t->rx_got = 0u;
            t->rx_len = 0u;
            t->rx_block = 0u;
        }
        return;
    }
    if (t->state == ARKTCP_ISOTP_TX_CF) {
        tx_continue(t, now_ms);
    }
}

int arktcp_isotp_busy(const arktcp_isotp_t *t)
{
    return (t != NULL && t->state != ARKTCP_ISOTP_IDLE) ? 1 : 0;
}

void arktcp_isotp_abort(arktcp_isotp_t *t)
{
    if (t == NULL) {
        return;
    }
    t->state = ARKTCP_ISOTP_IDLE;
    t->txbuf = NULL;
    t->txlen = 0u;
    t->tx_off = 0u;
    t->rx_got = 0u;
    t->rx_len = 0u;
    t->rx_block = 0u;
}

const arktcp_isotp_stats_t *arktcp_isotp_get_stats(const arktcp_isotp_t *t)
{
    return (t != NULL) ? &t->stats : NULL;
}

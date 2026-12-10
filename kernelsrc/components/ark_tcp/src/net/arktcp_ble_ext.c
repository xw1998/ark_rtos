/**
* @file arktcp_ble_ext.c
* @brief BLE 5.0 扩展广播与周期广播（主机侧）：
*        - 扩展广播集参数/数据/扫描响应/使能（0x2036/0x2037/0x2038/0x2039）
*        - 扩展扫描（0x2041/0x2042）与 LE Extended Advertising Report（子事件 0x0D），
*          按 data_status 做跨事件分片重组；
*        - 周期广播（0x203E/0x203F/0x2040）与周期同步（0x2044/0x2045/0x2046），
*          含同步建立/丢失/数据报告（子事件 0x0E..0x10）。
*
* 约定：
*   - 命令参数长度受 HCI 单包 255 字节限制，广播数据按 251（扩展）/
*     252（周期）字节自动分片，operation 依次为 first/intermediate/last；
*   - 事件上报的数据可能分片（data_status=1），按 (sid, 地址) 归并，
*     溢出丢弃并计数，不阻塞后续上报。
*/
#include "arktcp_ble.h"
#include "arktcp_ble_priv.h"

#if ARKTCP_CFG_BLE && ARKTCP_CFG_BLE_EXT_ADV

#include <string.h>

#define BLE_EXT_REPORT_HDR  24u
#define BLE_EXT_FRAG_PREF   4u
#define BLE_PER_HDR         3u
#define BLE_ADV_HANDLE_MAX  16u

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void put_le24(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
}

/* ---------------------------------------------------------------- */
/* 广播数据分片发送                                                  */
/* ---------------------------------------------------------------- */

/**
* 发送广播数据命令，超过 HCI 命令长度上限时自动分片。
* has_frag_pref = 1 表示参数含 Fragment_Preference（扩展广播数据命令）。
*/
static arktcp_err_t send_data_cmd(arktcp_ble_t *ble, uint16_t opcode,
                                  uint8_t handle, int has_frag_pref,
                                  const uint8_t *data, uint16_t len)
{
    uint16_t off = 0u;
    uint16_t hdr = has_frag_pref ? BLE_EXT_FRAG_PREF : BLE_PER_HDR;
    uint16_t chunk = (uint16_t)(255u - hdr);

    if (data == NULL && len > 0u) {
        return ARKTCP_ERR_VAL;
    }
    do {
        uint8_t p[255];
        uint16_t n = (uint16_t)(len - off);
        uint8_t op;

        if (n > chunk) {
            n = chunk;
        }
        if (len == 0u || len <= chunk) {
            op = 0x03u;                     /* complete */
        } else if (off == 0u) {
            op = 0x01u;                     /* first */
        } else if ((uint16_t)(off + n) >= len) {
            op = 0x02u;                     /* last */
        } else {
            op = 0x00u;                     /* intermediate */
        }
        p[0] = handle;
        p[1] = op;
        if (has_frag_pref) {
            p[2] = 0x00u;                   /* controller 自选分片偏好 */
            p[3] = (uint8_t)n;
            if (n > 0u) {
                memcpy(p + 4, data + off, n);
            }
        } else {
            p[2] = (uint8_t)n;
            if (n > 0u) {
                memcpy(p + 3, data + off, n);
            }
        }
        {
            arktcp_err_t st = arktcp_ble_cmd_now(ble, opcode, p,
                                                 (uint8_t)(hdr + n));
            if (st != ARKTCP_ERR_OK) {
                return st;
            }
        }
        off = (uint16_t)(off + n);
    } while (off < len);

    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 扩展广播（广播方）                                                */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_ble_ext_adv_params(arktcp_ble_t *ble, uint8_t handle,
                                       uint16_t props, uint32_t interval_min,
                                       uint32_t interval_max,
                                       uint8_t primary_phy,
                                       uint8_t secondary_phy, uint8_t sid,
                                       uint8_t tx_power,
                                       uint8_t filter_policy)
{
    uint8_t p[25];

    if (ble == NULL || handle >= (uint8_t)BLE_ADV_HANDLE_MAX) {
        return ARKTCP_ERR_VAL;
    }
    if (interval_min < 0x000020u || interval_max < interval_min ||
        interval_min > 0xFFFFFFu || interval_max > 0xFFFFFFu) {
        return ARKTCP_ERR_VAL;
    }
    if (primary_phy == 0u || secondary_phy == 0u) {
        return ARKTCP_ERR_VAL;
    }
    memset(p, 0, sizeof(p));
    p[0] = handle;
    put_le16(p + 1, props);
    put_le24(p + 3, interval_min);
    put_le24(p + 6, interval_max);
    p[9] = 0x07u;                       /* 全部 3 个主广播信道 */
    p[10] = (uint8_t)ARKTCP_BLE_ADDR_PUBLIC;
    p[11] = (uint8_t)ARKTCP_BLE_ADDR_PUBLIC;
    /* p[12..17] 对端地址（定向广播时填）全 0 */
    p[18] = filter_policy;
    p[19] = tx_power;
    p[20] = primary_phy;
    p[21] = 0x00u;                      /* secondary_max_skip */
    p[22] = secondary_phy;
    p[23] = sid;
    p[24] = 0x00u;                      /* scan_req_notification 关闭 */
    return arktcp_ble_cmd_now(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_EXT_ADV_PARAMS,
                              p, 25u);
}

arktcp_err_t arktcp_ble_ext_adv_data(arktcp_ble_t *ble, uint8_t handle,
                                     const uint8_t *data, uint16_t len)
{
    if (ble == NULL || handle >= (uint8_t)BLE_ADV_HANDLE_MAX) {
        return ARKTCP_ERR_VAL;
    }
    if (len > (uint16_t)ARKTCP_CFG_BLE_EXT_ADV_MAX) {
        return ARKTCP_ERR_BUF;
    }
    return send_data_cmd(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_EXT_ADV_DATA,
                         handle, 1, data, len);
}

arktcp_err_t arktcp_ble_ext_scan_rsp(arktcp_ble_t *ble, uint8_t handle,
                                     const uint8_t *data, uint16_t len)
{
    if (ble == NULL || handle >= (uint8_t)BLE_ADV_HANDLE_MAX) {
        return ARKTCP_ERR_VAL;
    }
    if (len > (uint16_t)ARKTCP_CFG_BLE_EXT_ADV_MAX) {
        return ARKTCP_ERR_BUF;
    }
    return send_data_cmd(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_EXT_SCAN_RSP,
                         handle, 1, data, len);
}

arktcp_err_t arktcp_ble_ext_adv_enable(arktcp_ble_t *ble, uint8_t handle,
                                       int enable, uint16_t duration,
                                       uint8_t max_events)
{
    uint8_t p[6];

    if (ble == NULL || handle >= (uint8_t)BLE_ADV_HANDLE_MAX) {
        return ARKTCP_ERR_VAL;
    }
    p[0] = enable ? 0x01u : 0x00u;
    p[1] = enable ? 0x01u : 0x00u;      /* num_sets */
    p[2] = handle;
    put_le16(p + 3, duration);
    p[5] = max_events;
    {
        arktcp_err_t st = arktcp_ble_cmd_now(
            ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_EXT_ADV_ENABLE, p,
            (uint8_t)(enable ? 6u : 2u));
        if (st == ARKTCP_ERR_OK) {
            if (enable) {
                ble->ext_adv_on = (uint16_t)(ble->ext_adv_on |
                                             (uint16_t)(1u << handle));
                ble->advertising = 1u;
            } else {
                ble->ext_adv_on = (uint16_t)(ble->ext_adv_on &
                                             (uint16_t)~(1u << handle));
                if (ble->ext_adv_on == 0u) {
                    ble->advertising = 0u;
                }
            }
        }
        return st;
    }
}

arktcp_err_t arktcp_ble_ext_read_max_data(arktcp_ble_t *ble)
{
    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    return arktcp_ble_cmd(ble, (uint16_t)ARKTCP_BLE_OP_LE_READ_MAX_ADV_DATA,
                          NULL, 0u);
}

void arktcp_ble_ext_max_data_rsp(arktcp_ble_t *ble, const uint8_t *p,
                                 uint16_t len)
{
    if (len < 3u || p == NULL) {
        return;
    }
    if (p[0] != 0u) {
        ble->stats.dropped++;
        return;
    }
    ble->ext_max_data = get_le16(p + 1);
}

uint16_t arktcp_ble_ext_max_data(const arktcp_ble_t *ble)
{
    return (ble == NULL) ? 0u : ble->ext_max_data;
}

/* ---------------------------------------------------------------- */
/* 扩展扫描                                                          */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_ble_ext_scan_start(arktcp_ble_t *ble, int active,
                                       uint16_t interval, uint16_t window,
                                       uint8_t phy_mask)
{
    uint8_t p[16];
    uint16_t n = 0u;
    uint8_t phys[3];
    uint8_t i;

    if (ble == NULL || phy_mask == 0u || window == 0u || window > interval) {
        return ARKTCP_ERR_VAL;
    }
    phys[0] = (uint8_t)ARKTCP_BLE_PHY_1M;
    phys[1] = (uint8_t)ARKTCP_BLE_PHY_2M;
    phys[2] = (uint8_t)ARKTCP_BLE_PHY_CODED;

    p[0] = (uint8_t)ARKTCP_BLE_ADDR_PUBLIC;
    p[1] = 0x00u;
    p[2] = phy_mask;
    n = 3u;
    for (i = 0u; i < 3u; i++) {
        if ((phy_mask & phys[i]) == 0u) {
            continue;
        }
        p[n] = active ? 0x01u : 0x00u;
        put_le16(p + n + 1u, interval);
        put_le16(p + n + 3u, window);
        n = (uint16_t)(n + 5u);
    }
    {
        arktcp_err_t st = arktcp_ble_cmd_now(
            ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_EXT_SCAN_PARAMS, p,
            (uint8_t)n);
        if (st != ARKTCP_ERR_OK) {
            return st;
        }
    }
    memset(p, 0, 6u);
    p[0] = 0x01u;
    p[1] = 0x01u;                       /* 过滤重复报告 */
    /* duration = 0, period = 0：持续扫描 */
    {
        arktcp_err_t st = arktcp_ble_cmd_now(
            ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_EXT_SCAN_ENABLE, p, 6u);
        if (st == ARKTCP_ERR_OK) {
            ble->ext_scanning = 1u;
            ble->scanning = 1u;
            ble->scan_active = active ? 1u : 0u;
        }
        return st;
    }
}

arktcp_err_t arktcp_ble_ext_scan_stop(arktcp_ble_t *ble)
{
    uint8_t p[6];

    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(p, 0, sizeof(p));
    {
        arktcp_err_t st = arktcp_ble_cmd_now(
            ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_EXT_SCAN_ENABLE, p, 6u);
        if (st == ARKTCP_ERR_OK) {
            ble->ext_scanning = 0u;
            ble->scanning = 0u;
            ble->scan_active = 0u;
        }
        return st;
    }
}

void arktcp_ble_ext_scan_timeout(arktcp_ble_t *ble)
{
    ble->ext_scanning = 0u;
    ble->scanning = 0u;
    ble->scan_active = 0u;
}

/* ---------------------------------------------------------------- */
/* 周期广播（广播方）                                                */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_ble_per_adv_start(arktcp_ble_t *ble, uint8_t handle,
                                      uint16_t interval,
                                      const uint8_t *data, uint16_t len)
{
    uint8_t p[7];

    if (ble == NULL || handle >= (uint8_t)BLE_ADV_HANDLE_MAX) {
        return ARKTCP_ERR_VAL;
    }
    if (interval < 0x0006u) {
        return ARKTCP_ERR_VAL;
    }
    p[0] = handle;
    put_le16(p + 1, interval);
    put_le16(p + 3, interval);
    put_le16(p + 5, 0x0000u);           /* 不含 TxPower */
    {
        arktcp_err_t st = arktcp_ble_cmd_now(
            ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_PER_ADV_PARAMS, p, 7u);
        if (st != ARKTCP_ERR_OK) {
            return st;
        }
    }
    {
        arktcp_err_t st = send_data_cmd(
            ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_PER_ADV_DATA, handle, 0,
            data, len);
        if (st != ARKTCP_ERR_OK) {
            return st;
        }
    }
    p[0] = 0x01u;                       /* Enable */
    p[1] = handle;
    return arktcp_ble_cmd_now(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_PER_ADV_ENABLE,
                              p, 2u);
}

arktcp_err_t arktcp_ble_per_adv_stop(arktcp_ble_t *ble, uint8_t handle)
{
    uint8_t p[2];

    if (ble == NULL || handle >= (uint8_t)BLE_ADV_HANDLE_MAX) {
        return ARKTCP_ERR_VAL;
    }
    p[0] = 0x00u;                       /* Disable */
    p[1] = handle;
    return arktcp_ble_cmd_now(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_PER_ADV_ENABLE,
                              p, 2u);
}

/* ---------------------------------------------------------------- */
/* 周期广播同步（观察方）                                            */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_ble_per_adv_sync(arktcp_ble_t *ble, uint8_t sid,
                                     const uint8_t addr[ARKTCP_BLE_ADDR_LEN],
                                     uint8_t addr_type, uint16_t skip,
                                     uint16_t timeout)
{
    uint8_t p[14];

    if (ble == NULL || addr == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (timeout < 0x000Au || timeout > 0x4000u) {
        return ARKTCP_ERR_VAL;
    }
    memset(p, 0, sizeof(p));
    p[0] = 0x00u;                        /* filter_policy: 按地址 */
    p[1] = sid;
    p[2] = addr_type;
    memcpy(p + 3, addr, ARKTCP_BLE_ADDR_LEN);
    put_le16(p + 9, skip);
    put_le16(p + 11, timeout);
    p[13] = 0x00u;                       /* cte_type: 不采样 */
    return arktcp_ble_cmd(ble, (uint16_t)ARKTCP_BLE_OP_LE_PER_ADV_CREATE_SYNC,
                          p, 14u);
}

arktcp_err_t arktcp_ble_per_adv_sync_cancel(arktcp_ble_t *ble)
{
    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    return arktcp_ble_cmd_now(
        ble, (uint16_t)ARKTCP_BLE_OP_LE_PER_ADV_SYNC_CANCEL, NULL, 0u);
}

arktcp_err_t arktcp_ble_per_adv_sync_terminate(arktcp_ble_t *ble,
                                               uint16_t sync_handle)
{
    uint8_t p[2];

    if (ble == NULL || sync_handle == 0u) {
        return ARKTCP_ERR_VAL;
    }
    put_le16(p, sync_handle);
    {
        arktcp_err_t st = arktcp_ble_cmd_now(
            ble, (uint16_t)ARKTCP_BLE_OP_LE_PER_ADV_TERM_SYNC, p, 2u);
        if (st == ARKTCP_ERR_OK && ble->per_handle == sync_handle) {
            ble->per_handle = 0u;
            ble->per_len = 0u;
            ble->per_rx_status = 0u;
        }
        return st;
    }
}

uint16_t arktcp_ble_per_adv_sync_handle(const arktcp_ble_t *ble)
{
    return (ble == NULL) ? 0u : ble->per_handle;
}

/* ---------------------------------------------------------------- */
/* 事件解析                                                          */
/* ---------------------------------------------------------------- */

/** 扩展广播报告写入扫描缓存并回调。 */
static void ext_deliver(arktcp_ble_t *ble, const uint8_t *q, uint16_t et,
                        const uint8_t *data, uint16_t dlen)
{
    arktcp_ble_adv_report_t tmp;
    arktcp_ble_adv_report_t *r;

    if ((int)ARKTCP_CFG_BLE_SCAN_MAX > 0) {
        uint8_t idx;
        if (ble->scan_count < (uint8_t)ARKTCP_CFG_BLE_SCAN_MAX) {
            idx = ble->scan_count++;
        } else {
            idx = (uint8_t)(ARKTCP_CFG_BLE_SCAN_MAX - 1u);
        }
        r = &ble->scan[idx];
    } else {
        r = &tmp;
    }
    memset(r, 0, sizeof(*r));
    r->event_props = et;
    r->addr_type = q[2];
    memcpy(r->addr, q + 3, ARKTCP_BLE_ADDR_LEN);
    r->sid = q[11];
    r->rssi = (int8_t)q[13];
    r->per_adv_interval = get_le16(q + 14);
    r->data_status = (uint8_t)((et >> 5) & 0x3u);
    r->ext = 1u;
    if ((et & (uint16_t)ARKTCP_BLE_EADV_CONNECTABLE) != 0u) {
        r->adv_type = (uint8_t)ARKTCP_BLE_ADV_IND;
    } else if ((et & (uint16_t)ARKTCP_BLE_EADV_SCANNABLE) != 0u) {
        r->adv_type = (uint8_t)ARKTCP_BLE_ADV_SCAN_IND;
    } else {
        r->adv_type = (uint8_t)ARKTCP_BLE_ADV_NONCONN_IND;
    }
    arktcp_ble_parse_adv_data(data, dlen, r);
    ble->stats.ext_adv_reports++;
    if (ble->cb.on_ext_adv != NULL) {
        ble->cb.on_ext_adv(ble->cb_arg, r, data, dlen);
    } else if (ble->cb.on_adv != NULL) {
        ble->cb.on_adv(ble->cb_arg, r);
    }
}

/** 判断分片是否来自同一广播源。 */
static int ext_same_src(const arktcp_ble_t *ble, const uint8_t *q)
{
    return ble->ext_rx_len > 0u &&
           ble->ext_rx_sid == q[11] &&
           ble->ext_rx_addr_type == q[2] &&
           memcmp(ble->ext_rx_addr, q + 3, ARKTCP_BLE_ADDR_LEN) == 0;
}

void arktcp_ble_ext_adv_report(arktcp_ble_t *ble, const uint8_t *p,
                               uint16_t len)
{
    uint8_t num, i;
    uint16_t off = 1u;

    if (ble == NULL || p == NULL || len < 1u) {
        return;
    }
    num = p[0];
    for (i = 0u; i < num; i++) {
        const uint8_t *q;
        uint16_t et;
        uint8_t status, dlen;

        if ((uint16_t)(off + BLE_EXT_REPORT_HDR) > len) {
            return;
        }
        q = p + off;
        dlen = q[23];
        if ((uint32_t)off + (uint32_t)BLE_EXT_REPORT_HDR + dlen > len) {
            return;
        }
        et = get_le16(q);
        status = (uint8_t)((et >> 5) & 0x3u);

        if (status == (uint8_t)ARKTCP_BLE_EADV_DATA_COMPLETE) {
            if (ble->ext_rx_len > 0u && ext_same_src(ble, q)) {
                /* 最后一片：拼到已缓存的分片后整体交付 */
                if ((uint32_t)ble->ext_rx_len + dlen <=
                    (uint32_t)ARKTCP_CFG_BLE_EXT_ADV_MAX) {
                    memcpy(ble->ext_rx_buf + ble->ext_rx_len,
                           q + BLE_EXT_REPORT_HDR, dlen);
                    ble->ext_rx_len = (uint16_t)(ble->ext_rx_len + dlen);
                    ext_deliver(ble, q, et, ble->ext_rx_buf,
                                ble->ext_rx_len);
                } else {
                    ble->stats.dropped++;
                }
            } else {
                ext_deliver(ble, q, et, q + BLE_EXT_REPORT_HDR, dlen);
            }
            ble->ext_rx_len = 0u;
            ble->ext_rx_status = 0u;
        } else if (status == (uint8_t)ARKTCP_BLE_EADV_DATA_INCOMPLETE) {
            if (!ext_same_src(ble, q)) {
                ble->ext_rx_len = 0u;
                ble->ext_rx_sid = q[11];
                ble->ext_rx_addr_type = q[2];
                memcpy(ble->ext_rx_addr, q + 3, ARKTCP_BLE_ADDR_LEN);
            }
            if ((uint32_t)ble->ext_rx_len + dlen >
                (uint32_t)ARKTCP_CFG_BLE_EXT_ADV_MAX) {
                ble->stats.dropped++;
                ble->ext_rx_len = 0u;
            } else {
                memcpy(ble->ext_rx_buf + ble->ext_rx_len,
                       q + BLE_EXT_REPORT_HDR, dlen);
                ble->ext_rx_len = (uint16_t)(ble->ext_rx_len + dlen);
            }
            ble->ext_rx_status = status;
        } else {
            /* 截断/保留状态：丢弃不完整数据，不影响后续报告 */
            ble->stats.dropped++;
            ble->ext_rx_len = 0u;
            ble->ext_rx_status = 0u;
        }
        off = (uint16_t)(off + BLE_EXT_REPORT_HDR + dlen);
    }
}

void arktcp_ble_per_adv_sync_established(arktcp_ble_t *ble, const uint8_t *p,
                                         uint16_t len)
{
    uint8_t status;

    if (ble == NULL || p == NULL || len < 15u) {
        return;
    }
    status = p[0];
    if (status != 0u) {
        ble->stats.dropped++;
        if (ble->cb.on_per_adv_sync != NULL) {
            ble->cb.on_per_adv_sync(ble->cb_arg, 0u,
                                    (uint8_t)ARKTCP_BLE_PER_SYNC_LOST);
        }
        return;
    }
    ble->per_handle = get_le16(p + 1);
    ble->per_len = 0u;
    ble->per_rx_status = 0u;
    if (ble->cb.on_per_adv_sync != NULL) {
        ble->cb.on_per_adv_sync(ble->cb_arg, ble->per_handle,
                                (uint8_t)ARKTCP_BLE_PER_SYNC_OK);
    }
}

void arktcp_ble_per_adv_report(arktcp_ble_t *ble, const uint8_t *p,
                               uint16_t len)
{
    uint16_t handle;
    uint8_t status, dlen;
    int8_t rssi;

    if (ble == NULL || p == NULL || len < 7u) {
        return;
    }
    handle = get_le16(p);
    rssi = (int8_t)p[3];
    status = p[5];
    dlen = p[6];
    if ((uint16_t)(7u + dlen) > len) {
        return;
    }
    if (status == (uint8_t)ARKTCP_BLE_EADV_DATA_COMPLETE) {
        if (ble->per_len > 0u &&
            (uint32_t)ble->per_len + dlen <=
                (uint32_t)ARKTCP_CFG_BLE_PER_ADV_MAX) {
            memcpy(ble->per_buf + ble->per_len, p + 7, dlen);
            ble->per_len = (uint16_t)(ble->per_len + dlen);
            ble->stats.per_adv_reports++;
            if (ble->cb.on_per_adv != NULL) {
                ble->cb.on_per_adv(ble->cb_arg, handle, rssi, ble->per_buf,
                                   ble->per_len);
            }
        } else {
            ble->stats.per_adv_reports++;
            if (ble->cb.on_per_adv != NULL) {
                ble->cb.on_per_adv(ble->cb_arg, handle, rssi, p + 7, dlen);
            }
        }
        ble->per_len = 0u;
        ble->per_rx_status = 0u;
    } else if (status == (uint8_t)ARKTCP_BLE_EADV_DATA_INCOMPLETE) {
        if ((uint32_t)ble->per_len + dlen >
            (uint32_t)ARKTCP_CFG_BLE_PER_ADV_MAX) {
            ble->stats.dropped++;
            ble->per_len = 0u;
        } else {
            memcpy(ble->per_buf + ble->per_len, p + 7, dlen);
            ble->per_len = (uint16_t)(ble->per_len + dlen);
        }
        ble->per_rx_status = status;
    } else {
        ble->stats.dropped++;
        ble->per_len = 0u;
        ble->per_rx_status = 0u;
    }
}

void arktcp_ble_per_adv_lost(arktcp_ble_t *ble, const uint8_t *p,
                             uint16_t len)
{
    uint16_t handle;

    if (ble == NULL || p == NULL || len < 2u) {
        return;
    }
    handle = get_le16(p);
    if (ble->per_handle == handle) {
        ble->per_handle = 0u;
        ble->per_len = 0u;
        ble->per_rx_status = 0u;
    }
    if (ble->cb.on_per_adv_sync != NULL) {
        ble->cb.on_per_adv_sync(ble->cb_arg, handle,
                                (uint8_t)ARKTCP_BLE_PER_SYNC_LOST);
    }
}

void arktcp_ble_ext_adv_terminated(arktcp_ble_t *ble, const uint8_t *p,
                                   uint16_t len)
{
    uint8_t handle;

    if (ble == NULL || p == NULL || len < 1u) {
        return;
    }
    handle = p[0];
    if (handle < (uint8_t)BLE_ADV_HANDLE_MAX) {
        ble->ext_adv_on = (uint16_t)(ble->ext_adv_on &
                                     (uint16_t)~(1u << handle));
        if (ble->ext_adv_on == 0u) {
            ble->advertising = 0u;
        }
    }
}

#else

typedef int arktcp_ble_ext_unused_t;

#endif

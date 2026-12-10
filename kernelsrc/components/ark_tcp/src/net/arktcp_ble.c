/**
* @file arktcp_ble.c
* @brief BLE 主机协议栈子集实现：HCI(H4) 传输与初始化、GAP 广播/扫描/连接、
*        L2CAP(ATT 固定通道)、ATT/GATT 服务端与客户端。
*
* 设计要点：
*   - 控制器由驱动注入：`tx` 收完整 H4 包，接收侧把完整 H4 包交给
*     `arktcp_ble_rx()`；协议栈自身不拥有传输层；
*   - 静态内存、无任务、无 malloc：初始化是一次「命令-完成」串行握手，
*     其余 GAP 命令直接连发，由 `arktcp_ble_tmr()` 负责初始化超时重发；
*   - ACL 按 PB 位重组（起始包 0b10/0b00，续包 0b01），按 L2CAP 长度判完整；
*   - 不含 SMP/链路层加密与控制器固件，配对由外部组件完成。
*/
#include "arktcp_priv.h"
#include "arktcp_ble.h"
#include "arktcp_ble_priv.h"

#include <string.h>

#if ARKTCP_CFG_BLE

#define BLE_L2CAP_HDR 4u
#define BLE_ACL_HDR   4u
#define BLE_PB_START  0x2u
#define BLE_PB_CONT   0x1u
#define BLE_HANDLE_MASK 0x0FFFu

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static arktcp_ble_conn_t *conn_alloc(arktcp_ble_t *ble)
{
    uint16_t i;
    for (i = 0u; i < (uint16_t)ARKTCP_CFG_BLE_CONN_MAX; i++) {
        if (!ble->conns[i].used) {
            memset(&ble->conns[i], 0, sizeof(ble->conns[i]));
            ble->conns[i].used = 1u;
            ble->conns[i].mtu = ble->mtu;
            return &ble->conns[i];
        }
    }
    return NULL;
}

arktcp_ble_conn_t *arktcp_ble_conn_by_handle(arktcp_ble_t *ble, uint16_t handle)
{
    uint16_t i;
    if (ble == NULL) {
        return NULL;
    }
    for (i = 0u; i < (uint16_t)ARKTCP_CFG_BLE_CONN_MAX; i++) {
        if (ble->conns[i].used && ble->conns[i].handle == handle) {
            return &ble->conns[i];
        }
    }
    return NULL;
}

/* ---------------------------------------------------------------- */
/* 帧构造工具                                                        */
/* ---------------------------------------------------------------- */

int arktcp_ble_build_cmd(uint8_t *out, uint16_t cap, uint16_t opcode,
                         const uint8_t *params, uint8_t plen)
{
    if (out == NULL || cap < (uint16_t)(4u + plen)) {
        return (int)ARKTCP_ERR_VAL;
    }
    if (params == NULL && plen > 0u) {
        return (int)ARKTCP_ERR_VAL;
    }
    out[0] = (uint8_t)ARKTCP_BLE_H4_CMD;
    put_le16(out + 1, opcode);
    out[3] = plen;
    if (plen > 0u) {
        memcpy(out + 4, params, plen);
    }
    return (int)(4u + plen);
}

int arktcp_ble_build_att(uint8_t *out, uint16_t cap, uint8_t opcode,
                         const uint8_t *params, uint16_t plen)
{
    uint16_t total = (uint16_t)(BLE_L2CAP_HDR + 1u + plen);
    if (out == NULL || cap < total) {
        return (int)ARKTCP_ERR_VAL;
    }
    if (params == NULL && plen > 0u) {
        return (int)ARKTCP_ERR_VAL;
    }
    put_le16(out, (uint16_t)(1u + plen));
    put_le16(out + 2, (uint16_t)ARKTCP_BLE_CID_ATT);
    out[4] = opcode;
    if (plen > 0u) {
        memcpy(out + 5, params, plen);
    }
    return (int)total;
}

void arktcp_ble_parse_adv_data(const uint8_t *data, uint16_t len,
                               arktcp_ble_adv_report_t *out)
{
    uint16_t i = 0u;

    if (out == NULL) {
        return;
    }
    out->name_len = 0u;
    out->name[0] = '\0';
    out->uuid16 = 0u;
    out->has_uuid = 0u;
    if (data == NULL) {
        return;
    }
    while ((uint16_t)(i + 2u) <= (uint16_t)len) {
        uint8_t ad_len = data[i];
        uint8_t type;
        const uint8_t *body;
        uint8_t body_len;

        if (ad_len == 0u || (uint16_t)(i + 1u + ad_len) > (uint16_t)len) {
            break;
        }
        type = data[i + 1u];
        body = data + i + 2u;
        body_len = (uint8_t)(ad_len - 1u);

        if (type == ARKTCP_BLE_AD_NAME_FULL || type == ARKTCP_BLE_AD_NAME_SHORT) {
            uint8_t n = body_len;
            if (n > (uint8_t)ARKTCP_BLE_NAME_MAX) {
                n = (uint8_t)ARKTCP_BLE_NAME_MAX;
            }
            memcpy(out->name, body, n);
            out->name[n] = '\0';
            out->name_len = n;
        } else if ((type == ARKTCP_BLE_AD_UUID16_ALL ||
                    type == ARKTCP_BLE_AD_UUID16_PART) &&
                   body_len >= 2u && !out->has_uuid) {
            out->uuid16 = get_le16(body);
            out->has_uuid = 1u;
        }
        i = (uint16_t)(i + 1u + ad_len);
    }
}

int arktcp_ble_build_adv_data(uint8_t *out, uint16_t cap, const char *name,
                              uint16_t uuid16, int connectable)
{
    uint16_t n = 0u;

    if (out == NULL || cap < 3u) {
        return (int)ARKTCP_ERR_VAL;
    }
    out[0] = 2u;
    out[1] = (uint8_t)ARKTCP_BLE_AD_FLAGS;
    out[2] = connectable ? 0x06u : 0x04u;
    n = 3u;

    if (name != NULL && name[0] != '\0') {
        uint16_t l = (uint16_t)strlen(name);
        uint16_t avail;
        if (n + 2u >= ARKTCP_BLE_ADV_DATA_MAX) {
            avail = 0u;
        } else {
            avail = (uint16_t)(ARKTCP_BLE_ADV_DATA_MAX - n - 2u);
        }
        if (l > avail) {
            l = avail;
        }
        if (l > 0u) {
            out[n] = (uint8_t)(l + 1u);
            out[n + 1u] = (uint8_t)ARKTCP_BLE_AD_NAME_FULL;
            memcpy(out + n + 2u, name, l);
            n = (uint16_t)(n + 2u + l);
        }
    }

    if (uuid16 != 0u && (uint16_t)(n + 4u) <= ARKTCP_BLE_ADV_DATA_MAX) {
        out[n] = 3u;
        out[n + 1u] = (uint8_t)ARKTCP_BLE_AD_UUID16_ALL;
        put_le16(out + n + 2u, uuid16);
        n = (uint16_t)(n + 4u);
    }
    return (int)n;
}

/* ---------------------------------------------------------------- */
/* HCI 发送                                                          */
/* ---------------------------------------------------------------- */

static arktcp_err_t cmd_emit(arktcp_ble_t *ble, uint16_t opcode,
                             const uint8_t *params, uint8_t plen)
{
    int n;
    arktcp_err_t st;

    if (ble == NULL || ble->drv == NULL || ble->drv->tx == NULL) {
        return ARKTCP_ERR_IF;
    }
    n = arktcp_ble_build_cmd(ble->txbuf, (uint16_t)sizeof(ble->txbuf), opcode,
                             params, plen);
    if (n < 0) {
        return (arktcp_err_t)n;
    }
    ble->tx_len = (uint16_t)n;
    st = ble->drv->tx(ble->drv_arg, ble->txbuf, ble->tx_len);
    if (st == ARKTCP_ERR_OK) {
        ble->stats.cmds++;
    }
    return st;
}

static arktcp_err_t cmd_await(arktcp_ble_t *ble, uint16_t opcode,
                              const uint8_t *params, uint8_t plen)
{
    arktcp_err_t st = cmd_emit(ble, opcode, params, plen);
    if (st == ARKTCP_ERR_OK) {
        ble->tx_opcode = opcode;
        ble->tx_await = 1u;
        ble->deadline_ms = ble->now_ms + ARKTCP_CFG_BLE_TIMEOUT_MS;
    }
    return st;
}

arktcp_err_t arktcp_ble_cmd(arktcp_ble_t *ble, uint16_t opcode,
                            const uint8_t *params, uint8_t plen)
{
    return cmd_await(ble, opcode, params, plen);
}

#if ARKTCP_CFG_BLE_EXT_ADV
arktcp_err_t arktcp_ble_cmd_now(arktcp_ble_t *ble, uint16_t opcode,
                                const uint8_t *params, uint8_t plen)
{
    return cmd_emit(ble, opcode, params, plen);
}
#endif

/* ---------------------------------------------------------------- */
/* ACL 发送（L2CAP 分段）                                            */
/* ---------------------------------------------------------------- */

static arktcp_err_t send_acl_cid(arktcp_ble_t *ble, uint16_t handle,
                                 uint16_t cid, const uint8_t *data,
                                 uint16_t len)
{
    uint16_t off = 0u;
    uint16_t chunk;
    int first = 1;
    arktcp_err_t st = ARKTCP_ERR_OK;

    if (ble == NULL || ble->drv == NULL || ble->drv->tx == NULL) {
        return ARKTCP_ERR_IF;
    }
    if (data == NULL && len > 0u) {
        return ARKTCP_ERR_VAL;
    }
    if ((uint32_t)len + BLE_L2CAP_HDR > 0xFFFFu) {
        return ARKTCP_ERR_VAL;
    }

    chunk = (uint16_t)((ble->acl_mtu > BLE_ACL_HDR)
                       ? (ble->acl_mtu - BLE_ACL_HDR) : 27u);
    if (chunk == 0u) {
        chunk = 27u;
    }
    if (chunk > (uint16_t)(sizeof(ble->txbuf) - BLE_ACL_HDR)) {
        chunk = (uint16_t)(sizeof(ble->txbuf) - BLE_ACL_HDR);
    }

    do {
        uint16_t n = (uint16_t)(len - off);
        if (n > chunk) {
            n = chunk;
        }
        ble->txbuf[0] = (uint8_t)ARKTCP_BLE_H4_ACL;
        put_le16(ble->txbuf + 1,
                 (uint16_t)((handle & BLE_HANDLE_MASK) |
                            (uint16_t)((first ? BLE_PB_START : BLE_PB_CONT) << 12)));
        if (first) {
            put_le16(ble->txbuf + 3, (uint16_t)(BLE_L2CAP_HDR + n));
            put_le16(ble->txbuf + 5, (uint16_t)len);
            put_le16(ble->txbuf + 7, cid);
            if (n > 0u) {
                memcpy(ble->txbuf + 9, data, n);
            }
            ble->tx_len = (uint16_t)(1u + BLE_ACL_HDR + BLE_L2CAP_HDR + n);
        } else {
            put_le16(ble->txbuf + 3, n);
            if (n > 0u) {
                memcpy(ble->txbuf + 5, data + off, n);
            }
            ble->tx_len = (uint16_t)(1u + BLE_ACL_HDR + n);
        }
        st = ble->drv->tx(ble->drv_arg, ble->txbuf, ble->tx_len);
        if (st != ARKTCP_ERR_OK) {
            return st;
        }
        ble->stats.acl_out++;
        off = (uint16_t)(off + n);
        first = 0;
    } while (off < len);

    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_ble_l2cap_send(arktcp_ble_t *ble, uint16_t handle,
                                   uint16_t cid, const uint8_t *data,
                                   uint16_t len)
{
    return send_acl_cid(ble, handle, cid, data, len);
}

static arktcp_err_t send_att(arktcp_ble_t *ble, uint16_t handle,
                             uint8_t opcode, const uint8_t *params,
                             uint16_t plen)
{
    uint8_t buf[ARKTCP_CFG_BLE_ACL_MAX];
    int n;

    if ((uint32_t)plen + 1u > sizeof(buf)) {
        return ARKTCP_ERR_BUF;
    }
    n = arktcp_ble_build_att(buf, (uint16_t)sizeof(buf), opcode, params, plen);
    if (n < 0) {
        return (arktcp_err_t)n;
    }
    return send_acl_cid(ble, handle, (uint16_t)ARKTCP_BLE_CID_ATT, buf + BLE_L2CAP_HDR,
                        (uint16_t)(n - (int)BLE_L2CAP_HDR));
}

/* ---------------------------------------------------------------- */
/* 生命周期                                                          */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_ble_init(arktcp_ble_t *ble,
                             const arktcp_ble_driver_t *drv, void *drv_arg,
                             const arktcp_ble_cb_t *cb, void *cb_arg)
{
    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(ble, 0, sizeof(*ble));
    ble->drv = drv;
    ble->drv_arg = drv_arg;
    if (cb != NULL) {
        ble->cb = *cb;
    }
    ble->cb_arg = cb_arg;
    ble->mtu = (uint16_t)ARKTCP_CFG_BLE_MTU;
    ble->state = (uint8_t)ARKTCP_BLE_STATE_IDLE;
    return ARKTCP_ERR_OK;
}

void arktcp_ble_set_cb(arktcp_ble_t *ble, const arktcp_ble_cb_t *cb,
                       void *cb_arg)
{
    if (ble == NULL) {
        return;
    }
    if (cb != NULL) {
        ble->cb = *cb;
    } else {
        memset(&ble->cb, 0, sizeof(ble->cb));
    }
    ble->cb_arg = cb_arg;
}

void arktcp_ble_set_addr(arktcp_ble_t *ble, const uint8_t addr[6],
                         uint8_t addr_type)
{
    if (ble == NULL || addr == NULL) {
        return;
    }
    memcpy(ble->local_addr, addr, ARKTCP_BLE_ADDR_LEN);
    ble->local_addr_type = addr_type;
}

static void set_state(arktcp_ble_t *ble, uint8_t state)
{
    if (ble->state != state) {
        ble->state = state;
        if (ble->cb.on_state != NULL) {
            ble->cb.on_state(ble->cb_arg, state);
        }
    }
}

static arktcp_err_t send_init_step(arktcp_ble_t *ble)
{
    uint8_t p[8];
    uint16_t i;

    for (i = 0u; i < 8u; i++) {
        p[i] = 0xFFu;
    }

    switch (ble->init_step) {
    case 0u:
        return cmd_await(ble, (uint16_t)ARKTCP_BLE_OP_RESET, NULL, 0u);
    case 1u:
        return cmd_await(ble, (uint16_t)ARKTCP_BLE_OP_SET_EVENT_MASK, p, 8u);
    case 2u:
        return cmd_await(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_EVENT_MASK, p, 8u);
    case 3u:
        return cmd_await(ble, (uint16_t)ARKTCP_BLE_OP_READ_BUF_SIZE, NULL, 0u);
    case 4u:
        return cmd_await(ble, (uint16_t)ARKTCP_BLE_OP_LE_READ_BUF_SIZE, NULL, 0u);
    default:
        ble->init_step = 5u;
        set_state(ble, (uint8_t)ARKTCP_BLE_STATE_READY);
        return ARKTCP_ERR_OK;
    }
}

arktcp_err_t arktcp_ble_start(arktcp_ble_t *ble, uint32_t now_ms)
{
    if (ble == NULL || ble->drv == NULL || ble->drv->tx == NULL) {
        return ARKTCP_ERR_IF;
    }
    ble->now_ms = now_ms;
    ble->init_step = 0u;
    ble->retries = 0u;
    ble->tx_await = 0u;
    ble->advertising = 0u;
    ble->scanning = 0u;
    set_state(ble, (uint8_t)ARKTCP_BLE_STATE_RESET);
    return send_init_step(ble);
}

uint8_t arktcp_ble_state(const arktcp_ble_t *ble)
{
    return (ble == NULL) ? (uint8_t)ARKTCP_BLE_STATE_IDLE : ble->state;
}

const char *arktcp_ble_state_str(uint8_t state)
{
    switch (state) {
    case ARKTCP_BLE_STATE_IDLE:   return "idle";
    case ARKTCP_BLE_STATE_RESET:  return "reset";
    case ARKTCP_BLE_STATE_INIT:   return "init";
    case ARKTCP_BLE_STATE_READY:  return "ready";
    case ARKTCP_BLE_STATE_FAILED: return "failed";
    default:                      return "?";
    }
}

const arktcp_ble_stats_t *arktcp_ble_get_stats(const arktcp_ble_t *ble)
{
    return (ble == NULL) ? NULL : &ble->stats;
}

/* ---------------------------------------------------------------- */
/* 事件分发                                                          */
/* ---------------------------------------------------------------- */

static void on_cmd_complete(arktcp_ble_t *ble, uint16_t opcode,
                            const uint8_t *rp, uint16_t rlen)
{
    if (!ble->tx_await || opcode != ble->tx_opcode) {
        return;
    }
    ble->tx_await = 0u;
    ble->retries = 0u;

#if ARKTCP_CFG_BLE_EXT_ADV
    if (opcode == (uint16_t)ARKTCP_BLE_OP_LE_READ_MAX_ADV_DATA) {
        arktcp_ble_ext_max_data_rsp(ble, rp, rlen);
        if (ble->state == ARKTCP_BLE_STATE_READY) {
            return;
        }
    }
#endif

    if (ble->state == ARKTCP_BLE_STATE_RESET ||
        ble->state == ARKTCP_BLE_STATE_INIT) {
        uint8_t status = (rlen > 0u) ? rp[0] : 0u;

        if (status != 0u) {
            ble->stats.dropped++;
            set_state(ble, (uint8_t)ARKTCP_BLE_STATE_FAILED);
            return;
        }
        if (ble->init_step == 3u && rlen >= 6u) {
            ble->acl_mtu = get_le16(rp + 1);
            ble->acl_pkts = get_le16(rp + 4);
        } else if (ble->init_step == 4u && rlen >= 4u) {
            uint16_t le_mtu = get_le16(rp + 1);
            if (le_mtu > 0u && (ble->acl_mtu == 0u || le_mtu < ble->acl_mtu)) {
                ble->acl_mtu = le_mtu;
            }
            if (ble->acl_pkts == 0u) {
                ble->acl_pkts = rp[3];
            }
        }
        ble->init_step++;
        if (ble->state == ARKTCP_BLE_STATE_RESET) {
            set_state(ble, (uint8_t)ARKTCP_BLE_STATE_INIT);
        }
        (void)send_init_step(ble);
    }
}

static void on_cmd_status(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    uint8_t status;
    uint16_t opcode;

    if (len < 4u) {
        return;
    }
    status = p[0];
    opcode = get_le16(p + 2);

    if (status != 0u) {
        if (ble->tx_await && opcode == ble->tx_opcode) {
            ble->tx_await = 0u;
        }
        ble->stats.dropped++;
        if (ble->state == ARKTCP_BLE_STATE_RESET ||
            ble->state == ARKTCP_BLE_STATE_INIT) {
            set_state(ble, (uint8_t)ARKTCP_BLE_STATE_FAILED);
        }
        return;
    }
    if (ble->tx_await && opcode == ble->tx_opcode) {
        /* 命令已接受但未立即完成（如 LE Create Connection）。 */
        ble->tx_await = 0u;
        ble->retries = 0u;
    }
}

static void on_disconn(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    uint16_t handle;
    uint8_t reason;
    arktcp_ble_conn_t *c;

    if (len < 4u) {
        return;
    }
    handle = get_le16(p + 1);
    reason = p[3];
    c = arktcp_ble_conn_by_handle(ble, handle);
    if (c != NULL) {
        memset(c, 0, sizeof(*c));
    }
#if ARKTCP_CFG_BLE_SMP
    arktcp_ble_smp_link_lost(ble, handle);
#endif
    ble->stats.disconnects++;
    if (ble->cb.on_disconn != NULL) {
        ble->cb.on_disconn(ble->cb_arg, handle, reason);
    }
}

static void on_adv_report(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    uint8_t num;
    uint16_t off = 1u;

    if (len < 1u) {
        return;
    }
    num = p[0];
    while (num-- > 0u) {
        uint8_t dlen;
        arktcp_ble_adv_report_t *r;
        uint8_t idx;

        if ((uint16_t)(off + 9u) > len) {
            return;
        }
        dlen = p[off + 8u];
        if ((uint16_t)(off + 9u + dlen + 1u) > len) {
            return;
        }
        if (ble->scan_count < (uint8_t)ARKTCP_CFG_BLE_SCAN_MAX) {
            idx = ble->scan_count++;
        } else {
            idx = (uint8_t)(ARKTCP_CFG_BLE_SCAN_MAX - 1u);
        }
        r = &ble->scan[idx];
        memset(r, 0, sizeof(*r));
        r->adv_type = p[off];
        r->addr_type = p[off + 1u];
        memcpy(r->addr, p + off + 2u, ARKTCP_BLE_ADDR_LEN);
        arktcp_ble_parse_adv_data(p + off + 9u, dlen, r);
        r->rssi = (int8_t)p[off + 9u + dlen];
        ble->stats.scan_reports++;
        if (ble->cb.on_adv != NULL) {
            ble->cb.on_adv(ble->cb_arg, r);
        }
        off = (uint16_t)(off + 9u + dlen + 1u);
    }
}

static void on_conn_complete(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    uint8_t status;
    uint16_t handle;
    arktcp_ble_conn_t *c;

    if (len < 18u) {
        return;
    }
    status = p[0];
    if (status != 0u) {
        ble->stats.dropped++;
        return;
    }
    handle = get_le16(p + 1);
    c = conn_alloc(ble);
    if (c == NULL) {
        ble->stats.dropped++;
        return;
    }
    c->handle = handle;
    c->addr_type = p[4];
    memcpy(c->addr, p + 5, ARKTCP_BLE_ADDR_LEN);
    c->master = (uint8_t)((p[3] == 0u) ? 1u : 0u);
    ble->stats.connects++;
    if (ble->cb.on_conn != NULL) {
        ble->cb.on_conn(ble->cb_arg, c);
    }
}

static void on_le_meta(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    if (len < 1u) {
        return;
    }
    switch (p[0]) {
    case ARKTCP_BLE_LE_CONN_COMPLETE:
        on_conn_complete(ble, p + 1, (uint16_t)(len - 1u));
        break;
    case ARKTCP_BLE_LE_ADV_REPORT:
        on_adv_report(ble, p + 1, (uint16_t)(len - 1u));
        break;
    case ARKTCP_BLE_LE_CONN_UPDATE:
        break;
#if ARKTCP_CFG_BLE_EXT_ADV
    case ARKTCP_BLE_LE_EXT_ADV_REPORT:
        arktcp_ble_ext_adv_report(ble, p + 1, (uint16_t)(len - 1u));
        break;
    case ARKTCP_BLE_LE_PER_ADV_SYNC_ESTABLISHED:
        arktcp_ble_per_adv_sync_established(ble, p + 1,
                                            (uint16_t)(len - 1u));
        break;
    case ARKTCP_BLE_LE_PER_ADV_REPORT:
        arktcp_ble_per_adv_report(ble, p + 1, (uint16_t)(len - 1u));
        break;
    case ARKTCP_BLE_LE_PER_ADV_SYNC_LOST:
        arktcp_ble_per_adv_lost(ble, p + 1, (uint16_t)(len - 1u));
        break;
    case ARKTCP_BLE_LE_SCAN_TIMEOUT:
        arktcp_ble_ext_scan_timeout(ble);
        break;
    case ARKTCP_BLE_LE_EXT_ADV_SET_TERMINATED:
        arktcp_ble_ext_adv_terminated(ble, p + 1, (uint16_t)(len - 1u));
        break;
#endif
    default:
        break;
    }
}

static void on_event(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    uint8_t code;
    uint16_t plen;

    if (len < 2u) {
        return;
    }
    code = p[0];
    plen = p[1];
    if ((uint16_t)(2u + plen) > len) {
        ble->stats.dropped++;
        return;
    }
    ble->stats.events++;

    switch (code) {
    case ARKTCP_BLE_EVT_CMD_COMPLETE:
        if (plen >= 3u) {
            on_cmd_complete(ble, get_le16(p + 3), p + 5, (uint16_t)(plen - 3u));
        }
        break;
    case ARKTCP_BLE_EVT_CMD_STATUS:
        on_cmd_status(ble, p + 2, plen);
        break;
    case ARKTCP_BLE_EVT_DISCONN:
        on_disconn(ble, p + 2, plen);
        break;
    case ARKTCP_BLE_EVT_LE_META:
        on_le_meta(ble, p + 2, plen);
        break;
    case ARKTCP_BLE_EVT_ENC_CHANGE:
#if ARKTCP_CFG_BLE_SMP
        if (plen >= 4u) {
            arktcp_ble_smp_enc_change(ble, get_le16(p + 3), p[2], p[5]);
        }
#else
        (void)plen;
#endif
        break;
    default:
        break;
    }
}

/* ---------------------------------------------------------------- */
/* ATT / GATT 服务端                                                 */
/* ---------------------------------------------------------------- */

static arktcp_ble_attr_t *attr_find(arktcp_ble_t *ble, uint16_t handle)
{
    uint16_t i;
    for (i = 0u; i < ble->attr_count; i++) {
        if (ble->attrs[i].handle == handle) {
            return &ble->attrs[i];
        }
    }
    return NULL;
}

static const uint8_t *attr_value(arktcp_ble_attr_t *a, uint16_t conn_mtu,
                                 uint8_t *scratch, uint16_t scratch_cap,
                                 uint16_t *out_len)
{
    if (a->read != NULL) {
        uint16_t n = 0u;
        if (a->read(a->arg, a->handle, scratch, scratch_cap, &n) != ARKTCP_ERR_OK) {
            return NULL;
        }
        *out_len = n;
        return scratch;
    }
    *out_len = a->value_len;
    if (*out_len > conn_mtu) {
        *out_len = conn_mtu;
    }
    return a->value;
}

static void att_error(arktcp_ble_t *ble, uint16_t handle, uint8_t req_op,
                      uint16_t attr_handle, uint8_t err)
{
    uint8_t p[4];
    p[0] = req_op;
    put_le16(p + 1, attr_handle);
    p[3] = err;
    ble->stats.att_errs++;
    (void)send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_ERROR_RSP, p, 4u);
}

static void handle_att(arktcp_ble_t *ble, uint16_t handle,
                       const uint8_t *d, uint16_t len)
{
    arktcp_ble_conn_t *c;
    uint8_t op;
    uint8_t rsp[ARKTCP_CFG_BLE_ACL_MAX];
    uint16_t mtu;

    if (len < 1u) {
        return;
    }
    c = arktcp_ble_conn_by_handle(ble, handle);
    mtu = (c != NULL && c->mtu >= 3u) ? c->mtu : ble->mtu;
    op = d[0];
    ble->stats.att_reqs++;
    ble->last_req_op = op;

    switch (op) {
    case ARKTCP_BLE_ATT_MTU_REQ: {
        uint16_t peer;
        if (len < 3u) {
            att_error(ble, handle, op, 0u, (uint8_t)ARKTCP_BLE_ATT_ERR_INVALID_VALUE);
            return;
        }
        peer = get_le16(d + 1);
        if (c != NULL && peer >= 3u) {
            c->mtu = (uint16_t)((peer < ble->mtu) ? peer : ble->mtu);
            mtu = c->mtu;
        }
        put_le16(rsp, ble->mtu);
        (void)send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_MTU_RSP, rsp, 2u);
        break;
    }
    case ARKTCP_BLE_ATT_FIND_INFO_REQ: {
        uint16_t start, end, i, n = 0u;
        uint8_t avail;
        if (len < 5u) {
            att_error(ble, handle, op, 0u, (uint8_t)ARKTCP_BLE_ATT_ERR_INVALID_VALUE);
            return;
        }
        start = get_le16(d + 1);
        end = get_le16(d + 3);
        avail = (uint8_t)((mtu > 2u) ? (mtu - 2u) : 0u);
        for (i = 0u; i < ble->attr_count; i++) {
            arktcp_ble_attr_t *a = &ble->attrs[i];
            if (a->handle < start || a->handle > end || a->uuid128 != NULL) {
                continue;
            }
            if ((uint16_t)(n + 4u) > avail) {
                break;
            }
            put_le16(rsp + 1u + n, a->handle);
            put_le16(rsp + 3u + n, a->uuid16);
            n = (uint16_t)(n + 4u);
        }
        if (n == 0u) {
            att_error(ble, handle, op, start, (uint8_t)ARKTCP_BLE_ATT_ERR_NOT_FOUND);
            return;
        }
        rsp[0] = 0x01u; /* UUID16 格式 */
        (void)send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_FIND_INFO_RSP, rsp,
                       (uint16_t)(1u + n));
        break;
    }
    case ARKTCP_BLE_ATT_READ_BY_TYPE_REQ: {
        uint16_t start, end, type, i;
        uint16_t n = 0u;
        uint16_t entry_len = 0u;
        uint8_t avail;
        uint8_t scratch[ARKTCP_CFG_BLE_ACL_MAX];

        if (len < 7u) {
            att_error(ble, handle, op, 0u, (uint8_t)ARKTCP_BLE_ATT_ERR_INVALID_VALUE);
            return;
        }
        start = get_le16(d + 1);
        end = get_le16(d + 3);
        type = get_le16(d + 5);
        avail = (uint8_t)((mtu > 2u) ? (mtu - 2u) : 0u);
        rsp[0] = 0u;
        for (i = 0u; i < ble->attr_count; i++) {
            arktcp_ble_attr_t *a = &ble->attrs[i];
            const uint8_t *v;
            uint16_t vl = 0u;
            uint16_t need;

            if (a->handle < start || a->handle > end || a->uuid16 != type) {
                continue;
            }
            v = attr_value(a, (uint16_t)(mtu - 2u), scratch, sizeof(scratch), &vl);
            if (v == NULL) {
                continue;
            }
            if (entry_len == 0u) {
                entry_len = (uint16_t)(2u + vl);
                if (entry_len > 253u) {
                    break;
                }
                rsp[0] = (uint8_t)entry_len;
            }
            need = (uint16_t)(2u + vl);
            if ((uint16_t)(n + need) > (uint16_t)(avail - 1u)) {
                break;
            }
            put_le16(rsp + 1u + n, a->handle);
            if (vl > 0u) {
                memcpy(rsp + 3u + n, v, vl);
            }
            n = (uint16_t)(n + need);
        }
        if (n == 0u) {
            att_error(ble, handle, op, start, (uint8_t)ARKTCP_BLE_ATT_ERR_NOT_FOUND);
            return;
        }
        (void)send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_READ_BY_TYPE_RSP, rsp,
                       (uint16_t)(1u + n));
        break;
    }
    case ARKTCP_BLE_ATT_READ_REQ: {
        uint16_t h;
        arktcp_ble_attr_t *a;
        uint8_t scratch[ARKTCP_CFG_BLE_ACL_MAX];
        const uint8_t *v;
        uint16_t vl = 0u;
        uint16_t cap;

        if (len < 3u) {
            att_error(ble, handle, op, 0u, (uint8_t)ARKTCP_BLE_ATT_ERR_INVALID_VALUE);
            return;
        }
        h = get_le16(d + 1);
        a = attr_find(ble, h);
        if (a == NULL) {
            att_error(ble, handle, op, h, (uint8_t)ARKTCP_BLE_ATT_ERR_INVALID_HANDLE);
            return;
        }
        if ((a->perms & ARKTCP_BLE_PERM_READ) == 0u) {
            att_error(ble, handle, op, h, (uint8_t)ARKTCP_BLE_ATT_ERR_READ_DENIED);
            return;
        }
        cap = (uint16_t)((mtu > 1u) ? (mtu - 1u) : 0u);
        v = attr_value(a, cap, scratch, sizeof(scratch), &vl);
        if (v == NULL) {
            att_error(ble, handle, op, h, (uint8_t)ARKTCP_BLE_ATT_ERR_READ_DENIED);
            return;
        }
        if (vl > cap) {
            vl = cap;
        }
        if (vl > 0u) {
            memcpy(rsp, v, vl);
        }
        (void)send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_READ_RSP, rsp, vl);
        break;
    }
    case ARKTCP_BLE_ATT_READ_BY_GROUP_REQ: {
        uint16_t start, end, type, i;
        uint16_t n = 0u;
        uint8_t avail;

        if (len < 7u) {
            att_error(ble, handle, op, 0u, (uint8_t)ARKTCP_BLE_ATT_ERR_INVALID_VALUE);
            return;
        }
        start = get_le16(d + 1);
        end = get_le16(d + 3);
        type = get_le16(d + 5);
        if (type != ARKTCP_BLE_UUID_PRIMARY_SERVICE &&
            type != ARKTCP_BLE_UUID_CHARACTERISTIC) {
            att_error(ble, handle, op, start,
                      (uint8_t)ARKTCP_BLE_ATT_ERR_NOT_SUPPORTED);
            return;
        }
        avail = (uint8_t)((mtu > 2u) ? (mtu - 2u) : 0u);
        for (i = 0u; i < ble->attr_count; i++) {
            arktcp_ble_attr_t *a = &ble->attrs[i];
            uint16_t grp_end;
            uint16_t j;

            if (a->handle < start || a->handle > end || a->uuid16 != type) {
                continue;
            }
            grp_end = end;
            for (j = 0u; j < ble->attr_count; j++) {
                uint16_t h = ble->attrs[j].handle;
                if (h > a->handle && h <= grp_end) {
                    grp_end = (uint16_t)(h - 1u);
                }
            }
            if ((uint16_t)(n + 6u) > (uint16_t)(avail - 1u)) {
                break;
            }
            put_le16(rsp + 1u + n, a->handle);
            put_le16(rsp + 3u + n, grp_end);
            put_le16(rsp + 5u + n, a->uuid16);
            n = (uint16_t)(n + 6u);
        }
        if (n == 0u) {
            att_error(ble, handle, op, start, (uint8_t)ARKTCP_BLE_ATT_ERR_NOT_FOUND);
            return;
        }
        rsp[0] = 6u;
        (void)send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_READ_BY_GROUP_RSP, rsp,
                       (uint16_t)(1u + n));
        break;
    }
    case ARKTCP_BLE_ATT_WRITE_REQ:
    case ARKTCP_BLE_ATT_WRITE_CMD: {
        uint16_t h;
        uint16_t vl;
        arktcp_ble_attr_t *a;
        arktcp_err_t st;

        if (len < 3u) {
            att_error(ble, handle, op, 0u, (uint8_t)ARKTCP_BLE_ATT_ERR_INVALID_VALUE);
            return;
        }
        h = get_le16(d + 1);
        vl = (uint16_t)(len - 3u);
        a = attr_find(ble, h);
        if (a == NULL) {
            att_error(ble, handle, op, h, (uint8_t)ARKTCP_BLE_ATT_ERR_INVALID_HANDLE);
            return;
        }
        if ((a->perms & ARKTCP_BLE_PERM_WRITE) == 0u) {
            att_error(ble, handle, op, h, (uint8_t)ARKTCP_BLE_ATT_ERR_WRITE_DENIED);
            return;
        }
        if (a->write != NULL) {
            st = a->write(a->arg, h, d + 3, vl);
            if (st != ARKTCP_ERR_OK) {
                att_error(ble, handle, op, h,
                          (uint8_t)ARKTCP_BLE_ATT_ERR_INVALID_VALUE);
                return;
            }
        } else if (a->value != NULL) {
            if (vl > a->value_cap) {
                att_error(ble, handle, op, h,
                          (uint8_t)ARKTCP_BLE_ATT_ERR_INVALID_VALUE);
                return;
            }
            if (vl > 0u) {
                memcpy(a->value, d + 3, vl);
            }
            a->value_len = vl;
        } else {
            att_error(ble, handle, op, h, (uint8_t)ARKTCP_BLE_ATT_ERR_WRITE_DENIED);
            return;
        }
        ble->last_req_handle = h;
        if (op == ARKTCP_BLE_ATT_WRITE_REQ) {
            (void)send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_WRITE_RSP,
                           NULL, 0u);
        }
        break;
    }
    case ARKTCP_BLE_ATT_CONFIRM:
        ble->ind_pending = 0u;
        break;
    default:
        /* 客户端侧响应/通知：交给上层。 */
        if (ble->cb.on_att != NULL) {
            ble->cb.on_att(ble->cb_arg, handle, op, d + 1,
                           (uint16_t)(len - 1u));
        }
        break;
    }
}

/* ---------------------------------------------------------------- */
/* ACL 重组                                                          */
/* ---------------------------------------------------------------- */

static void process_acl(arktcp_ble_t *ble)
{
    while (ble->rx_len >= BLE_L2CAP_HDR) {
        uint16_t l2len = get_le16(ble->rxbuf);
        uint16_t cid = get_le16(ble->rxbuf + 2);
        uint16_t total = (uint16_t)(BLE_L2CAP_HDR + l2len);

        if (ble->rx_len < total) {
            return;
        }
        if (cid == (uint16_t)ARKTCP_BLE_CID_ATT && l2len >= 1u) {
            handle_att(ble, ble->rx_handle, ble->rxbuf + BLE_L2CAP_HDR, l2len);
        }
#if ARKTCP_CFG_BLE_SMP
        else if (cid == (uint16_t)ARKTCP_BLE_CID_SMP && l2len >= 1u) {
            arktcp_ble_smp_rx(ble, ble->rx_handle, ble->rxbuf + BLE_L2CAP_HDR,
                              l2len);
        }
#endif
        if (ble->rx_len == total) {
            ble->rx_len = 0u;
            return;
        }
        memmove(ble->rxbuf, ble->rxbuf + total, (size_t)(ble->rx_len - total));
        ble->rx_len = (uint16_t)(ble->rx_len - total);
    }
}

static void on_acl(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    uint16_t hdr, handle, dlen;
    uint8_t pb;

    if (len < (BLE_ACL_HDR + 1u)) {
        ble->stats.dropped++;
        return;
    }
    hdr = get_le16(p);
    handle = (uint16_t)(hdr & BLE_HANDLE_MASK);
    pb = (uint8_t)((hdr >> 12) & 0x3u);
    dlen = get_le16(p + 2);
    if ((uint16_t)(len - BLE_ACL_HDR) < dlen) {
        ble->stats.dropped++;
        return;
    }
    ble->stats.acl_in++;

    if (pb == BLE_PB_START || pb == 0u) {
        if (dlen > (uint16_t)sizeof(ble->rxbuf)) {
            ble->stats.dropped++;
            ble->rx_len = 0u;
            return;
        }
        if (dlen > 0u) {
            memcpy(ble->rxbuf, p + BLE_ACL_HDR, dlen);
        }
        ble->rx_len = dlen;
        ble->rx_handle = handle;
    } else if (pb == BLE_PB_CONT) {
        if (handle != ble->rx_handle ||
            (uint32_t)ble->rx_len + dlen > (uint32_t)sizeof(ble->rxbuf)) {
            ble->stats.dropped++;
            ble->rx_len = 0u;
            return;
        }
        if (dlen > 0u) {
            memcpy(ble->rxbuf + ble->rx_len, p + BLE_ACL_HDR, dlen);
        }
        ble->rx_len = (uint16_t)(ble->rx_len + dlen);
    } else {
        ble->stats.dropped++;
        return;
    }
    process_acl(ble);
}

arktcp_err_t arktcp_ble_rx(arktcp_ble_t *ble, const uint8_t *pkt, uint16_t len)
{
    if (ble == NULL || pkt == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (len < 2u) {
        return ARKTCP_ERR_BUF;
    }
    switch (pkt[0]) {
    case ARKTCP_BLE_H4_EVT:
        on_event(ble, pkt + 1, (uint16_t)(len - 1u));
        return ARKTCP_ERR_OK;
    case ARKTCP_BLE_H4_ACL:
        on_acl(ble, pkt + 1, (uint16_t)(len - 1u));
        return ARKTCP_ERR_OK;
    case ARKTCP_BLE_H4_SCO:
        return ARKTCP_ERR_OK;
    default:
        return ARKTCP_ERR_VAL;
    }
}

void arktcp_ble_tmr(arktcp_ble_t *ble, uint32_t now_ms)
{
    if (ble == NULL) {
        return;
    }
    ble->now_ms = now_ms;
#if ARKTCP_CFG_BLE_SMP
    arktcp_ble_smp_tmr(ble, now_ms);
#endif
    if (!ble->tx_await) {
        return;
    }
    if ((int32_t)(now_ms - ble->deadline_ms) < 0) {
        return;
    }
    if (ble->retries >= (uint8_t)ARKTCP_CFG_BLE_RETRIES) {
        ble->tx_await = 0u;
        ble->stats.timeouts++;
        if (ble->state == ARKTCP_BLE_STATE_RESET ||
            ble->state == ARKTCP_BLE_STATE_INIT) {
            set_state(ble, (uint8_t)ARKTCP_BLE_STATE_FAILED);
        }
        return;
    }
    ble->retries++;
    ble->stats.retries++;
    if (ble->drv != NULL && ble->drv->tx != NULL && ble->tx_len > 0u) {
        (void)ble->drv->tx(ble->drv_arg, ble->txbuf, ble->tx_len);
    }
    ble->deadline_ms = now_ms + ARKTCP_CFG_BLE_TIMEOUT_MS;
}

/* ---------------------------------------------------------------- */
/* GAP                                                               */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_ble_adv_start(arktcp_ble_t *ble, const char *name,
                                  uint16_t uuid16, uint32_t now_ms)
{
    uint8_t p[32];
    int n;
    arktcp_err_t st;

    (void)now_ms;
    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(p, 0, sizeof(p));
    put_le16(p, 0x00A0u);
    put_le16(p + 2, 0x00A0u);
    p[4] = (uint8_t)ARKTCP_BLE_ADV_IND;
    p[5] = (uint8_t)ARKTCP_BLE_ADDR_PUBLIC;
    p[6] = (uint8_t)ARKTCP_BLE_ADDR_PUBLIC;
    p[13] = 0x07u;
    st = cmd_emit(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_ADV_PARAMS, p, 15u);
    if (st != ARKTCP_ERR_OK) {
        return st;
    }

    memset(p, 0, sizeof(p));
    n = arktcp_ble_build_adv_data(p + 1, (uint16_t)(sizeof(p) - 1u), name,
                                  uuid16, 1);
    if (n < 0) {
        return (arktcp_err_t)n;
    }
    p[0] = (uint8_t)n;
    st = cmd_emit(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_ADV_DATA, p, 32u);
    if (st != ARKTCP_ERR_OK) {
        return st;
    }

    p[0] = 0x01u;
    st = cmd_emit(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_ADV_ENABLE, p, 1u);
    if (st == ARKTCP_ERR_OK) {
        ble->advertising = 1u;
    }
    return st;
}

arktcp_err_t arktcp_ble_adv_stop(arktcp_ble_t *ble)
{
    uint8_t p = 0x00u;
    arktcp_err_t st;

    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    st = cmd_emit(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_ADV_ENABLE, &p, 1u);
    if (st == ARKTCP_ERR_OK) {
        ble->advertising = 0u;
    }
    return st;
}

arktcp_err_t arktcp_ble_scan_start(arktcp_ble_t *ble, int active,
                                   uint32_t now_ms)
{
    uint8_t p[8];
    arktcp_err_t st;

    (void)now_ms;
    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(p, 0, sizeof(p));
    p[0] = active ? 0x01u : 0x00u;
    put_le16(p + 1, 0x00A0u);
    put_le16(p + 3, 0x0050u);
    p[5] = (uint8_t)ARKTCP_BLE_ADDR_PUBLIC;
    p[6] = 0x00u;
    st = cmd_emit(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_SCAN_PARAMS, p, 7u);
    if (st != ARKTCP_ERR_OK) {
        return st;
    }
    p[0] = 0x01u;
    p[1] = 0x01u;
    st = cmd_emit(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_SCAN_ENABLE, p, 2u);
    if (st == ARKTCP_ERR_OK) {
        ble->scanning = 1u;
        ble->scan_active = active ? 1u : 0u;
    }
    return st;
}

arktcp_err_t arktcp_ble_scan_stop(arktcp_ble_t *ble)
{
    uint8_t p[2];
    arktcp_err_t st;

    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    p[0] = 0x00u;
    p[1] = 0x00u;
    st = cmd_emit(ble, (uint16_t)ARKTCP_BLE_OP_LE_SET_SCAN_ENABLE, p, 2u);
    if (st == ARKTCP_ERR_OK) {
        ble->scanning = 0u;
        ble->scan_active = 0u;
    }
    return st;
}

uint8_t arktcp_ble_scan_count(const arktcp_ble_t *ble)
{
    return (ble == NULL) ? 0u : ble->scan_count;
}

const arktcp_ble_adv_report_t *arktcp_ble_scan_get(const arktcp_ble_t *ble,
                                                   uint8_t index)
{
    if (ble == NULL || index >= ble->scan_count ||
        index >= (uint8_t)ARKTCP_CFG_BLE_SCAN_MAX) {
        return NULL;
    }
    return &ble->scan[index];
}

arktcp_err_t arktcp_ble_connect(arktcp_ble_t *ble, const uint8_t addr[6],
                                uint8_t addr_type, uint32_t now_ms)
{
    uint8_t p[25];

    if (ble == NULL || addr == NULL) {
        return ARKTCP_ERR_VAL;
    }
    ble->now_ms = now_ms;
    memset(p, 0, sizeof(p));
    put_le16(p, 0x0060u);
    put_le16(p + 2, 0x0030u);
    p[4] = 0x00u;
    p[5] = addr_type;
    memcpy(p + 6, addr, ARKTCP_BLE_ADDR_LEN);
    p[12] = (uint8_t)ARKTCP_BLE_ADDR_PUBLIC;
    put_le16(p + 13, 0x0006u);
    put_le16(p + 15, 0x000Cu);
    put_le16(p + 17, 0x0000u);
    put_le16(p + 19, 0x00C8u);
    put_le16(p + 21, 0x0000u);
    put_le16(p + 23, 0x0000u);
    return cmd_await(ble, (uint16_t)ARKTCP_BLE_OP_LE_CREATE_CONN, p, 25u);
}

arktcp_err_t arktcp_ble_disconnect(arktcp_ble_t *ble, uint16_t handle)
{
    uint8_t p[3];

    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    put_le16(p, handle);
    p[2] = 0x13u; /* Remote User Terminated Connection */
    return cmd_emit(ble, (uint16_t)ARKTCP_BLE_OP_DISCONNECT, p, 3u);
}

/* ---------------------------------------------------------------- */
/* GATT 服务端                                                       */
/* ---------------------------------------------------------------- */

int arktcp_ble_attr_add(arktcp_ble_t *ble, const arktcp_ble_attr_t *attr)
{
    if (ble == NULL || attr == NULL) {
        return (int)ARKTCP_ERR_VAL;
    }
    if (ble->attr_count >= (uint16_t)ARKTCP_CFG_BLE_ATTR_MAX) {
        return (int)ARKTCP_ERR_FULL;
    }
    if (attr_find(ble, attr->handle) != NULL) {
        return (int)ARKTCP_ERR_USE;
    }
    ble->attrs[ble->attr_count] = *attr;
    ble->attr_count++;
    return 0;
}

arktcp_err_t arktcp_ble_attr_set_table(arktcp_ble_t *ble,
                                       arktcp_ble_attr_t *attrs,
                                       uint16_t count)
{
    uint16_t i, j;

    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (attrs == NULL && count > 0u) {
        return ARKTCP_ERR_VAL;
    }
    if (count > (uint16_t)ARKTCP_CFG_BLE_ATTR_MAX) {
        return ARKTCP_ERR_FULL;
    }
    for (i = 0u; i < count; i++) {
        for (j = (uint16_t)(i + 1u); j < count; j++) {
            if (attrs[i].handle == attrs[j].handle) {
                return ARKTCP_ERR_USE;
            }
        }
    }
    for (i = 0u; i < count; i++) {
        ble->attrs[i] = attrs[i];
    }
    ble->attr_count = count;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_ble_gatt_notify(arktcp_ble_t *ble, uint16_t handle,
                                    uint16_t attr_handle,
                                    const uint8_t *data, uint16_t len)
{
    uint8_t p[ARKTCP_CFG_BLE_ACL_MAX];
    arktcp_err_t st;

    if (ble == NULL || (data == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    if (arktcp_ble_conn_by_handle(ble, handle) == NULL) {
        return ARKTCP_ERR_CONN;
    }
    if ((uint32_t)len + 2u > sizeof(p)) {
        return ARKTCP_ERR_BUF;
    }
    put_le16(p, attr_handle);
    if (len > 0u) {
        memcpy(p + 2, data, len);
    }
    st = send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_NOTIFY, p,
                  (uint16_t)(2u + len));
    if (st == ARKTCP_ERR_OK) {
        ble->stats.notify++;
    }
    return st;
}

arktcp_err_t arktcp_ble_gatt_indicate(arktcp_ble_t *ble, uint16_t handle,
                                      uint16_t attr_handle,
                                      const uint8_t *data, uint16_t len)
{
    uint8_t p[ARKTCP_CFG_BLE_ACL_MAX];
    arktcp_err_t st;

    if (ble == NULL || (data == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    if (arktcp_ble_conn_by_handle(ble, handle) == NULL) {
        return ARKTCP_ERR_CONN;
    }
    if ((uint32_t)len + 2u > sizeof(p)) {
        return ARKTCP_ERR_BUF;
    }
    put_le16(p, attr_handle);
    if (len > 0u) {
        memcpy(p + 2, data, len);
    }
    st = send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_INDICATE, p,
                  (uint16_t)(2u + len));
    if (st == ARKTCP_ERR_OK) {
        ble->stats.indicate++;
        ble->ind_pending = 1u;
        ble->ind_handle = attr_handle;
    }
    return st;
}

/* ---------------------------------------------------------------- */
/* GATT 客户端                                                       */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_ble_gatt_mtu_req(arktcp_ble_t *ble, uint16_t handle,
                                     uint16_t mtu)
{
    uint8_t p[2];

    if (ble == NULL || mtu < 3u) {
        return ARKTCP_ERR_VAL;
    }
    if (arktcp_ble_conn_by_handle(ble, handle) == NULL) {
        return ARKTCP_ERR_CONN;
    }
    put_le16(p, mtu);
    return send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_MTU_REQ, p, 2u);
}

arktcp_err_t arktcp_ble_gatt_discover_services(arktcp_ble_t *ble,
                                               uint16_t handle)
{
    uint8_t p[6];

    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (arktcp_ble_conn_by_handle(ble, handle) == NULL) {
        return ARKTCP_ERR_CONN;
    }
    put_le16(p, 0x0001u);
    put_le16(p + 2, 0xFFFFu);
    put_le16(p + 4, (uint16_t)ARKTCP_BLE_UUID_PRIMARY_SERVICE);
    return send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_READ_BY_GROUP_REQ, p,
                    6u);
}

arktcp_err_t arktcp_ble_gatt_discover_chars(arktcp_ble_t *ble,
                                            uint16_t handle, uint16_t start,
                                            uint16_t end)
{
    uint8_t p[6];

    if (ble == NULL || start > end) {
        return ARKTCP_ERR_VAL;
    }
    if (arktcp_ble_conn_by_handle(ble, handle) == NULL) {
        return ARKTCP_ERR_CONN;
    }
    put_le16(p, start);
    put_le16(p + 2, end);
    put_le16(p + 4, (uint16_t)ARKTCP_BLE_UUID_CHARACTERISTIC);
    return send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_READ_BY_TYPE_REQ, p,
                    6u);
}

arktcp_err_t arktcp_ble_gatt_read(arktcp_ble_t *ble, uint16_t handle,
                                  uint16_t attr_handle)
{
    uint8_t p[2];

    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (arktcp_ble_conn_by_handle(ble, handle) == NULL) {
        return ARKTCP_ERR_CONN;
    }
    put_le16(p, attr_handle);
    return send_att(ble, handle, (uint8_t)ARKTCP_BLE_ATT_READ_REQ, p, 2u);
}

arktcp_err_t arktcp_ble_gatt_write(arktcp_ble_t *ble, uint16_t handle,
                                   uint16_t attr_handle, const uint8_t *data,
                                   uint16_t len, int with_response)
{
    uint8_t p[ARKTCP_CFG_BLE_ACL_MAX];
    arktcp_err_t st;

    if (ble == NULL || (data == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    if (arktcp_ble_conn_by_handle(ble, handle) == NULL) {
        return ARKTCP_ERR_CONN;
    }
    if ((uint32_t)len + 2u > sizeof(p)) {
        return ARKTCP_ERR_BUF;
    }
    put_le16(p, attr_handle);
    if (len > 0u) {
        memcpy(p + 2, data, len);
    }
    st = send_att(ble, handle,
                  (uint8_t)(with_response ? ARKTCP_BLE_ATT_WRITE_REQ
                                          : ARKTCP_BLE_ATT_WRITE_CMD),
                  p, (uint16_t)(2u + len));
    if (st == ARKTCP_ERR_OK) {
        ble->stats.att_reqs++;
    }
    return st;
}

arktcp_err_t arktcp_ble_gatt_subscribe(arktcp_ble_t *ble, uint16_t handle,
                                       uint16_t cccd_handle, int enable)
{
    uint8_t p[2];

    put_le16(p, enable ? 0x0001u : 0x0000u);
    return arktcp_ble_gatt_write(ble, handle, cccd_handle, p, 2u, 1);
}

#endif /* ARKTCP_CFG_BLE */

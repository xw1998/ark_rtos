/**
* @file arktcp_ble_priv.h
* @brief BLE 内部接口（不对外安装）。
*/
#ifndef ARKTCP_BLE_PRIV_H
#define ARKTCP_BLE_PRIV_H

#include "arktcp_ble.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 发送 HCI 命令并等待命令完成事件（超时重发由 tmr 驱动）。 */
arktcp_err_t arktcp_ble_cmd(arktcp_ble_t *ble, uint16_t opcode,
                            const uint8_t *params, uint8_t plen);

/** 通过任意 L2CAP CID 发送（SMP 等固定通道使用）。 */
arktcp_err_t arktcp_ble_l2cap_send(arktcp_ble_t *ble, uint16_t handle,
                                   uint16_t cid, const uint8_t *data,
                                   uint16_t len);

#if ARKTCP_CFG_BLE_EXT_ADV
/** 发送命令但不等待完成事件（GAP 连发场景）。 */
arktcp_err_t arktcp_ble_cmd_now(arktcp_ble_t *ble, uint16_t opcode,
                                const uint8_t *params, uint8_t plen);

/* 事件入口（由 arktcp_ble.c 的 LE Meta 分发调用）。 */
void arktcp_ble_ext_adv_report(arktcp_ble_t *ble, const uint8_t *p,
                               uint16_t len);
void arktcp_ble_per_adv_sync_established(arktcp_ble_t *ble, const uint8_t *p,
                                         uint16_t len);
void arktcp_ble_per_adv_report(arktcp_ble_t *ble, const uint8_t *p,
                               uint16_t len);
void arktcp_ble_per_adv_lost(arktcp_ble_t *ble, const uint8_t *p,
                             uint16_t len);
void arktcp_ble_ext_scan_timeout(arktcp_ble_t *ble);
void arktcp_ble_ext_adv_terminated(arktcp_ble_t *ble, const uint8_t *p,
                                   uint16_t len);
/** 控制器命令完成：读取最大广播数据长度。 */
void arktcp_ble_ext_max_data_rsp(arktcp_ble_t *ble, const uint8_t *p,
                                 uint16_t len);
#endif

#if ARKTCP_CFG_BLE_SMP
void arktcp_ble_smp_rx(arktcp_ble_t *ble, uint16_t handle,
                       const uint8_t *pdu, uint16_t len);
void arktcp_ble_smp_enc_change(arktcp_ble_t *ble, uint16_t handle,
                               uint8_t status, uint8_t enabled);
void arktcp_ble_smp_link_lost(arktcp_ble_t *ble, uint16_t handle);
void arktcp_ble_smp_tmr(arktcp_ble_t *ble, uint32_t now_ms);

/* 安全工具箱（供自检；输入按蓝牙线上字节序）。 */
void smp_f4(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16],
            uint8_t z, uint8_t out[16]);
void smp_f5(const uint8_t w[32], const uint8_t n1[16], const uint8_t n2[16],
            uint8_t a1_type, const uint8_t a1[6], uint8_t a2_type,
            const uint8_t a2[6], uint8_t mackey[16], uint8_t ltk[16]);
void smp_f6(const uint8_t w[16], const uint8_t n1[16], const uint8_t n2[16],
            const uint8_t r[16], const uint8_t iocap[3], uint8_t a1_type,
            const uint8_t a1[6], uint8_t a2_type, const uint8_t a2[6],
            uint8_t out[16]);
uint32_t smp_g2(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16],
                const uint8_t y[16]);
#endif

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_BLE_PRIV_H */

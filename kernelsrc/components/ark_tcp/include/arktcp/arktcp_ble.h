/**
* @file arktcp_ble.h
* @brief BLE 主机协议栈子集：HCI(H4) 传输与初始化、GAP 广播/扫描/连接、
*        L2CAP(ATT 固定通道)、ATT/GATT 服务端与客户端。
*
* 设计要点：
*   - 控制器通过 HCI 驱动注入：`tx` 输出完整 H4 包（首字节为包类型），
*     接收侧把完整 H4 包交给 `arktcp_ble_rx()`；
*   - 静态内存、无任务、无 malloc：广播/扫描/连接由命令-完成事件推进，
*     超时重发由 `arktcp_ble_tmr()` 驱动；
*   - 可选 SMP 子集：Legacy Pairing 与 LE Secure Connections（P-256
*     ECDH + AES-CMAC f4/f5/f6/g2），含密钥分发与内存绑定表；
*   - 不含控制器固件。
*/
#ifndef ARKTCP_BLE_H
#define ARKTCP_BLE_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- */
/* 常量：HCI                                                         */
/* ---------------------------------------------------------------- */

/** H4 包类型。 */
#define ARKTCP_BLE_H4_CMD   0x01u
#define ARKTCP_BLE_H4_ACL   0x02u
#define ARKTCP_BLE_H4_SCO   0x03u
#define ARKTCP_BLE_H4_EVT   0x04u

/** 常用事件码。 */
#define ARKTCP_BLE_EVT_DISCONN       0x05u
#define ARKTCP_BLE_EVT_CMD_COMPLETE  0x0Eu
#define ARKTCP_BLE_EVT_CMD_STATUS    0x0Fu
#define ARKTCP_BLE_EVT_LE_META       0x3Eu
#define ARKTCP_BLE_EVT_ENC_CHANGE    0x08u

/** LE Meta 子事件。 */
#define ARKTCP_BLE_LE_CONN_COMPLETE  0x01u
#define ARKTCP_BLE_LE_ADV_REPORT     0x02u
#define ARKTCP_BLE_LE_CONN_UPDATE    0x03u
#define ARKTCP_BLE_LE_EXT_ADV_REPORT           0x0Du
#define ARKTCP_BLE_LE_PER_ADV_SYNC_ESTABLISHED 0x0Eu
#define ARKTCP_BLE_LE_PER_ADV_REPORT           0x0Fu
#define ARKTCP_BLE_LE_PER_ADV_SYNC_LOST        0x10u
#define ARKTCP_BLE_LE_SCAN_TIMEOUT             0x11u
#define ARKTCP_BLE_LE_EXT_ADV_SET_TERMINATED   0x12u

/** 常用命令（OGF<<10 | OCF）。 */
#define ARKTCP_BLE_OP_DISCONNECT         0x0406u
#define ARKTCP_BLE_OP_SET_EVENT_MASK     0x0C01u
#define ARKTCP_BLE_OP_RESET              0x0C03u
#define ARKTCP_BLE_OP_READ_BUF_SIZE      0x1002u
#define ARKTCP_BLE_OP_LE_SET_EVENT_MASK  0x2001u
#define ARKTCP_BLE_OP_LE_READ_BUF_SIZE   0x2002u
#define ARKTCP_BLE_OP_LE_SET_ADV_PARAMS  0x2005u
#define ARKTCP_BLE_OP_LE_SET_ADV_DATA    0x2008u
#define ARKTCP_BLE_OP_LE_SET_ADV_ENABLE  0x200Au
#define ARKTCP_BLE_OP_LE_SET_SCAN_PARAMS 0x2006u
#define ARKTCP_BLE_OP_LE_SET_SCAN_ENABLE 0x200Cu
#define ARKTCP_BLE_OP_LE_CREATE_CONN     0x200Du
#define ARKTCP_BLE_OP_LE_ENABLE_ENC      0x2019u
#define ARKTCP_BLE_OP_LE_SET_EXT_ADV_PARAMS   0x2036u
#define ARKTCP_BLE_OP_LE_SET_EXT_ADV_DATA     0x2037u
#define ARKTCP_BLE_OP_LE_SET_EXT_SCAN_RSP     0x2038u
#define ARKTCP_BLE_OP_LE_SET_EXT_ADV_ENABLE   0x2039u
#define ARKTCP_BLE_OP_LE_READ_MAX_ADV_DATA    0x203Au
#define ARKTCP_BLE_OP_LE_SET_PER_ADV_PARAMS   0x203Eu
#define ARKTCP_BLE_OP_LE_SET_PER_ADV_DATA     0x203Fu
#define ARKTCP_BLE_OP_LE_SET_PER_ADV_ENABLE   0x2040u
#define ARKTCP_BLE_OP_LE_SET_EXT_SCAN_PARAMS  0x2041u
#define ARKTCP_BLE_OP_LE_SET_EXT_SCAN_ENABLE  0x2042u
#define ARKTCP_BLE_OP_LE_EXT_CREATE_CONN      0x2043u
#define ARKTCP_BLE_OP_LE_PER_ADV_CREATE_SYNC  0x2044u
#define ARKTCP_BLE_OP_LE_PER_ADV_SYNC_CANCEL  0x2045u
#define ARKTCP_BLE_OP_LE_PER_ADV_TERM_SYNC    0x2046u

/** 广播数据段类型。 */
#define ARKTCP_BLE_AD_FLAGS      0x01u
#define ARKTCP_BLE_AD_UUID16_PART 0x02u
#define ARKTCP_BLE_AD_UUID16_ALL 0x03u
#define ARKTCP_BLE_AD_NAME_SHORT 0x08u
#define ARKTCP_BLE_AD_NAME_FULL  0x09u
#define ARKTCP_BLE_AD_TX_POWER   0x0Au
#define ARKTCP_BLE_AD_MFG        0xFFu

/** 广播报告事件类型。 */
#define ARKTCP_BLE_ADV_IND          0x00u
#define ARKTCP_BLE_ADV_DIRECT_IND   0x01u
#define ARKTCP_BLE_ADV_SCAN_IND     0x02u
#define ARKTCP_BLE_ADV_NONCONN_IND  0x03u
#define ARKTCP_BLE_ADV_SCAN_RSP     0x04u

/** 扩展广播事件属性位（LE Extended Advertising Report 的 event_type）。 */
#define ARKTCP_BLE_EADV_CONNECTABLE        0x0001u
#define ARKTCP_BLE_EADV_SCANNABLE          0x0002u
#define ARKTCP_BLE_EADV_DIRECTED           0x0004u
#define ARKTCP_BLE_EADV_HIGH_DUTY_DIRECTED 0x0008u
#define ARKTCP_BLE_EADV_LEGACY             0x0010u
#define ARKTCP_BLE_EADV_ANONYMOUS          0x0020u
#define ARKTCP_BLE_EADV_TX_POWER           0x0040u
/** 数据状态（event_type 的 6:5 位）。 */
#define ARKTCP_BLE_EADV_DATA_COMPLETE      0u
#define ARKTCP_BLE_EADV_DATA_INCOMPLETE    1u
#define ARKTCP_BLE_EADV_DATA_TRUNCATED     2u

/** LE PHY 位。 */
#define ARKTCP_BLE_PHY_1M    0x01u
#define ARKTCP_BLE_PHY_2M    0x02u
#define ARKTCP_BLE_PHY_CODED 0x04u

/** 地址类型。 */
#define ARKTCP_BLE_ADDR_PUBLIC  0u
#define ARKTCP_BLE_ADDR_RANDOM  1u

/** 主机状态。 */
#define ARKTCP_BLE_STATE_IDLE     0u
#define ARKTCP_BLE_STATE_RESET    1u
#define ARKTCP_BLE_STATE_INIT     2u
#define ARKTCP_BLE_STATE_READY    3u
#define ARKTCP_BLE_STATE_FAILED   4u

/* ---------------------------------------------------------------- */
/* 常量：L2CAP / ATT                                                 */
/* ---------------------------------------------------------------- */

#define ARKTCP_BLE_CID_ATT  0x0004u
#define ARKTCP_BLE_CID_SMP  0x0006u

/** ATT 操作码。 */
#define ARKTCP_BLE_ATT_ERROR_RSP           0x01u
#define ARKTCP_BLE_ATT_MTU_REQ             0x02u
#define ARKTCP_BLE_ATT_MTU_RSP             0x03u
#define ARKTCP_BLE_ATT_FIND_INFO_REQ       0x04u
#define ARKTCP_BLE_ATT_FIND_INFO_RSP       0x05u
#define ARKTCP_BLE_ATT_READ_BY_TYPE_REQ    0x08u
#define ARKTCP_BLE_ATT_READ_BY_TYPE_RSP    0x09u
#define ARKTCP_BLE_ATT_READ_REQ            0x0Au
#define ARKTCP_BLE_ATT_READ_RSP            0x0Bu
#define ARKTCP_BLE_ATT_READ_BY_GROUP_REQ   0x10u
#define ARKTCP_BLE_ATT_READ_BY_GROUP_RSP   0x11u
#define ARKTCP_BLE_ATT_WRITE_REQ           0x12u
#define ARKTCP_BLE_ATT_WRITE_RSP           0x13u
#define ARKTCP_BLE_ATT_NOTIFY              0x1Bu
#define ARKTCP_BLE_ATT_INDICATE            0x1Du
#define ARKTCP_BLE_ATT_CONFIRM             0x1Eu
#define ARKTCP_BLE_ATT_WRITE_CMD           0x52u

/** ATT 错误码。 */
#define ARKTCP_BLE_ATT_ERR_INVALID_HANDLE  0x01u
#define ARKTCP_BLE_ATT_ERR_READ_DENIED     0x02u
#define ARKTCP_BLE_ATT_ERR_WRITE_DENIED    0x03u
#define ARKTCP_BLE_ATT_ERR_NOT_FOUND       0x0Au
#define ARKTCP_BLE_ATT_ERR_NOT_SUPPORTED   0x06u
#define ARKTCP_BLE_ATT_ERR_INVALID_VALUE   0x13u

/** GATT 服务端属性权限位。 */
#define ARKTCP_BLE_PERM_READ       0x01u
#define ARKTCP_BLE_PERM_WRITE      0x02u
#define ARKTCP_BLE_PERM_WRITE_CMD  0x04u
#define ARKTCP_BLE_PERM_NOTIFY     0x08u

/** GATT 特征 properties 位（写入 0x2803 特征声明）。 */
#define ARKTCP_BLE_PROP_BROADCAST    0x01u
#define ARKTCP_BLE_PROP_READ         0x02u
#define ARKTCP_BLE_PROP_WRITE_NO_RSP 0x04u
#define ARKTCP_BLE_PROP_WRITE        0x08u
#define ARKTCP_BLE_PROP_NOTIFY       0x10u
#define ARKTCP_BLE_PROP_INDICATE     0x20u
#define ARKTCP_BLE_PROP_AUTH_SIGNED  0x40u
#define ARKTCP_BLE_PROP_EXT_PROPS    0x80u

/* ---------------------------------------------------------------- */
/* 常量：SMP（Security Manager Protocol）                            */
/* ---------------------------------------------------------------- */

/** SMP 操作码。 */
#define ARKTCP_BLE_SMP_PAIRING_REQ     0x01u
#define ARKTCP_BLE_SMP_PAIRING_RSP     0x02u
#define ARKTCP_BLE_SMP_PAIRING_CONFIRM 0x03u
#define ARKTCP_BLE_SMP_PAIRING_RANDOM  0x04u
#define ARKTCP_BLE_SMP_PAIRING_FAILED  0x05u
#define ARKTCP_BLE_SMP_ENCRYPTION_INFO 0x06u
#define ARKTCP_BLE_SMP_MASTER_IDENT    0x07u
#define ARKTCP_BLE_SMP_IDENTITY_INFO   0x08u
#define ARKTCP_BLE_SMP_IDENTITY_ADDR   0x09u
#define ARKTCP_BLE_SMP_SIGNING_INFO    0x0Au
#define ARKTCP_BLE_SMP_PUBLIC_KEY      0x0Cu
#define ARKTCP_BLE_SMP_DHKEY_CHECK     0x0Du

/** SMP 失败原因。 */
#define ARKTCP_BLE_SMP_ERR_PASSKEY      0x01u
#define ARKTCP_BLE_SMP_ERR_OOB          0x02u
#define ARKTCP_BLE_SMP_ERR_AUTH_REQ     0x03u
#define ARKTCP_BLE_SMP_ERR_CONFIRM      0x04u
#define ARKTCP_BLE_SMP_ERR_PAIRING_NSUP 0x05u
#define ARKTCP_BLE_SMP_ERR_KEY_SIZE     0x06u
#define ARKTCP_BLE_SMP_ERR_CMD_NSUP     0x07u
#define ARKTCP_BLE_SMP_ERR_UNSPEC       0x08u
#define ARKTCP_BLE_SMP_ERR_REPEATED     0x09u
#define ARKTCP_BLE_SMP_ERR_INVALID_PARAM 0x0Au
#define ARKTCP_BLE_SMP_ERR_DHKEY_CHECK  0x0Bu
#define ARKTCP_BLE_SMP_ERR_NUMERIC_CMP  0x0Cu

/** IO 能力。 */
#define ARKTCP_BLE_IO_DISPLAY_ONLY   0x00u
#define ARKTCP_BLE_IO_DISPLAY_YESNO  0x01u
#define ARKTCP_BLE_IO_KEYBOARD_ONLY  0x02u
#define ARKTCP_BLE_IO_NO_INPUT       0x03u
#define ARKTCP_BLE_IO_KEYBOARD_DISP  0x04u

/** 认证要求位。 */
#define ARKTCP_BLE_SMP_AUTH_BONDING   0x01u
#define ARKTCP_BLE_SMP_AUTH_MITM      0x04u
#define ARKTCP_BLE_SMP_AUTH_SC       0x08u
#define ARKTCP_BLE_SMP_AUTH_KEYPRESS 0x10u

/** 密钥分发位。 */
#define ARKTCP_BLE_SMP_KD_ENC  0x01u
#define ARKTCP_BLE_SMP_KD_ID   0x02u
#define ARKTCP_BLE_SMP_KD_SIGN 0x04u
#define ARKTCP_BLE_SMP_KD_LINK 0x08u

/** 配对角色。 */
#define ARKTCP_BLE_SMP_ROLE_INIT 1u
#define ARKTCP_BLE_SMP_ROLE_RESP 0u

/** 常用 UUID16。 */
#define ARKTCP_BLE_UUID_PRIMARY_SERVICE 0x2800u
#define ARKTCP_BLE_UUID_CHARACTERISTIC  0x2803u
#define ARKTCP_BLE_UUID_CCCD            0x2902u

#define ARKTCP_BLE_ADV_DATA_MAX 31u
/** HCI 单包发送缓冲长度（含 4 字节 H4/ACL 头）。 */
#define ARKTCP_BLE_HCI_MAX      260u
#define ARKTCP_BLE_ADDR_LEN     6u
#define ARKTCP_BLE_NAME_MAX     32u

/* ---------------------------------------------------------------- */
/* 数据结构                                                          */
/* ---------------------------------------------------------------- */

/** HCI 驱动：输出完整 H4 包（首字节为包类型）。 */
typedef struct {
    arktcp_err_t (*tx)(void *arg, const uint8_t *pkt, uint16_t len);
} arktcp_ble_driver_t;

/** 扫描结果。 */
typedef struct {
    uint8_t addr[ARKTCP_BLE_ADDR_LEN];
    uint8_t addr_type;
    uint8_t adv_type;
    int8_t rssi;
    uint8_t name_len;
    char name[ARKTCP_BLE_NAME_MAX + 1u];
    uint16_t uuid16;
    uint8_t has_uuid;
    /* BLE 5.0 扩展广播字段（传统广播报告保持 0）。 */
    uint16_t event_props;      /**< ARKTCP_BLE_EADV_* 位 */
    uint16_t per_adv_interval; /**< 周期广播间隔（1.25ms 单位，0=无） */
    uint8_t sid;               /**< 广播集 ID */
    uint8_t data_status;       /**< ARKTCP_BLE_EADV_DATA_* */
    uint8_t ext;               /**< 1 = 来自扩展广播报告 */
} arktcp_ble_adv_report_t;

/** 连接槽。 */
typedef struct {
    uint16_t handle;
    uint8_t addr[ARKTCP_BLE_ADDR_LEN];
    uint8_t addr_type;
    uint16_t mtu;
    uint8_t used;
    uint8_t master;         /* 1 = 本端为 LE Central */
    uint8_t encrypted;
} arktcp_ble_conn_t;

/** GATT 服务端属性。 */
typedef struct {
    uint16_t handle;
    uint16_t uuid16;
    const uint8_t *uuid128;
    uint8_t perms;
    uint8_t *value;
    uint16_t value_len;
    uint16_t value_cap;
    /** 可选：读回调（优先于 value 缓冲）。 */
    arktcp_err_t (*read)(void *arg, uint16_t handle, uint8_t *buf,
                         uint16_t cap, uint16_t *out_len);
    /** 可选：写回调。 */
    arktcp_err_t (*write)(void *arg, uint16_t handle, const uint8_t *data,
                          uint16_t len);
    void *arg;
} arktcp_ble_attr_t;

/** 绑定信息（对端身份 + 密钥）。 */
typedef struct {
    uint8_t addr[ARKTCP_BLE_ADDR_LEN];
    uint8_t addr_type;
    uint8_t key_size;
    uint8_t lesc;
    uint8_t authenticated;
    uint8_t ltk[16];
    uint8_t ediv[2];
    uint8_t rand[8];
    uint8_t irk[16];
    uint8_t csrk[16];
    uint8_t have_ltk;
    uint8_t have_irk;
    uint8_t have_csrk;
} arktcp_ble_bond_t;

/** SMP 配置。 */
typedef struct {
    uint8_t io_cap;        /**< 本端 IO 能力 ARKTCP_BLE_IO_* */
    uint8_t auth_req;      /**< 认证要求位（BONDING/MITM/SC） */
    uint8_t max_key_size;  /**< 7..16，默认 16 */
    uint8_t init_keys;     /**< 本端作为发起者时分发的密钥位 */
    uint8_t resp_keys;     /**< 本端作为响应者时分发的密钥位 */
    /** 安全随机源（buf 填 len 字节）。为 NULL 时退回 arktcp_rand()，
     *  仅适合测试；量产必须提供硬件/OS 随机数。 */
    void (*rng)(void *arg, uint8_t *buf, uint32_t len);
    void *rng_arg;
} arktcp_ble_smp_cfg_t;

/** 事件回调。 */
typedef struct {
    void (*on_state)(void *arg, uint8_t state);
    void (*on_conn)(void *arg, const arktcp_ble_conn_t *conn);
    void (*on_disconn)(void *arg, uint16_t handle, uint8_t reason);
    void (*on_adv)(void *arg, const arktcp_ble_adv_report_t *r);
    /** ATT 客户端收到响应/通知（opcode 为 ATT 操作码，data 为参数）。 */
    void (*on_att)(void *arg, uint16_t handle, uint8_t opcode,
                   const uint8_t *data, uint16_t len);
#if ARKTCP_CFG_BLE_SMP
    /** 需要用户输入 passkey（numeric 非 0 表示 LESC 数值比较，passkey
     *  即 6 位数字）。 */
    void (*on_smp_passkey)(void *arg, uint16_t handle, uint32_t passkey,
                           uint8_t numeric);
    /** 配对完成并产生绑定信息。 */
    void (*on_smp_complete)(void *arg, uint16_t handle,
                            const arktcp_ble_bond_t *bond);
    /** 配对失败（reason 为 ARKTCP_BLE_SMP_ERR_*）。 */
    void (*on_smp_failed)(void *arg, uint16_t handle, uint8_t reason);
#endif
#if ARKTCP_CFG_BLE_EXT_ADV
    /** 扩展广播报告：r 为解析后的报告，data/len 为（重组后的）原始
     *  广播数据；未设置时退化为逐个分片的 on_adv 回调。 */
    void (*on_ext_adv)(void *arg, const arktcp_ble_adv_report_t *r,
                       const uint8_t *data, uint16_t len);
    /** 周期广播同步建立（status=0）或丢失（status=1）。 */
    void (*on_per_adv_sync)(void *arg, uint16_t sync_handle, uint8_t status);
    /** 周期广播数据（已按 data_status 重组）。 */
    void (*on_per_adv)(void *arg, uint16_t sync_handle, int8_t rssi,
                       const uint8_t *data, uint16_t len);
#endif
} arktcp_ble_cb_t;

/** 统计。 */
typedef struct {
    uint32_t cmds;
    uint32_t events;
    uint32_t acl_in;
    uint32_t acl_out;
    uint32_t att_reqs;
    uint32_t att_errs;
    uint32_t notify;
    uint32_t indicate;
    uint32_t scan_reports;
    uint32_t connects;
    uint32_t disconnects;
    uint32_t retries;
    uint32_t timeouts;
    uint32_t dropped;
    uint32_t ext_adv_reports;
    uint32_t per_adv_reports;
} arktcp_ble_stats_t;

/** 实例。 */
typedef struct {
    const arktcp_ble_driver_t *drv;
    void *drv_arg;
    arktcp_ble_cb_t cb;
    void *cb_arg;

    uint8_t state;
    uint8_t init_step;
    uint8_t local_addr[ARKTCP_BLE_ADDR_LEN];
    uint8_t local_addr_type;
    uint8_t retries;
    uint8_t advertising;
    uint8_t scanning;
    uint8_t scan_active;
    uint8_t scanning_rsp;      /* 主动扫描：正在等待 SCAN_RSP */
    uint32_t deadline_ms;

    uint16_t acl_mtu;          /* 控制器报文长度 */
    uint16_t acl_pkts;         /* 控制器可用报文数 */
    uint16_t mtu;              /* 本端 ATT MTU */
    uint16_t tx_opcode;        /* 最近发出的命令 opcode */
    uint8_t  tx_await;         /* 是否在等待该命令的完成事件 */

    arktcp_ble_conn_t conns[ARKTCP_CFG_BLE_CONN_MAX];

    arktcp_ble_attr_t attrs[ARKTCP_CFG_BLE_ATTR_MAX];
    uint16_t attr_count;
    uint16_t last_req_op;
    uint16_t last_req_handle;
    uint16_t ind_handle;
    uint8_t ind_pending;

    arktcp_ble_adv_report_t scan[ARKTCP_CFG_BLE_SCAN_MAX];
    uint8_t scan_count;

    uint8_t rxbuf[ARKTCP_CFG_BLE_ACL_MAX];
    uint16_t rx_len;
    uint16_t rx_handle;

    /** 最近一次发出的 HCI 命令字节（超时原样重发）。 */
    uint8_t txbuf[ARKTCP_BLE_HCI_MAX];
    uint16_t tx_len;
    /** 最近一次 rx/tmr 的时间戳，供事件内推进状态机使用。 */
    uint32_t now_ms;

    arktcp_ble_stats_t stats;
#if ARKTCP_CFG_BLE_SMP
    struct {
        arktcp_ble_smp_cfg_t cfg;
        uint8_t configured;
        uint8_t busy;
        uint8_t role;
        uint8_t state;
        uint8_t method;      /**< 配对方式 SMP_M_* */
        uint8_t round;       /**< passkey 轮次 */
        uint8_t npcfm;       /**< 已收到对端 confirm */
        uint8_t nprnd;       /**< 已收到对端 random */
        uint8_t failed;
        uint16_t handle;
        uint8_t lesc;
        uint8_t auth;
        uint8_t io_cap;
        uint8_t loc_keys;
        uint8_t peer_keys;
        uint8_t key_size;
        uint8_t peer_io_cap;
        uint8_t peer_auth;
        uint8_t peer_max_key;
        uint8_t peer_init_keys;
        uint8_t peer_resp_keys;
        uint8_t passkey_req;
        uint32_t numcmp;
        uint8_t peer_addr[ARKTCP_BLE_ADDR_LEN];
        uint8_t peer_addr_type;
        uint32_t passkey;
        uint8_t preq[7];
        uint8_t pres[7];
        uint8_t tk[16];
        uint8_t confirm_loc[16];
        uint8_t confirm_peer[16];
        uint8_t rand_loc[16];
        uint8_t rand_peer[16];
        uint8_t priv[32];
        uint8_t pub_loc[64];
        uint8_t pub_peer[64];
        uint8_t dhkey[32];
        uint8_t mackey[16];
        uint8_t ltk[16];
        uint8_t ediv[2];
        uint8_t rand_ltk[8];
        uint8_t irk[16];
        uint8_t csrk[16];
        arktcp_ble_bond_t bond;
        uint8_t have_ltk;
        uint8_t have_irk;
        uint8_t have_csrk;
        uint32_t deadline_ms;
        uint8_t retries;
    } smp;
    arktcp_ble_bond_t bonds[ARKTCP_CFG_BLE_BOND_MAX];
    uint8_t bond_count;
#endif
#if ARKTCP_CFG_BLE_EXT_ADV
    uint16_t ext_adv_on;      /**< 已使能广播集位图（句柄 0..15） */
    uint8_t ext_scanning;     /**< 扩展扫描已使能 */
    uint16_t ext_max_data;    /**< 控制器最大广播数据长度，0=未知 */
    uint8_t ext_rx_status;    /**< 扩展广播重组：上一片的状态 */
    uint8_t ext_rx_sid;
    uint8_t ext_rx_addr[ARKTCP_BLE_ADDR_LEN];
    uint8_t ext_rx_addr_type;
    uint16_t ext_rx_len;
    uint8_t ext_rx_buf[ARKTCP_CFG_BLE_EXT_ADV_MAX];
    uint8_t per_rx_status;    /**< 周期广播重组状态 */
    uint16_t per_handle;      /**< 当前周期同步句柄 */
    uint16_t per_len;
    uint8_t per_buf[ARKTCP_CFG_BLE_PER_ADV_MAX];
#endif
} arktcp_ble_t;

/* ---------------------------------------------------------------- */
/* 生命周期与传输                                                    */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_ble_init(arktcp_ble_t *ble,
                             const arktcp_ble_driver_t *drv, void *drv_arg,
                             const arktcp_ble_cb_t *cb, void *cb_arg);

void arktcp_ble_set_cb(arktcp_ble_t *ble, const arktcp_ble_cb_t *cb,
                       void *cb_arg);

/** 设置本端蓝牙地址（SMP 的地址认证需要；默认全 0/公共地址）。 */
void arktcp_ble_set_addr(arktcp_ble_t *ble, const uint8_t addr[6],
                         uint8_t addr_type);

/** 启动控制器初始化（Reset → 事件掩码 → 缓冲区大小）。 */
arktcp_err_t arktcp_ble_start(arktcp_ble_t *ble, uint32_t now_ms);

/** 送入一个完整 H4 包（首字节为包类型）。 */
arktcp_err_t arktcp_ble_rx(arktcp_ble_t *ble, const uint8_t *pkt, uint16_t len);

/** 周期推进：命令超时重发、初始化状态机。 */
void arktcp_ble_tmr(arktcp_ble_t *ble, uint32_t now_ms);

uint8_t arktcp_ble_state(const arktcp_ble_t *ble);
const char *arktcp_ble_state_str(uint8_t state);
const arktcp_ble_stats_t *arktcp_ble_get_stats(const arktcp_ble_t *ble);
arktcp_ble_conn_t *arktcp_ble_conn_by_handle(arktcp_ble_t *ble,
                                             uint16_t handle);

/* ---------------------------------------------------------------- */
/* GAP                                                               */
/* ---------------------------------------------------------------- */

/** 打开可连接广播；name 为 NULL 时不带名称。 */
arktcp_err_t arktcp_ble_adv_start(arktcp_ble_t *ble, const char *name,
                                  uint16_t uuid16, uint32_t now_ms);

arktcp_err_t arktcp_ble_adv_stop(arktcp_ble_t *ble);

/** 开始扫描（active 非 0 为主动扫描）。 */
arktcp_err_t arktcp_ble_scan_start(arktcp_ble_t *ble, int active,
                                   uint32_t now_ms);

arktcp_err_t arktcp_ble_scan_stop(arktcp_ble_t *ble);

uint8_t arktcp_ble_scan_count(const arktcp_ble_t *ble);
const arktcp_ble_adv_report_t *arktcp_ble_scan_get(const arktcp_ble_t *ble,
                                                   uint8_t index);

/** 发起 LE 连接。 */
arktcp_err_t arktcp_ble_connect(arktcp_ble_t *ble, const uint8_t addr[6],
                                uint8_t addr_type, uint32_t now_ms);

/** 断开连接。 */
arktcp_err_t arktcp_ble_disconnect(arktcp_ble_t *ble, uint16_t handle);

#if ARKTCP_CFG_BLE_EXT_ADV

/* BLE 5.0 扩展广播 / 周期广播 ------------------------------------- */

/** 周期广播同步状态。 */
#define ARKTCP_BLE_PER_SYNC_OK   0u
#define ARKTCP_BLE_PER_SYNC_LOST 1u

/** 配置扩展广播集参数（句柄 0..15）。props 为 ARKTCP_BLE_EADV_* 位，
 *  interval 单位为 0.625ms；tx_power 传 ARKTCP_BLE_TX_POWER_AUTO 表示不指定。 */
#define ARKTCP_BLE_TX_POWER_AUTO 0x7Fu
arktcp_err_t arktcp_ble_ext_adv_params(arktcp_ble_t *ble, uint8_t handle,
                                       uint16_t props, uint32_t interval_min,
                                       uint32_t interval_max,
                                       uint8_t primary_phy,
                                       uint8_t secondary_phy, uint8_t sid,
                                       uint8_t tx_power,
                                       uint8_t filter_policy);

/** 设置扩展广播数据（超过 HCI 命令长度上限时自动分片）。 */
arktcp_err_t arktcp_ble_ext_adv_data(arktcp_ble_t *ble, uint8_t handle,
                                     const uint8_t *data, uint16_t len);

/** 设置扩展扫描响应数据。 */
arktcp_err_t arktcp_ble_ext_scan_rsp(arktcp_ble_t *ble, uint8_t handle,
                                     const uint8_t *data, uint16_t len);

/** 使能/关闭扩展广播集（duration 单位 10ms，0 表示不超时）。 */
arktcp_err_t arktcp_ble_ext_adv_enable(arktcp_ble_t *ble, uint8_t handle,
                                       int enable, uint16_t duration,
                                       uint8_t max_events);

/** 读取控制器最大广播数据长度（结果经命令完成事件缓存到实例）。 */
arktcp_err_t arktcp_ble_ext_read_max_data(arktcp_ble_t *ble);

/** 扩展扫描（phy_mask 为 ARKTCP_BLE_PHY_* 位）。 */
arktcp_err_t arktcp_ble_ext_scan_start(arktcp_ble_t *ble, int active,
                                       uint16_t interval, uint16_t window,
                                       uint8_t phy_mask);

arktcp_err_t arktcp_ble_ext_scan_stop(arktcp_ble_t *ble);

/** 启动周期广播（interval 单位 1.25ms，须为 0x0006..0xFFFF）。 */
arktcp_err_t arktcp_ble_per_adv_start(arktcp_ble_t *ble, uint8_t handle,
                                      uint16_t interval,
                                      const uint8_t *data, uint16_t len);

arktcp_err_t arktcp_ble_per_adv_stop(arktcp_ble_t *ble, uint8_t handle);

/** 建立周期广播同步（sid + 广播方地址）。 */
arktcp_err_t arktcp_ble_per_adv_sync(arktcp_ble_t *ble, uint8_t sid,
                                     const uint8_t addr[ARKTCP_BLE_ADDR_LEN],
                                     uint8_t addr_type, uint16_t skip,
                                     uint16_t timeout);

arktcp_err_t arktcp_ble_per_adv_sync_cancel(arktcp_ble_t *ble);

/** 终止周期广播同步。 */
arktcp_err_t arktcp_ble_per_adv_sync_terminate(arktcp_ble_t *ble,
                                               uint16_t sync_handle);

/** 当前周期同步句柄；0 表示未同步。 */
uint16_t arktcp_ble_per_adv_sync_handle(const arktcp_ble_t *ble);

/** 控制器报告的最大广播数据长度；0 表示尚未读取。 */
uint16_t arktcp_ble_ext_max_data(const arktcp_ble_t *ble);

#endif /* ARKTCP_CFG_BLE_EXT_ADV */

/* ---------------------------------------------------------------- */
/* GATT 服务端                                                       */
/* ---------------------------------------------------------------- */

/** 追加一个属性；返回 0 表示成功，负值为错误码。 */
int arktcp_ble_attr_add(arktcp_ble_t *ble, const arktcp_ble_attr_t *attr);

/**
* 注册属性表：把调用方的属性表拷贝进栈内固定槽（handle 必须唯一）。
* 之后对属性的写入反映在栈内副本上，调用方原表不再被使用。
*/
arktcp_err_t arktcp_ble_attr_set_table(arktcp_ble_t *ble,
                                       arktcp_ble_attr_t *attrs,
                                       uint16_t count);

/** 发送通知（需要对应 attribute 的 NOTIFY 权限语义由调用方保证）。 */
arktcp_err_t arktcp_ble_gatt_notify(arktcp_ble_t *ble, uint16_t handle,
                                    uint16_t attr_handle,
                                    const uint8_t *data, uint16_t len);

/** 发送指示（需对端确认）。 */
arktcp_err_t arktcp_ble_gatt_indicate(arktcp_ble_t *ble, uint16_t handle,
                                      uint16_t attr_handle,
                                      const uint8_t *data, uint16_t len);

#if ARKTCP_CFG_BLE_GATTDB

/** GATT 数据库：单个特征描述。 */
typedef struct {
    uint16_t uuid16;        /**< 16 位 UUID；uuid128 非 NULL 时忽略 */
    const uint8_t *uuid128; /**< 128 位 UUID（小端字节序），可选 */
    uint8_t props;          /**< ARKTCP_BLE_PROP_* 位 */
    uint8_t perms;          /**< 值属性的 ARKTCP_BLE_PERM_* 位 */
    uint8_t *value;         /**< 值缓冲（可为 NULL，仅回调模式） */
    uint16_t value_len;     /**< 值初始长度 */
    uint16_t value_cap;     /**< 值缓冲容量 */
    arktcp_err_t (*read)(void *arg, uint16_t handle, uint8_t *buf,
                         uint16_t cap, uint16_t *out_len);
    arktcp_err_t (*write)(void *arg, uint16_t handle, const uint8_t *data,
                          uint16_t len);
    void *arg;
} arktcp_ble_gattdb_char_t;

/** GATT 数据库：单个服务描述。 */
typedef struct {
    uint16_t uuid16;        /**< 16 位服务 UUID；uuid128 非 NULL 时忽略 */
    const uint8_t *uuid128; /**< 128 位服务 UUID（小端字节序），可选 */
    const arktcp_ble_gattdb_char_t *chars;
    uint8_t char_count;
} arktcp_ble_gattdb_service_t;

/** GATT 数据库存储（调用方提供，避免动态内存）。 */
typedef struct {
    uint8_t svc_decl[ARKTCP_CFG_BLE_GATTDB_SVC_MAX][16];
    uint8_t char_decl[ARKTCP_CFG_BLE_GATTDB_CHAR_MAX][19];
    uint8_t cccd[ARKTCP_CFG_BLE_GATTDB_CHAR_MAX][2];
    uint16_t char_used;
    uint16_t cccd_used;
} arktcp_ble_gattdb_store_t;

/**
* 由服务/特征描述表自动生成 GATT 数据库属性：
*   0x2800 服务声明 -> 0x2803 特征声明 -> 特征值 ->（NOTIFY/INDICATE 时）
*   0x2902 CCCD。句柄从 first_handle 起连续分配，追加到当前属性表。
*
* @param out_next_handle 可选，返回下一个可用句柄。
*/
arktcp_err_t arktcp_ble_gattdb_build(arktcp_ble_t *ble,
                                     arktcp_ble_gattdb_store_t *store,
                                     const arktcp_ble_gattdb_service_t *svcs,
                                     uint8_t svc_count, uint16_t first_handle,
                                     uint16_t *out_next_handle);

/** 查找特征值句柄对应的 CCCD 句柄；未找到返回 0。 */
uint16_t arktcp_ble_gattdb_cccd(const arktcp_ble_t *ble,
                               uint16_t value_handle);

#endif /* ARKTCP_CFG_BLE_GATTDB */

/* ---------------------------------------------------------------- */
/* GATT 客户端                                                       */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_ble_gatt_mtu_req(arktcp_ble_t *ble, uint16_t handle,
                                     uint16_t mtu);

/** 发现全部主服务（0x2800）。 */
arktcp_err_t arktcp_ble_gatt_discover_services(arktcp_ble_t *ble,
                                               uint16_t handle);

/** 在 [start,end] 内发现特征（0x2803）。 */
arktcp_err_t arktcp_ble_gatt_discover_chars(arktcp_ble_t *ble,
                                            uint16_t handle, uint16_t start,
                                            uint16_t end);

arktcp_err_t arktcp_ble_gatt_read(arktcp_ble_t *ble, uint16_t handle,
                                  uint16_t attr_handle);

arktcp_err_t arktcp_ble_gatt_write(arktcp_ble_t *ble, uint16_t handle,
                                   uint16_t attr_handle, const uint8_t *data,
                                   uint16_t len, int with_response);

/** 写 CCCD 打开/关闭通知。 */
arktcp_err_t arktcp_ble_gatt_subscribe(arktcp_ble_t *ble, uint16_t handle,
                                       uint16_t cccd_handle, int enable);

/* ---------------------------------------------------------------- */
/* SMP 配对 / 绑定                                                   */
/* ---------------------------------------------------------------- */

#if ARKTCP_CFG_BLE_SMP

/** 设置 SMP 配置（在 arktcp_ble_start 之前或之后均可）。 */
arktcp_err_t arktcp_ble_smp_setup(arktcp_ble_t *ble,
                                  const arktcp_ble_smp_cfg_t *cfg);

/** 作为发起者向 handle 发起配对。 */
arktcp_err_t arktcp_ble_smp_pair(arktcp_ble_t *ble, uint16_t handle);

/** 以指定 LTK 发起链路加密（通常由绑定信息恢复时使用）。 */
arktcp_err_t arktcp_ble_smp_encrypt(arktcp_ble_t *ble, const uint8_t ltk[16],
                                    const uint8_t ediv[2],
                                    const uint8_t rand[8], uint16_t handle);

/** 注入用户输入的 passkey（0..999999）。 */
arktcp_err_t arktcp_ble_smp_passkey(arktcp_ble_t *ble, uint32_t passkey);

/** 中止当前配对。 */
void arktcp_ble_smp_cancel(arktcp_ble_t *ble);

/** 查询是否正在配对。 */
uint8_t arktcp_ble_smp_busy(const arktcp_ble_t *ble);

/** 绑定表查询。 */
uint8_t arktcp_ble_bond_count(const arktcp_ble_t *ble);
const arktcp_ble_bond_t *arktcp_ble_bond_get(const arktcp_ble_t *ble,
                                             uint8_t index);
/** 按地址查找绑定，未找到返回 NULL。 */
const arktcp_ble_bond_t *arktcp_ble_bond_find(const arktcp_ble_t *ble,
                                              const uint8_t addr[6],
                                              uint8_t addr_type);
/** 清空绑定表。 */
void arktcp_ble_bond_clear(arktcp_ble_t *ble);

#endif /* ARKTCP_CFG_BLE_SMP */

/* ---------------------------------------------------------------- */
/* 帧构造与解析工具                                                  */
/* ---------------------------------------------------------------- */

/** 构造 HCI 命令（含 H4 类型字节），返回长度。 */
int arktcp_ble_build_cmd(uint8_t *out, uint16_t cap, uint16_t opcode,
                         const uint8_t *params, uint8_t plen);

/** 构造 ATT 帧（L2CAP + ATT），返回长度。 */
int arktcp_ble_build_att(uint8_t *out, uint16_t cap, uint8_t opcode,
                         const uint8_t *params, uint16_t plen);

/** 解析广播数据：填名称与首个 16 位 UUID。 */
void arktcp_ble_parse_adv_data(const uint8_t *data, uint16_t len,
                               arktcp_ble_adv_report_t *out);

/** 构造基本广播数据（flags + 可选名称 + 可选 UUID16），返回长度。 */
int arktcp_ble_build_adv_data(uint8_t *out, uint16_t cap, const char *name,
                              uint16_t uuid16, int connectable);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_BLE_H */

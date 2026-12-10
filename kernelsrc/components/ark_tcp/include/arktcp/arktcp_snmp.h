/**
* @file arktcp_snmp.h
* @brief SNMP v2c agent（RFC 3416 / RFC 3584）：GET / GETNEXT / GETBULK，
*        以及 v2c Trap 发送。
*
* 设计：
*   - 自带极简 BER 编解码，不依赖 ASN.1 工具链、不做 SET（只读代理）；
*   - 对象表为静态槽位，支持三类注册：
*       1) 静态标量（字符串 / 整数 / OID / 计数器数值）；
*       2) 动态标量（get 回调，每次取值时计算，如 sysUpTime、计数器引用）；
*       3) 子树（get + next 回调，用于表格，如 ifTable）；
*   - 内置 MIB-II 的 system 组、interfaces 组（ifTable 标准列）、snmp 组
*     统计，其它 MIB 由应用通过 `arktcp_snmp_add*` 注册；
*   - 社区名默认 `ARKTCP_CFG_SNMP_COMMUNITY`（"public"）；支持 v2c 与
*     SNMPv3 USM（RFC 3414 / RFC 7860 / RFC 3826）：
*       - 安全级别 noAuthNoPriv / authNoPriv / authPriv；
*       - 认证 usmHMAC192SHA256AuthProtocol（HMAC-SHA-256 截断 24 字节）；
*       - 隐私 usmAesCfb128Protocol（AES-128-CFB，密钥本地化 RFC 3414 A.2）；
*       - 引擎发现（unknownEngineIDs）、时间窗口（notInTimeWindows）、
*         unknownUserNames / wrongDigests 均回 Report PDU；
*     v1 报文按 badVersion 计数丢弃；
*   - 响应缓冲单块静态内存，超长回 tooBig；不做分片重组（SNMP 报文都很小）。
*
* 使用：
*   arktcp_snmp_init();                 // arktcp_init() 已调用
*   arktcp_snmp_set_community("public");
*   arktcp_snmp_add(...);               // 可选，注册私有 MIB
*   arktcp_snmp_start();                // 绑定 UDP/161
*   ...
*   arktcp_snmp_send_trap(&mgr, 162, trap_oid, TRAP_OID_LEN, vbs, n);
*
* 限制：不做 SET、v1、通知确认（inform）、代理转发与 MIB 文件解析；
*       USM 仅实现 SHA-256 认证与 AES-128 隐私（不做 MD5/SHA-1/DES）；
*       GETBULK 的 max-repetitions 与请求 varbind 数共同受
*       `ARKTCP_CFG_SNMP_MAX_VBS` 约束。
*/
#ifndef ARKTCP_SNMP_H
#define ARKTCP_SNMP_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_SNMP_PORT      161u
#define ARKTCP_SNMP_TRAP_PORT 162u

/** 单个 OID 的最大子标识个数 */
#define ARKTCP_SNMP_OID_MAX 16

/** BER 标签（同时用作取值类型） */
typedef enum {
    ARKTCP_SNMP_INTEGER     = 0x02,
    ARKTCP_SNMP_OCTET_STRING = 0x04,
    ARKTCP_SNMP_NULL        = 0x05,
    ARKTCP_SNMP_OID         = 0x06,
    ARKTCP_SNMP_IPADDR      = 0x40,
    ARKTCP_SNMP_COUNTER32   = 0x41,
    ARKTCP_SNMP_GAUGE32     = 0x42,
    ARKTCP_SNMP_TIMETICKS   = 0x43,
    ARKTCP_SNMP_COUNTER64   = 0x46
} arktcp_snmp_type_t;

/** USM 认证协议 */
#define ARKTCP_SNMP_AUTH_NONE   0u
/** usmHMAC192SHA256AuthProtocol（RFC 7860），本地化密钥 32 字节，摘要截断 24 字节 */
#define ARKTCP_SNMP_AUTH_SHA256 1u

/** USM 隐私协议 */
#define ARKTCP_SNMP_PRIV_NONE   0u
/** usmAesCfb128Protocol（RFC 3826），使用本地化密钥前 16 字节 */
#define ARKTCP_SNMP_PRIV_AES128 1u

/** USM 引擎标识最大长度 */
#define ARKTCP_SNMP_ENGINE_ID_MAX 32u

/** 响应中的异常值类型（值内容为空） */
#define ARKTCP_SNMP_EXC_NO_SUCH_OBJECT   0x80u
#define ARKTCP_SNMP_EXC_NO_SUCH_INSTANCE 0x81u
#define ARKTCP_SNMP_EXC_END_OF_MIB_VIEW  0x82u

/** 对象取值。type 决定用哪个字段；未用字段忽略。 */
typedef struct arktcp_snmp_value {
    arktcp_snmp_type_t type;
    uint32_t u32;             /**< INTEGER / COUNTER32 / GAUGE32 / TIMETICKS / IPADDR */
    uint64_t u64;             /**< COUNTER64 */
    const uint8_t *str;       /**< OCTET_STRING 数据 */
    uint16_t str_len;
    const uint32_t *oid;      /**< OID 子标识 */
    uint8_t oid_len;
    uint8_t tmp[24];          /**< 动态字符串（如 ifDescr）的存放空间，
                                   取值回调可令 str 指向 tmp */
} arktcp_snmp_value_t;

/** 一个 varbind（Trap 发送与内部结果共用） */
typedef struct arktcp_snmp_vb {
    const uint32_t *oid;
    uint8_t oid_len;
    arktcp_snmp_value_t value;
} arktcp_snmp_vb_t;

/** 精确取值回调：命中返回 0 并填 val，未命中返回 -1。 */
typedef int (*arktcp_snmp_get_fn)(void *arg, const uint32_t *oid,
                                  uint8_t oid_len, arktcp_snmp_value_t *val);

/** 取下一个实例：返回严格大于 in 的最小对象，写入 out_oid/out_len/val；
 *  没有则返回 -1。实现必须按 OID 字典序推进。 */
typedef int (*arktcp_snmp_next_fn)(void *arg, const uint32_t *in,
                                   uint8_t in_len, uint32_t *out_oid,
                                   uint8_t *out_len, arktcp_snmp_value_t *val);

/** 统计 */
typedef struct arktcp_snmp_stats {
    uint32_t in_pkts;
    uint32_t out_pkts;
    uint32_t in_bad_version;
    uint32_t in_bad_community;
    uint32_t in_bad_pdu;       /**< ASN.1/PDU 解析失败 */
    uint32_t in_get;
    uint32_t in_getnext;
    uint32_t in_getbulk;
    uint32_t in_no_such;       /**< 请求了不存在的对象 */
    uint32_t out_too_big;
    uint32_t out_traps;
    uint32_t in_traps;         /**< 收到的 Trap（通常忽略） */
    uint32_t in_v3;            /**< 收到的 SNMPv3 报文 */
    uint32_t in_v3_unknown_user;
    uint32_t in_v3_auth_fail;  /**< 认证摘要不匹配 */
    uint32_t in_v3_decrypt_fail;
    uint32_t in_v3_not_in_window;
    uint32_t out_v3;           /**< 发出的 SNMPv3 响应/Trap */
    uint32_t out_reports;      /**< 发出的 Report PDU */
} arktcp_snmp_stats_t;

/** 初始化（幂等，会清空对象表并注册内置 MIB-II 组）。 */
arktcp_err_t arktcp_snmp_init(void);

/** 设置社区名（复制进内部缓冲，超长截断）。 */
arktcp_err_t arktcp_snmp_set_community(const char *community);

/** 设置 system 组的可写标量（保存指针，调用方保证生命周期）。 */
void arktcp_snmp_set_sysdescr(const char *s);
void arktcp_snmp_set_syscontact(const char *s);
void arktcp_snmp_set_sysname(const char *s);
void arktcp_snmp_set_syslocation(const char *s);

/** 注册静态标量对象：OCTET_STRING 用 data/len，OID 用 data（uint32 数组）/
 *  data_len（子标识个数），数值类型用 num。 */
arktcp_err_t arktcp_snmp_add(const uint32_t *oid, uint8_t oid_len,
                             arktcp_snmp_type_t type, const void *data,
                             uint16_t data_len, uint32_t num);

/** 注册「实时引用」数值对象：每次取值为 *ref。 */
arktcp_err_t arktcp_snmp_add_ref(const uint32_t *oid, uint8_t oid_len,
                                 arktcp_snmp_type_t type,
                                 const uint32_t *ref);

/** 注册动态标量（get 回调）。 */
arktcp_err_t arktcp_snmp_add_fn(const uint32_t *oid, uint8_t oid_len,
                                arktcp_snmp_get_fn get, void *arg);

/** 注册子树（表格）：base 为表根 OID。get 做实例精确匹配，next 做遍历。 */
arktcp_err_t arktcp_snmp_add_subtree(const uint32_t *base, uint8_t base_len,
                                     arktcp_snmp_get_fn get,
                                     arktcp_snmp_next_fn next, void *arg);

/** 移除所有应用注册的对象（内置 MIB 保留）。 */
void arktcp_snmp_clear(void);

/** 启动/停止代理（绑定/解绑 UDP/161）。 */
arktcp_err_t arktcp_snmp_start(void);
void arktcp_snmp_stop(void);
int arktcp_snmp_running(void);

/** 当前社区名（内部缓冲，便于测试）。 */
const char *arktcp_snmp_community(void);

/** 发送 v2c Trap：自动在 varbind 头部加入 sysUpTime.0 与 snmpTrapOID.0。 */
arktcp_err_t arktcp_snmp_send_trap(const arktcp_ip4_addr_t *dst,
                                   uint16_t port, const uint32_t *trap_oid,
                                   uint8_t trap_oid_len,
                                   const arktcp_snmp_vb_t *vbs,
                                   uint8_t nvbs);

/* ---------------------------------------------------------------- */
/* SNMPv3 USM                                                        */
/* ---------------------------------------------------------------- */

/**
 * 添加（或覆盖同名）USM 用户。口令按 RFC 3414 A.2 本地化到当前引擎标识，
 * 因此应在 arktcp_snmp_set_engine_id() 之后调用（引擎标识变更会自动重算）。
 * 口令长度须 >= 8 字符；auth_proto 为 ARKTCP_SNMP_AUTH_xxx，priv_proto 为
 * ARKTCP_SNMP_PRIV_xxx；priv 非 NONE 时 auth 也必须是 SHA256。
 *
 * 注意：内部保存口令原文用于引擎标识变更后的重新本地化，调用方可随后丢弃。
 */
arktcp_err_t arktcp_snmp_add_user(const char *name, uint8_t auth_proto,
                                  const char *auth_pass, uint8_t priv_proto,
                                  const char *priv_pass);

/** 移除全部 USM 用户。 */
void arktcp_snmp_clear_users(void);

/** 设置代理的 USM 引擎标识（5~32 字节）；未设置时使用基于 MAC 的默认值。 */
arktcp_err_t arktcp_snmp_set_engine_id(const uint8_t *id, uint8_t len);

/** 读取当前引擎标识与长度（返回内部缓冲，len 可空）。 */
const uint8_t *arktcp_snmp_engine_id(uint8_t *len);

/** 设置/读取引擎启动次数（snmpEngineBoots，默认 1，掉电保持由应用负责）。 */
void arktcp_snmp_set_engine_boots(uint32_t boots);
uint32_t arktcp_snmp_engine_boots(void);

/** 当前引擎时间（snmpEngineTime，秒）。 */
uint32_t arktcp_snmp_engine_time(void);

/**
 * 发送 SNMPv3 Trap（unconfirmed class）。user 为空或无该用户时退化为
 * noAuthNoPriv。自动插入 sysUpTime.0 与 snmpTrapOID.0 两个 varbind。
 */
arktcp_err_t arktcp_snmp_send_trap_v3(const arktcp_ip4_addr_t *dst,
                                      uint16_t port, const char *user,
                                      const uint32_t *trap_oid,
                                      uint8_t trap_oid_len,
                                      const arktcp_snmp_vb_t *vbs,
                                      uint8_t nvbs);

/** 只读统计与清零。 */
const arktcp_snmp_stats_t *arktcp_snmp_stats(void);
void arktcp_snmp_reset_stats(void);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_SNMP_H */

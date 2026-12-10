/**
* @file arktcp_lwm2m.h
* @brief OMA LwM2M 1.0/1.1 客户端（承载于内置 CoAP，RFC 7252）。
*
* 能力：
*   - 客户端发起的 Registration / Registration Update / De-registration
*     接口（POST /rd、POST /rd/{id}、DELETE /rd/{id}），解析服务端返回的
*     Location-Path 保存为后续更新/注销的路径；
*   - Bootstrap 接口（客户端发起 POST /bs?ep=、服务端发起 POST /bs、
*     DELETE /、Security/Server 对象写入、Bootstrap-Finish）；
*   - 面向服务端的管理接口（Device Management & Service Enablement）：
*     Read / Write / Execute / Discover / Create / Delete，按对象实例资源
*     路径（"obj/inst/res"）分派，支持对象/实例/资源三级操作；
*   - 载荷编码：text/plain(0)、TLV(11542)、SenML JSON(110) 读写，
*     content-format 由请求的 Accept / Content-Format 选项选择；
*   - Information Reporting：资源值变化时经 CoAP Observe/Notify 推送。
*
* 设计：
*   - 复用 arktcp_coap 的服务端（接收下行 DM 请求、Observe 通知）与客户端
*     （发起注册类请求）。`arktcp_lwm2m_start()` 会占用 CoAP 服务端实例，
*     因此同一端口上不应再运行自定义 CoAP 服务端；
*   - 对象以注册表形式登记：每个对象给出实例数与资源位图，读写执行统一下发
*     到应用回调；内置 Security(0)/Server(1)/Device(3) 最小对象可通过
*     `cfg.add_builtin` 自动登记；
*   - 纯静态内存，无 malloc；状态机 IDLE→REGISTERING→REGISTERED（定时更新）。
*
* 用法：
*   arktcp_lwm2m_cfg_t c; memset(&c,0,sizeof(c));
*   c.server_ip = server; c.server_port = 5683; c.local_port = 5683;
*   strcpy(c.endpoint, "urn:imei:123");
*   c.lifetime_s = 300; c.add_builtin = 1;
*   arktcp_lwm2m_start(&c);
*   // 变更某资源后：
*   arktcp_lwm2m_notify(3, 0, 9);
*/
#ifndef ARKTCP_LWM2M_H
#define ARKTCP_LWM2M_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/** LwM2M 默认端口（此处表示本地服务端口；服务器口由 cfg 指定）。 */
#define ARKTCP_LWM2M_PORT 5683u

/** 常用对象 ID。 */
#define ARKTCP_LWM2M_OBJ_SECURITY 0u
#define ARKTCP_LWM2M_OBJ_SERVER   1u
#define ARKTCP_LWM2M_OBJ_DEVICE   3u
#define ARKTCP_LWM2M_OBJ_CONN_MON 4u
#define ARKTCP_LWM2M_OBJ_FIRMWARE 5u
#define ARKTCP_LWM2M_OBJ_LOCATION 6u

/** 回调操作类型。 */
#define ARKTCP_LWM2M_OP_READ   0u
#define ARKTCP_LWM2M_OP_WRITE  1u
#define ARKTCP_LWM2M_OP_EXEC   2u
#define ARKTCP_LWM2M_OP_CREATE 3u
#define ARKTCP_LWM2M_OP_DELETE 4u

/** LwM2M 常用 Content-Format。 */
#define ARKTCP_LWM2M_CT_TEXT       0u      /**< text/plain */
#define ARKTCP_LWM2M_CT_LINK       40u     /**< application/link-format */
#define ARKTCP_LWM2M_CT_OPAQUE     42u     /**< application/octet-stream */
#define ARKTCP_LWM2M_CT_TLV        11542u  /**< application/vnd.oma.lwm2m+tlv */
#define ARKTCP_LWM2M_CT_SENML_JSON 110u    /**< application/senml+json */

/** 非法/未知实例或资源哨兵。 */
#define ARKTCP_LWM2M_INVALID 0xFFFFu

/**
 * 对象回调。返回 0 表示成功，负值表示失败（由模块映射为 4.00/4.05）。
 *   READ  ：填充 out/out_len/out_fmt；
 *   WRITE ：读取 in/in_len（文本或二进制）；
 *   EXEC  ：执行动作（如 reboot / registration update trigger）；
 *   CREATE：在对象上创建实例（inst 为新实例号），可忽略 out；
 *   DELETE：删除实例。
 */
typedef int (*arktcp_lwm2m_handler_fn)(uint16_t obj, uint16_t inst,
                                       uint16_t res, uint8_t op,
                                       const uint8_t *in, uint16_t in_len,
                                       uint8_t *out, uint16_t out_cap,
                                       uint16_t *out_len, uint8_t *out_fmt,
                                       void *arg);

/** 对象登记项。 */
typedef struct arktcp_lwm2m_obj {
    uint16_t obj_id;            /**< 对象 ID */
    uint16_t num_instances;     /**< 现有实例数；实例号 0..num_instances-1 */
    uint64_t res_mask;          /**< bit i 置位表示资源 i 存在（0..63） */
    arktcp_lwm2m_handler_fn handler; /**< 读写执行回调（不可为空） */
    void *arg;                  /**< 回调私有参数 */
} arktcp_lwm2m_obj_t;

/** 启动配置。成员为 0 时取默认值。 */
typedef struct arktcp_lwm2m_cfg {
    arktcp_ip4_addr_t server_ip;  /**< LwM2M 服务器地址 */
    uint16_t server_port;         /**< 服务器端口（0 取 5683） */
    uint16_t local_port;          /**< 本地 CoAP 服务端口（0 取 5683） */
    char endpoint[ARKTCP_CFG_LWM2M_ENDPOINT_MAX]; /**< Endpoint 名 */
    uint32_t lifetime_s;          /**< 生命周期秒（0 取默认） */
    const char *manufacturer;     /**< 内置 Device/M 制造商（可空） */
    const char *model;            /**< 内置 Device 型号 */
    const char *serial;           /**< 内置 Device 序列号 */
    const char *fw_version;       /**< 内置 Device 固件版本 */
    uint8_t binding;              /**< 'U'（UDP）等；0 取 'U' */
    uint8_t add_builtin;          /**< 非 0：自动登记 Security/Server/Device */
    uint8_t secure;               /**< 非 0：用 coaps://（DTLS）承载注册与管理 */
    uint8_t verify;               /**< coaps 证书策略（PSK 通常为 0） */
    const char *psk_identity;     /**< secure 时的 PSK identity（可空） */
    const uint8_t *psk;           /**< secure 时的 PSK 密钥 */
    uint16_t psk_len;             /**< PSK 长度 */
    arktcp_ip4_addr_t bootstrap_ip; /**< Bootstrap 服务器地址（0 表示未配置） */
    uint16_t bootstrap_port;      /**< Bootstrap 服务器端口（0 取 5683） */
    uint8_t bootstrap;            /**< 非 0：启动后先走客户端发起式引导，再注册 */
} arktcp_lwm2m_cfg_t;

/** 客户端状态。 */
typedef enum arktcp_lwm2m_state {
    ARKTCP_LWM2M_STATE_IDLE = 0,
    ARKTCP_LWM2M_STATE_REGISTERING,
    ARKTCP_LWM2M_STATE_REGISTERED,
    ARKTCP_LWM2M_STATE_UPDATING,
    ARKTCP_LWM2M_STATE_DEREGISTERING,
    ARKTCP_LWM2M_STATE_BOOTSTRAPPING
} arktcp_lwm2m_state_t;

/** 统计。 */
typedef struct arktcp_lwm2m_stats {
    uint32_t registrations;    /**< 成功的注册次数 */
    uint32_t updates;          /**< 成功的更新次数 */
    uint32_t deregistrations;  /**< 成功的注销次数 */
    uint32_t reg_errors;       /**< 注册失败 */
    uint32_t update_errors;    /**< 更新失败 */
    uint32_t dm_requests;      /**< 收到的下行 DM 请求 */
    uint32_t dm_reads;         /**< Read */
    uint32_t dm_writes;        /**< Write */
    uint32_t dm_execs;         /**< Execute */
    uint32_t dm_discovers;     /**< Discover */
    uint32_t dm_errors;        /**< DM 处理失败 */
    uint32_t notifications;    /**< 已发送通知 */
    uint32_t bootstraps;       /**< 成功的引导次数 */
    uint32_t bootstrap_errors; /**< 引导失败/超时 */
    uint32_t dm_tlv;           /**< TLV 编解码处理次数 */
    uint32_t dm_senml;         /**< SenML JSON 编解码处理次数 */
} arktcp_lwm2m_stats_t;

/** 初始化/复位（幂等；arktcp_init() 已调用则无需重复）。 */
arktcp_err_t arktcp_lwm2m_init(void);

/** 启动：登记对象、启动 CoAP 服务端并立即发起首次注册。 */
arktcp_err_t arktcp_lwm2m_start(const arktcp_lwm2m_cfg_t *cfg);

/** 停止：注销（尽力）、关闭 CoAP 服务端。 */
void arktcp_lwm2m_stop(void);

/** 是否运行中。 */
int arktcp_lwm2m_running(void);

/** 是否已注册。 */
int arktcp_lwm2m_registered(void);

/** 当前状态。 */
arktcp_lwm2m_state_t arktcp_lwm2m_state(void);

/** 登记一个对象（须在 start 前；或运行中追加）。 */
arktcp_err_t arktcp_lwm2m_add_object(const arktcp_lwm2m_obj_t *obj);

/** 主动发起注册（start 会自动调用一次）。 */
arktcp_err_t arktcp_lwm2m_register(void);

/** 主动发起注册更新。 */
arktcp_err_t arktcp_lwm2m_update(void);

/** 主动发起注销。 */
arktcp_err_t arktcp_lwm2m_deregister(void);

/** 资源值变化时推送 Observe 通知（读回调取值）。 */
arktcp_err_t arktcp_lwm2m_notify(uint16_t obj, uint16_t inst, uint16_t res);

/** 客户端发起式 Bootstrap（POST /bs?ep=...；需 cfg/bootstrap_ip）。 */
arktcp_err_t arktcp_lwm2m_bootstrap(void);

/** 是否处于 Bootstrap 引导过程。 */
int arktcp_lwm2m_bootstrapping(void);

/**
 * 应用引导结果并转入注册（Bootstrap-Finish 通常由服务端 POST /bs 触发；
 * 也可由应用在引导超时/自行完成后调用）。
 */
arktcp_err_t arktcp_lwm2m_bootstrap_done(void);

/** 运行时修改生命周期（秒）。 */
void arktcp_lwm2m_set_lifetime(uint32_t s);

/** 当前注册 Location-Path（"rd/xxxx"；未注册返回空串）。 */
const char *arktcp_lwm2m_location(void);

/** 取统计。 */
void arktcp_lwm2m_stats(arktcp_lwm2m_stats_t *out);

/** 定时入口（由 arktcp_tmr 调用）。 */
void arktcp_lwm2m_tmr(uint32_t now_ms);

/** secure 模式下当前 coaps 会话（未启用返回 NULL）。 */
struct arktcp_coaps *arktcp_lwm2m_coaps(void);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_LWM2M_H */

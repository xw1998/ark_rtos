/**
* @file arktcp_mdns.h
* @brief mDNS/DNS-SD 响应器 + 浏览器（RFC 6762 / RFC 6763，.local 域，IPv4 + IPv6）。
*
* 设计：
*   - 在 5353 端口加入 224.0.0.251 / ff02::fb，应答 A / AAAA / PTR / SRV / TXT 查询；
*   - 主机名 + 若干服务（实例名 + 服务类型 + 端口 + TXT），全部静态槽位；
*   - 复用的 DNS 报文编解码：名字支持压缩指针、大小写不敏感匹配；
*   - QU（单播应答位）置位的查询回单播，其余回组播；
*   - announce() 先按 RFC 6762 §8.1 发 3 次探针（间隔 250 ms），无冲突再公告
*     （A/AAAA/PTR/SRV/TXT 全量），并自动重发 2 次；检测到冲突自动改名
*     “<host>-N” 并重新探测（受 ARKTCP_CFG_MDNS_PROBE 控制）；
*   - 已知答案抑制（RFC 6762 §7.1）：查询携带的 Answer 区里已有的 A/AAAA
*     记录不再重复回送；
*   - DNS-SD 浏览器：browse_start() 发起 PTR 查询，随后对每个实例补查
*     SRV/TXT/A/AAAA，命中结果通过回调上报。
*
* 不支持：代理应答（responder 只为本地记录作答）、mDNS 缓存 TTL 老化
* （浏览器结果只上报存在/更新，不做过期删除通知）。
*/
#ifndef ARKTCP_MDNS_H
#define ARKTCP_MDNS_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_MDNS_PORT 5353u
/** DNS-SD 服务类型枚举名字 */
#define ARKTCP_MDNS_SERVICE_ENUM "_services._dns-sd._udp.local"

/** 浏览器结果事件 */
#define ARKTCP_MDNS_EV_FOUND   1u   /**< 新实例出现（可能尚无详情） */
#define ARKTCP_MDNS_EV_UPDATED 2u   /**< 实例详情（端口/主机/地址/TXT）更新 */

typedef struct {
    uint32_t queries;    /**< 收到的查询数 */
    uint32_t responses;  /**< 发出的应答数 */
    uint32_t announces;  /**< 发出的公告数 */
    uint32_t probes;     /**< 发出的探针数 */
    uint32_t conflicts;  /**< 检测到的名字冲突数 */
    uint32_t drops;      /**< 丢弃的非法/超长报文 */
} arktcp_mdns_stats_t;

/** DNS-SD 浏览结果。 */
typedef struct {
    uint8_t event;                                /**< ARKTCP_MDNS_EV_* */
    char service[ARKTCP_CFG_MDNS_NAME_MAX];       /**< 服务类型，如 "_http._tcp" */
    char instance[ARKTCP_CFG_MDNS_NAME_MAX];      /**< 实例名，如 "ARK Web 1" */
    char host[ARKTCP_CFG_MDNS_NAME_MAX];          /**< SRV 目标主机名（不含 .local） */
    uint16_t port;                                /**< SRV 端口（0 表示未知） */
    arktcp_ip4_addr_t addr;                       /**< A 记录地址 */
    uint8_t has_addr;
    arktcp_ip6_addr_t addr6;                      /**< AAAA 记录地址 */
    uint8_t has_addr6;
    char txt[ARKTCP_CFG_MDNS_NAME_MAX];           /**< 首条 TXT 字符串 */
} arktcp_mdns_result_t;

typedef void (*arktcp_mdns_result_cb_t)(const arktcp_mdns_result_t *r,
                                       void *arg);

/** 初始化（幂等，清空主机名与已注册服务）。 */
arktcp_err_t arktcp_mdns_init(void);

/**
* @brief 设置主机名（不含 ".local" 后缀）。
* @param name 例如 "ark-board"；NULL 表示取消应答
*/
arktcp_err_t arktcp_mdns_set_hostname(const char *name);

/** 当前主机名（可能是冲突改名后的 “ark-board-2”），未设置为 NULL。 */
const char *arktcp_mdns_hostname(void);

/**
* @brief 指定 A 记录地址；不设置时取第一个网卡的地址。
*/
arktcp_err_t arktcp_mdns_set_ip(const arktcp_ip4_addr_t *ip);

/**
* @brief 指定 AAAA 记录地址；不设置时不发 AAAA。
*        ARKTCP_CFG_IP6=0 时返回 ERR_AFNOSUPPORT。
*/
arktcp_err_t arktcp_mdns_set_ip6(const arktcp_ip6_addr_t *ip);

/**
* @brief 注册服务。
* @param instance 实例名，例如 "ARK Web 1"（不含服务类型）
* @param service  服务类型，例如 "_http._tcp"（可带或不带 ".local"）
* @param port     服务端口
* @param txt      TXT 记录内容（形如 "path=/x"，单条字符串），可为 NULL
*/
arktcp_err_t arktcp_mdns_add_service(const char *instance,
                                     const char *service, uint16_t port,
                                     const char *txt);

/** 注销服务；找不到返回 ERR_NOTFOUND。 */
arktcp_err_t arktcp_mdns_del_service(const char *instance,
                                     const char *service);

/**
* @brief 开始公告：先探测（若启用），再立即公告并安排 2 次重发。
*        探测/重发都由 arktcp_mdns_tmr() 推进。
*/
arktcp_err_t arktcp_mdns_announce(void);

/** 周期处理：探针、公告重发、浏览器查询刷新。 */
void arktcp_mdns_tmr(uint32_t now_ms);

/**
* @brief 启动 DNS-SD 浏览。
* @param service 服务类型，如 "_http._tcp"（可带 .local）
* @param cb      结果回调（在协议栈上下文中执行，不得阻塞）
*/
arktcp_err_t arktcp_mdns_browse_start(const char *service,
                                      arktcp_mdns_result_cb_t cb, void *arg);

/** 停止浏览；找不到返回 ERR_NOTFOUND。 */
arktcp_err_t arktcp_mdns_browse_stop(const char *service);

/** 读取统计。 */
void arktcp_mdns_stats(arktcp_mdns_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_MDNS_H */

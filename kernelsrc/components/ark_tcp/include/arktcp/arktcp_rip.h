/**
* @file arktcp_rip.h
* @brief RIP 动态路由：RIP v2（RFC 2453，IPv4/UDP 520）与 RIPng（RFC 2080，
*        IPv6/UDP 521）。
*
* 覆盖的能力：
*   - Request / Response 两种命令；收到 Request 时回送整表（含直连网段）；
*   - 周期更新（默认 30 s）与路由变化触发的触发更新（默认最小间隔 1 s）；
*   - 路由超时（默认 180 s）后从转发表摘除，并继续以 metric 16 通告
*     一段垃圾收集期（默认 120 s），期间收到新信息可复活；
*   - 水平分割（split horizon）与毒性逆转（poison reverse），按接口配置；
*   - 直连网段以 metric 1 通告；学习到的路由 metric 逐跳 +1，超过 15 视为
*     不可达（16）；
*   - RIP v2 明文认证（RFC 2453 §4.1，AFI=0xFFFF/类型 2），可按接口配置密码；
*   - RIPng 的下一跳 RTE 解析，通告时使用「以本机为下一跳」的隐式形式；
*   - 学习结果直接落到 arktcp_route4/route6 静态路由表，转发路径无需改动。
*
* 移植要点：全部状态为静态内存，无动态分配、无浮点、无任务；只依赖
* arktcp_udp / arktcp_udp6 / arktcp_route / arktcp_igmp / arktcp_mld。
*
* 典型用法（裸机主循环）：
*   arktcp_rip_init();
*   arktcp_rip_if_add(netif, ARKTCP_RIP_SPLIT_POISON);
*   arktcp_rip_start();          // 绑定 UDP/520 与 UDP/521
*   // 之后由 arktcp_tmr() 自动推进 arktcp_rip_tmr()
*/
#ifndef ARKTCP_RIP_H
#define ARKTCP_RIP_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_RIP_PORT   520u   /**< RIP v2（RFC 2453） */
#define ARKTCP_RIPNG_PORT 521u   /**< RIPng（RFC 2080） */

/** 水平分割模式 */
#define ARKTCP_RIP_SPLIT_OFF     0u  /**< 关闭：原样通告 */
#define ARKTCP_RIP_SPLIT_HORIZON 1u  /**< 水平分割：不向学习接口回送 */
#define ARKTCP_RIP_SPLIT_POISON  2u  /**< 毒性逆转：回送但 metric = 16 */
#define ARKTCP_RIP_SPLIT_DEFAULT 0xFFu /**< 使用 ARKTCP_CFG_RIP_SPLIT 默认值 */

#if ARKTCP_CFG_RIP

typedef struct {
    uint32_t updates_sent;    /**< 已发送的 Response 报文数（周期 + 触发 + 应答） */
    uint32_t updates_recv;    /**< 收到的合法 Response 报文数 */
    uint32_t requests_recv;   /**< 收到的合法 Request 报文数 */
    uint32_t routes_learned;  /**< 新增/更新的路由次数 */
    uint32_t routes_expired;  /**< 因超时转入不可达的次数 */
    uint32_t routes_dropped;  /**< 因表满或安装失败被丢弃的路由数 */
    uint32_t bad_packets;     /**< 版本/长度/认证/条目非法的报文数 */
} arktcp_rip_stats_t;

/** 初始化/复位模块状态（幂等；清空接口配置与已学路由，不动端口）。 */
arktcp_err_t arktcp_rip_init(void);

/** 把网卡加入 RIP。split 取 ARKTCP_RIP_SPLIT_xxx，或
 *  ARKTCP_RIP_SPLIT_DEFAULT 使用 ARKTCP_CFG_RIP_SPLIT；重复添加视为更新配置。
 *  加入时会订阅 224.0.0.9 / ff02::9 组播。 */
arktcp_err_t arktcp_rip_if_add(arktcp_netif_t *netif, uint8_t split);

/** 从 RIP 移除网卡，并撤销经由该网卡学到的路由。 */
arktcp_err_t arktcp_rip_if_del(arktcp_netif_t *netif);

/** 配置某接口的 RIP v2 明文认证密码（1..16 字节）；password 为 NULL 或空串
 *  表示关闭认证。超过 16 字节按 16 截断。 */
arktcp_err_t arktcp_rip_if_set_auth(arktcp_netif_t *netif,
                                    const char *password);

/** 启动：绑定 UDP/520 与 UDP/521，并按周期发更新。重复调用幂等。 */
arktcp_err_t arktcp_rip_start(void);

/** 停止并释放端口、退订组播、清空路由。 */
void arktcp_rip_stop(void);

/** 是否已启动。 */
int arktcp_rip_running(void);

/** 触发一次更新（可立即调用；内部受最小间隔限制，由 tmr 发出发送）。 */
void arktcp_rip_trigger(void);

/** 定时入口：周期更新、触发更新、路由超时与垃圾回收。
 *  arktcp_tmr() 会自动调用，无需应用直接调用。 */
void arktcp_rip_tmr(uint32_t now_ms);

/** 当前已学习路由条数（IPv4 + IPv6）。 */
uint8_t arktcp_rip_route_count(void);

/** 当前参与 RIP 的接口数。 */
uint8_t arktcp_rip_if_count(void);

void arktcp_rip_stats(arktcp_rip_stats_t *out);
void arktcp_rip_reset_stats(void);

#else /* !ARKTCP_CFG_RIP */

typedef struct {
    uint32_t updates_sent;
    uint32_t updates_recv;
    uint32_t requests_recv;
    uint32_t routes_learned;
    uint32_t routes_expired;
    uint32_t routes_dropped;
    uint32_t bad_packets;
} arktcp_rip_stats_t;

static inline arktcp_err_t arktcp_rip_init(void) { return ARKTCP_ERR_OK; }
static inline arktcp_err_t arktcp_rip_if_add(arktcp_netif_t *netif,
                                             uint8_t split)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(split);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_err_t arktcp_rip_if_del(arktcp_netif_t *netif)
{
    ARKTCP_UNUSED(netif);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_err_t arktcp_rip_if_set_auth(arktcp_netif_t *netif,
                                                  const char *password)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(password);
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline arktcp_err_t arktcp_rip_start(void)
{
    return ARKTCP_ERR_AFNOSUPPORT;
}
static inline void arktcp_rip_stop(void) { }
static inline int arktcp_rip_running(void) { return 0; }
static inline void arktcp_rip_trigger(void) { }
static inline void arktcp_rip_tmr(uint32_t now_ms) { ARKTCP_UNUSED(now_ms); }
static inline uint8_t arktcp_rip_route_count(void) { return 0; }
static inline uint8_t arktcp_rip_if_count(void) { return 0; }
static inline void arktcp_rip_stats(arktcp_rip_stats_t *out)
{
    if (out != NULL) {
        out->updates_sent = 0;
        out->updates_recv = 0;
        out->requests_recv = 0;
        out->routes_learned = 0;
        out->routes_expired = 0;
        out->routes_dropped = 0;
        out->bad_packets = 0;
    }
}
static inline void arktcp_rip_reset_stats(void) { }

#endif /* ARKTCP_CFG_RIP */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_RIP_H */

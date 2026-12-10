/**
* @file arktcp_netif.h
* @brief 网络接口。一个 netif 对应一块网卡，向下调用驱动的 linkoutput，
*        向上把收到的整帧交给以太网输入。
*/
#ifndef ARKTCP_NETIF_H
#define ARKTCP_NETIF_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"

#ifdef __cplusplus
extern "C" {
#endif

struct arktcp_netif;

typedef struct arktcp_netif_stats {
    uint32_t tx_packets;
    uint32_t tx_bytes;
    uint32_t tx_drop;
    uint32_t rx_packets;
    uint32_t rx_bytes;
    uint32_t rx_drop;
    uint32_t rx_errors;
    uint32_t arp_drop;
    uint32_t arp_conflict;   /**< 检测到地址冲突的次数 */
    uint32_t rx_filtered;    /**< 被过滤钩子丢弃的入站帧 */
    uint32_t tx_filtered;    /**< 被过滤钩子丢弃的出站帧 */
} arktcp_netif_stats_t;

/** 驱动发送一整帧（含 14 字节以太网头，不含 FCS）。
 *  @return OK 表示已交给硬件；其他值表示丢弃。 */
typedef arktcp_err_t (*arktcp_netif_linkoutput_fn)(struct arktcp_netif *netif,
                                                   arktcp_pbuf_t *p);

/** 驱动状态查询（可选）：返回 1 链路已连接。 */
typedef int (*arktcp_netif_link_up_fn)(struct arktcp_netif *netif);

/** 抓包回调（`ARKTCP_CFG_ETH_PROMISC`）：在目的 MAC 过滤与协议分发之前
 *  被调用，`p` 指向完整以太帧（含 14 字节头，含 VLAN 标签时为 18 字节）。
 *  pbuf 只是借用，回调返回后即失效，需要保留请自行复制。 */
typedef void (*arktcp_netif_capture_fn)(struct arktcp_netif *netif,
                                        const arktcp_pbuf_t *p, void *arg);

/** 网卡事件位（事件回调的 ev 参数）。 */
#define ARKTCP_NETIF_EV_UP         0x00000001u /**< 接口上线 */
#define ARKTCP_NETIF_EV_DOWN       0x00000002u /**< 接口下线 */
#define ARKTCP_NETIF_EV_LINK_UP    0x00000004u /**< 物理链路连通 */
#define ARKTCP_NETIF_EV_LINK_DOWN  0x00000008u /**< 物理链路断开 */
#define ARKTCP_NETIF_EV_ADDR       0x00000010u /**< IPv4 地址/掩码/网关变更 */
#define ARKTCP_NETIF_EV_IP6_ADD    0x00000020u /**< 新增 IPv6 地址 */
#define ARKTCP_NETIF_EV_IP6_DEL    0x00000040u /**< 删除 IPv6 地址 */
#define ARKTCP_NETIF_EV_MTU        0x00000080u /**< MTU 变更 */

#if ARKTCP_CFG_NETIF_EVENTS
/** 网卡事件回调：在协议栈上下文中同步调用，ev 为单个事件位。
 *  回调内不得阻塞，也不得递归修改同一网卡。 */
typedef void (*arktcp_netif_event_fn)(struct arktcp_netif *netif,
                                      uint32_t ev, void *arg);
#endif /* ARKTCP_CFG_NETIF_EVENTS */

#if ARKTCP_CFG_PMTU && (ARKTCP_CFG_PMTU_CACHE > 0)
/** 路径 MTU 缓存条目：按目的地址记录比本接口更小的 MTU */
typedef struct arktcp_netif_pmtu {
    arktcp_ip4_addr_t dst;
    uint16_t mtu;
    uint32_t ts_ms;             /**< 最近更新时间（用于老化） */
    uint8_t used;
} arktcp_netif_pmtu_t;
#endif

#if ARKTCP_CFG_IP6
/** 网卡上的一个 IPv6 地址 */
#define ARKTCP_NETIF_IP6_UNUSED     0u
#define ARKTCP_NETIF_IP6_PREFERRED  1u  /**< 可用：可作为源地址、应答 NS */
#define ARKTCP_NETIF_IP6_TENTATIVE  2u  /**< DAD 进行中：不可用、不应答 NS */
typedef struct arktcp_netif_ip6 {
    arktcp_ip6_addr_t addr;
    uint8_t prefix_len;         /**< 0 = 按链路本地/单地址处理（仅自身匹配） */
    uint8_t state;              /**< ARKTCP_NETIF_IP6_xxx */
#if ARKTCP_CFG_IP6_DAD
    uint32_t dad_ms;            /**< 下一次 DAD 探测/转正的时刻 */
    uint8_t dad_probes;         /**< 已发送的 DAD 探测数 */
#endif
} arktcp_netif_ip6_t;
#endif

typedef struct arktcp_netif {

    struct arktcp_netif *next;

    arktcp_ip4_addr_t ip;
    arktcp_ip4_addr_t netmask;
    arktcp_ip4_addr_t gw;
    uint8_t hwaddr[ARKTCP_HWADDR_MAX_LEN];
    uint8_t hwaddr_len;
    uint16_t mtu;
    uint16_t flags;
    uint8_t num;                /**< 接口序号（调试用） */
    char name[ARKTCP_CFG_NETIF_NAME_MAX]; /**< 接口名（ioctl/调试用，默认 "ethN" 风格由 add 时生成） */
#if ARKTCP_CFG_NETIF_EVENTS
    arktcp_netif_event_fn event_cb;   /**< 事件回调（可空） */
    void *event_arg;
#endif
#if ARKTCP_CFG_ETH_VLAN
    uint16_t vlan_id;           /**< 0 = 不加标签；否则输出插入 802.1Q 标签 */
    uint8_t vlan_prio;          /**< 802.1p 优先级 0..7 */
#endif
#if ARKTCP_CFG_ETH_PROMISC
    uint8_t promisc;            /**< 1 = 不过滤目的 MAC（见 set_promisc） */
    arktcp_netif_capture_fn capture;   /**< 抓包回调（借用 pbuf，不可持有） */
    void *capture_arg;
#endif
#if ARKTCP_CFG_ETH_MCAST_MAC
    uint8_t mcast_filter;       /**< 1 = 启用组播 MAC 过滤表 */
    uint8_t mcast_mac_count;
    uint8_t mcast_mac[ARKTCP_CFG_ETH_MCAST_MAC][6];
#endif
    void *state;                /**< 驱动私有指针 */
#if ARKTCP_CFG_TX_QUEUE_LEN > 0
    struct arktcp_pbuf *txq[ARKTCP_CFG_TX_QUEUE_LEN]; /**< 驱动忙时的待发帧 */
    uint8_t txq_len;
    uint32_t tx_busy;           /**< 驱动忙导致的暂存次数 */
#endif
    arktcp_netif_linkoutput_fn linkoutput;

    arktcp_netif_link_up_fn link_up;

    arktcp_netif_stats_t stats;

#if ARKTCP_CFG_PMTU && (ARKTCP_CFG_PMTU_CACHE > 0)

    arktcp_netif_pmtu_t pmtu[ARKTCP_CFG_PMTU_CACHE];

#endif
#if ARKTCP_CFG_IP6
    arktcp_netif_ip6_t ip6[ARKTCP_CFG_IP6_ADDRS];
    arktcp_ip6_addr_t ip6_gw;      /**< RA 学到的默认路由 */
    uint8_t ip6_gw_used;
    uint16_t ip6_mtu;              /**< 有效 MTU（≥1280），ICMPv6 PTB 可下调 */
#endif

} arktcp_netif_t;


/** 网卡链表头（只读） */
arktcp_netif_t *arktcp_netif_list(void);

/** 添加网卡。成功返回 netif，失败 NULL。 */
arktcp_netif_t *arktcp_netif_add(arktcp_netif_t *netif,
                                 const uint8_t *mac, uint8_t mac_len,
                                 arktcp_netif_linkoutput_fn linkoutput,
                                 void *state);

/** 移除并清空网卡（不释放 netif 结构本身，它由调用方持有）。 */
void arktcp_netif_remove(arktcp_netif_t *netif);

/** 设置 IP/掩码/网关（网络序） */
void arktcp_netif_set_addr(arktcp_netif_t *netif,
                           const arktcp_ip4_addr_t *ip,
                           const arktcp_ip4_addr_t *netmask,
                           const arktcp_ip4_addr_t *gw);

/** 上/下线。上线后才会收发报文。 */
arktcp_err_t arktcp_netif_set_up(arktcp_netif_t *netif);
void arktcp_netif_set_down(arktcp_netif_t *netif);

/** 驱动忙（linkoutput 返回 ERR_MEM/ERR_WOULDBLOCK/ERR_IF）时冲刷待发队列。
 *  arktcp_poll() 会为每个网卡自动调用，一般无需应用直接调用。 */
arktcp_err_t arktcp_netif_tx_poll(arktcp_netif_t *netif);



#if ARKTCP_CFG_PMTU

/** 查询通往 dst 的路径 MTU：命中缓存返回缓存值，否则返回 netif->mtu。

 *  netif 为 NULL 时按 dst 自动路由；无路由返回 ARKTCP_CFG_PMTU_MIN。 */

uint16_t arktcp_netif_pmtu_get(const arktcp_netif_t *netif,

                               const arktcp_ip4_addr_t *dst);



/** 记录通往 dst 的更小路径 MTU（来自 ICMP「需要分片」）。

 *  mtu 会被夹到 [ARKTCP_CFG_PMTU_MIN, netif->mtu]；等于/大于接口 MTU

 *  时清除该条目（恢复默认）。成功返回 OK。 */

arktcp_err_t arktcp_netif_pmtu_set(arktcp_netif_t *netif,

                                   const arktcp_ip4_addr_t *dst,

                                   uint16_t mtu);



/** 清除某个目的地址的路径 MTU 缓存（路由变化时调用） */

void arktcp_netif_pmtu_clear(arktcp_netif_t *netif,

                             const arktcp_ip4_addr_t *dst);

#endif


/** 驱动调用：收到一帧（p 所有权转移给协议栈，函数返回后 p 可能已被释放）。 */
arktcp_err_t arktcp_netif_input(arktcp_netif_t *netif, arktcp_pbuf_t *p);

/** 在网卡链表中按 IP 查找本地接口；无则返回 NULL。
 *  addr 为 NULL 时返回第一个 up 的接口。 */
arktcp_netif_t *arktcp_netif_find_by_ip(const arktcp_ip4_addr_t *addr);

/** 默认出口：直接相连目的地址优先，否则默认网关所在接口。 */
arktcp_netif_t *arktcp_netif_route(const arktcp_ip4_addr_t *dst,
                                   arktcp_ip4_addr_t *nexthop);

/** 由 netif 发送一个完整 IP 报文（p 的 payload 从 IP 头开始）。 */
arktcp_err_t arktcp_netif_output_ip(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                    const arktcp_ip4_addr_t *nexthop);

/** 更新链路状态（驱动在中断/轮询中调用）。 */
void arktcp_netif_set_link_up(arktcp_netif_t *netif, int up);

/** 设置接口名（超长截断）。name 为空时恢复默认名。 */
void arktcp_netif_set_name(arktcp_netif_t *netif, const char *name);

/** 按接口名查找（大小写敏感）。无匹配返回 NULL。 */
arktcp_netif_t *arktcp_netif_find_by_name(const char *name);

/** 按接口序号查找（即 netif->num）。无匹配返回 NULL。 */
arktcp_netif_t *arktcp_netif_find_by_index(uint8_t index);

/** 设置 MTU（夹到 [ARKTCP_CFG_PMTU_MIN, 65535]；IP6 至少 1280）。 */
arktcp_err_t arktcp_netif_set_mtu(arktcp_netif_t *netif, uint16_t mtu);

#if ARKTCP_CFG_NETIF_EVENTS
/** 安装/卸载网卡事件回调（arg 原样回传；fn=NULL 卸载）。 */
void arktcp_netif_set_event_cb(arktcp_netif_t *netif,
                               arktcp_netif_event_fn fn, void *arg);
#endif

/** 网卡数量 */
uint8_t arktcp_netif_count(void);

#if ARKTCP_CFG_IP6
/** 为一个网卡添加 IPv6 地址（state 置 PREFERRED）。重复添加幂等。
 *  addr 为全零时按 MAC 生成链路本地地址（fe80::EUI-64）。
 *  prefix_len 用于判断 on-link；链路本地地址传 64。 */
arktcp_err_t arktcp_netif_ip6_add(arktcp_netif_t *netif,
                                  const arktcp_ip6_addr_t *addr,
                                  uint8_t prefix_len);

/** 添加 IPv6 地址并做重复地址检测（DAD）：先置 TENTATIVE 并发送 NS 探测，
 *  未发现冲突则在一个 DAD 周期后自动转 PREFERRED。
 *  addr 为全零时同 arktcp_netif_ip6_add（链路本地地址不做 DAD，直接 PREFERRED）。
 *  `ARKTCP_CFG_IP6_DAD=0` 时等价于 arktcp_netif_ip6_add。 */
arktcp_err_t arktcp_netif_ip6_add_dad(arktcp_netif_t *netif,
                                      const arktcp_ip6_addr_t *addr,
                                      uint8_t prefix_len);

/** 该地址是否处于 DAD 进行中（TENTATIVE）。 */
int arktcp_netif_ip6_is_tentative(const arktcp_netif_t *netif,
                                  const arktcp_ip6_addr_t *addr);

/** 删除 IPv6 地址；找不到返回 ERR_NOTFOUND。 */
arktcp_err_t arktcp_netif_ip6_del(arktcp_netif_t *netif,
                                  const arktcp_ip6_addr_t *addr);

/** 取第一个可用 IPv6 地址，没有返回 NULL。 */
const arktcp_ip6_addr_t *arktcp_netif_ip6_get(const arktcp_netif_t *netif);

/** 该地址是否属于本网卡。 */
int arktcp_netif_ip6_has(const arktcp_netif_t *netif,
                         const arktcp_ip6_addr_t *addr);

/** 地址是否在本网卡某个前缀内（on-link）。 */
int arktcp_netif_ip6_on_link(const arktcp_netif_t *netif,
                             const arktcp_ip6_addr_t *addr);

/** 设置/清除 IPv6 默认路由（RA 使用）。 */
void arktcp_netif_ip6_set_gw(arktcp_netif_t *netif,
                             const arktcp_ip6_addr_t *gw);
#endif

#if ARKTCP_CFG_ETH_VLAN
/** 设置 802.1Q VLAN：vid=0 表示输出不打标签、输入不过滤。
 *  vid 超出 1..4094 返回 ERR_VAL；prio 被夹到 0..7。 */
arktcp_err_t arktcp_netif_set_vlan(arktcp_netif_t *netif, uint16_t vid,
                                   uint8_t prio);
/** 读当前 VLAN 配置；无配置时 *vid=0。 */
void arktcp_netif_get_vlan(const arktcp_netif_t *netif, uint16_t *vid,
                           uint8_t *prio);
#endif

#if ARKTCP_CFG_ETH_PROMISC
/** 混杂模式：1 = 收到目的 MAC 非本机/广播/组播的帧也不丢弃。
 *  典型用途是抓包与旁路监听；协议栈仍会按 IP 目的地址判断归属。 */
void arktcp_netif_set_promisc(arktcp_netif_t *netif, int on);
int arktcp_netif_get_promisc(const arktcp_netif_t *netif);

/** 安装/卸载抓包回调（arg 原样回传；传 NULL 卸载）。 */
void arktcp_netif_set_capture(arktcp_netif_t *netif,
                              arktcp_netif_capture_fn fn, void *arg);
#endif

#if ARKTCP_CFG_ETH_MCAST_MAC
/** 组播 MAC 过滤表：add 幂等，表满返回 ERR_MEM；del 找不到返回
 *  ERR_NOTFOUND；clear 清空。表由 IGMP/MLD 加入/离开组时自动维护，
 *  也可由应用手工登记（例如非 IP 组播协议）。 */
arktcp_err_t arktcp_netif_mcast_mac_add(arktcp_netif_t *netif,
                                        const uint8_t *mac);
arktcp_err_t arktcp_netif_mcast_mac_del(arktcp_netif_t *netif,
                                        const uint8_t *mac);
void arktcp_netif_mcast_mac_clear(arktcp_netif_t *netif);
int arktcp_netif_mcast_mac_has(const arktcp_netif_t *netif,
                               const uint8_t *mac);
uint8_t arktcp_netif_mcast_mac_count(const arktcp_netif_t *netif);

/** 启用组播 MAC 过滤：1 = 只上送表内登记的组播 MAC（IPv6 33:33 前缀
 *  默认放行，由硬件过滤细化）；0 = 组播帧一律上送（默认）。 */
void arktcp_netif_set_mcast_filter(arktcp_netif_t *netif, int on);
#endif

#if ARKTCP_CFG_LOOPIF
/** 注册回环网卡（127.0.0.1/8，MTU 65535，链路始终 UP）。幂等。
 *  已注册时返回已有 netif。 */
arktcp_netif_t *arktcp_loopif_init(void);
void arktcp_loopif_process(void);
/** 回环网卡指针（未注册返回 NULL）。 */
arktcp_netif_t *arktcp_loopif_netif(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_NETIF_H */

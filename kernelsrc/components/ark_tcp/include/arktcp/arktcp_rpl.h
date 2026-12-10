/**
* @file arktcp_rpl.h
* @brief RPL 低功耗有损网络路由（RFC 6550）：DIO/DIS/DAO/DAO-ACK、
*        目的函数 OF0 的跳数形态、存储模式向下路由。
*
* 覆盖的能力：
*   - RPL 控制报文（ICMPv6 type 155）四种基本码：DIS(0)/DIO(1)/DAO(2)/DAO-ACK(3)；
*   - DIO 选项：DODAG Configuration(4)、RPL Target(5)、Transit Information(6)、
*     Prefix Information(8)、Pad1/PadN；未知选项按长度跳过；
*   - 父节点选择：按 rank 最小（同 rank 取 DIO Preference 高者）选出单亲；
*     rank = 父 rank + MinHopRankIncrease（OF0 的跳数形态）；
*   - 根节点：定期/触发 DIO，通告配置的 /64 前缀（PIO）与 DODAG Configuration；
*   - 加入节点：DIS 征求 → DIO 学习父节点与前缀 → 计算 rank → 向上发 DAO；
*   - 存储模式向下路由：收到 DAO 时按 RPL Target 前缀安装/刷新 IPv6 路由，
*     下一跳为 DAO 源地址；非根节点把 DAO 继续向上转发；
*   - DAO-ACK：DAO 的 K 位置位时回送状态字节；
*   - Trickle 简化版：DIO 间隔从 dio_min 逐次翻倍到 dio_min<<doublings。
*
* 不做的事（见 docs/DEBTS.md）：RPL 安全（CCM* 与签名）、非存储模式、
* 多实例并行、多播 DAO、OF0 的拉伸项与 MRHOF 的 ETX 度量、目标通告聚合。
*
* 全部状态静态分配，无动态内存、无浮点、无任务；只依赖 IPv6 输出与路由表。
*/
#ifndef ARKTCP_RPL_H
#define ARKTCP_RPL_H

#include "arktcp_types.h"
#include "arktcp_pbuf.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/** RPL 控制报文在 ICMPv6 中的类型号。 */
#define ARKTCP_RPL_ICMP6_TYPE   155u

/** RPL 控制报文码。 */
#define ARKTCP_RPL_CODE_DIS     0u
#define ARKTCP_RPL_CODE_DIO     1u
#define ARKTCP_RPL_CODE_DAO     2u
#define ARKTCP_RPL_CODE_DAO_ACK 3u

/** 操作模式（Mode of Operation）。 */
#define ARKTCP_RPL_MOP_NO_DOWNWARD 0u
#define ARKTCP_RPL_MOP_NON_STORING 1u
#define ARKTCP_RPL_MOP_STORING     2u

/** 秩：根为 256（MinHopRankIncrease 的 1 倍），0xFFFF 表示不可用。 */
#define ARKTCP_RPL_RANK_INFINITE 0xFFFFu
#define ARKTCP_RPL_RANK_ROOT     256u

/** 选项类型。 */
#define ARKTCP_RPL_OPT_PAD1         0x00u
#define ARKTCP_RPL_OPT_PADN         0x01u
#define ARKTCP_RPL_OPT_SOLICIT      0x02u
#define ARKTCP_RPL_OPT_DODAG_CONF   0x04u
#define ARKTCP_RPL_OPT_TARGET       0x05u
#define ARKTCP_RPL_OPT_TRANSIT      0x06u
#define ARKTCP_RPL_OPT_PREFIX       0x08u

/** 最多记住多少个 DODAG（实例 + DODAGID）。 */
#define ARKTCP_RPL_DODAG_NUM  ARKTCP_CFG_RPL_DODAGS

/** 统计计数。 */
typedef struct {
    uint32_t dio_sent;
    uint32_t dio_recv;
    uint32_t dis_sent;
    uint32_t dis_recv;
    uint32_t dao_sent;
    uint32_t dao_recv;
    uint32_t dao_ack_recv;
    uint32_t routes_installed;
    uint32_t parents_switched;
    uint32_t bad;
} arktcp_rpl_stats_t;

/** 一个 DODAG 的本地状态。 */
typedef struct {
    uint8_t used;
    uint8_t instance_id;
    uint8_t version;
    uint8_t mop;
    uint8_t prf;                /**< DIO Preference 0..7 */
    uint8_t g;                  /**< Grounded 位 */
    uint8_t dtsn;
    uint8_t seq;                /**< DAOSequence */
    uint8_t joined;             /**< 是否已选定父节点 */
    uint8_t prefix_len;         /**< 学到的前缀长度（PIO） */
    uint16_t rank;              /**< 本节点在该 DODAG 的 rank */
    uint16_t dodag_rank;
    uint16_t parent_rank;
    arktcp_ip6_addr_t dodag_id;
    arktcp_ip6_addr_t parent;   /**< 首选父节点（链路本地） */
    arktcp_ip6_addr_t prefix;   /**< 学到的前缀（主机位为 0） */
    uint32_t last_dio_ms;
    uint32_t next_dio_ms;
    uint32_t interval_ms;
} arktcp_rpl_dodag_t;

/** RPL 节点实例。 */
typedef struct arktcp_rpl {
    arktcp_netif_t *netif;
    uint8_t is_root;
    uint8_t attached;
    uint8_t joining;
    uint8_t join_iid;
    uint32_t last_dis_ms;
    uint8_t default_lifetime;       /**< 单位见 lifetime_unit */
    uint8_t dio_doublings;
    uint16_t lifetime_unit;         /**< 秒 */
    uint16_t min_hop_rank_increase;
    uint16_t ocp;                   /**< 目的函数码点：1=OF0、2=MRHOF */
    uint16_t dio_min_ms;
    uint16_t rank_limit;            /**< 接受的最大父 rank */
    uint8_t prefix_len;             /**< 根节点通告的前缀长度 */
    arktcp_ip6_addr_t prefix;       /**< 根节点通告的前缀 */
    arktcp_rpl_dodag_t dodag[ARKTCP_RPL_DODAG_NUM];
    arktcp_rpl_stats_t stats;
} arktcp_rpl_t;

/** 范围合法的 ICMPv6 源地址（链路本地优先）；无地址返回 NULL。 */
arktcp_err_t arktcp_rpl_init(arktcp_rpl_t *rpl, arktcp_netif_t *netif);

/** 把实例登记为 ICMPv6 type 155 的处理者（传 NULL 注销）。 */
void arktcp_rpl_attach(arktcp_rpl_t *rpl);

/** 以根节点身份启动：instance_id 0..127，dodag_id 可为 NULL（用前缀推导，
 *  全零时用 netif 链路本地地址），prefix 为要通告的 /64 前缀。 */
arktcp_err_t arktcp_rpl_root_start(arktcp_rpl_t *rpl, uint8_t instance_id,
                                   const arktcp_ip6_addr_t *dodag_id,
                                   const arktcp_ip6_addr_t *prefix,
                                   uint8_t prefix_len);

/** 以叶节点身份加入：发送 DIS 征求 DIO，之后由 tmr 维护。 */
arktcp_err_t arktcp_rpl_join(arktcp_rpl_t *rpl, uint8_t instance_id);

/** 停止：注销 ICMPv6 处理者并清空本实例的 DODAG 状态与统计。
 *  已安装到全局路由表的向下路由不会被撤销，需调用方按需
 *  `arktcp_route6_del()`/`arktcp_route6_clear()`。 */
void arktcp_rpl_stop(arktcp_rpl_t *rpl);

/** ICMPv6 type 155 输入（供 arktcp_icmp6.c 分发调用，也可直接使用）。 */
arktcp_err_t arktcp_rpl_input(arktcp_pbuf_t *p, const arktcp_ip6_addr_t *src,
                              const arktcp_ip6_addr_t *dst);

/** 定时入口：DIO 发送、DIS 重试、父节点生命周期。arktcp_tmr() 自动调用。 */
void arktcp_rpl_tmr(arktcp_rpl_t *rpl, uint32_t now_ms);

/** 主动发送 DIO / DIS / DAO（调试与故障恢复用）。 */
arktcp_err_t arktcp_rpl_send_dio(arktcp_rpl_t *rpl, uint8_t instance_id);
arktcp_err_t arktcp_rpl_send_dis(arktcp_rpl_t *rpl, uint8_t instance_id);
arktcp_err_t arktcp_rpl_send_dao(arktcp_rpl_t *rpl, uint8_t instance_id);

/** 查询：rank（无该实例返回 RANK_INFINITE）、父节点、学到的前缀。 */
uint16_t arktcp_rpl_rank(const arktcp_rpl_t *rpl, uint8_t instance_id);
arktcp_err_t arktcp_rpl_parent(const arktcp_rpl_t *rpl, uint8_t instance_id,
                               arktcp_ip6_addr_t *out);
arktcp_err_t arktcp_rpl_prefix(const arktcp_rpl_t *rpl, uint8_t instance_id,
                               arktcp_ip6_addr_t *out, uint8_t *prefix_len);

/** 统计快照（只读）。 */
const arktcp_rpl_stats_t *arktcp_rpl_get_stats(const arktcp_rpl_t *rpl);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_RPL_H */

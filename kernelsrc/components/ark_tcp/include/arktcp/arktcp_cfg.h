/**
* @file arktcp_cfg.h
* @brief Ark TCP 编译期配置。所有宏都可以用 -D 覆盖，默认值面向
*        「航空航天级嵌入式设备 + 无 MMU + 静态内存」。
*
* 设计原则：
*   1. 默认全部使用静态内存，不依赖 malloc/free，保证最坏情况可预算；
*   2. 每个上限都是编译期常量，资源耗尽时返回 ARKTCP_ERR_MEM，
*      由调用方背压，栈本身绝不覆盖内存；
*   3. 功能开关默认关闭或保守，按需裁剪（见 docs/CONFIG.md）。
*/
#ifndef ARKTCP_CFG_H
#define ARKTCP_CFG_H

/* ------------------------------------------------------------------ */
/* 基础类型宽度（与 Ark RTOS 风格一致，避免 long 在 64 位平台上变成 8 字节） */
/* ------------------------------------------------------------------ */
#ifndef ARKTCP_CFG_USE_STDINT
#define ARKTCP_CFG_USE_STDINT 1
#endif

/* ------------------------------------------------------------------ */
/* 调试与统计                                                          */
/* ------------------------------------------------------------------ */
/** 1 = 打开断言（推荐在开发/测试构建打开，量产可关） */
#ifndef ARKTCP_CFG_ASSERT
#define ARKTCP_CFG_ASSERT 1
#endif

/** 1 = 收集收发/丢包/内存统计 */
#ifndef ARKTCP_CFG_STATS
#define ARKTCP_CFG_STATS 1
#endif

/** 日志级别：0=关 1=错误 2=告警 3=信息 4=调试。
 *  这是编译期默认值，运行期可用 arktcp_log_set_level() 覆盖。 */
#ifndef ARKTCP_CFG_LOG_LEVEL
#define ARKTCP_CFG_LOG_LEVEL 0
#endif

/** 1 = 日志支持 printf 风格格式化（依赖 vsnprintf）；0 = 只用固定串，
 *  可进一步省掉 stdio 依赖。 */
#ifndef ARKTCP_CFG_LOG_FORMAT
#define ARKTCP_CFG_LOG_FORMAT 1
#endif

/** 单条日志最大字节数（含结尾 NUL）。超长内容会被截断。 */
#ifndef ARKTCP_CFG_LOG_BUF
#define ARKTCP_CFG_LOG_BUF 128u
#endif

/** 1 = 编译 netstat 连接表/网卡表导出（arktcp_netstat.h）。 */
#ifndef ARKTCP_CFG_NETSTAT
#define ARKTCP_CFG_NETSTAT 1
#endif

/* ------------------------------------------------------------------ */
/* 内存池                                                              */
/* ------------------------------------------------------------------ */
/** 单个池 pbuf 的载荷字节数。必须 >= 最大以太网帧（1514），
 *  默认 1536 可容纳 VLAN 标签。 */
#ifndef ARKTCP_CFG_PBUF_POOL_SIZE
#define ARKTCP_CFG_PBUF_POOL_SIZE 1536
#endif

/** 池 pbuf 数量。每个在途接收帧 / 发送段占用一个。
 *  TCP 发送窗口 4*MSS、64 个并发连接时建议按需上调。 */
#ifndef ARKTCP_CFG_PBUF_POOL_NUM
#define ARKTCP_CFG_PBUF_POOL_NUM 32
#endif

/** pbuf 池内存对齐（字节） */
#ifndef ARKTCP_CFG_PBUF_ALIGN
#define ARKTCP_CFG_PBUF_ALIGN 4
#endif

/** 通用 RAM 堆大小：用于变长 pbuf、TCP 接收缓冲、重组分片等。
 *  不使用 malloc，ram 堆由栈内静态数组承载。 */
#ifndef ARKTCP_CFG_RAM_POOL_SIZE
#define ARKTCP_CFG_RAM_POOL_SIZE (24 * 1024)
#endif

/** 1 = 允许使用标准库 malloc/free 作为 RAM 堆后端（宿主机测试/桌面用） */
#ifndef ARKTCP_CFG_USE_STDLIB_MALLOC
#define ARKTCP_CFG_USE_STDLIB_MALLOC 0
#endif

/** 同时管理的网卡数量上限（DHCP/DNS 等按此分配静态上下文） */
#ifndef ARKTCP_CFG_MAX_NETIF
#define ARKTCP_CFG_MAX_NETIF 4
#endif

/* ------------------------------------------------------------------ */
/* 以太网 / ARP                                                        */
/* ------------------------------------------------------------------ */
#ifndef ARKTCP_CFG_ETH_MTU
#define ARKTCP_CFG_ETH_MTU 1500
#endif

/** ARP 表项数 */
#ifndef ARKTCP_CFG_ARP_TABLE_SIZE
#define ARKTCP_CFG_ARP_TABLE_SIZE 8
#endif

/** 等待 ARP 解析的最大挂起报文数（每个表项一条） */
#ifndef ARKTCP_CFG_ARP_MAX_PENDING
#define ARKTCP_CFG_ARP_MAX_PENDING 2
#endif

/** ARP 表项老化时间（毫秒） */
#ifndef ARKTCP_CFG_ARP_MAXAGE_MS
#define ARKTCP_CFG_ARP_MAXAGE_MS (20 * 60 * 1000)
#endif

/* ------------------------------------------------------------------ */
/* IPv4                                                                */
/* ------------------------------------------------------------------ */
/** 是否允许本机重组 IP 分片 */
#ifndef ARKTCP_CFG_IP_REASS
#define ARKTCP_CFG_IP_REASS 1
#endif

/** 同时重组的报文数上限 */
#ifndef ARKTCP_CFG_IP_REASS_MAX
#define ARKTCP_CFG_IP_REASS_MAX 4
#endif

/** 单个报文重组后的最大字节数 */
#ifndef ARKTCP_CFG_IP_REASS_MAX_SIZE
#define ARKTCP_CFG_IP_REASS_MAX_SIZE 8192
#endif

/** 报文默认 TTL */
#ifndef ARKTCP_CFG_IP_DEFAULT_TTL
#define ARKTCP_CFG_IP_DEFAULT_TTL 64
#endif

/** 1 = 允许 UDP 发送时按 MTU 分片 */
#ifndef ARKTCP_CFG_IP_FRAG_OUTPUT
#define ARKTCP_CFG_IP_FRAG_OUTPUT 1
#endif

/** 1 = 解析并处理 IPv4 选项（Record Route / Timestamp）；
 *  0 = 不处理选项（仍按 IHL 跳过选项字节）。 */
/** IPv4 源路由选项（LSRR 131 / SSRR 137）处理：作为中转路由器时按
 *  选项里的地址列表推进目的地址并继续转发；作为终点时正常投递。
 *  依赖 ARKTCP_CFG_IP_OPTIONS 解析选项；转发需要 ARKTCP_CFG_IP_FORWARD。 */
#ifndef ARKTCP_CFG_IP_SRCRT
#define ARKTCP_CFG_IP_SRCRT 1
#endif

#ifndef ARKTCP_CFG_IP_OPTIONS
#define ARKTCP_CFG_IP_OPTIONS 1
#endif

/** 1 = 允许作为路由器转发非本地目的地址的报文：TTL 递减、
 *  RR/TS 选项回填、超出出口 MTU 时分片或回 ICMP「需要分片」；
 *  0 = 只做主机收发，非本地报文静默丢弃。 */
#ifndef ARKTCP_CFG_IP_FORWARD
#define ARKTCP_CFG_IP_FORWARD 1
#endif

/** 1 = 启用 IPv4 静态组播转发（(S,G)/(*,G) 静态表 + 泛洪出口）。
 *  需要 ARKTCP_CFG_IP_FORWARD 打开；TTL<=1 与 224.0.0.0/24 不转发。 */
#ifndef ARKTCP_CFG_MROUTE
#define ARKTCP_CFG_MROUTE 1
#endif

/** 静态组播路由表最大条目数 */
#ifndef ARKTCP_CFG_MROUTE_MAX
#define ARKTCP_CFG_MROUTE_MAX 8
#endif

/* IPv6 转发 / 组播路由                                             */
/** 1 = 允许作为 IPv6 路由器转发非本地目的地址的单播报文：
 *  Hop Limit 递减，Hop Limit<=1 时回 ICMPv6 超时报文，超出出口 MTU
 *  时按 ARKTCP_CFG_IP6_FRAG_OUTPUT 分片；0 = 只做主机收发，非本地报文
 *  静默丢弃。 */
#ifndef ARKTCP_CFG_IP6_FORWARD
#define ARKTCP_CFG_IP6_FORWARD 1
#endif

/** 1 = 启用 IPv6 静态组播转发（(S,G)/(*,G) 静态表 + 泛洪出口）。
 *  需要 ARKTCP_CFG_IP6_FORWARD 打开；Hop Limit<=1 与链路本地范围组播
 *  （ff01::/16、ff02::/16）不转发。 */
#ifndef ARKTCP_CFG_MROUTE6
#define ARKTCP_CFG_MROUTE6 1
#endif

/** IPv6 静态组播路由表最大条目数 */
#ifndef ARKTCP_CFG_MROUTE6_MAX
#define ARKTCP_CFG_MROUTE6_MAX 8
#endif

/** 1 = 启用 NTP/SNTP 服务端（UDP/123 应答，RFC 5905 服务器侧）。
 *  需要应用调用 arktcp_ntp_server_start()；关闭后只编���客户端。 */
#ifndef ARKTCP_CFG_NTP_SERVER
#define ARKTCP_CFG_NTP_SERVER 1
#endif

/** 服务端默认 stratum（1 = 一级，2..15 = 二级以下；>15 视为未同步） */
#ifndef ARKTCP_CFG_NTP_STRATUM
#define ARKTCP_CFG_NTP_STRATUM 2
#endif

/** KoD 速率限制的按源地址表容量（0 = 关闭该特性） */
#ifndef ARKTCP_CFG_NTP_RATE_TABLE
#define ARKTCP_CFG_NTP_RATE_TABLE 8
#endif

/** 广播/多播最小发送间隔（毫秒），防止误配成高频发送 */
#ifndef ARKTCP_CFG_NTP_BCAST_MIN_MS
#define ARKTCP_CFG_NTP_BCAST_MIN_MS 1000u
#endif

/** 1 = 启用路径 MTU 发现（RFC 1191）：非分片报文置 DF，
 *  收到 ICMP「需要分片」(type 3 code 4) 时按对端地址缓存更小 MTU。 */
#ifndef ARKTCP_CFG_PMTU
#define ARKTCP_CFG_PMTU 1
#endif

/** 每网卡的路径 MTU 缓存条目数（0 = 只按本接口 MTU）。
 *  表满时按最久未更新优先替换。 */
#ifndef ARKTCP_CFG_PMTU_CACHE
#define ARKTCP_CFG_PMTU_CACHE 4
#endif

/** 路径 MTU 下限（IPv4 要求最小 576，低于此值不缓存、按 576 处理） */
#ifndef ARKTCP_CFG_PMTU_MIN
#define ARKTCP_CFG_PMTU_MIN 576
#endif

/** 路径 MTU 缓存最长存活时间（毫秒）：过期后重新按本接口 MTU 探测 */
#ifndef ARKTCP_CFG_PMTU_MAXAGE_MS
#define ARKTCP_CFG_PMTU_MAXAGE_MS (10 * 60 * 1000)
#endif

/* ------------------------------------------------------------------ */
/* ICMP                                                                */
/* ------------------------------------------------------------------ */
/** 1 = 应答 echo request（ping 服务端） */
#ifndef ARKTCP_CFG_ICMP_ECHO_REPLY
#define ARKTCP_CFG_ICMP_ECHO_REPLY 1
#endif

/* ------------------------------------------------------------------ */
/* IGMP / 组播                                                         */
/* ------------------------------------------------------------------ */
/** 1 = 启用 IGMPv2 主机侧：加入/离开组播组、响应查询、周期报告 */
#ifndef ARKTCP_CFG_IGMP
#define ARKTCP_CFG_IGMP 1
#endif

/** 同时加入的组播组数量（跨网卡合计） */
#ifndef ARKTCP_CFG_IGMP_GROUPS
#define ARKTCP_CFG_IGMP_GROUPS 4
#endif

/** 收到查询后发送报告的延迟（毫秒）；IGMP 规范要求随机化，这里按组序号固定错开 */
#ifndef ARKTCP_CFG_IGMP_REPORT_DELAY_MS
#define ARKTCP_CFG_IGMP_REPORT_DELAY_MS 50
#endif
/** IGMP 版本：2 = 只发 IGMPv2 报告/离开（兼容旧网络）；
 *  3 = 发送 IGMPv3 成员报告，支持源过滤与 SSM。 */
#ifndef ARKTCP_CFG_IGMP_VERSION
#define ARKTCP_CFG_IGMP_VERSION 3
#endif

/** 每个组最多记录的源地址数（IGMPv3 INCLUDE/EXCLUDE 过滤） */
#ifndef ARKTCP_CFG_IGMP_SOURCES
#define ARKTCP_CFG_IGMP_SOURCES 4
#endif

/** SSM（源特定组播）地址范围：起始地址与掩码长度（默认 232.0.0.0/8） */
#ifndef ARKTCP_CFG_IGMP_SSM_START
#define ARKTCP_CFG_IGMP_SSM_START 0xE8000000u
#endif
#ifndef ARKTCP_CFG_IGMP_SSM_LEN
#define ARKTCP_CFG_IGMP_SSM_LEN 8
#endif

/** 1 = 启用 IGMP 查询器（路由器/网关侧）：发查询、维护组员老化表 */
#ifndef ARKTCP_CFG_IGMP_QUERIER
#define ARKTCP_CFG_IGMP_QUERIER 1
#endif

/** 同时运行的查询器数量（按网卡计） */
#ifndef ARKTCP_CFG_IGMP_QUERIERS
#define ARKTCP_CFG_IGMP_QUERIERS 1
#endif

/** 查询器维护的组员条目数（跨网卡合计） */
#ifndef ARKTCP_CFG_IGMP_ROUTER_GROUPS
#define ARKTCP_CFG_IGMP_ROUTER_GROUPS 8
#endif

/** 通用查询间隔（毫秒，RFC 3376 默认 125 秒） */
#ifndef ARKTCP_CFG_IGMP_QUERY_INTERVAL_MS
#define ARKTCP_CFG_IGMP_QUERY_INTERVAL_MS 125000
#endif

/** 启动阶段的查询间隔（毫秒，RFC 3376 默认 31.25 秒） */
#ifndef ARKTCP_CFG_IGMP_STARTUP_QUERY_MS
#define ARKTCP_CFG_IGMP_STARTUP_QUERY_MS 31250
#endif

/** 启动阶段发送的通用查询次数 */
#ifndef ARKTCP_CFG_IGMP_STARTUP_QUERIES
#define ARKTCP_CFG_IGMP_STARTUP_QUERIES 3
#endif

/** Robustness Variable（重传次数/组员老化系数，RFC 3376 默认 2） */
#ifndef ARKTCP_CFG_IGMP_ROBUSTNESS
#define ARKTCP_CFG_IGMP_ROBUSTNESS 2
#endif

/** Last Member Query Interval（毫秒）：收到离开后特定组查询的间隔 */
#ifndef ARKTCP_CFG_IGMP_LMQI_MS
#define ARKTCP_CFG_IGMP_LMQI_MS 1000
#endif

/** Last Member Query Count（离开后特定组查询次数） */
#ifndef ARKTCP_CFG_IGMP_LMQC
#define ARKTCP_CFG_IGMP_LMQC 2
#endif

/* ------------------------------------------------------------------ */
/* IPv6 / NDP（RFC 8200 / 4861 / 4862）                                */
/* ------------------------------------------------------------------ */
/** 1 = 编译 IPv6：基本头、ICMPv6 回显、NDP 地址解析、RA 前缀/默认路由、
 *  UDP/TCP over IPv6、重复地址检测（DAD）、分片与重组、组播监听（MLD）。 */
#ifndef ARKTCP_CFG_IP6
#define ARKTCP_CFG_IP6 1
#endif

/** 每个网卡可配置的 IPv6 地址数量（链路本地地址占用 1 个） */
#ifndef ARKTCP_CFG_IP6_ADDRS
#define ARKTCP_CFG_IP6_ADDRS 2
#endif

/** 邻居缓存条目数（跨网卡合计） */
#ifndef ARKTCP_CFG_NDP_CACHE
#define ARKTCP_CFG_NDP_CACHE 4
#endif

/** NDP 请求重发次数与间隔（毫秒） */
#ifndef ARKTCP_CFG_NDP_RETRIES
#define ARKTCP_CFG_NDP_RETRIES 3
#endif
#ifndef ARKTCP_CFG_NDP_RETRY_MS
#define ARKTCP_CFG_NDP_RETRY_MS 1000
#endif

/** 邻居表可达态时长（RFC 4861 ReachableTime，毫秒）；到期转 STALE */
#ifndef ARKTCP_CFG_NDP_MAXAGE_MS
#define ARKTCP_CFG_NDP_MAXAGE_MS (30 * 1000)
#endif

/** 1 = 完整 NUD（RFC 4861 7.3）：REACHABLE→STALE→DELAY→PROBE，
 *  探测失败删除表项；关闭后回退到“超时即重新解析”的简化两态。 */
/** 路由器广告（RA）发送（RFC 4861 6.2，路由器侧）。
 *  关闭后不编译 RA 发送状态机与 API（主机侧 RS/RA 学习不受影响）。 */
#ifndef ARKTCP_CFG_NDP_RA
#define ARKTCP_CFG_NDP_RA 1
#endif

/** 可同时作为路由器的网卡数（每项一份 RA 配置与定时器） */
#ifndef ARKTCP_CFG_NDP_RA_ROUTERS
#define ARKTCP_CFG_NDP_RA_ROUTERS 1
#endif

/** 默认 RA 发送间隔（毫秒）。RFC 4861 允许 4s~1800s，这里取常见的 200s */
#ifndef ARKTCP_CFG_NDP_RA_INTERVAL_MS
#define ARKTCP_CFG_NDP_RA_INTERVAL_MS 200000u
#endif

/** RA 中的默认路由寿命（秒）；0 表示本机只广播前缀、不当默认路由 */
#ifndef ARKTCP_CFG_NDP_RA_LIFETIME_S
#define ARKTCP_CFG_NDP_RA_LIFETIME_S 1800u
#endif

/** PIO 前缀的 valid / preferred 寿命（秒） */
#ifndef ARKTCP_CFG_NDP_RA_VALID_S
#define ARKTCP_CFG_NDP_RA_VALID_S 2592000u
#endif
#ifndef ARKTCP_CFG_NDP_RA_PREFERRED_S
#define ARKTCP_CFG_NDP_RA_PREFERRED_S 604800u
#endif

#ifndef ARKTCP_CFG_NDP_NUD
#define ARKTCP_CFG_NDP_NUD 1
#endif

/** STALE 表项被再次使用时进入 DELAY 的时长（毫秒，Default 5 s） */
#ifndef ARKTCP_CFG_NDP_DELAY_MS
#define ARKTCP_CFG_NDP_DELAY_MS 5000
#endif

/** PROBE 状态探测间隔（毫秒，Default 1 s） */
#ifndef ARKTCP_CFG_NDP_PROBE_MS
#define ARKTCP_CFG_NDP_PROBE_MS 1000
#endif

/** PROBE 状态最多发多少个单播 NS 探测（MaxUnicastSolicit，Default 3） */
#ifndef ARKTCP_CFG_NDP_PROBE_MAX
#define ARKTCP_CFG_NDP_PROBE_MAX 3
#endif

/** 1 = RA/显式添加的 IPv6 地址做重复地址检测（DAD，RFC 4862）。
 *  链路本地地址（MAC 生成的 EUI-64）不做 DAD，立即可用。 */
#ifndef ARKTCP_CFG_IP6_DAD
#define ARKTCP_CFG_IP6_DAD 1
#endif

/** DAD 发送多少个 NS 探测（每个间隔 DAD_MS 毫秒） */
#ifndef ARKTCP_CFG_IP6_DAD_PROBES
#define ARKTCP_CFG_IP6_DAD_PROBES 1
#endif

/** DAD 探测间隔（毫秒），期满无冲突则转 PREFERRED */
#ifndef ARKTCP_CFG_IP6_DAD_MS
#define ARKTCP_CFG_IP6_DAD_MS 1000
#endif

/** 1 = MLD 主机侧（RFC 2710 / RFC 3810）：IPv6 组播组加入/离开、源过滤（SSM）、
 *  响应查询；调用 arktcp_mld_querier_start() 后可选路由器侧查询器。
 *  依赖 ARKTCP_CFG_IP6；关闭后不编译 MLD 代码。 */
#ifndef ARKTCP_CFG_MLD
#define ARKTCP_CFG_MLD 1
#endif

/** 同时加入的 IPv6 组播组数量（跨网卡合计，每项含源过滤列表） */
#ifndef ARKTCP_CFG_MLD_GROUPS
#define ARKTCP_CFG_MLD_GROUPS 4
#endif

/** 收到查询但最大响应延迟为 0 时的应答延迟（毫秒） */
#ifndef ARKTCP_CFG_MLD_REPORT_DELAY_MS
#define ARKTCP_CFG_MLD_REPORT_DELAY_MS 50
#endif

/** 默认 MLD 版本：2 = MLDv2（RFC 3810，含源过滤与 SSM）；1 = 仅 MLDv1（RFC 2710） */
#ifndef ARKTCP_CFG_MLD_VERSION
#define ARKTCP_CFG_MLD_VERSION 2
#endif

/** 每个组允许记录的最大源地址数；0 关闭源过滤 API（仅全组加入/离开） */
#ifndef ARKTCP_CFG_MLD_SOURCES
#define ARKTCP_CFG_MLD_SOURCES 4
#endif

/** 1 = 编译路由器侧查询器（通用查询、特定组查询、组员老化） */
#ifndef ARKTCP_CFG_MLD_QUERIER
#define ARKTCP_CFG_MLD_QUERIER 1
#endif

/** 可同时作为查询器的网卡数量 */
#ifndef ARKTCP_CFG_MLD_QUERIERS
#define ARKTCP_CFG_MLD_QUERIERS 1
#endif

/** 路由器侧跟踪的组员组数 */
#ifndef ARKTCP_CFG_MLD_ROUTER_GROUPS
#define ARKTCP_CFG_MLD_ROUTER_GROUPS 8
#endif

/** 查询器通用查询间隔（毫秒，RFC 3810 默认 125 秒） */
#ifndef ARKTCP_CFG_MLD_QUERY_INTERVAL_MS
#define ARKTCP_CFG_MLD_QUERY_INTERVAL_MS 125000
#endif

/** 启动阶段查询间隔（毫秒，默认 1/4 通用间隔） */
#ifndef ARKTCP_CFG_MLD_STARTUP_QUERY_MS
#define ARKTCP_CFG_MLD_STARTUP_QUERY_MS 31250
#endif

/** 启动阶段快速查询次数 */
#ifndef ARKTCP_CFG_MLD_STARTUP_QUERIES
#define ARKTCP_CFG_MLD_STARTUP_QUERIES 3
#endif

/** 健壮性变量（RFC 3810 Robustness Variable） */
#ifndef ARKTCP_CFG_MLD_ROBUSTNESS
#define ARKTCP_CFG_MLD_ROBUSTNESS 2
#endif

/** 最后组员查询间隔 LMI（毫秒） */
#ifndef ARKTCP_CFG_MLD_LMI_MS
#define ARKTCP_CFG_MLD_LMI_MS 1000
#endif

/** 最后组员查询次数 LMQC */
#ifndef ARKTCP_CFG_MLD_LMQC
#define ARKTCP_CFG_MLD_LMQC 2
#endif

/** IPv6 默认跳数上限 */
#ifndef ARKTCP_CFG_IP6_HOPLIMIT
#define ARKTCP_CFG_IP6_HOPLIMIT 64
#endif

/** IPv6 最小 MTU（RFC 8200 要求 1280，不做分片） */
#ifndef ARKTCP_CFG_IP6_MTU_MIN
#define ARKTCP_CFG_IP6_MTU_MIN 1280
#endif

/** 1 = IPv6 分片重组（RFC 8200 4.5）：收分片按 (src,dst,id) 归并，
 *  超时/重叠/超长丢弃；关掉后收到分片直接丢。 */
#ifndef ARKTCP_CFG_IP6_REASS
#define ARKTCP_CFG_IP6_REASS 1
#endif

/** 并发重组上下文数 */
#ifndef ARKTCP_CFG_IP6_REASS_MAX
#define ARKTCP_CFG_IP6_REASS_MAX 2
#endif

/** 单个报文最多缓存的分片数 */
#ifndef ARKTCP_CFG_IP6_REASS_MAX_FRAGS
#define ARKTCP_CFG_IP6_REASS_MAX_FRAGS 16
#endif

/** 单个报文重组后最大字节数（IPv6 头 + 载荷） */
#ifndef ARKTCP_CFG_IP6_REASS_MAX_SIZE
#define ARKTCP_CFG_IP6_REASS_MAX_SIZE 1500
#endif

/** 重组超时（毫秒） */
#ifndef ARKTCP_CFG_IP6_REASS_TIMEOUT_MS
#define ARKTCP_CFG_IP6_REASS_TIMEOUT_MS 30000
#endif

/** 1 = 输出超过 ip6_mtu 时按 RFC 8200 分片发送（插入 Fragment 头） */
#ifndef ARKTCP_CFG_IP6_FRAG_OUTPUT
#define ARKTCP_CFG_IP6_FRAG_OUTPUT 1
#endif

/** 1 = 启用 IPv6 主动路径 MTU 探测（PLPMTUD，RFC 8201/8899）。
 *  默认开启；应用需显式调用 arktcp_plpmtud_start() 才会发送探测包。 */
#ifndef ARKTCP_CFG_IP6_PLPMTUD
#define ARKTCP_CFG_IP6_PLPMTUD 1
#endif

/** 同时跟踪的目的地址数量 */
#ifndef ARKTCP_CFG_IP6_PLPMTUD_ENTRIES
#define ARKTCP_CFG_IP6_PLPMTUD_ENTRIES 4
#endif

/** 探测步长（字节） */
#ifndef ARKTCP_CFG_IP6_PLPMTUD_STEP
#define ARKTCP_CFG_IP6_PLPMTUD_STEP 100
#endif

/** 探测上限（字节，含 IPv6 报头） */
#ifndef ARKTCP_CFG_IP6_PLPMTUD_MAX
#define ARKTCP_CFG_IP6_PLPMTUD_MAX 1500
#endif

/** 单个探测尺寸等待应答的时间（毫秒） */
#ifndef ARKTCP_CFG_IP6_PLPMTUD_TIMEOUT_MS
#define ARKTCP_CFG_IP6_PLPMTUD_TIMEOUT_MS 1000
#endif

/** 同一尺寸最多发送的探测次数，用尽视为黑洞 */
#ifndef ARKTCP_CFG_IP6_PLPMTUD_PROBES
#define ARKTCP_CFG_IP6_PLPMTUD_PROBES 3
#endif

/** 判定黑洞后的退避时长（毫秒），期间不发探测 */
#ifndef ARKTCP_CFG_IP6_PLPMTUD_BACKOFF_MS
#define ARKTCP_CFG_IP6_PLPMTUD_BACKOFF_MS 60000
#endif


/** 1 = 启用 ICMPv6 回显应答（ping6）与差错报文学习 */
#ifndef ARKTCP_CFG_ICMP6
#define ARKTCP_CFG_ICMP6 1
#endif

/* IPv6 不能没有 ICMPv6：
 * NDP/DAD/MLD/PLPMTUD 全部建立在 ICMPv6 之上
 * （RFC 4443 / 4861 / 8201），关掉后协议栈只能当无层二层传输用。
 * 因此 IP6 打开时强制 ICMP6=1，避免裁剪成不可用状态。 */
#if ARKTCP_CFG_IP6
#ifdef ARKTCP_CFG_ICMP6
#undef ARKTCP_CFG_ICMP6
#endif
#define ARKTCP_CFG_ICMP6 1
#endif

/** UDP over IPv6 并发 PCB 数 */
#ifndef ARKTCP_CFG_UDP6_MAX_PCBS
#define ARKTCP_CFG_UDP6_MAX_PCBS 4
#endif

/* ------------------------------------------------------------------ */
/* UDP                                                                 */
/* ------------------------------------------------------------------ */
#ifndef ARKTCP_CFG_UDP_MAX_PCBS
#define ARKTCP_CFG_UDP_MAX_PCBS 8
#endif

/** UDP 接收回调返回 ERR_MEM 时是否保留报文等待下次重投（0=直接丢弃） */
#ifndef ARKTCP_CFG_UDP_HOLD_ON_BUSY
#define ARKTCP_CFG_UDP_HOLD_ON_BUSY 0
#endif

/* ------------------------------------------------------------------ */
/* TCP                                                                 */
/* ------------------------------------------------------------------ */
#ifndef ARKTCP_CFG_TCP_MAX_PCBS
#define ARKTCP_CFG_TCP_MAX_PCBS 8
#endif

/** 监听队列长度（已握手但未被 accept 的连接） */
#ifndef ARKTCP_CFG_TCP_BACKLOG
#define ARKTCP_CFG_TCP_BACKLOG 4
#endif

/** 单个监听端口的半开连接（SYN_RCVD）并发上限。
 *  0 表示只受 backlog 限制；设置后可对 SYN 泛洪单独限流。 */
#ifndef ARKTCP_CFG_TCP_SYN_MAX
#define ARKTCP_CFG_TCP_SYN_MAX 0
#endif

/** 半开连接保持时长（毫秒）：超时未完成握手直接回收，
 *  防止半开连接长期占用 PCB 与接收缓冲。0 表示不按时间回收
 *  （仍由 SYN-ACK 重传上限兜底）。 */
#ifndef ARKTCP_CFG_TCP_SYN_TIMEOUT_MS
#define ARKTCP_CFG_TCP_SYN_TIMEOUT_MS 20000
#endif

/** 本端最大报文段长度（不含 IP/TCP 头） */
#ifndef ARKTCP_CFG_TCP_MSS
#define ARKTCP_CFG_TCP_MSS 1460
#endif

/** 每连接发送队列上限（字节），超出后 write 返回背压 */
#ifndef ARKTCP_CFG_TCP_SND_BUF
#define ARKTCP_CFG_TCP_SND_BUF (4 * ARKTCP_CFG_TCP_MSS)
#endif

/** 全局 TCP 段控制块数量（含未发送/已发送未确认/乱序段） */
#ifndef ARKTCP_CFG_TCP_SEG_NUM
#define ARKTCP_CFG_TCP_SEG_NUM 24
#endif

/** 每连接接收缓冲字节数（由 RAM 堆分配） */
#ifndef ARKTCP_CFG_TCP_RCV_BUF
#define ARKTCP_CFG_TCP_RCV_BUF 4096
#endif

/** 初始拥塞窗口（字节）。RFC 6928 建议 10*MSS，但嵌入式
 *  默认 2*MSS 更保守；可按链路质量上调。 */
#ifndef ARKTCP_CFG_TCP_INIT_CWND
#define ARKTCP_CFG_TCP_INIT_CWND (2 * ARKTCP_CFG_TCP_MSS)
#endif

/** 初始慢启动阈值（字节） */
#ifndef ARKTCP_CFG_TCP_INIT_SSTHRESH
#define ARKTCP_CFG_TCP_INIT_SSTHRESH (8 * ARKTCP_CFG_TCP_MSS)
#endif

/** 初始 RTO（毫秒）与上下界 */
#ifndef ARKTCP_CFG_TCP_RTO_INIT_MS
#define ARKTCP_CFG_TCP_RTO_INIT_MS 1000
#endif
#ifndef ARKTCP_CFG_TCP_RTO_MIN_MS
#define ARKTCP_CFG_TCP_RTO_MIN_MS 200
#endif
#ifndef ARKTCP_CFG_TCP_RTO_MAX_MS
#define ARKTCP_CFG_TCP_RTO_MAX_MS 60000
#endif

/** 最大重传次数，超过则关闭连接 */
#ifndef ARKTCP_CFG_TCP_MAX_RETX
#define ARKTCP_CFG_TCP_MAX_RETX 8
#endif

/** 1 = 协商窗口扩大选项（RFC 7323）。大带宽时延积链路建议开 */
#ifndef ARKTCP_CFG_TCP_WND_SCALE
#define ARKTCP_CFG_TCP_WND_SCALE 1
#endif

/** 1 = 协商时间戳选项（RFC 7323：RTT 测量、PAWS 防回绕）。对端不支持时自动不启用 */
#ifndef ARKTCP_CFG_TCP_TIMESTAMP
#define ARKTCP_CFG_TCP_TIMESTAMP 1
#endif

/** 1 = 协商 SACK 选项（RFC 2018）：选择确认 + DSACK，丢包时只重传缺口 */
#ifndef ARKTCP_CFG_TCP_SACK
#define ARKTCP_CFG_TCP_SACK 1
#endif

/** 每个 SACK 选项最多携带的块数（含 DSACK 首块），受 TCP 头选项空间限制，1..4 */
#ifndef ARKTCP_CFG_TCP_SACK_BLOCKS
#define ARKTCP_CFG_TCP_SACK_BLOCKS 4
#endif

/** 1 = 显式拥塞通知（RFC 3168）：SYN 协商 ECE/CWR，数据段打 ECT(0)，
 *  收到 CE 回 ECE、收到 ECE 时收缩窗口并发 CWR。双方都支持才生效 */
#ifndef ARKTCP_CFG_TCP_ECN
#define ARKTCP_CFG_TCP_ECN 1
#endif

/** 1 = NewReno 快速恢复（RFC 6582）：快速重传后按部分确认继续重传，不必等 RTO */
#ifndef ARKTCP_CFG_TCP_FAST_RECOVERY
#define ARKTCP_CFG_TCP_FAST_RECOVERY 1
#endif

/** 1 = 启用 TCP 保活 */
#ifndef ARKTCP_CFG_TCP_KEEPALIVE
#define ARKTCP_CFG_TCP_KEEPALIVE 1
#endif

/** 保活空闲时间（秒）与探测间隔（秒）、失败次数 */
#ifndef ARKTCP_CFG_TCP_KEEPIDLE_S
#define ARKTCP_CFG_TCP_KEEPIDLE_S 7200
#endif
#ifndef ARKTCP_CFG_TCP_KEEPINTVL_S
#define ARKTCP_CFG_TCP_KEEPINTVL_S 75
#endif
#ifndef ARKTCP_CFG_TCP_KEEPCNT
#define ARKTCP_CFG_TCP_KEEPCNT 9
#endif

/** TIME_WAIT 时长（毫秒），标准为 2MSL，默认 2*30s */
#ifndef ARKTCP_CFG_TCP_TIME_WAIT_MS
#define ARKTCP_CFG_TCP_TIME_WAIT_MS (2 * 30 * 1000)
#endif

/** 延迟 ACK 最大等待（毫秒）。置 0 表示禁用延迟确认（收到数据立即回 ACK）。 */
#ifndef ARKTCP_CFG_TCP_ACK_DELAY_MS
#define ARKTCP_CFG_TCP_ACK_DELAY_MS 200
#endif

/** 每收到多少个可确认的段就立即回 ACK（RFC 1122 要求至少每两个满长段一次）。
 *  必须 >= 1；1 等价于完全关闭延迟确认。 */
#ifndef ARKTCP_CFG_TCP_ACK_EVERY
#define ARKTCP_CFG_TCP_ACK_EVERY 2
#endif

/** 1 = CUBIC 拥塞控制（RFC 8312 的整数近似实现），0 = 经典 Reno AIMD。
 *  CUBIC 在长肥管道上收敛更快、更公平；Reno 实现更省代码。 */
#ifndef ARKTCP_CFG_TCP_CC_CUBIC
#define ARKTCP_CFG_TCP_CC_CUBIC 1
#endif

/** 1 = 支持乱序报文缓存（推荐；关闭可省内存但吞吐差） */
#ifndef ARKTCP_CFG_TCP_OOOSEQ
#define ARKTCP_CFG_TCP_OOOSEQ 1
#endif

/** 乱序缓存上限（字节/连接） */
#ifndef ARKTCP_CFG_TCP_OOOSEQ_MAX
#define ARKTCP_CFG_TCP_OOOSEQ_MAX 2048
#endif

/* ------------------------------------------------------------------ */
/* DHCP / DNS                                                          */
/* ------------------------------------------------------------------ */
#ifndef ARKTCP_CFG_DHCP
#define ARKTCP_CFG_DHCP 1
#endif
#ifndef ARKTCP_CFG_DHCP_MAX_RETRY
#define ARKTCP_CFG_DHCP_MAX_RETRY 4
#endif
/** 1 = DHCP 拿到的 DNS 服务器自动配置到解析器（BOUND/INFORM 时） */
#ifndef ARKTCP_CFG_DHCP_APPLY_DNS
#define ARKTCP_CFG_DHCP_APPLY_DNS 1
#endif
/** 1 = 解析 RFC 3442 无分类静态路由，取默认路由覆盖网关 */
#ifndef ARKTCP_CFG_DHCP_CLASSLESS_ROUTE
#define ARKTCP_CFG_DHCP_CLASSLESS_ROUTE 1
#endif
/** 1 = 绑定地址后广播免费 ARP（上线通告/冲突检测） */
#ifndef ARKTCP_CFG_DHCP_ANNOUNCE
#define ARKTCP_CFG_DHCP_ANNOUNCE 1
#endif

/** 1 = 编译 DHCP 服务端（RFC 2131 / 2132，与 lwIP dhcps 能力对齐） */
#ifndef ARKTCP_CFG_DHCPS
#define ARKTCP_CFG_DHCPS 1
#endif
/** 地址池上限（同时也是租约表槽位数） */
#ifndef ARKTCP_CFG_DHCPS_LEASES
#define ARKTCP_CFG_DHCPS_LEASES 8
#endif
/** 静态绑定表槽位 */
#ifndef ARKTCP_CFG_DHCPS_STATIC
#define ARKTCP_CFG_DHCPS_STATIC 4
#endif
/** 应答构造缓冲（需容纳最小 BOOTP 300 字节 + 选项） */
#ifndef ARKTCP_CFG_DHCPS_BUF
#define ARKTCP_CFG_DHCPS_BUF 576
#endif
/** 默认租期（秒） */
#ifndef ARKTCP_CFG_DHCPS_LEASE_S
#define ARKTCP_CFG_DHCPS_LEASE_S 3600u
#endif
/** OFFER 占位保持时长（毫秒），超时未 REQUEST 则释放 */
#ifndef ARKTCP_CFG_DHCPS_OFFER_HOLD_MS
#define ARKTCP_CFG_DHCPS_OFFER_HOLD_MS 60000u
#endif
/** 客户端 DECLINE 后地址保留时长（毫秒），期间不再分配 */
#ifndef ARKTCP_CFG_DHCPS_DECLINE_HOLD_MS
#define ARKTCP_CFG_DHCPS_DECLINE_HOLD_MS 60000u
#endif

#ifndef ARKTCP_CFG_DNS
#define ARKTCP_CFG_DNS 1
#endif
/** 同时进行的 DNS 查询数 */
/* DHCPv6 (RFC 8415)                                                   */
#ifndef ARKTCP_CFG_DHCP6
#define ARKTCP_CFG_DHCP6 1
#endif
/** 单条消息状态下的最大重传次数（超过后进入下一状态或放弃）。 */
#ifndef ARKTCP_CFG_DHCP6_MAX_RETRY
#define ARKTCP_CFG_DHCP6_MAX_RETRY 4
#endif
/** 1 = Solicit/Information-request 携带 Rapid Commit（RFC 8415 21.14）。 */
#ifndef ARKTCP_CFG_DHCP6_RAPID_COMMIT
#define ARKTCP_CFG_DHCP6_RAPID_COMMIT 0
#endif
/** 等待 Advertise/Reply 的基础重传超时（毫秒）。 */
#ifndef ARKTCP_CFG_DHCP6_TIMEOUT_MS
#define ARKTCP_CFG_DHCP6_TIMEOUT_MS 1000
#endif
/** 1 = 同时请求前缀委派 IA_PD（RFC 8415 21.21/21.22）。 */
#ifndef ARKTCP_CFG_DHCP6_PD
#define ARKTCP_CFG_DHCP6_PD 1
#endif

/* PTP (IEEE 1588-2008)                                                 */
#ifndef ARKTCP_CFG_PTP
#define ARKTCP_CFG_PTP 1
#endif

/* DHCPv6 服务端 (RFC 8415)                                             */
#ifndef ARKTCP_CFG_DHCP6S
#define ARKTCP_CFG_DHCP6S 1
#endif
/** IA_NA 租约槽位数（地址池上限）。 */
#ifndef ARKTCP_CFG_DHCP6S_LEASES
#define ARKTCP_CFG_DHCP6S_LEASES 8
#endif
/** IA_PD 委派前缀槽位数。 */
#ifndef ARKTCP_CFG_DHCP6S_PD_LEASES
#define ARKTCP_CFG_DHCP6S_PD_LEASES 4
#endif
/** 服务端应答构造缓冲（字节）。 */
#ifndef ARKTCP_CFG_DHCP6S_BUF
#define ARKTCP_CFG_DHCP6S_BUF 256
#endif
/** 客户端 DUID 保存上限（字节）。 */
#ifndef ARKTCP_CFG_DHCP6S_DUID_MAX
#define ARKTCP_CFG_DHCP6S_DUID_MAX 32
#endif
/** 客户端 DECLINE 后地址保留时长（毫秒）。 */
#ifndef ARKTCP_CFG_DHCP6S_DECLINE_HOLD_MS
#define ARKTCP_CFG_DHCP6S_DECLINE_HOLD_MS 60000u
#endif

#ifndef ARKTCP_CFG_DNS_MAX_QUERIES
#define ARKTCP_CFG_DNS_MAX_QUERIES 2
#endif
/** DNS 服务器数量 */
#ifndef ARKTCP_CFG_DNS_MAX_SERVERS
#define ARKTCP_CFG_DNS_MAX_SERVERS 2
#endif
/** DNS 本地缓存条目数（0 = 关闭缓存） */
#ifndef ARKTCP_CFG_DNS_CACHE_SIZE
#define ARKTCP_CFG_DNS_CACHE_SIZE 8
#endif
/** 缓存条目最大存活时间（秒）；取响应 TTL 与此值较小者 */
#ifndef ARKTCP_CFG_DNS_CACHE_MAX_TTL
#define ARKTCP_CFG_DNS_CACHE_MAX_TTL 300u
#endif
/** 负缓存（NXDOMAIN/无 A 记录）存活时间（秒）；0 = 关闭负缓存 */
#ifndef ARKTCP_CFG_DNS_TCP
#define ARKTCP_CFG_DNS_TCP 1
#endif

#ifndef ARKTCP_CFG_DNS_TCP_BUF
#define ARKTCP_CFG_DNS_TCP_BUF 1200
#endif

/** 1 = 编译 DNS over TLS (DoT) / DNS over HTTPS (DoH) 同步客户端。
 *     两者只负责 DNS 报文与 TLS/HTTP 封装，TLS 会话由移植层通过
 *     arktcp_dns_set_tls() 注入（同 lwIP + mbedTLS 的分工）。 */
#ifndef ARKTCP_CFG_DNS_SECURE
#define ARKTCP_CFG_DNS_SECURE 1
#endif

/** DoT/DoH 收发缓冲：需容纳最大 DNS 响应（含 DoT 的 2 字节长度前缀） */
#ifndef ARKTCP_CFG_DNS_SECURE_BUF
#define ARKTCP_CFG_DNS_SECURE_BUF 1200
#endif

#ifndef ARKTCP_CFG_DNS_NEG_TTL_S
#define ARKTCP_CFG_DNS_NEG_TTL_S 30u
#endif
/** 同名查询并发去重时，每个查询可挂的等待者数量 */
#ifndef ARKTCP_CFG_DNS_MAX_WAITERS
#define ARKTCP_CFG_DNS_MAX_WAITERS 3
#endif

/* ------------------------------------------------------------------ */
/* IPv4 链路本地地址（AutoIP，RFC 3927）                               */
/* ------------------------------------------------------------------ */
/** 1 = AutoIP：ARP 探测选择 169.254/16 地址，与 DHCP 失败回退配合使用 */
#ifndef ARKTCP_CFG_AUTOIP
#define ARKTCP_CFG_AUTOIP 1
#endif
/** 同时支持 AutoIP 的网卡数（定长表项） */
#ifndef ARKTCP_CFG_AUTOIP_MAX
#define ARKTCP_CFG_AUTOIP_MAX 1
#endif
/** 首次探测前的随机等待上限（毫秒） */
#ifndef ARKTCP_CFG_AUTOIP_PROBE_WAIT_MS
#define ARKTCP_CFG_AUTOIP_PROBE_WAIT_MS 1000u
#endif
/** 相邻两次探测的间隔区间（毫秒，区间内随机） */
#ifndef ARKTCP_CFG_AUTOIP_PROBE_MIN_MS
#define ARKTCP_CFG_AUTOIP_PROBE_MIN_MS 1000u
#endif
#ifndef ARKTCP_CFG_AUTOIP_PROBE_MAX_MS
#define ARKTCP_CFG_AUTOIP_PROBE_MAX_MS 2000u
#endif
/** 无冲突判定前发送的探测次数（≥1） */
#ifndef ARKTCP_CFG_AUTOIP_PROBES
#define ARKTCP_CFG_AUTOIP_PROBES 3
#endif
/** 探测通过到首次通告的等待（毫秒） */
#ifndef ARKTCP_CFG_AUTOIP_ANNOUNCE_WAIT_MS
#define ARKTCP_CFG_AUTOIP_ANNOUNCE_WAIT_MS 2000u
#endif
/** 通告次数与间隔（毫秒） */
#ifndef ARKTCP_CFG_AUTOIP_ANNOUNCE_NUM
#define ARKTCP_CFG_AUTOIP_ANNOUNCE_NUM 2
#endif
#ifndef ARKTCP_CFG_AUTOIP_ANNOUNCE_INTERVAL_MS
#define ARKTCP_CFG_AUTOIP_ANNOUNCE_INTERVAL_MS 2000u
#endif
/** 限速：窗口内允许的最大冲突次数与窗口长度（毫秒） */
#ifndef ARKTCP_CFG_AUTOIP_MAX_CONFLICTS
#define ARKTCP_CFG_AUTOIP_MAX_CONFLICTS 10
#endif
#ifndef ARKTCP_CFG_AUTOIP_RATE_LIMIT_MS
#define ARKTCP_CFG_AUTOIP_RATE_LIMIT_MS 60000u
#endif
/** 绑定后的守备窗口（毫秒）：窗口内冲突先通告一次，之后才重选地址 */
#ifndef ARKTCP_CFG_AUTOIP_DEFEND_MS
#define ARKTCP_CFG_AUTOIP_DEFEND_MS 10000u
#endif

/* ------------------------------------------------------------------ */
/* 接收环形缓冲                                                        */
/* ------------------------------------------------------------------ */
/** 1 = 环形缓冲记录因空间不足丢弃的帧数（push_drop） */
#ifndef ARKTCP_CFG_RINGBUF_STATS
#define ARKTCP_CFG_RINGBUF_STATS 1
#endif

/* ------------------------------------------------------------------ */
/* 链路层（VLAN / 混杂 / 组播 MAC 过滤 / 回环）                        */
/* ------------------------------------------------------------------ */
/** 1 = 支持 802.1Q VLAN 标签：每网卡可设 VLAN ID，输出自动打标签，
 *  输入按网卡 VLAN 过滤（0 = 不过滤，接受无标签与任意 VID）。 */
#ifndef ARKTCP_CFG_ETH_VLAN
#define ARKTCP_CFG_ETH_VLAN 1
#endif

/** 1 = 支持混杂模式与抓包回调（见 arktcp_netif_set_promisc /
 *  arktcp_netif_set_capture）。关闭后这两个接口为空操作。 */
#ifndef ARKTCP_CFG_ETH_PROMISC
#define ARKTCP_CFG_ETH_PROMISC 1
#endif

/** 每网卡的组播 MAC 过滤表容量（0 = 关闭该能力，组播帧一律上送）。
 *  表由 IGMP/MLD 加入组时自动维护，也可用 arktcp_netif_mcast_mac_add 手工
 *  添加；只有调用 arktcp_netif_set_mcast_filter(netif, 1) 后才真正生效。 */
/** 以太网非 IP/ARP 协议的处理钩子数量（如 PTP 0x88F7）。 */
#ifndef ARKTCP_CFG_ETH_HANDLERS
#define ARKTCP_CFG_ETH_HANDLERS 2
#endif

#ifndef ARKTCP_CFG_ETH_MCAST_MAC
#define ARKTCP_CFG_ETH_MCAST_MAC 8
#endif

/** 1 = 提供回环网卡（127.0.0.1/8，可收发本机 TCP/UDP）。
 *  可用 arktcp_loopif_init() 注册，或 -D=0 完全裁剪。 */
#ifndef ARKTCP_CFG_LOOPIF
#define ARKTCP_CFG_LOOPIF 1
#endif

/* ------------------------------------------------------------------ */
/* 发送背压                                                            */
/* ------------------------------------------------------------------ */
/** 驱动忙时的待发帧队列深度（0 = 关闭，直接丢弃并计数） */
#ifndef ARKTCP_CFG_TX_QUEUE_LEN
#define ARKTCP_CFG_TX_QUEUE_LEN 2
#endif

/* ------------------------------------------------------------------ */
/* 套接字兼容层（可选）                                                */
/* ------------------------------------------------------------------ */
/** 1 = 静态路由表（见 arktcp_route.h）；关闭后退化为「直连 + 默认网关」 */
#ifndef ARKTCP_CFG_ROUTE
#define ARKTCP_CFG_ROUTE 1
#endif

/** IPv4 / IPv6 静态路由表项上限 */
#ifndef ARKTCP_CFG_ROUTE4_MAX
#define ARKTCP_CFG_ROUTE4_MAX 8
#endif
#ifndef ARKTCP_CFG_ROUTE6_MAX
#define ARKTCP_CFG_ROUTE6_MAX 8
#endif

/** 1 = RIP v2（RFC 2453，UDP/520）与 RIPng（RFC 2080，UDP/521）动态路由。
 *  学习结果写入 arktcp_route4/route6 静态路由表；路由表容量应不小于
 *  ARKTCP_CFG_RIP_ROUTES（默认两者都是 8）。 */
#ifndef ARKTCP_CFG_RIP
#define ARKTCP_CFG_RIP 1
#endif
/** 参与 RIP 的接口数上限 */
#ifndef ARKTCP_CFG_RIP_MAX_IF
#define ARKTCP_CFG_RIP_MAX_IF 3
#endif
/** 学习到的路由条数上限（IPv4 / IPv6 各自一张表） */
#ifndef ARKTCP_CFG_RIP_ROUTES
#define ARKTCP_CFG_RIP_ROUTES 8
#endif
/** 周期更新间隔（毫秒；RFC 2453 建议 30 s） */
#ifndef ARKTCP_CFG_RIP_UPDATE_MS
#define ARKTCP_CFG_RIP_UPDATE_MS 30000u
#endif
/** 路由超时（毫秒；RFC 2453 建议 180 s） */
#ifndef ARKTCP_CFG_RIP_TIMEOUT_MS
#define ARKTCP_CFG_RIP_TIMEOUT_MS 180000u
#endif
/** 超时后继续以 metric 16 通告的时间（毫秒；RFC 2453 建议 120 s） */
#ifndef ARKTCP_CFG_RIP_GARBAGE_MS
#define ARKTCP_CFG_RIP_GARBAGE_MS 120000u
#endif
/** 默认水平分割模式：0 关闭 / 1 水平分割 / 2 毒性逆转 */
#ifndef ARKTCP_CFG_RIP_SPLIT
#define ARKTCP_CFG_RIP_SPLIT 2
#endif
/** 触发更新最小间隔（毫秒） */
#ifndef ARKTCP_CFG_RIP_TRIGGER_MS
#define ARKTCP_CFG_RIP_TRIGGER_MS 1000u
#endif

/** 1 = 入口/出口报文过滤钩子（ACL 挂载点，见 arktcp_filter.h） */
#ifndef ARKTCP_CFG_FILTER
#define ARKTCP_CFG_FILTER 1
#endif

/** 过滤钩子槽位数（按注册顺序串行执行） */
#ifndef ARKTCP_CFG_FILTER_HOOKS
#define ARKTCP_CFG_FILTER_HOOKS 2
#endif

/** 1 = 编译 BSD 风格非阻塞 socket 封装 */
#ifndef ARKTCP_CFG_SOCKET_API
#define ARKTCP_CFG_SOCKET_API 1
#endif
#ifndef ARKTCP_CFG_SOCKET_MAX
#define ARKTCP_CFG_SOCKET_MAX 8
#endif
/** 1 = 提供 inet_pton / inet_ntop / inet_addr 地址字符串转换（BSD 兼容） */
#ifndef ARKTCP_CFG_INET_UTIL
#define ARKTCP_CFG_INET_UTIL 1
#endif
/** getaddrinfo 结果静态池条目数（1 = 只支持单条结果） */
#ifndef ARKTCP_CFG_ADDRINFO_MAX
#define ARKTCP_CFG_ADDRINFO_MAX 4
#endif

/* ------------------------------------------------------------------ */
/* 网络工具（应用层协议客户端/响应器）                                 */
/* ------------------------------------------------------------------ */
/** SNTP 客户端（RFC 4330，IPv4、无认证、无 IPv6 传输） */
#ifndef ARKTCP_CFG_SNTP
#define ARKTCP_CFG_SNTP 1
#endif
/** SNTP 同时挂起的请求数与单次重传次数 */
#ifndef ARKTCP_CFG_SNTP_MAX_REQ
#define ARKTCP_CFG_SNTP_MAX_REQ 1
#endif
#ifndef ARKTCP_CFG_SNTP_MAX_RETRY
#define ARKTCP_CFG_SNTP_MAX_RETRY 3
#endif
/** SNTP 重传间隔（毫秒） */
#ifndef ARKTCP_CFG_SNTP_TIMEOUT_MS
#define ARKTCP_CFG_SNTP_TIMEOUT_MS 2000u
#endif

/** TFTP 客户端（RFC 1350；octet/netascii；blksize/timeout/tsize 选项 RFC 2347/2348/2349） */
#ifndef ARKTCP_CFG_TFTP
#define ARKTCP_CFG_TFTP 1
#endif
/** TFTP 同时进行的传输数 */
#ifndef ARKTCP_CFG_TFTP_MAX
#define ARKTCP_CFG_TFTP_MAX 1
#endif
/** TFTP 数据块大小（协商上限，512..1468） */
#ifndef ARKTCP_CFG_TFTP_BLKSIZE
#define ARKTCP_CFG_TFTP_BLKSIZE 1024u
#endif
/** 单次传输最大重传次数 */
#ifndef ARKTCP_CFG_TFTP_MAX_RETRY
#define ARKTCP_CFG_TFTP_MAX_RETRY 4
#endif
/** 传输超时（毫秒） */
#ifndef ARKTCP_CFG_TFTP_TIMEOUT_MS
#define ARKTCP_CFG_TFTP_TIMEOUT_MS 2000u
#endif

/** HTTP/1.1 客户端（GET/HEAD/POST、Keep-Alive 关闭、chunked 解码） */
#ifndef ARKTCP_CFG_HTTP
#define ARKTCP_CFG_HTTP 1
#endif
/** HTTP 同时进行的请求数 */
#ifndef ARKTCP_CFG_HTTP_MAX
#define ARKTCP_CFG_HTTP_MAX 1
#endif
/** 请求行 + 头部最大字节数 */
#ifndef ARKTCP_CFG_HTTP_HDR_MAX
#define ARKTCP_CFG_HTTP_HDR_MAX 512
#endif
/** 单次请求超时（毫秒） */
#ifndef ARKTCP_CFG_HTTP_TIMEOUT_MS
#define ARKTCP_CFG_HTTP_TIMEOUT_MS 10000u
#endif
/** 响应体分块交付的缓冲大小（也是 RAM 缓冲上限） */
/** HTTP keep-alive 连接池（响应可完整定界时保留连接复用） */
#ifndef ARKTCP_CFG_HTTP_KEEPALIVE
#define ARKTCP_CFG_HTTP_KEEPALIVE 1
#endif
/** 空闲连接池槽位 */
#ifndef ARKTCP_CFG_HTTP_KEEP_MAX
#define ARKTCP_CFG_HTTP_KEEP_MAX 2
#endif
/** 空闲连接保留时长（毫秒） */
#ifndef ARKTCP_CFG_HTTP_KEEP_IDLE_MS
#define ARKTCP_CFG_HTTP_KEEP_IDLE_MS 15000u
#endif
/** 默认最大重定向跟随次数上限（调用方可另行指定） */
#ifndef ARKTCP_CFG_HTTP_REDIRECT_MAX
#define ARKTCP_CFG_HTTP_REDIRECT_MAX 4
#endif
/** Host 首部/重定向目标站点名缓冲 */
#ifndef ARKTCP_CFG_HTTP_HOST_MAX
#define ARKTCP_CFG_HTTP_HOST_MAX 64
#endif
/** 请求路径缓冲 */
#ifndef ARKTCP_CFG_HTTP_PATH_MAX
#define ARKTCP_CFG_HTTP_PATH_MAX 128
#endif

#ifndef ARKTCP_CFG_HTTP_BODY_CHUNK
#define ARKTCP_CFG_HTTP_BODY_CHUNK 512
#endif

/** MQTT 3.1.1 客户端（QoS0/QoS1、订阅、保活） */
#ifndef ARKTCP_CFG_MQTT
#define ARKTCP_CFG_MQTT 1
#endif
/** MQTT 发送缓冲区（单条报文最大字节数） */
#ifndef ARKTCP_CFG_MQTT_TX_BUF
#define ARKTCP_CFG_MQTT_TX_BUF 512
#endif
/** MQTT 接收缓冲区（单条报文最大字节数） */
#ifndef ARKTCP_CFG_MQTT_RX_BUF
#define ARKTCP_CFG_MQTT_RX_BUF 512
#endif
/** MQTT 同时挂起的 QoS1 待确认报文数 */
#ifndef ARKTCP_CFG_MQTT_INFLIGHT
#define ARKTCP_CFG_MQTT_INFLIGHT 2
#endif
/** MQTT 订阅槽位数 */
#ifndef ARKTCP_CFG_MQTT_SUBS
#define ARKTCP_CFG_MQTT_SUBS 2
#endif
/** MQTT 保活间隔（秒，0 = 不发送 PINGREQ） */
#ifndef ARKTCP_CFG_MQTT_KEEPALIVE_S
#define ARKTCP_CFG_MQTT_KEEPALIVE_S 60u
#endif
/** MQTT 主题字符串最大长度（含结尾 0） */
#ifndef ARKTCP_CFG_MQTT_TOPIC_MAX
#define ARKTCP_CFG_MQTT_TOPIC_MAX 64
#endif
/** MQTT 连接建立超时（毫秒） */
#ifndef ARKTCP_CFG_MQTT_CONNECT_TIMEOUT_MS
#define ARKTCP_CFG_MQTT_CONNECT_TIMEOUT_MS 10000u
#endif
/** MQTT QoS1 等待应答的重传间隔（毫秒） */
#ifndef ARKTCP_CFG_MQTT_RETRY_MS
#define ARKTCP_CFG_MQTT_RETRY_MS 5000u
#endif
/** MQTT 单条报文最大重传次数 */
#ifndef ARKTCP_CFG_MQTT_MAX_RETRY
#define ARKTCP_CFG_MQTT_MAX_RETRY 3
#endif
/** MQTT 每条挂起报文用于重传的备份缓冲区（0 = 不重传） */
#ifndef ARKTCP_CFG_MQTT_INFLIGHT_BUF
#define ARKTCP_CFG_MQTT_INFLIGHT_BUF 256
#endif

/** MQTT 5.0 支持（属性、原因码、共享订阅等）；关闭后只剩 3.1.1 代码路径 */
#ifndef ARKTCP_CFG_MQTT_V5
#define ARKTCP_CFG_MQTT_V5 1
#endif
/** 入方向主题别名表容量（v5；0 = 不解析别名） */
#ifndef ARKTCP_CFG_MQTT_ALIAS_MAX
#define ARKTCP_CFG_MQTT_ALIAS_MAX 4
#endif

/** mDNS 响应器 + 浏览器（RFC 6762/6763，IPv4/IPv6；A/AAAA 与 PTR/SRV/TXT） */
#ifndef ARKTCP_CFG_MDNS
#define ARKTCP_CFG_MDNS 1
#endif
/** 注册的主机名/服务数量上限 */
#ifndef ARKTCP_CFG_MDNS_MAX_HOSTS
#define ARKTCP_CFG_MDNS_MAX_HOSTS 1
#endif
#ifndef ARKTCP_CFG_MDNS_MAX_SERVICES
#define ARKTCP_CFG_MDNS_MAX_SERVICES 2
#endif
/** 名字最大长度（含 .local 后缀） */
#ifndef ARKTCP_CFG_MDNS_NAME_MAX
#define ARKTCP_CFG_MDNS_NAME_MAX 64
#endif
/** 单条应答报文缓冲（含所有记录） */
#ifndef ARKTCP_CFG_MDNS_BUF
#define ARKTCP_CFG_MDNS_BUF 768
#endif
/** 主机 A 记录 TTL（秒） */
#ifndef ARKTCP_CFG_MDNS_TTL_HOST
#define ARKTCP_CFG_MDNS_TTL_HOST 120u
#endif
/** 服务记录 TTL（秒） */
#ifndef ARKTCP_CFG_MDNS_TTL_SVC
#define ARKTCP_CFG_MDNS_TTL_SVC 4500u
#endif
 /** 公告前做探针（RFC 6762 §8.1，3 次 250 ms）并允许冲突自动改名 */
#ifndef ARKTCP_CFG_MDNS_PROBE
#define ARKTCP_CFG_MDNS_PROBE 1
#endif
/** DNS-SD 浏览器并发数量上限 */
#ifndef ARKTCP_CFG_MDNS_BROWSE_MAX
#define ARKTCP_CFG_MDNS_BROWSE_MAX 2
#endif
/** 每个浏览器的结果槽位数 */
#ifndef ARKTCP_CFG_MDNS_BROWSE_RESULTS
#define ARKTCP_CFG_MDNS_BROWSE_RESULTS 4
#endif
/** mDNS over IPv6（需同时开启 ARKTCP_CFG_IP6） */
#ifndef ARKTCP_CFG_MDNS_IP6
#define ARKTCP_CFG_MDNS_IP6 1
#endif

/* ------------------------------------------------------------------ */
/* SNMP v2c agent                                                      */
/* ------------------------------------------------------------------ */
/** SNMP v2c agent（GET/GETNEXT/GETBULK + Trap 发送） */
#ifndef ARKTCP_CFG_SNMP
#define ARKTCP_CFG_SNMP 1
#endif
/** 应用可注册的静态标量对象槽位（内置 MIB 不占这些槽位） */
#ifndef ARKTCP_CFG_SNMP_OBJECTS
#define ARKTCP_CFG_SNMP_OBJECTS 16
#endif
/** 应用可注册的子树（表格）槽位 */
#ifndef ARKTCP_CFG_SNMP_SUBTREES
#define ARKTCP_CFG_SNMP_SUBTREES 4
#endif
/** 请求/响应编解码缓冲（单块静态内存） */
#ifndef ARKTCP_CFG_SNMP_BUF
#define ARKTCP_CFG_SNMP_BUF 1024
#endif
/** 单个请求最多处理的 varbind 数（GETBULK 输出总数也受此约束） */
#ifndef ARKTCP_CFG_SNMP_MAX_VBS
#define ARKTCP_CFG_SNMP_MAX_VBS 16
#endif
/** 默认社区名 */
#ifndef ARKTCP_CFG_SNMP_COMMUNITY
#define ARKTCP_CFG_SNMP_COMMUNITY "public"
#endif
/** 社区名最大长度 */
#ifndef ARKTCP_CFG_SNMP_COMMUNITY_MAX
#define ARKTCP_CFG_SNMP_COMMUNITY_MAX 32
#endif
/** SNMPv3 USM 用户槽位（0 = 关闭 v3，只保留 v2c） */
#ifndef ARKTCP_CFG_SNMP_USERS
#define ARKTCP_CFG_SNMP_USERS 4
#endif
/** USM 用户名最大长度 */
#ifndef ARKTCP_CFG_SNMP_USER_MAX
#define ARKTCP_CFG_SNMP_USER_MAX 32
#endif
/** USM 口令最大长度（认证/隐私口令各自） */
#ifndef ARKTCP_CFG_SNMP_PASS_MAX
#define ARKTCP_CFG_SNMP_PASS_MAX 32
#endif

/* ------------------------------------------------------------------ */
/* ------------------------------------------------------------------ */
/* HTTP 服务端                                                         */
/* ------------------------------------------------------------------ */
/** 1 = 编译 HTTP/1.1 服务端（GET/HEAD、keep-alive、应用回调响应）。 */
#ifndef ARKTCP_CFG_HTTPSRV
#define ARKTCP_CFG_HTTPSRV 1
#endif
/** 最大并发连接数（每连接一块请求缓冲 + 一块响应缓冲）。 */
#ifndef ARKTCP_CFG_HTTPSRV_CONNS
#define ARKTCP_CFG_HTTPSRV_CONNS 2
#endif
/** 默认监听端口。 */
#ifndef ARKTCP_CFG_HTTPSRV_PORT
#define ARKTCP_CFG_HTTPSRV_PORT 80
#endif
/** 请求行 + 头部累计缓冲（含流水线请求残留）。 */
#ifndef ARKTCP_CFG_HTTPSRV_REQ_BUF
#define ARKTCP_CFG_HTTPSRV_REQ_BUF 512
#endif
/** 响应头 + 可内联的响应体缓冲。 */
#ifndef ARKTCP_CFG_HTTPSRV_RESP_BUF
#define ARKTCP_CFG_HTTPSRV_RESP_BUF 1024
#endif
/** keep-alive 空闲超时（毫秒），超时中止连接。 */
#ifndef ARKTCP_CFG_HTTPSRV_IDLE_MS
#define ARKTCP_CFG_HTTPSRV_IDLE_MS 30000u
#endif


/* ------------------------------------------------------------------ */
/* WebSocket 客户端（RFC 6455）                                        */
/* ------------------------------------------------------------------ */
/** 1 = 编译 WebSocket 客户端（握手 + 帧收发 + 分片 + Ping/Pong + Close）。 */
#ifndef ARKTCP_CFG_WS
#define ARKTCP_CFG_WS 1
#endif
/** 并发连接数（每连接一块 RX 缓冲 + 一块重组缓冲）。 */
#ifndef ARKTCP_CFG_WS_CONNS
#define ARKTCP_CFG_WS_CONNS 2
#endif
/** 接收缓冲：单次可解析的最大帧长度。 */
#ifndef ARKTCP_CFG_WS_RX_BUF
#define ARKTCP_CFG_WS_RX_BUF 512
#endif
/** 分片重组缓冲：一条完整消息的上限。 */
#ifndef ARKTCP_CFG_WS_MSG_BUF
#define ARKTCP_CFG_WS_MSG_BUF 512
#endif
/** 发送掩码暂存块（链路 MSS 以内即可）。 */
#ifndef ARKTCP_CFG_WS_TX_BUF
#define ARKTCP_CFG_WS_TX_BUF 256
#endif
/** Host / Path 缓冲长度。 */
#ifndef ARKTCP_CFG_WS_URI_MAX
#define ARKTCP_CFG_WS_URI_MAX 64
#endif
/** TCP 连接 + 握手的总超时（毫秒）。 */
#ifndef ARKTCP_CFG_WS_HANDSHAKE_MS
#define ARKTCP_CFG_WS_HANDSHAKE_MS 10000u
#endif
/** 空闲心跳间隔（毫秒），0 = 不发心跳。 */
#ifndef ARKTCP_CFG_WS_PING_MS
#define ARKTCP_CFG_WS_PING_MS 0u
#endif

/* ------------------------------------------------------------------ */
/* CoAP（RFC 7252 / Observe RFC 7641 / Blockwise RFC 7959）             */
/* ------------------------------------------------------------------ */
/** 1 = 编译 CoAP 客户端与服务端。 */
#ifndef ARKTCP_CFG_COAP
#define ARKTCP_CFG_COAP 1
#endif
/** 服务端默认监听端口。 */
#ifndef ARKTCP_CFG_COAP_PORT
#define ARKTCP_CFG_COAP_PORT 5683
#endif
/** 客户端请求槽位数量（每个槽位含路径与载荷缓冲）。 */
#ifndef ARKTCP_CFG_COAP_CLIENTS
#define ARKTCP_CFG_COAP_CLIENTS 4
#endif
/** 客户端请求载荷缓冲（字节）。 */
#ifndef ARKTCP_CFG_COAP_CLIENT_BUF
#define ARKTCP_CFG_COAP_CLIENT_BUF 256
#endif
/** 报文编解码临时缓冲（服务端响应与客户端请求共用）。 */
#ifndef ARKTCP_CFG_COAP_BUF
#define ARKTCP_CFG_COAP_BUF 512
#endif
/** 服务端 Observe 观察者表容量。 */
/** 1 = 允许 CoAP 使用外部传输通道（如 coaps/DTLS）；id 1..N-1 可用。 */
#ifndef ARKTCP_CFG_COAP_TRANSPORTS
#define ARKTCP_CFG_COAP_TRANSPORTS 4
#endif

#ifndef ARKTCP_CFG_COAP_OBSERVERS
#define ARKTCP_CFG_COAP_OBSERVERS 4
#endif
/** 服务端去重表容量（每个表项缓存一份响应）。 */
#ifndef ARKTCP_CFG_COAP_DEDUP
#define ARKTCP_CFG_COAP_DEDUP 4
#endif
/** 去重表单条响应缓存上限；超过则不做缓存（重复请求重新处理）。 */
#ifndef ARKTCP_CFG_COAP_DEDUP_BUF
#define ARKTCP_CFG_COAP_DEDUP_BUF 128
#endif
/** 去重表项存活时间（毫秒）。 */
#ifndef ARKTCP_CFG_COAP_DEDUP_MS
#define ARKTCP_CFG_COAP_DEDUP_MS 30000u
#endif
/** Block1 重组缓冲（字节）。 */
#ifndef ARKTCP_CFG_COAP_BLOCK_BUF
#define ARKTCP_CFG_COAP_BLOCK_BUF 512
#endif
/** Block2 未请求分块时服务端自动分块的块大小（字节，必须是 16 的幂）。 */
#ifndef ARKTCP_CFG_COAP_BLOCK_SIZE
#define ARKTCP_CFG_COAP_BLOCK_SIZE 64
#endif
/** CON 重传初始超时（毫秒），其后每次翻倍。 */
#ifndef ARKTCP_CFG_COAP_ACK_TIMEOUT_MS
#define ARKTCP_CFG_COAP_ACK_TIMEOUT_MS 2000u
#endif
/** 最大重传次数。 */
#ifndef ARKTCP_CFG_COAP_MAX_RETRANSMIT
#define ARKTCP_CFG_COAP_MAX_RETRANSMIT 4
#endif
/** 收到空 ACK 后等待独立响应的时限（毫秒）。 */
#ifndef ARKTCP_CFG_COAP_EXCHANGE_MS
#define ARKTCP_CFG_COAP_EXCHANGE_MS 60000u
#endif
/** 观察者登记存活时间（毫秒），超时未刷新则移除。 */
#ifndef ARKTCP_CFG_COAP_OBSERVE_MS
#define ARKTCP_CFG_COAP_OBSERVE_MS 120000u
#endif

/* ------------------------------------------------------------------ */
/* LwM2M 客户端（OMA LwM2M 1.0/1.1，承载于内置 CoAP）                    */
/* ------------------------------------------------------------------ */
/** 1 = 编译 CoAP over DTLS（coaps://）会话层（依赖 COAP + TLS）。 */
#ifndef ARKTCP_CFG_COAPS
#define ARKTCP_CFG_COAPS 1
#endif

/** 同时存在的 coaps 会话数。 */
#ifndef ARKTCP_CFG_COAPS_SESSIONS
#define ARKTCP_CFG_COAPS_SESSIONS 1
#endif

/** coaps 单次收/发明文缓冲（不小于最大 CoAP 报文）。 */
#ifndef ARKTCP_CFG_COAPS_BUF
#define ARKTCP_CFG_COAPS_BUF 1024
#endif

/** coaps 单次写入超时（毫秒）。 */
#ifndef ARKTCP_CFG_COAPS_TX_MS
#define ARKTCP_CFG_COAPS_TX_MS 5000u
#endif

/** 1 = 编译 LwM2M 客户端（依赖 ARKTCP_CFG_COAP；CoAP 关闭时模块自动不参与）。 */
#ifndef ARKTCP_CFG_LWM2M
#define ARKTCP_CFG_LWM2M 1
#endif
/** 可注册对象槽位数。 */
#ifndef ARKTCP_CFG_LWM2M_OBJECTS
#define ARKTCP_CFG_LWM2M_OBJECTS 8
#endif
/** Endpoint 名称最大长度。 */
#ifndef ARKTCP_CFG_LWM2M_ENDPOINT_MAX
#define ARKTCP_CFG_LWM2M_ENDPOINT_MAX 40
#endif
/** 注册返回的 Location-Path 最大长度。 */
#ifndef ARKTCP_CFG_LWM2M_LOCATION_MAX
#define ARKTCP_CFG_LWM2M_LOCATION_MAX 32
#endif
/** 单次读写载荷缓冲（文本/TLV）。 */
#ifndef ARKTCP_CFG_LWM2M_PAYLOAD
#define ARKTCP_CFG_LWM2M_PAYLOAD 256
#endif
/** 注册 link-format 载荷缓冲。 */
#ifndef ARKTCP_CFG_LWM2M_LINK_BUF
#define ARKTCP_CFG_LWM2M_LINK_BUF 512
#endif
/** 默认生命周期（秒）。 */
#ifndef ARKTCP_CFG_LWM2M_DEFAULT_LIFETIME
#define ARKTCP_CFG_LWM2M_DEFAULT_LIFETIME 300u
#endif
/** 注册/更新失败后的重试间隔（毫秒）。 */
#ifndef ARKTCP_CFG_LWM2M_RETRY_MS
#define ARKTCP_CFG_LWM2M_RETRY_MS 10000u
#endif
/** Bootstrap 引导过程的最长等待时间（毫秒），超时按已完成引导处理。 */
#ifndef ARKTCP_CFG_LWM2M_BOOTSTRAP_TIMEOUT_MS
#define ARKTCP_CFG_LWM2M_BOOTSTRAP_TIMEOUT_MS 60000u
#endif

/* ------------------------------------------------------------------ */
/* Telnet 服务端（RFC 854/855 选项协商，RFC 857 ECHO、RFC 858 SGA）      */
/* ------------------------------------------------------------------ */
/** 1 = 编译 Telnet 服务端（IAC 协商 + 会话 + 行编辑）。 */
#ifndef ARKTCP_CFG_TELNET
#define ARKTCP_CFG_TELNET 1
#endif
/** 默认监听端口。 */
#ifndef ARKTCP_CFG_TELNET_PORT
#define ARKTCP_CFG_TELNET_PORT 23
#endif
/** 并发会话槽位。 */
#ifndef ARKTCP_CFG_TELNET_SESSIONS
#define ARKTCP_CFG_TELNET_SESSIONS 2
#endif
/** 每会话接收缓冲。 */
#ifndef ARKTCP_CFG_TELNET_RX_BUF
#define ARKTCP_CFG_TELNET_RX_BUF 256
#endif
/** 每会话单行上限（行模式下超长自动截断并回退）。 */
#ifndef ARKTCP_CFG_TELNET_LINE_MAX
#define ARKTCP_CFG_TELNET_LINE_MAX 128
#endif
/** 1 = 服务端本地回显并做行编辑（CR/LF 提交、BS/DEL 退格），0 = 原始字节透传。 */
#ifndef ARKTCP_CFG_TELNET_LINE_MODE
#define ARKTCP_CFG_TELNET_LINE_MODE 1
#endif
/** 空闲超时（毫秒），超时中止会话；0 = 不超时。 */
#ifndef ARKTCP_CFG_TELNET_IDLE_MS
#define ARKTCP_CFG_TELNET_IDLE_MS 0u
#endif

/* ------------------------------------------------------------------ */
/* TLS / DTLS 通道抽象（后端可插拔，核心不含密码学）                    */
/* ------------------------------------------------------------------ */
/** 1 = 编译 TLS/DTLS 通道抽象层（需移植层注册后端实现才有实际能力）。 */
#ifndef ARKTCP_CFG_TLS
#define ARKTCP_CFG_TLS 1
#endif
/** 默认握手超时（毫秒）。 */
#ifndef ARKTCP_CFG_TLS_HANDSHAKE_MS
#define ARKTCP_CFG_TLS_HANDSHAKE_MS 10000u
#endif

/* ------------------------------------------------------------------ */
/* 内置密码学原语 + 内置 TLS/DTLS 后端                                 */
/* ------------------------------------------------------------------ */
/** 1 = 编译 AES/SHA-256/HMAC/CCM/PRF 原语（内置 TLS 后端依赖它）。 */
#ifndef ARKTCP_CFG_CRYPTO
#define ARKTCP_CFG_CRYPTO 1
#endif
/** 1 = 编译内置 TLS 1.2 / DTLS 1.2 客户端后端（PSK + AES-128-CCM）。 */
#ifndef ARKTCP_CFG_TLS_BUILTIN
#define ARKTCP_CFG_TLS_BUILTIN 1
#endif
#if !ARKTCP_CFG_CRYPTO
/* 内置后端依赖内置密码学原语；关闭原语时强制关闭后端，避免运行期必然失败。 */
#undef ARKTCP_CFG_TLS_BUILTIN
#define ARKTCP_CFG_TLS_BUILTIN 0
/* SNMPv3 USM 依赖 SHA-256/HMAC/AES 原语；关闭原语时强制只保留 v2c。 */
#undef ARKTCP_CFG_SNMP_USERS
#define ARKTCP_CFG_SNMP_USERS 0
#endif
/** 内置后端同时存在的会话数（每个约 2.7 KB，按最大并发调整）。 */
#ifndef ARKTCP_CFG_TLS_MAX_SESSIONS
#define ARKTCP_CFG_TLS_MAX_SESSIONS 2
#endif
/** 预共享密钥上限（DTLS-PSK 常见 16/32 字节）。 */
#ifndef ARKTCP_CFG_TLS_PSK_MAX
#define ARKTCP_CFG_TLS_PSK_MAX 32
#endif
/** PSK identity 上限。 */
#ifndef ARKTCP_CFG_TLS_IDENTITY_MAX
#define ARKTCP_CFG_TLS_IDENTITY_MAX 32
#endif
/** SNI 主机名上限（0 长度 = 不发送 SNI）。 */
#ifndef ARKTCP_CFG_TLS_HOST_MAX
#define ARKTCP_CFG_TLS_HOST_MAX 64
#endif
/** ALPN 协议名上限。 */
#ifndef ARKTCP_CFG_TLS_ALPN_MAX
#define ARKTCP_CFG_TLS_ALPN_MAX 16
#endif
/** 单条记录的原始接收缓冲（需 ≥ 对端最大记录长度）。 */
#ifndef ARKTCP_CFG_TLS_RXBUF
#define ARKTCP_CFG_TLS_RXBUF 768
#endif
/** 发送缓冲 / DTLS 飞行副本容量。 */
#ifndef ARKTCP_CFG_TLS_TXBUF
#define ARKTCP_CFG_TLS_TXBUF 640
#endif
/** DTLS 握手重传间隔与次数上限。 */
#ifndef ARKTCP_CFG_TLS_RETRANSMIT_MS
#define ARKTCP_CFG_TLS_RETRANSMIT_MS 1000u
#endif
#ifndef ARKTCP_CFG_TLS_MAX_RETRANSMIT
#define ARKTCP_CFG_TLS_MAX_RETRANSMIT 4
#endif

/* ------------------------------------------------------------------ */
/* X.509 证书解析与链校验（内置、零外部依赖）                           */
/* ------------------------------------------------------------------ */
/** 1 = 编译 X.509 DER 解析 / 名称匹配 / ECDSA 链校验（TLS 证书认证用）。 */
#ifndef ARKTCP_CFG_X509
#define ARKTCP_CFG_X509 1
#endif
#if !ARKTCP_CFG_CRYPTO
#undef ARKTCP_CFG_X509
#define ARKTCP_CFG_X509 0
#endif
/** 可信 CA 槽位上限（每个只保存 DER 指针，不复制数据）。 */
#ifndef ARKTCP_CFG_X509_MAX_CA
#define ARKTCP_CFG_X509_MAX_CA 4
#endif
/** 证书链最大深度（含叶证书）。 */
#ifndef ARKTCP_CFG_X509_MAX_DEPTH
#define ARKTCP_CFG_X509_MAX_DEPTH 4
#endif

/** 1 = 内置 TLS 后端支持证书模式（ECDHE-ECDSA + AES-128-CCM[-8]）。 */
#ifndef ARKTCP_CFG_TLS_CERT
#define ARKTCP_CFG_TLS_CERT 1
#endif
#if !ARKTCP_CFG_X509
#undef ARKTCP_CFG_TLS_CERT
#define ARKTCP_CFG_TLS_CERT 0
#endif
/** 跨记录握手消息重组缓冲（证书链可能被拆成多条记录）。
 *  ≥ RXBUF 时总能容纳任意单条记录内的握手消息；0 = 关闭重组。 */
#ifndef ARKTCP_CFG_TLS_HSBUF
#define ARKTCP_CFG_TLS_HSBUF 1024
#endif

/* ------------------------------------------------------------------ */
/* syslog（RFC 5424 客户端 / RFC 5426 UDP 服务端）                      */
/* ------------------------------------------------------------------ */
/** 1 = 编译 syslog 客户端与服务端。 */
#ifndef ARKTCP_CFG_SYSLOG
#define ARKTCP_CFG_SYSLOG 1
#endif
/** 单条消息上限（超出截断）。 */
#ifndef ARKTCP_CFG_SYSLOG_MSG_MAX
#define ARKTCP_CFG_SYSLOG_MSG_MAX 192
#endif
/** HOSTNAME / APP-NAME 字段上限（RFC 5424 建议 255，这里按嵌入式取小）。 */
#ifndef ARKTCP_CFG_SYSLOG_NAME_MAX
#define ARKTCP_CFG_SYSLOG_NAME_MAX 32
#endif
/** 客户端待发队列槽位；满了直接丢弃并计数。 */
#ifndef ARKTCP_CFG_SYSLOG_QUEUE
#define ARKTCP_CFG_SYSLOG_QUEUE 4
#endif
/** 单条消息最大重传次数（UDP 尽力而为，不作确认）。 */
#ifndef ARKTCP_CFG_SYSLOG_RETRY
#define ARKTCP_CFG_SYSLOG_RETRY 3
#endif
/** 重传间隔（毫秒）。 */
#ifndef ARKTCP_CFG_SYSLOG_RETRY_MS
#define ARKTCP_CFG_SYSLOG_RETRY_MS 1000u
#endif
/** 服务端单报文解析缓冲（超过部分截断）。 */
#ifndef ARKTCP_CFG_SYSLOG_SRV_BUF
#define ARKTCP_CFG_SYSLOG_SRV_BUF 512
#endif

/* ------------------------------------------------------------------ */
/* net shell（命令注册 + 行解析 + 内置诊断命令）                        */
/* ------------------------------------------------------------------ */
/** 1 = 编译 net shell。 */
#ifndef ARKTCP_CFG_SHELL
#define ARKTCP_CFG_SHELL 1
#endif
/** 命令表槽位（含 5 个内置命令）。 */
#ifndef ARKTCP_CFG_SHELL_CMDS
#define ARKTCP_CFG_SHELL_CMDS 8
#endif
/** 单行最大参数个数。 */
#ifndef ARKTCP_CFG_SHELL_ARGS
#define ARKTCP_CFG_SHELL_ARGS 6
#endif
/** 单行最大长度（超出截断）。 */
#ifndef ARKTCP_CFG_SHELL_LINE
#define ARKTCP_CFG_SHELL_LINE 96
#endif

/* IPv4 NAT（1:1 地址映射，转发路径改写）                        */
/* ------------------------------------------------------------------ */
/** 1 = 编译 IPv4 NAT；需 ARKTCP_CFG_IP_FORWARD 才有转发路径可挂。 */
#ifndef ARKTCP_CFG_NAT
#define ARKTCP_CFG_NAT 1
#endif
/** 映射表容量（inside <-> outside 一对一条）。 */
#ifndef ARKTCP_CFG_NAT_ENTRIES
#define ARKTCP_CFG_NAT_ENTRIES 8
#endif

/* TFTP 服务端                                                        */
/* ------------------------------------------------------------------ */
/** 1 = 编译 TFTP 服务端（RRQ/WRQ，需应用提供文件回调）。 */
#ifndef ARKTCP_CFG_TFTPD
#define ARKTCP_CFG_TFTPD 1
#endif
/** 并发会话槽位。 */
#ifndef ARKTCP_CFG_TFTPD_MAX
#define ARKTCP_CFG_TFTPD_MAX 2
#endif
/** 单块最大载荷（协商 blksize 不得超过它）。 */
#ifndef ARKTCP_CFG_TFTPD_BLKSIZE
#define ARKTCP_CFG_TFTPD_BLKSIZE 512
#endif
/** 默认重传间隔（毫秒）。 */
#ifndef ARKTCP_CFG_TFTPD_TIMEOUT_MS
#define ARKTCP_CFG_TFTPD_TIMEOUT_MS 2000
#endif

/* ---------------------------------------------------------------- */
/* PPP：点对点拨号（RFC 1661/1662、PAP/CHAP、IPCP/IPv6CP）          */
/* ---------------------------------------------------------------- */

/** 1 = 编译 PPP 客户端。需同时提供 uart->write 回调。 */
#ifndef ARKTCP_CFG_PPP
#define ARKTCP_CFG_PPP 1
#endif

/** PPP 默认 MTU/MRU。 */
#ifndef ARKTCP_CFG_PPP_MTU
#define ARKTCP_CFG_PPP_MTU 1500
#endif

/** 接收组帧缓冲（需不小于 MRU + 协议字段 + FCS）。 */
#ifndef ARKTCP_CFG_PPP_RX_BUF
#define ARKTCP_CFG_PPP_RX_BUF 1600
#endif

/** LCP/IPCP 协商重传次数与间隔。 */
#ifndef ARKTCP_CFG_PPP_RETRY
#define ARKTCP_CFG_PPP_RETRY 10
#endif
#ifndef ARKTCP_CFG_PPP_RESTART_MS
#define ARKTCP_CFG_PPP_RESTART_MS 3000u
#endif

/* ------------------------------------------------------------------ */
/* RPL 低功耗有损网络路由（RFC 6550）                                  */
/* ------------------------------------------------------------------ */

/** 1 = 编译 RPL（ICMPv6 type 155）。仅在 IPv6 打开时生效。 */
#ifndef ARKTCP_CFG_RPL
#define ARKTCP_CFG_RPL 1
#endif

/** 同时维护的 DODAG 数量（实例 + DODAGID 组合）。 */
#ifndef ARKTCP_CFG_RPL_DODAGS
#define ARKTCP_CFG_RPL_DODAGS 2
#endif

/* ------------------------------------------------------------------ */
/* ISO 15765-2（ISO-TP）CAN 传输                                          */
/* ------------------------------------------------------------------ */

/** 1 = 编译 ISO-TP 分包/重组（CAN 与 CAN FD）。 */
#ifndef ARKTCP_CFG_ISOTP
#define ARKTCP_CFG_ISOTP 1
#endif

/** N_Bs / N_Cr 超时（毫秒）。 */
#ifndef ARKTCP_CFG_ISOTP_TIMEOUT_MS
#define ARKTCP_CFG_ISOTP_TIMEOUT_MS 1000u
#endif

/** 连续收到多少个 WAIT 流控帧后放弃。 */
#ifndef ARKTCP_CFG_ISOTP_WAIT_MAX
#define ARKTCP_CFG_ISOTP_WAIT_MAX 10
#endif

/** 本机作为接收方回送的 BlockSize（0 = 不限）。 */
#ifndef ARKTCP_CFG_ISOTP_FC_BS
#define ARKTCP_CFG_ISOTP_FC_BS 0
#endif

/** 本机作为接收方回送的 STmin（毫秒，0..127）。 */
#ifndef ARKTCP_CFG_ISOTP_FC_STMIN
#define ARKTCP_CFG_ISOTP_FC_STMIN 0
#endif

/* ------------------------------------------------------------------ */
/* IEEE 802.11 STA 管理平面（Wi-Fi）                                     */
/* ------------------------------------------------------------------ */

/** 1 = 编译 802.11 管理平面（扫描/认证/关联/WPA2 四次握手/数据封装）。 */
#ifndef ARKTCP_CFG_WIFI
#define ARKTCP_CFG_WIFI 1
#endif

/** 扫描结果缓存条数（按 RSSI 降序，同 BSSID 去重）。 */
#ifndef ARKTCP_CFG_WIFI_BSS_MAX
#define ARKTCP_CFG_WIFI_BSS_MAX 8
#endif

/** 单帧 802.11 最大长度（含管理头，不含 FCS）。 */
#ifndef ARKTCP_CFG_WIFI_FRAME_MAX
#define ARKTCP_CFG_WIFI_FRAME_MAX 512
#endif

/** 扫描超时（毫秒）。 */
#ifndef ARKTCP_CFG_WIFI_SCAN_TIMEOUT_MS
#define ARKTCP_CFG_WIFI_SCAN_TIMEOUT_MS 15000u
#endif

/** 认证/关联阶段单步超时（毫秒）。 */
#ifndef ARKTCP_CFG_WIFI_STEP_TIMEOUT_MS
#define ARKTCP_CFG_WIFI_STEP_TIMEOUT_MS 2000u
#endif

/** 四次握手单步超时（毫秒）。 */
#ifndef ARKTCP_CFG_WIFI_HS_TIMEOUT_MS
#define ARKTCP_CFG_WIFI_HS_TIMEOUT_MS 2000u
#endif

/** 认证/关联/握手各自的最大重传次数。 */
#ifndef ARKTCP_CFG_WIFI_RETRIES
#define ARKTCP_CFG_WIFI_RETRIES 3
#endif

/** 关联请求中使用的 RSN 组播/单播密码套件（1=WEP40 2=TKIP 4=CCMP）。 */
#ifndef ARKTCP_CFG_WIFI_PAIRWISE_CIPHER
#define ARKTCP_CFG_WIFI_PAIRWISE_CIPHER 4
#endif

/** 1 = 编译 802.11n/ac 帧层（HT/VHT 元素、QoS 数据帧、A-MSDU/A-MPDU、
 *  Block Ack）。关掉后数据面回到 3 地址普通数据帧，实例不占聚合缓冲。 */
#ifndef ARKTCP_CFG_WIFI_11N
#define ARKTCP_CFG_WIFI_11N 1
#endif

/** A-MPDU 聚合缓冲大小（字节），按 ARKTCP_CFG_WIFI_11N 时才分配。 */
#ifndef ARKTCP_CFG_WIFI_AMPDU_BUF
#define ARKTCP_CFG_WIFI_AMPDU_BUF 4096
#endif

/** 单次 A-MPDU 最多聚合的 MPDU 数。 */
#ifndef ARKTCP_CFG_WIFI_AMPDU_MAX
#define ARKTCP_CFG_WIFI_AMPDU_MAX 8
#endif

/** 单次 A-MSDU 最多聚合的子帧数。 */
#ifndef ARKTCP_CFG_WIFI_AMSDU_MAX
#define ARKTCP_CFG_WIFI_AMSDU_MAX 4
#endif

/* ------------------------------------------------------------------ */
/* LoRaWAN 1.0.x Class A                                                 */
/* ------------------------------------------------------------------ */

/** 1 = 编译 LoRaWAN Class A（OTAA/ABP、确认上下行、RX1/RX2）。 */
#ifndef ARKTCP_CFG_LORAWAN
#define ARKTCP_CFG_LORAWAN 1
#endif

/** 单帧最大长度（MHDR + FHDR + FPort + FRMPayload + MIC）。 */
#ifndef ARKTCP_CFG_LORAWAN_FRAME_MAX
#define ARKTCP_CFG_LORAWAN_FRAME_MAX 255
#endif

/** 确认上行未收到 ACK 的最大重传次数。 */
#ifndef ARKTCP_CFG_LORAWAN_RETRIES
#define ARKTCP_CFG_LORAWAN_RETRIES 3
#endif

/** RX1 延时（毫秒），Join Accept 可用其携带的 RXDelay 覆盖。 */
#ifndef ARKTCP_CFG_LORAWAN_RX1_DELAY_MS
#define ARKTCP_CFG_LORAWAN_RX1_DELAY_MS 1000u
#endif

/** RX2 延时（毫秒）。 */
#ifndef ARKTCP_CFG_LORAWAN_RX2_DELAY_MS
#define ARKTCP_CFG_LORAWAN_RX2_DELAY_MS 2000u
#endif

/* ------------------------------------------------------------------ */
/* BLE 主机栈                                                          */
/* ------------------------------------------------------------------ */

/** 1 = 编译 BLE 主机协议栈子集（HCI/GAP/L2CAP/ATT/GATT）。 */
#ifndef ARKTCP_CFG_BLE
#define ARKTCP_CFG_BLE 1
#endif

/** 同时保活的连接数。 */
#ifndef ARKTCP_CFG_BLE_CONN_MAX
#define ARKTCP_CFG_BLE_CONN_MAX 2
#endif

/** GATT 服务端属性表容量。 */
#ifndef ARKTCP_CFG_BLE_ATTR_MAX
#define ARKTCP_CFG_BLE_ATTR_MAX 16
#endif

/** 扫描结果缓存条数。 */
#ifndef ARKTCP_CFG_BLE_SCAN_MAX
#define ARKTCP_CFG_BLE_SCAN_MAX 8
#endif

/** ACL 重组缓冲长度（单个 L2CAP 报文上限）。 */
#ifndef ARKTCP_CFG_BLE_ACL_MAX
#define ARKTCP_CFG_BLE_ACL_MAX 256
#endif

/** 本端 ATT MTU（客户端/服务端共用）。 */
#ifndef ARKTCP_CFG_BLE_MTU
#define ARKTCP_CFG_BLE_MTU 23
#endif

/** HCI 命令完成超时（毫秒）。 */
#ifndef ARKTCP_CFG_BLE_TIMEOUT_MS
#define ARKTCP_CFG_BLE_TIMEOUT_MS 2000u
#endif

/** 初始化命令的最大重传次数。 */
#ifndef ARKTCP_CFG_BLE_RETRIES
#define ARKTCP_CFG_BLE_RETRIES 3
#endif

/** 1 = 编译 SMP（Legacy Pairing + LE Secure Connections 配对/绑定）。 */
#ifndef ARKTCP_CFG_BLE_SMP
#define ARKTCP_CFG_BLE_SMP 1
#endif
#if ARKTCP_CFG_BLE_SMP && !ARKTCP_CFG_CRYPTO
/* SMP 依赖 AES-CMAC / P-256 密码学原语；关闭原语时强制关闭，避免链接缺失。 */
#undef ARKTCP_CFG_BLE_SMP
#define ARKTCP_CFG_BLE_SMP 0
#endif

/** 配对绑定表容量（存储对端 LTK/IRK/CSRK）。 */
#ifndef ARKTCP_CFG_BLE_BOND_MAX
#define ARKTCP_CFG_BLE_BOND_MAX 4
#endif

/** 1 = 编译 BLE 5.0 扩展广播/扩展扫描。 */
#ifndef ARKTCP_CFG_BLE_EXT_ADV
#define ARKTCP_CFG_BLE_EXT_ADV 1
#endif

/** 扩展广播数据重组缓冲长度（BLE 5.0 单次广播数据上限 1650）。 */
#ifndef ARKTCP_CFG_BLE_EXT_ADV_MAX
#define ARKTCP_CFG_BLE_EXT_ADV_MAX 1650
#endif

/** 周期广播数据重组缓冲长度（规范上限同为 1650）。 */
#ifndef ARKTCP_CFG_BLE_PER_ADV_MAX
#define ARKTCP_CFG_BLE_PER_ADV_MAX 1650
#endif

/** 1 = 由服务/特征描述表自动生成 GATT 数据库（0x2800/0x2803/0x2902）。 */
#ifndef ARKTCP_CFG_BLE_GATTDB
#define ARKTCP_CFG_BLE_GATTDB 1
#endif

/** GATT 自动生成数据库：服务描述表容量。 */
#ifndef ARKTCP_CFG_BLE_GATTDB_SVC_MAX
#define ARKTCP_CFG_BLE_GATTDB_SVC_MAX 8
#endif

/** GATT 自动生成数据库：特征描述表容量。 */
#ifndef ARKTCP_CFG_BLE_GATTDB_CHAR_MAX
#define ARKTCP_CFG_BLE_GATTDB_CHAR_MAX 16
#endif

/** LCP Echo 周期与失败上限。 */
#ifndef ARKTCP_CFG_PPP_ECHO_MS
#define ARKTCP_CFG_PPP_ECHO_MS 30000u
#endif
#ifndef ARKTCP_CFG_PPP_ECHO_FAIL
#define ARKTCP_CFG_PPP_ECHO_FAIL 5
#endif

/** 1 = 编译 CHAP-MD5（关闭后只支持 PAP）。 */
#ifndef ARKTCP_CFG_PPP_CHAP
#define ARKTCP_CFG_PPP_CHAP 1
#endif
/** 重传次数上限，超过即终止会话。 */
#ifndef ARKTCP_CFG_TFTPD_RETRY
#define ARKTCP_CFG_TFTPD_RETRY 5
#endif

/* ------------------------------------------------------------------ */
/* 网卡事件总线 / 抓包导出 / 配置持久化 / 电源管理 / ioctl / raw        */
/* ------------------------------------------------------------------ */
/** 1 = 编译网卡事件回调（up/down/link/addr/ip6/mtu）。 */
#ifndef ARKTCP_CFG_NETIF_EVENTS
#define ARKTCP_CFG_NETIF_EVENTS 1
#endif

/** 1 = 编译 pcap 导出模块（Wireshark 可读的 pcap 文件流）。 */
#ifndef ARKTCP_CFG_PCAP
#define ARKTCP_CFG_PCAP 1
#endif
/** pcap 抓包单帧快照上限（字节，含以太头）。 */
#ifndef ARKTCP_CFG_PCAP_SNAPLEN
#define ARKTCP_CFG_PCAP_SNAPLEN 1600u
#endif

/** 1 = 编译网卡配置序列化/恢复（net_config 持久化）。 */
#ifndef ARKTCP_CFG_NETCFG
#define ARKTCP_CFG_NETCFG 1
#endif
/** 持久化最多容纳的网卡条数（0 = 用 ARKTCP_CFG_MAX_NETIF）。 */
#ifndef ARKTCP_CFG_NETCFG_ENTRIES
#define ARKTCP_CFG_NETCFG_ENTRIES ARKTCP_CFG_MAX_NETIF
#endif

/** 1 = 编译电源管理辅助（睡眠时长提示 / 空闲回调）。 */
#ifndef ARKTCP_CFG_PM
#define ARKTCP_CFG_PM 1
#endif

/** 1 = 编译 BSD ioctl（SIOCGIF* / SIOCSIF*）。 */
#ifndef ARKTCP_CFG_IOCTL
#define ARKTCP_CFG_IOCTL 1
#endif
/** 网卡名称最大长度（含结尾 NUL）。 */
#ifndef ARKTCP_CFG_NETIF_NAME_MAX
#define ARKTCP_CFG_NETIF_NAME_MAX 8
#endif

/** 1 = 编译 AF_PACKET 原始帧 socket。 */
#ifndef ARKTCP_CFG_PACKET_SOCKET
#define ARKTCP_CFG_PACKET_SOCKET 1
#endif
/** 每个 raw socket 的接收缓冲长度（字节）。 */
#ifndef ARKTCP_CFG_PACKET_SOCKET_BUF
#define ARKTCP_CFG_PACKET_SOCKET_BUF 1600u
#endif

/* 无线链路层                                                          */
/* ------------------------------------------------------------------ */
/** 1 = 编译 IEEE 802.15.4 MAC 帧编解码（非信标网络、短/扩展地址）。 */
#ifndef ARKTCP_CFG_IEEE802154
#define ARKTCP_CFG_IEEE802154 1
#endif

/** 1 = 编译 6LoWPAN（RFC 4944 / RFC 6282）头部压缩与分片重组。 */
#ifndef ARKTCP_CFG_6LOWPAN
#define ARKTCP_CFG_6LOWPAN 1
#endif
/** 6LoWPAN 上下文（CID）表大小，RFC 6282 最多 16 个。 */
#ifndef ARKTCP_CFG_6LOWPAN_CTX
#define ARKTCP_CFG_6LOWPAN_CTX 16
#endif
/** 6LoWPAN 未完成分片的重组超时（毫秒）。 */
#ifndef ARKTCP_CFG_6LOWPAN_REASM_TIMEOUT_MS
#define ARKTCP_CFG_6LOWPAN_REASM_TIMEOUT_MS 60000u
#endif
/** 6LoWPAN 并发重组槽位数。 */
#ifndef ARKTCP_CFG_6LOWPAN_REASM
#define ARKTCP_CFG_6LOWPAN_REASM 4
#endif
/** 6LoWPAN 单个重组/解压报文的最大长度（字节）。 */
#ifndef ARKTCP_CFG_6LOWPAN_MAX_LEN
#define ARKTCP_CFG_6LOWPAN_MAX_LEN 1280u
#endif

/* 平台钩子                                                            */
/* ------------------------------------------------------------------ */
/** 关中断/开中断临界区钩子，由 port 提供；默认空实现 */
#ifndef ARKTCP_CFG_CRITICAL_ENTER
#define ARKTCP_CFG_CRITICAL_ENTER() do { } while (0)
#endif
#ifndef ARKTCP_CFG_CRITICAL_EXIT
#define ARKTCP_CFG_CRITICAL_EXIT() do { } while (0)
#endif

/** 断言钩子，由 port 提供 */
#ifndef ARKTCP_CFG_ASSERT_HOOK
#define ARKTCP_CFG_ASSERT_HOOK(expr) do { } while (0)
#endif

/** memcpy/memset：裸机工程若未提供 libc，可用 -D 指向自带实现 */
#ifndef ARKTCP_CFG_MEMCPY
#define ARKTCP_CFG_MEMCPY(dst, src, n) memcpy((dst), (src), (n))
#endif

#endif /* ARKTCP_CFG_H */

/**
* @file arkrtos_arktcp.h
* @brief ark_tcp 协议栈在 Ark RTOS 上的接入点（默认关）
* @details 只做三件事，别的都不做：
*
*            1) **装配一张 netif**：MAC 从板级驱动取（`arkrtos_net_dev_mac`），
*               收发各走 `arkrtos_net_dev_tx` / `arkrtos_net_dev_rx`；
*            2) **单轮泵浦**：一轮里把接收钩子抽干（有上限）、把 pbuf 交给
*               `arktcp_netif_input`，再推进 `arktcp_poll` / `arktcp_tmr`；
*            3) **给读数**：本层与协议栈的计数器各给一份，便于门禁与 shell。
*
*          为什么泵浦要放在内核这一侧，而不是让协议栈自己起线程：ark_tcp 的
*          线程模型是「单上下文事件驱动、调用串行」，端口层的 lock/unlock 只是
*          给多线程用法的保险。把「收帧 → 输入 → 定时器」收敛到一个函数里，
*          谁调用（内核 net 任务 / 宿主测试的主循环）都只有一条执行链，也就不
*          存在两个人同时改 ARP 表的可能。
*
*          开关：`ARKRTOS_USE_ARK_TCP`（Kconfig 同名，默认 n）。关档时本目录
*          不参与编译，镜像与开关引入前逐字节相同。
*
* @author xw
*/
#ifndef ARKRTOS_ARKTCP_H
#define ARKRTOS_ARKTCP_H

#include "arkrtos_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 一轮最多从驱动抽几帧。与 lwIP 接入层同一个理由：1 ms 节拍内的突发要能
 * 抽干，但一轮不能无限长，否则节拍变粗、包又攒回去。 */
#ifndef ARKRTOS_ARK_TCP_POLL_BUDGET
#define ARKRTOS_ARK_TCP_POLL_BUDGET     16u
#endif

/* 协议栈任务周期（ms）。ark_tcp 的 tmr 建议 250 ms，但收帧要更勤：这里
 * 1 ms 轮一次，`arktcp_tmr()` 自己按毫秒判断快慢定时，重复调用无副作用。 */
#ifndef ARKRTOS_ARK_TCP_TICK_MS
#define ARKRTOS_ARK_TCP_TICK_MS         1u
#endif

/**
* @brief 本层的读数（单调递增，单位：帧）
* @note  proto_* 是 ark_tcp 自己统计的报文数，两者口径不同：
*        frame 是「以太网帧」，packet 是「IP 报文」，别混着看。
*/
typedef struct {
    uint32 init_ok;      /**< 1 = netif 已装配且 up */
    uint32 tx_frames;    /**< 成功交给驱动的帧 */
    uint32 tx_drop;      /**< 驱动拒收 / 超长 / 无 pbuf 丢掉的上行帧 */
    uint32 rx_frames;    /**< 成功交给协议栈的帧 */
    uint32 rx_drop;      /**< 驱动侧没取到帧或 pbuf 分配失败 */
    uint32 poll_rounds;  /**< 泵浦轮数 */
    uint32 proto_rx;     /**< ark_tcp: 收到并处理的报文数 */
    uint32 proto_tx;     /**< ark_tcp: 发出的报文数 */
} arkrtos_arktcp_status_t;

/**
* @brief 装配 netif 并上线（幂等：重复调用返回上一次结果）
* @param ip/mask/gw 各 4 字节，网络序（与 `ARKTCP_IP4_ADDR` 同序）
* @return 0 = 成功；-1 = 驱动没找到网卡 / netif 表满 / 协议栈初始化失败
* @note  失败必须如实返回——"没网卡却报成功"最后表现成"包发出去没人回"。
*        本函数不做任何延时，也不建任务；任务由 `arkrtos_arktcp_start()` 建。
*/
int arkrtos_arktcp_init(const uint8 ip[4], const uint8 mask[4],
                        const uint8 gw[4]);

/**
* @brief 单轮泵浦：抽帧 → 输入 → poll/tmr
* @details 可在任意任务里调用，但**同一时刻只能有一个执行者**（单上下文约定）。
*          宿主测试直接在自己的主循环里调它，不建任务。
*/
void arkrtos_arktcp_poll(void);

/**
* @brief 取 netif（未 init 时返回 0），给需要注册 UDP/TCP 的中层用
*/
void *arkrtos_arktcp_netif(void);

/**
* @brief 读数快照（out 非空时填写）
*/
void arkrtos_arktcp_status(arkrtos_arktcp_status_t *out);

/**
* @brief 建 net 任务：周期调 `arkrtos_arktcp_poll()`（仅内核构建）
* @return 0 = 已建 / 已存在；负值 = 建任务失败或未 init
*/
int arkrtos_arktcp_start(void);

/**
* @brief shell 命令 `net` 的处理器（子命令：stat / up）
* @details 只注册一条命令，不新造服务号；分派在命令内部。
*/
int arkrtos_arktcp_shell_cmd(int argc, char *argv[]);

#ifdef __cplusplus
}
#endif

#endif /* ARKRTOS_ARKTCP_H */

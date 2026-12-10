/**
* @file arktcp_port.h
* @brief 平台移植层契约。Ark TCP 核心只依赖本文件声明的少量钩子，
*        移植到裸机 / Ark RTOS / FreeRTOS / Linux 时只需实现这些函数。
*
* 线程模型（重要）：
*   Ark TCP 核心是「单执行上下文、事件驱动」设计——所有 arktcp_* 调用
*   都必须在同一个上下文（主循环任务或协议栈任务）中串行执行。
*   如果网卡中断里收包，请在 ISR 中只做「把帧放进无锁队列 + 置标志」，
*   在协议栈任务里再调用 arktcp_netif_input()。
*   这样核心内部不需要锁，最坏执行时间可分析，也不会出现优先级反转。
*   需要多线程访问时，由 port 提供 arktcp_port_lock/unlock 并在调用
*   协议栈 API 前后成对使用（核心内部不重复加锁）。
*/
#ifndef ARKTCP_PORT_H
#define ARKTCP_PORT_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 返回单调递增的毫秒计数（允许 32 位回绕，最长 49 天）。 */
uint32_t arktcp_port_now_ms(void);

/** 可选：随机种子（无 RTC 时可用 ADC 噪声/唯一 ID） */
uint32_t arktcp_port_rand_seed(void);

/** 可选：进入/退出临界区（多线程 port 实现；裸机可空实现） */
void arktcp_port_lock(void);
void arktcp_port_unlock(void);

/** 断言失败钩子。默认实现停在死循环，便于调试器接管。 */
void arktcp_port_assert_failed(const char *expr, const char *file, int line);

/** 日志输出钩子（level: 1 错误 2 告警 3 信息 4 调试）。可为空。 */
void arktcp_port_log(int level, const char *msg);

/** 获取并清空「收到一帧」的标志（由 ISR 设置，协议栈轮询使用）。
 *  返回值：1 = 有新帧待处理；0 = 无。单上下文模式下可恒返回 0。 */
int arktcp_port_link_rx_pending(void *netif_state);

/** 进入睡眠等待（毫秒）。仅在有独立协议栈任务、需要让出 CPU 时使用；
 *  裸机主循环实现为忙等或直接返回。 */
void arktcp_port_idle(uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_PORT_H */

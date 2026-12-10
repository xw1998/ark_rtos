/**
* @file arktcp_pm.h
* @brief 低功耗辅助：告诉应用「还能睡多久」以及空闲时的回调钩子。
*
* 协议栈本身不睡眠也不占用任务；应用在中断/事件驱动的主循环里可以：
* @code
*   for (;;) {
*       arktcp_tmr();
*       arktcp_poll();
*       arktcp_pm_idle();               // 触发一次空闲计算
*       uint32_t ms = arktcp_pm_next_timeout_ms();
*       if (ms > 0u) { enter_low_power(ms); }
*   }
* @endcode
*
* next_timeout_ms 的计算是保守的：只要有待发的链路帧或立即需要服务的
* 定时器就返回 0（不睡），否则返回距离下一个节拍边界的时间。
*/
#ifndef ARKTCP_PM_H
#define ARKTCP_PM_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#if ARKTCP_CFG_PM

/** 是否存在不能睡的工作（待发链路帧、回环待处理等）。1=有待处理。 */
int arktcp_pm_pending(void);

/** 距离下一次需要跑协议栈的最长可睡毫秒数；0 表示应立即运行。 */
uint32_t arktcp_pm_next_timeout_ms(void);

/** 空闲回调：在 arktcp_pm_idle() 中调用，参数为当前可睡毫秒数。
 *  应用可在此统计/记录日志，实际进入低功耗由应用决定。 */
typedef void (*arktcp_pm_idle_fn)(uint32_t sleep_ms, void *arg);

/** 安装/卸载空闲回调（fn=NULL 卸载）。 */
void arktcp_pm_set_idle_cb(arktcp_pm_idle_fn fn, void *arg);

/** 触发一次空闲计算并调用空闲回调；返回建议的可睡毫秒数。 */
uint32_t arktcp_pm_idle(void);

/** 累计进入的空闲次数（用于统计/看门狗）。 */
uint32_t arktcp_pm_idle_count(void);

#else /* !ARKTCP_CFG_PM */

typedef void (*arktcp_pm_idle_fn)(uint32_t sleep_ms, void *arg);
static inline int arktcp_pm_pending(void) { return 0; }
static inline uint32_t arktcp_pm_next_timeout_ms(void) { return 0u; }
static inline void arktcp_pm_set_idle_cb(arktcp_pm_idle_fn fn, void *arg)
{
    ARKTCP_UNUSED(fn); ARKTCP_UNUSED(arg);
}
static inline uint32_t arktcp_pm_idle(void) { return 0u; }
static inline uint32_t arktcp_pm_idle_count(void) { return 0u; }

#endif /* ARKTCP_CFG_PM */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_PM_H */

/**
* @brief Ark RTOS 软定时器模块（内核内部头文件）
* @details 提供单次/周期软定时器。到期回调统一在专用定时器服务任务
*          （arkrtos_timer_task_install 注册）上下文中执行，
*          不在中断里运行用户回调，保持 SVC 特权隔离模型不被破坏。
*          tick 中断只做倒计时与到期标记，然后唤醒定时器任务。
*/

#ifndef __ARKRTOS_TIMER_H__
#define __ARKRTOS_TIMER_H__

#ifdef __cplusplus
extern "C" {
#endif
#include "arkrtos_def.h"
#include "arkrtos_task.h"
#include "arkrtos_config.h"

/* 返回值约定：0 成功，负值失败。原先失败处一律写裸 -1，读代码看不出
 * 「为什么失败」；下面这些名字把原因写进代码，**值不得单独修改**
 * （多个名字共用 -1 是有意的，分名只为表意）。 */
#define ARKRTOS_TIMER_ERR_PARAM    (-1)   /* 回调为空 / 周期为 0 / 模式非法 */
#define ARKRTOS_TIMER_ERR_HANDLE   (-1)   /* 句柄不是定时器（标志位/下标不对） */
#define ARKRTOS_TIMER_ERR_STATE    (-1)   /* 对象未创建 / 已被删除（used==0） */
#define ARKRTOS_TIMER_ERR_NOSLOT   (-1)   /* 对象表已满，建不出新定时器 */
#define ARKRTOS_TIMER_ERR_DISABLED (-1)   /* ARKRTOS_USE_TIMER=0：特性未编入 */
#if (ARKRTOS_USE_TIMER == 1)

#define ARKRTOS_TIMER_MODE_ONESHOT    0
#define ARKRTOS_TIMER_MODE_PERIODIC   1

typedef struct {
    char   name[8];
    uint8  used;                 /* 槽位是否占用 */
    uint8  active;               /* 是否在计时 */
    uint8  mode;                 /* ARKRTOS_TIMER_MODE_x */
    uint8  expired;              /* 已到期待回调标记（定时器任务消费） */
    uint32 period_ticks;         /* 定时周期（tick） */
    uint32 remain_ticks;         /* 剩余 tick */
    void (*cb)(void *arg);       /* 到期回调，在定时器任务上下文执行 */
    void  *arg;                  /* 回调参数 */
} arkrtos_timer_obj_t;

#else   /* ARKRTOS_USE_TIMER == 0 */

/* 关档时对象类型和模式宏不存在，但函数原型照旧要在。
 * 否则调用方在关档构建里只能得到隐式声明，反而不知道
 * 这个模块是一组明确拒绝的函数。零件统计不变。 */

#endif  /* ARKRTOS_USE_TIMER */

void  arkrtos_timer_module_init(void);
void  arkrtos_timer_task_install(void);

/* 由 arkrtos_kernel_tick_handler 在 tick 中断中调用：倒计时 + 到期标记 + 唤醒定时器任务 */
void  arkrtos_timer_tick_handler(void);
#if (ARKRTOS_USE_TICKLESS == 1)
/* tickless idle 用：所有活动定时器里最近一次到期还有几拍。
 * 没有活动定时器时返回 ARKRTOS_TICKLESS_NO_EVENT。 */
uint32 arkrtos_timer_next_ticks(void);
#endif

int32 arkrtos_timer_create_internal(const char *name);
int32 arkrtos_timer_start_internal(int32 handle, uint32 period_ms, uint8 mode,
                                 void (*cb)(void *), void *arg);
int32 arkrtos_timer_stop_internal(int32 handle);
int32 arkrtos_timer_delete_internal(int32 handle);

#ifdef __cplusplus
}
#endif

#endif

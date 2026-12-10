/**
* @file arktcp_port_arkrtos.c
* @brief Ark RTOS 移植层。
*
* 线程模型约定：协议栈在单个任务（建议命名 netd / a_tcp）里串行调用，
* 因此内部不需要互斥；若多个任务都要调用 arktcp_*，成对使用
* arktcp_port_lock()/arktcp_port_unlock() 包裹调用。
*/
#include "arktcp_port.h"

#include "arkrtos.h"
#include "arkrtos_task.h"
#include "arkrtos_config.h"

#ifndef ARKRTOS_TICK_PERIOD_US
#define ARKRTOS_TICK_PERIOD_US 500u
#endif

uint32_t arktcp_port_now_ms(void)
{
    /* tick 单位由 ARKRTOS_TICK_PERIOD_US 决定，通常是 500us。 */
    uint32_t tick = (uint32_t)arkrtos_kernel_get_tick();
    if (ARKRTOS_TICK_PERIOD_US == 1000u) {
        return tick;
    }
    return (uint32_t)(((uint64_t)tick * ARKRTOS_TICK_PERIOD_US) / 1000u);
}

uint32_t arktcp_port_rand_seed(void)
{
    uint32_t t = (uint32_t)arkrtos_kernel_get_tick();
    return t * 2654435761u + 0x9E3779B9u;
}

void arktcp_port_lock(void)
{
    arkrtos_sched_lock();
}

void arktcp_port_unlock(void)
{
    arkrtos_sched_unlock();
}

void arktcp_port_assert_failed(const char *expr, const char *file, int line)
{
    (void)expr;
    (void)file;
    (void)line;
    /* 触发内核断言/异常上报，便于故障定位。 */
    for (;;) {
    }
}

void arktcp_port_log(int level, const char *msg)
{
    (void)level;
    (void)msg;
}

int arktcp_port_link_rx_pending(void *netif_state)
{
    (void)netif_state;
    /* 若网卡驱动用信号量通知协议栈任务，可在此查询；
     * 默认返回 0，由驱动主动调用 arktcp_netif_input()。 */
    return 0;
}

void arktcp_port_idle(uint32_t ms)
{
    if (ms != 0u) {
        arkrtos_task_delay((uint32_t)ms * 1000u);
    } else {
        arkrtos_task_delay(1000u);
    }
}

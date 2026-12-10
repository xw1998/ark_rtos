/**
* @file arkrtos_arktcp.c
* @brief ark_tcp 的 net 任务与 `net` shell 命令（仅内核构建，默认关）
* @details 只做两件内核才有的事：
*
*            1) **建一条 net 任务**，周期调 `arkrtos_arktcp_poll()`。为什么不
*               让协议栈自己起线程：ark_tcp 约定单上下文，收帧/输入/定时器
*               必须在同一条执行链上；内核这边给它一条普通任务就够了，优先级
*               给到轮询级（与 lwIP 的 netif 任务同级），不抢 shell。
*            2) **注册一条 `net` 命令**，打本层与协议栈读数。地址用板级配置，
*               不在命令里改（改地址要重建 netif，那是另一件事）。
*
*          整个文件包在 ARKRTOS_USE_ARK_TCP=1 里：关档时是空 TU，镜像与
*          开关引入前逐字节相同。
*
* @author xw
*/

#include "arkrtos_features.h"

#if (ARKRTOS_USE_ARK_TCP == 1)

#include "arkrtos_arktcp.h"
#include "arkrtos_task.h"
#include "arkrtos_log.h"
#include "arkrtos_config.h"

/* QEMU 用户态网络（slirp）的固定布局：guest 10.0.2.15/24、网关 10.0.2.2。
 * 真板换地址从板级配置传进来，不要在这里改（与 lwIP 接入层同一套约定）。 */
#ifndef ARKRTOS_ARK_TCP_IP0
#define ARKRTOS_ARK_TCP_IP0     10u
#define ARKRTOS_ARK_TCP_IP1     0u
#define ARKRTOS_ARK_TCP_IP2     2u
#define ARKRTOS_ARK_TCP_IP3     15u
#define ARKRTOS_ARK_TCP_GW3     2u
#define ARKRTOS_ARK_TCP_MASK    24u
#endif

/* 与 lwIP 的 netif 任务同优先级：轮询任务不该跑在 shell 之上，
 * 也不该被普通应用饿死。 */
#ifndef ARKRTOS_ARK_TCP_PRIO
#define ARKRTOS_ARK_TCP_PRIO    8u
#endif

#ifndef ARKRTOS_ARK_TCP_STACK
#define ARKRTOS_ARK_TCP_STACK   2048u
#endif

static const uint8 g_arkrtcp_ip[4]   = { ARKRTOS_ARK_TCP_IP0,
                                         ARKRTOS_ARK_TCP_IP1,
                                         ARKRTOS_ARK_TCP_IP2,
                                         ARKRTOS_ARK_TCP_IP3 };
static const uint8 g_arkrtcp_mask[4] = { 255u, 255u, 255u,
                                         (uint8)((255u << (32u - ARKRTOS_ARK_TCP_MASK)) & 255u) };
static const uint8 g_arkrtcp_gw[4]   = { ARKRTOS_ARK_TCP_IP0,
                                         ARKRTOS_ARK_TCP_IP1,
                                         ARKRTOS_ARK_TCP_IP2,
                                         ARKRTOS_ARK_TCP_GW3 };

static uint32 g_arkrtcp_stack[ARKRTOS_ARK_TCP_STACK / 4u];
static int32  g_arkrtcp_started;

static void arkrtcp_net_task(void)
{
    for(;;)
    {
        arkrtos_arktcp_poll();
        arkrtos_task_wait_period_internal();
    }
}

int arkrtos_arktcp_start(void)
{
    int32 id;
    int32 rc;

    if(g_arkrtcp_started != 0)
    {
        return (g_arkrtcp_started > 0) ? 0 : g_arkrtcp_started;
    }

    rc = arkrtos_arktcp_init(g_arkrtcp_ip, g_arkrtcp_mask, g_arkrtcp_gw);
    if(rc != 0)
    {
        /* 没网卡就不建任务：一条永远在空转的任务比"没有任务"更难查。 */
        g_arkrtcp_started = -1;
        ARKRTOS_LOGE("NET", "ark_tcp: no net device, net task not started");
        return -1;
    }

    id = arkrtos_task_register(arkrtcp_net_task, g_arkrtcp_stack,
                               (uint32)sizeof(g_arkrtcp_stack),
                               (uint8)ARKRTOS_ARK_TCP_PRIO,
                               (uint32)ARKRTOS_ARK_TCP_TICK_MS);
    if(id < 0)
    {
        g_arkrtcp_started = -2;
        ARKRTOS_LOGE("NET", "ark_tcp: task register failed (%d)", (int)id);
        return -2;
    }

    g_arkrtcp_started = 1;
    ARKRTOS_LOGI("NET", "ark_tcp up: %s ip %u.%u.%u.%u/%u",
                 arkrtos_net_dev_name(),
                 (uint32)ARKRTOS_ARK_TCP_IP0, (uint32)ARKRTOS_ARK_TCP_IP1,
                 (uint32)ARKRTOS_ARK_TCP_IP2, (uint32)ARKRTOS_ARK_TCP_IP3,
                 (uint32)ARKRTOS_ARK_TCP_MASK);
    return 0;
}

#if ((ARKRTOS_ARK_TCP_SHELL == 1) && (SHELL_ENABLE == 1))

static int arkrtcp_str_is(const char *a, const char *b)
{
    while((*a != '\0') && (*a == *b))
    {
        a++;
        b++;
    }
    return (*a == *b) ? 1 : 0;
}

static void arkrtcp_show_stat(void)
{
    arkrtos_arktcp_status_t st;

    arkrtos_arktcp_status(&st);
    ARKRTOS_CONSOLE_PRINTF("ark_tcp: ready=%u task=%u dev=%s\r\n",
                           (unsigned)st.init_ok,
                           (unsigned)((g_arkrtcp_started > 0) ? 1u : 0u),
                           arkrtos_net_dev_name());
    ARKRTOS_CONSOLE_PRINTF("  frames tx=%lu rx=%lu tx_drop=%lu rx_drop=%lu poll=%lu\r\n",
                           (unsigned long)st.tx_frames,
                           (unsigned long)st.rx_frames,
                           (unsigned long)st.tx_drop,
                           (unsigned long)st.rx_drop,
                           (unsigned long)st.poll_rounds);
    ARKRTOS_CONSOLE_PRINTF("  packets rx=%lu tx=%lu\r\n",
                           (unsigned long)st.proto_rx,
                           (unsigned long)st.proto_tx);
}

int arkrtos_arktcp_shell_cmd(int argc, char *argv[])
{
    if((argc < 2) || (arkrtcp_str_is(argv[1], "stat") == 1))
    {
        arkrtcp_show_stat();
        return 0;
    }
    if(arkrtcp_str_is(argv[1], "up") == 1)
    {
        if(g_arkrtcp_started > 0)
        {
            (void)arkrtos_console_puts("ark_tcp: already up\r\n");
            return 0;
        }
        if(arkrtos_arktcp_start() != 0)
        {
            (void)arkrtos_console_puts("ark_tcp: no net device (see dmesg)\r\n");
            return -1;
        }
        (void)arkrtos_console_puts("ark_tcp: up\r\n");
        return 0;
    }
    (void)arkrtos_console_puts("usage: net [stat|up]\r\n");
    return -1;
}

#else

int arkrtos_arktcp_shell_cmd(int argc, char *argv[])
{
    (void)argc;
    (void)argv;
    return -1;
}

#endif /* ARKRTOS_ARK_TCP_SHELL && SHELL_ENABLE */

#endif /* ARKRTOS_USE_ARK_TCP */

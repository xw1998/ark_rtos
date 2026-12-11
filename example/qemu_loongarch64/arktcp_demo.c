/**
* @file arktcp_demo.c
* @brief ark_tcp 在 QEMU virtio-net 上的收发演示：对网关 10.0.2.2 发三次
*        ICMP echo（默认不编）
* @details 与 net_demo.c 是**并列的两份**：那一份走 lwIP 的 raw API，这一份走
*          ark_tcp 自己的 `arktcp_icmp_echo_request()`。两份的判据相同——不是
*          "我调用了发送函数"，而是三件可以核对的事：
*
*            1) 串口上有 `[net] arktcp: ping seq=N`（发了第 N 个 echo request）；
*            2) 串口上有 `[net] arktcp: reply from 10.0.2.2 seq=N ...`（对端回了）；
*            3) QEMU 的 filter-dump 抓到的 pcap 里有 ARP request/reply 与 ICMP
*               echo request/reply 四类帧，MAC / id / seq / 负载都与固件一致。
*
*          第 3 条单独由 tools/arktcp_qemu_gate.py 解析 pcap 核对。
*
*          三条实现约束，每条都踩过或差点踩：
*
*            - **单上下文**：ark_tcp 的线程模型是「单上下文事件驱动、调用串行」
*              （见 components/ark_tcp/arkrtos_arktcp.h 顶部）。所以本演示**不**
*              调 `arkrtos_arktcp_start()` 再让另一条任务发 ping：那会是两个
*              任务各碰一次同一张 ARP 表。这里自己 `arkrtos_arktcp_init()`，
*              然后在同一个循环里 `arkrtos_arktcp_poll()` + 发请求——一条执行
*              链上「收帧 → 输入 → 定时器 → 发送」的顺序才是协议栈要的顺序。
*
*            - **ARP 未解析时发送是成功的**：`arktcp_arp_output()` 在查不到
*              下一跳 MAC 时把 pbuf 挂到 pending 队列并返回 OK（arp.c:251 起），
*              真正的帧要等 ARP reply 回来才出。所以第一发 ping 之后必须继续
*              泵 500 ms，否则看到的是"发送成功但一条回包都没有"。
*
*            - **目标地址写死 10.0.2.2**：QEMU 用户态网络（slirp）固定网段
*              10.0.2.0/24，网关与宿主都是 10.0.2.2，它会应答 ICMP echo。
*
*          开关：ARKRTOS_ARKTCP_DEMO=1（未定义 = 不编，镜像里一个字节都不多）。
*          依赖 ARKRTOS_USE_ARK_TCP=1 + ARKRTOS_USE_NET_VIRTIO=1，缺哪个都在
*          下面 #error 挡住 —— 不要靠链接期报缺符号来发现。
*
* @author xw
*/

#include "arkrtos_features.h"
#include "arkrtos_types.h"

#if defined(ARKRTOS_ARKTCP_DEMO) && (ARKRTOS_ARKTCP_DEMO == 1)

#if (ARKRTOS_USE_ARK_TCP != 1)
#error "ARKRTOS_ARKTCP_DEMO=1 requires ARKRTOS_USE_ARK_TCP=1 (no stack, nothing to ping with)"
#endif

#if (ARKRTOS_USE_NET_VIRTIO != 1)
#error "ARKRTOS_ARKTCP_DEMO=1 requires ARKRTOS_USE_NET_VIRTIO=1 (no NIC, nothing to ping over)"
#endif

#include "arkrtos_arktcp.h"
#include "arktcp.h"
#include "arktcp_netif.h"
#include "arktcp_icmp.h"
#include "arkrtos.h"
#include "arkrtos_cfg.h"
#include "arkrtos_task.h"
#include "arkrtos_board.h"
#include "arkrtos_log.h"
#include "arkrtos_net_dev.h"

/* QEMU 用户态网络的网关（也是宿主）：slirp 固定 10.0.2.2，会应答 echo。
 * 与 arkrtos_arktcp.c 里的 IP0..IP3 是同一套约定；这里只写目标。 */
#define ARKTCP_DEMO_TGT_ADDR    0x0A000202u   /* 10.0.2.2，按 ARKTCP 的 addr 口径 */

#define ARKTCP_DEMO_COUNT       3u            /* 发几次 echo request */
#define ARKTCP_DEMO_ID          0x4152u       /* "AR"，与 lwIP 那份演示同一个 id */
#define ARKTCP_DEMO_WAIT        500u          /* 每发一次等 500 个 1 ms 节拍 */
#define ARKTCP_DEMO_STACK       8192u         /* 8 KB：arp/ip6 解析的局部缓冲都在栈上 */
#define ARKTCP_DEMO_PRIO        13u           /* 与 net_demo 同档：低于 shell */

/* 回显串 32 字节：字节值可见、便于肉眼核对（与 pcap 判据里的串逐字相同）。 */
static const char g_arktcp_payload[] = "@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_";
#define ARKTCP_DEMO_PAYLOAD     ((uint16)(sizeof(g_arktcp_payload) - 1u))

static uint32 g_arktcp_demo_stack[ARKTCP_DEMO_STACK / 4u];   /* 以字节定义、换算成 uint32 字数 */

/* 本机地址与 arkrtos_arktcp.c 里的缺省值是同一套（guest 10.0.2.15/24、
 * 网关 10.0.2.2）：那一份是本任务的私有常量，这里再写一遍而不是去引用它，
 * 因为本演示走的是「自己 init + 自己泵」那条路，不经过 arkrtos_arktcp_start()。 */
static const uint8 g_demo_ip[4]   = { 10u, 0u, 2u, 15u };
static const uint8 g_demo_mask[4] = { 255u, 255u, 255u, 0u };
static const uint8 g_demo_gw[4]   = { 10u, 0u, 2u, 2u };

static uint32 g_replies;              /* 收到的 echo reply 条数 */
static uint16 g_last_len;             /* 最后一条回包的 ICMP 负载长度 */

/* echo reply 回调：跑在泵浦的那条执行链里（本任务），不需要加锁。 */
static void arktcp_demo_reply(const arktcp_ip4_addr_t *from,
                              uint16_t id, uint16_t seq,
                              const uint8_t *data, uint16_t len)
{
    uint32 i;
    uint32 a = (from != 0) ? (uint32)from->addr : 0u;

    g_replies++;
    g_last_len = len;

    ARKRTOS_CONSOLE_PRINTF("[net] arktcp: reply from %lu%c%lu%c%lu%c%lu seq=%lu id=%lu len=%lu data=\"",
                           (unsigned long)((a >> 24) & 0xFFu), '.',
                           (unsigned long)((a >> 16) & 0xFFu), '.',
                           (unsigned long)((a >> 8) & 0xFFu), '.',
                           (unsigned long)(a & 0xFFu),
                           (unsigned long)(uint32)seq,
                           (unsigned long)(uint32)id,
                           (unsigned long)(uint32)len);

    /* 回显内容按原串填的，读回来核对：能对上说明负载真的穿过了两趟网络。 */
    for(i = 0u; (i < (uint32)len) && (i < ARKTCP_DEMO_PAYLOAD) && (data != 0); i++)
    {
        ARKRTOS_CONSOLE_PRINTF("%c", (char)data[i]);
    }
    ARKRTOS_CONSOLE_PRINTF("\"\n");
}

/* 泵 n 个 1 ms 节拍：每一拍都 `arkrtos_arktcp_poll()` 一次，ARP 与 echo reply
 * 都在这条链上进来。等的时候别只是 sleep——那会看不到任何回包。 */
static void arktcp_demo_pump(uint32 ticks)
{
    uint32 i;

    for(i = 0u; i < ticks; i++)
    {
        arkrtos_arktcp_poll();
        arkrtos_task_wait_period_internal();
    }
}

static void arktcp_demo_task(void)
{
    const uint8 *mac;
    void *netif;
    arktcp_ip4_addr_t dst;
    arkrtos_arktcp_status_t st;
    uint32 tx_ok = 0u;
    uint32 tx_drop = 0u;
    uint32 rx_ok = 0u;
    uint32 rx_drop = 0u;
    uint32 seq;
    int32 rc;

    /* init 同时完成三步：网卡 bringup、arktcp_init()、netif 装配与 up。
     * 失败时不能继续：没有网卡就没有帧，发出去的 ping 只会挂在 ARP 队列里。 */
    rc = arkrtos_arktcp_init(g_demo_ip, g_demo_mask, g_demo_gw);
    if(rc != 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[net] arktcp: no net device (init rc=%lu)\n", (unsigned long)((uint32)(0u - (uint32)rc)));
        for(;;)
        {
            arkrtos_task_wait_period_internal();
        }
    }

    netif = arkrtos_arktcp_netif();
    mac = arkrtos_net_dev_mac();
    if((netif == 0) || (mac == 0))
    {
        ARKRTOS_CONSOLE_PRINTF("[net] arktcp: netif not ready\n");
        for(;;)
        {
            arkrtos_task_wait_period_internal();
        }
    }

    ARKRTOS_CONSOLE_PRINTF("[net] arktcp: netif up: %s ip 10.0.2.15/24 gw 10.0.2.2\n",
                           arkrtos_net_dev_name());
    ARKRTOS_CONSOLE_PRINTF("[net] arktcp: mac %02lx:%02lx:%02lx:%02lx:%02lx:%02lx\n",
                           (unsigned long)mac[0], (unsigned long)mac[1],
                           (unsigned long)mac[2], (unsigned long)mac[3],
                           (unsigned long)mac[4], (unsigned long)mac[5]);

    arktcp_icmp_set_echo_reply_cb(arktcp_demo_reply);

    dst.addr = ARKTCP_DEMO_TGT_ADDR;

    for(seq = 1u; seq <= ARKTCP_DEMO_COUNT; seq++)
    {
        if(arktcp_icmp_echo_request((arktcp_netif_t *)netif, &dst,
                                    (uint16_t)ARKTCP_DEMO_ID, (uint16_t)seq,
                                    g_arktcp_payload,
                                    ARKTCP_DEMO_PAYLOAD) != ARKTCP_ERR_OK)
        {
            ARKRTOS_CONSOLE_PRINTF("[net] arktcp: send failed seq=%lu\n", (unsigned long)seq);
        }
        else
        {
            ARKRTOS_CONSOLE_PRINTF("[net] arktcp: ping seq=%lu -> 10.0.2.2\n", (unsigned long)seq);
        }

        /* 500 ms：第一发要先等 ARP 解析（shutdown 档下这一步永远等不到，但
         * 那时 init 已经失败，走不到这里）。 */
        arktcp_demo_pump(ARKTCP_DEMO_WAIT);
    }

    /* 收尾再泵 500 ms：迟到的回包（ARP 重试后的那一发）也要算进来。 */
    arktcp_demo_pump(ARKTCP_DEMO_WAIT);

    arkrtos_arktcp_status(&st);
    arkrtos_net_dev_stats(&tx_ok, &tx_drop, &rx_ok, &rx_drop);

    ARKRTOS_CONSOLE_PRINTF("[net] arktcp: ping: %lu/%lu%s",
                           (unsigned long)g_replies,
                           (unsigned long)(uint32)ARKTCP_DEMO_COUNT,
                           (g_replies >= ARKTCP_DEMO_COUNT) ? " ok\n" : " FAIL\n");

    ARKRTOS_CONSOLE_PRINTF("[net] arktcp: stats tx=%lu txdrop=%lu rx=%lu rxdrop=%lu last_len=%lu\n",
                           (unsigned long)tx_ok, (unsigned long)tx_drop,
                           (unsigned long)rx_ok, (unsigned long)rx_drop,
                           (unsigned long)(uint32)g_last_len);
    ARKRTOS_CONSOLE_PRINTF("[net] arktcp: frames tx=%lu rx=%lu poll=%lu\n",
                           (unsigned long)st.tx_frames, (unsigned long)st.rx_frames,
                           (unsigned long)st.poll_rounds);
    ARKRTOS_CONSOLE_PRINTF("[net] arktcp: demo: done\n");

    /* 栈不能停：协议栈的 tmr 与 ARP 老化都在 poll 里推进。 */
    for(;;)
    {
        arkrtos_arktcp_poll();
        arkrtos_task_wait_period_internal();
    }
}

int32 arkrtos_arktcp_demo_register(void)
{
    return arkrtos_task_register(arktcp_demo_task, g_arktcp_demo_stack,
                                 (uint32)sizeof(g_arktcp_demo_stack),
                                 (uint8)ARKTCP_DEMO_PRIO,
                                 (uint32)ARKRTOS_ARK_TCP_TICK_MS);
}

#endif /* ARKRTOS_ARKTCP_DEMO */

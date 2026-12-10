/**
* @file arkrtcp_glue.c
* @brief ark_tcp 与 Ark RTOS 网卡契约之间的泵浦层（与内核无关）
* @details 本文件只依赖两样东西：协议栈自己的公开头（`arktcp.h`）和
*          `arkrtos_net_dev.h` 那张网卡契约。没有任务、没有 shell、没有
*          内核内部结构——所以宿主测试可以用同一份代码配假网卡跑，读数才
*          能和板上那一份对齐。
*
*          帧边界：契约规定 tx/rx 传的是**完整以太网帧**（含 14 字节头、
*          不含 FCS），ark_tcp 的 linkoutput 收到的也是同一种字节串，所以
*          中间不做任何变换，只做 pbuf 链到连续缓冲的拷贝。
*
*          linkoutput 的所有权：返回 OK 表示驱动已消费（本层负责 free），
*          返回 ERR_MEM/WOULDBLOCK/IF 表示**不得释放**，由协议栈的 tx 队列
*          暂存重试（见 arktcp_netif_output 的注释）。搞反了就是 UAF/泄漏。
*
* @author xw
*/

#include "arkrtos_features.h"

#if (ARKRTOS_USE_ARK_TCP == 1)

#include "arkrtos_arktcp.h"

#include "arktcp.h"
#include "arkrtos_net_dev.h"

/* 静态缓冲：一帧最多 1536 字节，放栈上会打穿任务栈（与 lwIP 接入层同一条
 * 教训）。linkoutput 只在泵浦的那一条执行链里被调用，不需要加锁。 */
static uint8 g_arkrtcp_tx[ARKRTOS_NET_DEV_FRAME_MAX];
static uint8 g_arkrtcp_rx[ARKRTOS_NET_DEV_FRAME_MAX];

static arktcp_netif_t g_arkrtcp_netif;
static uint8 g_arkrtcp_ready;

static arkrtos_arktcp_status_t g_arkrtcp_st;

static int arkrtcp_link_up(arktcp_netif_t *netif)
{
    (void)netif;
    return (arkrtos_net_dev_link_up() == 1) ? 1 : 0;
}

static arktcp_err_t arkrtcp_link_output(arktcp_netif_t *netif,
                                       arktcp_pbuf_t *p)
{
    uint16 len;
    int32 rc;

    (void)netif;
    if(p == 0)
    {
        return ARKTCP_ERR_VAL;
    }

    len = arktcp_pbuf_totlen(p);
    if((len == 0u) || (len > (uint16)ARKRTOS_NET_DEV_FRAME_MAX))
    {
        /* 超长帧在这里就被拒掉，不要指望驱动去截断：截断的以太帧在链路上
         * 表现为"对端收了但校验失败"，比丢掉更难查。 */
        arktcp_pbuf_free(p);
        g_arkrtcp_st.tx_drop++;
        return ARKTCP_ERR_OK;
    }

    (void)arktcp_pbuf_copy_partial(p, g_arkrtcp_tx, len, 0u);
    rc = arkrtos_net_dev_tx(g_arkrtcp_tx, len);
    if(rc != 0)
    {
        /* 驱动没吃下：按契约**不释放** p，让协议栈的 tx 队列稍后重试。 */
        g_arkrtcp_st.tx_drop++;
        return ARKTCP_ERR_WOULDBLOCK;
    }

    arktcp_pbuf_free(p);
    g_arkrtcp_st.tx_frames++;
    return ARKTCP_ERR_OK;
}

int arkrtos_arktcp_init(const uint8 ip[4], const uint8 mask[4],
                        const uint8 gw[4])
{
    const uint8 *mac;
    arktcp_ip4_addr_t a_ip;
    arktcp_ip4_addr_t a_mask;
    arktcp_ip4_addr_t a_gw;

    if(g_arkrtcp_ready != 0u)
    {
        return 0;
    }
    if((ip == 0) || (mask == 0) || (gw == 0))
    {
        return -1;
    }
    if(arkrtos_net_dev_init() != 0)
    {
        return -1;
    }
    mac = arkrtos_net_dev_mac();
    if(mac == 0)
    {
        return -1;
    }

    if(arktcp_init() != ARKTCP_ERR_OK)
    {
        return -1;
    }

    if(arktcp_netif_add(&g_arkrtcp_netif, mac, 6u, arkrtcp_link_output, 0)
       == 0)
    {
        return -1;
    }

    a_ip.addr = ((uint32)ip[0] << 24) | ((uint32)ip[1] << 16)
              | ((uint32)ip[2] << 8) | (uint32)ip[3];
    a_mask.addr = ((uint32)mask[0] << 24) | ((uint32)mask[1] << 16)
                | ((uint32)mask[2] << 8) | (uint32)mask[3];
    a_gw.addr = ((uint32)gw[0] << 24) | ((uint32)gw[1] << 16)
              | ((uint32)gw[2] << 8) | (uint32)gw[3];

    arktcp_netif_set_addr(&g_arkrtcp_netif, &a_ip, &a_mask, &a_gw);
    g_arkrtcp_netif.link_up = arkrtcp_link_up;
    if(arktcp_netif_set_up(&g_arkrtcp_netif) != ARKTCP_ERR_OK)
    {
        return -1;
    }

    g_arkrtcp_st.init_ok = 1u;
    g_arkrtcp_ready = 1u;
    return 0;
}

void arkrtos_arktcp_poll(void)
{
    uint16 len;
    uint32 n;
    int32 rc;

    if(g_arkrtcp_ready == 0u)
    {
        return;
    }

    g_arkrtcp_st.poll_rounds++;

    /* 抽帧：一轮有上限，抽满就让出去——"收得多"和"收得慢"在读数上要分得开。 */
    for(n = 0u; n < ARKRTOS_ARK_TCP_POLL_BUDGET; n++)
    {
        arktcp_pbuf_t *p;

        rc = arkrtos_net_dev_rx(g_arkrtcp_rx,
                                (uint16)ARKRTOS_NET_DEV_FRAME_MAX, &len);
        if(rc != 1)
        {
            if(rc < 0)
            {
                g_arkrtcp_st.rx_drop++;
            }
            break;
        }
        if((len == 0u) || (len > (uint16)ARKRTOS_NET_DEV_FRAME_MAX))
        {
            g_arkrtcp_st.rx_drop++;
            continue;
        }

        p = arktcp_pbuf_alloc_ram(len);
        if(p == 0)
        {
            /* 缓冲不够时说清楚是"我们丢的"，不是"对端没发"。 */
            g_arkrtcp_st.rx_drop++;
            continue;
        }
        /* 注意：alloc_ram(len) 已经把 tot_len 记成 len，再用 append 追加是
         * 空操作（space == 0，一个字节也拷不进去，缓冲区里是上一次的残渣）。
         * 这里必须用 copy_to 往既有载荷里写。源仓库里 test_netif_extra /
         * test_ppp 那几处 append(p, ..., len) 就是踩在这个坑上，只是它们
         * 只看包数不看内容，所以没暴露。 */
        if(arktcp_pbuf_copy_to(p, 0u, g_arkrtcp_rx, len) != len)
        {
            arktcp_pbuf_free(p);
            g_arkrtcp_st.rx_drop++;
            continue;
        }
        if(arktcp_netif_input(&g_arkrtcp_netif, p) != ARKTCP_ERR_OK)
        {
            g_arkrtcp_st.rx_drop++;
            continue;
        }
        g_arkrtcp_st.rx_frames++;
    }

    arktcp_poll();
    arktcp_tmr();
}

void *arkrtos_arktcp_netif(void)
{
    return (g_arkrtcp_ready != 0u) ? (void *)&g_arkrtcp_netif : 0;
}

void arkrtos_arktcp_status(arkrtos_arktcp_status_t *out)
{
    arktcp_stats_t s;

    if(out == 0)
    {
        return;
    }
    *out = g_arkrtcp_st;

    s.rx_packets = 0u;
    s.tx_packets = 0u;
    s.rx_drop = 0u;
    s.tx_drop = 0u;
    arktcp_stats(&s);
    out->proto_rx = s.rx_packets;
    out->proto_tx = s.tx_packets;
}

#endif /* ARKRTOS_USE_ARK_TCP */

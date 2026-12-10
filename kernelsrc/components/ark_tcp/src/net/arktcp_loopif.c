/**
* @file arktcp_loopif.c
* @brief 回环网卡：127.0.0.0/8 上的本机 TCP/UDP 通信。
*
* 设计：仍然走完整的以太帧路径（以太头 + IP + 传输层），只是 linkoutput
* 把帧改写目的/源 MAC 后放进一个小队列，由 arktcp_loopif_process() 在
* 协议栈的安全点（arktcp_poll / arktcp_tmr）取出并重新交给
* arktcp_netif_input。这样 TCP 的状态机永远不会在自己的输出调用栈里被
* 再次进入，避免单执行上下文下的重入破坏。
*/
#include "arktcp_priv.h"
#include "arktcp_netif.h"
#include "arktcp_eth.h"

#include <string.h>

#if ARKTCP_CFG_LOOPIF

#ifndef ARKTCP_CFG_LOOPIF_QUEUE
#define ARKTCP_CFG_LOOPIF_QUEUE 8
#endif

/* 单次 process 的收敛上限：正常一次握手/收发远小于该值，
 * 留作路由配置错误（自激）时的兜底。 */
#define LOOPIF_MAX_ROUNDS 64

static arktcp_netif_t g_loopif;
static int g_loopif_ready;

static arktcp_pbuf_t *g_lo_q[ARKTCP_CFG_LOOPIF_QUEUE];
static uint8_t g_lo_q_head;
static uint8_t g_lo_q_tail;
static uint8_t g_lo_q_count;

/** 回环用的伪 MAC（非 01:00:5e / 33:33，避免被当成组播） */
static const uint8_t loop_mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x00 };

static arktcp_err_t loopif_output(arktcp_netif_t *netif, arktcp_pbuf_t *p)
{
    const uint8_t *ro;
    uint8_t *hdr;

    if (netif == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < ARKTCP_ETH_HDR_LEN) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    ro = arktcp_pbuf_get_contiguous(p, 0, NULL);
    if (ro == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    hdr = (uint8_t *)ro;
    /* 目的/源都改成本机，回灌后 eth_input 的目的 MAC 过滤自然通过 */
    memcpy(hdr, loop_mac, ARKTCP_ETH_ADDR_LEN);
    memcpy(hdr + 6, loop_mac, ARKTCP_ETH_ADDR_LEN);

    if (g_lo_q_count >= (uint8_t)ARKTCP_CFG_LOOPIF_QUEUE) {
        /* 队列满：回环是同步语义，上层不该压这么多；丢弃并计数 */
        netif->stats.tx_drop++;
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_MEM;
    }
    g_lo_q[g_lo_q_tail] = p;
    g_lo_q_tail = (uint8_t)((g_lo_q_tail + 1u) %
                            (uint8_t)ARKTCP_CFG_LOOPIF_QUEUE);
    g_lo_q_count++;
    netif->stats.tx_packets++;
    netif->stats.tx_bytes += p->tot_len;
    return ARKTCP_ERR_OK;
}

void arktcp_loopif_process(void)
{
    unsigned round = 0u;

    while (g_lo_q_count > 0u && round < LOOPIF_MAX_ROUNDS) {
        arktcp_pbuf_t *p = g_lo_q[g_lo_q_head];
        g_lo_q[g_lo_q_head] = NULL;
        g_lo_q_head = (uint8_t)((g_lo_q_head + 1u) %
                                (uint8_t)ARKTCP_CFG_LOOPIF_QUEUE);
        g_lo_q_count--;
        round++;
        if (p != NULL) {
            (void)arktcp_netif_input(&g_loopif, p);
        }
    }
}

arktcp_netif_t *arktcp_loopif_init(void)
{
    arktcp_netif_t *n;
    arktcp_ip4_addr_t ip;
    arktcp_ip4_addr_t mask;
    arktcp_ip4_addr_t gw;

    if (g_loopif_ready) {
        return &g_loopif;
    }
    n = arktcp_netif_add(&g_loopif, loop_mac, ARKTCP_ETH_ADDR_LEN,
                         loopif_output, NULL);
    if (n == NULL) {
        return NULL;
    }
    n->mtu = 65535u;
    n->flags |= ARKTCP_NETIF_FLAG_LOOPBACK;
    n->flags &= (uint8_t)~ARKTCP_NETIF_FLAG_ETHARP;   /* 回环不需要 ARP */
    ip.addr = ARKTCP_IP4_MAKE(127, 0, 0, 1);
    mask.addr = ARKTCP_IP4_MAKE(255, 0, 0, 0);
    gw.addr = ARKTCP_IP4_MAKE(0, 0, 0, 0);
    arktcp_netif_set_addr(n, &ip, &mask, &gw);
    if (arktcp_netif_set_up(n) != ARKTCP_ERR_OK) {
        arktcp_netif_remove(n);
        return NULL;
    }
    g_loopif_ready = 1;
    return n;
}

arktcp_netif_t *arktcp_loopif_netif(void)
{
    return g_loopif_ready ? &g_loopif : NULL;
}

#endif /* ARKTCP_CFG_LOOPIF */

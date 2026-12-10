/**
* @file arktcp_plpmtud.h
* @brief IPv6 主动路径 MTU 探测（PLPMTUD，RFC 8201 / RFC 8899）。
*
* 设计要点：
*   - 显式启动：应用调用 arktcp_plpmtud_start() 后，协议栈按步长发送
*     ICMPv6 Echo Request 探测包，收到应答说明该尺寸可通，据此提升
*     该目的地址的路径 MTU；连续探测无应答视为「黑洞」，进入退避。
*   - 每个目的地址一份表项，无表项时 arktcp_plpmtud_path_mtu() 回退到
*     接口 ip6_mtu（即只依赖 PTB 的被动行为）。
*   - 探测包不参与分片：发送期间临时把接口 ip6_mtu 提升到探测尺寸，
*     发完立即恢复，避免被 IP 输出层按当前 MTU 切分。
*   - 收到 ICMPv6 报文过大（PTB）时，若该目的地址正在跟踪，则把已确认
*     MTU 收敛到通告值并重新探测，避免退避后长时间停留在过大的假设上。
*/
#ifndef ARKTCP_PLPMTUD_H
#define ARKTCP_PLPMTUD_H

#include "arktcp_types.h"
#include "arktcp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#if ARKTCP_CFG_IP6_PLPMTUD && ARKTCP_CFG_IP6

/** 探测包 ICMPv6 Identifier 魔数，用于把回显应答和普通 ping 区分开 */
#define ARKTCP_PLPMTUD_ICMP_ID 0x504Cu

arktcp_err_t arktcp_plpmtud_init(void);

/** 开始跟踪某个目的地址：以接口当前 MTU 为起点向上探测。 */
arktcp_err_t arktcp_plpmtud_start(arktcp_netif_t *netif,
                                  const arktcp_ip6_addr_t *dst);

/** 停止跟踪（释放表项） */
void arktcp_plpmtud_stop(const arktcp_ip6_addr_t *dst);

/** 取路径 MTU：无表项时返回 netif->ip6_mtu（netif 为 NULL 返回 1280）。 */
uint16_t arktcp_plpmtud_path_mtu(const arktcp_netif_t *netif,
                                 const arktcp_ip6_addr_t *dst);

/** 该目的地址是否正在探测（含黑洞退避前） */
int arktcp_plpmtud_probing(const arktcp_ip6_addr_t *dst);

/** 周期定时（arktcp_tmr 调用） */
void arktcp_plpmtud_tmr(uint32_t now_ms);

/** ICMPv6 报文过大通知：mtu 为通告的下一跳 MTU */
void arktcp_plpmtud_ptb(const arktcp_ip6_addr_t *dst, uint16_t mtu);

/** ICMPv6 回显应答通知（供 ICMPv6 模块转发） */
void arktcp_plpmtud_echo_reply(const arktcp_ip6_addr_t *src, uint16_t id,
                               uint16_t seq);

#else /* 关闭 */

static inline arktcp_err_t arktcp_plpmtud_init(void)
{
    return ARKTCP_ERR_OK;
}

static inline arktcp_err_t arktcp_plpmtud_start(arktcp_netif_t *netif,
                                                 const arktcp_ip6_addr_t *dst)
{
    ARKTCP_UNUSED(netif);
    ARKTCP_UNUSED(dst);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline void arktcp_plpmtud_stop(const arktcp_ip6_addr_t *dst)
{
    ARKTCP_UNUSED(dst);
}

static inline uint16_t arktcp_plpmtud_path_mtu(const arktcp_netif_t *netif,
                                               const arktcp_ip6_addr_t *dst)
{
    ARKTCP_UNUSED(dst);
#if ARKTCP_CFG_IP6
    return (netif != NULL && netif->ip6_mtu >= ARKTCP_CFG_IP6_MTU_MIN)
               ? netif->ip6_mtu
               : (uint16_t)ARKTCP_CFG_IP6_MTU_MIN;
#else
    ARKTCP_UNUSED(netif);
    return (uint16_t)ARKTCP_CFG_IP6_MTU_MIN;
#endif
}

static inline int arktcp_plpmtud_probing(const arktcp_ip6_addr_t *dst)
{
    ARKTCP_UNUSED(dst);
    return 0;
}

static inline void arktcp_plpmtud_tmr(uint32_t now_ms)
{
    ARKTCP_UNUSED(now_ms);
}

static inline void arktcp_plpmtud_ptb(const arktcp_ip6_addr_t *dst,
                                      uint16_t mtu)
{
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(mtu);
}

static inline void arktcp_plpmtud_echo_reply(const arktcp_ip6_addr_t *src,
                                             uint16_t id, uint16_t seq)
{
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(id);
    ARKTCP_UNUSED(seq);
}

#endif /* ARKTCP_CFG_IP6_PLPMTUD && ARKTCP_CFG_IP6 */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_PLPMTUD_H */

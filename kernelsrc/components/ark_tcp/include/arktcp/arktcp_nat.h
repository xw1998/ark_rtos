/**
* @file arktcp_nat.h
* @brief IPv4 NAT（1:1 地址映射）——转发路径上的源/目的地址改写。
*
* 对标 lwIP 的 `ip4_nat`：不做端口复用（NAPT），只按「内部地址 ↔ 外部地址」
* 的静态映射改写 IP 头，并修补 TCP/UDP 校验和（伪首部含地址）。语义：
*   - 出方向（src == inside）：源地址改成 outside；
*   - 入方向（dst == outside）：目的地址改成 inside；
*   - 两侧都不命中：原样转发，不做任何改动。
*
* 约束（与 lwIP 一致）：
*   - 只处理 TCP / UDP / ICMP echo（type 0/8）；其它协议只要命中映射就丢弃，
*     因为 ICMP 差错报文里可能内嵌需要改写的地址，避免改错；
*   - 非首片（fragment offset != 0）命中映射时丢弃：无法可靠修补传输层
*     校验和；
*   - UDP 校验和为 0（发送端禁用）时跳过修补；修补结果为 0 时按 RFC 768
*     写 0xFFFF；
*   - 需要 `ARKTCP_CFG_IP_FORWARD` 打开才有转发路径可挂；`ARKTCP_CFG_NAT=0`
*     时全部为空实现，符号仍在。
*
* 用法（路由器/网关固件）：
*   arktcp_nat_add(&inside_host, &public_addr);   // 192.168.1.20 <-> 100.64.0.7
*   arktcp_nat_del(&inside_host);
*/
#ifndef ARKTCP_NAT_H
#define ARKTCP_NAT_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** NAT 统计（只增计数，`arktcp_nat_reset_stats()` 清零）。 */
typedef struct {
    uint32_t out;       /**< 出方向改写的报文数 */
    uint32_t in;        /**< 入方向改写的报文数 */
    uint32_t dropped;   /**< 命中映射但无法安全改写的报文数 */
} arktcp_nat_stats_t;

#if ARKTCP_CFG_NAT

/** 添加/替换一条映射（同一 inside 重复添加视为替换）。 */
arktcp_err_t arktcp_nat_add(const arktcp_ip4_addr_t *inside,
                            const arktcp_ip4_addr_t *outside);

/** 按 inside 地址删除映射。 */
arktcp_err_t arktcp_nat_del(const arktcp_ip4_addr_t *inside);

/** 清空全部映射（统计不清）。 */
void arktcp_nat_clear(void);

/** 当前映射条数。 */
int arktcp_nat_count(void);

/** 读取统计；out 为 NULL 时无操作。 */
void arktcp_nat_stats(arktcp_nat_stats_t *out);

/** 统计清零。 */
void arktcp_nat_reset_stats(void);

/** 转发路径内部接口：命中映射时改写 `hdr` 的地址字段、`src`/`dst` 与
 *  传输层校验和。返回 1 = 已改写，0 = 未命中，-1 = 命中但必须丢弃。
 *  由 `arktcp_ip4.c` 调用，应用一般不直接使用。 */
int arktcp_nat_translate(arktcp_pbuf_t *p, uint8_t *hdr, uint16_t ihl,
                         arktcp_ip4_addr_t *src, arktcp_ip4_addr_t *dst,
                         uint16_t flags_off);

#else /* !ARKTCP_CFG_NAT */

static inline arktcp_err_t arktcp_nat_add(const arktcp_ip4_addr_t *inside,
                                          const arktcp_ip4_addr_t *outside)
{
    ARKTCP_UNUSED(inside);
    ARKTCP_UNUSED(outside);
    return ARKTCP_ERR_AFNOSUPPORT;
}

static inline arktcp_err_t arktcp_nat_del(const arktcp_ip4_addr_t *inside)
{
    ARKTCP_UNUSED(inside);
    return ARKTCP_ERR_VAL;
}

static inline void arktcp_nat_clear(void) { }

static inline int arktcp_nat_count(void) { return 0; }

static inline void arktcp_nat_stats(arktcp_nat_stats_t *out)
{
    ARKTCP_UNUSED(out);
}

static inline void arktcp_nat_reset_stats(void) { }

static inline int arktcp_nat_translate(arktcp_pbuf_t *p, uint8_t *hdr,
                                       uint16_t ihl, arktcp_ip4_addr_t *src,
                                       arktcp_ip4_addr_t *dst,
                                       uint16_t flags_off)
{
    ARKTCP_UNUSED(p);
    ARKTCP_UNUSED(hdr);
    ARKTCP_UNUSED(ihl);
    ARKTCP_UNUSED(src);
    ARKTCP_UNUSED(dst);
    ARKTCP_UNUSED(flags_off);
    return 0;
}

#endif /* ARKTCP_CFG_NAT */

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_NAT_H */

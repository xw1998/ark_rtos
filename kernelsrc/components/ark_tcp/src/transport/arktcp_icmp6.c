/**
* @file arktcp_icmp6.c
* @brief ICMPv6 回显与最小差错处理（RFC 4443）。
*/
#include "arktcp_priv.h"
#include "arktcp_ip6.h"
#include "arktcp_icmp6.h"
#include "arktcp_ndp.h"
#include "arktcp_mld.h"
#include "arktcp_rpl.h"
#include "arktcp_util.h"
#include "arktcp_plpmtud.h"

#include <string.h>

#if ARKTCP_CFG_ICMP6 && ARKTCP_CFG_IP6

/* 回显应答回调（PLPMTUD 等内部模块使用） */
static arktcp_icmp6_echo_reply_fn g_icmp6_echo_cb;

void arktcp_icmp6_set_echo_reply_cb(arktcp_icmp6_echo_reply_fn fn)
{
    g_icmp6_echo_cb = fn;
}

/* 本机源地址选择：与输出侧保持一致（第一个可用地址） */
static const arktcp_ip6_addr_t *icmp6_local_src(const arktcp_netif_t *netif)
{
    return arktcp_netif_ip6_get(netif);
}

arktcp_err_t arktcp_icmp6_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                const arktcp_ip6_addr_t *src,
                                const arktcp_ip6_addr_t *dst)
{
    uint8_t hdr[8];
    uint8_t type;
    uint16_t len;
    uint32_t sum;
    uint8_t *w;
    uint16_t avail;
    uint16_t csum;

    if (netif == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    len = p->tot_len;
    if (len < 8u || arktcp_pbuf_copy_partial(p, hdr, 8, 0) != 8u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    type = hdr[0];

    /* 133..136 属于 NDP，交给邻居发现模块（它自行校验校验和） */
    if (type >= ARKTCP_ICMP6_RS && type <= ARKTCP_ICMP6_NA) {
        return arktcp_ndp_input(netif, p, src, dst);
    }

    /* 差错报文：报文过大（type 2）时学习 MTU，其余类型暂不处理 */
    if (type < 128u) {
        if (type == ARKTCP_ICMP6_PKT_TOO_BIG) {
            uint32_t mtu = ((uint32_t)hdr[4] << 24) | ((uint32_t)hdr[5] << 16) |
                           ((uint32_t)hdr[6] << 8) | (uint32_t)hdr[7];
            if (mtu < ARKTCP_CFG_IP6_MTU_MIN) {
                mtu = ARKTCP_CFG_IP6_MTU_MIN;
            }
            if (mtu > netif->mtu) {
                mtu = netif->mtu;
            }
            netif->ip6_mtu = (uint16_t)mtu;
#if ARKTCP_CFG_IP6_PLPMTUD
            /* 通知主动探测模块：把该目的地址的已确认 MTU 收敛到通告值 */
            if (p->tot_len >= 8u + 40u) {
                arktcp_ip6_addr_t inner_dst;
                if (arktcp_pbuf_copy_partial(p, &inner_dst, 16u, 32u) == 16u) {
                    arktcp_plpmtud_ptb(&inner_dst, (uint16_t)mtu);
                }
            }
#endif
        }
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }

    sum = arktcp_ip6_pseudo_sum(src, dst, len, ARKTCP_IP6_NEXT_ICMP6);
    if (arktcp_csum_pbuf(p, sum) != 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
#if ARKTCP_CFG_RPL && ARKTCP_CFG_IP6
    /* RPL 控制报文（type 155）交 RPL 模块（内部已验长度与码） */
    if (type == (uint8_t)ARKTCP_RPL_ICMP6_TYPE) {
        return arktcp_rpl_input(p, src, dst);
    }
#endif
#if ARKTCP_CFG_MLD && ARKTCP_CFG_IP6
    /* MLD（130/131/132/143）走 Hop-by-Hop Router Alert，校验和已验过，
     * 交给 MLD 模块（主机侧报告与可选查询器） */
    if (type == (uint8_t)ARKTCP_ICMP6_MLD_QUERY ||
        type == (uint8_t)ARKTCP_ICMP6_MLD_REPORT ||
        type == (uint8_t)ARKTCP_ICMP6_MLD_DONE ||
        type == (uint8_t)ARKTCP_ICMP6_MLD2_REPORT) {
        return arktcp_mld_input(netif, p, src, dst);
    }
#endif
    if (type == ARKTCP_ICMP6_ECHO_REPLY) {
        /* 回显应答：交给内部回调（PLPMTUD 用于确认探测尺寸可通） */
        if (g_icmp6_echo_cb != NULL) {
            uint16_t id = (uint16_t)(((uint16_t)hdr[4] << 8) | hdr[5]);
            uint16_t seq = (uint16_t)(((uint16_t)hdr[6] << 8) | hdr[7]);
            g_icmp6_echo_cb(src, id, seq);
        }
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
    if (type != ARKTCP_ICMP6_ECHO_REQUEST) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }

    /* 回显应答：原地改类型并重算校验和，再把 IPv6 报头补回 */
    w = (uint8_t *)arktcp_pbuf_get_contiguous(p, 0, &avail);
    if (w == NULL || avail < 8u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    w[0] = (uint8_t)ARKTCP_ICMP6_ECHO_REPLY;
    w[1] = 0u;
    w[2] = 0u;
    w[3] = 0u;
    sum = arktcp_ip6_pseudo_sum(dst, src, len, ARKTCP_IP6_NEXT_ICMP6);
    csum = arktcp_csum_pbuf(p, sum);
    w[2] = (uint8_t)(csum >> 8);
    w[3] = (uint8_t)(csum & 0xFFu);

    if (arktcp_pbuf_header(p, -(int16_t)ARKTCP_IP6_HDR_LEN) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    return arktcp_ip6_output(netif, p, dst, src, ARKTCP_IP6_NEXT_ICMP6, 0u);
}

arktcp_err_t arktcp_icmp6_echo_request(arktcp_netif_t *netif,
                                       const arktcp_ip6_addr_t *dst,
                                       const arktcp_ip6_addr_t *src,
                                       uint16_t id, uint16_t seq,
                                       const void *data, uint16_t len)
{
    arktcp_pbuf_t *p;
    const arktcp_ip6_addr_t *chosen;
    uint8_t *w;
    uint32_t sum;
    uint16_t csum;
    uint16_t total = (uint16_t)(8u + len);

    if (netif == NULL || dst == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (src != NULL && !arktcp_ip6_addr_is_unspecified(src)) {
        chosen = src;
    } else {
        chosen = icmp6_local_src(netif);
        if (chosen == NULL) {
            return ARKTCP_ERR_AFNOSUPPORT;
        }
    }
    p = arktcp_ip6_pbuf_alloc(total);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    w = p->payload + ARKTCP_IP6_HDR_LEN;
    memset(w, 0, 8);
    w[0] = (uint8_t)ARKTCP_ICMP6_ECHO_REQUEST;
    w[4] = (uint8_t)(id >> 8);
    w[5] = (uint8_t)(id & 0xFFu);
    w[6] = (uint8_t)(seq >> 8);
    w[7] = (uint8_t)(seq & 0xFFu);
    if (data != NULL && len > 0u) {
        memcpy(&w[8], data, len);
    }
    sum = arktcp_ip6_pseudo_sum(chosen, dst, total, ARKTCP_IP6_NEXT_ICMP6);
    csum = arktcp_csum(w, total, sum);
    w[2] = (uint8_t)(csum >> 8);
    w[3] = (uint8_t)(csum & 0xFFu);
    return arktcp_ip6_output(netif, p, chosen, dst, ARKTCP_IP6_NEXT_ICMP6, 0u);
}

arktcp_err_t arktcp_icmp6_dest_unreach(arktcp_netif_t *netif,
                                       const arktcp_ip6_addr_t *src,
                                       const arktcp_ip6_addr_t *dst,
                                       uint8_t code, const arktcp_pbuf_t *orig)
{
    arktcp_pbuf_t *p;
    const arktcp_ip6_addr_t *chosen;
    uint8_t *w;
    uint32_t sum;
    uint16_t csum;
    uint16_t copy_len = 0u;
    uint16_t total;

    if (netif == NULL || dst == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (orig != NULL) {
        copy_len = orig->tot_len;
        if (copy_len > 1232u) {
            copy_len = 1232u;
        }
    }
    total = (uint16_t)(8u + copy_len);
    if (src != NULL && !arktcp_ip6_addr_is_unspecified(src)) {
        chosen = src;
    } else {
        chosen = icmp6_local_src(netif);
        if (chosen == NULL) {
            return ARKTCP_ERR_AFNOSUPPORT;
        }
    }
    p = arktcp_ip6_pbuf_alloc(total);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    w = p->payload + ARKTCP_IP6_HDR_LEN;
    memset(w, 0, 8);
    w[0] = (uint8_t)ARKTCP_ICMP6_DEST_UNREACH;
    w[1] = code;
    if (copy_len > 0u) {
        (void)arktcp_pbuf_copy_partial(orig, &w[8], copy_len, 0);
    }
    sum = arktcp_ip6_pseudo_sum(chosen, dst, total, ARKTCP_IP6_NEXT_ICMP6);
    csum = arktcp_csum(w, total, sum);
    w[2] = (uint8_t)(csum >> 8);
    w[3] = (uint8_t)(csum & 0xFFu);
    return arktcp_ip6_output(netif, p, chosen, dst, ARKTCP_IP6_NEXT_ICMP6, 0u);
}

arktcp_err_t arktcp_icmp6_time_exceeded(arktcp_netif_t *netif,
                                       const arktcp_ip6_addr_t *src,
                                       const arktcp_ip6_addr_t *dst,
                                       uint8_t code, const arktcp_pbuf_t *orig)
{
    arktcp_pbuf_t *p;
    const arktcp_ip6_addr_t *chosen;
    uint8_t *w;
    uint32_t sum;
    uint16_t csum;
    uint16_t copy_len = 0u;
    uint16_t total;

    if (netif == NULL || dst == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (orig != NULL) {
        copy_len = orig->tot_len;
        if (copy_len > 1232u) {
            copy_len = 1232u;
        }
    }
    total = (uint16_t)(8u + copy_len);
    if (src != NULL && !arktcp_ip6_addr_is_unspecified(src)) {
        chosen = src;
    } else {
        chosen = icmp6_local_src(netif);
        if (chosen == NULL) {
            return ARKTCP_ERR_AFNOSUPPORT;
        }
    }
    p = arktcp_ip6_pbuf_alloc(total);
    if (p == NULL) {
        return ARKTCP_ERR_MEM;
    }
    w = p->payload + ARKTCP_IP6_HDR_LEN;
    memset(w, 0, 8);
    w[0] = (uint8_t)ARKTCP_ICMP6_TIME_EXCEEDED;
    w[1] = code;
    if (copy_len > 0u) {
        (void)arktcp_pbuf_copy_partial(orig, &w[8], copy_len, 0);
    }
    sum = arktcp_ip6_pseudo_sum(chosen, dst, total, ARKTCP_IP6_NEXT_ICMP6);
    csum = arktcp_csum(w, total, sum);
    w[2] = (uint8_t)(csum >> 8);
    w[3] = (uint8_t)(csum & 0xFFu);
    return arktcp_ip6_output(netif, p, chosen, dst, ARKTCP_IP6_NEXT_ICMP6, 0u);
}


#else /* ICMPv6 关闭或 IPv6 关闭 */

typedef int arktcp_icmp6_disabled_t;

#endif

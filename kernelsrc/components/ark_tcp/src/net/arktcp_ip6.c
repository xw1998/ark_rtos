/**
* @file arktcp_ip6.c
* @brief IPv6 基本报头、地址工具、网卡 IPv6 地址表与收发入口。
*
* 含分片与重组（输入按 (src,dst,FragID,next) 归并，输出超 MTU 时按
* RFC 8200 4.5 拆片），并负责按目的地址分发到 ICMPv6/UDP6/TCP6 与 MLD。
*/
#include "arktcp_priv.h"
#include "arktcp_ip6.h"
#include "arktcp_ndp.h"
#include "arktcp_icmp6.h"
#include "arktcp_udp6.h"
#include "arktcp_route.h"
#include "arktcp_mld.h"
#include "arktcp_mroute6.h"
#if ARKTCP_CFG_TCP_MAX_PCBS > 0
#include "arktcp_tcp.h"
#endif
#include "arktcp_eth.h"
#include "arktcp_util.h"

#include <string.h>
#include <stdio.h>

#if ARKTCP_CFG_IP6

arktcp_err_t arktcp_ip6_init(void)
{
#if ARKTCP_CFG_IP6_REASS
    arktcp_ip6_reass_init();
#endif
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 地址工具                                                          */
/* ---------------------------------------------------------------- */
void arktcp_ip6_addr_set(arktcp_ip6_addr_t *dst, const uint8_t *raw)
{
    if (dst == NULL) {
        return;
    }
    if (raw == NULL) {
        memset(dst->b, 0, ARKTCP_IP6_ADDR_LEN);
    } else {
        memcpy(dst->b, raw, ARKTCP_IP6_ADDR_LEN);
    }
}

int arktcp_ip6_addr_eq(const arktcp_ip6_addr_t *a,
                       const arktcp_ip6_addr_t *b)
{
    if (a == NULL || b == NULL) {
        return 0;
    }
    return memcmp(a->b, b->b, ARKTCP_IP6_ADDR_LEN) == 0 ? 1 : 0;
}

int arktcp_ip6_addr_is_unspecified(const arktcp_ip6_addr_t *a)
{
    uint8_t i;
    if (a == NULL) {
        return 0;
    }
    for (i = 0; i < ARKTCP_IP6_ADDR_LEN; i++) {
        if (a->b[i] != 0u) {
            return 0;
        }
    }
    return 1;
}

int arktcp_ip6_addr_is_loopback(const arktcp_ip6_addr_t *a)
{
    uint8_t i;
    if (a == NULL) {
        return 0;
    }
    for (i = 0; i < 15u; i++) {
        if (a->b[i] != 0u) {
            return 0;
        }
    }
    return a->b[15] == 1u;
}

int arktcp_ip6_addr_is_multicast(const arktcp_ip6_addr_t *a)
{
    return (a != NULL && a->b[0] == 0xFFu) ? 1 : 0;
}

int arktcp_ip6_addr_is_linklocal(const arktcp_ip6_addr_t *a)
{
    if (a == NULL) {
        return 0;
    }
    return (a->b[0] == 0xFEu && (a->b[1] & 0xC0u) == 0x80u) ? 1 : 0;
}

void arktcp_ip6_addr_all_nodes(arktcp_ip6_addr_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out->b, 0, ARKTCP_IP6_ADDR_LEN);
    out->b[0] = 0xFFu;
    out->b[1] = 0x02u;
    out->b[15] = 0x01u;
}

int arktcp_ip6_prefix_match(const arktcp_ip6_addr_t *a,
                            const arktcp_ip6_addr_t *b, uint8_t prefix_len)
{
    uint8_t full;
    uint8_t rem;
    uint8_t mask;

    if (a == NULL || b == NULL || prefix_len > 128u) {
        return 0;
    }
    full = (uint8_t)(prefix_len / 8u);
    rem = (uint8_t)(prefix_len % 8u);
    if (full > 0u && memcmp(a->b, b->b, full) != 0) {
        return 0;
    }
    if (rem == 0u) {
        return 1;
    }
    mask = (uint8_t)(0xFFu << (8u - rem));
    return (a->b[full] & mask) == (b->b[full] & mask) ? 1 : 0;
}

void arktcp_ip6_addr_solicited_node(const arktcp_ip6_addr_t *addr,
                                    arktcp_ip6_addr_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out->b, 0, ARKTCP_IP6_ADDR_LEN);
    out->b[0] = 0xFFu;
    out->b[1] = 0x02u;
    out->b[11] = 0x01u;
    out->b[12] = 0xFFu;
    if (addr != NULL) {
        out->b[13] = addr->b[13];
        out->b[14] = addr->b[14];
        out->b[15] = addr->b[15];
    }
}

static int ip6_hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 解析一组 16 位分组（最多 8 组），返回写入的组数；失败返回 -1 */
static int ip6_parse_groups(const char *s, const char *end, uint16_t *out,
                            int max_groups)
{
    int n = 0;
    while (s < end) {
        uint32_t v = 0;
        int digits = 0;
        while (s < end && ip6_hexval(*s) >= 0) {
            v = (v << 4) | (uint32_t)ip6_hexval(*s);
            if (++digits > 4) return -1;
            s++;
        }
        if (digits == 0) return -1;
        if (n >= max_groups) return -1;
        out[n++] = (uint16_t)v;
        if (s >= end) break;
        if (*s != ':') return -1;
        s++;
    }
    return n;
}

arktcp_err_t arktcp_ip6_addr_from_str(const char *str,
                                      arktcp_ip6_addr_t *out)
{
    const char *dc;
    uint16_t head[8];
    uint16_t tail[8];
    int hn;
    int tn = 0;
    uint8_t raw[16];
    int i;

    if (str == NULL || out == NULL) {
        return ARKTCP_ERR_VAL;
    }
    /* 末尾内嵌 IPv4：a.b.c.d 先转成两个 16 位分组 */
    if (strchr(str, '.') != NULL) {
        char tmp[128];
        const char *dot = strrchr(str, ':');
        const char *ip4 = (dot != NULL) ? dot + 1 : str;
        uint32_t o[4] = { 0, 0, 0, 0 };
        int k;
        int dg;

        if (ip4 <= str && dot == NULL) {
            return ARKTCP_ERR_VAL;
        }
        for (k = 0; k < 4; k++) {
            dg = 0;
            while (*ip4 >= '0' && *ip4 <= '9') {
                o[k] = o[k] * 10u + (uint32_t)(*ip4 - '0');
                if (++dg > 3 || o[k] > 255u) return ARKTCP_ERR_VAL;
                ip4++;
            }
            if (dg == 0) return ARKTCP_ERR_VAL;
            if (k < 3) {
                if (*ip4 != '.') return ARKTCP_ERR_VAL;
                ip4++;
            }
        }
        if (*ip4 != '\0') return ARKTCP_ERR_VAL;
        if ((size_t)((dot != NULL) ? (size_t)(dot - str) : 0u) + 24u >
            sizeof(tmp)) {
            return ARKTCP_ERR_VAL;
        }
        if (dot != NULL) {
            memcpy(tmp, str, (size_t)(dot - str));
            tmp[dot - str] = '\0';
            if (dot > str && dot[-1] != ':') {
                strcat(tmp, ":");
            }
        } else {
            strcpy(tmp, "::ffff:");
        }
        {
            char tailhex[16];
            snprintf(tailhex, sizeof(tailhex), "%x:%x",
                    (unsigned)((o[0] << 8) | o[1]),
                    (unsigned)((o[2] << 8) | o[3]));
            strcat(tmp, tailhex);
        }
        return arktcp_ip6_addr_from_str(tmp, out);
    }
    dc = strstr(str, "::");
    if (dc != NULL) {
        if (strstr(dc + 2, "::") != NULL) {
            return ARKTCP_ERR_VAL;
        }
        hn = ip6_parse_groups(str, dc, head, 8);
        if (hn < 0) return ARKTCP_ERR_VAL;
        if (dc[2] != '\0') {
            tn = ip6_parse_groups(dc + 2, dc + 2 + strlen(dc + 2), tail, 8);
            if (tn < 0) return ARKTCP_ERR_VAL;
        }
        if (hn + tn >= 8) return ARKTCP_ERR_VAL;
    } else {
        hn = ip6_parse_groups(str, str + strlen(str), head, 8);
        if (hn != 8) return ARKTCP_ERR_VAL;
    }

    memset(raw, 0, 16);
    for (i = 0; i < hn; i++) {
        raw[i * 2] = (uint8_t)(head[i] >> 8);
        raw[i * 2 + 1] = (uint8_t)head[i];
    }
    for (i = 0; i < tn; i++) {
        int idx = 8 - tn + i;
        raw[idx * 2] = (uint8_t)(tail[i] >> 8);
        raw[idx * 2 + 1] = (uint8_t)tail[i];
    }
    memcpy(out->b, raw, 16);
    return ARKTCP_ERR_OK;
}

void arktcp_ip6_addr_from_mac(const uint8_t *mac, arktcp_ip6_addr_t *out)
{
    if (mac == NULL || out == NULL) {
        return;
    }
    memset(out->b, 0, ARKTCP_IP6_ADDR_LEN);
    out->b[0] = 0xFEu;
    out->b[1] = 0x80u;
    out->b[8] = (uint8_t)(mac[0] ^ 0x02u);
    out->b[9] = mac[1];
    out->b[10] = mac[2];
    out->b[11] = 0xFFu;
    out->b[12] = 0xFEu;
    out->b[13] = mac[3];
    out->b[14] = mac[4];
    out->b[15] = mac[5];
}

void arktcp_ip6_multicast_mac(const arktcp_ip6_addr_t *addr, uint8_t *mac)
{
    if (addr == NULL || mac == NULL) {
        return;
    }
    mac[0] = 0x33u;
    mac[1] = 0x33u;
    mac[2] = addr->b[12];
    mac[3] = addr->b[13];
    mac[4] = addr->b[14];
    mac[5] = addr->b[15];
}

uint32_t arktcp_ip6_pseudo_sum(const arktcp_ip6_addr_t *src,
                               const arktcp_ip6_addr_t *dst,
                               uint32_t len, uint8_t nexthdr)
{
    uint32_t sum = 0u;
    uint8_t i;

    if (src != NULL) {
        for (i = 0; i < ARKTCP_IP6_ADDR_LEN; i = (uint8_t)(i + 2u)) {
            sum += (uint32_t)(((uint16_t)src->b[i] << 8) | src->b[i + 1u]);
        }
    }
    if (dst != NULL) {
        for (i = 0; i < ARKTCP_IP6_ADDR_LEN; i = (uint8_t)(i + 2u)) {
            sum += (uint32_t)(((uint16_t)dst->b[i] << 8) | dst->b[i + 1u]);
        }
    }
    sum += (len >> 16) & 0xFFFFu;
    sum += len & 0xFFFFu;
    sum += (uint32_t)nexthdr;
    return sum;
}

/* ---------------------------------------------------------------- */
/* IPv6 报文缓冲：预留以太网 + IPv6 报头空间                          */
/* ---------------------------------------------------------------- */
arktcp_pbuf_t *arktcp_ip6_pbuf_alloc(uint16_t payload_len)
{
    uint16_t need = (uint16_t)(ARKTCP_IP6_HDR_LEN + payload_len);
    arktcp_pbuf_t *p;

    p = arktcp_pbuf_alloc_pool_hdr(ARKTCP_ETH_HDR_LEN + ARKTCP_IP6_HDR_LEN);
    if (p != NULL && p->size < need) {
        arktcp_pbuf_free(p);
        p = NULL;
    }
    if (p == NULL) {
        p = arktcp_pbuf_alloc_ram_hdr(need,
                                      ARKTCP_ETH_HDR_LEN + ARKTCP_IP6_HDR_LEN);
    }
    if (p != NULL) {
        p->len = need;
        p->tot_len = need;
    }
    return p;
}

/* ---------------------------------------------------------------- */
/* 网卡 IPv6 地址表                                                  */
/* ---------------------------------------------------------------- */
/* 把地址装入地址表；state 为 PREFERRED 或 TENTATIVE */
static arktcp_err_t ip6_addr_install(arktcp_netif_t *netif,
                                     const arktcp_ip6_addr_t *addr,
                                     uint8_t prefix_len, uint8_t state)
{
    arktcp_ip6_addr_t tmp;
    uint8_t i;

    if (netif == NULL || prefix_len > 128u) {
        return ARKTCP_ERR_VAL;
    }
    if (addr == NULL || arktcp_ip6_addr_is_unspecified(addr)) {
        if (netif->hwaddr_len != 6u) {
            return ARKTCP_ERR_VAL;
        }
        arktcp_ip6_addr_from_mac(netif->hwaddr, &tmp);
        prefix_len = 64u;
    } else {
        tmp = *addr;
    }
    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        if (netif->ip6[i].state != ARKTCP_NETIF_IP6_UNUSED &&
            arktcp_ip6_addr_eq(&netif->ip6[i].addr, &tmp)) {
            return ARKTCP_ERR_OK;    /* 已存在（含 DAD 中的暂态） */
        }
    }
    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        arktcp_netif_ip6_t *e = &netif->ip6[i];
        if (e->state == ARKTCP_NETIF_IP6_UNUSED) {
            e->addr = tmp;
            e->prefix_len = prefix_len;
            e->state = state;
#if ARKTCP_CFG_IP6_DAD
            e->dad_ms = 0u;
            e->dad_probes = 0u;
#endif
            return ARKTCP_ERR_OK;
        }
    }
    return ARKTCP_ERR_FULL;
}

arktcp_err_t arktcp_netif_ip6_add(arktcp_netif_t *netif,
                                  const arktcp_ip6_addr_t *addr,
                                  uint8_t prefix_len)
{
    arktcp_err_t err = ip6_addr_install(netif, addr, prefix_len,
                                        ARKTCP_NETIF_IP6_PREFERRED);
    if (err == ARKTCP_ERR_OK) {
        arktcp_netif_emit(netif, ARKTCP_NETIF_EV_IP6_ADD);
    }
    return err;
}

arktcp_err_t arktcp_netif_ip6_add_dad(arktcp_netif_t *netif,
                                      const arktcp_ip6_addr_t *addr,
                                      uint8_t prefix_len)
{
    arktcp_err_t err;

#if !ARKTCP_CFG_IP6_DAD
    return arktcp_netif_ip6_add(netif, addr, prefix_len);
#else
    /* 链路本地地址（MAC 生成 EUI-64）不做 DAD，立即可用 */
    if (addr == NULL || arktcp_ip6_addr_is_unspecified(addr)) {
        return arktcp_netif_ip6_add(netif, addr, prefix_len);
    }
    err = ip6_addr_install(netif, addr, prefix_len,
                           ARKTCP_NETIF_IP6_TENTATIVE);
    if (err == ARKTCP_ERR_OK) {
        uint8_t i;
        for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
            arktcp_netif_ip6_t *e = &netif->ip6[i];
            if (e->state == ARKTCP_NETIF_IP6_TENTATIVE &&
                arktcp_ip6_addr_eq(&e->addr, addr)) {
                /* 立即发第一个探测，一个周期后转正（ndp_tmr 负责） */
                arktcp_ndp_dad_start(netif, i);
                break;
            }
        }
    }
    return err;
#endif
}

int arktcp_netif_ip6_is_tentative(const arktcp_netif_t *netif,
                                  const arktcp_ip6_addr_t *addr)
{
    uint8_t i;

    if (netif == NULL || addr == NULL) {
        return 0;
    }
    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        if (netif->ip6[i].state == ARKTCP_NETIF_IP6_TENTATIVE &&
            arktcp_ip6_addr_eq(&netif->ip6[i].addr, addr)) {
            return 1;
        }
    }
    return 0;
}

arktcp_err_t arktcp_netif_ip6_del(arktcp_netif_t *netif,
                                  const arktcp_ip6_addr_t *addr)
{
    uint8_t i;

    if (netif == NULL || addr == NULL) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        arktcp_netif_ip6_t *e = &netif->ip6[i];
        if (e->state != ARKTCP_NETIF_IP6_UNUSED &&
            arktcp_ip6_addr_eq(&e->addr, addr)) {
            memset(e, 0, sizeof(*e));
            arktcp_netif_emit(netif, ARKTCP_NETIF_EV_IP6_DEL);
            return ARKTCP_ERR_OK;
        }
    }
    return ARKTCP_ERR_NOTFOUND;
}

const arktcp_ip6_addr_t *arktcp_netif_ip6_get(const arktcp_netif_t *netif)
{
    uint8_t i;

    if (netif == NULL) {
        return NULL;
    }
    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        if (netif->ip6[i].state == ARKTCP_NETIF_IP6_PREFERRED) {
            return &netif->ip6[i].addr;
        }
    }
    return NULL;
}

int arktcp_netif_ip6_has(const arktcp_netif_t *netif,
                         const arktcp_ip6_addr_t *addr)
{
    uint8_t i;

    if (netif == NULL || addr == NULL) {
        return 0;
    }
    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        if (netif->ip6[i].state == ARKTCP_NETIF_IP6_PREFERRED &&
            arktcp_ip6_addr_eq(&netif->ip6[i].addr, addr)) {
            return 1;
        }
    }
    return 0;
}

int arktcp_netif_ip6_on_link(const arktcp_netif_t *netif,
                             const arktcp_ip6_addr_t *addr)
{
    uint8_t i;

    if (netif == NULL || addr == NULL) {
        return 0;
    }
    if (arktcp_ip6_addr_is_linklocal(addr)) {
        return 1;
    }
    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        const arktcp_netif_ip6_t *e = &netif->ip6[i];
        if (e->state != ARKTCP_NETIF_IP6_PREFERRED || e->prefix_len == 0u) {
            continue;
        }
        if (arktcp_ip6_prefix_match(&e->addr, addr, e->prefix_len)) {
            return 1;
        }
    }
    return 0;
}

void arktcp_netif_ip6_set_gw(arktcp_netif_t *netif,
                             const arktcp_ip6_addr_t *gw)
{
    if (netif == NULL) {
        return;
    }
    if (gw == NULL || arktcp_ip6_addr_is_unspecified(gw)) {
        memset(&netif->ip6_gw, 0, sizeof(netif->ip6_gw));
        netif->ip6_gw_used = 0u;
    } else {
        netif->ip6_gw = *gw;
        netif->ip6_gw_used = 1u;
    }
}

/* ---------------------------------------------------------------- */
/* 输入                                                              */
/* ---------------------------------------------------------------- */
static void ip6_drop(arktcp_pbuf_t *p)
{
    arktcp_pbuf_free(p);
    ARKTCP_STAT_INC(arktcp_stat_rx_drop);
}

static int ip6_accept_dst(const arktcp_netif_t *netif,
                          const arktcp_ip6_addr_t *dst)
{
    arktcp_ip6_addr_t all_nodes;
    uint8_t i;

    if (arktcp_netif_ip6_has(netif, dst)) {
        return 1;
    }
    if (!arktcp_ip6_addr_is_multicast(dst)) {
        return 0;
    }
    arktcp_ip6_addr_all_nodes(&all_nodes);
    if (arktcp_ip6_addr_eq(dst, &all_nodes)) {
        return 1;
    }
#if ARKTCP_CFG_NDP_RA && ARKTCP_CFG_IP6
    {
        /* 路由器侧必须接收 ff02::2（所有路由器）上的 RS */
        arktcp_ip6_addr_t all_routers;
        memset(all_routers.b, 0, 16);
        all_routers.b[0] = 0xFFu;
        all_routers.b[1] = 0x02u;
        all_routers.b[15] = 0x02u;
        if (arktcp_ip6_addr_eq(dst, &all_routers) &&
            arktcp_ndp_ra_active(netif)) {
            return 1;
        }
    }
#endif
#if ARKTCP_CFG_RPL
    {
        /* RPL 控制报文目的 ff02::1a（RFC 6550 §5.1：RPL 节点必须加入该组）。
         * 这里在收包判定上直接放行，避免依赖 MLD 组员表。 */
        arktcp_ip6_addr_t all_rpl;
        memset(all_rpl.b, 0, 16);
        all_rpl.b[0] = 0xFFu;
        all_rpl.b[1] = 0x02u;
        all_rpl.b[15] = 0x1Au;
        if (arktcp_ip6_addr_eq(dst, &all_rpl)) {
            return 1;
        }
    }
#endif
#if ARKTCP_CFG_MLD && ARKTCP_CFG_IP6
    {
        /* MLDv2 报告目的 ff02::16 必须接收（主机未必显式加入该组），
         * 以便查询器角色能收到其它主机的报告。 */
        arktcp_ip6_addr_t all_mld2;
        memset(all_mld2.b, 0, 16);
        all_mld2.b[0] = 0xFFu;
        all_mld2.b[1] = 0x02u;
        all_mld2.b[15] = 0x16u;
        if (arktcp_ip6_addr_eq(dst, &all_mld2)) {
            return 1;
        }
    }
    if (arktcp_mld_is_member(netif, dst)) {
        return 1;
    }
    /* 作为查询器运行时，需接收指向任意链路本地组播的 MLD 报告/离开
     * （MLDv1 报告直接发往组地址，主机未必加入该组） */
    if (dst->b[0] == 0xFFu && dst->b[1] == 0x02u &&
        arktcp_mld_querier_active(netif)) {
        return 1;
    }
#endif
#if ARKTCP_CFG_DHCP6S && ARKTCP_CFG_IP6
    {
        /* DHCPv6 服务端必须接收 ff02::1:2（所有 DHCP 服务器/代理）上的
         * 请求，即便 MLD 被裁剪、未显式加入该组。 */
        arktcp_ip6_addr_t all_dhcp;
        memset(all_dhcp.b, 0, 16);
        all_dhcp.b[0] = 0xFFu;
        all_dhcp.b[1] = 0x02u;
        all_dhcp.b[13] = 0x01u;
        all_dhcp.b[15] = 0x02u;
        if (arktcp_ip6_addr_eq(dst, &all_dhcp)) {
            return 1;
        }
    }
#endif
    /* 本机某个地址的被请求节点组播 */
    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        const arktcp_netif_ip6_t *e = &netif->ip6[i];
        arktcp_ip6_addr_t sn;
        if (e->state != ARKTCP_NETIF_IP6_PREFERRED) {
            continue;
        }
        arktcp_ip6_addr_solicited_node(&e->addr, &sn);
        if (arktcp_ip6_addr_eq(dst, &sn)) {
            return 1;
        }
    }
    return 0;
}


/* ---------------------------------------------------------------- */
/* 转发（路由器侧）                                                   */
/* ---------------------------------------------------------------- */
static int ip6_mcast_scope_local(const arktcp_ip6_addr_t *a)
{
    return (a->b[0] == 0xFFu) && ((a->b[1] & 0x0Fu) <= 2u);
}

#if ARKTCP_CFG_IP6_FORWARD
static arktcp_netif_t *ip6_fwd_lookup(const arktcp_ip6_addr_t *dst)
{
#if ARKTCP_CFG_ROUTE
    arktcp_ip6_addr_t hop;
    {
        arktcp_netif_t *rn = arktcp_route6_lookup(dst, &hop);

        if (rn != NULL) {
            return rn;
        }
    }
#endif
    {
        arktcp_netif_t *n;

        for (n = arktcp_netif_list(); n != NULL; n = n->next) {
            if ((n->flags & ARKTCP_NETIF_FLAG_UP) != 0u &&
                arktcp_netif_ip6_on_link(n, dst)) {
                return n;
            }
        }
    }
    return NULL;
}

static int ip6_forward_one(arktcp_netif_t *out, const arktcp_pbuf_t *p,
                           const arktcp_ip6_addr_t *src,
                           const arktcp_ip6_addr_t *dst, uint8_t nh,
                           uint8_t hoplimit, uint8_t tclass)
{
    arktcp_pbuf_t *q;

    if (out == NULL || (out->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
        return 0;
    }
    q = arktcp_pbuf_clone(p);
    if (q == NULL) {
        return 0;
    }
    if (arktcp_ip6_output_tc(out, q, src, dst, nh, hoplimit, tclass) !=
        ARKTCP_ERR_OK) {
        return 0;
    }
    return 1;
}

/* 返回 1 = 已转发，0 = 无处可去（调用方丢弃） */
static int ip6_unicast_forward(arktcp_netif_t *in, const arktcp_pbuf_t *p,
                               const arktcp_ip6_addr_t *src,
                               const arktcp_ip6_addr_t *dst, uint8_t nh,
                               uint8_t hoplimit, uint8_t tclass)
{
    arktcp_netif_t *out = ip6_fwd_lookup(dst);

    ARKTCP_UNUSED(in);
    return ip6_forward_one(out, p, src, dst, nh, hoplimit, tclass);
}
#endif /* ARKTCP_CFG_IP6_FORWARD */

#if ARKTCP_CFG_MROUTE6
static void ip6_mcast_forward(arktcp_netif_t *in, const arktcp_pbuf_t *p,
                              const arktcp_ip6_addr_t *src,
                              const arktcp_ip6_addr_t *dst, uint8_t nh,
                              uint8_t hoplimit, uint8_t tclass)
{
    arktcp_netif_t *n;

    for (n = arktcp_netif_list(); n != NULL; n = n->next) {
        if (n == in || (n->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
            continue;
        }
        (void)ip6_forward_one(n, p, src, dst, nh, hoplimit, tclass);
    }
}
#endif /* ARKTCP_CFG_MROUTE6 */

arktcp_err_t arktcp_ip6_input(arktcp_netif_t *netif, arktcp_pbuf_t *p)
{
    uint8_t hdr[ARKTCP_IP6_HDR_LEN];
    uint8_t ext[8];
    uint8_t nh;
    uint8_t tclass;
    uint16_t plen;
    uint16_t off;
    uint16_t nh_off = 6u;   /* 指向"下一个首部"字段的字节偏移 */
    arktcp_ip6_addr_t src;
    arktcp_ip6_addr_t dst;
    int has_hbh = 0;

    if (netif == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < ARKTCP_IP6_HDR_LEN ||
        arktcp_pbuf_copy_partial(p, hdr, ARKTCP_IP6_HDR_LEN, 0) !=
            ARKTCP_IP6_HDR_LEN) {
        ip6_drop(p);
        return ARKTCP_ERR_BUF;
    }
    if ((hdr[0] >> 4) != 6u) {
        ip6_drop(p);
        return ARKTCP_ERR_BUF;
    }
    plen = (uint16_t)(((uint16_t)hdr[4] << 8) | hdr[5]);
    if ((uint32_t)plen + ARKTCP_IP6_HDR_LEN > p->tot_len) {
        ip6_drop(p);
        return ARKTCP_ERR_BUF;
    }
    arktcp_pbuf_realloc(p, (uint16_t)(plen + ARKTCP_IP6_HDR_LEN));

    /* 流量类别 = 版本低 4 位 + 下一字节高 4 位；低 2 位是 ECN 位 */
    tclass = (uint8_t)(((uint8_t)(hdr[0] & 0x0Fu) << 4) |
                       (uint8_t)(hdr[1] >> 4));
    arktcp_ip6_addr_set(&src, &hdr[8]);
    arktcp_ip6_addr_set(&dst, &hdr[24]);
    if (!ip6_accept_dst(netif, &dst)) {
        if (hdr[7] == 0u) {
            ip6_drop(p);               /* Hop Limit 耗尽 */
            return ARKTCP_ERR_OK;
        }
        if (arktcp_ip6_addr_is_multicast(&dst)) {
#if ARKTCP_CFG_IP6_FORWARD && ARKTCP_CFG_MROUTE6
            if (hdr[7] > 1u && !ip6_mcast_scope_local(&dst) &&
                arktcp_mroute6_accept(&dst, &src, netif)) {
                ip6_mcast_forward(netif, p, &src, &dst, hdr[6],
                                  (uint8_t)(hdr[7] - 1u), tclass);
                ip6_drop(p);
                return ARKTCP_ERR_OK;
            }
#endif
            ip6_drop(p);               /* 非本机组播且不转发 */
            return ARKTCP_ERR_OK;
        }
#if ARKTCP_CFG_IP6_FORWARD
        if (hdr[7] <= 1u) {
#if ARKTCP_CFG_ICMP6
            /* RFC 4443 2.4(h)：不回发往组播地址的差错报文 */
            (void)arktcp_icmp6_time_exceeded(netif, NULL, &src, 0, p);
#endif
            ip6_drop(p);
            return ARKTCP_ERR_OK;
        }
        if (ip6_unicast_forward(netif, p, &src, &dst, hdr[6],
                                (uint8_t)(hdr[7] - 1u), tclass)) {
            ip6_drop(p);
            return ARKTCP_ERR_OK;
        }
#endif
        ip6_drop(p);
        return ARKTCP_ERR_OK;
    }
#if ARKTCP_CFG_IP6_DAD
    if (arktcp_netif_ip6_is_tentative(netif, &dst)) {
        ip6_drop(p);       /* DAD 未完成前不接收该地址的报文（RFC 4862 5.4） */
        return ARKTCP_ERR_OK;
    }
#endif

    nh = hdr[6];
    off = ARKTCP_IP6_HDR_LEN;
    while (nh == ARKTCP_IP6_NEXT_HOPBY_HOP || nh == ARKTCP_IP6_NEXT_ROUTING ||
           nh == ARKTCP_IP6_NEXT_DESTOPT || nh == ARKTCP_IP6_NEXT_AH) {
        uint16_t nlen;
        if ((uint32_t)off + 8u > p->tot_len ||
            arktcp_pbuf_copy_partial(p, ext, 8, off) != 8u) {
            ip6_drop(p);
            return ARKTCP_ERR_BUF;
        }
        if (nh == ARKTCP_IP6_NEXT_AH) {
            nlen = (uint16_t)(((uint16_t)ext[1] + 2u) * 4u);
        } else {
            nlen = (uint16_t)(((uint16_t)ext[1] + 1u) * 8u);
        }
        if (nlen < 8u || (uint32_t)off + nlen > p->tot_len) {
            ip6_drop(p);
            return ARKTCP_ERR_BUF;
        }
        if (nh == ARKTCP_IP6_NEXT_HOPBY_HOP) {
            has_hbh = 1;
        }
        nh_off = off;          /* ext[0] 处存放着下一个首部值 */
        nh = ext[0];
        off = (uint16_t)(off + nlen);
    }
    ARKTCP_UNUSED(has_hbh);

    if (nh == ARKTCP_IP6_NEXT_NONE) {
        ip6_drop(p);       /* No Next Header：无载荷可收 */
        return ARKTCP_ERR_OK;
    }
    if (nh == ARKTCP_IP6_NEXT_FRAG) {
#if ARKTCP_CFG_IP6_REASS
        uint8_t frag_next;
        uint16_t fo;
        uint32_t id;
        int more;

        if ((uint32_t)off + 8u > p->tot_len ||
            arktcp_pbuf_copy_partial(p, ext, 8, off) != 8u) {
            ip6_drop(p);
            return ARKTCP_ERR_BUF;
        }
        frag_next = ext[0];
        fo = (uint16_t)(((uint16_t)ext[2] << 8) | ext[3]);
        id = ((uint32_t)ext[4] << 24) | ((uint32_t)ext[5] << 16) |
             ((uint32_t)ext[6] << 8) | (uint32_t)ext[7];
        more = (int)(fo & 1u);
        fo = (uint16_t)(fo & 0xFFF8u);
        if (fo == 0u && more == 0) {
            /* 原子分片：去掉 8 字节分片头后按普通报文处理 */
            nh = frag_next;
            off = (uint16_t)(off + 8u);
        } else {
            return arktcp_ip6_reass_input(netif, p, &src, &dst, frag_next, id,
                                          fo, more, off, nh_off);
        }
#else
        ip6_drop(p);       /* 未启用重组：分片直接丢弃 */
        return ARKTCP_ERR_OK;
#endif
    }
    if (arktcp_pbuf_header(p, (int16_t)off) != ARKTCP_ERR_OK) {
        ip6_drop(p);
        return ARKTCP_ERR_BUF;
    }

    switch (nh) {
    case ARKTCP_IP6_NEXT_ICMP6:
        return arktcp_icmp6_input(netif, p, &src, &dst);
    case ARKTCP_IP6_NEXT_UDP:
        return arktcp_udp6_input(netif, p, &src, &dst);
    case ARKTCP_IP6_NEXT_TCP:
#if ARKTCP_CFG_TCP_MAX_PCBS > 0
#if ARKTCP_CFG_TCP_ECN
        return arktcp_tcp6_input_ecn(netif, p, &src, &dst,
                                     (uint8_t)(tclass & 0x03u));
#else
        return arktcp_tcp6_input(netif, p, &src, &dst);
#endif
#else
        ip6_drop(p);
        return ARKTCP_ERR_OK;
#endif
    default:
        /* 其它上层协议一律丢弃（分片在扩展头阶段已丢弃）。 */
        ip6_drop(p);
        return ARKTCP_ERR_OK;
    }
}

/* ---------------------------------------------------------------- */
/* 输出                                                              */
/* ---------------------------------------------------------------- */
static void ip6_fill_hdr(uint8_t *h, uint16_t payload_len, uint8_t nh,
                         uint8_t hlim, const arktcp_ip6_addr_t *src,
                         const arktcp_ip6_addr_t *dst, uint8_t tclass)
{
    /* 版本 4 位 + 流量类别高 4 位；流量类别低 4 位在下一个字节高 4 位 */
    h[0] = (uint8_t)(0x60u | (uint8_t)(tclass >> 4));
    h[1] = (uint8_t)((uint8_t)(tclass & 0x0Fu) << 4);
    h[2] = 0u;
    h[3] = 0u;
    h[4] = (uint8_t)(payload_len >> 8);
    h[5] = (uint8_t)(payload_len & 0xFFu);
    h[6] = nh;
    h[7] = hlim;
    memcpy(&h[8], src->b, ARKTCP_IP6_ADDR_LEN);
    memcpy(&h[24], dst->b, ARKTCP_IP6_ADDR_LEN);
}

/* 为某网卡选一个合适的源地址：目的为链路本地则用链路本地地址，
 *  否则优先全局地址；都没有则退回第一个地址。 */
static const arktcp_ip6_addr_t *ip6_pick_src(const arktcp_netif_t *n,
                                             const arktcp_ip6_addr_t *dst)
{
    uint8_t i;
    const arktcp_ip6_addr_t *first = NULL;
    const arktcp_ip6_addr_t *global = NULL;

    for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
        const arktcp_netif_ip6_t *e = &n->ip6[i];
        if (e->state != ARKTCP_NETIF_IP6_PREFERRED) {
            continue;
        }
        if (first == NULL) {
            first = &e->addr;
        }
        if (!arktcp_ip6_addr_is_linklocal(&e->addr) && global == NULL) {
            global = &e->addr;
        }
    }
    if (first == NULL) {
        return NULL;
    }
    if (dst != NULL && arktcp_ip6_addr_is_linklocal(dst)) {
        return first;
    }
    return global != NULL ? global : first;
}

arktcp_netif_t *arktcp_ip6_route(const arktcp_ip6_addr_t *dst,
                                 const arktcp_ip6_addr_t **src)
{
    arktcp_netif_t *n;
    arktcp_netif_t *fallback = NULL;
    arktcp_netif_t *fallback2 = NULL;

    if (dst == NULL) {
        return NULL;
    }
    if (arktcp_ip6_addr_is_multicast(dst)) {
        /* 组播不经网关：选第一块已启用且可用单播地址的网卡，
         * 链路本地范围组播（ff01/ff02）优先用链路本地源地址。 */
        int ll_scope = (dst->b[1] & 0x0Fu) <= 2u;
        for (n = arktcp_netif_list(); n != NULL; n = n->next) {
            uint8_t i;
            const arktcp_ip6_addr_t *pick = NULL;
            if ((n->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
                continue;
            }
            for (i = 0; i < ARKTCP_CFG_IP6_ADDRS; i++) {
                const arktcp_netif_ip6_t *e = &n->ip6[i];
                if (e->state != ARKTCP_NETIF_IP6_PREFERRED) {
                    continue;
                }
                if (ll_scope) {
                    if (arktcp_ip6_addr_is_linklocal(&e->addr)) {
                        pick = &e->addr;
                        break;
                    }
                } else if (pick == NULL) {
                    pick = &e->addr;
                }
            }
            if (pick != NULL) {
                if (src != NULL) {
                    *src = pick;
                }
                return n;
            }
        }
        return NULL;
    }
#if ARKTCP_CFG_ROUTE
    {
        arktcp_ip6_addr_t hop;
        arktcp_netif_t *rn = arktcp_route6_lookup(dst, &hop);

        if (rn != NULL) {
            const arktcp_ip6_addr_t *s = ip6_pick_src(rn, dst);

            if (s != NULL) {
                if (src != NULL) {
                    *src = s;
                }
                return rn;
            }
        }
    }
#endif
    for (n = arktcp_netif_list(); n != NULL; n = n->next) {
        const arktcp_ip6_addr_t *s;
        if ((n->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
            continue;
        }
        s = ip6_pick_src(n, dst);
        if (s == NULL) {
            continue;
        }
        if (arktcp_netif_ip6_on_link(n, dst)) {
            if (src != NULL) {
                *src = s;
            }
            return n;
        }
        if (n->ip6_gw_used) {
            if (arktcp_ip6_addr_is_linklocal(dst)) {
                if (fallback == NULL) {
                    fallback = n;
                }
            } else if (fallback2 == NULL) {
                fallback2 = n;
            }
        }
    }
    n = fallback2 != NULL ? fallback2 : fallback;
    if (n != NULL && src != NULL) {
        *src = ip6_pick_src(n, dst);
    }
    return n;
}

/* 报文过长且允许分片时：按 RFC 8200 4.5 拆成多个带 Fragment 头的片段 */
#if ARKTCP_CFG_IP6_FRAG_OUTPUT
static uint32_t g_ip6_frag_id;

static arktcp_err_t ip6_frag_send(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                  const arktcp_ip6_addr_t *src,
                                  const arktcp_ip6_addr_t *dst,
                                  uint8_t nexthdr, uint8_t hoplimit,
                                  uint16_t mtu, uint8_t tclass);
#endif

static arktcp_err_t ip6_send_link(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                  const arktcp_ip6_addr_t *dst);

arktcp_err_t arktcp_ip6_output(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip6_addr_t *src,
                               const arktcp_ip6_addr_t *dst,
                               uint8_t nexthdr, uint8_t hoplimit)
{
    return arktcp_ip6_output_tc(netif, p, src, dst, nexthdr, hoplimit, 0u);
}

arktcp_err_t arktcp_ip6_output_tc(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                  const arktcp_ip6_addr_t *src,
                                  const arktcp_ip6_addr_t *dst,
                                  uint8_t nexthdr, uint8_t hoplimit,
                                  uint8_t tclass)
{
    arktcp_ip6_addr_t src_addr;
    const arktcp_ip6_addr_t *chosen;
    uint16_t mtu;
    uint16_t plen;

    if (netif == NULL || p == NULL || dst == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < ARKTCP_IP6_HDR_LEN) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    if (src != NULL) {
        /* 显式给定源地址（含 DAD 用的 ::）一律原样使用；只有 NULL 才自动选 */
        src_addr = *src;
    } else {
        chosen = arktcp_netif_ip6_get(netif);
        if (chosen == NULL) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_AFNOSUPPORT;
        }
        src_addr = *chosen;
    }
    if (hoplimit == 0u) {
        hoplimit = (uint8_t)ARKTCP_CFG_IP6_HOPLIMIT;
    }
    if ((netif->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_IF;
    }

    plen = (uint16_t)(p->tot_len - ARKTCP_IP6_HDR_LEN);
    mtu = netif->ip6_mtu;
    if (mtu < ARKTCP_CFG_IP6_MTU_MIN) {
        mtu = (uint16_t)ARKTCP_CFG_IP6_MTU_MIN;
    }
    if ((uint32_t)plen + ARKTCP_IP6_HDR_LEN > mtu) {
#if ARKTCP_CFG_IP6_FRAG_OUTPUT
        return ip6_frag_send(netif, p, &src_addr, dst, nexthdr, hoplimit, mtu,
                             tclass);
#else
        /* 不分片：交给上层按 MTU/MSS 自行切分 */
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
#endif
    }

    ip6_fill_hdr(p->payload, plen, nexthdr, hoplimit, &src_addr, dst, tclass);
    return ip6_send_link(netif, p, dst);
}

static arktcp_err_t ip6_send_link(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                  const arktcp_ip6_addr_t *dst)
{
    uint8_t mac[6];

#if ARKTCP_CFG_PPP
    if ((netif->flags & ARKTCP_NETIF_FLAG_PPP) != 0u) {
        return netif->linkoutput(netif, p);
    }
#endif

    if (arktcp_ip6_addr_is_multicast(dst)) {
        arktcp_ip6_multicast_mac(dst, mac);
        return arktcp_eth_output(netif, p, mac, ARKTCP_ETH_TYPE_IPV6);
    }
    if (arktcp_netif_ip6_on_link(netif, dst)) {
        return arktcp_ndp_output(netif, p, dst);
    }
    if (netif->ip6_gw_used) {
        return arktcp_ndp_output(netif, p, &netif->ip6_gw);
    }
#if ARKTCP_CFG_ROUTE
    {
        arktcp_ip6_addr_t hop;
        arktcp_netif_t *rn = arktcp_route6_lookup(dst, &hop);

        if (rn != NULL) {
            if (rn != netif) {
                /* 静态路由指定的出口不是当前网卡：交给该网卡发送 */
                if ((rn->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
                    arktcp_pbuf_free(p);
                    return ARKTCP_ERR_IF;
                }
            }
            if (arktcp_netif_ip6_on_link(rn, &hop)) {
                return arktcp_ndp_output(rn, p, &hop);
            }
            if (rn->ip6_gw_used) {
                return arktcp_ndp_output(rn, p, &rn->ip6_gw);
            }
            return arktcp_ndp_output(rn, p, &hop);
        }
    }
#endif
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_RTE;
}

#if ARKTCP_CFG_IP6_FRAG_OUTPUT
static arktcp_err_t ip6_frag_send(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                  const arktcp_ip6_addr_t *src,
                                  const arktcp_ip6_addr_t *dst,
                                  uint8_t nexthdr, uint8_t hoplimit,
                                  uint16_t mtu, uint8_t tclass)
{
    uint16_t chunk_max;
    uint16_t total;
    uint16_t off = 0;
    uint32_t id;
    arktcp_err_t first_err = ARKTCP_ERR_OK;

    if (mtu <= ARKTCP_IP6_HDR_LEN + ARKTCP_IP6_FRAG_HDR_LEN + 8u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    /* 除最后一片外，载荷长度必须是 8 的整数倍 */
    chunk_max = (uint16_t)(((mtu - ARKTCP_IP6_HDR_LEN -
                             ARKTCP_IP6_FRAG_HDR_LEN) / 8u) * 8u);
    total = (uint16_t)(p->tot_len - ARKTCP_IP6_HDR_LEN);
    id = ++g_ip6_frag_id;

    while (off < total) {
        uint16_t remain = (uint16_t)(total - off);
        uint16_t chunk = (remain > chunk_max) ? chunk_max : remain;
        int last = (chunk == remain) ? 1 : 0;
        arktcp_pbuf_t *f;
        uint8_t *w;
        uint16_t fo;
        arktcp_err_t err;

        f = arktcp_ip6_pbuf_alloc((uint16_t)(ARKTCP_IP6_FRAG_HDR_LEN + chunk));
        if (f == NULL) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_MEM;
        }
        w = f->payload + ARKTCP_IP6_HDR_LEN;
        w[0] = nexthdr;
        w[1] = 0u;
        fo = (uint16_t)((uint16_t)(off / 8u) << 3);
        if (!last) {
            fo = (uint16_t)(fo | 1u);
        }
        w[2] = (uint8_t)(fo >> 8);
        w[3] = (uint8_t)(fo & 0xFFu);
        w[4] = (uint8_t)(id >> 24);
        w[5] = (uint8_t)(id >> 16);
        w[6] = (uint8_t)(id >> 8);
        w[7] = (uint8_t)(id & 0xFFu);
        memcpy(w + ARKTCP_IP6_FRAG_HDR_LEN,
               p->payload + ARKTCP_IP6_HDR_LEN + off, chunk);

        ip6_fill_hdr(f->payload, (uint16_t)(ARKTCP_IP6_FRAG_HDR_LEN + chunk),
                     ARKTCP_IP6_NEXT_FRAG, hoplimit, src, dst, tclass);
        err = ip6_send_link(netif, f, dst);
        if (err != ARKTCP_ERR_OK && first_err == ARKTCP_ERR_OK) {
            first_err = err;
        }
        off = (uint16_t)(off + chunk);
    }
    arktcp_pbuf_free(p);
    return first_err;
}
#endif /* ARKTCP_CFG_IP6_FRAG_OUTPUT */

#if ARKTCP_CFG_IP6_REASS
/* ---------------------------------------------------------------- */
/* 分片重组（RFC 8200 4.5）                                          */
/* ---------------------------------------------------------------- */
typedef struct {
    uint8_t used;
    uint16_t off;               /**< 相对"载荷起点"的字节偏移 */
    uint16_t len;
    arktcp_pbuf_t *p;
} ip6_frag_t;

typedef struct {
    uint8_t used;
    uint8_t have_last;
    uint8_t next_hdr;
    uint8_t frag_count;
    arktcp_ip6_addr_t src;
    arktcp_ip6_addr_t dst;
    uint32_t id;
    uint16_t unfrag_len;        /**< 40 + 分片头之前的扩展头长度 */
    uint16_t nh_off;
    uint16_t total_len;         /**< 完整报文长度（不含以太网头） */
    uint32_t ts_ms;
    uint8_t hdr[64];            /**< 不可分片部分副本（IPv6 头 + 扩展头） */
    ip6_frag_t frags[ARKTCP_CFG_IP6_REASS_MAX_FRAGS];
} ip6_reass_t;

static ip6_reass_t g_ip6_reass[ARKTCP_CFG_IP6_REASS_MAX];

static void ip6_reass_clear(ip6_reass_t *r)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_IP6_REASS_MAX_FRAGS; i++) {
        if (r->frags[i].used) {
            arktcp_pbuf_free(r->frags[i].p);
        }
    }
    memset(r, 0, sizeof(*r));
}

/* 返回 0=新片段，1=完全重复，-1=重叠/无槽位 */
static int ip6_reass_insert(ip6_reass_t *r, uint16_t off, arktcp_pbuf_t *p)
{
    uint8_t i;
    uint8_t slot = (uint8_t)ARKTCP_CFG_IP6_REASS_MAX_FRAGS;
    uint16_t end = (uint16_t)(off + p->len);

    for (i = 0; i < ARKTCP_CFG_IP6_REASS_MAX_FRAGS; i++) {
        ip6_frag_t *f = &r->frags[i];
        if (!f->used) {
            if (slot == (uint8_t)ARKTCP_CFG_IP6_REASS_MAX_FRAGS) {
                slot = i;
            }
            continue;
        }
        if (off == f->off && p->len == f->len) {
            return 1;
        }
        if (off < (uint16_t)(f->off + f->len) && f->off < end) {
            return -1;          /* 非完全重叠：整包丢弃，避免拼出错数据 */
        }
    }
    if (slot == (uint8_t)ARKTCP_CFG_IP6_REASS_MAX_FRAGS) {
        return -1;
    }
    r->frags[slot].used = 1u;
    r->frags[slot].off = off;
    r->frags[slot].len = p->len;
    r->frags[slot].p = p;
    r->frag_count++;
    return 0;
}

static int ip6_reass_complete(const ip6_reass_t *r, uint32_t *covered_out)
{
    uint32_t payload_total;
    uint32_t covered = 0;
    int progress = 1;

    if (!r->have_last) {
        return 0;
    }
    payload_total = (uint32_t)(r->total_len - r->unfrag_len);
    while (progress) {
        uint8_t i;
        progress = 0;
        for (i = 0; i < ARKTCP_CFG_IP6_REASS_MAX_FRAGS; i++) {
            const ip6_frag_t *f = &r->frags[i];
            if (!f->used) {
                continue;
            }
            if (f->off <= covered && (uint32_t)f->off + f->len > covered) {
                covered = (uint32_t)f->off + f->len;
                progress = 1;
            }
        }
    }
    if (covered_out != NULL) {
        *covered_out = covered;
    }
    return covered >= payload_total ? 1 : 0;
}

/* 拼装完整报文并交给 ip6_input 继续分发 */
static void ip6_reass_deliver(arktcp_netif_t *netif, const ip6_reass_t *r)
{
    arktcp_pbuf_t *full;
    uint8_t i;
    uint16_t plen;

    full = arktcp_pbuf_alloc_ram(r->total_len);
    if (full == NULL) {
        return;
    }
    memset(full->payload, 0, r->total_len);
    memcpy(full->payload, r->hdr, r->unfrag_len);
    full->payload[r->nh_off] = r->next_hdr;      /* 分片头之后的真实首部 */
    plen = (uint16_t)(r->total_len - ARKTCP_IP6_HDR_LEN);
    full->payload[4] = (uint8_t)(plen >> 8);     /* 修正载荷长度字段 */
    full->payload[5] = (uint8_t)(plen & 0xFFu);

    for (i = 0; i < ARKTCP_CFG_IP6_REASS_MAX_FRAGS; i++) {
        const ip6_frag_t *f = &r->frags[i];
        if (!f->used) {
            continue;
        }
        memcpy(full->payload + r->unfrag_len + f->off, f->p->payload, f->len);
    }
    full->len = r->total_len;
    full->tot_len = r->total_len;
    (void)arktcp_ip6_input(netif, full);
}

arktcp_err_t arktcp_ip6_reass_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                    const arktcp_ip6_addr_t *src,
                                    const arktcp_ip6_addr_t *dst,
                                    uint8_t next_hdr, uint32_t id,
                                    uint16_t frag_off, int more,
                                    uint16_t unfrag_len, uint16_t nh_off)
{
    ip6_reass_t *r = NULL;
    uint16_t payload_len;
    uint8_t i;
    int ins;

    if (netif == NULL || p == NULL || src == NULL || dst == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (unfrag_len > sizeof(((ip6_reass_t *)0)->hdr) ||
        nh_off >= unfrag_len || (uint32_t)unfrag_len + 8u > p->tot_len) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    payload_len = (uint16_t)(p->tot_len - unfrag_len - ARKTCP_IP6_FRAG_HDR_LEN);
    if (payload_len == 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    if ((uint32_t)unfrag_len + frag_off + payload_len >
        ARKTCP_CFG_IP6_REASS_MAX_SIZE) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }

    for (i = 0; i < ARKTCP_CFG_IP6_REASS_MAX; i++) {
        if (g_ip6_reass[i].used &&
            arktcp_ip6_addr_eq(&g_ip6_reass[i].src, src) &&
            arktcp_ip6_addr_eq(&g_ip6_reass[i].dst, dst) &&
            g_ip6_reass[i].id == id && g_ip6_reass[i].next_hdr == next_hdr) {
            r = &g_ip6_reass[i];
            break;
        }
    }
    if (r == NULL) {
        for (i = 0; i < ARKTCP_CFG_IP6_REASS_MAX; i++) {
            if (!g_ip6_reass[i].used) {
                r = &g_ip6_reass[i];
                break;
            }
        }
        if (r == NULL) {
            /* 槽位满：淘汰最旧的一个 */
            r = &g_ip6_reass[0];
            for (i = 1; i < ARKTCP_CFG_IP6_REASS_MAX; i++) {
                if (arktcp_seq_lt(g_ip6_reass[i].ts_ms, r->ts_ms)) {
                    r = &g_ip6_reass[i];
                }
            }
            ip6_reass_clear(r);
        }
        r->used = 1u;
        r->src = *src;
        r->dst = *dst;
        r->id = id;
        r->next_hdr = next_hdr;
        r->unfrag_len = unfrag_len;
        r->nh_off = nh_off;
        r->total_len = (uint16_t)(unfrag_len + frag_off + payload_len);
        r->ts_ms = arktcp_port_now_ms();
        if (arktcp_pbuf_copy_partial(p, r->hdr, unfrag_len, 0) != unfrag_len) {
            ip6_reass_clear(r);
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
    }
    if (more == 0) {
        r->have_last = 1u;
        r->total_len = (uint16_t)(unfrag_len + frag_off + payload_len);
    }

    /* 去掉 IPv6 头 + 分片头，只留载荷 */
    if (arktcp_pbuf_header(p, (int16_t)(unfrag_len + ARKTCP_IP6_FRAG_HDR_LEN)) !=
        ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        ip6_reass_clear(r);
        return ARKTCP_ERR_BUF;
    }
    arktcp_pbuf_realloc(p, payload_len);
    if (p->tot_len < payload_len) {
        arktcp_pbuf_free(p);
        ip6_reass_clear(r);
        return ARKTCP_ERR_BUF;
    }

    ins = ip6_reass_insert(r, frag_off, p);
    if (ins == 1) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
    if (ins < 0) {
        arktcp_pbuf_free(p);
        ip6_reass_clear(r);
        return ARKTCP_ERR_BUF;
    }
    r->ts_ms = arktcp_port_now_ms();

    if (ip6_reass_complete(r, NULL)) {
        ip6_reass_deliver(netif, r);
        ip6_reass_clear(r);
    }
    return ARKTCP_ERR_OK;
}

void arktcp_ip6_reass_init(void)
{
    memset(g_ip6_reass, 0, sizeof(g_ip6_reass));
}

void arktcp_ip6_reass_tmr(uint32_t now_ms)
{
    uint8_t i;

    for (i = 0; i < ARKTCP_CFG_IP6_REASS_MAX; i++) {
        if (g_ip6_reass[i].used &&
            (uint32_t)(now_ms - g_ip6_reass[i].ts_ms) >
                (uint32_t)ARKTCP_CFG_IP6_REASS_TIMEOUT_MS) {
            ip6_reass_clear(&g_ip6_reass[i]);
        }
    }
}
#endif /* ARKTCP_CFG_IP6_REASS */

#else /* !ARKTCP_CFG_IP6 */

/* 关闭 IPv6 时地址工具仍需可用（调用方可能引用），提供最小编译单元。 */
typedef int arktcp_ip6_disabled_t;

#endif /* ARKTCP_CFG_IP6 */

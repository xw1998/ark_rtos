/**
* @file arktcp_ip4.c
* @brief IPv4 收发、路由、分片与重组。
*
* 重组表与片段表都是静态的：无论攻击者发什么，内存占用都有上界；
* 表满时按「最老优先淘汰」处理并计数，不会无限增长。
*/
#include "arktcp_priv.h"
#include "arktcp_ip4.h"
#include "arktcp_mroute.h"
#include "arktcp_route.h"
#include "arktcp_nat.h"
#if ARKTCP_CFG_IGMP
#include "arktcp_igmp.h"
#endif
#include "arktcp_eth.h"
#include "arktcp_icmp.h"
#include "arktcp_udp.h"
#include "arktcp_tcp.h"

#include <string.h>

#define IP_FLAG_MF 0x2000u
#define IP_FLAG_DF 0x4000u
#define IP_OFF_MASK 0x1FFFu

static uint32_t g_frag_sent;
static uint16_t g_ip_id = 0;
#if ARKTCP_CFG_IP_FORWARD
static uint32_t g_fwd_ok;
static uint32_t g_fwd_drop;
#endif

/* ---------------------------------------------------------------- */
/* 统计                                                              */
/* ---------------------------------------------------------------- */
void arktcp_ip4_stats(arktcp_ip4_stats_t *out)
{
    if (out == NULL) {
        return;
    }
#if ARKTCP_CFG_IP_REASS
    out->reass_ok = 0;
    out->reass_drop = 0;
#else
    out->reass_ok = 0;
    out->reass_drop = 0;
#endif
    out->frag_sent = g_frag_sent;
#if ARKTCP_CFG_IP_FORWARD
    out->forwarded = g_fwd_ok;
    out->fwd_drop = g_fwd_drop;
#else
    out->forwarded = 0;
    out->fwd_drop = 0;
#endif
}

/* ---------------------------------------------------------------- */
/* 地址与路由                                                        */
/* ---------------------------------------------------------------- */
int arktcp_ip4_is_local(const arktcp_ip4_addr_t *addr)
{
    arktcp_netif_t *n;

    if (addr == NULL) {
        return 0;
    }
    if ((addr->addr >> 24) == 127u) {
        return 1;
    }
    for (n = arktcp_netif_list(); n != NULL; n = n->next) {
        if ((n->flags & ARKTCP_NETIF_FLAG_UP) != 0u &&
            n->ip.addr == addr->addr) {
            return 1;
        }
    }
    return 0;
}

arktcp_netif_t *arktcp_ip4_route(const arktcp_ip4_addr_t *src,
                                 const arktcp_ip4_addr_t *dst,
                                 arktcp_ip4_addr_t *nexthop)
{
    arktcp_netif_t *n;

    /* 组播与有限广播（255.255.255.255）不走单播路由表/网关：
     * 下一跳就是组播/广播地址本身，否则默认路由会把它带去 ARP 网关。 */
    if (dst != NULL && (arktcp_ip4_addr_is_multicast(dst) ||
                        dst->addr == ARKTCP_IP4_ADDR_BROADCAST)) {
        return arktcp_netif_route(dst, nexthop);
    }

#if ARKTCP_CFG_ROUTE
    {
        arktcp_ip4_addr_t hop;
        arktcp_netif_t *rn = arktcp_route4_lookup(dst, &hop);

        if (rn != NULL) {
            if (nexthop != NULL) {
                *nexthop = hop;
            }
            return rn;
        }
    }
#endif
    if (src != NULL && src->addr != 0u) {
        n = arktcp_netif_find_by_ip(src);
        if (n != NULL) {
            if (arktcp_ip4_addr_on_link(dst, &n->ip, &n->netmask)) {
                if (nexthop != NULL) {
                    *nexthop = *dst;
                }
            } else if (nexthop != NULL) {
                *nexthop = n->gw;
            }
            return n;
        }
    }
    return arktcp_netif_route(dst, nexthop);
}

#if ARKTCP_CFG_PMTU
/* 通往 dst 的路径 MTU：优先取 ICMP 学习到的缓存，否则用出口网卡 MTU */
uint16_t arktcp_ip4_path_mtu(arktcp_netif_t *netif,
                             const arktcp_ip4_addr_t *dst)
{
    if (netif == NULL) {
        arktcp_ip4_addr_t nexthop;
        netif = arktcp_netif_route(dst, &nexthop);
    }
    if (netif == NULL || dst == NULL) {
        return (uint16_t)ARKTCP_CFG_PMTU_MIN;
    }
    return arktcp_netif_pmtu_get(netif, dst);
}

/* 通往 dst 的路径 MSS（扣除 20 字节 IP 头 + 20 字节 TCP 头）。
 * 用于 TCP 发送时按路径截断，避免依赖 IP 分片。 */
uint16_t arktcp_ip4_path_mss(const arktcp_ip4_addr_t *dst)
{
    uint16_t mtu = arktcp_ip4_path_mtu(NULL, dst);
    if (mtu <= (uint16_t)(ARKTCP_IP4_HDR_LEN + 20u)) {
        return 0;
    }
    return (uint16_t)(mtu - (uint16_t)(ARKTCP_IP4_HDR_LEN + 20u));
}
#endif


/* ---------------------------------------------------------------- */
/* 输入                                                              */
/* ---------------------------------------------------------------- */
static void ip4_deliver(arktcp_netif_t *netif, uint8_t proto,
                        arktcp_pbuf_t *p,
                        const arktcp_ip4_addr_t *src,
                        const arktcp_ip4_addr_t *dst,
                        uint8_t tos)
{
    arktcp_err_t err;

    switch (proto) {
    case ARKTCP_IP_PROTO_UDP:
        ARKTCP_UNUSED(tos);
        err = arktcp_udp_input(netif, p, src, dst);
        break;
    case ARKTCP_IP_PROTO_TCP:
#if ARKTCP_CFG_TCP_ECN
        /* 把 IP 头 ECN 位交给 TCP：低 2 位 3=CE 表示路径上发生了拥塞标记 */
        err = arktcp_tcp_input_ecn(netif, p, src, dst,
                                   (uint8_t)(tos & 0x03u));
#else
        ARKTCP_UNUSED(tos);
        err = arktcp_tcp_input(netif, p, src, dst);
#endif
        break;
    case ARKTCP_IP_PROTO_ICMP:
        ARKTCP_UNUSED(tos);
        err = arktcp_icmp_input(netif, p, src, dst);
        break;
#if ARKTCP_CFG_IGMP
    case ARKTCP_IP_PROTO_IGMP:
        ARKTCP_UNUSED(tos);
        err = arktcp_igmp_input(netif, p, src, dst);
        break;
#endif
    default:
        ARKTCP_UNUSED(tos);
        arktcp_pbuf_free(p);
        err = ARKTCP_ERR_OK;
        break;
    }
    if (err != ARKTCP_ERR_OK) {
        ARKTCP_STAT_INC(arktcp_stat_rx_drop);
    }
}

#if ARKTCP_CFG_IP_REASS
/* ---------------- 分片重组 ---------------- */
#define IP_REASS_TIMEOUT_MS 30000u
#define IP_REASS_MAX_FRAGS  16

typedef struct {
    uint8_t used;
    uint16_t offset;
    uint16_t len;
    arktcp_pbuf_t *p;
} ip_frag_t;

typedef struct {
    uint8_t used;
    uint8_t have_last;
    uint8_t proto;
    arktcp_ip4_addr_t src;
    arktcp_ip4_addr_t dst;
    uint16_t id;
    uint16_t total_len;
    uint8_t tos;
    uint32_t ts_ms;
    uint8_t frag_count;
    ip_frag_t frags[IP_REASS_MAX_FRAGS];
} ip_reass_t;

static ip_reass_t g_reass[ARKTCP_CFG_IP_REASS_MAX];
static uint32_t g_reass_ok;
static uint32_t g_reass_drop;

static void ip_reass_clear(ip_reass_t *r)
{
    uint8_t i;
    for (i = 0; i < IP_REASS_MAX_FRAGS; i++) {
        if (r->frags[i].used) {
            arktcp_pbuf_free(r->frags[i].p);
        }
    }
    memset(r, 0, sizeof(*r));
}

/* 片段按偏移插入；返回 0=新片段，1=重复片段，-1=重叠冲突 */
static int ip_reass_insert(ip_reass_t *r, uint16_t offset,
                           arktcp_pbuf_t *p)
{
    uint8_t i;
    uint8_t slot = IP_REASS_MAX_FRAGS;
    uint16_t end = (uint16_t)(offset + p->len);

    for (i = 0; i < IP_REASS_MAX_FRAGS; i++) {
        ip_frag_t *f = &r->frags[i];
        if (!f->used) {
            if (slot == IP_REASS_MAX_FRAGS) {
                slot = i;
            }
            continue;
        }
        if (offset == f->offset && p->len == f->len) {
            return 1; /* 完全重复 */
        }
        if (offset < (uint16_t)(f->offset + f->len) &&
            f->offset < end) {
            return -1; /* 非完全重叠：整包丢弃，避免重组出错误数据 */
        }
    }
    if (slot == IP_REASS_MAX_FRAGS) {
        return -1;
    }
    r->frags[slot].used = 1;
    r->frags[slot].offset = offset;
    r->frags[slot].len = p->len;
    r->frags[slot].p = p;
    r->frag_count++;
    return 0;
}

static int ip_reass_complete(const ip_reass_t *r, uint32_t *covered_out)
{
    uint32_t covered = 0;
    int progress = 1;

    if (!r->have_last) {
        return 0;
    }
    /* 片段数量很小，用「反复扩展覆盖区间」代替排序 */
    while (progress) {
        uint8_t i;
        progress = 0;
        for (i = 0; i < IP_REASS_MAX_FRAGS; i++) {
            const ip_frag_t *f = &r->frags[i];
            if (!f->used) {
                continue;
            }
            if (f->offset <= covered &&
                (uint32_t)f->offset + f->len > covered) {
                covered = (uint32_t)f->offset + f->len;
                progress = 1;
            }
        }
    }
    if (covered_out != NULL) {
        *covered_out = covered;
    }
    return covered >= r->total_len ? 1 : 0;
}

static arktcp_pbuf_t *ip_reass_collect(const ip_reass_t *r)
{
    arktcp_pbuf_t *out;
    uint8_t i;

    out = arktcp_pbuf_alloc_ram(r->total_len);
    if (out == NULL) {
        return NULL;
    }
    /* 初始化成 0：未覆盖区域不泄漏旧内存内容 */
    memset(out->payload, 0, r->total_len);
    for (i = 0; i < IP_REASS_MAX_FRAGS; i++) {
        const ip_frag_t *f = &r->frags[i];
        if (!f->used) {
            continue;
        }
        memcpy(out->payload + f->offset, f->p->payload, f->len);
    }
    out->len = r->total_len;
    out->tot_len = r->total_len;
    return out;
}

static arktcp_err_t ip4_reass_input(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                    const arktcp_ip4_addr_t *src,
                                    const arktcp_ip4_addr_t *dst,
                                    uint8_t proto, uint16_t id,
                                    uint16_t payload_off, uint16_t ihl,
                                    uint16_t payload_len, int more,
                                    uint8_t tos)
{
    ip_reass_t *r = NULL;
    uint8_t i;
    int ins;
    uint32_t covered = 0;

    for (i = 0; i < ARKTCP_CFG_IP_REASS_MAX; i++) {
        if (g_reass[i].used && g_reass[i].src.addr == src->addr &&
            g_reass[i].dst.addr == dst->addr && g_reass[i].id == id &&
            g_reass[i].proto == proto) {
            r = &g_reass[i];
            break;
        }
    }
    if (r == NULL) {
        for (i = 0; i < ARKTCP_CFG_IP_REASS_MAX; i++) {
            if (!g_reass[i].used) {
                r = &g_reass[i];
                break;
            }
        }
        if (r == NULL) {
            r = &g_reass[0];
            for (i = 1; i < ARKTCP_CFG_IP_REASS_MAX; i++) {
                if (arktcp_seq_lt(g_reass[i].ts_ms, r->ts_ms)) {
                    r = &g_reass[i];
                }
            }
            ip_reass_clear(r);
            g_reass_drop++;
        }
        r->used = 1;
        r->src = *src;
        r->dst = *dst;
        r->id = id;
        r->proto = proto;
        r->tos = tos;
        r->total_len = (uint16_t)(payload_off + payload_len);
        r->ts_ms = arktcp_port_now_ms();
    }

    if ((uint32_t)payload_off + payload_len > ARKTCP_CFG_IP_REASS_MAX_SIZE ||
        payload_len == 0u) {
        ip_reass_clear(r);
        arktcp_pbuf_free(p);
        g_reass_drop++;
        return ARKTCP_ERR_BUF;
    }
    if (more == 0) {
        r->have_last = 1;
        r->total_len = (uint16_t)(payload_off + payload_len);
    }

    if (arktcp_pbuf_header(p, (int16_t)ihl) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        g_reass_drop++;
        return ARKTCP_ERR_BUF;
    }
    arktcp_pbuf_realloc(p, payload_len);
    if (p->tot_len < payload_len) {
        arktcp_pbuf_free(p);
        ip_reass_clear(r);
        g_reass_drop++;
        return ARKTCP_ERR_BUF;
    }

    ins = ip_reass_insert(r, payload_off, p);
    if (ins == 1) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_OK;
    }
    if (ins < 0) {
        arktcp_pbuf_free(p);
        ip_reass_clear(r);
        g_reass_drop++;
        return ARKTCP_ERR_BUF;
    }
    r->ts_ms = arktcp_port_now_ms();

    if (ip_reass_complete(r, &covered)) {
        arktcp_pbuf_t *full = ip_reass_collect(r);
        uint8_t re_tos = r->tos;      /* clear 会清零结构，先保存 */
        ip_reass_clear(r);
        if (full == NULL) {
            g_reass_drop++;
            return ARKTCP_ERR_MEM;
        }
        g_reass_ok++;
        ip4_deliver(netif, proto, full, src, dst, re_tos);
    }
    return ARKTCP_ERR_OK;
}

void arktcp_ip4_reass_tmr(uint32_t now_ms)
{
    uint8_t i;
    for (i = 0; i < ARKTCP_CFG_IP_REASS_MAX; i++) {
        if (g_reass[i].used &&
            (uint32_t)(now_ms - g_reass[i].ts_ms) > IP_REASS_TIMEOUT_MS) {
            ip_reass_clear(&g_reass[i]);
            g_reass_drop++;
        }
    }
}
#else
void arktcp_ip4_reass_tmr(uint32_t now_ms) { (void)now_ms; }
#endif

arktcp_err_t arktcp_ip4_init(void)
{
    g_ip_id = 0;
    g_frag_sent = 0;
#if ARKTCP_CFG_IP_FORWARD
    g_fwd_ok = 0;
    g_fwd_drop = 0;
#endif
#if ARKTCP_CFG_MROUTE
    arktcp_mroute4_clear();
#endif
    return ARKTCP_ERR_OK;
}


/* ---------------------------------------------------------------- */
/* IPv4 选项（RFC 791/1122）与转发                                    */
/* ---------------------------------------------------------------- */
static void ip4_hdr_csum(uint8_t *h, uint16_t ihl)
{
    uint16_t c;

    h[10] = 0;
    h[11] = 0;
    c = arktcp_csum(h, ihl, 0);
    h[10] = (uint8_t)(c >> 8);
    h[11] = (uint8_t)(c & 0xFFu);
}

#if ARKTCP_CFG_IP_OPTIONS
/* 处理 IPv4 选项：Record Route(7) 与 Timestamp(68)。
 * out_ip 为本跳要写入选项的地址（本机地址或出口接口地址）。
 * 返回 0 允许继续处理，-1 表示报文必须丢弃（选项格式错误/未知 copy 选项）。 */
static int ip4_options(uint8_t *hdr, uint16_t ihl,
                       const arktcp_ip4_addr_t *out_ip, uint32_t now_ms)
{
    uint16_t i = ARKTCP_IP4_HDR_LEN;
    int touched = 0;

    while (i < ihl) {
        uint8_t type = hdr[i];
        uint8_t len;

        if (type == 0u) {               /* End of Option List */
            break;
        }
        if (type == 1u) {               /* NOP */
            i++;
            continue;
        }
        if ((uint16_t)(i + 1u) >= ihl) {
            return -1;
        }
        len = hdr[i + 1u];
        if (len < 2u || (uint16_t)(i + len) > ihl) {
            return -1;
        }
        switch (type) {
        case 131u:                      /* Loose Source Route */
        case 137u:                      /* Strict Source Route */
            /* 推进逻辑见 ip4_srcrt_advance()，这里只做格式校验 */
            if (len < 7u) {
                return -1;
            }
            break;
        case 7u: {                      /* Record Route */
            uint8_t ptr = hdr[i + 2u];
            if (len >= 7u && ptr >= 4u && (uint16_t)(ptr + 3u) <= len) {
                hdr[i + ptr - 1u] = (uint8_t)(out_ip->addr >> 24);
                hdr[i + ptr] = (uint8_t)(out_ip->addr >> 16);
                hdr[i + ptr + 1u] = (uint8_t)(out_ip->addr >> 8);
                hdr[i + ptr + 2u] = (uint8_t)(out_ip->addr & 0xFFu);
                hdr[i + 2u] = (uint8_t)(ptr + 4u);
                touched = 1;
            }
            break;
        }
        case 68u: {                     /* Timestamp */
            uint8_t ptr;
            uint8_t flg;
            uint16_t step;
            uint32_t ts;

            if (len < 4u) {
                break;
            }
            ptr = hdr[i + 2u];
            flg = (uint8_t)(hdr[i + 3u] & 0x0Fu);
            if (flg != 0u && flg != 1u && flg != 3u) {
                break;                  /* 未定义 flag：忽略 */
            }
            step = (flg == 0u) ? 4u : 8u;
            if (ptr < 5u || (uint16_t)(ptr + step - 1u) > len) {
                /* 无空位：溢出计数器加一（饱和 15） */
                if ((hdr[i + 3u] >> 4) < 0x0Fu) {
                    hdr[i + 3u] = (uint8_t)(hdr[i + 3u] + 0x10u);
                    touched = 1;
                }
                break;
            }
            if (flg == 3u) {
                arktcp_ip4_addr_t pre;
                pre.addr = ((uint32_t)hdr[i + ptr - 1u] << 24) |
                           ((uint32_t)hdr[i + ptr] << 16) |
                           ((uint32_t)hdr[i + ptr + 1u] << 8) |
                           (uint32_t)hdr[i + ptr + 2u];
                if (pre.addr != out_ip->addr) {
                    break;              /* 预置地址不匹配：本跳不填 */
                }
            }
            ts = now_ms % 86400000u;
            if (flg != 0u) {
                hdr[i + ptr - 1u] = (uint8_t)(out_ip->addr >> 24);
                hdr[i + ptr] = (uint8_t)(out_ip->addr >> 16);
                hdr[i + ptr + 1u] = (uint8_t)(out_ip->addr >> 8);
                hdr[i + ptr + 2u] = (uint8_t)(out_ip->addr & 0xFFu);
                ptr = (uint8_t)(ptr + 4u);
            }
            hdr[i + ptr - 1u] = (uint8_t)(ts >> 24);
            hdr[i + ptr] = (uint8_t)(ts >> 16);
            hdr[i + ptr + 1u] = (uint8_t)(ts >> 8);
            hdr[i + ptr + 2u] = (uint8_t)(ts & 0xFFu);
            hdr[i + 2u] = (uint8_t)(ptr + 4u);
            touched = 1;
            break;
        }
        default:
            if ((type & 0x80u) != 0u) {
                return -1;              /* 未知选项且 copy 位：丢弃 */
            }
            break;
        }
        i = (uint16_t)(i + len);
    }
    if (touched) {
        ip4_hdr_csum(hdr, ihl);
    }
    return 0;
}
#endif /* ARKTCP_CFG_IP_OPTIONS */

#if ARKTCP_CFG_IP_OPTIONS && ARKTCP_CFG_IP_SRCRT
/* 推进 IPv4 源路由（RFC 791 §3.1）。
 * 返回 0 = 无源路由或路由已耗尽（可本地投递）；
 *      1 = 已推进，*next 为下一跳，报文需继续转发；
 *     -1 = 选项非法（应丢弃）。
 * 按 RFC：把选项里"下一个地址"取出作为新目的地址，并把本机地址写回该槽位，
 * 指针 +4，便于对端沿反向路径回程。 */
static int ip4_srcrt_advance(uint8_t *hdr, uint16_t ihl,
                             const arktcp_ip4_addr_t *our,
                             arktcp_ip4_addr_t *next, uint8_t *srr_type)
{
    uint16_t i = ARKTCP_IP4_HDR_LEN;

    while (i < ihl) {
        uint8_t type = hdr[i];
        uint8_t len;
        uint8_t ptr;

        if (type == 0u) {               /* End of Option List */
            break;
        }
        if (type == 1u) {               /* NOP */
            i++;
            continue;
        }
        if ((uint16_t)(i + 1u) >= ihl) {
            return -1;
        }
        len = hdr[i + 1u];
        if (len < 2u || (uint16_t)(i + len) > ihl) {
            return -1;
        }
        if (type == 131u || type == 137u) {
            if (len < 7u) {
                return -1;
            }
            ptr = hdr[i + 2u];          /* 1 基，指向下一个待处理地址 */
            if (ptr < 4u || ((uint16_t)(ptr - 4u) & 3u) != 0u) {
                return -1;
            }
            if ((uint16_t)ptr > len) {
                return 0;               /* 地址表已走完 */
            }
            if ((uint16_t)(ptr + 3u) > len) {
                return -1;
            }
            next->addr = ((uint32_t)hdr[i + ptr - 1u] << 24) |
                         ((uint32_t)hdr[i + ptr] << 16) |
                         ((uint32_t)hdr[i + ptr + 1u] << 8) |
                         (uint32_t)hdr[i + ptr + 2u];
            if (next->addr == 0u ||
                arktcp_ip4_addr_is_multicast(next) ||
                next->addr == ARKTCP_IP4_ADDR_BROADCAST) {
                return -1;
            }
            /* 写回本机地址，供回程使用 */
            hdr[i + ptr - 1u] = (uint8_t)(our->addr >> 24);
            hdr[i + ptr] = (uint8_t)(our->addr >> 16);
            hdr[i + ptr + 1u] = (uint8_t)(our->addr >> 8);
            hdr[i + ptr + 2u] = (uint8_t)(our->addr & 0xFFu);
            hdr[i + 2u] = (uint8_t)(ptr + 4u);
            *srr_type = type;
            return 1;
        }
        i = (uint16_t)(i + len);
    }
    return 0;
}
#endif /* ARKTCP_CFG_IP_OPTIONS && ARKTCP_CFG_IP_SRCRT */

#if ARKTCP_CFG_IP_FORWARD
/* 转发报文超出出口 MTU 且允许分片时，按原头（含选项）拆分发送。 */
static void ip4_forward_frag(arktcp_netif_t *out, arktcp_pbuf_t *p,
                             const uint8_t *hdr, uint16_t ihl,
                             uint16_t total_len,
                             const arktcp_ip4_addr_t *nexthop)
{
    uint16_t max_data = (uint16_t)(((out->mtu - ihl) / 8u) * 8u);
    uint16_t data_total = (uint16_t)(total_len - ihl);
    uint16_t id = (uint16_t)(((uint16_t)hdr[4] << 8) | hdr[5]);
    uint16_t off = 0;

    if (max_data == 0u) {
        g_fwd_drop++;
        arktcp_pbuf_free(p);
        return;
    }
    while (off < data_total) {
        uint16_t chunk = (uint16_t)(data_total - off);
        uint16_t frag_flags = 0;
        arktcp_pbuf_t *np;
        uint8_t *nh;

        if (chunk > max_data) {
            chunk = max_data;
        }
        if ((uint32_t)off + chunk < data_total) {
            frag_flags = IP_FLAG_MF;
        }
        np = arktcp_pbuf_alloc_pool_hdr(ihl);
        if (np == NULL) {
            g_fwd_drop++;
            arktcp_pbuf_free(p);
            return;
        }
        if (arktcp_pbuf_copy_partial(p, np->payload + ihl, chunk,
                                     (uint16_t)(ihl + off)) != chunk) {
            arktcp_pbuf_free(np);
            arktcp_pbuf_free(p);
            g_fwd_drop++;
            return;
        }
        nh = np->payload;
        memcpy(nh, hdr, ihl);
        nh[2] = (uint8_t)((ihl + chunk) >> 8);
        nh[3] = (uint8_t)((ihl + chunk) & 0xFFu);
        nh[4] = (uint8_t)(id >> 8);
        nh[5] = (uint8_t)(id & 0xFFu);
        nh[6] = (uint8_t)((frag_flags | (off / 8u)) >> 8);
        nh[7] = (uint8_t)((frag_flags | (off / 8u)) & 0xFFu);
        ip4_hdr_csum(nh, ihl);
        np->len = (uint16_t)(ihl + chunk);
        np->tot_len = np->len;
        if (arktcp_netif_output_ip(out, np, nexthop) != ARKTCP_ERR_OK) {
            arktcp_pbuf_free(p);
            g_fwd_drop++;
            return;
        }
        g_frag_sent++;
        off = (uint16_t)(off + chunk);
    }
    arktcp_pbuf_free(p);
    g_fwd_ok++;
}

#if ARKTCP_CFG_MROUTE
/* 组播静态转发：命中表项后泛洪到除入接口外的所有 UP 接口。 */
static void ip4_mcast_forward(arktcp_netif_t *in, arktcp_pbuf_t *p,
                              uint8_t *hdr, uint16_t ihl,
                              uint16_t total_len,
                              const arktcp_ip4_addr_t *src,
                              const arktcp_ip4_addr_t *dst)
{
    arktcp_netif_t *out;
    uint8_t ttl = hdr[8];
    uint16_t data_len = (uint16_t)(total_len - ihl);
    int sent = 0;

    /* 无匹配表项：不转发 */
    if (!arktcp_mroute4_accept(dst, src, in)) {
        g_fwd_drop++;
        arktcp_pbuf_free(p);
        return;
    }
    /* 224.0.0.0/24 链路本地组不转发（RFC 4541） */
    if ((dst->addr & 0xFFFFFF00u) == 0xE0000000u) {
        g_fwd_drop++;
        arktcp_pbuf_free(p);
        return;
    }
    /* 组播 TTL<=1 静默丢弃，不回 ICMP（RFC 1112） */
    if (ttl <= 1u) {
        g_fwd_drop++;
        arktcp_pbuf_free(p);
        return;
    }
    hdr[8] = (uint8_t)(ttl - 1u);
    ip4_hdr_csum(hdr, ihl);

    for (out = arktcp_netif_list(); out != NULL; out = out->next) {
        arktcp_pbuf_t *cp;

        if (out == in || (out->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
            continue;
        }
        if (data_len > out->mtu) {
            /* 组播不做分片（RFC 1112 建议由发送方处理），跳过该出口 */
            continue;
        }
        cp = arktcp_pbuf_alloc_pool_hdr(ihl);
        if (cp == NULL) {
            continue;
        }
        if (arktcp_pbuf_copy_partial(p, cp->payload + ihl, data_len, ihl) !=
            data_len) {
            arktcp_pbuf_free(cp);
            continue;
        }
        memcpy(cp->payload, hdr, ihl);
        cp->len = total_len;
        cp->tot_len = total_len;
        if (arktcp_netif_output_ip(out, cp, dst) == ARKTCP_ERR_OK) {
            sent++;
            g_fwd_ok++;
        } else {
            g_fwd_drop++;
        }
    }
    arktcp_pbuf_free(p);
    if (sent == 0) {
        g_fwd_drop++;
    }
}
#endif /* ARKTCP_CFG_MROUTE */

/* 路由器转发：TTL 递减、选项回填、按出口 MTU 分片或回 ICMP 差错。 */
static void ip4_forward(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                        uint8_t *hdr, uint16_t ihl, uint16_t total_len,
                        arktcp_ip4_addr_t *src,
                        arktcp_ip4_addr_t *dst, uint16_t flags_off)
{
    arktcp_netif_t *out;
    arktcp_ip4_addr_t nexthop;
    uint8_t ttl = hdr[8];

#if ARKTCP_CFG_NAT
    /* NAT 先于选路：入方向改写目的地址后必须按内部地址重新选路。 */
    if (arktcp_nat_translate(p, hdr, ihl, src, dst, flags_off) < 0) {
        arktcp_pbuf_free(p);
        return;
    }
#endif

    /* 源地址非法或目的为组播：不做单播转发 */
    if (src->addr == 0u || src->addr == ARKTCP_IP4_ADDR_BROADCAST ||
        arktcp_ip4_addr_is_multicast(src) ||
        arktcp_ip4_addr_is_multicast(dst)) {
        g_fwd_drop++;
        arktcp_pbuf_free(p);
        return;
    }
    if (ttl <= 1u) {
        g_fwd_drop++;
        (void)arktcp_icmp_time_exceeded(netif, src, p);
        arktcp_pbuf_free(p);
        return;
    }
    out = arktcp_netif_route(dst, &nexthop);
    if (out == NULL || (out->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
        g_fwd_drop++;
        (void)arktcp_icmp_send_error(netif, src, ARKTCP_ICMP_TYPE_DEST_UNREACH,
                                     1u, 0u, p);   /* host unreachable */
        arktcp_pbuf_free(p);
        return;
    }
    hdr[8] = (uint8_t)(ttl - 1u);
#if ARKTCP_CFG_IP_OPTIONS
    if (ihl > ARKTCP_IP4_HDR_LEN) {
        if (ip4_options(hdr, ihl, &out->ip, arktcp_port_now_ms()) != 0) {
            g_fwd_drop++;
            arktcp_pbuf_free(p);
            return;
        }
    }
#endif
    ip4_hdr_csum(hdr, ihl);

    if (total_len > out->mtu) {
        if ((flags_off & IP_FLAG_DF) != 0u) {
            g_fwd_drop++;
            (void)arktcp_icmp_frag_needed(netif, src, out->mtu, p);
            arktcp_pbuf_free(p);
            return;
        }
#if ARKTCP_CFG_IP_FRAG_OUTPUT
        ip4_forward_frag(out, p, hdr, ihl, total_len, &nexthop);
        return;
#else
        g_fwd_drop++;
        (void)arktcp_icmp_frag_needed(netif, src, out->mtu, p);
        arktcp_pbuf_free(p);
        return;
#endif
    }
    if (arktcp_pbuf_copy_to(p, 0, hdr, ihl) != ihl) {
        g_fwd_drop++;
        arktcp_pbuf_free(p);
        return;
    }
    if (arktcp_netif_output_ip(out, p, &nexthop) != ARKTCP_ERR_OK) {
        g_fwd_drop++;
        return;
    }
    g_fwd_ok++;
}
#endif /* ARKTCP_CFG_IP_FORWARD */

arktcp_err_t arktcp_ip4_input(arktcp_netif_t *netif, arktcp_pbuf_t *p)
{
    uint8_t hdr[60];
    uint16_t ihl_words;
    uint16_t ihl;
    uint16_t total_len;
    uint16_t flags_off;
    uint8_t proto;
    arktcp_ip4_addr_t src;
    arktcp_ip4_addr_t dst;

    if (netif == NULL || p == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < ARKTCP_IP4_HDR_LEN ||
        arktcp_pbuf_copy_partial(p, hdr, ARKTCP_IP4_HDR_LEN, 0) !=
            ARKTCP_IP4_HDR_LEN) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    if ((hdr[0] >> 4) != 4u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    ihl_words = (uint16_t)(hdr[0] & 0x0Fu);
    if (ihl_words < 5u || ihl_words > 15u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    ihl = (uint16_t)(ihl_words * 4u);
    if (p->tot_len < ihl) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    if (arktcp_pbuf_copy_partial(p, hdr, ihl, 0) != ihl) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    if (arktcp_csum(hdr, ihl, 0) != 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    total_len = (uint16_t)(((uint16_t)hdr[2] << 8) | hdr[3]);
    if (total_len < ihl || total_len > p->tot_len) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    arktcp_pbuf_realloc(p, total_len);

    src.addr = ((uint32_t)hdr[12] << 24) | ((uint32_t)hdr[13] << 16) |
               ((uint32_t)hdr[14] << 8) | (uint32_t)hdr[15];
    dst.addr = ((uint32_t)hdr[16] << 24) | ((uint32_t)hdr[17] << 16) |
               ((uint32_t)hdr[18] << 8) | (uint32_t)hdr[19];
    proto = hdr[9];
    flags_off = (uint16_t)(((uint16_t)hdr[6] << 8) | hdr[7]);

#if ARKTCP_CFG_IP_OPTIONS && ARKTCP_CFG_IP_SRCRT
    if (ihl > ARKTCP_IP4_HDR_LEN) {
        arktcp_ip4_addr_t sr_next;
        uint8_t srr_type = 0u;
        int sr = ip4_srcrt_advance(hdr, ihl, &netif->ip, &sr_next, &srr_type);
        if (sr < 0) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_OK;       /* 源路由选项非法：丢弃 */
        }
        if (sr > 0) {
            dst = sr_next;
            hdr[16] = (uint8_t)(dst.addr >> 24);
            hdr[17] = (uint8_t)(dst.addr >> 16);
            hdr[18] = (uint8_t)(dst.addr >> 8);
            hdr[19] = (uint8_t)(dst.addr & 0xFFu);
#if ARKTCP_CFG_IP_FORWARD
            if (srr_type == 137u) {
                /* 严格源路由：下一跳必须直连，否则回"源路由失败" */
                arktcp_ip4_addr_t nh;
                arktcp_netif_t *o = arktcp_netif_route(&dst, &nh);
                if (o == NULL || nh.addr != dst.addr) {
                    (void)arktcp_icmp_send_error(
                        netif, &src, ARKTCP_ICMP_TYPE_DEST_UNREACH, 5u, 0u, p);
                    arktcp_pbuf_free(p);
                    return ARKTCP_ERR_OK;
                }
            }
            ip4_forward(netif, p, hdr, ihl, total_len, &src, &dst, flags_off);
#else
            (void)arktcp_icmp_send_error(netif, &src,
                                         ARKTCP_ICMP_TYPE_DEST_UNREACH, 5u, 0u,
                                         p);
            arktcp_pbuf_free(p);
#endif
            return ARKTCP_ERR_OK;
        }
    }
#endif

    if (dst.addr != netif->ip.addr &&
        dst.addr != ARKTCP_IP4_ADDR_BROADCAST &&
        !arktcp_ip4_addr_is_broadcast(&dst, &netif->ip, &netif->netmask) &&
        dst.addr != 0u) {
        int accept = 0;
#if ARKTCP_CFG_IGMP
        /* 组播：只放行 IGMP 与已加入的组，其余静默丢弃。 */
        if (arktcp_ip4_addr_is_multicast(&dst)) {
            if (proto == ARKTCP_IP_PROTO_IGMP ||
                arktcp_igmp_is_member(netif, &dst)) {
                accept = 1;
            }
        }
#endif
        if (!accept) {
#if ARKTCP_CFG_IP_FORWARD && ARKTCP_CFG_MROUTE
            if (arktcp_ip4_addr_is_multicast(&dst)) {
                ip4_mcast_forward(netif, p, hdr, ihl, total_len, &src, &dst);
                return ARKTCP_ERR_OK;
            }
#endif
#if ARKTCP_CFG_IP_FORWARD
            ip4_forward(netif, p, hdr, ihl, total_len, &src, &dst, flags_off);
            return ARKTCP_ERR_OK;
#else
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_OK; /* 不做转发 */
#endif
        }
    }

#if ARKTCP_CFG_IP_REASS
    if (((flags_off & IP_FLAG_MF) != 0u) ||
        ((flags_off & IP_OFF_MASK) != 0u)) {
        return ip4_reass_input(netif, p, &src, &dst, proto,
                               (uint16_t)(((uint16_t)hdr[4] << 8) | hdr[5]),
                               (uint16_t)((flags_off & IP_OFF_MASK) * 8u),
                               ihl, (uint16_t)(total_len - ihl),
                               (flags_off & IP_FLAG_MF) ? 1 : 0,
                               (uint8_t)(hdr[1] & 0x03u));
    }
#else
    if ((flags_off & (IP_FLAG_MF | IP_OFF_MASK)) != 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
#endif

#if ARKTCP_CFG_IP_OPTIONS
    if (ihl > ARKTCP_IP4_HDR_LEN) {
        /* 本机为终点：RR/TS 选项记录本机地址，再交上层（回显会原样带回） */
        if (ip4_options(hdr, ihl, &netif->ip, arktcp_port_now_ms()) != 0) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_OK;
        }
        if (arktcp_pbuf_copy_to(p, 0, hdr, ihl) != ihl) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
    }
#endif
    if (arktcp_pbuf_header(p, (int16_t)ihl) != ARKTCP_ERR_OK) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    ip4_deliver(netif, proto, p, &src, &dst, hdr[1]);
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 输出                                                              */
/* ---------------------------------------------------------------- */
static void ip4_fill_hdr(uint8_t *h, uint16_t total_len, uint16_t id,
                         uint16_t flags_off, uint8_t ttl, uint8_t proto,
                         const arktcp_ip4_addr_t *src,
                         const arktcp_ip4_addr_t *dst, uint8_t tos)
{
    h[0] = 0x45;
    h[1] = tos;
    h[2] = (uint8_t)(total_len >> 8);
    h[3] = (uint8_t)(total_len & 0xFFu);
    h[4] = (uint8_t)(id >> 8);
    h[5] = (uint8_t)(id & 0xFFu);
    h[6] = (uint8_t)(flags_off >> 8);
    h[7] = (uint8_t)(flags_off & 0xFFu);
    h[8] = ttl;
    h[9] = proto;
    h[10] = 0; h[11] = 0;
    h[12] = (uint8_t)(src->addr >> 24);
    h[13] = (uint8_t)(src->addr >> 16);
    h[14] = (uint8_t)(src->addr >> 8);
    h[15] = (uint8_t)(src->addr);
    h[16] = (uint8_t)(dst->addr >> 24);
    h[17] = (uint8_t)(dst->addr >> 16);
    h[18] = (uint8_t)(dst->addr >> 8);
    h[19] = (uint8_t)(dst->addr);
    {
        uint16_t c = arktcp_csum(h, ARKTCP_IP4_HDR_LEN, 0);
        h[10] = (uint8_t)(c >> 8);
        h[11] = (uint8_t)(c & 0xFFu);
    }
}

arktcp_err_t arktcp_ip4_output(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                               const arktcp_ip4_addr_t *src,
                               const arktcp_ip4_addr_t *dst,
                               uint8_t proto, uint8_t ttl)
{
    return arktcp_ip4_output_tos(netif, p, src, dst, proto, ttl, 0u);
}

arktcp_err_t arktcp_ip4_output_tos(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                   const arktcp_ip4_addr_t *src,
                                   const arktcp_ip4_addr_t *dst,
                                   uint8_t proto, uint8_t ttl, uint8_t tos)
{
    arktcp_ip4_addr_t src_addr;
    arktcp_ip4_addr_t nexthop;
    arktcp_netif_t *out = netif;
    uint16_t total_len;
    uint16_t id;
    uint16_t mtu;
    uint16_t max_data;

    if (p == NULL || dst == NULL) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_VAL;
    }
    if (p->tot_len < ARKTCP_IP4_HDR_LEN) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    if (out == NULL) {
        out = arktcp_ip4_route(src, dst, &nexthop);
        if (out == NULL) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_RTE;
        }
    } else {
        if (!arktcp_ip4_addr_on_link(dst, &out->ip, &out->netmask) &&
            dst->addr != ARKTCP_IP4_ADDR_BROADCAST &&
            !arktcp_ip4_addr_is_broadcast(dst, &out->ip, &out->netmask) &&
            !arktcp_ip4_addr_is_multicast(dst)) {
            nexthop = out->gw;
            if (nexthop.addr == 0u) {
                arktcp_pbuf_free(p);
                return ARKTCP_ERR_RTE;
            }
        } else {
            nexthop = *dst;
        }
    }
    if (src != NULL && src->addr != 0u) {
        src_addr = *src;
    } else {
        src_addr = out->ip;
    }
    if (ttl == 0u) {
        ttl = ARKTCP_CFG_IP_DEFAULT_TTL;
    }
    if ((out->flags & ARKTCP_NETIF_FLAG_UP) == 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_IF;
    }

    total_len = p->tot_len;
    id = g_ip_id++;
    ttl = (uint8_t)(ttl - 1u);

#if ARKTCP_CFG_PMTU
    mtu = arktcp_ip4_path_mtu(out, dst);
#else
    mtu = out->mtu;
#endif
    if (mtu < ARKTCP_IP4_HDR_LEN + 8u) {
        mtu = (uint16_t)(ARKTCP_IP4_HDR_LEN + 8u);
    }

    if (total_len <= mtu) {
        /* 不分片时置 DF：路径上 MTU 更小的路由器会回 ICMP「需要分片」，
         * 我们据此学习路径 MTU（RFC 1191）。 */
        ip4_fill_hdr(p->payload, total_len, id,
#if ARKTCP_CFG_PMTU
                     IP_FLAG_DF,
#else
                     0,
#endif
                     ttl, proto, &src_addr, dst, tos);
        return arktcp_netif_output_ip(out, p, &nexthop);
    }

#if ARKTCP_CFG_IP_FRAG_OUTPUT
    max_data = (uint16_t)(((mtu - ARKTCP_IP4_HDR_LEN) / 8u) * 8u);
    if (max_data == 0u) {
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    {
        uint16_t data_total = (uint16_t)(total_len - ARKTCP_IP4_HDR_LEN);
        uint16_t off = 0;
        while (off < data_total) {
            uint16_t chunk = (uint16_t)(data_total - off);
            uint16_t frag_flags = 0;
            arktcp_pbuf_t *np;
            uint8_t hdr[ARKTCP_IP4_HDR_LEN];

            if (chunk > max_data) {
                chunk = max_data;
            }
            if ((uint32_t)off + chunk < data_total) {
                frag_flags = IP_FLAG_MF;
            }
            np = arktcp_pbuf_alloc_pool_hdr(ARKTCP_IP4_HDR_LEN);
            if (np == NULL) {
                arktcp_pbuf_free(p);
                return ARKTCP_ERR_MEM;
            }
            if (arktcp_pbuf_copy_partial(p, np->payload + ARKTCP_IP4_HDR_LEN,
                                         chunk,
                                         (uint16_t)(ARKTCP_IP4_HDR_LEN + off))
                != chunk) {
                arktcp_pbuf_free(np);
                arktcp_pbuf_free(p);
                return ARKTCP_ERR_BUF;
            }
            np->len = (uint16_t)(ARKTCP_IP4_HDR_LEN + chunk);
            np->tot_len = np->len;
            ip4_fill_hdr(hdr, np->len, id,
                         (uint16_t)(frag_flags | (off / 8u)), ttl, proto,
                         &src_addr, dst, tos);
            memcpy(np->payload, hdr, ARKTCP_IP4_HDR_LEN);
            if (arktcp_netif_output_ip(out, np, &nexthop) != ARKTCP_ERR_OK) {
                arktcp_pbuf_free(p);
                return ARKTCP_ERR_IF;
            }
            g_frag_sent++;
            off = (uint16_t)(off + chunk);
        }
    }
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_OK;
#else
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_BUF;
#endif
}

arktcp_err_t arktcp_ip4_output_data(arktcp_netif_t *netif, arktcp_pbuf_t *p,
                                    const arktcp_ip4_addr_t *src,
                                    const arktcp_ip4_addr_t *dst,
                                    uint8_t proto, uint8_t ttl)
{
    arktcp_pbuf_t *q;

    if (p == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (p->payload >= p->base + ARKTCP_IP4_HDR_LEN) {
        if (arktcp_pbuf_header(p, -ARKTCP_IP4_HDR_LEN) != ARKTCP_ERR_OK) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
        return arktcp_ip4_output(netif, p, src, dst, proto, ttl);
    }
    /* 无预留头：复制一份并在前面同时留出「IP 头 + 以太网头」空间。
     * 多留以太网头空间可让 eth_output 直接前移写入，避免整帧再拷一次；
     * 数据超过池块容量时退化为 RAM 块，避免大报文直接失败。 */
    {
        uint16_t need = (uint16_t)(p->tot_len + ARKTCP_IP4_HDR_LEN);
        uint8_t *data;

        if (need < p->tot_len) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
        if (need <= (uint16_t)(ARKTCP_CFG_PBUF_POOL_SIZE -
                               (ARKTCP_ETH_HDR_LEN + ARKTCP_IP4_HDR_LEN))) {
            q = arktcp_pbuf_alloc_pool_hdr(
                    (uint16_t)(ARKTCP_ETH_HDR_LEN + ARKTCP_IP4_HDR_LEN));
        } else {
            q = arktcp_pbuf_alloc_ram_hdr(need, ARKTCP_ETH_HDR_LEN);
        }
        if (q == NULL) {
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_MEM;
        }
        data = q->payload + ARKTCP_IP4_HDR_LEN;
        if (arktcp_pbuf_copy_partial(p, data, p->tot_len, 0) != p->tot_len) {
            arktcp_pbuf_free(q);
            arktcp_pbuf_free(p);
            return ARKTCP_ERR_BUF;
        }
        q->len = need;
        q->tot_len = need;
        arktcp_pbuf_free(p);
        return arktcp_ip4_output(netif, q, src, dst, proto, ttl);
    }
}

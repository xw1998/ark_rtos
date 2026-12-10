/**
* @file arktcp_nat.c
* @brief IPv4 NAT（1:1 地址映射）实现，见 arktcp_nat.h。
*/
#include "arktcp.h"

#include <string.h>

#if ARKTCP_CFG_NAT

#define NAT_ENTRIES  ARKTCP_CFG_NAT_ENTRIES
#define NAT_IP_OFF   0x1FFFu   /* flags(3) + fragment offset(13) */

typedef struct {
    arktcp_ip4_addr_t inside;
    arktcp_ip4_addr_t outside;
    uint8_t used;
} nat_entry_t;

static nat_entry_t g_nat[NAT_ENTRIES];
static arktcp_nat_stats_t g_nat_stats;

static nat_entry_t *nat_find_inside(uint32_t addr)
{
    uint16_t i;

    for (i = 0; i < (uint16_t)NAT_ENTRIES; i++) {
        if (g_nat[i].used != 0u && g_nat[i].inside.addr == addr) {
            return &g_nat[i];
        }
    }
    return NULL;
}

static nat_entry_t *nat_find_outside(uint32_t addr)
{
    uint16_t i;

    for (i = 0; i < (uint16_t)NAT_ENTRIES; i++) {
        if (g_nat[i].used != 0u && g_nat[i].outside.addr == addr) {
            return &g_nat[i];
        }
    }
    return NULL;
}

arktcp_err_t arktcp_nat_add(const arktcp_ip4_addr_t *inside,
                            const arktcp_ip4_addr_t *outside)
{
    nat_entry_t *e;
    uint16_t i;

    if (inside == NULL || outside == NULL) {
        return ARKTCP_ERR_VAL;
    }
    /* 0.0.0.0、广播、组播都不能做映射端点 */
    if (inside->addr == 0u || outside->addr == 0u ||
        inside->addr == ARKTCP_IP4_ADDR_BROADCAST ||
        outside->addr == ARKTCP_IP4_ADDR_BROADCAST ||
        arktcp_ip4_addr_is_multicast(inside) ||
        arktcp_ip4_addr_is_multicast(outside)) {
        return ARKTCP_ERR_VAL;
    }
    /* 一个外部地址只能映射一个内部主机，否则入方向无法区分 */
    for (i = 0; i < (uint16_t)NAT_ENTRIES; i++) {
        if (g_nat[i].used != 0u &&
            g_nat[i].outside.addr == outside->addr &&
            g_nat[i].inside.addr != inside->addr) {
            return ARKTCP_ERR_USE;
        }
    }
    e = nat_find_inside(inside->addr);
    if (e == NULL) {
        for (i = 0; i < (uint16_t)NAT_ENTRIES; i++) {
            if (g_nat[i].used == 0u) {
                e = &g_nat[i];
                break;
            }
        }
    }
    if (e == NULL) {
        return ARKTCP_ERR_MEM;
    }
    e->inside = *inside;
    e->outside = *outside;
    e->used = 1u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_nat_del(const arktcp_ip4_addr_t *inside)
{
    nat_entry_t *e;

    if (inside == NULL) {
        return ARKTCP_ERR_VAL;
    }
    e = nat_find_inside(inside->addr);
    if (e == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(e, 0, sizeof(*e));
    return ARKTCP_ERR_OK;
}

void arktcp_nat_clear(void)
{
    memset(g_nat, 0, sizeof(g_nat));
}

int arktcp_nat_count(void)
{
    uint16_t i;
    int n = 0;

    for (i = 0; i < (uint16_t)NAT_ENTRIES; i++) {
        if (g_nat[i].used != 0u) {
            n++;
        }
    }
    return n;
}

void arktcp_nat_stats(arktcp_nat_stats_t *out)
{
    if (out != NULL) {
        *out = g_nat_stats;
    }
}

void arktcp_nat_reset_stats(void)
{
    memset(&g_nat_stats, 0, sizeof(g_nat_stats));
}

/* 一个 16 位字从 old 变成 new 时，对反码和校验值的增量。 */
static uint32_t nat_addr_delta(uint32_t old_addr, uint32_t new_addr)
{
    uint32_t d = 0;

    d += (uint16_t)~(uint16_t)(old_addr >> 16);
    d += (uint16_t)(new_addr >> 16);
    d += (uint16_t)~(uint16_t)(old_addr & 0xFFFFu);
    d += (uint16_t)(new_addr & 0xFFFFu);
    return d;
}

static uint16_t nat_csum_fix(uint16_t csum, uint32_t delta)
{
    uint32_t sum = (uint16_t)~csum;

    sum += delta;
    while ((sum >> 16) != 0u) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return (uint16_t)~sum;
}

int arktcp_nat_translate(arktcp_pbuf_t *p, uint8_t *hdr, uint16_t ihl,
                         arktcp_ip4_addr_t *src, arktcp_ip4_addr_t *dst,
                         uint16_t flags_off)
{
    nat_entry_t *e;
    uint32_t old_addr;
    uint32_t new_addr;
    uint16_t total;
    uint16_t off;
    uint16_t csum;
    uint8_t proto;
    uint8_t buf[2];
    int inbound;

    if (p == NULL || hdr == NULL || src == NULL || dst == NULL) {
        return 0;
    }
    e = nat_find_inside(src->addr);
    if (e != NULL) {
        inbound = 0;
    } else {
        e = nat_find_outside(dst->addr);
        if (e == NULL) {
            return 0;   /* 不做 NAT，按普通转发走 */
        }
        inbound = 1;
    }
    /* 非首片：没有传输层头部，无法修补校验和 */
    if ((flags_off & NAT_IP_OFF) != 0u) {
        g_nat_stats.dropped++;
        return -1;
    }
    proto = hdr[9];
    if (proto == ARKTCP_IP_PROTO_TCP) {
        off = 16u;
    } else if (proto == ARKTCP_IP_PROTO_UDP) {
        off = 6u;
    } else if (proto == ARKTCP_IP_PROTO_ICMP) {
        off = 0xFFFFu;
    } else {
        /* 其它协议可能内嵌地址（如 ICMP 差错体），不能安全改写 */
        g_nat_stats.dropped++;
        return -1;
    }

    if (inbound) {
        old_addr = dst->addr;
        new_addr = e->inside.addr;
    } else {
        old_addr = src->addr;
        new_addr = e->outside.addr;
    }

    if (off == 0xFFFFu) {
        uint8_t type = 0u;

        if (arktcp_pbuf_copy_partial(p, &type, 1,
                                     (uint16_t)(ihl + 0u)) != 1u) {
            g_nat_stats.dropped++;
            return -1;
        }
        if (type != 0u && type != 8u) {
            g_nat_stats.dropped++;   /* 只放行 echo request/reply */
            return -1;
        }
    } else {
        total = (uint16_t)(((uint16_t)hdr[2] << 8) | hdr[3]);
        if (total < (uint16_t)(ihl + off + 2u)) {
            g_nat_stats.dropped++;
            return -1;
        }
        if (arktcp_pbuf_copy_partial(p, buf, 2, (uint16_t)(ihl + off)) != 2u) {
            g_nat_stats.dropped++;
            return -1;
        }
        csum = (uint16_t)(((uint16_t)buf[0] << 8) | buf[1]);
        if (!(proto == ARKTCP_IP_PROTO_UDP && csum == 0u)) {
            csum = nat_csum_fix(csum, nat_addr_delta(old_addr, new_addr));
            if (proto == ARKTCP_IP_PROTO_UDP && csum == 0u) {
                csum = 0xFFFFu;   /* RFC 768：计算值为 0 时发 0xFFFF */
            }
            buf[0] = (uint8_t)(csum >> 8);
            buf[1] = (uint8_t)(csum & 0xFFu);
            if (arktcp_pbuf_copy_to(p, (uint16_t)(ihl + off), buf, 2) != 2u) {
                g_nat_stats.dropped++;
                return -1;
            }
        }
    }

    if (inbound) {
        dst->addr = new_addr;
        hdr[16] = (uint8_t)(new_addr >> 24);
        hdr[17] = (uint8_t)(new_addr >> 16);
        hdr[18] = (uint8_t)(new_addr >> 8);
        hdr[19] = (uint8_t)(new_addr & 0xFFu);
        g_nat_stats.in++;
    } else {
        src->addr = new_addr;
        hdr[12] = (uint8_t)(new_addr >> 24);
        hdr[13] = (uint8_t)(new_addr >> 16);
        hdr[14] = (uint8_t)(new_addr >> 8);
        hdr[15] = (uint8_t)(new_addr & 0xFFu);
        g_nat_stats.out++;
    }
    return 1;
}

#endif /* ARKTCP_CFG_NAT */

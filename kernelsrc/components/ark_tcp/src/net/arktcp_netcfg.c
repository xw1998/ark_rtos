/**
* @file arktcp_netcfg.c
* @brief 网卡配置序列化/恢复实现。
*/
#include "arktcp.h"
#include "arktcp_netcfg.h"
#include "arktcp_netif.h"

#include <string.h>

#if ARKTCP_CFG_NETCFG

static void put_le16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)((v >> 8) & 0xFFu);
    b[2] = (uint8_t)((v >> 16) & 0xFFu);
    b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint16_t get_le16(const uint8_t *b)
{
    return (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
}

static uint32_t get_le32(const uint8_t *b)
{
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

uint32_t arktcp_netcfg_crc32(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    uint32_t i;
    uint8_t k;

    for (i = 0u; i < len; i++) {
        crc ^= p[i];
        for (k = 0u; k < 8u; k++) {
            if (crc & 1u) {
                crc = (crc >> 1) ^ 0xEDB88320u;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

size_t arktcp_netcfg_max_size(void)
{
    return (size_t)ARKTCP_NETCFG_HDR_LEN +
           ((size_t)ARKTCP_CFG_NETCFG_ENTRIES * ARKTCP_NETCFG_ENTRY_LEN) +
           (size_t)ARKTCP_NETCFG_CRC_LEN;
}

arktcp_err_t arktcp_netcfg_save(void *buf, uint32_t cap, uint32_t *out_len)
{
    uint8_t *b = (uint8_t *)buf;
    arktcp_netif_t *n;
    uint32_t off = 0u;
    uint16_t count = 0u;
    uint16_t i;

    if (buf == NULL || out_len == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (cap < (uint32_t)arktcp_netcfg_max_size()) {
        return ARKTCP_ERR_MEM;
    }

    /* 先统计条目数（受配置上限约束） */
    for (n = arktcp_netif_list(); n != NULL && count < ARKTCP_CFG_NETCFG_ENTRIES;
         n = n->next) {
        count++;
    }

    put_le32(&b[0], ARKTCP_NETCFG_MAGIC);
    put_le16(&b[4], ARKTCP_NETCFG_VERSION);
    put_le16(&b[6], count);
    off = ARKTCP_NETCFG_HDR_LEN;

    i = 0u;
    for (n = arktcp_netif_list(); n != NULL && i < count; n = n->next, i++) {
        uint8_t *e = &b[off];
        uint8_t flags = 0u;
        uint8_t name_len;
        uint8_t j;

        if ((n->flags & ARKTCP_NETIF_FLAG_UP) != 0u) {
            flags |= ARKTCP_NETCFG_F_UP;
        }
        if ((n->flags & ARKTCP_NETIF_FLAG_DHCP) != 0u) {
            flags |= ARKTCP_NETCFG_F_DHCP;
        }
        if ((n->flags & ARKTCP_NETIF_FLAG_LOOPBACK) != 0u) {
            flags |= ARKTCP_NETCFG_F_LOOPBACK;
        }
#if ARKTCP_CFG_ETH_VLAN
        put_le16(&e[4], n->vlan_id);
        e[3] = n->vlan_prio;
#else
        put_le16(&e[4], 0u);
        e[3] = 0u;
#endif
        e[0] = n->hwaddr_len;
        name_len = 0u;
        while (name_len + 1u < (uint8_t)ARKTCP_CFG_NETIF_NAME_MAX &&
               n->name[name_len] != '\0') {
            name_len++;
        }
        e[1] = name_len;
        e[2] = flags;
        put_le16(&e[6], n->mtu);
        /* e[8..15] hwaddr */
        for (j = 0u; j < ARKTCP_HWADDR_MAX_LEN; j++) {
            e[8u + j] = (j < n->hwaddr_len) ? n->hwaddr[j] : 0u;
        }
        put_le32(&e[16], n->ip.addr);
        put_le32(&e[20], n->netmask.addr);
        put_le32(&e[24], n->gw.addr);
        for (j = 0u; j < (uint8_t)ARKTCP_CFG_NETIF_NAME_MAX; j++) {
            e[28u + j] = (j < name_len) ? (uint8_t)n->name[j] : 0u;
        }
        off += ARKTCP_NETCFG_ENTRY_LEN;
    }

    {
        uint32_t crc = arktcp_netcfg_crc32(b, off);
        put_le32(&b[off], crc);
        off += ARKTCP_NETCFG_CRC_LEN;
    }
    *out_len = off;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_netcfg_load(const void *buf, uint32_t len)
{
    const uint8_t *b = (const uint8_t *)buf;
    uint16_t version;
    uint16_t count;
    uint16_t i;
    uint32_t off;
    uint32_t crc_calc;
    uint32_t crc_stored;
    arktcp_netif_t *n;

    if (buf == NULL || len < ARKTCP_NETCFG_HDR_LEN + ARKTCP_NETCFG_CRC_LEN) {
        return ARKTCP_ERR_VAL;
    }
    if (get_le32(&b[0]) != ARKTCP_NETCFG_MAGIC) {
        return ARKTCP_ERR_BUF;
    }
    version = get_le16(&b[4]);
    if (version != ARKTCP_NETCFG_VERSION) {
        return ARKTCP_ERR_BUF;
    }
    count = get_le16(&b[6]);
    off = ARKTCP_NETCFG_HDR_LEN + (uint32_t)count * ARKTCP_NETCFG_ENTRY_LEN;
    if (off + ARKTCP_NETCFG_CRC_LEN > len) {
        return ARKTCP_ERR_BUF;
    }
    crc_calc = arktcp_netcfg_crc32(b, off);
    crc_stored = get_le32(&b[off]);
    if (crc_calc != crc_stored) {
        return ARKTCP_ERR_BUF;
    }

    n = arktcp_netif_list();
    off = ARKTCP_NETCFG_HDR_LEN;
    for (i = 0u; i < count && n != NULL; i++, n = n->next) {
        const uint8_t *e = &b[off];
        uint8_t flags = e[2];
        uint8_t name_len = e[1];
        arktcp_ip4_addr_t ip;
        arktcp_ip4_addr_t mask;
        arktcp_ip4_addr_t gw;
        uint16_t mtu;

        ip.addr = get_le32(&e[16]);
        mask.addr = get_le32(&e[20]);
        gw.addr = get_le32(&e[24]);
        mtu = get_le16(&e[6]);

        /* MAC 一致性校验：硬件地址以驱动为准，不一致则跳过该条 */
        if (e[0] != n->hwaddr_len) {
            off += ARKTCP_NETCFG_ENTRY_LEN;
            continue;
        }
        {
            uint8_t j;
            uint8_t match = 1u;
            for (j = 0u; j < n->hwaddr_len; j++) {
                if (e[8u + j] != n->hwaddr[j]) {
                    match = 0u;
                    break;
                }
            }
            if (!match) {
                off += ARKTCP_NETCFG_ENTRY_LEN;
                continue;
            }
        }

        arktcp_netif_set_addr(n, &ip, &mask, &gw);
        if (mtu != 0u) {
            (void)arktcp_netif_set_mtu(n, mtu);
        }
#if ARKTCP_CFG_ETH_VLAN
        (void)arktcp_netif_set_vlan(n, get_le16(&e[4]), e[3]);
#endif
        if (name_len > 0u && name_len < (uint8_t)ARKTCP_CFG_NETIF_NAME_MAX) {
            n->name[name_len] = '\0';
            {
                uint8_t j;
                for (j = 0u; j < name_len; j++) {
                    n->name[j] = (char)e[28u + j];
                }
            }
        }
        if ((flags & ARKTCP_NETCFG_F_DHCP) != 0u) {
            n->flags |= ARKTCP_NETIF_FLAG_DHCP;
        } else {
            n->flags &= (uint16_t)~ARKTCP_NETIF_FLAG_DHCP;
        }
        if ((flags & ARKTCP_NETCFG_F_UP) != 0u) {
            (void)arktcp_netif_set_up(n);
        } else {
            arktcp_netif_set_down(n);
        }
        off += ARKTCP_NETCFG_ENTRY_LEN;
    }
    return ARKTCP_ERR_OK;
}

#endif /* ARKTCP_CFG_NETCFG */

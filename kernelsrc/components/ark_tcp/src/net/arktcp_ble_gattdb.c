/**
* @file arktcp_ble_gattdb.c
* @brief GATT 数据库自动生成：由服务/特征描述表生成
*        「服务声明 0x2800 -> 特征声明 0x2803 -> 特征值 -> CCCD 0x2902」
*        四类属性，句柄从调用方给定基址连续分配。
*
* 设计要点：
*   - 全部存储由调用方提供（arktcp_ble_gattdb_store_t），无动态内存；
*   - 生成前一次性核对属性表容量与句柄上界，失败时属性表保持不变；
*   - 只有 properties 含 NOTIFY/INDICATE 的特征才生成 CCCD。
*/
#include "arktcp_ble.h"

#if ARKTCP_CFG_BLE && ARKTCP_CFG_BLE_GATTDB

#include <string.h>

/** 写入 16 位小端。 */
static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

/** 按描述取 UUID 字节，返回长度（2 或 16）。 */
static uint16_t uuid_bytes(const uint8_t *uuid128, uint16_t uuid16,
                           uint8_t *out)
{
    if (uuid128 != NULL) {
        memcpy(out, uuid128, 16u);
        return 16u;
    }
    put_le16(out, uuid16);
    return 2u;
}

/** 该特征是否需要 CCCD。 */
static int char_needs_cccd(const arktcp_ble_gattdb_char_t *ch)
{
    return (ch->props &
            (uint8_t)(ARKTCP_BLE_PROP_NOTIFY | ARKTCP_BLE_PROP_INDICATE)) != 0u;
}

/** 统计一条服务描述将生成的属性数量。 */
static uint32_t svc_attr_count(const arktcp_ble_gattdb_service_t *svc)
{
    uint32_t n = 1u;
    uint8_t i;

    for (i = 0u; i < svc->char_count; i++) {
        n += 2u;
        if (char_needs_cccd(&svc->chars[i])) {
            n += 1u;
        }
    }
    return n;
}

arktcp_err_t arktcp_ble_gattdb_build(arktcp_ble_t *ble,
                                     arktcp_ble_gattdb_store_t *store,
                                     const arktcp_ble_gattdb_service_t *svcs,
                                     uint8_t svc_count, uint16_t first_handle,
                                     uint16_t *out_next_handle)
{
    uint32_t need = 0u;
    uint32_t chars = 0u;
    uint32_t cccds = 0u;
    uint16_t handle;
    uint16_t svc_idx = 0u;
    uint16_t char_idx = 0u;
    uint16_t cccd_idx = 0u;
    uint8_t si;

    if (ble == NULL || store == NULL ||
        (svcs == NULL && svc_count > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    if (svc_count > (uint8_t)ARKTCP_CFG_BLE_GATTDB_SVC_MAX) {
        return ARKTCP_ERR_FULL;
    }
    if (first_handle == 0u) {
        return ARKTCP_ERR_VAL;
    }

    for (si = 0u; si < svc_count; si++) {
        const arktcp_ble_gattdb_service_t *svc = &svcs[si];
        uint8_t ci;

        if (svc->uuid128 == NULL && svc->uuid16 == 0u) {
            return ARKTCP_ERR_VAL;
        }
        if (svc->chars == NULL && svc->char_count > 0u) {
            return ARKTCP_ERR_VAL;
        }
        for (ci = 0u; ci < svc->char_count; ci++) {
            const arktcp_ble_gattdb_char_t *ch = &svc->chars[ci];

            if (ch->uuid128 == NULL && ch->uuid16 == 0u) {
                return ARKTCP_ERR_VAL;
            }
            if (ch->value == NULL && ch->read == NULL && ch->write == NULL) {
                return ARKTCP_ERR_VAL;
            }
            if (ch->value != NULL && ch->value_len > ch->value_cap) {
                return ARKTCP_ERR_VAL;
            }
            if (ch->value_cap > (uint16_t)(ARKTCP_CFG_BLE_ACL_MAX - 3u)) {
                return ARKTCP_ERR_VAL;
            }
            chars++;
            if (char_needs_cccd(ch)) {
                cccds++;
            }
        }
        need += svc_attr_count(svc);
    }

    if (store->char_used + chars >
        (uint32_t)ARKTCP_CFG_BLE_GATTDB_CHAR_MAX) {
        return ARKTCP_ERR_FULL;
    }
    if (store->cccd_used + cccds >
        (uint32_t)ARKTCP_CFG_BLE_GATTDB_CHAR_MAX) {
        return ARKTCP_ERR_FULL;
    }
    if ((uint32_t)ble->attr_count + need >
        (uint32_t)ARKTCP_CFG_BLE_ATTR_MAX) {
        return ARKTCP_ERR_FULL;
    }
    if ((uint32_t)first_handle + need - 1u > 0xFFFFu) {
        return ARKTCP_ERR_FULL;
    }

    handle = first_handle;
    for (si = 0u; si < svc_count; si++) {
        const arktcp_ble_gattdb_service_t *svc = &svcs[si];
        arktcp_ble_attr_t a;
        uint8_t *decl;
        uint16_t ulen;
        uint8_t ci;
        int rc;

        /* 服务声明 0x2800 */
        memset(&a, 0, sizeof(a));
        decl = store->svc_decl[svc_idx];
        svc_idx++;
        ulen = uuid_bytes(svc->uuid128, svc->uuid16, decl);
        a.handle = handle;
        a.uuid16 = ARKTCP_BLE_UUID_PRIMARY_SERVICE;
        a.perms = ARKTCP_BLE_PERM_READ;
        a.value = decl;
        a.value_len = ulen;
        a.value_cap = 16u;
        rc = arktcp_ble_attr_add(ble, &a);
        if (rc != 0) {
            return (arktcp_err_t)rc;
        }
        handle++;

        for (ci = 0u; ci < svc->char_count; ci++) {
            const arktcp_ble_gattdb_char_t *ch = &svc->chars[ci];
            uint16_t value_handle = (uint16_t)(handle + 1u);

            /* 特征声明 0x2803：[props][value_handle][uuid] */
            memset(&a, 0, sizeof(a));
            decl = store->char_decl[char_idx];
            char_idx++;
            decl[0] = ch->props;
            put_le16(decl + 1, value_handle);
            ulen = uuid_bytes(ch->uuid128, ch->uuid16, decl + 3);
            a.handle = handle;
            a.uuid16 = ARKTCP_BLE_UUID_CHARACTERISTIC;
            a.perms = ARKTCP_BLE_PERM_READ;
            a.value = decl;
            a.value_len = (uint16_t)(3u + ulen);
            a.value_cap = 19u;
            rc = arktcp_ble_attr_add(ble, &a);
            if (rc != 0) {
                return (arktcp_err_t)rc;
            }
            handle++;

            /* 特征值 */
            memset(&a, 0, sizeof(a));
            a.handle = handle;
            a.uuid16 = ch->uuid16;
            a.uuid128 = ch->uuid128;
            a.perms = ch->perms;
            a.value = ch->value;
            a.value_len = ch->value_len;
            a.value_cap = ch->value_cap;
            a.read = ch->read;
            a.write = ch->write;
            a.arg = ch->arg;
            rc = arktcp_ble_attr_add(ble, &a);
            if (rc != 0) {
                return (arktcp_err_t)rc;
            }
            handle++;

            /* CCCD 0x2902 */
            if (char_needs_cccd(ch)) {
                memset(&a, 0, sizeof(a));
                decl = store->cccd[cccd_idx];
                cccd_idx++;
                decl[0] = 0u;
                decl[1] = 0u;
                a.handle = handle;
                a.uuid16 = ARKTCP_BLE_UUID_CCCD;
                a.perms = (uint8_t)(ARKTCP_BLE_PERM_READ |
                                    ARKTCP_BLE_PERM_WRITE);
                a.value = decl;
                a.value_len = 2u;
                a.value_cap = 2u;
                rc = arktcp_ble_attr_add(ble, &a);
                if (rc != 0) {
                    return (arktcp_err_t)rc;
                }
                handle++;
            }
        }
    }

    store->char_used = (uint16_t)(store->char_used + chars);
    store->cccd_used = (uint16_t)(store->cccd_used + cccds);
    if (out_next_handle != NULL) {
        *out_next_handle = handle;
    }
    return ARKTCP_ERR_OK;
}

uint16_t arktcp_ble_gattdb_cccd(const arktcp_ble_t *ble,
                               uint16_t value_handle)
{
    uint16_t i;

    if (ble == NULL || value_handle == 0u || value_handle == 0xFFFFu) {
        return 0u;
    }
    for (i = 0u; i < ble->attr_count; i++) {
        if (ble->attrs[i].handle == (uint16_t)(value_handle + 1u) &&
            ble->attrs[i].uuid16 == (uint16_t)ARKTCP_BLE_UUID_CCCD) {
            return ble->attrs[i].handle;
        }
    }
    return 0u;
}

#else

typedef int arktcp_ble_gattdb_unused_t;

#endif

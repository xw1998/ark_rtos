/**
* @file arktcp_wifi11.c
* @brief IEEE 802.11n/ac 帧层实现：HT/VHT 元素、QoS 数据帧、
*        A-MSDU / A-MPDU 聚合与 Block Ack。
*
* 约束：只用调用方提供的缓冲，不 malloc、不做浮点、不创建任务。
*/
#include "arktcp_priv.h"
#include "arktcp_wifi11.h"
#include "arktcp_wifi.h"

#include <string.h>

#if ARKTCP_CFG_WIFI && ARKTCP_CFG_WIFI_11N

/* ---------------------------------------------------------------- */
/* 字节序小工具                                                      */
/* ---------------------------------------------------------------- */

static void w11_put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t w11_get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void w11_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t w11_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void w11_put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static uint16_t w11_get_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

/* ---------------------------------------------------------------- */
/* HT / VHT 元素                                                     */
/* ---------------------------------------------------------------- */

int arktcp_wifi11_build_ht_cap(uint8_t *out, uint16_t cap,
                               const arktcp_wifi11_ht_cap_t *ht)
{
    if (out == NULL || ht == NULL ||
        cap < (uint16_t)(2u + ARKTCP_WIFI11_HT_CAP_LEN)) {
        return -1;
    }
    out[0] = (uint8_t)ARKTCP_WIFI11_IE_HT_CAP;
    out[1] = (uint8_t)ARKTCP_WIFI11_HT_CAP_LEN;
    w11_put_le16(out + 2, ht->cap_info);
    out[4] = ht->ampdu_params;
    memcpy(out + 5, ht->mcs, 16u);
    w11_put_le16(out + 21, ht->ext_cap);
    w11_put_le32(out + 23, ht->txbf_cap);
    out[27] = ht->asel;
    return (int)(2u + ARKTCP_WIFI11_HT_CAP_LEN);
}

arktcp_err_t arktcp_wifi11_parse_ht_cap(const uint8_t *ie, uint16_t len,
                                        arktcp_wifi11_ht_cap_t *out)
{
    if (ie == NULL || out == NULL || len < ARKTCP_WIFI11_HT_CAP_LEN) {
        return ARKTCP_ERR_VAL;
    }
    out->cap_info = w11_get_le16(ie);
    out->ampdu_params = ie[2];
    memcpy(out->mcs, ie + 3, 16u);
    out->ext_cap = w11_get_le16(ie + 19);
    out->txbf_cap = w11_get_le32(ie + 21);
    out->asel = ie[25];
    return ARKTCP_ERR_OK;
}

int arktcp_wifi11_build_vht_cap(uint8_t *out, uint16_t cap,
                                const arktcp_wifi11_vht_cap_t *vht)
{
    if (out == NULL || vht == NULL ||
        cap < (uint16_t)(2u + ARKTCP_WIFI11_VHT_CAP_LEN)) {
        return -1;
    }
    out[0] = (uint8_t)ARKTCP_WIFI11_IE_VHT_CAP;
    out[1] = (uint8_t)ARKTCP_WIFI11_VHT_CAP_LEN;
    w11_put_le32(out + 2, vht->cap_info);
    w11_put_le16(out + 6, vht->rx_mcs_map);
    w11_put_le16(out + 8, vht->rx_highest);
    w11_put_le16(out + 10, vht->tx_mcs_map);
    w11_put_le16(out + 12, vht->tx_highest);
    return (int)(2u + ARKTCP_WIFI11_VHT_CAP_LEN);
}

arktcp_err_t arktcp_wifi11_parse_vht_cap(const uint8_t *ie, uint16_t len,
                                         arktcp_wifi11_vht_cap_t *out)
{
    if (ie == NULL || out == NULL || len < ARKTCP_WIFI11_VHT_CAP_LEN) {
        return ARKTCP_ERR_VAL;
    }
    out->cap_info = w11_get_le32(ie);
    out->rx_mcs_map = w11_get_le16(ie + 4);
    out->rx_highest = w11_get_le16(ie + 6);
    out->tx_mcs_map = w11_get_le16(ie + 8);
    out->tx_highest = w11_get_le16(ie + 10);
    return ARKTCP_ERR_OK;
}

/** MCS 位掩码里最高的可用 MCS 索引（0..76），无则 0xFF。 */
static uint8_t w11_ht_highest_mcs(const uint8_t mcs[16])
{
    int i;
    int bit;

    for (i = 76; i >= 0; i--) {
        bit = (mcs[i >> 3] >> (i & 7)) & 1;
        if (bit != 0) {
            return (uint8_t)i;
        }
    }
    return 0xFFu;
}

/** VHT MCS/NSS 映射里最低公共 NSS（每档 2 位，3 = 不支持）。 */
static uint8_t w11_vht_lowest_nss(uint16_t rx_map, uint16_t tx_map)
{
    uint8_t nss;

    for (nss = 1u; nss <= 8u; nss++) {
        uint8_t rx_v = (uint8_t)((rx_map >> (2u * (nss - 1u))) & 0x03u);
        uint8_t tx_v = (uint8_t)((tx_map >> (2u * (nss - 1u))) & 0x03u);

        if (rx_v == ARKTCP_WIFI11_VHT_NSS_UNSUP ||
            tx_v == ARKTCP_WIFI11_VHT_NSS_UNSUP) {
            /* 该 NSS 双方不都支持：最低公共 NSS 是 nss-1 */
            return (uint8_t)(nss - 1u);
        }
    }
    return 8u;
}

arktcp_err_t arktcp_wifi11_summarize(const arktcp_wifi11_ht_cap_t *ht,
                                     const arktcp_wifi11_vht_cap_t *vht,
                                     arktcp_wifi11_info_t *out)
{
    if (out == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(out, 0, sizeof(*out));
    if (ht == NULL) {
        return ARKTCP_ERR_OK;
    }
    out->present = 1u;
    out->channel_width = ((ht->cap_info & ARKTCP_WIFI11_HT_40MHZ) != 0u) ? 1u : 0u;
    out->sgi = (((ht->cap_info & ARKTCP_WIFI11_HT_SGI20) != 0u) ||
                ((ht->cap_info & ARKTCP_WIFI11_HT_SGI40) != 0u)) ? 1u : 0u;
    out->ampdu = (uint8_t)(ht->ampdu_params & ARKTCP_WIFI11_AMPDU_EXP_MASK);
    out->max_amsdu =
        ((ht->cap_info & ARKTCP_WIFI11_HT_MAX_AMSDU) != 0u) ? 1u : 0u;
    out->ht_mcs = w11_ht_highest_mcs(ht->mcs);
    if (vht != NULL) {
        uint8_t width = (uint8_t)((vht->cap_info &
                                   ARKTCP_WIFI11_VHT_WIDTH_MASK) >>
                                  ARKTCP_WIFI11_VHT_WIDTH_SHIFT);

        out->vht = 1u;
        out->vht_width = width;
        out->channel_width = (uint8_t)((width == 0u) ? 2u : 3u);
        if ((vht->cap_info & ARKTCP_WIFI11_VHT_SGI80) != 0u) {
            out->sgi = 1u;
        }
        out->nss = w11_vht_lowest_nss(vht->rx_mcs_map, vht->tx_mcs_map);
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_wifi11_parse_bss_ies(const uint8_t *frame, uint16_t len,
                                         arktcp_wifi11_info_t *out)
{
    uint16_t off;
    arktcp_wifi11_ht_cap_t ht;
    arktcp_wifi11_vht_cap_t vht;
    uint8_t have_ht = 0u;
    uint8_t have_vht = 0u;
    uint8_t vht_width = 0u;

    if (frame == NULL || out == NULL) {
        return ARKTCP_ERR_VAL;
    }
    /* 24 字节管理头 + 12 字节时间戳/间隔/能力（Beacon / Probe Response） */
    if (len < 36u) {
        return ARKTCP_ERR_VAL;
    }
    memset(&ht, 0, sizeof(ht));
    memset(&vht, 0, sizeof(vht));
    off = 36u;
    while ((uint16_t)(off + 2u) <= len) {
        uint8_t id = frame[off];
        uint8_t elen = frame[off + 1u];

        if ((uint16_t)(off + 2u + elen) > len) {
            return ARKTCP_ERR_VAL;
        }
        if (id == ARKTCP_WIFI11_IE_HT_CAP && elen >= ARKTCP_WIFI11_HT_CAP_LEN) {
            if (arktcp_wifi11_parse_ht_cap(frame + off + 2u, elen, &ht) !=
                ARKTCP_ERR_OK) {
                return ARKTCP_ERR_VAL;
            }
            have_ht = 1u;
        } else if (id == ARKTCP_WIFI11_IE_VHT_CAP &&
                   elen >= ARKTCP_WIFI11_VHT_CAP_LEN) {
            if (arktcp_wifi11_parse_vht_cap(frame + off + 2u, elen, &vht) !=
                ARKTCP_ERR_OK) {
                return ARKTCP_ERR_VAL;
            }
            have_vht = 1u;
        } else if (id == ARKTCP_WIFI11_IE_VHT_OP &&
                   elen >= ARKTCP_WIFI11_VHT_OP_LEN) {
            vht_width = (uint8_t)(frame[off + 2u] & 0x03u);
        }
        off = (uint16_t)(off + 2u + elen);
    }
    if (have_vht != 0u) {
        /* VHT Operation 的宽度（0=80/1=160/2=80+80）以操作为准 */
        vht.cap_info = (vht.cap_info & ~ARKTCP_WIFI11_VHT_WIDTH_MASK) |
                       ((uint32_t)(vht_width & 0x03u)
                        << ARKTCP_WIFI11_VHT_WIDTH_SHIFT);
    }
    return arktcp_wifi11_summarize(have_ht ? &ht : NULL,
                                   have_vht ? &vht : NULL, out);
}

/* ---------------------------------------------------------------- */
/* QoS 数据帧                                                        */
/* ---------------------------------------------------------------- */

uint8_t arktcp_wifi11_is_qos_data(const uint8_t *frame, uint16_t len)
{
    if (frame == NULL || len < 26u) {
        return 0u;
    }
    if (((frame[0] >> 2) & 0x03u) != 0x02u) {   /* type = Data */
        return 0u;
    }
    return (uint8_t)(((frame[0] & 0xF0u) == ARKTCP_WIFI11_ST_QOS_DATA) ? 1u : 0u);
}

int arktcp_wifi11_build_qos_data(uint8_t *out, uint16_t cap,
                                 const uint8_t ra[6], const uint8_t ta[6],
                                 const uint8_t da[6], uint8_t to_ds,
                                 uint8_t tid, uint8_t ack_policy,
                                 uint8_t amsdu_present,
                                 const uint8_t ht_ctrl[4],
                                 const uint8_t *body, uint16_t body_len)
{
    uint16_t hdr = (uint16_t)(26u + ((ht_ctrl != NULL) ? 4u : 0u));
    uint16_t qc;

    if (out == NULL || ra == NULL || ta == NULL || da == NULL) {
        return -1;
    }
    if (body_len != 0u && body == NULL) {
        return -1;
    }
    if ((uint32_t)hdr + (uint32_t)body_len > (uint32_t)cap) {
        return -1;
    }
    out[0] = (uint8_t)(ARKTCP_WIFI11_ST_QOS_DATA | (2u << 2));
    out[1] = (uint8_t)((to_ds != 0u ? 0x01u : 0x00u) |
                       (ht_ctrl != NULL ? 0x80u : 0x00u));
    w11_put_le16(out + 2, 0u);
    memcpy(out + 4, ra, 6u);
    memcpy(out + 10, ta, 6u);
    memcpy(out + 16, da, 6u);
    w11_put_le16(out + 22, 0u);
    qc = (uint16_t)((uint16_t)(tid & 0x0Fu) |
                    ((uint16_t)(ack_policy & 0x03u) << 5) |
                    (amsdu_present != 0u ? 0x0080u : 0x0000u));
    w11_put_le16(out + 24, qc);
    if (ht_ctrl != NULL) {
        memcpy(out + 26, ht_ctrl, 4u);
    }
    if (body_len != 0u) {
        memcpy(out + hdr, body, body_len);
    }
    return (int)((uint32_t)hdr + (uint32_t)body_len);
}

arktcp_err_t arktcp_wifi11_parse_qos_data(const uint8_t *frame, uint16_t len,
                                          uint8_t *tid, uint8_t *ack_policy,
                                          uint8_t *amsdu_present,
                                          uint8_t *to_ds,
                                          const uint8_t **body,
                                          uint16_t *body_len)
{
    uint16_t qc;
    uint16_t hdr;

    if (arktcp_wifi11_is_qos_data(frame, len) == 0u) {
        return ARKTCP_ERR_VAL;
    }
    hdr = (uint16_t)(26u + (((frame[1] & 0x80u) != 0u) ? 4u : 0u));
    if (len < hdr) {
        return ARKTCP_ERR_VAL;
    }
    qc = w11_get_le16(frame + 24);
    if (tid != NULL) {
        *tid = (uint8_t)(qc & 0x0Fu);
    }
    if (ack_policy != NULL) {
        *ack_policy = (uint8_t)((qc >> 5) & 0x03u);
    }
    if (amsdu_present != NULL) {
        *amsdu_present = (uint8_t)((qc >> 7) & 0x01u);
    }
    if (to_ds != NULL) {
        *to_ds = (uint8_t)(frame[1] & 0x01u);
    }
    if (body != NULL) {
        *body = frame + hdr;
    }
    if (body_len != NULL) {
        *body_len = (uint16_t)(len - hdr);
    }
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* A-MSDU                                                            */
/* ---------------------------------------------------------------- */

int arktcp_wifi11_build_amsdu(uint8_t *out, uint16_t cap,
                              const arktcp_wifi11_msdu_t *subs, uint8_t n)
{
    uint16_t off = 0u;
    uint8_t i;

    if (out == NULL || (subs == NULL && n != 0u)) {
        return -1;
    }
    for (i = 0u; i < n; i++) {
        uint16_t pad;
        uint16_t need;

        if (subs[i].dst == NULL || subs[i].src == NULL ||
            (subs[i].data == NULL && subs[i].len != 0u) ||
            subs[i].len == 0u) {
            return -1;
        }
        need = (uint16_t)(14u + subs[i].len);
        if ((uint32_t)off + (uint32_t)need > (uint32_t)cap) {
            return -1;
        }
        memcpy(out + off, subs[i].dst, 6u);
        memcpy(out + off + 6, subs[i].src, 6u);
        w11_put_be16(out + off + 12, subs[i].len);
        memcpy(out + off + 14, subs[i].data, subs[i].len);
        off = (uint16_t)(off + need);
        pad = (uint16_t)((4u - (need & 3u)) & 3u);
        if (pad != 0u) {
            if ((uint32_t)off + (uint32_t)pad > (uint32_t)cap) {
                return -1;
            }
            memset(out + off, 0, pad);
            off = (uint16_t)(off + pad);
        }
    }
    return (int)off;
}

arktcp_err_t arktcp_wifi11_amsdu_begin(arktcp_wifi11_amsdu_iter_t *it,
                                       const uint8_t *buf, uint16_t len)
{
    if (it == NULL || buf == NULL || len < 14u) {
        return ARKTCP_ERR_VAL;
    }
    it->buf = buf;
    it->off = 0u;
    it->len = len;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_wifi11_amsdu_next(arktcp_wifi11_amsdu_iter_t *it,
                                      const uint8_t **dst,
                                      const uint8_t **src,
                                      const uint8_t **data,
                                      uint16_t *dlen)
{
    uint16_t sub_len;
    uint16_t pad;

    if (it == NULL || it->buf == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if ((uint16_t)(it->off + 14u) > it->len) {
        return (it->off >= it->len) ? ARKTCP_ERR_NOTFOUND : ARKTCP_ERR_VAL;
    }
    sub_len = w11_get_be16(it->buf + it->off + 12);
    if (sub_len == 0u || (uint32_t)it->off + 14u + sub_len > it->len) {
        return ARKTCP_ERR_VAL;
    }
    if (dst != NULL) {
        *dst = it->buf + it->off;
    }
    if (src != NULL) {
        *src = it->buf + it->off + 6;
    }
    if (data != NULL) {
        *data = it->buf + it->off + 14;
    }
    if (dlen != NULL) {
        *dlen = sub_len;
    }
    pad = (uint16_t)((4u - ((14u + sub_len) & 3u)) & 3u);
    it->off = (uint16_t)(it->off + 14u + sub_len + pad);
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* A-MPDU                                                            */
/* ---------------------------------------------------------------- */

uint8_t arktcp_wifi11_delim_crc(uint16_t mpdu_len)
{
    /* CRC-8：多项式 0x07、初值 0xFF，覆盖 16 位
     * 「MPDU Length(14) + 保留(2)」字段（msb 先出）。 */
    uint16_t pattern = (uint16_t)(mpdu_len & ARKTCP_WIFI11_MPDU_MAX);
    uint8_t crc = 0xFFu;
    int i;

    for (i = 15; i >= 0; i--) {
        uint8_t bit = (uint8_t)((pattern >> i) & 1u);

        if (((crc >> 7) & 1u) != bit) {
            crc = (uint8_t)((uint8_t)(crc << 1) ^ 0x07u);
        } else {
            crc = (uint8_t)(crc << 1);
        }
    }
    return crc;
}

int arktcp_wifi11_build_ampdu(uint8_t *out, uint16_t cap,
                              const uint8_t *const *mpdus,
                              const uint16_t *lens, uint8_t n)
{
    uint16_t off = 0u;
    uint8_t i;

    if (out == NULL || (n != 0u && (mpdus == NULL || lens == NULL))) {
        return -1;
    }
    for (i = 0u; i < n; i++) {
        uint16_t mlen = lens[i];
        uint16_t pad;
        uint32_t delim;

        if (mpdus[i] == NULL || mlen == 0u || mlen > ARKTCP_WIFI11_MPDU_MAX) {
            return -1;
        }
        if ((uint32_t)off + 4u + (uint32_t)mlen + 3u > (uint32_t)cap) {
            return -1;
        }
        delim = (uint32_t)mlen |
                ((uint32_t)arktcp_wifi11_delim_crc(mlen) << 14) |
                ((uint32_t)ARKTCP_WIFI11_DELIM_SIG << 22);
        w11_put_le32(out + off, delim);
        memcpy(out + off + 4u, mpdus[i], mlen);
        off = (uint16_t)(off + 4u + mlen);
        pad = (uint16_t)((4u - (mlen & 3u)) & 3u);
        if (pad != 0u) {
            memset(out + off, 0, pad);
            off = (uint16_t)(off + pad);
        }
    }
    return (int)off;
}

arktcp_err_t arktcp_wifi11_ampdu_begin(arktcp_wifi11_ampdu_iter_t *it,
                                       const uint8_t *buf, uint16_t len)
{
    if (it == NULL || buf == NULL || len < 4u) {
        return ARKTCP_ERR_VAL;
    }
    it->buf = buf;
    it->off = 0u;
    it->len = len;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_wifi11_ampdu_next(arktcp_wifi11_ampdu_iter_t *it,
                                      const uint8_t **mpdu,
                                      uint16_t *mlen)
{
    uint32_t delim;
    uint16_t len;
    uint8_t crc;
    uint16_t pad;

    if (it == NULL || it->buf == NULL) {
        return ARKTCP_ERR_VAL;
    }
    while ((uint16_t)(it->off + 4u) <= it->len) {
        delim = w11_get_le32(it->buf + it->off);
        if (((delim >> 22) & 0xFFu) != ARKTCP_WIFI11_DELIM_SIG) {
            return ARKTCP_ERR_VAL;
        }
        len = (uint16_t)(delim & ARKTCP_WIFI11_MPDU_MAX);
        crc = (uint8_t)((delim >> 14) & 0xFFu);
        if (crc != arktcp_wifi11_delim_crc(len)) {
            return ARKTCP_ERR_VAL;
        }
        if (len == 0u) {
            /* 零长度分隔符：A-MPDU 的 EOF 标记，结束遍历 */
            return ARKTCP_ERR_NOTFOUND;
        }
        if ((uint32_t)it->off + 4u + (uint32_t)len > it->len) {
            return ARKTCP_ERR_VAL;
        }
        if (mpdu != NULL) {
            *mpdu = it->buf + it->off + 4u;
        }
        if (mlen != NULL) {
            *mlen = len;
        }
        pad = (uint16_t)((4u - (len & 3u)) & 3u);
        it->off = (uint16_t)(it->off + 4u + len + pad);
        return ARKTCP_ERR_OK;
    }
    return (it->off >= it->len) ? ARKTCP_ERR_NOTFOUND : ARKTCP_ERR_VAL;
}

/* ---------------------------------------------------------------- */
/* Block Ack                                                         */
/* ---------------------------------------------------------------- */

void arktcp_wifi11_ba_init(arktcp_wifi11_ba_t *ba, uint8_t tid,
                           uint16_t ssn, uint16_t win)
{
    if (ba == NULL) {
        return;
    }
    memset(ba, 0, sizeof(*ba));
    if (win == 0u) {
        win = 1u;
    }
    if (win > 64u) {
        win = 64u;
    }
    ba->tid = (uint8_t)(tid & 0x0Fu);
    ba->valid = 1u;
    ba->win = win;
    ba->ssn = (uint16_t)(ssn & 0x0FFFu);
}

/** 写 24 字节 Action 管理帧头（3 地址）。 */
static void w11_put_action_hdr(uint8_t *out, const uint8_t dst[6],
                               const uint8_t src[6], const uint8_t bssid[6])
{
    out[0] = 0xD0u;   /* type = Management(0)，subtype = Action(13) */
    out[1] = 0x00u;
    w11_put_le16(out + 2, 0u);
    memcpy(out + 4, dst, 6u);
    memcpy(out + 10, src, 6u);
    memcpy(out + 16, bssid, 6u);
    w11_put_le16(out + 22, 0u);
}

static uint16_t w11_ba_param(uint8_t tid, uint8_t amsdu, uint8_t policy)
{
    return (uint16_t)((uint16_t)(amsdu != 0u ? 0x0001u : 0x0000u) |
                      ((uint16_t)(policy & 0x03u) << 2) |
                      ((uint16_t)(tid & 0x0Fu) << 6));
}

int arktcp_wifi11_build_addba_req(uint8_t *out, uint16_t cap,
                                  const uint8_t dst[6], const uint8_t src[6],
                                  const uint8_t bssid[6], uint8_t dialog,
                                  uint8_t tid, uint16_t win, uint16_t ssn)
{
    (void)win;   /* ADDBA 请求里没有窗口字段，由发起方本地记录 */

    if (out == NULL || dst == NULL || src == NULL || bssid == NULL) {
        return -1;
    }
    if (cap < 24u + 9u) {
        return -1;
    }
    w11_put_action_hdr(out, dst, src, bssid);
    out[24] = (uint8_t)ARKTCP_WIFI11_ACTION_BA;
    out[25] = (uint8_t)ARKTCP_WIFI11_ADDBA_REQ;
    out[26] = dialog;
    w11_put_le16(out + 27, w11_ba_param(tid, 0u, 1u));  /* 立即 BA */
    w11_put_le16(out + 29, 0u);                        /* BA 超时：0 = 默认 */
    w11_put_le16(out + 31, (uint16_t)((ssn & 0x0FFFu) << 4));
    return 24 + 9;
}

int arktcp_wifi11_build_addba_resp(uint8_t *out, uint16_t cap,
                                   const uint8_t dst[6], const uint8_t src[6],
                                   const uint8_t bssid[6], uint8_t dialog,
                                   uint16_t status, uint8_t tid,
                                   uint16_t win, uint16_t ssn)
{
    (void)win;
    (void)ssn;

    if (out == NULL || dst == NULL || src == NULL || bssid == NULL) {
        return -1;
    }
    if (cap < 24u + 8u) {
        return -1;
    }
    w11_put_action_hdr(out, dst, src, bssid);
    out[24] = (uint8_t)ARKTCP_WIFI11_ACTION_BA;
    out[25] = (uint8_t)ARKTCP_WIFI11_ADDBA_RESP;
    out[26] = dialog;
    w11_put_le16(out + 27, status);
    w11_put_le16(out + 29, w11_ba_param(tid, 0u, 1u));
    w11_put_le16(out + 31, 0u);
    return 24 + 8;
}

int arktcp_wifi11_build_delba(uint8_t *out, uint16_t cap,
                              const uint8_t dst[6], const uint8_t src[6],
                              const uint8_t bssid[6], uint8_t initiator,
                              uint8_t tid, uint16_t reason)
{
    uint16_t param;

    if (out == NULL || dst == NULL || src == NULL || bssid == NULL) {
        return -1;
    }
    if (cap < 24u + 6u) {
        return -1;
    }
    w11_put_action_hdr(out, dst, src, bssid);
    out[24] = (uint8_t)ARKTCP_WIFI11_ACTION_BA;
    out[25] = (uint8_t)ARKTCP_WIFI11_DELBA;
    param = (uint16_t)(((uint16_t)(initiator != 0u ? 0x0800u : 0x0000u)) |
                       ((uint16_t)(tid & 0x0Fu) << 12));
    w11_put_le16(out + 26, param);
    w11_put_le16(out + 28, reason);
    return 24 + 6;
}

arktcp_err_t arktcp_wifi11_parse_ba_action(const uint8_t *frame,
                                           uint16_t len,
                                           arktcp_wifi11_ba_action_t *out)
{
    uint16_t param;

    if (frame == NULL || out == NULL || len < 24u + 3u) {
        return ARKTCP_ERR_VAL;
    }
    if (frame[0] != 0xD0u) {
        return ARKTCP_ERR_VAL;
    }
    if (frame[24] != (uint8_t)ARKTCP_WIFI11_ACTION_BA) {
        return ARKTCP_ERR_VAL;
    }
    memset(out, 0, sizeof(*out));
    out->category = frame[24];
    out->action = frame[25];
    out->dialog = frame[26];
    switch (out->action) {
    case ARKTCP_WIFI11_ADDBA_REQ:
        if (len < 24u + 9u) {
            return ARKTCP_ERR_VAL;
        }
        param = w11_get_le16(frame + 27);
        out->tid = (uint8_t)((param >> 6) & 0x0Fu);
        out->win = (uint16_t)((param & 0x0001u) != 0u ? 1u : 0u);
        out->ssn = (uint16_t)(w11_get_le16(frame + 31) >> 4);
        break;
    case ARKTCP_WIFI11_ADDBA_RESP:
        if (len < 24u + 8u) {
            return ARKTCP_ERR_VAL;
        }
        out->status = w11_get_le16(frame + 27);
        param = w11_get_le16(frame + 29);
        out->tid = (uint8_t)((param >> 6) & 0x0Fu);
        break;
    case ARKTCP_WIFI11_DELBA:
        if (len < 24u + 6u) {
            return ARKTCP_ERR_VAL;
        }
        param = w11_get_le16(frame + 26);
        out->initiator = (uint8_t)((param >> 11) & 0x01u);
        out->tid = (uint8_t)((param >> 12) & 0x0Fu);
        out->reason = w11_get_le16(frame + 28);
        break;
    default:
        return ARKTCP_ERR_VAL;
    }
    return ARKTCP_ERR_OK;
}

int arktcp_wifi11_build_ba(uint8_t *out, uint16_t cap, const uint8_t ra[6],
                           const uint8_t ta[6], uint8_t tid, uint16_t ssn,
                           const uint8_t bitmap[8])
{
    uint16_t ctrl;

    if (out == NULL || ra == NULL || ta == NULL || bitmap == NULL) {
        return -1;
    }
    if (cap < 16u + 2u + 2u + ARKTCP_WIFI11_BA_BITMAP_LEN) {
        return -1;
    }
    out[0] = (uint8_t)(ARKTCP_WIFI11_ST_BA | (1u << 2));  /* 控制帧 */
    out[1] = 0x00u;
    w11_put_le16(out + 2, 0u);
    memcpy(out + 4, ra, 6u);
    memcpy(out + 10, ta, 6u);
    ctrl = (uint16_t)(0x0004u |                       /* 压缩位图 */
                      ((uint16_t)(tid & 0x0Fu) << 12));
    w11_put_le16(out + 16, ctrl);
    w11_put_le16(out + 18, (uint16_t)((ssn & 0x0FFFu) << 4));
    memcpy(out + 20, bitmap, ARKTCP_WIFI11_BA_BITMAP_LEN);
    return 16 + 2 + 2 + ARKTCP_WIFI11_BA_BITMAP_LEN;
}

arktcp_err_t arktcp_wifi11_parse_ba(const uint8_t *frame, uint16_t len,
                                    uint8_t *tid, uint16_t *ssn,
                                    uint8_t bitmap[8])
{
    uint16_t ctrl;

    if (frame == NULL || len < 16u + 2u + 2u + ARKTCP_WIFI11_BA_BITMAP_LEN) {
        return ARKTCP_ERR_VAL;
    }
    if (((frame[0] >> 2) & 0x03u) != 0x01u ||     /* type = Control */
        ((frame[0] & 0xF0u) != ARKTCP_WIFI11_ST_BA)) {
        return ARKTCP_ERR_VAL;
    }
    ctrl = w11_get_le16(frame + 16);
    if ((ctrl & 0x0004u) == 0u) {                 /* 只支持压缩位图 */
        return ARKTCP_ERR_VAL;
    }
    if (tid != NULL) {
        *tid = (uint8_t)((ctrl >> 12) & 0x0Fu);
    }
    if (ssn != NULL) {
        *ssn = (uint16_t)(w11_get_le16(frame + 18) >> 4);
    }
    if (bitmap != NULL) {
        memcpy(bitmap, frame + 20, ARKTCP_WIFI11_BA_BITMAP_LEN);
    }
    return ARKTCP_ERR_OK;
}

uint8_t arktcp_wifi11_ba_apply(arktcp_wifi11_ba_t *ba, uint16_t ssn,
                               uint32_t lo, uint32_t hi, uint16_t *lost,
                               uint8_t max_lost)
{
    uint64_t bitmap = (uint64_t)lo | ((uint64_t)hi << 32);
    uint16_t shift;
    uint16_t i;
    uint8_t n = 0u;
    uint16_t lead = 0u;

    if (ba == NULL || ba->valid == 0u) {
        return 0u;
    }
    ssn = (uint16_t)(ssn & 0x0FFFu);
    shift = (uint16_t)((ssn - ba->ssn) & 0x0FFFu);
    if (shift != 0u) {
        /* 位图起点与本地窗口不一致：按对端的 SSN 重新对齐 */
        ba->ssn = ssn;
    }
    ba->bitmap_lo = lo;
    ba->bitmap_hi = hi;
    for (i = 0u; i < ba->win && i < 64u; i++) {
        uint16_t sn = (uint16_t)((ba->ssn + i) & 0x0FFFu);

        if (((bitmap >> i) & 1u) == 0u) {
            if (lost != NULL && n < max_lost) {
                lost[n] = sn;
            }
            if (n < 255u) {
                n++;
            }
        }
    }
    /* 推进 SSN：前导已确认位 */
    while (lead < ba->win && lead < 64u &&
           ((bitmap >> lead) & 1u) != 0u) {
        lead++;
    }
    ba->ssn = (uint16_t)((ba->ssn + lead) & 0x0FFFu);
    return n;
}

/* ---------------------------------------------------------------- */
/* 与 STA 实例接线                                                   */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_wifi_set_qos(arktcp_wifi_t *w, uint8_t tid,
                                 uint8_t enable)
{
    if (w == NULL || tid > 15u) {
        return ARKTCP_ERR_VAL;
    }
    w->tid = tid;
    w->qos_enabled = (uint8_t)((enable != 0u) ? 1u : 0u);
    return ARKTCP_ERR_OK;
}

/** 把一个以太网帧封装成 QoS Data MPDU，写入 out（含 LLC/SNAP）。 */
static int w11_eth_to_qos_mpdu(const arktcp_wifi_t *w, arktcp_pbuf_t *p,
                               uint8_t *out, uint16_t cap)
{
    uint8_t snap[8];
    uint16_t plen;
    uint16_t off = 26u;
    uint16_t span;

    if (p == NULL || p->tot_len < 14u) {
        return -1;
    }
    plen = (uint16_t)(p->tot_len - 14u);
    span = (uint16_t)(8u + plen);
    if ((uint32_t)off + (uint32_t)span > (uint32_t)cap) {
        return -1;
    }
    out[0] = (uint8_t)(ARKTCP_WIFI11_ST_QOS_DATA | (2u << 2));
    out[1] = 0x01u;                     /* ToDS */
    w11_put_le16(out + 2, 0u);
    memcpy(out + 4, w->bssid, 6u);      /* addr1 = BSSID */
    memcpy(out + 10, w->own_mac, 6u);   /* addr2 = SA */
    memcpy(out + 16, p->payload, 6u);   /* addr3 = DA */
    w11_put_le16(out + 22, 0u);         /* seq（由硬件/驱动填充） */
    w11_put_le16(out + 24, (uint16_t)(w->tid & 0x0Fu));
    snap[0] = 0xAAu;
    snap[1] = 0xAAu;
    snap[2] = 0x03u;
    snap[3] = 0x00u;
    snap[4] = 0x00u;
    snap[5] = 0x00u;
    memcpy(snap + 6, p->payload + 12, 2u);
    memcpy(out + off, snap, 8u);
    off = (uint16_t)(off + 8u);
    if (arktcp_pbuf_copy_partial(p, out + off, plen, 14u) != plen) {
        return -1;
    }
    return (int)(off + plen);
}

arktcp_err_t arktcp_wifi11_linkoutput_ampdu(arktcp_wifi_t *w,
                                            arktcp_pbuf_t *const *ps,
                                            uint8_t n)
{
    uint16_t off = 0u;
    uint8_t i;

    if (w == NULL || ps == NULL || n == 0u ||
        n > (uint8_t)ARKTCP_CFG_WIFI_AMPDU_MAX) {
        return ARKTCP_ERR_VAL;
    }
    if (w->state != ARKTCP_WIFI_CONNECTED) {
        return ARKTCP_ERR_IF;
    }
    for (i = 0u; i < n; i++) {
        int mlen;
        uint16_t pad;
        uint32_t delim;

        if ((uint32_t)off + 4u > (uint32_t)ARKTCP_CFG_WIFI_AMPDU_BUF) {
            return ARKTCP_ERR_BUF;
        }
        mlen = w11_eth_to_qos_mpdu(w, ps[i], w->agg_buf + off + 4u,
                                   (uint16_t)(ARKTCP_CFG_WIFI_AMPDU_BUF - off - 4u));
        if (mlen <= 0) {
            w->stats.dropped++;
            return ARKTCP_ERR_VAL;
        }
        delim = (uint32_t)mlen |
                ((uint32_t)arktcp_wifi11_delim_crc((uint16_t)mlen) << 14) |
                ((uint32_t)ARKTCP_WIFI11_DELIM_SIG << 22);
        w11_put_le32(w->agg_buf + off, delim);
        off = (uint16_t)(off + 4u + (uint16_t)mlen);
        pad = (uint16_t)((4u - ((uint16_t)mlen & 3u)) & 3u);
        if (pad != 0u) {
            if ((uint32_t)off + pad > (uint32_t)ARKTCP_CFG_WIFI_AMPDU_BUF) {
                return ARKTCP_ERR_BUF;
            }
            memset(w->agg_buf + off, 0, pad);
            off = (uint16_t)(off + pad);
        }
        w->stats.data_tx++;
    }
    if (w->drv == NULL || w->drv->tx == NULL) {
        return ARKTCP_ERR_IF;
    }
    if (w->drv->tx(w->drv_arg, w->agg_buf, off) != ARKTCP_ERR_OK) {
        w->stats.dropped++;
        return ARKTCP_ERR_IF;
    }
    for (i = 0u; i < n; i++) {
        arktcp_pbuf_free(ps[i]);
    }
    return ARKTCP_ERR_OK;
}

#endif /* ARKTCP_CFG_WIFI && ARKTCP_CFG_WIFI_11N */

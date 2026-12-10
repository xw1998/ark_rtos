/**
* @file arktcp_ieee802154.c
* @brief IEEE 802.15.4 MAC 帧编解码实现。
*/
#include "arktcp.h"
#include "arktcp_ieee802154.h"

#if ARKTCP_CFG_IEEE802154

#include <string.h>

#define FCF_OFF     0u
#define SEQ_OFF     2u
#define ADDR_OFF    3u

static void put_le16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t get_le16(const uint8_t *b)
{
    return (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
}

static uint16_t make_fcf(const arktcp_ieee802154_build_t *h)
{
    uint16_t fcf = (uint16_t)(h->frame_type & 0x07u);

    if (h->security) {
        fcf |= 0x0008u;
    }
    if (h->frame_pending) {
        fcf |= 0x0010u;
    }
    if (h->ack_request) {
        fcf |= 0x0020u;
    }
    if (h->pan_compress) {
        fcf |= 0x0040u;
    }
    fcf |= (uint16_t)((h->dst_mode & 0x03u) << 10);
    fcf |= (uint16_t)((h->src_mode & 0x03u) << 14);
    /* frame version 0（802.15.4-2003 兼容），无安全头 */
    return fcf;
}

static int addr_len(uint8_t mode)
{
    if (mode == ARKTCP_IEEE802154_ADDR_SHORT) {
        return 2;
    }
    if (mode == ARKTCP_IEEE802154_ADDR_EXT) {
        return 8;
    }
    return 0;
}

int arktcp_ieee802154_build(uint8_t *out, uint16_t cap,
                            const arktcp_ieee802154_build_t *hdr,
                            const void *payload, uint16_t payload_len)
{
    uint16_t fcf;
    uint16_t off = 0u;
    int dl;
    int sl;

    if (out == NULL || hdr == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (hdr->security || hdr->frame_type > ARKTCP_IEEE802154_FCF_CMD) {
        return ARKTCP_ERR_VAL;      /* 不支持 MAC 安全头/信标帧 */
    }
    if (hdr->dst_mode == 1u || hdr->src_mode == 1u) {
        return ARKTCP_ERR_VAL;      /* 保留模式 */
    }
    dl = addr_len(hdr->dst_mode);
    sl = addr_len(hdr->src_mode);
    if (cap < (uint16_t)(3 + 2 + dl + (hdr->pan_compress ? 0 : 2) + sl +
                         payload_len + ARKTCP_IEEE802154_FCS_LEN)) {
        return ARKTCP_ERR_MEM;
    }
    if (payload_len > ARKTCP_IEEE802154_PSDU_MAX) {
        return ARKTCP_ERR_VAL;
    }

    fcf = make_fcf(hdr);
    put_le16(&out[off], fcf);
    off = (uint16_t)(off + 2u);
    out[off++] = hdr->seq;

    if (hdr->dst_mode != ARKTCP_IEEE802154_ADDR_NONE) {
        memcpy(&out[off], hdr->dst_pan, 2);
        off = (uint16_t)(off + 2u);
        if (dl == 2) {
            memcpy(&out[off], hdr->dst_short, 2);
        } else if (dl == 8) {
            memcpy(&out[off], hdr->dst_ext, 8);
        }
        off = (uint16_t)(off + (uint16_t)dl);
    }
    if (hdr->src_mode != ARKTCP_IEEE802154_ADDR_NONE) {
        if (!hdr->pan_compress) {
            memcpy(&out[off], hdr->src_pan, 2);
            off = (uint16_t)(off + 2u);
        }
        if (sl == 2) {
            memcpy(&out[off], hdr->src_short, 2);
        } else if (sl == 8) {
            memcpy(&out[off], hdr->src_ext, 8);
        }
        off = (uint16_t)(off + (uint16_t)sl);
    }
    if (payload_len > 0u && payload != NULL) {
        memcpy(&out[off], payload, payload_len);
        off = (uint16_t)(off + payload_len);
    }

    {
        uint16_t fcs = arktcp_ieee802154_fcs(out, off);
        put_le16(&out[off], fcs);
        off = (uint16_t)(off + 2u);
    }
    return (int)off;
}

int arktcp_ieee802154_parse(const uint8_t *frame, uint16_t len,
                            arktcp_ieee802154_hdr_t *hdr)
{
    uint16_t fcf;
    uint16_t off = SEQ_OFF;
    int dl;
    int sl;

    if (frame == NULL || hdr == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (len < 3u + ARKTCP_IEEE802154_FCS_LEN) {
        return ARKTCP_ERR_VAL;
    }
    memset(hdr, 0, sizeof(*hdr));
    fcf = get_le16(&frame[FCF_OFF]);
    hdr->frame_type = (uint8_t)(fcf & 0x07u);
    hdr->security = (fcf & 0x0008u) ? 1u : 0u;
    hdr->frame_pending = (fcf & 0x0010u) ? 1u : 0u;
    hdr->ack_request = (fcf & 0x0020u) ? 1u : 0u;
    hdr->pan_compress = (fcf & 0x0040u) ? 1u : 0u;
    hdr->dst_mode = (uint8_t)((fcf >> 10) & 0x03u);
    hdr->src_mode = (uint8_t)((fcf >> 14) & 0x03u);
    if (hdr->security || hdr->frame_type > ARKTCP_IEEE802154_FCF_CMD) {
        return ARKTCP_ERR_VAL;
    }
    if (hdr->dst_mode == 1u || hdr->src_mode == 1u) {
        return ARKTCP_ERR_VAL;
    }
    hdr->seq = frame[SEQ_OFF];
    off = ADDR_OFF;

    dl = addr_len(hdr->dst_mode);
    sl = addr_len(hdr->src_mode);
    if (len < (uint16_t)(off + 2 + dl + (hdr->pan_compress ? 0 : 2) + sl +
                         ARKTCP_IEEE802154_FCS_LEN)) {
        return ARKTCP_ERR_VAL;
    }

    if (hdr->dst_mode != ARKTCP_IEEE802154_ADDR_NONE) {
        memcpy(hdr->dst_pan, &frame[off], 2);
        off = (uint16_t)(off + 2u);
        if (dl == 2) {
            memcpy(hdr->dst_short, &frame[off], 2);
        } else if (dl == 8) {
            memcpy(hdr->dst_ext, &frame[off], 8);
        }
        off = (uint16_t)(off + (uint16_t)dl);
    }
    if (hdr->src_mode != ARKTCP_IEEE802154_ADDR_NONE) {
        if (hdr->pan_compress) {
            memcpy(hdr->src_pan, hdr->dst_pan, 2);
        } else {
            memcpy(hdr->src_pan, &frame[off], 2);
            off = (uint16_t)(off + 2u);
        }
        if (sl == 2) {
            memcpy(hdr->src_short, &frame[off], 2);
        } else if (sl == 8) {
            memcpy(hdr->src_ext, &frame[off], 8);
        }
        off = (uint16_t)(off + (uint16_t)sl);
    }
    return (int)off;
}

uint16_t arktcp_ieee802154_fcs(const void *data, uint16_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint16_t crc = 0xFFFFu;
    uint16_t i;

    if (p == NULL) {
        return 0xFFFFu;
    }
    for (i = 0u; i < len; i++) {
        uint8_t bit;
        crc ^= (uint16_t)((uint16_t)p[i] << 8);
        for (bit = 0u; bit < 8u; bit++) {
            if (crc & 0x8000u) {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

int arktcp_ieee802154_check_fcs(const uint8_t *frame, uint16_t len)
{
    uint16_t want;
    uint16_t got;

    if (frame == NULL || len < ARKTCP_IEEE802154_FCS_LEN) {
        return 0;
    }
    want = get_le16(&frame[len - 2u]);
    got = arktcp_ieee802154_fcs(frame, (uint16_t)(len - 2u));
    return want == got ? 1 : 0;
}

const uint8_t *arktcp_ieee802154_payload(const uint8_t *frame, uint16_t len,
                                         int hdr_len, uint16_t *out_len)
{
    if (frame == NULL || hdr_len < 0 ||
        (uint16_t)hdr_len + ARKTCP_IEEE802154_FCS_LEN > len) {
        if (out_len != NULL) {
            *out_len = 0u;
        }
        return NULL;
    }
    if (out_len != NULL) {
        *out_len = (uint16_t)(len - (uint16_t)hdr_len -
                              ARKTCP_IEEE802154_FCS_LEN);
    }
    return &frame[hdr_len];
}

int arktcp_ieee802154_is_broadcast(const arktcp_ieee802154_hdr_t *hdr)
{
    if (hdr == NULL || hdr->dst_mode != ARKTCP_IEEE802154_ADDR_SHORT) {
        return 0;
    }
    return get_le16(hdr->dst_short) == ARKTCP_IEEE802154_SHORT_BCAST ? 1 : 0;
}

#endif /* ARKTCP_CFG_IEEE802154 */

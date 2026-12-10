/**
* @file arktcp_lorawan.c
* @brief LoRaWAN 1.0.x Class A 实现：OTAA/ABP、数据帧编解码、MIC、
*        载荷加解密、RX1/RX2 收窗与确认重传。
*
* 设计要点：
*   - 上行帧构造后原样保存在 `txbuf`，重传直接重发同一份字节（FCnt 不变），
*     避免重算，也保证重传与首传逐字节一致；
*   - FCntUp 只在首传成功后自增；FCntDown 按 16 位回绕重建为 32 位；
*   - 收窗只做「时间窗」判断与驱动通知，实际的射频切换由驱动完成。
*/
#include "arktcp_priv.h"
#include "arktcp_lorawan.h"

#include <string.h>

#if ARKTCP_CFG_LORAWAN

#define LW_MHDR(mtype) ((uint8_t)((uint8_t)(mtype) << 5))

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static arktcp_err_t need_crypto(const arktcp_lorawan_crypto_t *cr)
{
    if (cr == NULL) {
        return ARKTCP_ERR_IF;
    }
    if (cr->encrypt == NULL || cr->cmac == NULL) {
        return ARKTCP_ERR_IF;
    }
    return ARKTCP_ERR_OK;
}

int arktcp_lorawan_build_join_request(uint8_t *out, uint16_t cap,
                                      const uint8_t app_eui[8],
                                      const uint8_t dev_eui[8],
                                      uint16_t dev_nonce)
{
    if (out == NULL || app_eui == NULL || dev_eui == NULL || cap < 23u) {
        return (int)ARKTCP_ERR_VAL;
    }
    out[0] = LW_MHDR(ARKTCP_LORAWAN_JOIN_REQUEST);
    memcpy(out + 1, app_eui, 8u);
    memcpy(out + 9, dev_eui, 8u);
    put_le16(out + 17, dev_nonce);
    memset(out + 19, 0, 4u);
    return 23;
}

arktcp_err_t arktcp_lorawan_join_mic(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t app_key[16],
    const uint8_t *frame, uint16_t len, uint8_t out[4])
{
    uint8_t mac[16];
    arktcp_err_t err;

    if (cr == NULL || cr->cmac == NULL || frame == NULL || out == NULL ||
        len < 19u) {
        return ARKTCP_ERR_VAL;
    }
    err = cr->cmac(arg, app_key, frame, 19u, mac);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    memcpy(out, mac, 4u);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lorawan_derive_keys(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t app_key[16],
    const uint8_t app_nonce[3], const uint8_t net_id[3], uint16_t dev_nonce,
    uint8_t nwk_skey[16], uint8_t app_skey[16])
{
    uint8_t buf[16];
    arktcp_err_t err;

    if (need_crypto(cr) != ARKTCP_ERR_OK || app_key == NULL ||
        app_nonce == NULL || net_id == NULL || nwk_skey == NULL ||
        app_skey == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(buf, 0, sizeof(buf));
    buf[0] = 0x01u;
    memcpy(buf + 1, app_nonce, 3u);
    memcpy(buf + 4, net_id, 3u);
    put_le16(buf + 7, dev_nonce);
    err = cr->encrypt(arg, app_key, buf, nwk_skey);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    buf[0] = 0x02u;
    return cr->encrypt(arg, app_key, buf, app_skey);
}

arktcp_err_t arktcp_lorawan_derive_keys_11(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t nwk_key[16],
    const uint8_t app_key[16], const uint8_t join_nonce[3],
    const uint8_t net_id[3], uint16_t dev_nonce, arktcp_lorawan_keys_t *out)
{
    uint8_t buf[16];
    arktcp_err_t err;

    if (need_crypto(cr) != ARKTCP_ERR_OK || nwk_key == NULL ||
        app_key == NULL || join_nonce == NULL || net_id == NULL ||
        out == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(buf, 0, sizeof(buf));
    memcpy(buf + 1, join_nonce, 3u);
    memcpy(buf + 4, net_id, 3u);
    put_le16(buf + 7, dev_nonce);
    buf[0] = 0x01u;
    err = cr->encrypt(arg, nwk_key, buf, out->fnwk_sint_key);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    buf[0] = 0x02u;
    err = cr->encrypt(arg, nwk_key, buf, out->snwk_sint_key);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    buf[0] = 0x03u;
    err = cr->encrypt(arg, nwk_key, buf, out->nwk_enc_key);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    buf[0] = 0x04u;
    return cr->encrypt(arg, app_key, buf, out->app_skey);
}

arktcp_err_t arktcp_lorawan_data_mic_11(
    const arktcp_lorawan_crypto_t *cr, void *arg,
    const uint8_t fnwk_sint_key[16], const uint8_t snwk_sint_key[16],
    uint8_t dir, const uint8_t dev_addr[4], uint32_t fcnt,
    uint16_t conf_fcnt, uint8_t tx_dr, const uint8_t *frame, uint16_t len,
    uint8_t out[4])
{
    uint8_t b[16];
    uint8_t mac_s[16];
    uint8_t mac_f[16];
    uint8_t buf[16 + 255];
    arktcp_err_t err;

    if (need_crypto(cr) != ARKTCP_ERR_OK || fnwk_sint_key == NULL ||
        snwk_sint_key == NULL || dev_addr == NULL || frame == NULL ||
        out == NULL || len > 255u) {
        return ARKTCP_ERR_VAL;
    }
    /* B0：FNwkSIntKey 覆盖的整帧 */
    memset(b, 0, sizeof(b));
    b[0] = 0x49u;
    b[5] = dir;
    memcpy(b + 6, dev_addr, 4u);
    put_le32(b + 10, fcnt);
    b[15] = (uint8_t)len;
    memcpy(buf, b, 16u);
    memcpy(buf + 16, frame, len);
    err = cr->cmac(arg, fnwk_sint_key, buf, (uint16_t)(16u + len), mac_s);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    /* B1：SNwkSIntKey 覆盖，带 ConfFCnt/TxDataRate/低 16 位 FCnt（大端） */
    memset(b, 0, sizeof(b));
    b[0] = 0x49u;
    b[1] = (uint8_t)((conf_fcnt >> 8) & 0xFFu);
    b[2] = (uint8_t)(conf_fcnt & 0xFFu);
    b[3] = tx_dr;
    b[6] = (uint8_t)((fcnt >> 8) & 0xFFu);
    b[7] = (uint8_t)(fcnt & 0xFFu);
    b[9] = (uint8_t)len;
    memcpy(buf, b, 16u);
    memcpy(buf + 16, frame, len);
    err = cr->cmac(arg, snwk_sint_key, buf, (uint16_t)(16u + len), mac_f);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    out[0] = mac_s[0];
    out[1] = mac_s[1];
    out[2] = mac_f[0];
    out[3] = mac_f[1];
    return ARKTCP_ERR_OK;
}

int arktcp_lorawan_build_rejoin(uint8_t *out, uint16_t cap, uint8_t type,
                                const uint8_t net_id[3],
                                const uint8_t join_eui[8],
                                const uint8_t dev_eui[8],
                                const uint8_t rj_count[2])
{
    uint16_t need;

    if (out == NULL || dev_eui == NULL || rj_count == NULL) {
        return (int)ARKTCP_ERR_VAL;
    }
    need = (type == 0u) ? 18u : 23u;
    if (cap < need) {
        return (int)ARKTCP_ERR_VAL;
    }
    out[0] = LW_MHDR(ARKTCP_LORAWAN_REJOIN_REQUEST);
    if (type == 0u) {
        if (net_id == NULL) {
            return (int)ARKTCP_ERR_VAL;
        }
        memcpy(out + 1, net_id, 3u);
        memcpy(out + 4, dev_eui, 8u);
        memcpy(out + 12, rj_count, 2u);
    } else if (type == 1u) {
        if (join_eui == NULL) {
            return (int)ARKTCP_ERR_VAL;
        }
        memcpy(out + 1, join_eui, 8u);
        memcpy(out + 9, dev_eui, 8u);
        memcpy(out + 17, rj_count, 2u);
    } else {
        return (int)ARKTCP_ERR_VAL;
    }
    memset(out + need - 4u, 0, 4u);
    return (int)need;
}

arktcp_err_t arktcp_lorawan_rejoin_mic(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t nwk_key[16],
    const uint8_t *frame, uint16_t len, uint8_t out[4])
{
    uint8_t mac[16];
    arktcp_err_t err;

    if (cr == NULL || cr->cmac == NULL || nwk_key == NULL || frame == NULL ||
        out == NULL || len < 6u) {
        return ARKTCP_ERR_VAL;
    }
    err = cr->cmac(arg, nwk_key, frame, (uint16_t)(len - 4u), mac);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    memcpy(out, mac, 4u);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lorawan_data_mic(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t nwk_skey[16],
    uint8_t dir, const uint8_t dev_addr[4], uint32_t fcnt,
    const uint8_t *frame, uint16_t len, uint8_t out[4])
{
    uint8_t b0[16];
    uint8_t mac[16];
    uint8_t buf[16 + 255];
    arktcp_err_t err;

    if (need_crypto(cr) != ARKTCP_ERR_OK || nwk_skey == NULL ||
        dev_addr == NULL || frame == NULL || out == NULL ||
        len > 255u) {
        return ARKTCP_ERR_VAL;
    }
    memset(b0, 0, sizeof(b0));
    b0[0] = 0x49u;
    b0[5] = dir;
    memcpy(b0 + 6, dev_addr, 4u);
    put_le32(b0 + 10, fcnt);
    b0[15] = (uint8_t)len;
    memcpy(buf, b0, 16u);
    memcpy(buf + 16, frame, len);
    err = cr->cmac(arg, nwk_skey, buf, (uint16_t)(16u + len), mac);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    memcpy(out, mac, 4u);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lorawan_crypt_payload(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t key[16],
    uint8_t dir, const uint8_t dev_addr[4], uint32_t fcnt, uint8_t *buf,
    uint8_t len)
{
    uint8_t ai[16];
    uint8_t s[16];
    uint16_t off = 0u;
    uint8_t i = 1u;

    if (cr == NULL || cr->encrypt == NULL || key == NULL ||
        dev_addr == NULL || (buf == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    while (off < len) {
        uint16_t j;

        memset(ai, 0, sizeof(ai));
        ai[0] = 0x01u;
        ai[5] = dir;
        memcpy(ai + 6, dev_addr, 4u);
        put_le32(ai + 10, fcnt);
        ai[15] = i;
        if (cr->encrypt(arg, key, ai, s) != ARKTCP_ERR_OK) {
            return ARKTCP_ERR_IF;
        }
        for (j = 0u; j < 16u && (uint16_t)(off + j) < len; j++) {
            buf[off + j] ^= s[j];
        }
        off = (uint16_t)(off + 16u);
        i++;
    }
    return ARKTCP_ERR_OK;
}

int arktcp_lorawan_build_data(uint8_t *out, uint16_t cap, uint8_t mtype,
                              const uint8_t dev_addr[4], uint32_t fcnt,
                              uint8_t fctrl, const uint8_t *fopts,
                              uint8_t fopts_len, uint8_t port,
                              const uint8_t *payload, uint8_t len)
{
    uint16_t off = 0u;

    if (out == NULL || dev_addr == NULL || fopts_len > ARKTCP_LORAWAN_FOPTS_MAX ||
        len > ARKTCP_LORAWAN_PAYLOAD_MAX ||
        cap < (uint16_t)(1u + 7u + fopts_len + 1u + len)) {
        return (int)ARKTCP_ERR_VAL;
    }
    out[0] = LW_MHDR(mtype);
    memcpy(out + 1, dev_addr, 4u);
    out[5] = (uint8_t)((fctrl & 0xF0u) | (fopts_len & 0x0Fu));
    put_le16(out + 6, (uint16_t)(fcnt & 0xFFFFu));
    off = 8u;
    if (fopts_len > 0u && fopts != NULL) {
        memcpy(out + off, fopts, fopts_len);
        off = (uint16_t)(off + fopts_len);
    }
    if (len > 0u || port != 0u) {
        out[off] = port;
        off++;
        if (len > 0u && payload != NULL) {
            memcpy(out + off, payload, len);
            off = (uint16_t)(off + len);
        }
    }
    return (int)off;
}

arktcp_err_t arktcp_lorawan_parse_data(const uint8_t *frame, uint8_t len,
                                       arktcp_lorawan_frame_t *out)
{
    uint8_t mtype;
    uint8_t fopts_len;
    uint16_t off;

    if (frame == NULL || out == NULL || len < 12u) {
        return ARKTCP_ERR_VAL;
    }
    mtype = (uint8_t)((frame[0] >> 5) & 0x07u);
    if (mtype == ARKTCP_LORAWAN_JOIN_REQUEST ||
        mtype == ARKTCP_LORAWAN_JOIN_ACCEPT) {
        return ARKTCP_ERR_VAL;
    }
    memset(out, 0, sizeof(*out));
    out->mtype = mtype;
    out->major = (uint8_t)(frame[0] & 0x03u);
    memcpy(out->dev_addr, frame + 1, 4u);
    out->fctrl = frame[5];
    out->fcnt = get_le16(frame + 6);
    fopts_len = (uint8_t)(out->fctrl & 0x0Fu);
    if (fopts_len > ARKTCP_LORAWAN_FOPTS_MAX || (uint16_t)(8u + fopts_len) > len) {
        return ARKTCP_ERR_VAL;
    }
    out->fopts_len = fopts_len;
    out->fopts = (fopts_len > 0u) ? (frame + 8) : NULL;
    off = (uint16_t)(8u + fopts_len);
    if ((uint16_t)(off + 4u) > len) {
        return ARKTCP_ERR_VAL;   /* 至少要有 MIC */
    }
    if (off < (uint16_t)(len - 4u)) {
        out->fport = frame[off];
        out->payload = frame + off + 1u;
        out->payload_len = (uint8_t)(len - off - 1u - 4u);
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lorawan_parse_join_accept(
    const arktcp_lorawan_crypto_t *cr, void *arg, const uint8_t app_key[16],
    const uint8_t *frame, uint8_t len, arktcp_lorawan_join_accept_t *out)
{
    uint8_t plain[32];
    uint8_t mac[16];
    uint8_t buf[1 + 32];
    uint16_t clen;
    uint16_t i;
    arktcp_err_t err;

    if (cr == NULL || app_key == NULL || frame == NULL || out == NULL ||
        ((uint8_t)((frame[0] >> 5) & 0x07u) != ARKTCP_LORAWAN_JOIN_ACCEPT) ||
        len < 17u) {
        return ARKTCP_ERR_VAL;
    }
    clen = (uint16_t)(len - 1u);
    if (clen != 16u && clen != 32u) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0u; i < clen; i = (uint16_t)(i + 16u)) {
        if (cr->decrypt != NULL) {
            err = cr->decrypt(arg, app_key, frame + 1u + i, plain + i);
        } else if (cr->encrypt != NULL) {
            err = cr->encrypt(arg, app_key, frame + 1u + i, plain + i);
        } else {
            return ARKTCP_ERR_IF;
        }
        if (err != ARKTCP_ERR_OK) {
            return err;
        }
    }
    /* MIC：cmac(AppKey, MHDR | 明文去 MIC) 前 4 字节 */
    if (cr->cmac != NULL) {
        buf[0] = frame[0];
        memcpy(buf + 1, plain, (size_t)clen - 4u);
        if (cr->cmac(arg, app_key, buf, (uint16_t)(1u + clen - 4u), mac) !=
            ARKTCP_ERR_OK) {
            return ARKTCP_ERR_IF;
        }
        if (memcmp(mac, plain + clen - 4u, 4u) != 0) {
            return ARKTCP_ERR_VAL;
        }
    }
    memset(out, 0, sizeof(*out));
    memcpy(out->app_nonce, plain, 3u);
    memcpy(out->net_id, plain + 3, 3u);
    memcpy(out->dev_addr, plain + 6, 4u);
    out->dl_settings = plain[10];
    out->rx_delay = plain[11];
    if (clen == 32u) {
        out->has_cf_list = 1u;
        memcpy(out->cf_list, plain + 12, 16u);
    }
    return ARKTCP_ERR_OK;
}

/* ---------------------------------------------------------------- */
/* 实例                                                              */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_lorawan_init(arktcp_lorawan_t *lw,
                                 const arktcp_lorawan_driver_t *drv,
                                 void *drv_arg,
                                 const arktcp_lorawan_crypto_t *crypto,
                                 void *crypto_arg)
{
    if (lw == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(lw, 0, sizeof(*lw));
    lw->drv = drv;
    lw->drv_arg = drv_arg;
    lw->crypto = crypto;
    lw->crypto_arg = crypto_arg;
    lw->rx1_delay_ms = (uint8_t)(ARKTCP_CFG_LORAWAN_RX1_DELAY_MS / 1000u);
    lw->state = ARKTCP_LORAWAN_IDLE;
    lw->version = ARKTCP_LORAWAN_VERSION_1_0;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lorawan_set_otaa(arktcp_lorawan_t *lw,
                                     const uint8_t app_eui[8],
                                     const uint8_t dev_eui[8],
                                     const uint8_t app_key[16])
{
    if (lw == NULL || app_eui == NULL || dev_eui == NULL || app_key == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memcpy(lw->app_eui, app_eui, 8u);
    memcpy(lw->dev_eui, dev_eui, 8u);
    memcpy(lw->app_key, app_key, 16u);
    memcpy(lw->nwk_key, app_key, 16u);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lorawan_set_otaa_keys(arktcp_lorawan_t *lw,
                                          const uint8_t join_eui[8],
                                          const uint8_t dev_eui[8],
                                          const uint8_t nwk_key[16],
                                          const uint8_t app_key[16])
{
    if (lw == NULL || join_eui == NULL || dev_eui == NULL ||
        nwk_key == NULL || app_key == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memcpy(lw->app_eui, join_eui, 8u);
    memcpy(lw->dev_eui, dev_eui, 8u);
    memcpy(lw->nwk_key, nwk_key, 16u);
    memcpy(lw->app_key, app_key, 16u);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lorawan_set_version(arktcp_lorawan_t *lw, uint8_t version)
{
    if (lw == NULL ||
        (version != ARKTCP_LORAWAN_VERSION_1_0 &&
         version != ARKTCP_LORAWAN_VERSION_1_1)) {
        return ARKTCP_ERR_VAL;
    }
    lw->version = version;
    return ARKTCP_ERR_OK;
}

void arktcp_lorawan_set_dr(arktcp_lorawan_t *lw, uint8_t tx_dr, uint8_t rx_dr)
{
    if (lw == NULL) {
        return;
    }
    lw->tx_dr = tx_dr;
    lw->rx_dr = rx_dr;
}

arktcp_err_t arktcp_lorawan_set_session(arktcp_lorawan_t *lw,
                                        const uint8_t dev_addr[4],
                                        const uint8_t nwk_skey[16],
                                        const uint8_t app_skey[16],
                                        uint32_t fcnt_up,
                                        uint32_t fcnt_down)
{
    if (lw == NULL || dev_addr == NULL || nwk_skey == NULL ||
        app_skey == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memcpy(lw->dev_addr, dev_addr, 4u);
    memcpy(lw->nwk_skey, nwk_skey, 16u);
    memcpy(lw->app_skey, app_skey, 16u);
    memcpy(lw->snwk_sint_key, nwk_skey, 16u);
    memcpy(lw->nwk_enc_key, nwk_skey, 16u);
    lw->fcnt_up = fcnt_up;
    lw->fcnt_down = fcnt_down;
    lw->joined = 1u;
    lw->state = ARKTCP_LORAWAN_IDLE;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lorawan_set_session_11(arktcp_lorawan_t *lw,
                                           const uint8_t dev_addr[4],
                                           const arktcp_lorawan_keys_t *keys,
                                           uint32_t fcnt_up,
                                           uint32_t fcnt_down)
{
    if (lw == NULL || dev_addr == NULL || keys == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memcpy(lw->dev_addr, dev_addr, 4u);
    memcpy(lw->nwk_skey, keys->fnwk_sint_key, 16u);
    memcpy(lw->snwk_sint_key, keys->snwk_sint_key, 16u);
    memcpy(lw->nwk_enc_key, keys->nwk_enc_key, 16u);
    memcpy(lw->app_skey, keys->app_skey, 16u);
    lw->fcnt_up = fcnt_up;
    lw->fcnt_down = fcnt_down;
    lw->joined = 1u;
    lw->state = ARKTCP_LORAWAN_IDLE;
    return ARKTCP_ERR_OK;
}

void arktcp_lorawan_set_rx_cb(arktcp_lorawan_t *lw,
                              void (*rx)(void *, uint8_t, const uint8_t *,
                                         uint8_t, int),
                              void *arg)
{
    if (lw == NULL) {
        return;
    }
    lw->rx = rx;
    lw->rx_arg = arg;
}

static arktcp_err_t lw_tx(arktcp_lorawan_t *lw, uint16_t len)
{
    if (lw->drv == NULL || lw->drv->tx == NULL) {
        return ARKTCP_ERR_IF;
    }
    if (len > 255u) {
        return ARKTCP_ERR_BUF;
    }
    lw->txlen = (uint8_t)len;
    return lw->drv->tx(lw->drv_arg, lw->txbuf, lw->txlen);
}

static void lw_arm_rx(arktcp_lorawan_t *lw, uint32_t now_ms,
                      uint32_t rx2_ms)
{
    lw->tx_ms = now_ms;
    lw->deadline_ms = now_ms + rx2_ms;
    if (lw->drv != NULL && lw->drv->rx_window != NULL) {
        lw->drv->rx_window(lw->drv_arg, 1u,
                           (uint32_t)lw->rx1_delay_ms * 1000u);
        lw->drv->rx_window(lw->drv_arg, 2u, rx2_ms);
    }
}

static void lw_random_devnonce(arktcp_lorawan_t *lw)
{
    uint8_t r[2];

    if (lw->crypto != NULL && lw->crypto->random != NULL) {
        lw->crypto->random(lw->crypto_arg, r, 2u);
        lw->dev_nonce = get_le16(r);
    } else {
        lw->dev_nonce++;
        if (lw->dev_nonce == 0u) {
            lw->dev_nonce = 1u;
        }
    }
}

arktcp_err_t arktcp_lorawan_join(arktcp_lorawan_t *lw, uint32_t now_ms)
{
    int n;
    arktcp_err_t err;
    uint8_t mic[4];

    if (lw == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (need_crypto(lw->crypto) != ARKTCP_ERR_OK) {
        return ARKTCP_ERR_IF;
    }
    lw_random_devnonce(lw);
    n = arktcp_lorawan_build_join_request(lw->txbuf, sizeof(lw->txbuf),
                                          lw->app_eui, lw->dev_eui,
                                          lw->dev_nonce);
    if (n < 0) {
        return ARKTCP_ERR_VAL;
    }
    err = arktcp_lorawan_join_mic(lw->crypto, lw->crypto_arg,
                                  (lw->version == ARKTCP_LORAWAN_VERSION_1_1)
                                      ? lw->nwk_key : lw->app_key,
                                  lw->txbuf, (uint16_t)n, mic);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    memcpy(lw->txbuf + n - 4, mic, 4u);
    err = lw_tx(lw, (uint16_t)n);
    if (err != ARKTCP_ERR_OK) {
        lw->stats.dropped++;
        return err;
    }
    lw->stats.join_req++;
    lw->retries = 0u;
    lw->state = ARKTCP_LORAWAN_JOINING;
    lw_arm_rx(lw, now_ms, ARKTCP_CFG_LORAWAN_RX2_DELAY_MS);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lorawan_rejoin(arktcp_lorawan_t *lw, uint8_t type,
                                   uint32_t now_ms)
{
    int n;
    arktcp_err_t err;
    uint8_t mic[4];
    uint8_t *rc;

    if (lw == NULL || need_crypto(lw->crypto) != ARKTCP_ERR_OK) {
        return ARKTCP_ERR_VAL;
    }
    if (type > 1u) {
        return ARKTCP_ERR_VAL;
    }
    rc = (type == 0u) ? lw->rj_count0 : lw->rj_count1;
    n = arktcp_lorawan_build_rejoin(lw->txbuf, sizeof(lw->txbuf), type,
                                    lw->net_id, lw->app_eui, lw->dev_eui,
                                    rc);
    if (n < 0) {
        return ARKTCP_ERR_VAL;
    }
    err = arktcp_lorawan_rejoin_mic(lw->crypto, lw->crypto_arg, lw->nwk_key,
                                    lw->txbuf, (uint16_t)n, mic);
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    memcpy(lw->txbuf + n - 4, mic, 4u);
    err = lw_tx(lw, (uint16_t)n);
    if (err != ARKTCP_ERR_OK) {
        lw->stats.dropped++;
        return err;
    }
    /* RJcount 递增（小端 2 字节） */
    rc[1]++;
    if (rc[1] == 0u) {
        rc[0]++;
    }
    lw->stats.rejoin_req++;
    lw->retries = 0u;
    lw->state = ARKTCP_LORAWAN_JOINING;
    lw_arm_rx(lw, now_ms, ARKTCP_CFG_LORAWAN_RX2_DELAY_MS);
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_lorawan_send(arktcp_lorawan_t *lw, uint8_t port,
                                 const uint8_t *data, uint8_t len,
                                 int confirmed, uint32_t now_ms)
{
    uint8_t fctrl;
    uint8_t mtype;
    int n;
    uint8_t mic[4];
    arktcp_err_t err;
    uint8_t off;

    if (lw == NULL || len > ARKTCP_LORAWAN_PAYLOAD_MAX ||
        (data == NULL && len > 0u)) {
        return ARKTCP_ERR_VAL;
    }
    if (lw->joined == 0u) {
        return ARKTCP_ERR_CONN;
    }
    if (lw->state == ARKTCP_LORAWAN_WAIT_RX) {
        return ARKTCP_ERR_USE;   /* 上一个上行还没结束 */
    }
    mtype = (confirmed != 0) ? ARKTCP_LORAWAN_CONF_UP
                             : ARKTCP_LORAWAN_UNCONF_UP;
    fctrl = 0u;
    if (lw->ack_pending != 0u) {
        fctrl |= ARKTCP_LORAWAN_FCTRL_ACK;
        lw->ack_pending = 0u;
    }
    n = arktcp_lorawan_build_data(lw->txbuf, sizeof(lw->txbuf), mtype,
                                  lw->dev_addr, lw->fcnt_up, fctrl, NULL, 0u,
                                  port, data, len);
    if (n < 0) {
        return ARKTCP_ERR_VAL;
    }
    off = (uint8_t)n;
    if (len > 0u) {
        /* 加密从 FPort 之后开始；1.1 的 FPort=0（MAC 载荷）用 NwkSEncKey */
        uint8_t key_off = (uint8_t)(off - len);
        uint8_t *pl = lw->txbuf + key_off;
        const uint8_t *enc_key = lw->app_skey;
        uint8_t i;

        if (lw->version == ARKTCP_LORAWAN_VERSION_1_1 && port == 0u) {
            enc_key = lw->nwk_enc_key;
        }
        for (i = 0u; i < len; i++) {
            lw->pending[i] = pl[i];
        }
        err = arktcp_lorawan_crypt_payload(lw->crypto, lw->crypto_arg,
                                           enc_key,
                                           ARKTCP_LORAWAN_DIR_UP, lw->dev_addr,
                                           lw->fcnt_up, pl, len);
        if (err != ARKTCP_ERR_OK) {
            return err;
        }
    }
    if (lw->version == ARKTCP_LORAWAN_VERSION_1_1) {
        err = arktcp_lorawan_data_mic_11(
            lw->crypto, lw->crypto_arg, lw->nwk_skey, lw->snwk_sint_key,
            ARKTCP_LORAWAN_DIR_UP, lw->dev_addr, lw->fcnt_up,
            lw->conf_down_fcnt, lw->tx_dr, lw->txbuf, off, mic);
    } else {
        err = arktcp_lorawan_data_mic(lw->crypto, lw->crypto_arg, lw->nwk_skey,
                                      ARKTCP_LORAWAN_DIR_UP, lw->dev_addr,
                                      lw->fcnt_up, lw->txbuf, off, mic);
    }
    if (err != ARKTCP_ERR_OK) {
        return err;
    }
    memcpy(lw->txbuf + off, mic, 4u);
    off = (uint8_t)(off + 4u);

    err = lw_tx(lw, off);
    if (err != ARKTCP_ERR_OK) {
        lw->stats.dropped++;
        return err;
    }
    lw->stats.uplinks++;
    if (confirmed != 0) {
        lw->stats.confirmed++;
    }
    lw->pending_port = port;
    lw->pending_len = len;
    lw->pending_confirmed = (uint8_t)(confirmed != 0);
    if (confirmed != 0) {
        lw->conf_up_fcnt = (uint16_t)(lw->fcnt_up >> 16);
    }
    lw->retries = 0u;
    lw->fcnt_up++;
    lw->state = ARKTCP_LORAWAN_WAIT_RX;
    lw_arm_rx(lw, now_ms, ARKTCP_CFG_LORAWAN_RX2_DELAY_MS);
    return ARKTCP_ERR_OK;
}

/** 处理 Join Accept。 */
static void handle_join_accept(arktcp_lorawan_t *lw, const uint8_t *frame,
                               uint8_t len)
{
    arktcp_lorawan_join_accept_t ja;
    uint8_t nwk[16];
    uint8_t app[16];

    if (lw->state != ARKTCP_LORAWAN_JOINING) {
        lw->stats.dropped++;
        return;
    }
    if (arktcp_lorawan_parse_join_accept(lw->crypto, lw->crypto_arg,
                                         (lw->version ==
                                          ARKTCP_LORAWAN_VERSION_1_1)
                                             ? lw->nwk_key : lw->app_key,
                                         frame, len, &ja) != ARKTCP_ERR_OK) {
        lw->stats.mic_errors++;
        return;
    }
    if (lw->version == ARKTCP_LORAWAN_VERSION_1_1) {
        arktcp_lorawan_keys_t ks;

        if (arktcp_lorawan_derive_keys_11(lw->crypto, lw->crypto_arg,
                                          lw->nwk_key, lw->app_key,
                                          ja.app_nonce, ja.net_id,
                                          lw->dev_nonce, &ks) !=
            ARKTCP_ERR_OK) {
            lw->stats.dropped++;
            lw->state = ARKTCP_LORAWAN_FAILED;
            return;
        }
        memcpy(nwk, ks.fnwk_sint_key, 16u);
        memcpy(app, ks.app_skey, 16u);
        memcpy(lw->snwk_sint_key, ks.snwk_sint_key, 16u);
        memcpy(lw->nwk_enc_key, ks.nwk_enc_key, 16u);
    } else if (arktcp_lorawan_derive_keys(lw->crypto, lw->crypto_arg,
                                          lw->app_key, ja.app_nonce,
                                          ja.net_id, lw->dev_nonce, nwk,
                                          app) != ARKTCP_ERR_OK) {
        lw->stats.dropped++;
        lw->state = ARKTCP_LORAWAN_FAILED;
        return;
    } else {
        memcpy(lw->snwk_sint_key, nwk, 16u);
        memcpy(lw->nwk_enc_key, nwk, 16u);
    }
    memcpy(lw->dev_addr, ja.dev_addr, 4u);
    memcpy(lw->net_id, ja.net_id, 3u);
    memcpy(lw->nwk_skey, nwk, 16u);
    memcpy(lw->app_skey, app, 16u);
    if (ja.rx_delay != 0u) {
        lw->rx1_delay_ms = ja.rx_delay;
    }
    lw->joined = 1u;
    lw->retries = 0u;
    lw->fcnt_down = 0u;
    lw->state = ARKTCP_LORAWAN_IDLE;
    lw->stats.join_accept++;
    ARKTCP_LOG(3, "lorawan: OTAA 入网成功");
}

/** 处理下行数据帧。 */
static void handle_down(arktcp_lorawan_t *lw, const uint8_t *frame, uint8_t len)
{
    arktcp_lorawan_frame_t f;
    uint8_t mic[4];
    uint8_t buf[ARKTCP_CFG_LORAWAN_FRAME_MAX];
    uint32_t fcnt;
    uint16_t nib;

    if (lw->joined == 0u) {
        lw->stats.dropped++;
        return;
    }
    if (arktcp_lorawan_parse_data(frame, len, &f) != ARKTCP_ERR_OK) {
        lw->stats.dropped++;
        return;
    }
    nib = (uint16_t)(f.fcnt & 0xFFFFu);
    /* 32 位 FCntDown 重建（16 位回绕） */
    fcnt = lw->fcnt_down;
    if (nib < (uint16_t)(fcnt & 0xFFFFu)) {
        fcnt = (fcnt & 0xFFFF0000u) + 0x10000u + nib;
    } else {
        fcnt = (fcnt & 0xFFFF0000u) + nib;
    }
    memcpy(buf, frame, len);
    if (lw->version == ARKTCP_LORAWAN_VERSION_1_1) {
        uint16_t conf = 0u;

        if ((f.fctrl & ARKTCP_LORAWAN_FCTRL_ACK) != 0u &&
            lw->pending_confirmed != 0u) {
            conf = lw->conf_up_fcnt;
        }
        if (arktcp_lorawan_data_mic_11(
                lw->crypto, lw->crypto_arg, lw->nwk_skey, lw->snwk_sint_key,
                ARKTCP_LORAWAN_DIR_DOWN, lw->dev_addr, fcnt, conf, lw->rx_dr,
                frame, (uint16_t)(len - 4u), mic) != ARKTCP_ERR_OK) {
            lw->stats.dropped++;
            return;
        }
    } else if (arktcp_lorawan_data_mic(lw->crypto, lw->crypto_arg,
                                       lw->nwk_skey,
                                       ARKTCP_LORAWAN_DIR_DOWN, lw->dev_addr,
                                       fcnt, frame, (uint16_t)(len - 4u),
                                       mic) != ARKTCP_ERR_OK) {
        lw->stats.dropped++;
        return;
    }
    if (memcmp(mic, frame + len - 4u, 4u) != 0) {
        lw->stats.mic_errors++;
        return;
    }
    lw->fcnt_down = fcnt + 1u;
    lw->stats.downlinks++;
    if ((f.fctrl & ARKTCP_LORAWAN_FCTRL_ACK) != 0u) {
        lw->stats.acks++;
        if (lw->state == ARKTCP_LORAWAN_WAIT_RX) {
            lw->state = ARKTCP_LORAWAN_IDLE;
            lw->retries = 0u;
        }
    }
    if (f.mtype == ARKTCP_LORAWAN_CONF_DOWN) {
        lw->ack_pending = 1u;
        lw->conf_down_fcnt = (uint16_t)(fcnt >> 16);
    }
    if (f.payload_len > 0u && f.payload != NULL) {
        uint8_t key[16];
        const uint8_t *k;

        if (f.fport == 0u) {
            k = (lw->version == ARKTCP_LORAWAN_VERSION_1_1)
                    ? lw->nwk_enc_key : lw->nwk_skey;
        } else {
            k = lw->app_skey;
        }
        memcpy(key, k, 16u);
        if (arktcp_lorawan_crypt_payload(lw->crypto, lw->crypto_arg, key,
                                         ARKTCP_LORAWAN_DIR_DOWN,
                                         lw->dev_addr, fcnt,
                                         buf + (f.payload - frame),
                                         f.payload_len) != ARKTCP_ERR_OK) {
            lw->stats.dropped++;
            return;
        }
        if (lw->rx != NULL) {
            lw->rx(lw->rx_arg, f.fport, buf + (f.payload - frame),
                   f.payload_len,
                   (f.mtype == ARKTCP_LORAWAN_CONF_DOWN) ? 1 : 0);
        }
    }
}

arktcp_err_t arktcp_lorawan_input(arktcp_lorawan_t *lw, const uint8_t *frame,
                                  uint8_t len)
{
    uint8_t mtype;

    if (lw == NULL || frame == NULL || len < 5u) {
        return ARKTCP_ERR_VAL;
    }
    mtype = (uint8_t)((frame[0] >> 5) & 0x07u);
    switch (mtype) {
    case ARKTCP_LORAWAN_JOIN_ACCEPT:
        handle_join_accept(lw, frame, len);
        return ARKTCP_ERR_OK;
    case ARKTCP_LORAWAN_UNCONF_DOWN:
    case ARKTCP_LORAWAN_CONF_DOWN:
        handle_down(lw, frame, len);
        return ARKTCP_ERR_OK;
    default:
        lw->stats.dropped++;
        return ARKTCP_ERR_VAL;
    }
}

static arktcp_err_t lw_retransmit(arktcp_lorawan_t *lw, uint32_t now_ms)
{
    arktcp_err_t err;

    if (lw->retries >= (uint8_t)ARKTCP_CFG_LORAWAN_RETRIES) {
        lw->stats.timeouts++;
        if (lw->state == ARKTCP_LORAWAN_JOINING) {
            lw->state = ARKTCP_LORAWAN_FAILED;
        } else {
            lw->state = ARKTCP_LORAWAN_IDLE;
        }
        return ARKTCP_ERR_TIMEOUT;
    }
    lw->retries++;
    lw->stats.retries++;
    err = lw_tx(lw, lw->txlen);
    if (err != ARKTCP_ERR_OK) {
        lw->stats.dropped++;
    }
    lw_arm_rx(lw, now_ms, ARKTCP_CFG_LORAWAN_RX2_DELAY_MS);
    return ARKTCP_ERR_OK;
}

void arktcp_lorawan_tmr(arktcp_lorawan_t *lw, uint32_t now_ms)
{
    if (lw == NULL) {
        return;
    }
    switch (lw->state) {
    case ARKTCP_LORAWAN_JOINING:
        if (now_ms >= lw->deadline_ms) {
            (void)lw_retransmit(lw, now_ms);
        }
        break;
    case ARKTCP_LORAWAN_WAIT_RX:
        if (now_ms < lw->deadline_ms) {
            break;
        }
        if (lw->pending_confirmed != 0u) {
            (void)lw_retransmit(lw, now_ms);
        } else {
            lw->state = ARKTCP_LORAWAN_IDLE;
        }
        break;
    default:
        break;
    }
}

uint8_t arktcp_lorawan_state(const arktcp_lorawan_t *lw)
{
    return (lw != NULL) ? lw->state : ARKTCP_LORAWAN_IDLE;
}

const char *arktcp_lorawan_state_str(uint8_t state)
{
    switch (state) {
    case ARKTCP_LORAWAN_IDLE:    return "idle";
    case ARKTCP_LORAWAN_JOINING: return "joining";
    case ARKTCP_LORAWAN_WAIT_RX: return "wait_rx";
    case ARKTCP_LORAWAN_FAILED:  return "failed";
    default:                     return "?";
    }
}

const arktcp_lorawan_stats_t *arktcp_lorawan_get_stats(
    const arktcp_lorawan_t *lw)
{
    return (lw != NULL) ? &lw->stats : NULL;
}

#endif /* ARKTCP_CFG_LORAWAN */

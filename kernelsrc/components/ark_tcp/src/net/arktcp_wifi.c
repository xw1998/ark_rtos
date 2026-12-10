/**
* @file arktcp_wifi.c
* @brief IEEE 802.11 STA 管理平面实现：扫描 / Open 认证 / 关联 /
*        WPA2-PSK 四次握手 / 数据帧封装。
*
* 设计要点：
*   - 状态推进只由 `arktcp_wifi_input()` 与 `arktcp_wifi_tmr()` 完成，
*     不创建任务、不分配内存；
*   - 每步发送的帧保存在实例内的 `txbuf`，超时直接重发同一份字节，
*     避免重算（也保证重传与首传逐字节一致，便于抓包比对）；
*   - 口令只在 connect 期间使用一次，派生 PMK 后即清空；
*   - 状态机一次性连接一个 BSS，多个 BSS/漫游由上层重新 connect。
*/
#include "arktcp_priv.h"
#include "arktcp_wifi.h"

#include <string.h>

#if ARKTCP_CFG_WIFI

#define WIFI_SNAP_HDR_LEN 8u
#define WIFI_EAPOL_OFF    36u   /**< 802.11 头(24) + SNAP(8) + EAPOL 头(4) */
#define WIFI_EAPOL_MIN    131u  /**< 到 key data length 字段结束 */

/* ---------------------------------------------------------------- */
/* 小工具                                                            */
/* ---------------------------------------------------------------- */

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void put_mgmt_hdr(uint8_t *f, uint8_t subtype, const uint8_t *da,
                         const uint8_t *sa, const uint8_t *bssid, uint16_t seq)
{
    f[0] = (uint8_t)((subtype & 0xF0u) | (uint8_t)(ARKTCP_WIFI_TYPE_MGMT << 2));
    f[1] = 0u;
    put_le16(f + 2, 0u);
    memcpy(f + 4, da, 6u);
    memcpy(f + 10, sa, 6u);
    memcpy(f + 16, bssid, 6u);
    put_le16(f + 22, (uint16_t)((seq & 0x0FFFu) << 4));
}

static void put_snap(uint8_t *f, uint16_t ethertype)
{
    f[0] = 0xAAu;
    f[1] = 0xAAu;
    f[2] = 0x03u;
    f[3] = 0x00u;
    f[4] = 0x00u;
    f[5] = 0x00u;
    f[6] = (uint8_t)(ethertype >> 8);   /* 以太网类型按网络序 */
    f[7] = (uint8_t)(ethertype & 0xFFu);
}

static uint16_t get_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

/** 在缓冲区写一个 IE，返回写入长度（IE 头 + body）。 */
static uint16_t put_ie(uint8_t *out, uint8_t id, const uint8_t *body,
                       uint8_t len)
{
    out[0] = id;
    out[1] = len;
    if (len > 0u && body != NULL) {
        memcpy(out + 2, body, len);
    }
    return (uint16_t)(2u + len);
}

static int mac_eq(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, 6u) == 0;
}

/** 从帧内 IE 链查找第一个指定 ID，返回 body 指针与长度。 */
static const uint8_t *find_ie(const uint8_t *ies, uint16_t len, uint8_t id,
                             uint8_t *out_len)
{
    uint16_t off = 0u;

    while (off + 2u <= len) {
        uint8_t ilen = ies[off + 1u];

        if (off + 2u + ilen > len) {
            return NULL;
        }
        if (ies[off] == id) {
            if (out_len != NULL) {
                *out_len = ilen;
            }
            return ies + off + 2u;
        }
        off = (uint16_t)(off + 2u + ilen);
    }
    return NULL;
}

/** 简单混合填充 SNonce（crypto->random 缺失时的兜底）。 */
static void fallback_random(arktcp_wifi_t *w, uint8_t *buf, uint16_t len)
{
    uint32_t s = w->timer_ms ^ 0x9E3779B9u;
    uint16_t i;

    for (i = 0u; i < 6u && i < len; i++) {
        s = (s * 1103515245u) + 12345u;
        buf[i] = (uint8_t)(s >> 16);
    }
    for (; i < len; i++) {
        s = (s * 1103515245u) + 12345u;
        buf[i] = (uint8_t)((s >> 16) ^ (uint8_t)i ^ w->own_mac[i % 6u]);
    }
}

static void wifi_random(arktcp_wifi_t *w, uint8_t *buf, uint16_t len)
{
    if (w->crypto != NULL && w->crypto->random != NULL) {
        w->crypto->random(w->crypto_arg, buf, len);
        return;
    }
    fallback_random(w, buf, len);
}

static arktcp_err_t drv_tx(arktcp_wifi_t *w, const uint8_t *frame, uint16_t len)
{
    if (w->drv == NULL || w->drv->tx == NULL) {
        return ARKTCP_ERR_IF;
    }
    return w->drv->tx(w->drv_arg, frame, len);
}

/** 保存并发送一帧（超时重发用）。 */
static arktcp_err_t send_and_keep(arktcp_wifi_t *w, uint16_t len)
{
    arktcp_err_t err;

    w->txlen = len;
    err = drv_tx(w, w->txbuf, len);
    if (err != ARKTCP_ERR_OK) {
        w->stats.dropped++;
    }
    return err;
}

static void set_state(arktcp_wifi_t *w, uint8_t state, uint32_t timeout_ms)
{
    w->state = state;
    w->retries = 0u;
    if (timeout_ms > 0u) {
        w->deadline_ms = w->timer_ms + timeout_ms;
    }
}

static void link_up(arktcp_wifi_t *w, int up)
{
    if (w->netif != NULL) {
        arktcp_netif_set_link_up(w->netif, up);
    }
}

/* ---------------------------------------------------------------- */
/* 帧编解码                                                          */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_wifi_parse_rsn(const uint8_t *ie, uint8_t len,
                                   arktcp_wifi_bss_t *out)
{
    uint16_t off = 0u;
    uint16_t count;
    uint16_t i;

    if (ie == NULL || out == NULL || len < 8u) {
        return ARKTCP_ERR_VAL;
    }
    if (get_le16(ie) != 1u) {
        return ARKTCP_ERR_VAL;
    }
    off = 2u;
    /* 组播密码套件：OUI(3) + selector(1) */
    if (ie[off] != 0x00u || ie[off + 1u] != 0x0Fu || ie[off + 2u] != 0xACu) {
        return ARKTCP_ERR_VAL;
    }
    out->group_cipher = ie[off + 3u];
    off = (uint16_t)(off + 4u);
    if (off + 2u > len) {
        return ARKTCP_ERR_VAL;
    }
    count = get_le16(ie + off);
    off = (uint16_t)(off + 2u);
    out->pairwise_cipher = ARKTCP_WIFI_CIPHER_NONE;
    for (i = 0u; i < count; i++) {
        if (off + 4u > len) {
            return ARKTCP_ERR_VAL;
        }
        if (i == 0u && ie[off] == 0x00u && ie[off + 1u] == 0x0Fu &&
            ie[off + 2u] == 0xACu) {
            out->pairwise_cipher = ie[off + 3u];
        }
        off = (uint16_t)(off + 4u);
    }
    if (off + 2u > len) {
        return ARKTCP_ERR_VAL;
    }
    count = get_le16(ie + off);
    off = (uint16_t)(off + 2u);
    out->akm = 0u;
    for (i = 0u; i < count; i++) {
        if (off + 4u > len) {
            return ARKTCP_ERR_VAL;
        }
        if (i == 0u && ie[off] == 0x00u && ie[off + 1u] == 0x0Fu &&
            ie[off + 2u] == 0xACu) {
            out->akm = ie[off + 3u];
        }
        off = (uint16_t)(off + 4u);
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_wifi_parse_beacon(const uint8_t *frame, uint16_t len,
                                      arktcp_wifi_bss_t *out)
{
    uint8_t subtype;
    uint16_t cap;
    const uint8_t *ie;
    const uint8_t *body;
    uint8_t body_len = 0u;

    if (frame == NULL || out == NULL || len < 36u) {
        return ARKTCP_ERR_VAL;
    }
    subtype = (uint8_t)(frame[0] & 0xF0u);
    if (subtype != ARKTCP_WIFI_ST_BEACON &&
        subtype != ARKTCP_WIFI_ST_PROBE_RESP) {
        return ARKTCP_ERR_VAL;
    }
    memset(out, 0, sizeof(*out));
    memcpy(out->bssid, frame + 16, 6u);
    cap = get_le16(frame + 34);
    out->privacy = (uint8_t)((cap & 0x0010u) != 0u);
    ie = frame + 36;

    body = find_ie(ie, (uint16_t)(len - 36u), ARKTCP_WIFI_IE_SSID, &body_len);
    if (body != NULL && body_len <= ARKTCP_WIFI_SSID_MAX) {
        memcpy(out->ssid, body, body_len);
        out->ssid[body_len] = 0u;
        out->ssid_len = body_len;
    }
    body = find_ie(ie, (uint16_t)(len - 36u), ARKTCP_WIFI_IE_DS, &body_len);
    if (body != NULL && body_len >= 1u) {
        out->channel = body[0];
    }
    body = find_ie(ie, (uint16_t)(len - 36u), ARKTCP_WIFI_IE_RSN, &body_len);
    if (body != NULL) {
        (void)arktcp_wifi_parse_rsn(body, body_len, out);
    }
    return ARKTCP_ERR_OK;
}

int arktcp_wifi_build_auth(uint8_t *out, uint16_t cap, const uint8_t bssid[6],
                           const uint8_t sta[6], uint16_t seq)
{
    if (out == NULL || cap < 30u || bssid == NULL || sta == NULL) {
        return (int)ARKTCP_ERR_VAL;
    }
    put_mgmt_hdr(out, ARKTCP_WIFI_ST_AUTH, bssid, sta, bssid, seq);
    put_le16(out + 24, ARKTCP_WIFI_AUTH_OPEN);
    put_le16(out + 26, 1u);   /* auth transaction seq 1 */
    put_le16(out + 28, 0u);   /* status */
    return 30;
}

arktcp_err_t arktcp_wifi_parse_auth(const uint8_t *frame, uint16_t len,
                                    uint16_t *status)
{
    if (frame == NULL || len < 30u) {
        return ARKTCP_ERR_VAL;
    }
    if ((uint8_t)(frame[0] & 0xF0u) != ARKTCP_WIFI_ST_AUTH) {
        return ARKTCP_ERR_VAL;
    }
    if (status != NULL) {
        *status = get_le16(frame + 28);
    }
    return ARKTCP_ERR_OK;
}

int arktcp_wifi_build_assoc_req(uint8_t *out, uint16_t cap,
                                const uint8_t bssid[6], const uint8_t sta[6],
                                const uint8_t *ssid, uint8_t ssid_len,
                                uint8_t channel)
{
    static const uint8_t rates[] = { 0x82u, 0x84u, 0x8Bu, 0x96u, 0x0Cu, 0x12u,
                                     0x18u, 0x24u, 0x30u, 0x48u, 0x60u, 0x6Cu };
    uint8_t rsn[20];
    uint16_t off;

    if (out == NULL || bssid == NULL || sta == NULL || ssid == NULL ||
        ssid_len > ARKTCP_WIFI_SSID_MAX) {
        return (int)ARKTCP_ERR_VAL;
    }
    if (cap < (uint16_t)(24u + 10u + 2u + ssid_len + 2u + 12u + 2u + 2u + 20u)) {
        return (int)ARKTCP_ERR_VAL;
    }
    put_mgmt_hdr(out, ARKTCP_WIFI_ST_ASSOC_REQ, bssid, sta, bssid, 0u);
    put_le16(out + 24, 0x0411u);  /* ESS | Privacy | ShortPreamble */
    put_le16(out + 26, 10u);      /* listen interval */
    off = 28u;
    off = (uint16_t)(off + put_ie(out + off, ARKTCP_WIFI_IE_SSID, ssid,
                                  ssid_len));
    off = (uint16_t)(off + put_ie(out + off, 1u, rates,
                                  (uint8_t)sizeof(rates)));
    off = (uint16_t)(off + put_ie(out + off, ARKTCP_WIFI_IE_DS, &channel, 1u));

    /* RSN IE：version 1 / group CCMP / 1 pairwise CCMP / 1 AKM PSK */
    memset(rsn, 0, sizeof(rsn));
    put_le16(rsn, 1u);
    rsn[2] = 0x00u; rsn[3] = 0x0Fu; rsn[4] = 0xACu;
    rsn[5] = (uint8_t)ARKTCP_CFG_WIFI_PAIRWISE_CIPHER;
    put_le16(rsn + 6, 1u);
    rsn[8] = 0x00u; rsn[9] = 0x0Fu; rsn[10] = 0xACu;
    rsn[11] = (uint8_t)ARKTCP_CFG_WIFI_PAIRWISE_CIPHER;
    put_le16(rsn + 12, 1u);
    rsn[14] = 0x00u; rsn[15] = 0x0Fu; rsn[16] = 0xACu;
    rsn[17] = (uint8_t)ARKTCP_WIFI_AKM_PSK;
    put_le16(rsn + 18, 0u);  /* RSN capabilities */
    off = (uint16_t)(off + put_ie(out + off, ARKTCP_WIFI_IE_RSN, rsn, 20u));
    return (int)off;
}

arktcp_err_t arktcp_wifi_parse_assoc_resp(const uint8_t *frame, uint16_t len,
                                          uint16_t *status, uint16_t *aid)
{
    if (frame == NULL || len < 30u) {
        return ARKTCP_ERR_VAL;
    }
    if ((uint8_t)(frame[0] & 0xF0u) != ARKTCP_WIFI_ST_ASSOC_RESP) {
        return ARKTCP_ERR_VAL;
    }
    if (status != NULL) {
        *status = get_le16(frame + 26);
    }
    if (aid != NULL) {
        *aid = (uint16_t)(get_le16(frame + 28) & 0x3FFFu);
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_wifi_eapol_parse(const uint8_t *frame, uint16_t len,
                                     arktcp_wifi_eapol_t *out)
{
    uint16_t eapol_len;
    uint16_t coff;

    if (frame == NULL || out == NULL || len < WIFI_EAPOL_MIN) {
        return ARKTCP_ERR_VAL;
    }
    if (((frame[0] >> 2) & 0x03u) != ARKTCP_WIFI_TYPE_DATA) {
        return ARKTCP_ERR_VAL;
    }
    if (frame[24] != 0xAAu || frame[25] != 0xAAu || frame[26] != 0x03u ||
        get_be16(frame + 30) != 0x888Eu) {
        return ARKTCP_ERR_VAL;
    }
    if (frame[32] < 1u || frame[33] != ARKTCP_WIFI_EAPOL_KEY) {
        return ARKTCP_ERR_VAL;
    }
    eapol_len = get_le16(frame + 34);
    if ((uint16_t)(36u + eapol_len) > len || eapol_len < 95u) {
        return ARKTCP_ERR_VAL;
    }
    memset(out, 0, sizeof(*out));
    out->desc_type = frame[36];
    out->key_info = get_le16(frame + 37);
    out->key_len = get_le16(frame + 39);
    memcpy(out->replay, frame + 41, 8u);
    memcpy(out->nonce, frame + 49, 32u);
    out->mic_off = 113u;
    memcpy(out->mic, frame + 113, 16u);
    coff = get_le16(frame + 129);
    if ((uint16_t)(131u + coff) > len) {
        return ARKTCP_ERR_VAL;
    }
    out->data_len = coff;
    out->data = (coff > 0u) ? (frame + 131) : NULL;
    return ARKTCP_ERR_OK;
}

int arktcp_wifi_eapol_build(uint8_t *out, uint16_t cap, const uint8_t dst[6],
                            const uint8_t src[6], uint16_t key_info,
                            const uint8_t replay[8], const uint8_t nonce[32],
                            const uint8_t *data, uint16_t data_len,
                            uint16_t *mic_off)
{
    uint16_t len = (uint16_t)(WIFI_EAPOL_OFF + 95u + data_len);

    if (out == NULL || dst == NULL || src == NULL || cap < len) {
        return (int)ARKTCP_ERR_VAL;
    }
    /* 802.11 数据头：ToDS=1（STA → AP），BSSID 由调用方放在 dst。 */
    out[0] = (uint8_t)(0x00u | (uint8_t)(ARKTCP_WIFI_TYPE_DATA << 2));  /* Data */
    out[1] = 0x01u;
    put_le16(out + 2, 0u);
    memcpy(out + 4, dst, 6u);      /* addr1 = BSSID */
    memcpy(out + 10, src, 6u);     /* addr2 = SA */
    memcpy(out + 16, dst, 6u);     /* addr3 = BSSID */
    put_le16(out + 22, 0u);
    put_snap(out + 24, 0x888Eu);
    out[32] = 2u;                  /* EAPOL version 2 */
    out[33] = ARKTCP_WIFI_EAPOL_KEY;
    put_le16(out + 34, (uint16_t)(95u + data_len));
    out[36] = 2u;                  /* RSN key descriptor */
    put_le16(out + 37, key_info);
    put_le16(out + 39, 16u);       /* key length（CCMP） */
    if (replay != NULL) {
        memcpy(out + 41, replay, 8u);
    } else {
        memset(out + 41, 0, 8u);
    }
    if (nonce != NULL) {
        memcpy(out + 49, nonce, 32u);
    } else {
        memset(out + 49, 0, 32u);
    }
    memset(out + 81, 0, 32u);      /* IV(16) + RSC(8) + KeyID(8) */
    memset(out + 113, 0, 16u);     /* MIC 先清零，由调用方计算后回填 */
    put_le16(out + 129, data_len);
    if (data_len > 0u && data != NULL) {
        memcpy(out + 131, data, data_len);
    }
    if (mic_off != NULL) {
        *mic_off = 113u;
    }
    return (int)len;
}

/* ---------------------------------------------------------------- */
/* EAPOL 四次握手                                                     */
/* ---------------------------------------------------------------- */

static int mic_compute(arktcp_wifi_t *w, uint8_t *frame, uint16_t len)
{
    if (w->crypto == NULL || w->crypto->mic == NULL) {
        return -1;
    }
    memset(frame + 113, 0, 16u);
    return (w->crypto->mic(w->crypto_arg, w->ptk, frame, len,
                           frame + 113) == ARKTCP_ERR_OK) ? 0 : -1;
}

static int mic_check(arktcp_wifi_t *w, const uint8_t *frame, uint16_t len,
                     const uint8_t *expect)
{
    uint8_t tmp[16];
    uint8_t copy[ARKTCP_CFG_WIFI_FRAME_MAX];

    if (w->crypto == NULL || w->crypto->mic == NULL || len > sizeof(copy)) {
        return -1;
    }
    memcpy(copy, frame, len);
    memset(copy + 113, 0, 16u);
    if (w->crypto->mic(w->crypto_arg, w->ptk, copy, len, tmp) !=
        ARKTCP_ERR_OK) {
        return -1;
    }
    return (memcmp(tmp, expect, 16u) == 0) ? 0 : 1;
}

static arktcp_err_t send_msg2(arktcp_wifi_t *w)
{
    uint16_t info = (uint16_t)(0x0001u | ARKTCP_WIFI_KEY_PAIRWISE |
                               ARKTCP_WIFI_KEY_MIC);
    int len = arktcp_wifi_eapol_build(w->txbuf, sizeof(w->txbuf), w->bssid,
                                      w->own_mac, info, w->replay, w->snonce,
                                      NULL, 0u, NULL);

    if (len < 0) {
        return ARKTCP_ERR_VAL;
    }
    if (mic_compute(w, w->txbuf, (uint16_t)len) != 0) {
        return ARKTCP_ERR_IF;
    }
    w->stats.eapol_tx++;
    return send_and_keep(w, (uint16_t)len);
}

static arktcp_err_t send_msg4(arktcp_wifi_t *w)
{
    uint16_t info = (uint16_t)(0x0001u | ARKTCP_WIFI_KEY_PAIRWISE |
                               ARKTCP_WIFI_KEY_MIC | ARKTCP_WIFI_KEY_SECURE);
    int len = arktcp_wifi_eapol_build(w->txbuf, sizeof(w->txbuf), w->bssid,
                                      w->own_mac, info, w->replay, NULL,
                                      NULL, 0u, NULL);

    if (len < 0) {
        return ARKTCP_ERR_VAL;
    }
    if (mic_compute(w, w->txbuf, (uint16_t)len) != 0) {
        return ARKTCP_ERR_IF;
    }
    w->stats.eapol_tx++;
    return send_and_keep(w, (uint16_t)len);
}

/** 处理 msg1（ACK 无 MIC）：生成 SNonce、派生 PTK、回 msg2。 */
static arktcp_err_t handle_msg1(arktcp_wifi_t *w, const arktcp_wifi_eapol_t *k)
{
    if (w->crypto == NULL || w->crypto->derive_ptk == NULL) {
        return ARKTCP_ERR_IF;
    }
    memcpy(w->anonce, k->nonce, 32u);
    memcpy(w->replay, k->replay, 8u);
    if (w->snonce[0] == 0u && w->snonce[1] == 0u) {
        wifi_random(w, w->snonce, 32u);
    }
    if (w->crypto->derive_ptk(w->crypto_arg, w->pmk, w->bssid, w->own_mac,
                              w->anonce, w->snonce, w->ptk) != ARKTCP_ERR_OK) {
        return ARKTCP_ERR_IF;
    }
    ARKTCP_LOG(3, "wifi: 收到 msg1，回送 msg2");
    return send_msg2(w);
}

/** 处理 msg3（ACK|MIC|INSTALL|SECURE）：校验 MIC、安装密钥、回 msg4。 */
static arktcp_err_t handle_msg3(arktcp_wifi_t *w,
                                const arktcp_wifi_eapol_t *k,
                                const uint8_t *frame, uint16_t len)
{
    if (memcmp(k->replay, w->replay, 8u) != 0) {
        w->stats.dropped++;
        return ARKTCP_ERR_OK;   /* 旧的重传帧，忽略 */
    }
    if (mic_check(w, frame, len, k->mic) != 0) {
        w->stats.mic_errors++;
        w->stats.handshake_fail++;
        link_up(w, 0);
        set_state(w, ARKTCP_WIFI_FAILED, 0u);
        return ARKTCP_ERR_OK;
    }
    w->key_installed = 1u;
    w->stats.handshake_ok++;
    ARKTCP_LOG(3, "wifi: 四次握手完成，PTK 已安装");
    (void)send_msg4(w);
    set_state(w, ARKTCP_WIFI_CONNECTED, 0u);
    link_up(w, 1);
    return ARKTCP_ERR_OK;
}

static int is_msg1(const arktcp_wifi_eapol_t *k)
{
    return (k->key_info & ARKTCP_WIFI_KEY_ACK) != 0u &&
           (k->key_info & ARKTCP_WIFI_KEY_MIC) == 0u;
}

static int is_msg3(const arktcp_wifi_eapol_t *k)
{
    return (k->key_info & ARKTCP_WIFI_KEY_ACK) != 0u &&
           (k->key_info & ARKTCP_WIFI_KEY_MIC) != 0u &&
           (k->key_info & ARKTCP_WIFI_KEY_INSTALL) != 0u;
}

/* ---------------------------------------------------------------- */
/* 状态机                                                            */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_wifi_init(arktcp_wifi_t *w, const arktcp_wifi_driver_t *drv,
                              void *drv_arg, const arktcp_wifi_crypto_t *crypto,
                              void *crypto_arg, arktcp_netif_t *netif,
                              const uint8_t own_mac[6])
{
    if (w == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memset(w, 0, sizeof(*w));
    w->drv = drv;
    w->drv_arg = drv_arg;
    w->crypto = crypto;
    w->crypto_arg = crypto_arg;
    w->netif = netif;
    if (own_mac != NULL) {
        memcpy(w->own_mac, own_mac, 6u);
    }
    w->state = ARKTCP_WIFI_IDLE;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_wifi_set_pmk(arktcp_wifi_t *w, const uint8_t pmk[32])
{
    if (w == NULL || pmk == NULL) {
        return ARKTCP_ERR_VAL;
    }
    memcpy(w->pmk, pmk, 32u);
    w->use_pmk = 1u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_wifi_scan(arktcp_wifi_t *w, uint32_t now_ms)
{
    if (w == NULL) {
        return ARKTCP_ERR_VAL;
    }
    w->timer_ms = now_ms;
    w->bss_count = 0u;
    memset(w->bss, 0, sizeof(w->bss));
    w->stats.scans++;
    w->scan_active = 1u;
    set_state(w, ARKTCP_WIFI_SCANNING, ARKTCP_CFG_WIFI_SCAN_TIMEOUT_MS);
    if (w->drv != NULL && w->drv->scan_start != NULL) {
        arktcp_err_t err = w->drv->scan_start(w->drv_arg);

        if (err != ARKTCP_ERR_OK) {
            w->scan_active = 0u;
            set_state(w, ARKTCP_WIFI_IDLE, 0u);
            return err;
        }
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_wifi_scan_add(arktcp_wifi_t *w, const arktcp_wifi_bss_t *b)
{
    uint8_t i;
    uint8_t pos;

    if (w == NULL || b == NULL) {
        return ARKTCP_ERR_VAL;
    }
    /* 同 BSSID 覆盖 */
    for (i = 0u; i < w->bss_count; i++) {
        if (mac_eq(w->bss[i].bssid, b->bssid)) {
            w->bss[i] = *b;
            return ARKTCP_ERR_OK;
        }
    }
    if (w->bss_count >= ARKTCP_CFG_WIFI_BSS_MAX) {
        /* 满了：只有更强的信号才挤掉最弱的一条 */
        pos = 0u;
        for (i = 1u; i < w->bss_count; i++) {
            if (w->bss[i].rssi < w->bss[pos].rssi) {
                pos = i;
            }
        }
        if (b->rssi <= w->bss[pos].rssi) {
            return ARKTCP_ERR_FULL;
        }
        w->bss[pos] = *b;
    } else {
        w->bss[w->bss_count] = *b;
        w->bss_count++;
        pos = (uint8_t)(w->bss_count - 1u);
    }
    /* 按 RSSI 降序冒泡插入 */
    while (pos > 0u && w->bss[pos].rssi > w->bss[pos - 1u].rssi) {
        arktcp_wifi_bss_t tmp = w->bss[pos];

        w->bss[pos] = w->bss[pos - 1u];
        w->bss[pos - 1u] = tmp;
        pos--;
    }
    return ARKTCP_ERR_OK;
}

void arktcp_wifi_scan_done(arktcp_wifi_t *w)
{
    if (w == NULL) {
        return;
    }
    w->scan_active = 0u;
    if (w->state == ARKTCP_WIFI_SCANNING) {
        set_state(w, ARKTCP_WIFI_IDLE, 0u);
    }
}

uint8_t arktcp_wifi_bss_count(const arktcp_wifi_t *w)
{
    return (w != NULL) ? w->bss_count : 0u;
}

const arktcp_wifi_bss_t *arktcp_wifi_bss(const arktcp_wifi_t *w, uint8_t idx)
{
    if (w == NULL || idx >= w->bss_count) {
        return NULL;
    }
    return &w->bss[idx];
}

arktcp_err_t arktcp_wifi_connect(arktcp_wifi_t *w, const char *ssid,
                                 const char *pass, uint32_t now_ms)
{
    const arktcp_wifi_bss_t *b = NULL;
    uint8_t i;
    uint8_t slen;
    int len;

    if (w == NULL || ssid == NULL) {
        return ARKTCP_ERR_VAL;
    }
    slen = (uint8_t)strlen(ssid);
    if (slen == 0u || slen > ARKTCP_WIFI_SSID_MAX) {
        return ARKTCP_ERR_VAL;
    }
    for (i = 0u; i < w->bss_count; i++) {
        if (w->bss[i].ssid_len == slen &&
            memcmp(w->bss[i].ssid, ssid, slen) == 0) {
            b = &w->bss[i];
            break;
        }
    }
    if (b == NULL) {
        return ARKTCP_ERR_NOTFOUND;
    }
    w->timer_ms = now_ms;
    memcpy(w->bssid, b->bssid, 6u);
    w->channel = b->channel;
    memcpy(w->ssid, b->ssid, (size_t)slen + 1u);
    w->ssid_len = slen;
    w->pass_len = 0u;
    w->pass[0] = 0;

    w->secured = (uint8_t)((b->privacy != 0u &&
        (b->akm == ARKTCP_WIFI_AKM_PSK ||
         b->akm == ARKTCP_WIFI_AKM_PSK_SHA256)) ? 1u : 0u);
    if (w->secured != 0u && w->use_pmk == 0u) {
        if (pass == NULL) {
            return ARKTCP_ERR_VAL;
        }
        len = (int)strlen(pass);
        if (len < 8 || len > (int)ARKTCP_WIFI_PASS_MAX) {
            return ARKTCP_ERR_VAL;
        }
        if (w->crypto == NULL || w->crypto->derive_pmk == NULL) {
            return ARKTCP_ERR_IF;
        }
        if (w->crypto->derive_pmk(w->crypto_arg, pass, (uint8_t)len,
                                  w->ssid, slen, w->pmk) != ARKTCP_ERR_OK) {
            return ARKTCP_ERR_IF;
        }
    }
    if (w->drv != NULL && w->drv->set_channel != NULL) {
        (void)w->drv->set_channel(w->drv_arg, w->channel);
    }
    len = arktcp_wifi_build_auth(w->txbuf, sizeof(w->txbuf), w->bssid,
                                 w->own_mac, 1u);
    if (len < 0) {
        return ARKTCP_ERR_VAL;
    }
    w->stats.auth_req++;
    set_state(w, ARKTCP_WIFI_AUTHING, ARKTCP_CFG_WIFI_STEP_TIMEOUT_MS);
    {
        arktcp_err_t err = send_and_keep(w, (uint16_t)len);

        if (err != ARKTCP_ERR_OK) {
            return err;
        }
    }
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_wifi_disconnect(arktcp_wifi_t *w)
{
    if (w == NULL) {
        return ARKTCP_ERR_VAL;
    }
    link_up(w, 0);
    w->key_installed = 0u;
    memset(w->ptk, 0, sizeof(w->ptk));
    memset(w->pmk, 0, sizeof(w->pmk));
    memset(w->pass, 0, sizeof(w->pass));
    w->pass_len = 0u;
    w->use_pmk = 0u;
    memset(w->snonce, 0, sizeof(w->snonce));
    set_state(w, ARKTCP_WIFI_IDLE, 0u);
    return ARKTCP_ERR_OK;
}

/** 把一段 MSDU 体（起于 EtherType）交给 netif。 */
static arktcp_err_t wifi_deliver_msdu(arktcp_wifi_t *w, const uint8_t *da,
                                      const uint8_t *sa, const uint8_t *body,
                                      uint16_t blen)
{
    arktcp_pbuf_t *p;

    if (blen < 2u || w->netif == NULL) {
        return ARKTCP_ERR_VAL;
    }
    p = arktcp_pbuf_alloc_pool();
    if (p == NULL) {
        w->stats.dropped++;
        return ARKTCP_ERR_MEM;
    }
    if (p->size < (uint16_t)(14u + blen)) {
        w->stats.dropped++;
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    memcpy(p->payload, da, 6u);
    memcpy(p->payload + 6, sa, 6u);
    memcpy(p->payload + 12, body, 2u);
    memcpy(p->payload + 14, body + 2, (uint16_t)(blen - 2u));
    p->len = (uint16_t)(14u + blen);
    p->tot_len = p->len;
    return arktcp_netif_input(w->netif, p);
}

/* 数据帧 -> netif */
static arktcp_err_t wifi_data_input(arktcp_wifi_t *w, const uint8_t *frame,
                                    uint16_t len)
{
    uint8_t flags = frame[1];
    uint16_t ethertype;
    arktcp_pbuf_t *p;
    uint16_t plen;
    uint16_t hdrlen = ARKTCP_WIFI_DATA_HDR_LEN;

#if ARKTCP_CFG_WIFI_11N
    {
        uint8_t tid = 0u;
        uint8_t ack = 0u;
        uint8_t amsdu = 0u;
        uint8_t to_ds = 0u;
        const uint8_t *body = NULL;
        uint16_t blen = 0u;

        if (arktcp_wifi11_is_qos_data(frame, len) == 0u) {
            goto plain;
        }
        if (arktcp_wifi11_parse_qos_data(frame, len, &tid, &ack, &amsdu,
                                         &to_ds, &body, &blen) != ARKTCP_ERR_OK) {
            w->stats.dropped++;
            return ARKTCP_ERR_VAL;
        }
        (void)tid;
        (void)ack;
        w->stats.qos_rx++;
        if ((flags & 0x03u) != 0x02u) {   /* 只处理 FromDS（AP -> STA） */
            return ARKTCP_ERR_OK;
        }
        if (amsdu != 0u) {
            arktcp_wifi11_amsdu_iter_t it;

            if (arktcp_wifi11_amsdu_begin(&it, body, blen) != ARKTCP_ERR_OK) {
                w->stats.dropped++;
                return ARKTCP_ERR_VAL;
            }
            for (;;) {
                const uint8_t *sub_da = NULL;
                const uint8_t *sub_sa = NULL;
                const uint8_t *sub_data = NULL;
                uint16_t sub_len = 0u;
                arktcp_err_t rc = arktcp_wifi11_amsdu_next(&it, &sub_da, &sub_sa,
                                                          &sub_data, &sub_len);

                if (rc == ARKTCP_ERR_NOTFOUND) {
                    break;
                }
                if (rc != ARKTCP_ERR_OK) {
                    w->stats.dropped++;
                    return ARKTCP_ERR_VAL;
                }
                w->stats.amsdu_rx++;
                (void)wifi_deliver_msdu(w, sub_da, sub_sa, sub_data, sub_len);
            }
            return ARKTCP_ERR_OK;
        }
        /* 单个 MSDU 的 QoS 帧：按 QoS 头长度定位 LLC/SNAP */
        hdrlen = (uint16_t)(ARKTCP_WIFI_DATA_HDR_LEN + 2u +
                            (((flags & 0x80u) != 0u) ? 4u : 0u));
    }
plain:
#endif

    if (len < (uint16_t)(hdrlen + WIFI_SNAP_HDR_LEN)) {
        return ARKTCP_ERR_VAL;
    }
    if ((flags & 0x03u) != 0x02u) {   /* 只处理 FromDS（AP -> STA） */
        return ARKTCP_ERR_OK;
    }
    if (frame[hdrlen] != 0xAAu || frame[hdrlen + 1u] != 0xAAu ||
        frame[hdrlen + 2u] != 0x03u) {
        return ARKTCP_ERR_VAL;
    }
    ethertype = get_be16(frame + hdrlen + 6u);

    if (ethertype == 0x888Eu && hdrlen == ARKTCP_WIFI_DATA_HDR_LEN) {
        arktcp_wifi_eapol_t k;

        if (w->state != ARKTCP_WIFI_HANDSHAKE &&
            w->state != ARKTCP_WIFI_CONNECTED) {
            return ARKTCP_ERR_OK;
        }
        if (arktcp_wifi_eapol_parse(frame, len, &k) != ARKTCP_ERR_OK) {
            w->stats.dropped++;
            return ARKTCP_ERR_VAL;
        }
        w->stats.eapol_rx++;
        if (is_msg1(&k)) {
            if (w->state == ARKTCP_WIFI_HANDSHAKE) {
                (void)handle_msg1(w, &k);
            } else {
                /* 已连接后收到 msg1：对端重新协商，重做握手 */
                set_state(w, ARKTCP_WIFI_HANDSHAKE,
                          ARKTCP_CFG_WIFI_HS_TIMEOUT_MS);
                (void)handle_msg1(w, &k);
            }
        } else if (is_msg3(&k)) {
            (void)handle_msg3(w, &k, frame, len);
        }
        return ARKTCP_ERR_OK;
    }

    if (w->state != ARKTCP_WIFI_CONNECTED || w->netif == NULL) {
        return ARKTCP_ERR_OK;
    }
    plen = (uint16_t)(len - hdrlen - WIFI_SNAP_HDR_LEN);
    p = arktcp_pbuf_alloc_pool();
    if (p == NULL) {
        w->stats.dropped++;
        return ARKTCP_ERR_MEM;
    }
    if (p->size < (uint16_t)(14u + plen)) {
        w->stats.dropped++;
        arktcp_pbuf_free(p);
        return ARKTCP_ERR_BUF;
    }
    memcpy(p->payload, frame + 4, 6u);              /* DA */
    memcpy(p->payload + 6, frame + 16, 6u);         /* SA（addr3） */
    memcpy(p->payload + 12, frame + hdrlen + 6u, 2u); /* EtherType */
    memcpy(p->payload + 14, frame + hdrlen + WIFI_SNAP_HDR_LEN, plen);
    p->len = (uint16_t)(14u + plen);
    p->tot_len = p->len;
    w->stats.data_rx++;
    return arktcp_netif_input(w->netif, p);
}

arktcp_err_t arktcp_wifi_input(arktcp_wifi_t *w, const uint8_t *frame,
                               uint16_t len)
{
    uint8_t type;
    uint8_t subtype;

    if (w == NULL || frame == NULL || len < 24u) {
        return ARKTCP_ERR_VAL;
    }
    type = (uint8_t)((frame[0] >> 2) & 0x03u);
    subtype = (uint8_t)(frame[0] & 0xF0u);

    if (type == ARKTCP_WIFI_TYPE_MGMT) {
        if (subtype == ARKTCP_WIFI_ST_BEACON ||
            subtype == ARKTCP_WIFI_ST_PROBE_RESP) {
            w->stats.beacons++;
            if (w->scan_active != 0u) {
                arktcp_wifi_bss_t b;

                if (arktcp_wifi_parse_beacon(frame, len, &b) ==
                    ARKTCP_ERR_OK) {
                    b.rssi = (int8_t)frame[1];  /* 驱动无 RSSI 时占位 */
                    (void)arktcp_wifi_scan_add(w, &b);
                }
            }
            return ARKTCP_ERR_OK;
        }
        if (subtype == ARKTCP_WIFI_ST_AUTH && w->state == ARKTCP_WIFI_AUTHING) {
            uint16_t status = 0xFFFFu;

            if (!mac_eq(frame + 10, w->bssid)) {
                return ARKTCP_ERR_OK;
            }
            if (arktcp_wifi_parse_auth(frame, len, &status) !=
                ARKTCP_ERR_OK || status != 0u) {
                w->stats.handshake_fail++;
                set_state(w, ARKTCP_WIFI_FAILED, 0u);
                return ARKTCP_ERR_OK;
            }
            w->stats.auth_resp++;
            {
                int flen = arktcp_wifi_build_assoc_req(w->txbuf,
                                                       sizeof(w->txbuf),
                                                       w->bssid, w->own_mac,
                                                       w->ssid, w->ssid_len,
                                                       w->channel);
                if (flen < 0) {
                    set_state(w, ARKTCP_WIFI_FAILED, 0u);
                    return ARKTCP_ERR_VAL;
                }
                w->stats.assoc_req++;
                set_state(w, ARKTCP_WIFI_ASSOCING,
                          ARKTCP_CFG_WIFI_STEP_TIMEOUT_MS);
                (void)send_and_keep(w, (uint16_t)flen);
            }
            return ARKTCP_ERR_OK;
        }
        if (subtype == ARKTCP_WIFI_ST_ASSOC_RESP &&
            w->state == ARKTCP_WIFI_ASSOCING) {
            uint16_t status = 0xFFFFu;
            uint16_t aid = 0u;

            if (!mac_eq(frame + 10, w->bssid)) {
                return ARKTCP_ERR_OK;
            }
            if (arktcp_wifi_parse_assoc_resp(frame, len, &status, &aid) !=
                ARKTCP_ERR_OK || status != 0u) {
                w->stats.handshake_fail++;
                set_state(w, ARKTCP_WIFI_FAILED, 0u);
                return ARKTCP_ERR_OK;
            }
            w->stats.assoc_resp++;
            if (w->secured == 0u) {
                /* 开放网络 */
                set_state(w, ARKTCP_WIFI_CONNECTED, 0u);
                link_up(w, 1);
            } else {
                set_state(w, ARKTCP_WIFI_HANDSHAKE,
                          ARKTCP_CFG_WIFI_HS_TIMEOUT_MS);
            }
            return ARKTCP_ERR_OK;
        }
        if (subtype == ARKTCP_WIFI_ST_DEAUTH) {
            ARKTCP_LOG(3, "wifi: 收到 Deauth，链路断开");
            link_up(w, 0);
            w->key_installed = 0u;
            set_state(w, ARKTCP_WIFI_IDLE, 0u);
            return ARKTCP_ERR_OK;
        }
        return ARKTCP_ERR_OK;
    }

    if (type == ARKTCP_WIFI_TYPE_DATA) {
        return wifi_data_input(w, frame, len);
    }
    return ARKTCP_ERR_OK;
}

static void retry_or_fail(arktcp_wifi_t *w, uint32_t now_ms)
{
    if (now_ms < w->deadline_ms) {
        return;
    }
    if (w->retries >= (uint8_t)ARKTCP_CFG_WIFI_RETRIES) {
        w->stats.timeouts++;
        w->stats.handshake_fail++;
        link_up(w, 0);
        set_state(w, ARKTCP_WIFI_FAILED, 0u);
        return;
    }
    w->retries++;
    w->deadline_ms = now_ms +
        ((w->state == ARKTCP_WIFI_HANDSHAKE)
             ? ARKTCP_CFG_WIFI_HS_TIMEOUT_MS : ARKTCP_CFG_WIFI_STEP_TIMEOUT_MS);
    if (w->txlen > 0u) {
        (void)drv_tx(w, w->txbuf, w->txlen);
    }
}

void arktcp_wifi_tmr(arktcp_wifi_t *w, uint32_t now_ms)
{
    if (w == NULL) {
        return;
    }
    w->timer_ms = now_ms;
    switch (w->state) {
    case ARKTCP_WIFI_SCANNING:
        if (now_ms >= w->deadline_ms) {
            arktcp_wifi_scan_done(w);
        }
        break;
    case ARKTCP_WIFI_AUTHING:
    case ARKTCP_WIFI_ASSOCING:
    case ARKTCP_WIFI_HANDSHAKE:
        retry_or_fail(w, now_ms);
        break;
    default:
        break;
    }
}

uint8_t arktcp_wifi_state(const arktcp_wifi_t *w)
{
    return (w != NULL) ? w->state : ARKTCP_WIFI_IDLE;
}

const char *arktcp_wifi_state_str(uint8_t state)
{
    switch (state) {
    case ARKTCP_WIFI_IDLE:      return "idle";
    case ARKTCP_WIFI_SCANNING:  return "scanning";
    case ARKTCP_WIFI_AUTHING:   return "authing";
    case ARKTCP_WIFI_ASSOCING:  return "associng";
    case ARKTCP_WIFI_HANDSHAKE: return "handshake";
    case ARKTCP_WIFI_CONNECTED: return "connected";
    case ARKTCP_WIFI_FAILED:    return "failed";
    default:                    return "?";
    }
}

const arktcp_wifi_stats_t *arktcp_wifi_get_stats(const arktcp_wifi_t *w)
{
    return (w != NULL) ? &w->stats : NULL;
}

arktcp_err_t arktcp_wifi_linkoutput(arktcp_netif_t *netif, arktcp_pbuf_t *p)
{
    arktcp_wifi_t *w;
    uint16_t plen;
    uint16_t flen;
    uint16_t hlen;
    uint8_t *f;

    if (netif == NULL || p == NULL) {
        return ARKTCP_ERR_VAL;
    }
    w = (arktcp_wifi_t *)netif->state;
    if (w == NULL || w->state != ARKTCP_WIFI_CONNECTED) {
        return ARKTCP_ERR_IF;
    }
    if (p->tot_len < 14u) {
        return ARKTCP_ERR_VAL;
    }
    plen = (uint16_t)(p->tot_len - 14u);
    hlen = ARKTCP_WIFI_DATA_HDR_LEN;
#if ARKTCP_CFG_WIFI_11N
    if (w->qos_enabled != 0u) {
        hlen = (uint16_t)(ARKTCP_WIFI_DATA_HDR_LEN + 2u);   /* + QoS Control */
    }
#endif
    if ((uint16_t)(plen + hlen + WIFI_SNAP_HDR_LEN) >
        ARKTCP_CFG_WIFI_FRAME_MAX) {
        w->stats.dropped++;
        return ARKTCP_ERR_BUF;
    }
    f = w->txbuf;
    f[0] = (uint8_t)(0x00u | (uint8_t)(ARKTCP_WIFI_TYPE_DATA << 2));  /* Data */
#if ARKTCP_CFG_WIFI_11N
    if (w->qos_enabled != 0u) {
        f[0] = (uint8_t)(ARKTCP_WIFI11_ST_QOS_DATA | (2u << 2));
    }
#endif
    f[1] = 0x01u;                      /* ToDS */
    put_le16(f + 2, 0u);
    memcpy(f + 4, w->bssid, 6u);       /* addr1 = BSSID */
    memcpy(f + 10, w->own_mac, 6u);    /* addr2 = SA */
    memcpy(f + 16, p->payload, 6u);    /* addr3 = DA */
    put_le16(f + 22, 0u);
#if ARKTCP_CFG_WIFI_11N
    if (w->qos_enabled != 0u) {
        put_le16(f + 24, (uint16_t)(w->tid & 0x0Fu));   /* TID，普通 ACK */
    }
#endif
    put_snap(f + hlen, get_be16(p->payload + 12));
    if (arktcp_pbuf_copy_partial(p, f + hlen + WIFI_SNAP_HDR_LEN, plen,
                                 14u) != plen) {
        w->stats.dropped++;
        return ARKTCP_ERR_VAL;
    }
    flen = (uint16_t)(hlen + WIFI_SNAP_HDR_LEN + plen);
    w->stats.data_tx++;
    if (drv_tx(w, f, flen) != ARKTCP_ERR_OK) {
        w->stats.dropped++;
        return ARKTCP_ERR_IF;
    }
    arktcp_pbuf_free(p);
    return ARKTCP_ERR_OK;
}

#endif /* ARKTCP_CFG_WIFI */

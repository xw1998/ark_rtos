/**
* @file arktcp_ble_smp.c
* @brief BLE Security Manager Protocol：Legacy Pairing 与 LE Secure
*        Connections（P-256 ECDH + AES-CMAC f4/f5/f6/g2），密钥分发与
*        内存绑定表。
*
* 约定：所有 SMP 多字节数值按蓝牙线上字节序（低有效字节在前）保存在
*       字节数组里；f4/f5/f6/g2 内部按参考实现（Zephyr bt_crypto）的
*       字节序处理，并用蓝牙 SIG 官方示例数据做过校验。SMP 走 L2CAP
*       固定通道 0x0006。
*/
#include "arktcp_ble.h"
#include "arktcp_ble_priv.h"
#include "arktcp_crypto.h"
#include "arktcp_util.h"

#if ARKTCP_CFG_BLE && ARKTCP_CFG_BLE_SMP

#include <string.h>

/* 配对流程状态。 */
#define SMP_ST_IDLE          0u
#define SMP_ST_WAIT_RSP      1u
#define SMP_ST_WAIT_PUBKEY   2u
#define SMP_ST_WAIT_CONFIRM  3u
#define SMP_ST_WAIT_RANDOM   4u
#define SMP_ST_WAIT_PASSKEY  5u
#define SMP_ST_WAIT_DHKEY    6u
#define SMP_ST_WAIT_ENC      7u

/* 配对方式。 */
#define SMP_M_JUST_WORKS     0u
#define SMP_M_NUM_CMP        1u
#define SMP_M_PASSKEY        2u

#define SMP_TIMEOUT_MS       30000u
#define SMP_PASSKEY_ROUNDS   20u

/* ---------------------------------------------------------------- */
/* 小工具                                                            */
/* ---------------------------------------------------------------- */

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void buf_rev(uint8_t *p, uint32_t len)
{
    uint32_t i;
    for (i = 0; i < len / 2u; i++) {
        uint8_t t = p[i];
        p[i] = p[len - 1u - i];
        p[len - 1u - i] = t;
    }
}

static void rev_copy(uint8_t *dst, const uint8_t *src, uint32_t len)
{
    uint32_t i;
    for (i = 0; i < len; i++) {
        dst[i] = src[len - 1u - i];
    }
}

static void smp_rand(arktcp_ble_t *ble, uint8_t *buf, uint32_t len)
{
    if (ble->smp.cfg.rng != NULL) {
        ble->smp.cfg.rng(ble->smp.cfg.rng_arg, buf, len);
        return;
    }
    while (len >= 4u) {
        uint32_t r = arktcp_rand();
        buf[0] = (uint8_t)r;
        buf[1] = (uint8_t)(r >> 8);
        buf[2] = (uint8_t)(r >> 16);
        buf[3] = (uint8_t)(r >> 24);
        buf += 4;
        len -= 4u;
    }
    if (len > 0u) {
        uint32_t r = arktcp_rand();
        uint32_t i;
        for (i = 0; i < len; i++) {
            buf[i] = (uint8_t)(r >> (8u * i));
        }
    }
}

/* e(k, m)：128 位块加密，线上字节序直接作为 AES 输入/输出。 */
static void smp_e(const uint8_t k[16], const uint8_t in[16], uint8_t out[16])
{
    arktcp_aes_t ctx;
    (void)arktcp_aes_setkey(&ctx, k, 128u);
    arktcp_aes_encrypt_block(&ctx, in, out);
}

static void smp_cmac(const uint8_t key[16], const uint8_t *msg, uint32_t len,
                     uint8_t out[16])
{
    (void)arktcp_aes_cmac(key, 128u, msg, len, out);
}

/* ---------------------------------------------------------------- */
/* 安全工具箱（蓝牙 SIG 示例数据校验过）                             */
/* ---------------------------------------------------------------- */

void smp_f4(const uint8_t u[32], const uint8_t v[32],
                   const uint8_t x[16], uint8_t z, uint8_t out[16])
{
    uint8_t m[65];
    uint8_t key[16];

    rev_copy(m, u, 32);
    rev_copy(m + 32, v, 32);
    m[64] = z;
    rev_copy(key, x, 16);
    smp_cmac(key, m, sizeof(m), out);
    buf_rev(out, 16);
}

void smp_f5(const uint8_t w[32], const uint8_t n1[16],
                   const uint8_t n2[16],
                   uint8_t a1_type, const uint8_t a1[6],
                   uint8_t a2_type, const uint8_t a2[6],
                   uint8_t mackey[16], uint8_t ltk[16])
{
    static const uint8_t salt[16] = {
        0x6c, 0x88, 0x83, 0x91, 0xaa, 0xf5, 0xa5, 0x38,
        0x60, 0x37, 0x0b, 0xdb, 0x5a, 0x60, 0x83, 0xbe
    };
    uint8_t t[16];
    uint8_t m[53];
    uint8_t wr[32];
    uint8_t ctr;

    rev_copy(wr, w, 32);
    smp_cmac(salt, wr, 32u, t);

    memset(m, 0, sizeof(m));
    m[0] = 0x00u;
    m[1] = 0x62u;               /* keyID "btle" */
    m[2] = 0x74u;
    m[3] = 0x6cu;
    m[4] = 0x65u;
    rev_copy(m + 5, n1, 16);
    rev_copy(m + 21, n2, 16);
    m[37] = a1_type;
    rev_copy(m + 38, a1, 6);
    m[44] = a2_type;
    rev_copy(m + 45, a2, 6);
    m[51] = 0x01u;
    m[52] = 0x00u;              /* Length = 256 位 */

    for (ctr = 0u; ctr < 2u; ctr++) {
        uint8_t r[16];
        m[0] = ctr;
        smp_cmac(t, m, sizeof(m), r);
        buf_rev(r, 16);
        if (ctr == 0u) {
            memcpy(mackey, r, 16);
        } else {
            memcpy(ltk, r, 16);
        }
    }
}

void smp_f6(const uint8_t w[16], const uint8_t n1[16],
                   const uint8_t n2[16], const uint8_t r[16],
                   const uint8_t iocap[3],
                   uint8_t a1_type, const uint8_t a1[6],
                   uint8_t a2_type, const uint8_t a2[6],
                   uint8_t out[16])
{
    uint8_t m[65];
    uint8_t key[16];
    uint8_t io[3];

    rev_copy(m, n1, 16);
    rev_copy(m + 16, n2, 16);
    rev_copy(m + 32, r, 16);
    rev_copy(io, iocap, 3);
    memcpy(m + 48, io, 3);
    m[51] = a1_type;
    rev_copy(m + 52, a1, 6);
    m[58] = a2_type;
    rev_copy(m + 59, a2, 6);
    rev_copy(key, w, 16);
    smp_cmac(key, m, sizeof(m), out);
    buf_rev(out, 16);
}

uint32_t smp_g2(const uint8_t u[32], const uint8_t v[32],
                       const uint8_t x[16], const uint8_t y[16])
{
    uint8_t m[80];
    uint8_t key[16];
    uint8_t out[16];
    uint32_t v32;

    rev_copy(m, u, 32);
    rev_copy(m + 32, v, 32);
    rev_copy(m + 64, y, 16);
    rev_copy(key, x, 16);
    smp_cmac(key, m, sizeof(m), out);
    v32 = ((uint32_t)out[12] << 24) | ((uint32_t)out[13] << 16) |
          ((uint32_t)out[14] << 8) | (uint32_t)out[15];
    return v32 % 1000000u;
}

static void smp_c1(const uint8_t k[16], const uint8_t r[16],
                   const uint8_t preq[7], const uint8_t pres[7],
                   uint8_t iat, const uint8_t ia[6],
                   uint8_t rat, const uint8_t ra[6], uint8_t out[16])
{
    uint8_t p1[16];
    uint8_t p2[16];
    uint8_t t[16];
    uint8_t i;

    p1[0] = iat;
    p1[1] = rat;
    memcpy(p1 + 2, preq, 7);
    memcpy(p1 + 9, pres, 7);

    for (i = 0; i < 16u; i++) {
        t[i] = (uint8_t)(r[i] ^ p1[i]);
    }
    smp_e(k, t, t);

    memset(p2, 0, sizeof(p2));
    memcpy(p2, ra, 6);
    memcpy(p2 + 6, ia, 6);
    for (i = 0; i < 16u; i++) {
        t[i] ^= p2[i];
    }
    smp_e(k, t, out);
}

static void smp_s1(const uint8_t k[16], const uint8_t r1[16],
                   const uint8_t r2[16], uint8_t out[16])
{
    uint8_t t[16];
    memcpy(t, r2, 8);
    memcpy(t + 8, r1, 8);
    smp_e(k, t, out);
}

/* ---------------------------------------------------------------- */
/* 发送与通用状态                                                    */
/* ---------------------------------------------------------------- */

static arktcp_err_t smp_send(arktcp_ble_t *ble, const uint8_t *pdu, uint16_t len)
{
    return arktcp_ble_l2cap_send(ble, ble->smp.handle,
                                 (uint16_t)ARKTCP_BLE_CID_SMP, pdu, len);
}

static void smp_finish(arktcp_ble_t *ble)
{
    ble->smp.busy = 0u;
    ble->smp.state = SMP_ST_IDLE;
}

static void smp_fail(arktcp_ble_t *ble, uint8_t reason)
{
    uint8_t pdu[2];

    pdu[0] = ARKTCP_BLE_SMP_PAIRING_FAILED;
    pdu[1] = reason;
    (void)smp_send(ble, pdu, 2u);
    ble->smp.failed = 1u;
    if (ble->cb.on_smp_failed != NULL) {
        ble->cb.on_smp_failed(ble->cb_arg, ble->smp.handle, reason);
    }
    smp_finish(ble);
}

static void smp_save_bond(arktcp_ble_t *ble, const arktcp_ble_bond_t *b)
{
    uint8_t i;

    for (i = 0u; i < ble->bond_count; i++) {
        if (memcmp(ble->bonds[i].addr, b->addr, ARKTCP_BLE_ADDR_LEN) == 0 &&
            ble->bonds[i].addr_type == b->addr_type) {
            ble->bonds[i] = *b;
            return;
        }
    }
    if (ble->bond_count < (uint8_t)ARKTCP_CFG_BLE_BOND_MAX) {
        ble->bonds[ble->bond_count++] = *b;
    }
}

/* 配对完成：回调 +（可选）绑定 + 由 Central 发起加密。 */
static void smp_complete(arktcp_ble_t *ble)
{
    arktcp_ble_bond_t *b = &ble->smp.bond;
    arktcp_ble_conn_t *c = arktcp_ble_conn_by_handle(ble, ble->smp.handle);

    memset(b, 0, sizeof(*b));
    memcpy(b->addr, ble->smp.peer_addr, ARKTCP_BLE_ADDR_LEN);
    b->addr_type = ble->smp.peer_addr_type;
    b->key_size = ble->smp.key_size;
    b->lesc = ble->smp.lesc;
    b->authenticated = (uint8_t)((ble->smp.method != SMP_M_JUST_WORKS) ? 1u : 0u);
    memcpy(b->ltk, ble->smp.ltk, 16);
    memcpy(b->ediv, ble->smp.ediv, 2);
    memcpy(b->rand, ble->smp.rand_ltk, 8);
    memcpy(b->irk, ble->smp.irk, 16);
    memcpy(b->csrk, ble->smp.csrk, 16);
    b->have_ltk = ble->smp.have_ltk;
    b->have_irk = ble->smp.have_irk;
    b->have_csrk = ble->smp.have_csrk;

    if ((ble->smp.auth & ARKTCP_BLE_SMP_AUTH_BONDING) != 0u &&
        ble->smp.have_ltk != 0u) {
        smp_save_bond(ble, b);
    }
    if (ble->cb.on_smp_complete != NULL) {
        ble->cb.on_smp_complete(ble->cb_arg, ble->smp.handle, b);
    }
    smp_finish(ble);

    if (c != NULL && c->master != 0u) {
        (void)arktcp_ble_smp_encrypt(ble, ble->smp.ltk, ble->smp.ediv,
                                     ble->smp.rand_ltk, ble->smp.handle);
    }
}

arktcp_err_t arktcp_ble_smp_encrypt(arktcp_ble_t *ble, const uint8_t ltk[16],
                                    const uint8_t ediv[2],
                                    const uint8_t rand[8], uint16_t handle)
{
    uint8_t p[28];
    arktcp_err_t st;

    wr16(p, handle);
    memcpy(p + 2, rand, 8);
    memcpy(p + 10, ediv, 2);
    memcpy(p + 12, ltk, 16);
    st = arktcp_ble_cmd(ble, ARKTCP_BLE_OP_LE_ENABLE_ENC, p, 28u);
    if (st == ARKTCP_ERR_OK) {
        ble->smp.handle = handle;
        ble->smp.state = SMP_ST_WAIT_ENC;
        ble->smp.deadline_ms = ble->now_ms + SMP_TIMEOUT_MS;
    }
    return st;
}

/* 生成本端需要分发的密钥（IRK/CSRK 为空时随机生成）。 */
static void smp_gen_local_keys(arktcp_ble_t *ble)
{
    uint8_t i;
    uint8_t need = 0u;

    if ((ble->smp.loc_keys & ARKTCP_BLE_SMP_KD_ID) != 0u) {
        for (i = 0u; i < 16u; i++) {
            if (ble->smp.irk[i] != 0u) {
                need = 1u;
                break;
            }
        }
        if (need == 0u) {
            smp_rand(ble, ble->smp.irk, 16u);
        }
    }
    need = 0u;
    if ((ble->smp.loc_keys & ARKTCP_BLE_SMP_KD_SIGN) != 0u) {
        for (i = 0u; i < 16u; i++) {
            if (ble->smp.csrk[i] != 0u) {
                need = 1u;
                break;
            }
        }
        if (need == 0u) {
            smp_rand(ble, ble->smp.csrk, 16u);
        }
    }
    if (ble->smp.lesc == 0u) {
        smp_rand(ble, ble->smp.ediv, 2u);
        smp_rand(ble, ble->smp.rand_ltk, 8u);
    }
}

/* ---------------------------------------------------------------- */
/* 密钥分发                                                          */
/* ---------------------------------------------------------------- */

static void smp_distribute_keys(arktcp_ble_t *ble)
{
    uint8_t pdu[17];
    uint8_t keys = ble->smp.loc_keys;

    if (ble->smp.lesc == 0u) {
        return;
    }
    if ((keys & ARKTCP_BLE_SMP_KD_ENC) != 0u) {
        pdu[0] = ARKTCP_BLE_SMP_ENCRYPTION_INFO;
        memcpy(pdu + 1, ble->smp.ltk, 16);
        (void)smp_send(ble, pdu, 17u);
        pdu[0] = ARKTCP_BLE_SMP_MASTER_IDENT;
        memcpy(pdu + 1, ble->smp.ediv, 2);
        memcpy(pdu + 3, ble->smp.rand_ltk, 8);
        (void)smp_send(ble, pdu, 11u);
    }
    if ((keys & ARKTCP_BLE_SMP_KD_ID) != 0u) {
        pdu[0] = ARKTCP_BLE_SMP_IDENTITY_INFO;
        memcpy(pdu + 1, ble->smp.irk, 16);
        (void)smp_send(ble, pdu, 17u);
        pdu[0] = ARKTCP_BLE_SMP_IDENTITY_ADDR;
        pdu[1] = ble->local_addr_type;
        memcpy(pdu + 2, ble->local_addr, 6);
        (void)smp_send(ble, pdu, 8u);
    }
    if ((keys & ARKTCP_BLE_SMP_KD_SIGN) != 0u) {
        pdu[0] = ARKTCP_BLE_SMP_SIGNING_INFO;
        memcpy(pdu + 1, ble->smp.csrk, 16);
        (void)smp_send(ble, pdu, 17u);
    }
}

/* ---------------------------------------------------------------- */
/* 辅助：地址与公钥                                                  */
/* ---------------------------------------------------------------- */

static void smp_get_addrs(arktcp_ble_t *ble,
                          const uint8_t **init_addr, uint8_t *init_type,
                          const uint8_t **resp_addr, uint8_t *resp_type)
{
    if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_INIT) {
        *init_addr = ble->local_addr;
        *init_type = ble->local_addr_type;
        *resp_addr = ble->smp.peer_addr;
        *resp_type = ble->smp.peer_addr_type;
    } else {
        *init_addr = ble->smp.peer_addr;
        *init_type = ble->smp.peer_addr_type;
        *resp_addr = ble->local_addr;
        *resp_type = ble->local_addr_type;
    }
}

static int smp_gen_keypair(arktcp_ble_t *ble)
{
    uint8_t be[64];
    uint32_t tries;

    for (tries = 0u; tries < 16u; tries++) {
        smp_rand(ble, ble->smp.priv, 32);
        if (arktcp_p256_keypair(ble->smp.priv, be) == 0) {
            /* P-256 输出大端；线上使用小端。 */
            rev_copy(ble->smp.pub_loc, be, 32);
            rev_copy(ble->smp.pub_loc + 32, be + 32, 32);
            return 0;
        }
    }
    return -1;
}

static arktcp_err_t smp_send_pubkey(arktcp_ble_t *ble)
{
    uint8_t pdu[65];

    pdu[0] = ARKTCP_BLE_SMP_PUBLIC_KEY;
    memcpy(pdu + 1, ble->smp.pub_loc, 64);
    return smp_send(ble, pdu, 65u);
}

static void smp_derive_dhkey(arktcp_ble_t *ble)
{
    uint8_t pub_be[64];
    uint8_t dh[32];

    rev_copy(pub_be, ble->smp.pub_peer, 32);
    rev_copy(pub_be + 32, ble->smp.pub_peer + 32, 32);
    if (arktcp_p256_ecdh(ble->smp.priv, pub_be, dh) != 0) {
        smp_fail(ble, ARKTCP_BLE_SMP_ERR_INVALID_PARAM);
        return;
    }
    rev_copy(ble->smp.dhkey, dh, 32);
}

/* ---------------------------------------------------------------- */
/* 认证阶段（confirm / random）                                      */
/* ---------------------------------------------------------------- */

static void smp_set_deadline(arktcp_ble_t *ble, uint8_t state)
{
    ble->smp.state = state;
    ble->smp.deadline_ms = ble->now_ms + SMP_TIMEOUT_MS;
}

static uint8_t smp_method_has_mitm(arktcp_ble_t *ble)
{
    return (uint8_t)(((ble->smp.auth | ble->smp.peer_auth) &
                      ARKTCP_BLE_SMP_AUTH_MITM) ? 1u : 0u);
}

static uint8_t smp_io_display(uint8_t io)
{
    return (uint8_t)(io == ARKTCP_BLE_IO_DISPLAY_ONLY ||
                     io == ARKTCP_BLE_IO_DISPLAY_YESNO ||
                     io == ARKTCP_BLE_IO_KEYBOARD_DISP);
}

static uint8_t smp_io_keyboard(uint8_t io)
{
    return (uint8_t)(io == ARKTCP_BLE_IO_KEYBOARD_ONLY ||
                     io == ARKTCP_BLE_IO_KEYBOARD_DISP);
}

static uint8_t smp_select_method(arktcp_ble_t *ble)
{
    uint8_t loc = ble->smp.io_cap;
    uint8_t peer = ble->smp.peer_io_cap;

    if (!smp_method_has_mitm(ble)) {
        return SMP_M_JUST_WORKS;
    }
    if (ble->smp.lesc != 0u && smp_io_display(loc) && smp_io_display(peer)) {
        return SMP_M_NUM_CMP;
    }
    if (smp_io_keyboard(loc) && smp_io_display(peer)) {
        return SMP_M_PASSKEY;
    }
    if (smp_io_display(loc) && smp_io_keyboard(peer)) {
        return SMP_M_PASSKEY;
    }
    return SMP_M_JUST_WORKS;
}

/* 按角色计算 legacy c1：iat/ia 为发起者，rat/ra 为响应者。 */
static void smp_c1_self(arktcp_ble_t *ble, const uint8_t r[16], uint8_t out[16])
{
    if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_INIT) {
        smp_c1(ble->smp.tk, r, ble->smp.preq, ble->smp.pres,
               ble->local_addr_type, ble->local_addr,
               ble->smp.peer_addr_type, ble->smp.peer_addr, out);
    } else {
        smp_c1(ble->smp.tk, r, ble->smp.preq, ble->smp.pres,
               ble->smp.peer_addr_type, ble->smp.peer_addr,
               ble->local_addr_type, ble->local_addr, out);
    }
}

/* 生成确认值并发送。z_bit 用于 passkey 轮次；其余为 0。 */
static void smp_send_confirm(arktcp_ble_t *ble, uint8_t z)
{
    uint8_t pdu[17];

    smp_rand(ble, ble->smp.rand_loc, 16);
    if (ble->smp.lesc != 0u) {
        smp_f4(ble->smp.pub_loc, ble->smp.pub_peer,
               ble->smp.rand_loc, z, ble->smp.confirm_loc);
    } else {
        smp_c1_self(ble, ble->smp.rand_loc, ble->smp.confirm_loc);
    }
    pdu[0] = ARKTCP_BLE_SMP_PAIRING_CONFIRM;
    memcpy(pdu + 1, ble->smp.confirm_loc, 16);
    (void)smp_send(ble, pdu, 17u);
}

/* 用对端随机数校验对端确认值。 */
static uint8_t smp_verify_peer_confirm(arktcp_ble_t *ble, uint8_t z)
{
    uint8_t calc[16];

    if (ble->smp.lesc != 0u) {
        smp_f4(ble->smp.pub_peer, ble->smp.pub_loc,
               ble->smp.rand_peer, z, calc);
    } else {
        smp_c1_self(ble, ble->smp.rand_peer, calc);
    }
    if (memcmp(calc, ble->smp.confirm_peer, 16) != 0) {
    }
    return (uint8_t)(memcmp(calc, ble->smp.confirm_peer, 16) == 0);
}

/* LESC 的 f5 + f6：派生 LTK/MacKey，并按角色发送 DHKey Check。 */
static void smp_lesc_finish(arktcp_ble_t *ble)
{
    const uint8_t *ia;
    const uint8_t *ra;
    uint8_t it;
    uint8_t rt;
    uint8_t *init_rand;
    uint8_t *resp_rand;

    smp_get_addrs(ble, &ia, &it, &ra, &rt);
    if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_INIT) {
        init_rand = ble->smp.rand_loc;
        resp_rand = ble->smp.rand_peer;
    } else {
        init_rand = ble->smp.rand_peer;
        resp_rand = ble->smp.rand_loc;
    }
    smp_f5(ble->smp.dhkey, init_rand, resp_rand, it, ia, rt, ra,
           ble->smp.mackey, ble->smp.ltk);
    ble->smp.have_ltk = 1u;
    ble->smp.key_size = 16u;

    if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_INIT) {
        uint8_t iocap[3];
        uint8_t check[16];
        uint8_t pdu[17];

        iocap[0] = ble->smp.preq[1];
        iocap[1] = 0u;
        iocap[2] = ble->smp.preq[3];
        smp_f6(ble->smp.mackey, init_rand, resp_rand, ble->smp.rand_loc,
               iocap, it, ia, rt, ra, check);
        pdu[0] = ARKTCP_BLE_SMP_DHKEY_CHECK;
        memcpy(pdu + 1, check, 16);
        (void)smp_send(ble, pdu, 17u);
    }
    smp_set_deadline(ble, SMP_ST_WAIT_DHKEY);
}

/* 校验对端 DHKey Check。 */
static uint8_t smp_check_peer_dhkey(arktcp_ble_t *ble, const uint8_t peer[16])
{
    const uint8_t *ia;
    const uint8_t *ra;
    uint8_t it;
    uint8_t rt;
    uint8_t *init_rand;
    uint8_t *resp_rand;
    uint8_t iocap[3];
    uint8_t calc[16];

    smp_get_addrs(ble, &ia, &it, &ra, &rt);
    if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_INIT) {
        init_rand = ble->smp.rand_loc;
        resp_rand = ble->smp.rand_peer;
        iocap[0] = ble->smp.pres[1];
        iocap[1] = 0u;
        iocap[2] = ble->smp.pres[3];
    } else {
        init_rand = ble->smp.rand_peer;
        resp_rand = ble->smp.rand_loc;
        iocap[0] = ble->smp.preq[1];
        iocap[1] = 0u;
        iocap[2] = ble->smp.preq[3];
    }
    smp_f6(ble->smp.mackey, init_rand, resp_rand, ble->smp.rand_peer,
           iocap, it, ia, rt, ra, calc);
    return (uint8_t)(memcmp(calc, peer, 16) == 0);
}

/* 收到对端随机数后的分支处理。 */
static void smp_on_random_done(arktcp_ble_t *ble)
{
    if (ble->smp.method == SMP_M_PASSKEY && ble->smp.lesc != 0u) {
        if (++ble->smp.round < SMP_PASSKEY_ROUNDS) {
            smp_send_confirm(ble,
                             (uint8_t)(0x80u |
                                       ((ble->smp.passkey >>
                                         (ble->smp.round % 20u)) & 1u)));
            smp_set_deadline(ble, SMP_ST_WAIT_CONFIRM);
            return;
        }
    }
    if (ble->smp.lesc != 0u) {
        if (ble->smp.method == SMP_M_NUM_CMP) {
            const uint8_t *iu;
            const uint8_t *ru;

            const uint8_t *xu;
            const uint8_t *yu;

            if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_INIT) {
                iu = ble->smp.pub_loc;
                ru = ble->smp.pub_peer;
                xu = ble->smp.rand_loc;
                yu = ble->smp.rand_peer;
            } else {
                iu = ble->smp.pub_peer;
                ru = ble->smp.pub_loc;
                xu = ble->smp.rand_peer;
                yu = ble->smp.rand_loc;
            }
            ble->smp.numcmp = smp_g2(iu, ru, xu, yu);
            smp_set_deadline(ble, SMP_ST_WAIT_PASSKEY);
            if (ble->cb.on_smp_passkey != NULL) {
                ble->cb.on_smp_passkey(ble->cb_arg, ble->smp.handle,
                                       ble->smp.numcmp, 1u);
            }
            return;
        }
        smp_lesc_finish(ble);
        return;
    }
    /* Legacy：STK = s1(TK, Srand, Mrand)。 */
    {
        const uint8_t *sr;
        const uint8_t *mr;

        if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_INIT) {
            sr = ble->smp.rand_peer;
            mr = ble->smp.rand_loc;
        } else {
            sr = ble->smp.rand_loc;
            mr = ble->smp.rand_peer;
        }
        smp_s1(ble->smp.tk, sr, mr, ble->smp.ltk);
    }
    ble->smp.have_ltk = 1u;
    memset(ble->smp.ediv, 0, 2);
    memset(ble->smp.rand_ltk, 0, 8);
    smp_distribute_keys(ble);
    smp_complete(ble);
}

static void smp_start_auth(arktcp_ble_t *ble)
{
    ble->smp.method = smp_select_method(ble);
    smp_gen_local_keys(ble);
    ble->smp.round = 0u;
    ble->smp.npcfm = 0u;
    ble->smp.nprnd = 0u;

    if (ble->smp.method == SMP_M_PASSKEY) {
        if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_INIT) {
            /* 发起者按 IO 能力决定展示还是输入。 */
            ble->smp.passkey_req = 1u;
            smp_set_deadline(ble, SMP_ST_WAIT_PASSKEY);
            if (ble->cb.on_smp_passkey != NULL) {
                ble->cb.on_smp_passkey(ble->cb_arg, ble->smp.handle, 0u, 0u);
            }
            return;
        }
        ble->smp.passkey_req = 1u;
        smp_set_deadline(ble, SMP_ST_WAIT_PASSKEY);
        if (ble->cb.on_smp_passkey != NULL) {
            ble->cb.on_smp_passkey(ble->cb_arg, ble->smp.handle, 0u, 0u);
        }
        return;
    }

    if (!ble->smp.lesc) {
        memset(ble->smp.tk, 0, 16);
    }
    if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_INIT) {
        smp_send_confirm(ble, 0u);
        smp_set_deadline(ble, SMP_ST_WAIT_CONFIRM);
    } else {
        smp_set_deadline(ble, SMP_ST_WAIT_CONFIRM);
    }
}

/* ---------------------------------------------------------------- */
/* 接收处理                                                          */
/* ---------------------------------------------------------------- */

static void smp_on_pairing_req(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    uint8_t rsp[7];

    if (len < 7u) {
        return;
    }
    memcpy(ble->smp.preq, p, 7);
    ble->smp.role = ARKTCP_BLE_SMP_ROLE_RESP;
    ble->smp.peer_io_cap = p[1];
    ble->smp.peer_auth = p[3];
    ble->smp.peer_max_key = p[4];
    ble->smp.peer_init_keys = p[5];
    ble->smp.peer_resp_keys = p[6];
    ble->smp.io_cap = ble->smp.cfg.io_cap;
    ble->smp.auth = ble->smp.cfg.auth_req;
    ble->smp.lesc = (uint8_t)(((ble->smp.peer_auth & ble->smp.auth) &
                               ARKTCP_BLE_SMP_AUTH_SC) ? 1u : 0u);
    ble->smp.key_size = (uint8_t)((ble->smp.cfg.max_key_size <
                                   ble->smp.peer_max_key)
                                      ? ble->smp.cfg.max_key_size
                                      : ble->smp.peer_max_key);
    if (ble->smp.key_size > 16u) {
        ble->smp.key_size = 16u;
    }
    if (ble->smp.key_size < 7u) {
        smp_fail(ble, ARKTCP_BLE_SMP_ERR_KEY_SIZE);
        return;
    }
    ble->smp.loc_keys = ble->smp.cfg.resp_keys;
    ble->smp.peer_keys = ble->smp.peer_init_keys;

    rsp[0] = ARKTCP_BLE_SMP_PAIRING_RSP;
    rsp[1] = ble->smp.cfg.io_cap;
    rsp[2] = 0u;
    rsp[3] = ble->smp.cfg.auth_req;
    rsp[4] = ble->smp.cfg.max_key_size;
    rsp[5] = ble->smp.cfg.init_keys;
    rsp[6] = ble->smp.cfg.resp_keys;
    memcpy(ble->smp.pres, rsp, 7);
    (void)smp_send(ble, rsp, 7u);

    if (ble->smp.lesc != 0u) {
        smp_set_deadline(ble, SMP_ST_WAIT_PUBKEY);
    } else {
        smp_start_auth(ble);
    }
}

static void smp_on_pairing_rsp(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    if (len < 7u || ble->smp.state != SMP_ST_WAIT_RSP) {
        return;
    }
    memcpy(ble->smp.pres, p, 7);
    ble->smp.peer_io_cap = p[1];
    ble->smp.peer_auth = p[3];
    ble->smp.peer_max_key = p[4];
    ble->smp.peer_init_keys = p[5];
    ble->smp.peer_resp_keys = p[6];
    ble->smp.lesc = (uint8_t)(((ble->smp.peer_auth & ble->smp.auth) &
                               ARKTCP_BLE_SMP_AUTH_SC) ? 1u : 0u);
    ble->smp.key_size = (uint8_t)((ble->smp.cfg.max_key_size <
                                   ble->smp.peer_max_key)
                                      ? ble->smp.cfg.max_key_size
                                      : ble->smp.peer_max_key);
    if (ble->smp.key_size > 16u) {
        ble->smp.key_size = 16u;
    }
    ble->smp.loc_keys = ble->smp.cfg.init_keys;
    ble->smp.peer_keys = ble->smp.peer_resp_keys;

    if (ble->smp.lesc != 0u) {
        if (smp_gen_keypair(ble) != 0) {
            smp_fail(ble, ARKTCP_BLE_SMP_ERR_UNSPEC);
            return;
        }
        (void)smp_send_pubkey(ble);
        smp_set_deadline(ble, SMP_ST_WAIT_PUBKEY);
    } else {
        smp_start_auth(ble);
    }
}

static void smp_on_public_key(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    uint8_t be[64];

    if (len < 65u) {
        return;
    }
    memcpy(ble->smp.pub_peer, p + 1, 64);
    rev_copy(be, p + 1, 32);
    rev_copy(be + 32, p + 33, 32);
    if (arktcp_p256_valid_pub(be) == 0) {
        smp_fail(ble, ARKTCP_BLE_SMP_ERR_INVALID_PARAM);
        return;
    }
    if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_RESP) {
        /* 响应者收到发起者公钥后才发送自己的公钥。 */
        if (smp_gen_keypair(ble) != 0) {
            smp_fail(ble, ARKTCP_BLE_SMP_ERR_UNSPEC);
            return;
        }
        (void)smp_send_pubkey(ble);
    }
    smp_derive_dhkey(ble);
    if (ble->smp.busy == 0u) {
        return;             /* 派生失败已回调 */
    }
    smp_start_auth(ble);
}

static void smp_on_confirm(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    uint8_t pdu[17];

    if (len < 17u) {
        return;
    }
    memcpy(ble->smp.confirm_peer, p + 1, 16);
    ble->smp.npcfm = 1u;

    if (ble->smp.method == SMP_M_PASSKEY && ble->smp.lesc != 0u) {
        /* LESC passkey：收到对端 confirm 后发出本轮随机数。 */
        if (ble->smp.state == SMP_ST_WAIT_CONFIRM) {
            pdu[0] = ARKTCP_BLE_SMP_PAIRING_RANDOM;
            memcpy(pdu + 1, ble->smp.rand_loc, 16);
            (void)smp_send(ble, pdu, 17u);
            smp_set_deadline(ble, SMP_ST_WAIT_RANDOM);
        }
        return;
    }

    if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_INIT) {
        /* 发起者：收到响应者确认后发送自己的随机数。 */
        pdu[0] = ARKTCP_BLE_SMP_PAIRING_RANDOM;
        memcpy(pdu + 1, ble->smp.rand_loc, 16);
        (void)smp_send(ble, pdu, 17u);
        smp_set_deadline(ble, SMP_ST_WAIT_RANDOM);
    } else {
        smp_send_confirm(ble, 0u);
        smp_set_deadline(ble, SMP_ST_WAIT_RANDOM);
    }
}

static void smp_on_random(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    uint8_t pdu[17];

    if (len < 17u) {
        return;
    }
    memcpy(ble->smp.rand_peer, p + 1, 16);
    ble->smp.nprnd = 1u;

    if (ble->smp.method == SMP_M_PASSKEY && ble->smp.lesc != 0u) {
        uint8_t z;

        if (ble->smp.npcfm == 0u) {
            return;         /* 等待对端确认一起校验 */
        }
        z = (uint8_t)(0x80u |
                      ((ble->smp.passkey >> (ble->smp.round % 20u)) & 1u));
        if (!smp_verify_peer_confirm(ble, z)) {
            smp_fail(ble, ARKTCP_BLE_SMP_ERR_CONFIRM);
            return;
        }
        ble->smp.npcfm = 0u;
        ble->smp.nprnd = 0u;
        smp_on_random_done(ble);
        return;
    }

    if (!smp_verify_peer_confirm(ble, 0u)) {
        smp_fail(ble, ARKTCP_BLE_SMP_ERR_CONFIRM);
        return;
    }
    if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_RESP) {
        /* 响应者：校验通过后发送自己的随机数。 */
        pdu[0] = ARKTCP_BLE_SMP_PAIRING_RANDOM;
        memcpy(pdu + 1, ble->smp.rand_loc, 16);
        (void)smp_send(ble, pdu, 17u);
    }
    smp_on_random_done(ble);
}

static void smp_on_dhkey_check(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    if (len < 17u) {
        return;
    }
    if (!smp_check_peer_dhkey(ble, p + 1)) {
        smp_fail(ble, ARKTCP_BLE_SMP_ERR_DHKEY_CHECK);
        return;
    }
    if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_RESP) {
        const uint8_t *ia;
        const uint8_t *ra;
        uint8_t it;
        uint8_t rt;
        uint8_t iocap[3];
        uint8_t check[16];
        uint8_t pdu[17];
        uint8_t *init_rand;
        uint8_t *resp_rand;

        smp_get_addrs(ble, &ia, &it, &ra, &rt);
        init_rand = ble->smp.rand_peer;
        resp_rand = ble->smp.rand_loc;
        iocap[0] = ble->smp.pres[1];
        iocap[1] = 0u;
        iocap[2] = ble->smp.pres[3];
        smp_f6(ble->smp.mackey, init_rand, resp_rand, ble->smp.rand_loc,
               iocap, it, ia, rt, ra, check);
        pdu[0] = ARKTCP_BLE_SMP_DHKEY_CHECK;
        memcpy(pdu + 1, check, 16);
        (void)smp_send(ble, pdu, 17u);
    }
    smp_distribute_keys(ble);
    smp_complete(ble);
}

static void smp_on_key_pdu(arktcp_ble_t *ble, const uint8_t *p, uint16_t len)
{
    switch (p[0]) {
    case ARKTCP_BLE_SMP_ENCRYPTION_INFO:
        if (len >= 17u) {
            memcpy(ble->smp.ltk, p + 1, 16);
            ble->smp.have_ltk = 1u;
        }
        break;
    case ARKTCP_BLE_SMP_MASTER_IDENT:
        if (len >= 11u) {
            memcpy(ble->smp.ediv, p + 1, 2);
            memcpy(ble->smp.rand_ltk, p + 3, 8);
        }
        break;
    case ARKTCP_BLE_SMP_IDENTITY_INFO:
        if (len >= 17u) {
            memcpy(ble->smp.irk, p + 1, 16);
            ble->smp.have_irk = 1u;
        }
        break;
    case ARKTCP_BLE_SMP_IDENTITY_ADDR:
        if (len >= 8u) {
            ble->smp.peer_addr_type = p[1];
            memcpy(ble->smp.peer_addr, p + 2, 6);
        }
        break;
    case ARKTCP_BLE_SMP_SIGNING_INFO:
        if (len >= 17u) {
            memcpy(ble->smp.csrk, p + 1, 16);
            ble->smp.have_csrk = 1u;
        }
        break;
    default:
        break;
    }
}

/* 配对完成后到达的密钥分发 PDU：更新已有绑定的对端密钥。 */
static void smp_late_key(arktcp_ble_t *ble, uint16_t handle,
                         const uint8_t *pdu, uint16_t len)
{
    arktcp_ble_conn_t *c = arktcp_ble_conn_by_handle(ble, handle);
    arktcp_ble_bond_t *b = NULL;
    uint8_t i;

    if (c == NULL) {
        return;
    }
    for (i = 0u; i < ble->bond_count; i++) {
        if (memcmp(ble->bonds[i].addr, c->addr, ARKTCP_BLE_ADDR_LEN) == 0 &&
            ble->bonds[i].addr_type == c->addr_type) {
            b = &ble->bonds[i];
            break;
        }
    }
    if (b == NULL) {
        return;
    }
    memcpy(ble->smp.ltk, b->ltk, 16);
    memcpy(ble->smp.ediv, b->ediv, 2);
    memcpy(ble->smp.rand_ltk, b->rand, 8);
    memcpy(ble->smp.irk, b->irk, 16);
    memcpy(ble->smp.csrk, b->csrk, 16);
    ble->smp.have_ltk = b->have_ltk;
    ble->smp.have_irk = b->have_irk;
    ble->smp.have_csrk = b->have_csrk;
    smp_on_key_pdu(ble, pdu, len);
    memcpy(b->ltk, ble->smp.ltk, 16);
    memcpy(b->ediv, ble->smp.ediv, 2);
    memcpy(b->rand, ble->smp.rand_ltk, 8);
    memcpy(b->irk, ble->smp.irk, 16);
    memcpy(b->csrk, ble->smp.csrk, 16);
    b->have_ltk = ble->smp.have_ltk;
    b->have_irk = ble->smp.have_irk;
    b->have_csrk = ble->smp.have_csrk;
}

void arktcp_ble_smp_rx(arktcp_ble_t *ble, uint16_t handle,
                       const uint8_t *pdu, uint16_t len)
{
    if (ble == NULL || pdu == NULL || len < 1u) {
        return;
    }
    if (ble->smp.busy == 0u) {
        if (pdu[0] >= ARKTCP_BLE_SMP_ENCRYPTION_INFO &&
            pdu[0] <= ARKTCP_BLE_SMP_SIGNING_INFO) {
            smp_late_key(ble, handle, pdu, len);
            return;
        }
        if (pdu[0] != ARKTCP_BLE_SMP_PAIRING_REQ) {
            return;
        }
        if (ble->smp.configured == 0u) {
            return;
        }
        arktcp_ble_conn_t *pc = arktcp_ble_conn_by_handle(ble, handle);

        ble->smp.busy = 1u;
        ble->smp.handle = handle;
        ble->smp.failed = 0u;
        ble->smp.method = SMP_M_JUST_WORKS;
        if (pc != NULL) {
            ble->smp.peer_addr_type = pc->addr_type;
            memcpy(ble->smp.peer_addr, pc->addr, ARKTCP_BLE_ADDR_LEN);
        }
    }
    if (ble->smp.handle != handle) {
        return;
    }

    switch (pdu[0]) {
    case ARKTCP_BLE_SMP_PAIRING_REQ:
        smp_on_pairing_req(ble, pdu, len);
        break;
    case ARKTCP_BLE_SMP_PAIRING_RSP:
        smp_on_pairing_rsp(ble, pdu, len);
        break;
    case ARKTCP_BLE_SMP_PAIRING_CONFIRM:
        smp_on_confirm(ble, pdu, len);
        break;
    case ARKTCP_BLE_SMP_PAIRING_RANDOM:
        smp_on_random(ble, pdu, len);
        break;
    case ARKTCP_BLE_SMP_PAIRING_FAILED:
        if (ble->cb.on_smp_failed != NULL) {
            ble->cb.on_smp_failed(ble->cb_arg, handle,
                                  (uint8_t)(len > 1u ? pdu[1] : 0u));
        }
        smp_finish(ble);
        break;
    case ARKTCP_BLE_SMP_PUBLIC_KEY:
        smp_on_public_key(ble, pdu, len);
        break;
    case ARKTCP_BLE_SMP_DHKEY_CHECK:
        smp_on_dhkey_check(ble, pdu, len);
        break;
    case ARKTCP_BLE_SMP_ENCRYPTION_INFO:
    case ARKTCP_BLE_SMP_MASTER_IDENT:
    case ARKTCP_BLE_SMP_IDENTITY_INFO:
    case ARKTCP_BLE_SMP_IDENTITY_ADDR:
    case ARKTCP_BLE_SMP_SIGNING_INFO:
        smp_on_key_pdu(ble, pdu, len);
        break;
    default:
        smp_fail(ble, ARKTCP_BLE_SMP_ERR_CMD_NSUP);
        break;
    }
}

void arktcp_ble_smp_enc_change(arktcp_ble_t *ble, uint16_t handle,
                               uint8_t status, uint8_t enabled)
{
    arktcp_ble_conn_t *c = arktcp_ble_conn_by_handle(ble, handle);

    if (c == NULL) {
        return;
    }
    if (status == 0u && enabled != 0u) {
        c->encrypted = 1u;
        if (ble->smp.busy != 0u && ble->smp.handle == handle) {
            smp_finish(ble);
        }
    } else if (status != 0u) {
        if (ble->cb.on_smp_failed != NULL) {
            ble->cb.on_smp_failed(ble->cb_arg, handle,
                                  ARKTCP_BLE_SMP_ERR_UNSPEC);
        }
        if (ble->smp.handle == handle) {
            smp_finish(ble);
        }
    }
}

void arktcp_ble_smp_link_lost(arktcp_ble_t *ble, uint16_t handle)
{
    if (ble->smp.busy != 0u && ble->smp.handle == handle) {
        smp_finish(ble);
    }
}

void arktcp_ble_smp_tmr(arktcp_ble_t *ble, uint32_t now_ms)
{
    if (ble->smp.busy == 0u) {
        return;
    }
    if ((int32_t)(now_ms - ble->smp.deadline_ms) >= 0) {
        uint16_t h = ble->smp.handle;

        smp_finish(ble);
        if (ble->cb.on_smp_failed != NULL) {
            ble->cb.on_smp_failed(ble->cb_arg, h,
                                  ARKTCP_BLE_SMP_ERR_UNSPEC);
        }
    }
}

/* ---------------------------------------------------------------- */
/* 对外 API                                                          */
/* ---------------------------------------------------------------- */

arktcp_err_t arktcp_ble_smp_setup(arktcp_ble_t *ble,
                                  const arktcp_ble_smp_cfg_t *cfg)
{
    if (ble == NULL || cfg == NULL) {
        return ARKTCP_ERR_VAL;
    }
    ble->smp.cfg = *cfg;
    if (ble->smp.cfg.max_key_size == 0u || ble->smp.cfg.max_key_size > 16u) {
        ble->smp.cfg.max_key_size = 16u;
    }
    if (ble->smp.cfg.max_key_size < 7u) {
        ble->smp.cfg.max_key_size = 7u;
    }
    ble->smp.configured = 1u;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_ble_smp_pair(arktcp_ble_t *ble, uint16_t handle)
{
    uint8_t pdu[7];
    arktcp_ble_conn_t *c;

    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (ble->smp.configured == 0u) {
        return ARKTCP_ERR_USE;
    }
    if (ble->smp.busy != 0u) {
        return ARKTCP_ERR_INPROGRESS;
    }
    c = arktcp_ble_conn_by_handle(ble, handle);
    if (c == NULL) {
        return ARKTCP_ERR_CONN;
    }
    memset(&ble->smp.confirm_loc, 0, 16);
    memset(ble->smp.confirm_peer, 0, 16);
    memset(ble->smp.mackey, 0, 16);
    memset(ble->smp.ltk, 0, 16);
    memset(ble->smp.dhkey, 0, 32);
    memset(ble->smp.irk, 0, 16);
    memset(ble->smp.csrk, 0, 16);
    ble->smp.have_ltk = 0u;
    ble->smp.have_irk = 0u;
    ble->smp.have_csrk = 0u;
    ble->smp.passkey_req = 0u;
    ble->smp.numcmp = 0u;
    ble->smp.busy = 1u;
    ble->smp.failed = 0u;
    ble->smp.role = ARKTCP_BLE_SMP_ROLE_INIT;
    ble->smp.handle = handle;
    ble->smp.io_cap = ble->smp.cfg.io_cap;
    ble->smp.auth = ble->smp.cfg.auth_req;
    ble->smp.lesc = (uint8_t)((ble->smp.auth & ARKTCP_BLE_SMP_AUTH_SC) ? 1u : 0u);
    ble->smp.loc_keys = ble->smp.cfg.init_keys;
    ble->smp.peer_addr_type = c->addr_type;
    memcpy(ble->smp.peer_addr, c->addr, ARKTCP_BLE_ADDR_LEN);

    pdu[0] = ARKTCP_BLE_SMP_PAIRING_REQ;
    pdu[1] = ble->smp.cfg.io_cap;
    pdu[2] = 0u;
    pdu[3] = ble->smp.cfg.auth_req;
    pdu[4] = ble->smp.cfg.max_key_size;
    pdu[5] = ble->smp.cfg.init_keys;
    pdu[6] = ble->smp.cfg.resp_keys;
    memcpy(ble->smp.preq, pdu, 7);
    smp_set_deadline(ble, SMP_ST_WAIT_RSP);
    return smp_send(ble, pdu, 7u);
}

arktcp_err_t arktcp_ble_smp_passkey(arktcp_ble_t *ble, uint32_t passkey)
{
    if (ble == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (ble->smp.busy == 0u || ble->smp.state != SMP_ST_WAIT_PASSKEY) {
        return ARKTCP_ERR_USE;
    }
    if (passkey > 999999u) {
        return ARKTCP_ERR_VAL;
    }
    if (ble->smp.numcmp != 0u) {
        /* 数值比较：用户确认值必须与显示值一致。 */
        if (passkey != ble->smp.numcmp) {
            smp_fail(ble, ARKTCP_BLE_SMP_ERR_NUMERIC_CMP);
            return ARKTCP_ERR_VAL;
        }
        smp_lesc_finish(ble);
        return ARKTCP_ERR_OK;
    }
    ble->smp.passkey = passkey;
    ble->smp.passkey_req = 0u;
    if (ble->smp.lesc == 0u) {
        memset(ble->smp.tk, 0, 16);
        ble->smp.tk[0] = (uint8_t)passkey;
        ble->smp.tk[1] = (uint8_t)(passkey >> 8);
        ble->smp.tk[2] = (uint8_t)(passkey >> 16);
        ble->smp.tk[3] = (uint8_t)(passkey >> 24);
        if (ble->smp.role == ARKTCP_BLE_SMP_ROLE_INIT) {
            smp_send_confirm(ble, 0u);
            smp_set_deadline(ble, SMP_ST_WAIT_CONFIRM);
        } else {
            smp_set_deadline(ble, SMP_ST_WAIT_CONFIRM);
        }
        return ARKTCP_ERR_OK;
    }
    /* LESC passkey：按位分 20 轮。 */
    ble->smp.round = 0u;
    ble->smp.npcfm = 0u;
    ble->smp.nprnd = 0u;
    smp_send_confirm(ble, (uint8_t)(0x80u | (passkey & 1u)));
    smp_set_deadline(ble, SMP_ST_WAIT_CONFIRM);
    return ARKTCP_ERR_OK;
}

void arktcp_ble_smp_cancel(arktcp_ble_t *ble)
{
    if (ble == NULL || ble->smp.busy == 0u) {
        return;
    }
    smp_fail(ble, ARKTCP_BLE_SMP_ERR_UNSPEC);
}

uint8_t arktcp_ble_smp_busy(const arktcp_ble_t *ble)
{
    return (ble == NULL) ? 0u : ble->smp.busy;
}

uint8_t arktcp_ble_bond_count(const arktcp_ble_t *ble)
{
    return (ble == NULL) ? 0u : ble->bond_count;
}

const arktcp_ble_bond_t *arktcp_ble_bond_get(const arktcp_ble_t *ble,
                                             uint8_t index)
{
    if (ble == NULL || index >= ble->bond_count) {
        return NULL;
    }
    return &ble->bonds[index];
}

const arktcp_ble_bond_t *arktcp_ble_bond_find(const arktcp_ble_t *ble,
                                              const uint8_t addr[6],
                                              uint8_t addr_type)
{
    uint8_t i;

    if (ble == NULL || addr == NULL) {
        return NULL;
    }
    for (i = 0u; i < ble->bond_count; i++) {
        if (ble->bonds[i].addr_type == addr_type &&
            memcmp(ble->bonds[i].addr, addr, ARKTCP_BLE_ADDR_LEN) == 0) {
            return &ble->bonds[i];
        }
    }
    return NULL;
}

void arktcp_ble_bond_clear(arktcp_ble_t *ble)
{
    if (ble == NULL) {
        return;
    }
    memset(ble->bonds, 0, sizeof(ble->bonds));
    ble->bond_count = 0u;
}

#else /* !ARKTCP_CFG_BLE_SMP */

typedef int arktcp_ble_smp_unused_t;

#endif /* ARKTCP_CFG_BLE_SMP */

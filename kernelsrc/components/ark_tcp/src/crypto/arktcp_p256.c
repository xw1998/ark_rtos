/**
* @file arktcp_p256.c
* @brief NIST P-256（secp256r1）椭圆曲线标量乘与 ECDH，供 BLE LE Secure
*        Connections 的 ECDH 阶段使用（Bluetooth Core 5.x Vol 3 Part H）。
*
* 实现要点：
*   - 8×32 位小端 limb 表示，Montgomery 乘法（p 的最低位为 2^32-1，
*     故 n0' = 1，化简为最朴素的 CIOS 归约）；
*   - Jacobian 坐标点加/倍点，a = -3 的标准公式；
*   - 标量乘为从高位到低位的 double-and-add，曲线运算全部在 Montgomery
*     域内完成，最后输出时转回普通域；
*   - 纯 C99、无动态内存、无浮点；不追求常量时间（本实现用于主机侧配对，
*     若需抗侧信道请替换为固定基点的常量时间实现）。
*/
#include "arktcp_crypto.h"
#include "arktcp_util.h"

#if ARKTCP_CFG_CRYPTO

#include <string.h>

/* ---------------------------------------------------------------- */
/* 曲线常量                                                          */
/* ---------------------------------------------------------------- */

/** p = 2^256 - 2^224 + 2^192 + 2^96 - 1。 */
static const uint32_t c_p[8] = {
    0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000001u, 0xFFFFFFFFu
};

/** 阶 n。 */
static const uint32_t c_n[8] = {
    0xFC632551u, 0xF3B9CAC2u, 0xA7179E84u, 0xBCE6FAADu,
    0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu
};

/** R^2 mod p（Montgomery 域转换用）。 */
static const uint32_t c_r2[8] = {
    0x00000003u, 0x00000000u, 0xFFFFFFFFu, 0xFFFFFFFBu,
    0xFFFFFFFEu, 0xFFFFFFFFu, 0xFFFFFFFDu, 0x00000004u
};

/** 曲线参数 b。 */
static const uint32_t c_b[8] = {
    0x27D2604Bu, 0x3BCE3C3Eu, 0xCC53B0F6u, 0x651D06B0u,
    0x769886BCu, 0xB3EBBD55u, 0xAA3A93E7u, 0x5AC635D8u
};

/** 基点 G。 */
static const uint32_t c_gx[8] = {
    0xD898C296u, 0xF4A13945u, 0x2DEB33A0u, 0x77037D81u,
    0x63A440F2u, 0xF8BCE6E5u, 0xE12C4247u, 0x6B17D1F2u
};
static const uint32_t c_gy[8] = {
    0x37BF51F5u, 0xCBB64068u, 0x6B315ECEu, 0x2BCE3357u,
    0x7C0F9E16u, 0x8EE7EB4Au, 0xFE1A7F9Bu, 0x4FE342E2u
};

/* ---------------------------------------------------------------- */
/* 域运算                                                            */
/* ---------------------------------------------------------------- */

typedef struct {
    uint32_t v[8];
} fe_t;

static void fe_zero(fe_t *r)
{
    memset(r->v, 0, sizeof(r->v));
}

/** Montgomery 域的单位元（普通值 1 = R mod p）。 */
static void fe_one(fe_t *r)
{
    static const uint32_t c_r[8] = {
        0x00000001u, 0x00000000u, 0x00000000u, 0xFFFFFFFFu,
        0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFEu, 0x00000000u
    };
    memcpy(r->v, c_r, sizeof(r->v));
}

static int fe_is_zero(const fe_t *a)
{
    uint32_t acc = 0;
    uint8_t i;
    for (i = 0; i < 8u; i++) {
        acc |= a->v[i];
    }
    return acc == 0u;
}

static int fe_equal(const fe_t *a, const fe_t *b)
{
    return memcmp(a->v, b->v, sizeof(a->v)) == 0;
}

/** a >= b ? */
static int fe_ge(const uint32_t a[8], const uint32_t b[8])
{
    int i;
    for (i = 7; i >= 0; i--) {
        if (a[i] > b[i]) {
            return 1;
        }
        if (a[i] < b[i]) {
            return 0;
        }
    }
    return 1;
}

/** 9-limb 值（t[8] 为最高溢出位）模 p 归约。 */
static void fe_reduce9(fe_t *r, const uint32_t t[9])
{
    uint64_t borrow = 0;
    uint8_t i;

    for (i = 0; i < 8u; i++) {
        r->v[i] = t[i];
    }
    /* t[8] 至多 1，值 < 2^256 + p，一次减法足够 */
    if (t[8] != 0u || fe_ge(r->v, c_p)) {
        for (i = 0; i < 8u; i++) {
            uint64_t d = (uint64_t)r->v[i] - (uint64_t)c_p[i] - borrow;
            r->v[i] = (uint32_t)d;
            borrow = (d >> 32) & 1u;
        }
    }
}

/** Montgomery 乘法：r = a * b * 2^-256 mod p。 */
static void fe_mul(fe_t *r, const fe_t *a, const fe_t *b)
{
    uint32_t t[18];
    uint32_t uv_carry;
    uint64_t uv;
    uint8_t i;
    uint8_t j;
    uint32_t k;

    memset(t, 0, sizeof(t));
    /* 512 位乘积 */
    for (i = 0; i < 8u; i++) {
        uint64_t carry = 0;
        for (j = 0; j < 8u; j++) {
            uv = (uint64_t)t[i + j] + (uint64_t)a->v[j] * b->v[i] + carry;
            t[i + j] = (uint32_t)uv;
            carry = uv >> 32;
        }
        t[i + 8u] = (uint32_t)carry;
    }
    /* Montgomery 归约（n0' = 1） */
    for (i = 0; i < 8u; i++) {
        uint32_t u = t[i];
        uint64_t carry = 0;
        for (j = 0; j < 8u; j++) {
            uv = (uint64_t)t[i + j] + (uint64_t)u * c_p[j] + carry;
            t[i + j] = (uint32_t)uv;
            carry = uv >> 32;
        }
        k = (uint32_t)i + 8u;
        uv_carry = (uint32_t)carry;
        while (uv_carry != 0u) {
            uv = (uint64_t)t[k] + uv_carry;
            t[k] = (uint32_t)uv;
            uv_carry = (uint32_t)(uv >> 32);
            k++;
        }
    }
    {
        uint32_t out[9];
        for (i = 0; i < 8u; i++) {
            out[i] = t[8u + i];
        }
        out[8] = t[16];
        fe_reduce9(r, out);
    }
}

static void fe_add(fe_t *r, const fe_t *a, const fe_t *b)
{
    uint32_t t[9];
    uint64_t carry = 0;
    uint8_t i;
    for (i = 0; i < 8u; i++) {
        uint64_t s = (uint64_t)a->v[i] + b->v[i] + carry;
        t[i] = (uint32_t)s;
        carry = s >> 32;
    }
    t[8] = (uint32_t)carry;
    fe_reduce9(r, t);
}

static void fe_sub(fe_t *r, const fe_t *a, const fe_t *b)
{
    uint64_t borrow = 0;
    uint8_t i;
    for (i = 0; i < 8u; i++) {
        uint64_t d = (uint64_t)a->v[i] - b->v[i] - borrow;
        r->v[i] = (uint32_t)d;
        borrow = (d >> 32) & 1u;
    }
    if (borrow != 0u) {
        uint64_t carry = 0;
        for (i = 0; i < 8u; i++) {
            uint64_t s = (uint64_t)r->v[i] + c_p[i] + carry;
            r->v[i] = (uint32_t)s;
            carry = s >> 32;
        }
    }
}

static void fe_sqr(fe_t *r, const fe_t *a)
{
    fe_mul(r, a, a);
}

/** 普通域 -> Montgomery 域。 */
static void to_mont(fe_t *r, const uint32_t in[8])
{
    fe_t a;
    fe_t r2;
    memcpy(a.v, in, sizeof(a.v));
    memcpy(r2.v, c_r2, sizeof(r2.v));
    fe_mul(r, &a, &r2);
}

/** Montgomery 域 -> 普通域。 */
static void from_mont(uint32_t out[8], const fe_t *a)
{
    fe_t one;
    fe_t tmp;
    fe_zero(&one);
    one.v[0] = 1u;
    fe_mul(&tmp, a, &one);
    memcpy(out, tmp.v, sizeof(tmp.v));
}

/** 模逆：r = a^(p-2) mod p（a 必须非零）。 */
static void fe_inv(fe_t *r, const fe_t *a)
{
    static const uint32_t c_pm2[8] = {
        0xFFFFFFFDu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x00000000u,
        0x00000000u, 0x00000000u, 0x00000001u, 0xFFFFFFFFu
    };
    fe_t base;
    fe_t acc;
    int i;

    base = *a;
    fe_one(&acc);
    for (i = 255; i >= 0; i--) {
        fe_sqr(&acc, &acc);
        if (((c_pm2[i / 32] >> (i % 32)) & 1u) != 0u) {
            fe_mul(&acc, &acc, &base);
        }
    }
    *r = acc;
}

/* ---------------------------------------------------------------- */
/* 点运算（Jacobian，Montgomery 域）                                 */
/* ---------------------------------------------------------------- */

typedef struct {
    fe_t x;
    fe_t y;
    fe_t z;
} point_t;

static void point_set_inf(point_t *p)
{
    fe_zero(&p->x);
    fe_zero(&p->y);
    fe_zero(&p->z);
}

static void point_double(point_t *r, const point_t *p)
{
    fe_t a;
    fe_t b;
    fe_t c;
    fe_t d;
    fe_t e;
    fe_t f;
    fe_t t;
    fe_t z4;
    fe_t x3;
    fe_t y3;
    fe_t z3;

    if (fe_is_zero(&p->z) || fe_is_zero(&p->y)) {
        point_set_inf(r);
        return;
    }
    fe_sqr(&a, &p->x);              /* A = X^2 */
    fe_sqr(&b, &p->y);              /* B = Y^2 */
    fe_sqr(&c, &b);                 /* C = B^2 */
    fe_add(&t, &p->x, &b);          /* X + B */
    fe_sqr(&t, &t);
    fe_sub(&t, &t, &a);
    fe_sub(&t, &t, &c);
    fe_add(&d, &t, &t);             /* D = 2*((X+B)^2 - A - C) */
    fe_add(&e, &a, &a);
    fe_add(&e, &e, &a);             /* 3A */
    fe_sqr(&z4, &p->z);
    fe_sqr(&z4, &z4);               /* Z^4 */
    fe_add(&t, &z4, &z4);
    fe_add(&t, &t, &z4);            /* 3Z^4 */
    fe_sub(&e, &e, &t);             /* E = 3A - 3Z^4（a = -3） */
    fe_sqr(&f, &e);                 /* F = E^2 */
    fe_sub(&x3, &f, &d);
    fe_sub(&x3, &x3, &d);           /* X3 = F - 2D */
    fe_sub(&t, &d, &x3);
    fe_mul(&y3, &e, &t);
    fe_add(&t, &c, &c);
    fe_add(&t, &t, &t);
    fe_add(&t, &t, &t);             /* 8C */
    fe_sub(&y3, &y3, &t);
    fe_mul(&z3, &p->y, &p->z);
    fe_add(&z3, &z3, &z3);          /* Z3 = 2YZ */

    r->x = x3;
    r->y = y3;
    r->z = z3;
}

static void point_add(point_t *r, const point_t *p, const point_t *q)
{
    fe_t z1z1;
    fe_t z2z2;
    fe_t u1;
    fe_t u2;
    fe_t s1;
    fe_t s2;
    fe_t h;
    fe_t rr;
    fe_t h2;
    fe_t h3;
    fe_t v;
    fe_t t;
    fe_t x3;
    fe_t y3;
    fe_t z3;

    if (fe_is_zero(&p->z)) {
        *r = *q;
        return;
    }
    if (fe_is_zero(&q->z)) {
        *r = *p;
        return;
    }
    fe_sqr(&z1z1, &p->z);
    fe_sqr(&z2z2, &q->z);
    fe_mul(&u1, &p->x, &z2z2);
    fe_mul(&u2, &q->x, &z1z1);
    fe_mul(&s1, &p->y, &q->z);
    fe_mul(&s1, &s1, &z2z2);
    fe_mul(&s2, &q->y, &p->z);
    fe_mul(&s2, &s2, &z1z1);
    fe_sub(&h, &u2, &u1);
    fe_sub(&rr, &s2, &s1);
    if (fe_is_zero(&h)) {
        if (fe_is_zero(&rr)) {
            point_double(r, p);
        } else {
            point_set_inf(r);
        }
        return;
    }
    fe_sqr(&h2, &h);
    fe_mul(&h3, &h2, &h);
    fe_mul(&v, &u1, &h2);
    fe_sqr(&x3, &rr);
    fe_sub(&x3, &x3, &h3);
    fe_sub(&x3, &x3, &v);
    fe_sub(&x3, &x3, &v);
    fe_sub(&t, &v, &x3);
    fe_mul(&y3, &rr, &t);
    fe_mul(&t, &s1, &h3);
    fe_sub(&y3, &y3, &t);
    fe_mul(&z3, &p->z, &q->z);
    fe_mul(&z3, &z3, &h);

    r->x = x3;
    r->y = y3;
    r->z = z3;
}

static void point_mul(point_t *r, const uint8_t scalar[32], const point_t *p)
{
    point_t acc;
    point_t base;
    int i;

    point_set_inf(&acc);
    base = *p;
    for (i = 255; i >= 0; i--) {
        point_double(&acc, &acc);
        if (((scalar[31 - i / 8] >> (i % 8)) & 1u) != 0u) {
            point_add(&acc, &acc, &base);
        }
    }
    *r = acc;
}

/* ---------------------------------------------------------------- */
/* 对外接口                                                          */
/* ---------------------------------------------------------------- */

int arktcp_p256_valid_pub(const uint8_t pub[64])
{
    fe_t x;
    fe_t y;
    fe_t lhs;
    fe_t rhs;
    fe_t t;
    fe_t b;
    uint32_t raw[8];
    uint8_t i;

    if (pub == NULL) {
        return 0;
    }
    for (i = 0; i < 8u; i++) {
        raw[i] = ((uint32_t)pub[28u - 4u * i] << 24) |
                 ((uint32_t)pub[29u - 4u * i] << 16) |
                 ((uint32_t)pub[30u - 4u * i] << 8) |
                 (uint32_t)pub[31u - 4u * i];
    }
    if (fe_ge(raw, c_p)) {
        return 0;
    }
    to_mont(&x, raw);
    for (i = 0; i < 8u; i++) {
        raw[i] = ((uint32_t)pub[60u - 4u * i] << 24) |
                 ((uint32_t)pub[61u - 4u * i] << 16) |
                 ((uint32_t)pub[62u - 4u * i] << 8) |
                 (uint32_t)pub[63u - 4u * i];
    }
    if (fe_ge(raw, c_p)) {
        return 0;
    }
    to_mont(&y, raw);

    fe_sqr(&lhs, &y);               /* y^2 */
    fe_sqr(&rhs, &x);               /* x^2 */
    fe_mul(&rhs, &rhs, &x);         /* x^3 */
    /* -3x */
    fe_add(&t, &x, &x);
    fe_add(&t, &t, &x);
    fe_sub(&rhs, &rhs, &t);
    to_mont(&b, c_b);
    fe_add(&rhs, &rhs, &b);
    return fe_equal(&lhs, &rhs);
}

int arktcp_p256_keypair(const uint8_t priv[32], uint8_t pub[64])
{
    point_t g;
    point_t r;
    fe_t zi;
    fe_t aff;
    uint32_t raw[8];
    uint8_t i;
    int nonzero = 0;

    if (priv == NULL || pub == NULL) {
        return -1;
    }
    for (i = 0; i < 8u; i++) {
        raw[i] = ((uint32_t)priv[28u - 4u * i] << 24) |
                 ((uint32_t)priv[29u - 4u * i] << 16) |
                 ((uint32_t)priv[30u - 4u * i] << 8) |
                 (uint32_t)priv[31u - 4u * i];
        nonzero |= (int)raw[i];
    }
    if (nonzero == 0 || fe_ge(raw, c_n)) {
        return -1;
    }
    to_mont(&g.x, c_gx);
    to_mont(&g.y, c_gy);
    fe_one(&g.z);
    point_mul(&r, priv, &g);
    if (fe_is_zero(&r.z)) {
        return -1;
    }
    fe_inv(&zi, &r.z);
    fe_sqr(&aff, &zi);
    fe_mul(&aff, &r.x, &aff);
    from_mont(raw, &aff);
    for (i = 0; i < 8u; i++) {
        pub[28u - 4u * i] = (uint8_t)(raw[i] >> 24);
        pub[29u - 4u * i] = (uint8_t)(raw[i] >> 16);
        pub[30u - 4u * i] = (uint8_t)(raw[i] >> 8);
        pub[31u - 4u * i] = (uint8_t)raw[i];
    }
    fe_sqr(&aff, &zi);
    fe_mul(&aff, &aff, &zi);
    fe_mul(&aff, &r.y, &aff);
    from_mont(raw, &aff);
    for (i = 0; i < 8u; i++) {
        pub[60u - 4u * i] = (uint8_t)(raw[i] >> 24);
        pub[61u - 4u * i] = (uint8_t)(raw[i] >> 16);
        pub[62u - 4u * i] = (uint8_t)(raw[i] >> 8);
        pub[63u - 4u * i] = (uint8_t)raw[i];
    }
    return 0;
}

int arktcp_p256_ecdh(const uint8_t priv[32], const uint8_t peer_pub[64],
                     uint8_t out_x[32])
{
    point_t q;
    point_t r;
    fe_t zi;
    fe_t aff;
    uint32_t raw[8];
    uint8_t i;
    int nonzero = 0;

    if (priv == NULL || peer_pub == NULL || out_x == NULL) {
        return -1;
    }
    if (!arktcp_p256_valid_pub(peer_pub)) {
        return -1;
    }
    for (i = 0; i < 8u; i++) {
        raw[i] = ((uint32_t)priv[28u - 4u * i] << 24) |
                 ((uint32_t)priv[29u - 4u * i] << 16) |
                 ((uint32_t)priv[30u - 4u * i] << 8) |
                 (uint32_t)priv[31u - 4u * i];
        nonzero |= (int)raw[i];
    }
    if (nonzero == 0 || fe_ge(raw, c_n)) {
        return -1;
    }
    for (i = 0; i < 8u; i++) {
        raw[i] = ((uint32_t)peer_pub[28u - 4u * i] << 24) |
                 ((uint32_t)peer_pub[29u - 4u * i] << 16) |
                 ((uint32_t)peer_pub[30u - 4u * i] << 8) |
                 (uint32_t)peer_pub[31u - 4u * i];
    }
    to_mont(&q.x, raw);
    for (i = 0; i < 8u; i++) {
        raw[i] = ((uint32_t)peer_pub[60u - 4u * i] << 24) |
                 ((uint32_t)peer_pub[61u - 4u * i] << 16) |
                 ((uint32_t)peer_pub[62u - 4u * i] << 8) |
                 (uint32_t)peer_pub[63u - 4u * i];
    }
    to_mont(&q.y, raw);
    fe_one(&q.z);
    point_mul(&r, priv, &q);
    if (fe_is_zero(&r.z)) {
        return -1;
    }
    fe_inv(&zi, &r.z);
    fe_sqr(&aff, &zi);
    fe_mul(&aff, &r.x, &aff);
    from_mont(raw, &aff);
    for (i = 0; i < 8u; i++) {
        out_x[28u - 4u * i] = (uint8_t)(raw[i] >> 24);
        out_x[29u - 4u * i] = (uint8_t)(raw[i] >> 16);
        out_x[30u - 4u * i] = (uint8_t)(raw[i] >> 8);
        out_x[31u - 4u * i] = (uint8_t)raw[i];
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* ECDSA（mod n 运算 + 签名/验签）                                   */
/* ---------------------------------------------------------------- */
typedef struct {
    uint32_t v[8];
} nu_t;

static void nu_from_be(nu_t *r, const uint8_t b[32])
{
    uint8_t i;

    for (i = 0; i < 8u; i++) {
        r->v[i] = ((uint32_t)b[28u - 4u * i] << 24) |
                  ((uint32_t)b[29u - 4u * i] << 16) |
                  ((uint32_t)b[30u - 4u * i] << 8) |
                  (uint32_t)b[31u - 4u * i];
    }
}

static void nu_to_be(uint8_t b[32], const nu_t *a)
{
    uint8_t i;

    for (i = 0; i < 8u; i++) {
        b[28u - 4u * i] = (uint8_t)(a->v[i] >> 24);
        b[29u - 4u * i] = (uint8_t)(a->v[i] >> 16);
        b[30u - 4u * i] = (uint8_t)(a->v[i] >> 8);
        b[31u - 4u * i] = (uint8_t)a->v[i];
    }
}

static int nu_zero(const nu_t *a)
{
    uint32_t acc = 0;
    uint8_t i;

    for (i = 0; i < 8u; i++) {
        acc |= a->v[i];
    }
    return acc == 0u;
}

static int nu_ge_n(const uint32_t a[8])
{
    int i;

    for (i = 7; i >= 0; i--) {
        if (a[i] > c_n[i]) {
            return 1;
        }
        if (a[i] < c_n[i]) {
            return 0;
        }
    }
    return 1;
}

/* a >= n 时减去一次 n（调用方保证 a < 2n） */
static void nu_mod_n(nu_t *a)
{
    uint64_t borrow = 0;
    uint8_t i;

    if (!nu_ge_n(a->v)) {
        return;
    }
    for (i = 0; i < 8u; i++) {
        uint64_t t = (uint64_t)a->v[i] - (uint64_t)c_n[i] - borrow;

        a->v[i] = (uint32_t)t;
        borrow = (t >> 32) & 1u;
    }
}

/* r = a * b mod n */
static void nu_mulmod(nu_t *r, const nu_t *a, const nu_t *b)
{
    uint64_t acc[16];
    uint32_t rem[9];
    int i;
    int j;
    int bit;

    for (i = 0; i < 16; i++) {
        acc[i] = 0u;
    }
    for (i = 0; i < 8; i++) {
        uint64_t carry = 0u;
        uint32_t ai = a->v[i];

        for (j = 0; j < 8; j++) {
            uint64_t t = (uint64_t)ai * (uint64_t)b->v[j] +
                         acc[i + j] + carry;

            acc[i + j] = (uint32_t)t;
            carry = t >> 32;
        }
        j = i + 8;
        while (carry != 0u && j < 16) {
            uint64_t t = acc[j] + carry;

            acc[j] = (uint32_t)t;
            carry = t >> 32;
            j++;
        }
    }

    for (i = 0; i < 9; i++) {
        rem[i] = 0u;
    }
    for (bit = 511; bit >= 0; bit--) {
        uint32_t in = (uint32_t)((acc[bit >> 5] >> (bit & 31)) & 1u);
        uint32_t carry = in;

        for (i = 0; i < 9; i++) {
            uint32_t nc = rem[i] >> 31;

            rem[i] = (rem[i] << 1) | carry;
            carry = nc;
        }
        /* rem 可能 >= n：最高字非零或低 8 字 >= n */
        if (rem[8] != 0u || nu_ge_n(rem)) {
            uint64_t borrow = 0;

            for (i = 0; i < 9; i++) {
                uint64_t sub = (i < 8) ? (uint64_t)c_n[i] : 0u;
                uint64_t t = (uint64_t)rem[i] - sub - borrow;

                rem[i] = (uint32_t)t;
                borrow = (t >> 32) & 1u;
            }
        }
    }
    for (i = 0; i < 8; i++) {
        r->v[i] = rem[i];
    }
}

/* r = a + b mod n（a,b < n） */
static void nu_addmod(nu_t *r, const nu_t *a, const nu_t *b)
{
    uint32_t sum[9];
    uint64_t carry = 0u;
    uint8_t i;

    for (i = 0; i < 8u; i++) {
        uint64_t t = (uint64_t)a->v[i] + (uint64_t)b->v[i] + carry;

        sum[i] = (uint32_t)t;
        carry = t >> 32;
    }
    sum[8] = (uint32_t)carry;
    if (sum[8] != 0u || nu_ge_n(sum)) {
        uint64_t borrow = 0u;

        for (i = 0; i < 9u; i++) {
            uint64_t sub = (i < 8u) ? (uint64_t)c_n[i] : 0u;
            uint64_t t = (uint64_t)sum[i] - sub - borrow;

            sum[i] = (uint32_t)t;
            borrow = (t >> 32) & 1u;
        }
    }
    for (i = 0; i < 8u; i++) {
        r->v[i] = sum[i];
    }
}

/* r = a^-1 mod n（Fermat：a^(n-2)，n 为素数） */
static void nu_invmod(nu_t *r, const nu_t *a)
{
    nu_t e;
    nu_t base = *a;
    nu_t res = { { 1u, 0u, 0u, 0u, 0u, 0u, 0u, 0u } };
    int i;
    int bit;

    memcpy(e.v, c_n, sizeof(c_n));
    e.v[0] -= 2u;                       /* n 最低字远大于 2，无借位 */
    for (i = 0; i < 8; i++) {
        for (bit = 0; bit < 32; bit++) {
            if (((e.v[i] >> bit) & 1u) != 0u) {
                nu_mulmod(&res, &res, &base);
            }
            nu_mulmod(&base, &base, &base);
        }
    }
    *r = res;
}

/* 把 8-limb 普通值转成 32 字节（大端）标量输入给 point_mul */
static void nu_to_scalar(uint8_t out[32], const nu_t *a)
{
    nu_to_be(out, a);
}

static void ecdsa_hash_to_e(nu_t *e, const uint8_t hash[32])
{
    nu_from_be(e, hash);
    nu_mod_n(e);
}

int arktcp_p256_ecdsa_verify(const uint8_t pub[64], const uint8_t hash[32],
                             const uint8_t *sig_der, uint32_t sig_len)
{
    nu_t r;
    nu_t s;
    nu_t e;
    nu_t w;
    nu_t u1;
    nu_t u2;
    nu_t v;
    uint8_t u1b[32];
    uint8_t u2b[32];
    uint8_t vb[32];
    point_t g;
    point_t q;
    point_t p1;
    point_t p2;
    point_t sum;
    fe_t zi;
    fe_t aff;
    uint32_t raw[8];
    const uint8_t *pr;
    const uint8_t *ps;
    uint32_t rl;
    uint32_t sl;
    uint32_t off = 0u;
    uint8_t i;

    if (pub == NULL || hash == NULL || sig_der == NULL) {
        return -1;
    }
    if (!arktcp_p256_valid_pub(pub)) {
        return -1;
    }
    /* 解析 DER：30 len 02 rl <r> 02 sl <s> */
    if (sig_len < 8u || sig_der[0] != 0x30u) {
        return -1;
    }
    if ((sig_der[1] & 0x80u) != 0u) {
        uint32_t nlen = sig_der[1] & 0x7Fu;

        if (nlen != 1u || sig_len < 4u) {
            return -1;
        }
        off = 4u;
    } else {
        off = 2u;
    }
    if (off + 2u > sig_len || sig_der[off] != 0x02u) {
        return -1;
    }
    rl = sig_der[off + 1u];
    pr = &sig_der[off + 2u];
    off += 2u + rl;
    if (rl > 33u || off + 2u > sig_len || sig_der[off] != 0x02u) {
        return -1;
    }
    sl = sig_der[off + 1u];
    ps = &sig_der[off + 2u];
    off += 2u + sl;
    if (sl > 33u || off > sig_len) {
        return -1;
    }
    if (rl == 33u) {
        if (pr[0] != 0u) {
            return -1;
        }
        pr++;
        rl = 32u;
    }
    if (sl == 33u) {
        if (ps[0] != 0u) {
            return -1;
        }
        ps++;
        sl = 32u;
    }
    if (rl != 32u || sl != 32u) {
        return -1;
    }
    nu_from_be(&r, pr);
    nu_from_be(&s, ps);
    if (nu_zero(&r) || nu_zero(&s) || nu_ge_n(r.v) || nu_ge_n(s.v)) {
        return 0;
    }
    ecdsa_hash_to_e(&e, hash);
    nu_invmod(&w, &s);
    nu_mulmod(&u1, &e, &w);
    nu_mulmod(&u2, &r, &w);
    nu_to_scalar(u1b, &u1);
    nu_to_scalar(u2b, &u2);

    to_mont(&g.x, c_gx);
    to_mont(&g.y, c_gy);
    fe_one(&g.z);
    point_mul(&p1, u1b, &g);

    for (i = 0; i < 8u; i++) {
        raw[i] = ((uint32_t)pub[28u - 4u * i] << 24) |
                 ((uint32_t)pub[29u - 4u * i] << 16) |
                 ((uint32_t)pub[30u - 4u * i] << 8) |
                 (uint32_t)pub[31u - 4u * i];
    }
    to_mont(&q.x, raw);
    for (i = 0; i < 8u; i++) {
        raw[i] = ((uint32_t)pub[60u - 4u * i] << 24) |
                 ((uint32_t)pub[61u - 4u * i] << 16) |
                 ((uint32_t)pub[62u - 4u * i] << 8) |
                 (uint32_t)pub[63u - 4u * i];
    }
    to_mont(&q.y, raw);
    fe_one(&q.z);
    point_mul(&p2, u2b, &q);
    point_add(&sum, &p1, &p2);
    if (fe_is_zero(&sum.z)) {
        return 0;
    }
    fe_inv(&zi, &sum.z);
    fe_sqr(&aff, &zi);
    fe_mul(&aff, &sum.x, &aff);
    from_mont(raw, &aff);
    for (i = 0; i < 8u; i++) {
        v.v[i] = raw[i];
    }
    nu_mod_n(&v);
    nu_to_be(vb, &v);
    {
        uint8_t rb[32];

        nu_to_be(rb, &r);
        return memcmp(rb, vb, 32u) == 0 ? 1 : 0;
    }
}

int arktcp_p256_ecdsa_sign(const uint8_t priv[32], const uint8_t hash[32],
                           uint8_t *sig_out, uint32_t *sig_len)
{
    nu_t d;
    nu_t e;
    nu_t k;
    nu_t rr;
    nu_t s;
    nu_t kinv;
    nu_t t;
    uint8_t kb[32];
    uint8_t rb[32];
    uint8_t sb[32];
    point_t g;
    point_t kp;
    fe_t zi;
    fe_t aff;
    uint32_t raw[8];
    uint32_t i;
    uint32_t guard;

    if (priv == NULL || hash == NULL || sig_out == NULL || sig_len == NULL) {
        return -1;
    }
    nu_from_be(&d, priv);
    if (nu_zero(&d) || nu_ge_n(d.v)) {
        return -1;
    }
    ecdsa_hash_to_e(&e, hash);
    to_mont(&g.x, c_gx);
    to_mont(&g.y, c_gy);
    fe_one(&g.z);

    for (guard = 0u; guard < 64u; guard++) {
        for (i = 0; i < 32u; i += 4u) {
            uint32_t rnd = arktcp_rand();

            kb[i] = (uint8_t)(rnd >> 24);
            kb[i + 1u] = (uint8_t)(rnd >> 16);
            kb[i + 2u] = (uint8_t)(rnd >> 8);
            kb[i + 3u] = (uint8_t)rnd;
        }
        nu_from_be(&k, kb);
        if (nu_zero(&k) || nu_ge_n(k.v)) {
            continue;
        }
        point_mul(&kp, kb, &g);
        if (fe_is_zero(&kp.z)) {
            continue;
        }
        fe_inv(&zi, &kp.z);
        fe_sqr(&aff, &zi);
        fe_mul(&aff, &kp.x, &aff);
        from_mont(raw, &aff);
        for (i = 0; i < 8u; i++) {
            rr.v[i] = raw[i];
        }
        nu_mod_n(&rr);
        if (nu_zero(&rr)) {
            continue;
        }
        nu_invmod(&kinv, &k);
        nu_mulmod(&t, &rr, &d);
        nu_addmod(&t, &t, &e);
        nu_mulmod(&s, &kinv, &t);
        if (nu_zero(&s)) {
            continue;
        }
        nu_to_be(rb, &rr);
        nu_to_be(sb, &s);
        /* DER：30 len 02 (rl) r 02 (sl) s，必要时加 0x00 前导 */
        {
            uint32_t rl = (rb[0] & 0x80u) ? 33u : 32u;
            uint32_t sl = (sb[0] & 0x80u) ? 33u : 32u;
            uint32_t body = 2u + rl + 2u + sl;
            uint32_t off = 0u;

            if (body + 2u > 80u) {
                return -1;
            }
            sig_out[off++] = 0x30u;
            sig_out[off++] = (uint8_t)body;
            sig_out[off++] = 0x02u;
            sig_out[off++] = (uint8_t)rl;
            if (rl == 33u) {
                sig_out[off++] = 0u;
            }
            memcpy(&sig_out[off], rb, 32u);
            off += 32u;
            sig_out[off++] = 0x02u;
            sig_out[off++] = (uint8_t)sl;
            if (sl == 33u) {
                sig_out[off++] = 0u;
            }
            memcpy(&sig_out[off], sb, 32u);
            off += 32u;
            *sig_len = off;
        }
        return 0;
    }
    return -1;
}

#else /* !ARKTCP_CFG_CRYPTO */

/* 无加密后端时提供可链接的零功能桩（SMP/LESC 关闭 CRYPTO 时仍引用）。 */
int arktcp_p256_keypair(const uint8_t priv[32], uint8_t pub[64])
{
    (void)priv; (void)pub;
    return -1;
}

int arktcp_p256_ecdh(const uint8_t priv[32], const uint8_t peer_pub[64],
                     uint8_t out_x[32])
{
    (void)priv; (void)peer_pub; (void)out_x;
    return -1;
}

int arktcp_p256_valid_pub(const uint8_t pub[64])
{
    (void)pub;
    return 0;
}

int arktcp_p256_ecdsa_verify(const uint8_t pub[64], const uint8_t hash[32],
                             const uint8_t *sig_der, uint32_t sig_len)
{
    (void)pub; (void)hash; (void)sig_der; (void)sig_len;
    return -1;
}

int arktcp_p256_ecdsa_sign(const uint8_t priv[32], const uint8_t hash[32],
                           uint8_t *sig_out, uint32_t *sig_len)
{
    (void)priv; (void)hash; (void)sig_out; (void)sig_len;
    return -1;
}

#endif /* ARKTCP_CFG_CRYPTO */

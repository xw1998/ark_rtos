/**
* @file arkrtos_crypto.c
* @brief 程序的静态加密：信封的解封、流式解密、密钥槽（实现）
* @details 只依赖两个标准原语，都自带实现、不引 libc / 不引三方库：
*            - ChaCha20（RFC 8439 的流式部分，96 位 nonce + 32 位计数器）
*            - SHA-256（FIPS 180-4）/ HMAC-SHA256（RFC 2104）
*          组合成 Encrypt-then-MAC 的信封，格式见 arkrtos_crypto.h。
*
*          为什么自带实现而不是引 mbedTLS：内核要能在 Cortex-M3（64 KB RAM）
*          上编进来，且门禁要能「宿主 C 编译 + Python 工具」双向逐字节对拍。
*          自带的两百来行有 RFC 向量、有跨语言对拍，比拖一个 TLS 栈更可控。
*
*          性能：ChaCha20 是纯 32 位算术，M4 @ 96 MHz 下约 8~12 cycles/字节
*          （量级判断，不是实测读数；本项目没有做板级跑分）。解密发生在装载
*          期、只做一遍，相对于解释执行（ark_vm）可以忽略。
*
* @author xw
* @date 2026.12.11
*/

#include "arkrtos_config.h"

#if (ARKRTOS_USE_CRYPTO == 1)

#include "arkrtos_crypto.h"
#include "arkrtos_sha256.h"   /* 复用仓库里已有的 SHA-256，不写第二份 */
#include "arkrtos_log.h"
#if (ARKRTOS_USE_VFS == 1)
#include "arkrtos_vfs.h"
#endif

/* ------------------------------------------------------------------ */
/* 编译期参数                                                          */
/* ------------------------------------------------------------------ */

#ifndef ARKRTOS_CRYPTO_KEY_SLOTS
#define ARKRTOS_CRYPTO_KEY_SLOTS        4u
#endif

#ifndef ARKRTOS_CRYPTO_REQUIRE_ENC
#define ARKRTOS_CRYPTO_REQUIRE_ENC      0
#endif

/* 允许 `crypto key add` 在 shell 上装密钥。缺省关：串口是明文的，
 * 交互式配密钥等于把密钥写进串口日志。量产密钥应该编进固件（或将来
 * 接安全元件／OTP），shell 这条路只给调试与演示留。 */
#ifndef ARKRTOS_CRYPTO_ALLOW_SHELL_KEY
#define ARKRTOS_CRYPTO_ALLOW_SHELL_KEY  0
#endif

#ifndef ARKRTOS_CRYPTO_DEFAULT_KEY_ID
#define ARKRTOS_CRYPTO_DEFAULT_KEY_ID   0u
#endif

#if (ARKRTOS_CRYPTO_KEY_SLOTS < 1u) || (ARKRTOS_CRYPTO_KEY_SLOTS > 8u)
#error "ARKRTOS_CRYPTO_KEY_SLOTS must be 1..8 (the mask is a 32-bit word, but 8 keeps the table small)"
#endif

/* 一次读取的块大小：`crypto verify` 走这个缓冲。与文件系统缓存同宽没必要，
 * 它只做 MAC 累加，不落在池里。 */
#define ARKRTOS_CRYPTO_SCRATCH          (256u)

/* 域分离前缀：同一把主密钥派生两个子密钥，任何一个泄漏都不等于另一个可用。 */
static const char K_ENC_LABEL[] = "arkrtos-env-enc";
static const char K_MAC_LABEL[] = "arkrtos-env-mac";

/* 密钥槽：只存主密钥，不存派生结果（派生一次几十个周期，换来内存里少 64 字节）。 */
static uint8  g_key[ARKRTOS_CRYPTO_KEY_SLOTS][ARKRTOS_CRYPTO_KEY_SIZE];
static uint32 g_key_mask;      /* bit i = 槽 i 已配置 */
static uint8  g_inited;

/* ------------------------------------------------------------------ */
/* 小工具                                                              */
/* ------------------------------------------------------------------ */

static uint32 rotl32(uint32 x, uint32 n)
{
    return (uint32)((x << n) | (x >> (32u - n)));
}

static void mem_zero(void *dst, uint32 len)
{
    uint8 *p = (uint8 *)dst;
    uint32 i;

    for(i = 0u; i < len; i++)
    {
        p[i] = 0u;
    }
}

static void mem_copy(void *dst, const void *src, uint32 len)
{
    uint8 *d = (uint8 *)dst;
    const uint8 *s = (const uint8 *)src;
    uint32 i;

    for(i = 0u; i < len; i++)
    {
        d[i] = s[i];
    }
}

static uint32 load_le32(const uint8 *p)
{
    return (uint32)p[0] | ((uint32)p[1] << 8) |
           ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
}

static void store_le32(uint8 *p, uint32 v)
{
    p[0] = (uint8)(v & 0xFFu);
    p[1] = (uint8)((v >> 8) & 0xFFu);
    p[2] = (uint8)((v >> 16) & 0xFFu);
    p[3] = (uint8)((v >> 24) & 0xFFu);
}

/* 常数时间比较：tag 校验不能因为「第几个字节不同」泄漏时序。 */
static uint32 ct_diff(const uint8 *a, const uint8 *b, uint32 len)
{
    uint32 d = 0u;
    uint32 i;

    for(i = 0u; i < len; i++)
    {
        d |= (uint32)(a[i] ^ b[i]);
    }
    return d;
}

/* ------------------------------------------------------------------ */
/* ChaCha20（RFC 8439 §2.3）                                           */
/* ------------------------------------------------------------------ */

static void chacha20_quarter(uint32 *a, uint32 *b, uint32 *c, uint32 *d)
{
    *a += *b; *d ^= *a; *d = rotl32(*d, 16u);
    *c += *d; *b ^= *c; *b = rotl32(*b, 12u);
    *a += *b; *d ^= *a; *d = rotl32(*d, 8u);
    *c += *d; *b ^= *c; *b = rotl32(*b, 7u);
}

static void chacha20_block(uint8 out[64], const uint32 in[16])
{
    uint32 x[16];
    uint32 i;

    for(i = 0u; i < 16u; i++)
    {
        x[i] = in[i];
    }

    for(i = 0u; i < 10u; i++)          /* 20 rounds = 10 次列+对角 */
    {
        chacha20_quarter(&x[0], &x[4], &x[8],  &x[12]);
        chacha20_quarter(&x[1], &x[5], &x[9],  &x[13]);
        chacha20_quarter(&x[2], &x[6], &x[10], &x[14]);
        chacha20_quarter(&x[3], &x[7], &x[11], &x[15]);
        chacha20_quarter(&x[0], &x[5], &x[10], &x[15]);
        chacha20_quarter(&x[1], &x[6], &x[11], &x[12]);
        chacha20_quarter(&x[2], &x[7], &x[8],  &x[13]);
        chacha20_quarter(&x[3], &x[4], &x[9],  &x[14]);
    }

    for(i = 0u; i < 16u; i++)
    {
        store_le32(out + (i * 4u), x[i] + in[i]);
    }
    mem_zero(x, (uint32)sizeof(x));
}

void arkrtos_crypto_chacha20_xor(uint8 *buf, uint32 len,
                                 const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE],
                                 const uint8 nonce[ARKRTOS_CRYPTO_NONCE_SIZE],
                                 uint32 stream_off)
{
    uint32 state[16];
    uint8  ks[64];
    uint32 done = 0u;
    uint32 blk = stream_off / 64u;
    uint32 skip = stream_off % 64u;
    uint32 i;

    if((buf == 0) || (len == 0u))
    {
        return;
    }

    state[0] = 0x61707865u;  state[1] = 0x3320646eu;
    state[2] = 0x79622d32u;  state[3] = 0x6b206574u;
    for(i = 0u; i < 8u; i++)
    {
        state[4u + i] = load_le32(key + (i * 4u));
    }
    state[12] = blk;                    /* 32 位块计数器 */
    state[13] = load_le32(nonce + 0u);
    state[14] = load_le32(nonce + 4u);
    state[15] = load_le32(nonce + 8u);

    while(done < len)
    {
        uint32 n = len - done;
        uint32 k;

        if(n > (64u - skip))
        {
            n = 64u - skip;
        }
        chacha20_block(ks, state);
        for(k = 0u; k < n; k++)
        {
            buf[done + k] = (uint8)(buf[done + k] ^ ks[skip + k]);
        }
        done += n;
        skip  = 0u;
        state[12]++;                    /* 下一块 */
    }

    mem_zero(state, (uint32)sizeof(state));
    mem_zero(ks, (uint32)sizeof(ks));
}

/* ------------------------------------------------------------------ */
/* HMAC-SHA256（RFC 2104）：密钥固定 32 字节，pad 到 64                 */
/* 内层状态由调用者持有（信封要流式累加）；外层在收尾时现算。            */
/* ------------------------------------------------------------------ */

static void hmac_start(arkrtos_sha256_t *inner,
                       const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE])
{
    uint8 pad[64];
    uint32 i;

    for(i = 0u; i < 64u; i++)
    {
        pad[i] = (uint8)(((i < ARKRTOS_CRYPTO_KEY_SIZE) ? key[i] : 0u) ^ 0x36u);
    }
    arkrtos_sha256_init(inner);
    arkrtos_sha256_update(inner, pad, 64u);
    mem_zero(pad, (uint32)sizeof(pad));
}

static void hmac_finish(uint8 out[32], arkrtos_sha256_t *inner,
                        const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE])
{
    arkrtos_sha256_t outer;
    uint8 inner_digest[32];
    uint8 pad[64];
    uint32 i;

    arkrtos_sha256_final(inner, inner_digest);

    for(i = 0u; i < 64u; i++)
    {
        pad[i] = (uint8)(((i < ARKRTOS_CRYPTO_KEY_SIZE) ? key[i] : 0u) ^ 0x5cu);
    }
    arkrtos_sha256_init(&outer);
    arkrtos_sha256_update(&outer, pad, 64u);
    arkrtos_sha256_update(&outer, inner_digest, 32u);
    arkrtos_sha256_final(&outer, out);

    mem_zero(inner_digest, (uint32)sizeof(inner_digest));
    mem_zero(pad, (uint32)sizeof(pad));
}

void arkrtos_crypto_hmac_sha256(uint8 out[32],
                                const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE],
                                const uint8 *data, uint32 len)
{
    arkrtos_sha256_t inner;

    hmac_start(&inner, key);
    arkrtos_sha256_update(&inner, data, len);
    hmac_finish(out, &inner, key);
}

/* ------------------------------------------------------------------ */
/* 密钥槽                                                              */
/* ------------------------------------------------------------------ */

static void derive_keys(uint8 k_enc[32], uint8 k_mac[32],
                        const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE])
{
    arkrtos_sha256_t s;

    /* 标签按**原样字节**参与哈希，不做零填充：Python 侧是
     * sha256(LABEL + key)，标签长度就是字面量长度。早期这里把标签拷进
     * 32 字节零缓冲再整段哈希，导致 C↔Python 派生出的 k_enc/k_mac 不一致；
     * 跨语言对拍一上来就把它盯出来了。 */
    arkrtos_sha256_init(&s);
    arkrtos_sha256_update(&s, (const uint8 *)K_ENC_LABEL,
                          (uint32)(sizeof(K_ENC_LABEL) - 1u));
    arkrtos_sha256_update(&s, key, ARKRTOS_CRYPTO_KEY_SIZE);
    arkrtos_sha256_final(&s, k_enc);

    arkrtos_sha256_init(&s);
    arkrtos_sha256_update(&s, (const uint8 *)K_MAC_LABEL,
                          (uint32)(sizeof(K_MAC_LABEL) - 1u));
    arkrtos_sha256_update(&s, key, ARKRTOS_CRYPTO_KEY_SIZE);
    arkrtos_sha256_final(&s, k_mac);
}

int32 arkrtos_crypto_key_from_hex(const char *hex, uint8 out[ARKRTOS_CRYPTO_KEY_SIZE])
{
    uint32 i;

    if((hex == 0) || (out == 0))
    {
        return ARKRTOS_CRYPTO_ERR_PARAM;
    }
    for(i = 0u; i < (ARKRTOS_CRYPTO_KEY_SIZE * 2u); i++)
    {
        char c = hex[i];
        uint32 v;

        if((c >= '0') && (c <= '9'))       { v = (uint32)(c - '0'); }
        else if((c >= 'a') && (c <= 'f'))  { v = (uint32)(c - 'a') + 10u; }
        else if((c >= 'A') && (c <= 'F'))  { v = (uint32)(c - 'A') + 10u; }
        else
        {
            return ARKRTOS_CRYPTO_ERR_PARAM;
        }
        if((i & 1u) == 0u)
        {
            out[i / 2u] = (uint8)(v << 4);
        }
        else
        {
            out[i / 2u] = (uint8)(out[i / 2u] | v);
        }
    }
    if(hex[ARKRTOS_CRYPTO_KEY_SIZE * 2u] != '\0')
    {
        return ARKRTOS_CRYPTO_ERR_PARAM;
    }
    return ARKRTOS_CRYPTO_OK;
}

int32 arkrtos_crypto_key_set(uint8 id, const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE])
{
    uint32 all_zero = 1u;
    uint32 i;

    if((id >= (uint8)ARKRTOS_CRYPTO_KEY_SLOTS) || (key == 0))
    {
        return ARKRTOS_CRYPTO_ERR_PARAM;
    }
    for(i = 0u; i < ARKRTOS_CRYPTO_KEY_SIZE; i++)
    {
        if(key[i] != 0u)
        {
            all_zero = 0u;
        }
    }
    if(all_zero != 0u)
    {
        /* 全 0 密钥等于「谁来都能解开」：宁可拒绝，也不给一个看起来配好了的空壳。 */
        return ARKRTOS_CRYPTO_ERR_KEY;
    }
    mem_copy(g_key[id], key, ARKRTOS_CRYPTO_KEY_SIZE);
    g_key_mask |= (1u << id);
    return ARKRTOS_CRYPTO_OK;
}

int32 arkrtos_crypto_key_del(uint8 id)
{
    if(id >= (uint8)ARKRTOS_CRYPTO_KEY_SLOTS)
    {
        return ARKRTOS_CRYPTO_ERR_PARAM;
    }
    mem_zero(g_key[id], ARKRTOS_CRYPTO_KEY_SIZE);
    g_key_mask &= ~(1u << id);
    return ARKRTOS_CRYPTO_OK;
}

uint32 arkrtos_crypto_key_mask(void)
{
    return g_key_mask;
}

int32 arkrtos_crypto_init(void)
{
    int32 rc = ARKRTOS_CRYPTO_OK;

    if(g_inited != 0u)
    {
        return ARKRTOS_CRYPTO_OK;
    }
    g_inited = 1u;

#if defined(ARKRTOS_CRYPTO_DEFAULT_KEY_HEX)
    {
        static const char def_hex[] = ARKRTOS_CRYPTO_DEFAULT_KEY_HEX;
        uint8 key[ARKRTOS_CRYPTO_KEY_SIZE];

        rc = arkrtos_crypto_key_from_hex(def_hex, key);
        if(rc == ARKRTOS_CRYPTO_OK)
        {
            rc = arkrtos_crypto_key_set((uint8)ARKRTOS_CRYPTO_DEFAULT_KEY_ID, key);
        }
        mem_zero(key, (uint32)sizeof(key));
    }
#endif

    return rc;
}

/* ------------------------------------------------------------------ */
/* 信封                                                                */
/* ------------------------------------------------------------------ */

int32 arkrtos_crypto_seal(const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE], uint8 key_id,
                          const uint8 nonce[ARKRTOS_CRYPTO_NONCE_SIZE],
                          const uint8 *plain, uint32 len,
                          uint8 *out, uint32 out_cap, uint32 *out_len)
{
    uint8  k_enc[32];
    uint8  k_mac[32];
    uint8  tag[32];
    arkrtos_sha256_t inner;
    uint32 i;

    if((key == 0) || (nonce == 0) || (out == 0) || (out_len == 0) ||
       ((plain == 0) && (len != 0u)))
    {
        return ARKRTOS_CRYPTO_ERR_PARAM;
    }
    if(out_cap < (ARKRTOS_CRYPTO_ENV_HDR_SIZE + len))
    {
        return ARKRTOS_CRYPTO_ERR_NOSPACE;
    }

    store_le32(out + 0u, ARKRTOS_CRYPTO_ENV_MAGIC);
    out[4] = (uint8)ARKRTOS_CRYPTO_ENV_VERSION;
    out[5] = (uint8)ARKRTOS_CRYPTO_CIPHER_CHACHA20_HMAC;
    out[6] = key_id;
    out[7] = 0u;
    store_le32(out + 8u, len);
    mem_copy(out + 12u, nonce, ARKRTOS_CRYPTO_NONCE_SIZE);
    for(i = 0u; i < 8u; i++)
    {
        out[24u + i] = 0u;
    }
    mem_zero(out + ARKRTOS_CRYPTO_ENV_AAD_SIZE, ARKRTOS_CRYPTO_TAG_SIZE);

    /* 密文：先拷后原地异或（ChaCha20 是对称的，加密与解密一个函数）。 */
    if(len != 0u)
    {
        mem_copy(out + ARKRTOS_CRYPTO_ENV_HDR_SIZE, plain, len);
    }
    derive_keys(k_enc, k_mac, key);
    arkrtos_crypto_chacha20_xor(out + ARKRTOS_CRYPTO_ENV_HDR_SIZE, len, k_enc, nonce, 0u);

    /* EtM：认证覆盖信封头前缀与整段密文。 */
    hmac_start(&inner, k_mac);
    arkrtos_sha256_update(&inner, out, ARKRTOS_CRYPTO_ENV_AAD_SIZE);
    if(len != 0u)
    {
        arkrtos_sha256_update(&inner, out + ARKRTOS_CRYPTO_ENV_HDR_SIZE, len);
    }
    hmac_finish(tag, &inner, k_mac);
    mem_copy(out + ARKRTOS_CRYPTO_ENV_AAD_SIZE, tag, ARKRTOS_CRYPTO_TAG_SIZE);

    mem_zero(k_enc, (uint32)sizeof(k_enc));
    mem_zero(k_mac, (uint32)sizeof(k_mac));
    mem_zero(tag, (uint32)sizeof(tag));

    *out_len = ARKRTOS_CRYPTO_ENV_HDR_SIZE + len;
    return ARKRTOS_CRYPTO_OK;
}

int32 arkrtos_crypto_open(arkrtos_crypto_ctx_t *ctx, const char *path,
                          arkrtos_crypto_reader_t rd, void *rd_ctx,
                          uint32 *p_inner_len, uint8 *p_enc)
{
    uint8  hdr[ARKRTOS_CRYPTO_ENV_HDR_SIZE];
    uint8  magic[4];
    uint32 inner_len;
    uint32 i;
    int32  rc;

    if((ctx == 0) || (rd == 0) || (p_inner_len == 0) || (p_enc == 0))
    {
        return ARKRTOS_CRYPTO_ERR_PARAM;
    }

    if(arkrtos_crypto_init() != ARKRTOS_CRYPTO_OK)
    {
        /* 默认密钥串写错了：这不是「没配」，是配置错误，必须报出来。 */
        return ARKRTOS_CRYPTO_ERR_KEY;
    }

    mem_zero(ctx, (uint32)sizeof(*ctx));
    ctx->rd     = rd;
    ctx->rd_ctx = rd_ctx;
    ctx->path   = path;
    *p_inner_len = 0u;
    *p_enc = 0u;

    /* 只读 4 字节判魔数：明文镜像不该因为「路过了加密检查」多读 44 字节。 */
    rc = rd(rd_ctx, path, magic, 4u, 0u);
    if(rc != 0)
    {
        return ARKRTOS_CRYPTO_ERR_READ;
    }
    if(load_le32(magic) != ARKRTOS_CRYPTO_ENV_MAGIC)
    {
#if (ARKRTOS_CRYPTO_REQUIRE_ENC == 1)
        return ARKRTOS_CRYPTO_ERR_PLAIN;
#else
        return ARKRTOS_CRYPTO_OK;        /* 明文直通：ctx->enc 仍是 0 */
#endif
    }

    rc = rd(rd_ctx, path, hdr, ARKRTOS_CRYPTO_ENV_HDR_SIZE, 0u);
    if(rc != 0)
    {
        return ARKRTOS_CRYPTO_ERR_READ;
    }

    if((hdr[4] != (uint8)ARKRTOS_CRYPTO_ENV_VERSION) ||
       (hdr[5] != (uint8)ARKRTOS_CRYPTO_CIPHER_CHACHA20_HMAC) ||
       (hdr[7] != 0u))
    {
        return ARKRTOS_CRYPTO_ERR_FORMAT;
    }
    for(i = 24u; i < ARKRTOS_CRYPTO_ENV_AAD_SIZE; i++)
    {
        if(hdr[i] != 0u)
        {
            return ARKRTOS_CRYPTO_ERR_FORMAT;
        }
    }

    inner_len = load_le32(hdr + 8u);
    if(inner_len == 0u)
    {
        return ARKRTOS_CRYPTO_ERR_FORMAT;
    }
    if(hdr[6] >= (uint8)ARKRTOS_CRYPTO_KEY_SLOTS)
    {
        return ARKRTOS_CRYPTO_ERR_KEY;
    }
    if((g_key_mask & (1u << hdr[6])) == 0u)
    {
        return ARKRTOS_CRYPTO_ERR_KEY;
    }

    derive_keys(ctx->k_enc, ctx->k_mac, g_key[hdr[6]]);
    ctx->key_id    = hdr[6];
    ctx->inner_len = inner_len;
    ctx->got       = 0u;
    mem_copy(ctx->nonce, hdr + 12u, ARKRTOS_CRYPTO_NONCE_SIZE);
    mem_copy(ctx->got_tag, hdr + ARKRTOS_CRYPTO_ENV_AAD_SIZE, ARKRTOS_CRYPTO_TAG_SIZE);
    ctx->rd     = rd;
    ctx->rd_ctx = rd_ctx;
    ctx->path   = path;
    ctx->enc    = 1u;

    hmac_start(&ctx->mac_in, ctx->k_mac);
    arkrtos_sha256_update(&ctx->mac_in, hdr, ARKRTOS_CRYPTO_ENV_AAD_SIZE);

    *p_inner_len = inner_len;
    *p_enc = 1u;
    return ARKRTOS_CRYPTO_OK;
}

int32 arkrtos_crypto_read(arkrtos_crypto_ctx_t *ctx, uint8 *buf, uint32 len, uint32 off)
{
    int32 rc;

    if((ctx == 0) || (buf == 0))
    {
        return ARKRTOS_CRYPTO_ERR_PARAM;
    }
    if(len == 0u)
    {
        return ARKRTOS_CRYPTO_OK;
    }
    if(ctx->enc == 0u)
    {
        return (ctx->rd(ctx->rd_ctx, ctx->path, buf, len, off) == 0) ?
               ARKRTOS_CRYPTO_OK : ARKRTOS_CRYPTO_ERR_READ;
    }

    if((off > ctx->inner_len) || (len > (ctx->inner_len - off)))
    {
        return ARKRTOS_CRYPTO_ERR_LENGTH;
    }

    rc = ctx->rd(ctx->rd_ctx, ctx->path, buf, len, off + ARKRTOS_CRYPTO_ENV_HDR_SIZE);
    if(rc != 0)
    {
        return ARKRTOS_CRYPTO_ERR_READ;
    }

    /* MAC 只吃「水位之后的新字节」：装载器会在段边界回退重读 <= 8 字节，
     * 那部分已经算过。解密则整段重做——ChaCha20 按偏移可寻址，重算是幂等的。 */
    if((off + len) > ctx->got)
    {
        uint32 from = (off > ctx->got) ? off : ctx->got;

        arkrtos_sha256_update(&ctx->mac_in, buf + (from - off), (off + len) - from);
        ctx->got = off + len;
    }

    arkrtos_crypto_chacha20_xor(buf, len, ctx->k_enc, ctx->nonce, off);
    return ARKRTOS_CRYPTO_OK;
}

int32 arkrtos_crypto_verify(arkrtos_crypto_ctx_t *ctx)
{
    uint8 tag[32];
    int32 rc = ARKRTOS_CRYPTO_OK;

    if(ctx == 0)
    {
        return ARKRTOS_CRYPTO_ERR_PARAM;
    }
    if(ctx->enc == 0u)
    {
        return ARKRTOS_CRYPTO_OK;
    }
    if(ctx->got != ctx->inner_len)
    {
        return ARKRTOS_CRYPTO_ERR_LENGTH;
    }

    hmac_finish(tag, &ctx->mac_in, ctx->k_mac);
    if(ct_diff(tag, ctx->got_tag, ARKRTOS_CRYPTO_TAG_SIZE) != 0u)
    {
        rc = ARKRTOS_CRYPTO_ERR_TAG;
    }
    mem_zero(tag, (uint32)sizeof(tag));
    return rc;
}

void arkrtos_crypto_close(arkrtos_crypto_ctx_t *ctx)
{
    if(ctx != 0)
    {
        mem_zero(ctx, (uint32)sizeof(*ctx));
    }
}

/* ------------------------------------------------------------------ */
/* shell：crypto info | key add/del | verify                           */
/* ------------------------------------------------------------------ */

#if (ARKRTOS_CRYPTO_SHELL == 1)

#if (ARKRTOS_USE_VFS == 1)
static int32 crypto_vfs_reader(void *rd_ctx, const char *path,
                               uint8 *buf, uint32 len, uint32 off)
{
    uint32 got = 0u;
    int32  rc;

    (void)rd_ctx;
    rc = arkrtos_vfs_read_at(path, buf, len, off, &got);
    if((rc != 0) || (got != len))
    {
        return -1;
    }
    return 0;
}
#endif

static uint32 crypto_streq(const char *a, const char *b)
{
    uint32 i = 0u;

    while((a[i] != '\0') && (a[i] == b[i]))
    {
        i++;
    }
    return (uint32)((a[i] == b[i]) ? 1u : 0u);
}

static int32 crypto_verify_path(const char *path)
{
    arkrtos_crypto_ctx_t ctx;
    uint8  buf[ARKRTOS_CRYPTO_SCRATCH];
    uint32 inner_len = 0u;
    uint8  enc = 0u;
    uint32 off = 0u;
    int32  rc;

#if (ARKRTOS_USE_VFS == 1)
    rc = arkrtos_crypto_open(&ctx, path, crypto_vfs_reader, 0, &inner_len, &enc);
#else
    rc = ARKRTOS_CRYPTO_ERR_PARAM;
#endif
    if(rc != ARKRTOS_CRYPTO_OK)
    {
        return rc;
    }
    if(enc == 0u)
    {
        ARKRTOS_CONSOLE_PRINTF("crypto: %s is plaintext (no envelope)\n", path);
        arkrtos_crypto_close(&ctx);
        return ARKRTOS_CRYPTO_OK;
    }
    while(off < inner_len)
    {
        uint32 n = inner_len - off;

        if(n > (uint32)sizeof(buf))
        {
            n = (uint32)sizeof(buf);
        }
        rc = arkrtos_crypto_read(&ctx, buf, n, off);
        if(rc != ARKRTOS_CRYPTO_OK)
        {
            break;
        }
        off += n;
    }
    if(rc == ARKRTOS_CRYPTO_OK)
    {
        rc = arkrtos_crypto_verify(&ctx);
    }
    if(rc == ARKRTOS_CRYPTO_OK)
    {
        ARKRTOS_CONSOLE_PRINTF("crypto: %s ok key=%u payload=%lu\n",
                               path, (unsigned)ctx.key_id, (unsigned long)inner_len);
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("crypto: %s FAIL rc=%d\n", path, (int)rc);
    }
    arkrtos_crypto_close(&ctx);
    return rc;
}

/* `crypto` 一条命令、四个子命令。与 arkvim / arkc 一样只占命令表一格。 */
int32 arkrtos_crypto_shell_cmd(int argc, char *argv[])
{
    if(argc < 2)
    {
        ARKRTOS_CONSOLE_PRINTF("usage: crypto info | key add <id> <hex64> | "
                               "key del <id> | verify <path>\n");
        return 0;
    }

    if(crypto_streq(argv[1], "info") != 0u)
    {
        ARKRTOS_CONSOLE_PRINTF("crypto: chacha20+hmac-sha256 keys=0x%lx slots=%u "
                               "require_enc=%u\n",
                               (unsigned long)arkrtos_crypto_key_mask(),
                               (unsigned)ARKRTOS_CRYPTO_KEY_SLOTS,
                               (unsigned)ARKRTOS_CRYPTO_REQUIRE_ENC);
        return 0;
    }

    if(crypto_streq(argv[1], "key") != 0u)
    {
        if((argc >= 3) && (crypto_streq(argv[2], "del") != 0u) && (argc >= 4))
        {
#if (ARKRTOS_CRYPTO_ALLOW_SHELL_KEY == 1)
            uint32 id = 0u;
            const char *p = argv[3];

            while((*p >= '0') && (*p <= '9'))
            {
                id = id * 10u + (uint32)(*p - '0');
                p++;
            }
            if((*p != '\0') || (id >= (uint32)ARKRTOS_CRYPTO_KEY_SLOTS))
            {
                ARKRTOS_CONSOLE_PRINTF("crypto: bad key id\n");
                return -1;
            }
            (void)arkrtos_crypto_key_del((uint8)id);
            ARKRTOS_CONSOLE_PRINTF("crypto: key %lu removed (mask=0x%lx)\n",
                                   (unsigned long)id,
                                   (unsigned long)arkrtos_crypto_key_mask());
            return 0;
#else
            ARKRTOS_CONSOLE_PRINTF("crypto: key provisioning over the shell is "
                                   "compiled out (ARKRTOS_CRYPTO_ALLOW_SHELL_KEY=0)\n");
            return -1;
#endif
        }
        if((argc >= 5) && (crypto_streq(argv[2], "add") != 0u))
        {
#if (ARKRTOS_CRYPTO_ALLOW_SHELL_KEY == 1)
            uint32 id = 0u;
            const char *p = argv[3];
            uint8  key[ARKRTOS_CRYPTO_KEY_SIZE];
            int32  rc;

            while((*p >= '0') && (*p <= '9'))
            {
                id = id * 10u + (uint32)(*p - '0');
                p++;
            }
            if((*p != '\0') || (id >= (uint32)ARKRTOS_CRYPTO_KEY_SLOTS))
            {
                ARKRTOS_CONSOLE_PRINTF("crypto: bad key id\n");
                return -1;
            }
            rc = arkrtos_crypto_key_from_hex(argv[4], key);
            if(rc == ARKRTOS_CRYPTO_OK)
            {
                rc = arkrtos_crypto_key_set((uint8)id, key);
            }
            mem_zero(key, (uint32)sizeof(key));
            if(rc != ARKRTOS_CRYPTO_OK)
            {
                ARKRTOS_CONSOLE_PRINTF("crypto: key rejected rc=%d\n", (int)rc);
                return -1;
            }
            ARKRTOS_CONSOLE_PRINTF("crypto: key %lu installed (mask=0x%lx, RAM only)\n",
                                   (unsigned long)id,
                                   (unsigned long)arkrtos_crypto_key_mask());
            return 0;
#else
            ARKRTOS_CONSOLE_PRINTF("crypto: key provisioning over the shell is "
                                   "compiled out (ARKRTOS_CRYPTO_ALLOW_SHELL_KEY=0)\n");
            return -1;
#endif
        }
        ARKRTOS_CONSOLE_PRINTF("usage: crypto key add <id> <hex64> | key del <id>\n");
        return -1;
    }

    if((crypto_streq(argv[1], "verify") != 0u) && (argc >= 3))
    {
        int32 rc = crypto_verify_path(argv[2]);

        if(rc == ARKRTOS_CRYPTO_OK)
        {
            return 0;
        }
        return -1;
    }

    ARKRTOS_CONSOLE_PRINTF("usage: crypto info | key add <id> <hex64> | "
                           "key del <id> | verify <path>\n");
    return -1;
}

#endif /* ARKRTOS_CRYPTO_SHELL */

#endif /* ARKRTOS_USE_CRYPTO */

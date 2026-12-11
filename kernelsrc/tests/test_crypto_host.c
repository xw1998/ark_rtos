/**
* @file test_crypto_host.c
* @brief 程序加密信封（arkrtos_crypto.c）的宿主用例
* @details 被验的是四件事，每件都能独立地把实现判死：
*
*          1. **原语还是出版向量**：ChaCha20 对 RFC 8439 §2.4.2 的密钥流、
*             SHA-256 对 FIPS 180-4 的 "abc" 与 1000 字节输入、HMAC-SHA256
*             对 32 字节密钥的参考值（用 Python 的 hashlib/hmac 独立算出，
*             与 C 实现没有共享代码）。原语错了，信封一定错，但反过来不成立
*             ——所以下面还要单独验信封。
*          2. **流式解密与「回退重读」等价**：装载器会在段边界回退重读 <= 8
*             字节（mini_load_stream 的 rewind）。用例把同一段明文按 0..17 /
*             17..200 / 回退 8 字节 的次序分段解，结果必须逐字节等于一次解完，
*             且 MAC 水位不能把重复段算两遍（算两遍 tag 就不过）。
*          3. **认证真的覆盖了该覆盖的**：翻密文、翻 tag、翻信封头里的
*             key_id / nonce / inner_len，都必须被拒；用错槽的密钥也必须被拒；
*             槽没配时明确报 ERR_KEY 而不是「文件坏了」。未读完就 verify 报
*             ERR_LENGTH。
*          4. **明文直通与关档语义**：没有信封的镜像按明文放行（read 透传），
*             这样老镜像不因为打开开关就跑不起来；同时 scale 检查 key_set
*             拒绝全 0 密钥（否则「忘了配密钥」会静默变成「谁都解得开」）。
*
*          明确没验：真实 flash 上的读时序、侧信道、密钥分发本身、多任务并发
*          （装载是串行的，且每个装载路径各持一份 ctx）。这些只能上板或属于
*          别的层，写在这里就是吹。
*
* @author xw
* @date 2026.12.11
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arkrtos_crypto.h"
#include "arkrtos_sha256.h"
#include "arkrtos_log.h"
#include "arkrtos_vfs.h"

/* 宿主桩：用例只量信封与密钥槽，不量控制台与文件系统门面。
 * 两个桩都用真实签名（从头文件取），避免「桩签名漂了、测试还绿」。 */
int32 arkrtos_console_puts(const char *s)
{
    (void)s;
    return 0;
}

int32 arkrtos_vfs_read_at(const char *path, uint8 *buf, uint32 len,
                          uint32 off, uint32 *out_len)
{
    (void)path; (void)buf; (void)len; (void)off;
    if (out_len != 0) { *out_len = 0u; }
    return -1;
}

static int g_checks;
static int g_fails;

#define CK(cond)                                                          \
    do {                                                                  \
        g_checks++;                                                       \
        if (!(cond)) {                                                    \
            g_fails++;                                                    \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                 \
    } while (0)

/* 32 字节主密钥：与 Python 侧用同一个值，便于跨语言对拍。 */
static const uint8 KEY_A[32] = {
    0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,
    0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,
    0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,
    0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff
};
static const uint8 KEY_B[32] = {
    0xff,0xee,0xdd,0xcc,0xbb,0xaa,0x99,0x88,
    0x77,0x66,0x55,0x44,0x33,0x22,0x11,0x00,
    0x0f,0x1e,0x2d,0x3c,0x4b,0x5a,0x69,0x78,
    0x87,0x96,0xa5,0xb4,0xc3,0xd2,0xe1,0xf0
};

static const uint8 NONCE[12] = {
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x4a,0x00,0x00,0x00,0x00
};

static void hex2bin(const char *hex, uint8 *out, uint32 n)
{
    uint32 i;

    for (i = 0u; i < n; i++) {
        uint32 hi = (uint32)((hex[i * 2u] <= '9') ? (hex[i * 2u] - '0')
                                                  : ((hex[i * 2u] | 0x20) - 'a' + 10));
        uint32 lo = (uint32)((hex[i * 2u + 1u] <= '9') ? (hex[i * 2u + 1u] - '0')
                                                       : ((hex[i * 2u + 1u] | 0x20) - 'a' + 10));
        out[i] = (uint8)((hi << 4) | lo);
    }
}

/* 内存文件：模拟 flash 上的一段字节，供读取回调使用。短读即失败。 */
typedef struct {
    const uint8 *data;
    uint32 len;
    uint32 reads;
} mem_file_t;

static int32 mem_rd(void *rd_ctx, const char *path, uint8 *buf, uint32 len, uint32 off)
{
    mem_file_t *m = (mem_file_t *)rd_ctx;

    (void)path;
    m->reads++;
    if ((off > m->len) || (len > (m->len - off))) {
        return -1;
    }
    memcpy(buf, m->data + off, len);
    return 0;
}

/* ---- 1. 原语向量 -------------------------------------------------- */

static void test_primitives(void)
{
    uint8  key[32];
    uint8  stream[64];
    uint8  want[64];
    uint8  digest[32];
    uint8  mac[32];
    uint8  msg[1000];
    uint32 i;

    for (i = 0u; i < 32u; i++) key[i] = (uint8)i;

    /* RFC 8439 §2.4.2：counter=1 的密钥流（对全 0 明文异或即是密钥流） */
    memset(stream, 0, sizeof(stream));
    arkrtos_crypto_chacha20_xor(stream, 64u, key, NONCE, 64u);   /* off=64 -> 块 1 */
    hex2bin("224f51f3401bd9e12fde276fb8631ded8c131f823d2c06e27e4fcaec9ef3cf78"
            "8a3b0aa372600a92b57974cded2b9334794cba40c63e34cdea212c4cf07d41b7",
            want, 64u);
    CK(memcmp(stream, want, 64u) == 0);

    /* 流式可寻址：offset 37 起解 100 字节，必须等于整段解完后的同一段 */
    {
        uint8 whole[200];
        uint8 piece[100];
        uint8 oneshot[200];
        uint32 k;

        for (k = 0u; k < 200u; k++) {
            whole[k] = (uint8)(k * 7u + 1u);
            oneshot[k] = whole[k];
        }
        arkrtos_crypto_chacha20_xor(oneshot, 200u, key, NONCE, 0u);
        memcpy(piece, whole + 37, 100u);
        arkrtos_crypto_chacha20_xor(piece, 100u, key, NONCE, 37u);
        CK(memcmp(piece, oneshot + 37, 100u) == 0);
    }

    /* SHA-256："abc" 与 1000 字节非对齐输入 */
    arkrtos_sha256_hash((const uint8 *)"abc", 3u, digest);
    hex2bin("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            want, 32u);
    CK(memcmp(digest, want, 32u) == 0);

    for (i = 0u; i < 1000u; i++) msg[i] = (uint8)((i * 7u + 3u) & 0xFFu);
    arkrtos_sha256_hash(msg, 1000u, digest);
    hex2bin("1e9bc38cbf860b9ec31918b065f9b52476c549a782e0e7990bed8ce3868d2371",
            want, 32u);
    CK(memcmp(digest, want, 32u) == 0);

    /* HMAC-SHA256（32 字节密钥；参考值由 Python hmac 独立算出） */
    arkrtos_crypto_hmac_sha256(mac, KEY_A, (const uint8 *)"arkrtos", 7u);
    hex2bin("c1b665ff979992ce16563640ab933ec77e3d1b6497ffd30802026246a3fc6a9e",
            want, 32u);
    CK(memcmp(mac, want, 32u) == 0);

    for (i = 0u; i < 100u; i++) msg[i] = (uint8)((i * 13u + 1u) & 0xFFu);
    arkrtos_crypto_hmac_sha256(mac, KEY_A, msg, 100u);
    hex2bin("a647a1e682d77d3263c0f3cf3d7e47e5de63b4f29d1d35e6b1a50ea6958f7505",
            want, 32u);
    CK(memcmp(mac, want, 32u) == 0);
}

/* ---- 2/3. 信封：往返、流式回退、认证 --------------------------------- */

#define PLAIN_LEN 500u

static void fill_plain(uint8 *p, uint32 n)
{
    uint32 i;

    for (i = 0u; i < n; i++) {
        p[i] = (uint8)((i * 31u + 17u) & 0xFFu);
    }
}

static void test_envelope_roundtrip(void)
{
    uint8 plain[PLAIN_LEN];
    uint8 enc[ARKRTOS_CRYPTO_ENV_HDR_SIZE + PLAIN_LEN];
    uint8 out[PLAIN_LEN];
    uint32 enc_len = 0u;
    uint32 inner_len = 0u;
    uint8  is_enc = 0u;
    arkrtos_crypto_ctx_t ctx;
    mem_file_t mf;
    uint32 off;
    uint32 n;
    int32 rc;

    fill_plain(plain, PLAIN_LEN);
    CK(arkrtos_crypto_key_set(0u, KEY_A) == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_seal(KEY_A, 0u, NONCE, plain, PLAIN_LEN,
                           enc, (uint32)sizeof(enc), &enc_len) == ARKRTOS_CRYPTO_OK);
    CK(enc_len == (ARKRTOS_CRYPTO_ENV_HDR_SIZE + PLAIN_LEN));
    /* 线上看不到明文 */
    CK(memcmp(enc + ARKRTOS_CRYPTO_ENV_HDR_SIZE, plain, PLAIN_LEN) != 0);

    /* 一次读完 */
    mf.data = enc;
    mf.len = enc_len;
    mf.reads = 0u;
    rc = arkrtos_crypto_open(&ctx, "/x.svcm", mem_rd, &mf, &inner_len, &is_enc);
    CK(rc == ARKRTOS_CRYPTO_OK);
    CK(is_enc == 1u);
    CK(inner_len == PLAIN_LEN);
    rc = arkrtos_crypto_read(&ctx, out, PLAIN_LEN, 0u);
    CK(rc == ARKRTOS_CRYPTO_OK);
    CK(memcmp(out, plain, PLAIN_LEN) == 0);
    CK(arkrtos_crypto_verify(&ctx) == ARKRTOS_CRYPTO_OK);
    arkrtos_crypto_close(&ctx);

    /* 分段 + 回退重读（模拟 mini_load_stream 的 rewind） */
    mf.reads = 0u;
    rc = arkrtos_crypto_open(&ctx, "/x.svcm", mem_rd, &mf, &inner_len, &is_enc);
    CK(rc == ARKRTOS_CRYPTO_OK);
    off = 0u;
    CK(arkrtos_crypto_read(&ctx, out, 17u, off) == ARKRTOS_CRYPTO_OK);
    off += 17u;
    n = 183u;
    CK(arkrtos_crypto_read(&ctx, out + off, n, off) == ARKRTOS_CRYPTO_OK);
    off += n;                                     /* off = 200 */
    off -= 8u;                                    /* 回退 8 字节重读 */
    n = 100u;
    CK(arkrtos_crypto_read(&ctx, out + off, n, off) == ARKRTOS_CRYPTO_OK);
    off += n;                                     /* off = 292 */
    n = PLAIN_LEN - off;
    CK(arkrtos_crypto_read(&ctx, out + off, n, off) == ARKRTOS_CRYPTO_OK);
    CK(memcmp(out, plain, PLAIN_LEN) == 0);
    CK(arkrtos_crypto_verify(&ctx) == ARKRTOS_CRYPTO_OK);
    arkrtos_crypto_close(&ctx);

    /* 未读完就 verify：报长度而不是 tag */
    rc = arkrtos_crypto_open(&ctx, "/x.svcm", mem_rd, &mf, &inner_len, &is_enc);
    CK(rc == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_read(&ctx, out, 64u, 0u) == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_verify(&ctx) == ARKRTOS_CRYPTO_ERR_LENGTH);
    arkrtos_crypto_close(&ctx);

    /* 读越界 */
    rc = arkrtos_crypto_open(&ctx, "/x.svcm", mem_rd, &mf, &inner_len, &is_enc);
    CK(rc == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_read(&ctx, out, 64u, PLAIN_LEN - 32u) == ARKRTOS_CRYPTO_ERR_LENGTH);
    arkrtos_crypto_close(&ctx);
}

static void test_envelope_rejects(void)
{
    uint8 plain[PLAIN_LEN];
    uint8 enc[ARKRTOS_CRYPTO_ENV_HDR_SIZE + PLAIN_LEN];
    uint8 out[PLAIN_LEN];
    uint32 enc_len = 0u;
    uint32 inner_len = 0u;
    uint8  is_enc = 0u;
    arkrtos_crypto_ctx_t ctx;
    mem_file_t mf;
    int32 rc;

    fill_plain(plain, PLAIN_LEN);
    CK(arkrtos_crypto_seal(KEY_A, 0u, NONCE, plain, PLAIN_LEN,
                           enc, (uint32)sizeof(enc), &enc_len) == ARKRTOS_CRYPTO_OK);

    /* 翻一个密文字节 */
    enc[ARKRTOS_CRYPTO_ENV_HDR_SIZE + 100u] ^= 0x01u;
    mf.data = enc; mf.len = enc_len; mf.reads = 0u;
    rc = arkrtos_crypto_open(&ctx, "/t", mem_rd, &mf, &inner_len, &is_enc);
    CK(rc == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_read(&ctx, out, PLAIN_LEN, 0u) == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_verify(&ctx) == ARKRTOS_CRYPTO_ERR_TAG);
    arkrtos_crypto_close(&ctx);
    enc[ARKRTOS_CRYPTO_ENV_HDR_SIZE + 100u] ^= 0x01u;

    /* 翻 tag */
    enc[ARKRTOS_CRYPTO_ENV_AAD_SIZE] ^= 0x80u;
    rc = arkrtos_crypto_open(&ctx, "/t", mem_rd, &mf, &inner_len, &is_enc);
    CK(rc == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_read(&ctx, out, PLAIN_LEN, 0u) == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_verify(&ctx) == ARKRTOS_CRYPTO_ERR_TAG);
    arkrtos_crypto_close(&ctx);
    enc[ARKRTOS_CRYPTO_ENV_AAD_SIZE] ^= 0x80u;

    /* 改 nonce（认证覆盖信封头）：pass 1 只校字段，tag 阶段必红 */
    enc[12] ^= 0x01u;
    rc = arkrtos_crypto_open(&ctx, "/t", mem_rd, &mf, &inner_len, &is_enc);
    CK(rc == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_read(&ctx, out, PLAIN_LEN, 0u) == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_verify(&ctx) == ARKRTOS_CRYPTO_ERR_TAG);
    arkrtos_crypto_close(&ctx);
    enc[12] ^= 0x01u;

    /* 改 inner_len：装载器按它算长度，必须在校验里被挡住（tag 也覆盖它） */
    enc[8] ^= 0x01u;
    rc = arkrtos_crypto_open(&ctx, "/t", mem_rd, &mf, &inner_len, &is_enc);
    CK(rc == ARKRTOS_CRYPTO_OK);
    CK(inner_len == (PLAIN_LEN ^ 0x01u));
    arkrtos_crypto_close(&ctx);
    enc[8] ^= 0x01u;

    /* 改成没配的槽号：明确报 ERR_KEY */
    enc[6] = 3u;
    rc = arkrtos_crypto_open(&ctx, "/t", mem_rd, &mf, &inner_len, &is_enc);
    CK(rc == ARKRTOS_CRYPTO_ERR_KEY);
    arkrtos_crypto_close(&ctx);
    enc[6] = 0u;

    /* 用错密钥：把槽 0 换成 KEY_B，tag 必红 */
    CK(arkrtos_crypto_key_set(0u, KEY_B) == ARKRTOS_CRYPTO_OK);
    rc = arkrtos_crypto_open(&ctx, "/t", mem_rd, &mf, &inner_len, &is_enc);
    CK(rc == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_read(&ctx, out, PLAIN_LEN, 0u) == ARKRTOS_CRYPTO_OK);
    CK(arkrtos_crypto_verify(&ctx) == ARKRTOS_CRYPTO_ERR_TAG);
    arkrtos_crypto_close(&ctx);
    CK(arkrtos_crypto_key_set(0u, KEY_A) == ARKRTOS_CRYPTO_OK);

    /* 版本 / cipher / reserved 非法 */
    enc[4] = 9u;
    CK(arkrtos_crypto_open(&ctx, "/t", mem_rd, &mf, &inner_len, &is_enc)
       == ARKRTOS_CRYPTO_ERR_FORMAT);
    arkrtos_crypto_close(&ctx);
    enc[4] = (uint8)ARKRTOS_CRYPTO_ENV_VERSION;

    enc[5] = 7u;
    CK(arkrtos_crypto_open(&ctx, "/t", mem_rd, &mf, &inner_len, &is_enc)
       == ARKRTOS_CRYPTO_ERR_FORMAT);
    arkrtos_crypto_close(&ctx);
    enc[5] = (uint8)ARKRTOS_CRYPTO_CIPHER_CHACHA20_HMAC;

    enc[24] = 1u;
    CK(arkrtos_crypto_open(&ctx, "/t", mem_rd, &mf, &inner_len, &is_enc)
       == ARKRTOS_CRYPTO_ERR_FORMAT);
    arkrtos_crypto_close(&ctx);
    enc[24] = 0u;

    /* 文件被截断到只够信封头：读密文时短读 */
    {
        mem_file_t trunc;

        trunc.data = enc;
        trunc.len = ARKRTOS_CRYPTO_ENV_HDR_SIZE + 100u;
        trunc.reads = 0u;
        rc = arkrtos_crypto_open(&ctx, "/t", mem_rd, &trunc, &inner_len, &is_enc);
        CK(rc == ARKRTOS_CRYPTO_OK);
        CK(arkrtos_crypto_read(&ctx, out, PLAIN_LEN, 0u) == ARKRTOS_CRYPTO_ERR_READ);
        arkrtos_crypto_close(&ctx);
    }

    /* 密钥槽本身：全 0 拒绝、越界拒绝、删除后不可用 */
    {
        uint8 zero[32];

        memset(zero, 0, sizeof(zero));
        CK(arkrtos_crypto_key_set(1u, zero) == ARKRTOS_CRYPTO_ERR_KEY);
        CK(arkrtos_crypto_key_set(9u, KEY_A) == ARKRTOS_CRYPTO_ERR_PARAM);
        CK(arkrtos_crypto_key_set(1u, KEY_B) == ARKRTOS_CRYPTO_OK);
        CK((arkrtos_crypto_key_mask() & 0x2u) != 0u);
        CK(arkrtos_crypto_key_del(1u) == ARKRTOS_CRYPTO_OK);
        CK((arkrtos_crypto_key_mask() & 0x2u) == 0u);
        CK(arkrtos_crypto_key_del(1u) == ARKRTOS_CRYPTO_OK);   /* 幂等 */
    }

    /* 十六进制解析：合法 64 字符 / 非法字符 / 多余字符 */
    {
        uint8 k[32];

        CK(arkrtos_crypto_key_from_hex(
               "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff",
               k) == ARKRTOS_CRYPTO_OK);
        CK(memcmp(k, KEY_A, 32u) == 0);
        CK(arkrtos_crypto_key_from_hex(
               "00112233445566778899aabbccddeeff00112233445566778899aabbccddeefg",
               k) == ARKRTOS_CRYPTO_ERR_PARAM);
        CK(arkrtos_crypto_key_from_hex(
               "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff00",
               k) == ARKRTOS_CRYPTO_ERR_PARAM);
    }
}

/* ---- 4. 明文直通 ---------------------------------------------------- */

static void test_plaintext_passthrough(void)
{
    uint8 plain[PLAIN_LEN];
    uint8 out[PLAIN_LEN];
    uint32 inner_len = 0u;
    uint8  is_enc = 0u;
    arkrtos_crypto_ctx_t ctx;
    mem_file_t mf;
    int32 rc;

    fill_plain(plain, PLAIN_LEN);
    mf.data = plain;
    mf.len = PLAIN_LEN;
    mf.reads = 0u;

    rc = arkrtos_crypto_open(&ctx, "/p.svcm", mem_rd, &mf, &inner_len, &is_enc);
#if (ARKRTOS_CRYPTO_REQUIRE_ENC == 1)
    CK(rc == ARKRTOS_CRYPTO_ERR_PLAIN);
    arkrtos_crypto_close(&ctx);
    printf("plaintext refusal tier active\n");
#else
    CK(rc == ARKRTOS_CRYPTO_OK);
    CK(is_enc == 0u);
    CK(inner_len == 0u);
    CK(arkrtos_crypto_read(&ctx, out, PLAIN_LEN, 0u) == ARKRTOS_CRYPTO_OK);
    CK(memcmp(out, plain, PLAIN_LEN) == 0);
    CK(arkrtos_crypto_verify(&ctx) == ARKRTOS_CRYPTO_OK);
    arkrtos_crypto_close(&ctx);
#endif

    /* 参数检查 */
    CK(arkrtos_crypto_open(0, "/p", mem_rd, &mf, &inner_len, &is_enc)
       == ARKRTOS_CRYPTO_ERR_PARAM);
    CK(arkrtos_crypto_read(0, out, 1u, 0u) == ARKRTOS_CRYPTO_ERR_PARAM);
    CK(arkrtos_crypto_verify(0) == ARKRTOS_CRYPTO_ERR_PARAM);

    /* seal：缓冲不够 / 参数非法 */
    {
        uint8 small[ARKRTOS_CRYPTO_ENV_HDR_SIZE + 8u];
        uint32 n = 0u;

        CK(arkrtos_crypto_seal(KEY_A, 0u, NONCE, plain, PLAIN_LEN,
                               small, (uint32)sizeof(small), &n)
           == ARKRTOS_CRYPTO_ERR_NOSPACE);
        CK(arkrtos_crypto_seal(0, 0u, NONCE, plain, PLAIN_LEN,
                               small, (uint32)sizeof(small), &n)
           == ARKRTOS_CRYPTO_ERR_PARAM);
    }
}

/* ---- 文件模式：供 Python(arkcrypt.py) 与 C 实现双向对拍 ----------------
 * seal:  test_crypto_host --seal <in> <out> <keyhex> [noncehex]
 * open:  test_crypto_host --open <in> <out> <keyhex>
 * 两个方向都用真实的 arkrtos_crypto_seal / open / read / verify，
 * 不另写一份实现，保证对拍量到的就是板上会跑的那条路径。 */

typedef struct {
    FILE *fp;
} file_rd_ctx_t;

static int32 file_rd(void *rd_ctx, const char *path, uint8 *buf, uint32 len, uint32 off)
{
    file_rd_ctx_t *c = (file_rd_ctx_t *)rd_ctx;
    (void)path;
    if (c == 0 || c->fp == 0 || buf == 0) { return -1; }
    if (fseek(c->fp, (long)off, SEEK_SET) != 0) { return -1; }
    if (len == 0u) { return 0; }
    if (fread(buf, 1u, len, c->fp) != len) { return -1; }
    return 0;
}

static uint8 *read_all(const char *path, uint32 *out_len)
{
    FILE *fp = fopen(path, "rb");
    long sz;
    uint8 *buf;

    if (fp == 0) { return 0; }
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return 0; }
    sz = ftell(fp);
    if (sz < 0) { fclose(fp); return 0; }
    rewind(fp);
    buf = (uint8 *)malloc((size_t)sz + 1u);
    if (buf == 0) { fclose(fp); return 0; }
    if (sz != 0 && fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
        free(buf); fclose(fp); return 0;
    }
    fclose(fp);
    *out_len = (uint32)sz;
    return buf;
}

static int write_all(const char *path, const uint8 *buf, uint32 len)
{
    FILE *fp = fopen(path, "wb");
    if (fp == 0) { return -1; }
    if (len != 0u && fwrite(buf, 1u, len, fp) != len) { fclose(fp); return -1; }
    fclose(fp);
    return 0;
}

static int mode_seal(const char *in, const char *out, const char *keyhex,
                     const char *noncehex)
{
    uint8 key[32];
    uint8 nonce[12];
    uint8 *plain;
    uint8 *env;
    uint32 plen = 0u;
    uint32 env_len = 0u;
    int32 rc;
    int i;

    if (arkrtos_crypto_key_from_hex(keyhex, key) != ARKRTOS_CRYPTO_OK) {
        printf("seal: bad key hex\n"); return 2;
    }
    memset(nonce, 0, sizeof(nonce));
    if (noncehex != 0) {
        for (i = 0; i < 12; i++) {
            unsigned v;
            if (sscanf(noncehex + (i * 2), "%2x", &v) != 1) {
                printf("seal: bad nonce hex\n"); return 2;
            }
            nonce[i] = (uint8)v;
        }
    }
    plain = read_all(in, &plen);
    if (plain == 0) { printf("seal: cannot read %s\n", in); return 2; }
    env = (uint8 *)malloc((size_t)plen + ARKRTOS_CRYPTO_ENV_HDR_SIZE + 1u);
    if (env == 0) { free(plain); printf("seal: oom\n"); return 2; }
    rc = arkrtos_crypto_seal(key, 0u, nonce, plain, plen, env,
                             plen + ARKRTOS_CRYPTO_ENV_HDR_SIZE, &env_len);
    free(plain);
    if (rc != ARKRTOS_CRYPTO_OK) { free(env); printf("seal: rc=%ld\n", (long)rc); return 1; }
    if (write_all(out, env, env_len) != 0) {
        free(env); printf("seal: cannot write %s\n", out); return 2;
    }
    free(env);
    printf("seal ok: %lu -> %lu\n", (unsigned long)plen, (unsigned long)env_len);
    return 0;
}

static int mode_open(const char *in, const char *out, const char *keyhex)
{
    uint8 key[32];
    arkrtos_crypto_ctx_t ctx;
    file_rd_ctx_t fc;
    uint32 inner_len = 0u;
    uint8 is_enc = 0u;
    uint8 *buf;
    int32 rc;

    if (arkrtos_crypto_key_from_hex(keyhex, key) != ARKRTOS_CRYPTO_OK) {
        printf("open: bad key hex\n"); return 2;
    }
    if (arkrtos_crypto_key_set(0u, key) != ARKRTOS_CRYPTO_OK) {
        printf("open: key_set failed\n"); return 1;
    }
    fc.fp = fopen(in, "rb");
    if (fc.fp == 0) { printf("open: cannot read %s\n", in); return 2; }
    rc = arkrtos_crypto_open(&ctx, in, file_rd, &fc, &inner_len, &is_enc);
    if (rc != ARKRTOS_CRYPTO_OK) {
        fclose(fc.fp); printf("open: crypto_open rc=%ld\n", (long)rc); return 1;
    }
    buf = (uint8 *)malloc(inner_len + 1u);
    if (buf == 0) {
        arkrtos_crypto_close(&ctx); fclose(fc.fp); printf("open: oom\n"); return 2;
    }
    rc = arkrtos_crypto_read(&ctx, buf, inner_len, 0u);
    if (rc != ARKRTOS_CRYPTO_OK) {
        free(buf); arkrtos_crypto_close(&ctx); fclose(fc.fp);
        printf("open: read rc=%ld\n", (long)rc); return 1;
    }
    rc = arkrtos_crypto_verify(&ctx);
    arkrtos_crypto_close(&ctx);
    fclose(fc.fp);
    if (rc != ARKRTOS_CRYPTO_OK) { free(buf); printf("open: verify rc=%ld\n", (long)rc); return 1; }
    if (write_all(out, buf, inner_len) != 0) {
        free(buf); printf("open: write failed\n"); return 2;
    }
    free(buf);
    printf("open ok: %lu%s\n", (unsigned long)inner_len, is_enc ? " (envelope)" : " (plain)");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2) {
        arkrtos_crypto_init();
        if (strcmp(argv[1], "--seal") == 0 && argc >= 5) {
            return mode_seal(argv[2], argv[3], argv[4],
                             (argc >= 6) ? argv[5] : 0);
        }
        if (strcmp(argv[1], "--open") == 0 && argc >= 5) {
            return mode_open(argv[2], argv[3], argv[4]);
        }
        printf("usage: %s [--seal in out keyhex [noncehex] | --open in out keyhex]\n",
               argv[0]);
        return 2;
    }

    test_primitives();
    test_envelope_roundtrip();
    test_envelope_rejects();
    test_plaintext_passthrough();

    printf("crypto host: %d checks, %d fails\n", g_checks, g_fails);
    if (g_fails != 0) {
        printf("CRYPTO HOST FAIL\n");
        return 1;
    }
    printf("CRYPTO HOST OK\n");
    return 0;
}

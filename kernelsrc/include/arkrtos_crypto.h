/**
* @file arkrtos_crypto.h
* @brief 程序的静态加密：文件系统里只存密文，运行时才在内存里解密
* @details 保护的是**算法与业务逻辑资产**，不是「防住有物理接触的攻击者」。
*          威胁模型写在 docs/程序加密存储与内存解密.md：
*            - 防的是「把 flash / NOR / 镜像文件抠出来看」这一层；
*            - 不防「连内核固件一起抠」——密钥在固件里，MCU 没有安全元件时
*              这就是上限，文档里必须这么写，不能吹成 TEE。
*
*          容器叫**信封**（envelope），与内层镜像（MiniApp 的 .svcm、ark_vm 的
*          .arkvm，乃至以后别的格式）完全解耦：
*
*              偏移 0    4   magic "ARKX"（小端 0x584B5241）
*              偏移 4    1   version = 1
*              偏移 5    1   cipher  = 1（ChaCha20 + HMAC-SHA256-128，Encrypt-then-MAC）
*              偏移 6    1   key_id  = 密钥槽号（0..ARKRTOS_CRYPTO_KEY_SLOTS-1）
*              偏移 7    1   reserved = 0
*              偏移 8    4   inner_len（内层镜像的明文长度，小端）
*              偏移 12  12   nonce
*              偏移 24   8   reserved = 0（全 0，必须）
*              偏移 32  16   tag = HMAC-SHA256(k_mac, hdr[0..32) || ciphertext)[0..16]
*              偏移 48   N    ciphertext = ChaCha20(k_enc, nonce, 计数器从 0 起) XOR 明文
*
*          两个子密钥由槽内主密钥派生，主密钥本身不直接当加密密钥用：
*              k_enc = SHA-256("arkrtos-env-enc" || key)
*              k_mac = SHA-256("arkrtos-env-mac" || key)
*          加密后再认证（Encrypt-then-MAC），认证覆盖信封头，所以 key_id / nonce /
*          inner_len 被改动一样过不了 tag——不会出现「改了头让解密用错长度」这种
*          半通过状态。tag 比对是常数时间比较。
*
*          为什么不是 poly1305：AES/Poly1305 这类实现在这颗核上要额外护住 130 位
*          大数运算；SHA-256 + ChaCha20 各一百来行、有 RFC 向量可对，宿主机单测
*          与 Python 工具能逐字节对上，比「看起来更标准」更值钱。两半都是标准
*          原语，Encrypt-then-MAC 组合也是标准的。
*
*          流式：内层镜像**不整体进 RAM**。装载器按原有分块顺序调用
*          arkrtos_crypto_read()，密文读进目的地后原地异或解密；ChaCha20 按
*          字节偏移可寻址（counter = off/64），所以「段尾回退重读几个字节」这类
*          装载器行为天然成立，MAC 只累加没算过的那一段（见 ctx->got）。
*
*          默认关（ARKRTOS_USE_CRYPTO=0）：kernelsrc/src/arkrtos_crypto.c 整文件
*          不参与编译，MiniApp / ark_vm 的装载路径与本开关引入前逐字节相同。
*
* @author xw
* @date 2026.12.11
*/

#ifndef __ARKRTOS_CRYPTO_H__
#define __ARKRTOS_CRYPTO_H__

#include "arkrtos_types.h"
#include "arkrtos_sha256.h"   /* 与签名/登录同一份 SHA-256 实现 */

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 信封魔数 "ARKX"（小端读作 0x584B5241）
 *  @note 普通镜像以 "SVCA"（0x53564341）或 .arkvm 的容器头开头，两者不会撞；
 *        魔数不匹配就按**明文**处理（除非 ARKRTOS_CRYPTO_REQUIRE_ENC=1）。 */
#define ARKRTOS_CRYPTO_ENV_MAGIC        (0x584B5241u)

/** @brief 信封格式版本 */
#define ARKRTOS_CRYPTO_ENV_VERSION      (1u)

/** @brief 信封头长度（字节），密文紧跟其后 */
#define ARKRTOS_CRYPTO_ENV_HDR_SIZE     (48u)

/** @brief 参与 MAC 的信封头前缀长度（tag 之前的全部字节） */
#define ARKRTOS_CRYPTO_ENV_AAD_SIZE     (32u)

/** @brief tag 长度（HMAC-SHA256 截断到 128 位） */
#define ARKRTOS_CRYPTO_TAG_SIZE         (16u)

/** @brief 主密钥长度 */
#define ARKRTOS_CRYPTO_KEY_SIZE         (32u)

/** @brief nonce 长度（ChaCha20 的 96 位 nonce） */
#define ARKRTOS_CRYPTO_NONCE_SIZE       (12u)

/** @brief 支持的 cipher id（信封头 offset 5） */
#define ARKRTOS_CRYPTO_CIPHER_CHACHA20_HMAC (1u)

/* 返回码。0 = 成功；负数 = 失败，语义与装载器一致（负数即错误码，不猜）。 */
#define ARKRTOS_CRYPTO_OK               (0)
/** @brief 信封头字段非法（版本/cipher/reserved/inner_len） */
#define ARKRTOS_CRYPTO_ERR_FORMAT       (-1)
/** @brief 密钥槽没配置 / 全 0 / key_id 越界 */
#define ARKRTOS_CRYPTO_ERR_KEY          (-2)
/** @brief tag 不匹配（篡改 / 用错密钥 / 文件被截断） */
#define ARKRTOS_CRYPTO_ERR_TAG          (-3)
/** @brief 底层读失败（读取回调返回非 0 / 短读） */
#define ARKRTOS_CRYPTO_ERR_READ         (-4)
/** @brief 读的字节数超过 inner_len，或 inner_len 与实际读到的对不上 */
#define ARKRTOS_CRYPTO_ERR_LENGTH       (-5)
/** @brief 开了 ARKRTOS_CRYPTO_REQUIRE_ENC 却拿到明文镜像 */
#define ARKRTOS_CRYPTO_ERR_PLAIN        (-6)
/** @brief 参数非法 */
#define ARKRTOS_CRYPTO_ERR_PARAM        (-7)
/** @brief 目标缓冲不够（seal 时 out_cap 不足） */
#define ARKRTOS_CRYPTO_ERR_NOSPACE      (-8)

/**
* @brief 读取回调：从 path 的 off 处读 len 字节到 buf
* @details 与装载器现有读取函数的签名一致（mini 的 read_exact / VFS 的
*          read_at 都套一层即可）。返回 0 表示整段读到了；非 0 一律按读失败。
*          要求「短读即失败」：不能靠块的残留字节把镜像补全。
*/
typedef int32 (*arkrtos_crypto_reader_t)(void *rd_ctx, const char *path,
                                         uint8 *buf, uint32 len, uint32 off);

/**
* @brief 一个信封的打开状态（调用者提供存储，故无 malloc／无隐藏静态）
* @details 一个装载路径一个（MiniApp 一个、ark_vm 一个），装载本身是串行的。
*          结构体约 300 字节，静态定义在各自 .c 里。
*/
typedef struct {
    uint8  enc;                         /* 1 = 信封；0 = 明文直通 */
    uint8  key_id;
    uint8  nonce[ARKRTOS_CRYPTO_NONCE_SIZE];
    uint8  k_enc[ARKRTOS_CRYPTO_KEY_SIZE];
    uint8  k_mac[ARKRTOS_CRYPTO_KEY_SIZE];
    uint8  got_tag[ARKRTOS_CRYPTO_TAG_SIZE];
    uint32 inner_len;
    uint32 got;                         /* 已交给 MAC 的明文字节数（升序水位） */
    arkrtos_sha256_t mac_in;            /* HMAC 内层（流式累加；外层在收尾时现算） */
    /* 明文直通时也要能转发读请求，所以回调与路径存在上下文里。 */
    arkrtos_crypto_reader_t rd;
    void *rd_ctx;
    const char *path;
} arkrtos_crypto_ctx_t;

/* ---- 原语（宿主机单测与 QEMU 自检都会直接调） ------------------------- */

/**
* @brief ChaCha20 流加密／解密（对称，同一函数两个方向）
* @param buf         原地加解密缓冲（可等于 in）
* @param len         字节数
* @param key         32 字节密钥
* @param nonce       12 字节 nonce
* @param stream_off  明文流里的起始字节偏移（counter = off/64，块内偏移 = off%64）
* @note 可寻址是刻意保留的：装载器会「回退重读 8 字节」，没有可寻址的流就得
*       把整镜像留一份，MCU 上付不起。
*/
void arkrtos_crypto_chacha20_xor(uint8 *buf, uint32 len,
                                 const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE],
                                 const uint8 nonce[ARKRTOS_CRYPTO_NONCE_SIZE],
                                 uint32 stream_off);

/** @brief HMAC-SHA256：一次性（out 32 字节） */
void arkrtos_crypto_hmac_sha256(uint8 out[32],
                                const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE],
                                const uint8 *data, uint32 len);

/* ---- 密钥槽 ----------------------------------------------------------- */

/**
* @brief 装上编译期默认密钥（ARKRTOS_CRYPTO_DEFAULT_KEY_HEX，槽 ARKRTOS_CRYPTO_DEFAULT_KEY_ID）
* @details 幂等；没定义默认密钥时是空操作。全 0 密钥被拒绝（防止「忘了配」变成
*          「谁都解得开」）。由 arkrtos_crypto_open() 首次调用时自动执行一次。
* @return 0 = 成功（或无需安装）；负数 = 默认密钥串非法
*/
int32 arkrtos_crypto_init(void);

/** @brief 配置一个槽位（key 全 0 或 id 越界都拒绝）。返回 0 / 负数 */
int32 arkrtos_crypto_key_set(uint8 id, const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE]);

/** @brief 删除一个槽位的密钥。返回 0（即使本来就没有） */
int32 arkrtos_crypto_key_del(uint8 id);

/** @brief 已配置的槽位掩码（bit i = 槽 i 有密钥）。诊断／`crypto info` 用 */
uint32 arkrtos_crypto_key_mask(void);

/** @brief 64 个十六进制字符 -> 32 字节密钥。返回 0 / 负数 */
int32 arkrtos_crypto_key_from_hex(const char *hex, uint8 out[ARKRTOS_CRYPTO_KEY_SIZE]);

/* ---- 信封 ------------------------------------------------------------- */

/**
* @brief 加密封装（宿主工具、测试与板上自检用）
* @param key       32 字节主密钥
* @param key_id    写进信封头的槽号（仅作标识，认证覆盖它）
* @param nonce     12 字节；同一密钥下**绝不能复用**（不同 nonce 由调用者保证）
* @param plain     内层镜像
* @param len       内层镜像长度
* @param out       输出缓冲
* @param out_cap   输出缓冲容量，至少 48 + len
* @param out_len   实际写入长度
* @return 0 / 负数
*/
int32 arkrtos_crypto_seal(const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE], uint8 key_id,
                          const uint8 nonce[ARKRTOS_CRYPTO_NONCE_SIZE],
                          const uint8 *plain, uint32 len,
                          uint8 *out, uint32 out_cap, uint32 *out_len);

/**
* @brief 打开一个镜像文件：识别信封、选密钥、初始化 MAC
* @param ctx        调用者提供的状态
* @param path       文件路径（传给读取回调）
* @param rd         读取回调
* @param rd_ctx     读取回调的上下文
* @param p_inner_len 出参：内层明文长度（明文时填 0）
* @param p_enc      出参：1 = 信封，0 = 明文
* @return 0 / 负数（负数值见 ARKRTOS_CRYPTO_ERR_*）
* @note 明文直通时本函数不去读整文件，后续 read 直接透传给回调。
*/
int32 arkrtos_crypto_open(arkrtos_crypto_ctx_t *ctx, const char *path,
                          arkrtos_crypto_reader_t rd, void *rd_ctx,
                          uint32 *p_inner_len, uint8 *p_enc);

/**
* @brief 读明文第 off..off+len 段（密文从 off+48 读，读进来后原地解密）
* @details 允许重复／回退读：MAC 只累加 got 之后的新字节；解密按偏移可重复。
* @return 0 / 负数
*/
int32 arkrtos_crypto_read(arkrtos_crypto_ctx_t *ctx, uint8 *buf, uint32 len, uint32 off);

/**
* @brief 校验 tag（必须在读完 inner_len 字节之后调用）
* @return 0 = 通过；ARKRTOS_CRYPTO_ERR_TAG = 失败；ERR_LENGTH = 没读全
*/
int32 arkrtos_crypto_verify(arkrtos_crypto_ctx_t *ctx);

/** @brief 清掉上下文里的密钥材料（任何退出路径都要调） */
void arkrtos_crypto_close(arkrtos_crypto_ctx_t *ctx);

/* ---- shell ------------------------------------------------------------ */

/** @brief `crypto` 命令（info / key add / key del / verify） */
int32 arkrtos_crypto_shell_cmd(int argc, char *argv[]);

#ifdef __cplusplus
}
#endif

#endif /* __ARKRTOS_CRYPTO_H__ */

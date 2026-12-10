/**
* @file arktcp_tls.h
* @brief TLS / DTLS 安全通道抽象（可插拔后端，对齐 Zephyr secure socket 分工）。
*
* 设计：
*   - 协议栈本身**不内置密码学实现**，只提供与传输无关的安全通道接口；
*     移植层用 mbedTLS / wolfSSL / TinyCrypt / 自研库注册一份 `arktcp_tls_backend_t`；
*   - 后端不直接操作网卡：协议栈把已建立的 TCP / UDP 连接包装成
*     `arktcp_tls_io_t`（send / recv 两个回调）交给后端，后端只做记录层加解密；
*   - 同一套接口同时覆盖 TLS（TCP 字节流）与 DTLS（UDP 数据报），
*     由 `arktcp_tls_cfg_t.datagram` 区分；
*   - 全部同步接口：`arktcp_tls_connect()` 内部按 `handshake_ms` 轮询，
*     `arktcp_tls_read/_write` 允许返回 `ARKTCP_ERR_WOULDBLOCK`（由调用方重试），
*     因此既可跑在裸机主循环，也可跑在 RTOS 任务里。
*
* 用法：
* @code
*   // 1) 移植层注册后端（进程级只需一次）
*   arktcp_tls_set_ops(&mbedtls_ops, &g_ctx);
*
*   // 2) 已建立 TCP 连接后升级为 TLS
*   arktcp_tls_io_t io;
*   arktcp_tls_io_socket(fd, &io);
*   arktcp_tls_cfg_t cfg = { 0 };
*   cfg.host = "example.com";      // SNI + 证书校验名
*   cfg.port = 443;
*   cfg.verify = ARKTCP_TLS_VERIFY_REQUIRED;
*   cfg.alpn = "http/1.1";
*   cfg.handshake_ms = 10000u;
*   arktcp_tls_t *t = arktcp_tls_connect(&cfg, &io);
*   arktcp_tls_write_all(t, req, req_len);
*   n = arktcp_tls_read(t, buf, sizeof(buf));
*   arktcp_tls_close(t);
* @endcode
*
* 后端实现约定（必须遵守）：
*   - `create()` 必须把传入的 `arktcp_tls_io_t` **按值复制**到自己的会话结构里，
*     调用方传入的多为栈上临时量；
*   - `write()` 返回已消费的明文字节数（>0）或负错误，部分写时调用方会重试；
*   - `read()` 返回明文字节数（>0）、0（对端关闭）或负错误；
*     `ARKTCP_ERR_WOULDBLOCK` 表示暂时无数据；
*   - `pending()` 返回已解密但尚未读出的字节数，不知道时返回 -1；
*   - `verify()` 返回 1 = 证书链/主机名校验通过，0 = 未通过，<0 = 不支持；
*   - `close()` 只释放会话资源，不关闭底层传输（由调用方负责）。
*/
#ifndef ARKTCP_TLS_H
#define ARKTCP_TLS_H

#include "arktcp_types.h"
#include "arktcp_socket.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 证书校验策略。 */
typedef enum {
    ARKTCP_TLS_VERIFY_NONE = 0,   /**< 不校验证书（仅调试） */
    ARKTCP_TLS_VERIFY_OPTIONAL = 1, /**< 校验但失败不中断（记录结果） */
    ARKTCP_TLS_VERIFY_REQUIRED = 2  /**< 校验失败即握手失败 */
} arktcp_tls_verify_t;

/** 安全通道配置。字符串字段只在 connect 期间使用，后端需要时自行复制。 */
typedef struct {
    const char *host;       /**< SNI / 证书主机名；NULL = 不发送 SNI、不校验名字 */
    uint16_t port;          /**< 对端端口（用于后端会话缓存键） */
    uint8_t datagram;       /**< 1 = DTLS（UDP），0 = TLS（TCP） */
    uint8_t verify;         /**< arktcp_tls_verify_t */
    const char *alpn;       /**< ALPN 协议列表（单个协议名，NULL = 不协商） */
    uint32_t handshake_ms;  /**< 握手超时（毫秒），0 使用 ARKTCP_CFG_TLS_HANDSHAKE_MS */
} arktcp_tls_cfg_t;

/** 底层字节通道：由协议栈或应用提供（典型实现见 `arktcp_tls_io_socket`）。 */
typedef struct {
    /** 写原始字节：>0 已写字节数，0 暂不可写，<0 错误。 */
    int (*send)(void *ctx, const uint8_t *buf, uint16_t len);
    /** 读原始字节：>0 读到字节数，0 对端关闭，<0 错误（WOULDBLOCK 表示暂无）。 */
    int (*recv)(void *ctx, uint8_t *buf, uint16_t len);
    void *ctx;              /**< 传给 send / recv 的上下文（如 socket fd） */
} arktcp_tls_io_t;

/** 安全通道句柄（后端自定义，协议栈只透传）。 */
typedef struct arktcp_tls arktcp_tls_t;

/** 后端实现的接口集。 */
typedef struct {
    /** 建立会话并准备握手（不得阻塞等待网络）。 */
    arktcp_tls_t *(*create)(const arktcp_tls_cfg_t *cfg,
                            const arktcp_tls_io_t *io, void *arg);
    /** 推进握手：OK 完成，WOULDBLOCK 需重试，其他为失败。 */
    arktcp_err_t (*handshake)(arktcp_tls_t *t);
    /** 写明文。 */
    int (*write)(arktcp_tls_t *t, const uint8_t *buf, uint16_t len);
    /** 读明文。 */
    int (*read)(arktcp_tls_t *t, uint8_t *buf, uint16_t len);
    /** 已解密可读字节数；未知返回 -1。 */
    int (*pending)(arktcp_tls_t *t);
    /** 证书校验结果：1 通过 / 0 未通过 / <0 不支持。 */
    int (*verify)(arktcp_tls_t *t);
    /** 释放会话（不关闭底层传输）。 */
    void (*close)(arktcp_tls_t *t);
} arktcp_tls_backend_t;

/* ---------------------------------------------------------------- */
/* 后端注册                                                          */
/* ---------------------------------------------------------------- */
/** 注册 TLS 后端；ops 为 NULL 表示卸载。arg 原样传给 create()。 */
arktcp_err_t arktcp_tls_set_ops(const arktcp_tls_backend_t *ops, void *arg);

/** 是否已注册可用后端。 */
int arktcp_tls_ready(void);

/* ---------------------------------------------------------------- */
/* 内置后端（PSK + AES-128-CCM，TLS 1.2 / DTLS 1.2）                 */
/* ---------------------------------------------------------------- */
/**
 * 配置内置后端的预共享密钥（进程级，单组凭据）。
 * @param identity  PSK identity（可为 NULL = 空 identity）
 * @param psk       密钥字节
 * @param len       密钥长度（1..ARKTCP_CFG_TLS_PSK_MAX；0 = 清空凭据）
 */
arktcp_err_t arktcp_tls_builtin_set_psk(const char *identity,
                                        const uint8_t *psk, uint16_t len);

/**
 * 启用/关闭内置后端的证书模式（ECDHE-ECDSA + AES-128-CCM[-8]）。
 * 默认关闭；开启后 ClientHello 会同时提供证书套件（若配置了 PSK 也保留 PSK 套件，
 * 由服务端选择），并在收到服务器证书时按已注册 CA 校验链与主机名。
 */
arktcp_err_t arktcp_tls_builtin_set_cert(int enable);

/**
 * 注册可信 CA（DER，进程级）。CA 数据只保存指针，必须在会话期间有效
 * （通常为常量表或 flash 中的证书）。
 */
arktcp_err_t arktcp_tls_builtin_add_ca(const uint8_t *der, uint32_t len);

/**
 * 设置当前 UTC 时间（Unix 秒）用于证书有效期校验。
 * 0 = 未知（此时跳过有效期检查，仍校验链与主机名）；建议由 SNTP/RTC 注入。
 */
void arktcp_tls_builtin_set_unix_time(int64_t sec);

/** 安装内置后端（arktcp_init 在 ARKTCP_CFG_TLS_BUILTIN=1 时自动调用）。 */
arktcp_err_t arktcp_tls_builtin_install(void);

/* ---------------------------------------------------------------- */
/* 通道生命周期                                                      */
/* ---------------------------------------------------------------- */
/**
 * 建立安全通道：create + 按配置轮询握手，直到完成或超时。
 * 返回句柄；失败返回 NULL（内部已释放会话，底层传输不受影响）。
 */
arktcp_tls_t *arktcp_tls_connect(const arktcp_tls_cfg_t *cfg,
                                 const arktcp_tls_io_t *io);

/** 关闭并释放安全通道（不关闭底层 TCP/UDP 连接）。 */
void arktcp_tls_close(arktcp_tls_t *t);

/** 证书校验结果：1 通过 / 0 未通过 / <0 未知或不支持。 */
int arktcp_tls_verified(arktcp_tls_t *t);

/** 已解密可读字节数；后端不支持时返回 0。 */
int arktcp_tls_pending(arktcp_tls_t *t);

/* ---------------------------------------------------------------- */
/* 数据收发                                                          */
/* ---------------------------------------------------------------- */
/** 写明文（可能部分写）：>0 已写，<0 错误（WOULDBLOCK 时调用方稍后重试）。 */
int arktcp_tls_write(arktcp_tls_t *t, const void *buf, uint16_t len);

/** 读明文：>0 字节数，0 对端关闭，<0 错误（WOULDBLOCK 时调用方稍后重试）。 */
int arktcp_tls_read(arktcp_tls_t *t, void *buf, uint16_t len);

/** 循环写满 len 字节；失败或超时返回已写字节数。 */
int arktcp_tls_write_all(arktcp_tls_t *t, const void *buf, uint16_t len,
                         uint32_t timeout_ms);

/** 循环读满 len 字节；对端关闭或失败返回已读字节数。 */
int arktcp_tls_read_all(arktcp_tls_t *t, void *buf, uint16_t len,
                        uint32_t timeout_ms);

/* ---------------------------------------------------------------- */
/* socket 适配                                                       */
/* ---------------------------------------------------------------- */
/**
 * 用已连接的 socket 填充 io（TCP 或已 connect 的 UDP 均可）。
 * io->ctx 保存 fd，backend 复制 io 结构后即可长期使用。
 */
arktcp_err_t arktcp_tls_io_socket(arktcp_sock_t fd, arktcp_tls_io_t *io);

/** 便利封装：直接以 socket 建立 TLS/DTLS 通道。 */
arktcp_tls_t *arktcp_tls_socket_connect(arktcp_sock_t fd,
                                        const arktcp_tls_cfg_t *cfg);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_TLS_H */

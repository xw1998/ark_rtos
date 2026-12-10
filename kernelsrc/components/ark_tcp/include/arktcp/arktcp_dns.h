/**
* @file arktcp_dns.h
* @brief DNS 解析客户端（RFC 1035 子集）。
*
* 支持 A/AAAA 记录查询、CNAME 跟随（有限深度）、多服务器轮询与超时重传；
* UDP 响应带 TC 截断位时自动改用 DNS over TCP（RFC 1035 4.2.2）重取。
* 另提供 DNS over TLS（RFC 7858）与 DNS over HTTPS（RFC 8484）同步接口：
* 二者只负责 DNS 报文与 TLS/HTTP 封装，TLS 会话由移植层用
* arktcp_dns_set_tls() 注入（与 lwIP + mbedTLS 的分工一致）。
* 不实现 EDNS0/DNSSEC。
*
* 使用：
*   arktcp_dns_set_server(0, &dns_ip);
*   arktcp_dns_gethostbyname("example.com", &addr, on_resolved, arg);
* 回调在协议栈上下文执行；返回前 addr 已填好。
*/
#ifndef ARKTCP_DNS_H
#define ARKTCP_DNS_H

#include "arktcp_types.h"
#include "arktcp_netif.h"
#include "arktcp_pbuf.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_DNS_NAME_MAX 128
#define ARKTCP_DNS_CNAME_DEPTH 3

/** 解析完成回调：addr 非 NULL 表示成功，NULL 表示失败（含超时）。 */
typedef void (*arktcp_dns_cb_t)(const char *name,
                                const arktcp_ip4_addr_t *addr, void *arg);

/** IPv6 解析回调：addr 非 NULL 表示成功。 */
typedef void (*arktcp_dns6_cb_t)(const char *name,
                                 const arktcp_ip6_addr_t *addr, void *arg);

arktcp_err_t arktcp_dns_init(void);

/** 设置 DNS 服务器（idx < ARKTCP_CFG_DNS_MAX_SERVERS）。 */
arktcp_err_t arktcp_dns_set_server(uint8_t idx, const arktcp_ip4_addr_t *ip);

/** 读取当前 DNS 服务器；未配置时 addr 置 0。 */
arktcp_err_t arktcp_dns_get_server(uint8_t idx, arktcp_ip4_addr_t *ip);

/** 发起解析。cb 可为 NULL（同步查询，结果通过 out_addr 返回）。 */
arktcp_err_t arktcp_dns_gethostbyname(const char *name,
                                      arktcp_ip4_addr_t *out_addr,
                                      arktcp_dns_cb_t cb, void *arg);

#if ARKTCP_CFG_IP6
/** 查询 AAAA 记录（IPv6 字面量可直接传入）。 */
arktcp_err_t arktcp_dns_gethostbyname6(const char *name,
                                       arktcp_ip6_addr_t *out_addr,
                                       arktcp_dns6_cb_t cb, void *arg);
#endif

/** TLS 字节流：由移植层的 TLS 实现（mbedTLS/wolfSSL/自研）提供。
 *  read 返回 >0 = 读到的字节数，0 = 对端关闭，<0 = 错误/超时；
 *  write 返回 >0 = 已写入字节数，<=0 = 错误。 */
typedef struct arktcp_tls_stream arktcp_tls_stream_t;

typedef struct {
    arktcp_tls_stream_t *(*open)(const char *host, uint16_t port, void *arg);
    int (*write)(arktcp_tls_stream_t *s, const uint8_t *buf, uint16_t len);
    int (*read)(arktcp_tls_stream_t *s, uint8_t *buf, uint16_t len);
    void (*close)(arktcp_tls_stream_t *s);
} arktcp_dns_tls_ops_t;

/** 安装 TLS 传输实现；ops 为 NULL 表示卸载（DoT/DoH 随即不可用）。 */
arktcp_err_t arktcp_dns_set_tls(const arktcp_dns_tls_ops_t *ops, void *arg);

/** 当前是否已安装 TLS 传输。 */
int arktcp_dns_tls_ready(void);

/** DNS over TLS（RFC 7858）：同步查询 A 记录。
 *  server 为证书校验用的主机名（可为 IP 字面量），port 一般为 853。 */
arktcp_err_t arktcp_dns_resolve_dot(const char *server, uint16_t port,
                                    const char *name,
                                    arktcp_ip4_addr_t *out_addr);

/** DNS over HTTPS（RFC 8484）：同步 POST application/dns-message。 */
arktcp_err_t arktcp_dns_resolve_doh(const char *host, uint16_t port,
                                    const char *path, const char *name,
                                    arktcp_ip4_addr_t *out_addr);

#if ARKTCP_CFG_IP6
arktcp_err_t arktcp_dns_resolve_dot6(const char *server, uint16_t port,
                                     const char *name,
                                     arktcp_ip6_addr_t *out_addr);
arktcp_err_t arktcp_dns_resolve_doh6(const char *host, uint16_t port,
                                     const char *path, const char *name,
                                     arktcp_ip6_addr_t *out_addr);
#endif

/** 查询是否仍在进行中（用于应用超时管理）。 */
int arktcp_dns_busy(void);

/** 清空本地 DNS 缓存。 */
void arktcp_dns_cache_clear(void);

/** UDP 响应转交（内部 UDP PCB 自动对接，一般无需直接调用）。 */
arktcp_err_t arktcp_dns_input(arktcp_pbuf_t *p,
                              const arktcp_ip4_addr_t *src,
                              const arktcp_ip4_addr_t *dst);
/** UDP 差错转交（ICMP 端口不可达等）。 */
void arktcp_dns_icmp_error(uint16_t src_port, uint16_t dst_port);

/** 定时器（内部已挂到 arktcp_tmr）。 */
void arktcp_dns_tmr(uint32_t now_ms);

/** 统计 */
typedef struct {
    uint32_t queries;
    uint32_t answers;
    uint32_t timeouts;
    uint32_t errors;
    uint32_t cache_hits;    /**< 正记录缓存命中 */
    uint32_t neg_hits;      /**< 负缓存命中 */
    uint32_t dedup_hits;    /**< 同名并发查询合并 */
    uint32_t tcp_fallbacks; /**< TC 截断后改用 TCP 次数 */
} arktcp_dns_stats_t;
void arktcp_dns_stats(arktcp_dns_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_DNS_H */

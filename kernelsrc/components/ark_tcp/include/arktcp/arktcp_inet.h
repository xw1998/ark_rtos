/**
* @file arktcp_inet.h
* @brief 地址字符串 <-> 二进制转换（BSD inet_pton / inet_ntop / inet_addr 兼容）。
*
* 与 libc 同名函数语义一致，但完全零依赖、无 stdio/sprintf，可安全用于裸机：
*   - arktcp_inet_pton() 严格解析，非法输入返回 0，成功返回 1；
*   - arktcp_inet_ntop() 失败返回 NULL（缓冲不足/地址族不支持）；
*   - arktcp_inet_addr() 失败返回 0xFFFFFFFF（与 BSD INADDR_NONE 一致）。
*
* 开关：ARKTCP_CFG_INET_UTIL（默认 1）。关闭后全部返回失败值，
* 供只使用二进制地址的极小配置裁剪。
*/
#ifndef ARKTCP_INET_H
#define ARKTCP_INET_H

#include "arktcp_cfg.h"
#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 地址族（与 arktcp_socket.h 的 ARKTCP_AF_* 取值一致） */
#ifndef ARKTCP_AF_INET
#define ARKTCP_AF_INET  2
#endif
#ifndef ARKTCP_AF_INET6
#define ARKTCP_AF_INET6 10
#endif

/** INADDR_NONE */
#define ARKTCP_INADDR_NONE 0xFFFFFFFFu

/** 点分十进制 / 冒号十六进制 -> 二进制。
 *  @param af   ARKTCP_AF_INET（dst 为 4 字节）或 ARKTCP_AF_INET6（16 字节）
 *  @param src  以 '\0' 结尾的字符串
 *  @param dst  输出缓冲（调用方保证长度）
 *  @return 1 成功，0 输入非法，-1 地址族不支持 */
int arktcp_inet_pton(int af, const char *src, void *dst);

/** 二进制 -> 点分十进制 / 压缩冒号十六进制（RFC 5952 最长零串压缩）。
 *  @param size 输出缓冲大小；至少 16（v4）/ 46（v6）
 *  @return dst，失败返回 NULL */
const char *arktcp_inet_ntop(int af, const void *src, char *dst, uint32_t size);

/** 点分十进制 -> 网络序 uint32；非法返回 ARKTCP_INADDR_NONE。 */
uint32_t arktcp_inet_addr(const char *cp);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_INET_H */

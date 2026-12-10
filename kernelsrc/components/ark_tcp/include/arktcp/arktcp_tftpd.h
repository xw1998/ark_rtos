/**
* @file arktcp_tftpd.h
* @brief TFTP 服务端（RFC 1350 + 2347/2348/2349 选项协商）。
*
* 与客户端互补：守护进程在 69/UDP 监听 RRQ/WRQ，为每个会话另开一个临时端口
* 的 PCB（标准 TFTP 语义），逐块 ACK、超时重传、重复块只重发 ACK。
* 文件读写全部通过回调注入，协议栈不依赖文件系统：
*   - RRQ（客户端下载）：open(write=0) → read(offset,len) 逐块取数
*   - WRQ（客户端上传）：open(write=1) → write(offset,len) 逐块落盘
* 支持 octet 与 netascii 两种模式（CRLF 转换与客户端实现对称），
* 选项 blksize / timeout / tsize（tsize 只回显，服务端不保证大小一致）。
*
* 裁剪：`ARKTCP_CFG_TFTPD=0` 时全部为空实现；槽位与缓冲在
* `ARKTCP_CFG_TFTPD_MAX` / `_BLKSIZE` 中静态分配，不使用堆。
*/
#ifndef ARKTCP_TFTPD_H
#define ARKTCP_TFTPD_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_TFTPD_PORT 69u
#define ARKTCP_TFTPD_NAME_MAX 64

/** 打开请求：write=1 表示客户端上传（WRQ），0 表示下载（RRQ）。
 *  返回 0 接受并回填 handle 与 size（下载时文件大小，未知填 0）；
 *  返回负值拒绝（-1 file not found，-2 access violation）。 */
typedef int (*arktcp_tftpd_open_cb_t)(const char *filename, int write,
                                      const arktcp_ip4_addr_t *peer,
                                      void **handle, uint32_t *size);
/** 读取最多 max 字节到 buf，返回实际字节数（0 = 文件结束，<0 = 出错）。 */
typedef int (*arktcp_tftpd_read_cb_t)(void *handle, uint32_t offset,
                                      uint8_t *buf, uint16_t max);
/** 写入 len 字节，返回 0 成功，<0 出错（会向客户端回 ERROR）。 */
typedef int (*arktcp_tftpd_write_cb_t)(void *handle, uint32_t offset,
                                       const uint8_t *buf, uint16_t len);
/** 会话关闭：err=0 正常结束，非 0 异常终止；total 为已传字节数。 */
typedef void (*arktcp_tftpd_close_cb_t)(void *handle, int err,
                                        uint32_t total);

typedef struct {
    uint32_t requests;   /**< 收到的 RRQ/WRQ 数 */
    uint32_t blocks;     /**< 已收发并确认的块数 */
    uint32_t retrans;    /**< 重传次数 */
    uint32_t errors;     /**< ERROR 报文收发（含拒绝） */
    uint32_t bytes;      /**< 成功传输的字节数 */
} arktcp_tftpd_stats_t;

/** 初始化（幂等）。 */
arktcp_err_t arktcp_tftpd_init(void);

/** 注册文件操作回调（都必须提供 open 与 close）。 */
void arktcp_tftpd_set_handlers(arktcp_tftpd_open_cb_t on_open,
                               arktcp_tftpd_read_cb_t on_read,
                               arktcp_tftpd_write_cb_t on_write,
                               arktcp_tftpd_close_cb_t on_close);

/** 启动监听（port=0 用 69）。重复启动返回 OK。 */
arktcp_err_t arktcp_tftpd_start(uint16_t port);

/** 停止监听并中止所有会话（不回调 close，用 arktcp_tftpd_stop 后自行清理）。 */
void arktcp_tftpd_stop(void);

int arktcp_tftpd_running(void);

/** 定时器（内部已挂到 arktcp_tmr）。 */
void arktcp_tftpd_tmr(uint32_t now_ms);

void arktcp_tftpd_stats(arktcp_tftpd_stats_t *out);
void arktcp_tftpd_reset_stats(void);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_TFTPD_H */

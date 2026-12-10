/**
* @file arktcp_tftp.h
* @brief TFTP 客户端（RFC 1350，含 blksize/timeout 选项协商 RFC 2347/2348/2349）。
*
* 支持下载（RRQ）与上传（WRQ）：
*   - 下载按块回调交付数据，回调返回负值即中止传输；
*   - 上传通过取数回调逐块索取数据，返回 0 表示文件结束；
*   - 逐块 ACK、超时重传、重复块检测、ERROR 报文处理；
*   - 静态槽位，块缓冲来自 pbuf 池，不使用堆。
*
* 传输模式：octet（默认，二进制）与 netascii（CRLF 行尾转换）。
* 选项协商：blksize / timeout / tsize（RFC 2347/2348/2349），服务器未回 OACK
* 时按默认值退回；下载时 tsize 可获知文件长度，上传时可声明长度。
*
* 限制：不做 multicast TFTP（RFC 2090），不做 IPv6 传输。
*/
#ifndef ARKTCP_TFTP_H
#define ARKTCP_TFTP_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARKTCP_TFTP_PORT 69u
#define ARKTCP_TFTP_NAME_MAX 64

/** 下载数据回调：data/len 为本块有效载荷；返回负值中止传输。 */
typedef arktcp_err_t (*arktcp_tftp_data_cb_t)(void *arg, const uint8_t *data,
                                              uint16_t len);
/** 上传取数回调：把最多 max 字节写入 buf，返回实际字节数，0 表示结束。 */
typedef int (*arktcp_tftp_read_cb_t)(void *arg, uint8_t *buf, uint16_t max);
/** 传输结束回调：err=OK 表示成功；total 为已传字节数。 */
typedef void (*arktcp_tftp_done_cb_t)(arktcp_err_t err, uint32_t total,
                                      void *arg);

/** 初始化（幂等）。 */
arktcp_err_t arktcp_tftp_init(void);

/** 传输选项（RFC 2347/2348/2349）。裸机零依赖，无堆分配。 */
typedef struct {
    uint16_t blksize;    /**< 请求的块大小（0 表示用默认 ARKTCP_CFG_TFTP_BLKSIZE） */
    uint16_t timeout_s;  /**< 请求的服务器重传超时秒数（0 表示用默认 2s） */
    uint32_t tsize;      /**< 上传：声明文件字节数（0 表示不协商）；下载：返回文件大小 */
    uint8_t netascii;    /**< 非 0 使用 netascii 模式（行尾 CRLF 转换），否则 octet */
} arktcp_tftp_opts_t;

/** 下载文件。返回 ERR_INPROGRESS 表示已发起。 */
arktcp_err_t arktcp_tftp_get(const arktcp_ip4_addr_t *server, uint16_t port,
                             const char *filename,
                             arktcp_tftp_data_cb_t on_data,
                             arktcp_tftp_done_cb_t on_done, void *arg);

/** 上传文件。 */
arktcp_err_t arktcp_tftp_put(const arktcp_ip4_addr_t *server, uint16_t port,
                             const char *filename,
                             arktcp_tftp_read_cb_t on_read,
                             arktcp_tftp_done_cb_t on_done, void *arg);

/**
 * 带选项的下载：opts 可为 NULL（等价 arktcp_tftp_get）。
 * opts->tsize 在传输结束后由协议栈回填为服务器声明的文件大小（未协商则不变）。
 * 注意：opts 指向的结构在传输期间由调用者持有，栈只读取/回填 tsize。
 */
arktcp_err_t arktcp_tftp_get_ex(const arktcp_ip4_addr_t *server, uint16_t port,
                                const char *filename,
                                arktcp_tftp_opts_t *opts,
                                arktcp_tftp_data_cb_t on_data,
                                arktcp_tftp_done_cb_t on_done, void *arg);

/** 带选项的上传（opts 可为 NULL）。 */
arktcp_err_t arktcp_tftp_put_ex(const arktcp_ip4_addr_t *server, uint16_t port,
                                const char *filename,
                                const arktcp_tftp_opts_t *opts,
                                arktcp_tftp_read_cb_t on_read,
                                arktcp_tftp_done_cb_t on_done, void *arg);

/** 取消所有进行中的传输（不回调）。 */
void arktcp_tftp_abort(void);

/** 是否有传输在进行。 */
int arktcp_tftp_busy(void);

/** 定时器（内部已挂到 arktcp_tmr）。 */
void arktcp_tftp_tmr(uint32_t now_ms);

typedef struct {
    uint32_t requests;   /**< 发出的 RRQ/WRQ 数（含重传） */
    uint32_t blocks;     /**< 已确认的块数 */
    uint32_t retrans;    /**< 重传次数 */
    uint32_t errors;     /**< 失败结束的传输数 */
    uint32_t bytes;      /**< 成功传输的字节数 */
} arktcp_tftp_stats_t;
void arktcp_tftp_stats(arktcp_tftp_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_TFTP_H */

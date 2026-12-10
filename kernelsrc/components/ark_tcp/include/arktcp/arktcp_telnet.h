/**
* @file arktcp_telnet.h
* @brief Telnet 服务端（RFC 854/855 命令与选项协商，RFC 857 ECHO、RFC 858 SGA）。
*
* 设计：
*   - 单执行上下文事件驱动，全部静态内存，无 malloc、无浮点；
*   - 监听端口（默认 23），accept 后进入会话槽位；
*   - 协商：连上即发 IAC WILL ECHO / IAC WILL SGA，并按对端 DO/DONT/WILL/WONT
*     应答；支持的选项仅 ECHO(1)、SUPPRESS_GO_AHEAD(3)、TERMINAL_TYPE(24)、
*     NAWS(31)，其余一律拒绝（DONT/WONT）；
*   - 数据：IAC 命令流被剥离，IAC IAC 还原为 0xFF；IAC SB ... IAC SE 子协商
*     整段跳过（NAWS 子协商解析为窗口大小）；
*   - 行模式（ARKTCP_CFG_TELNET_LINE_MODE=1，默认）：服务端本地回显，处理
*     BS/DEL 退格、CR/LF/NUL 提交，按行回调；超长行截断并回显响铃 BEL；
*   - 原始模式（=0）：逐块把解码后的字节交给回调，不做回显与行编辑；
*   - 发送方向自动转义 0xFF（IAC IAC），应用无需关心。
*
* 用法：
* @code
*   arktcp_telnet_set_handler(main, on_open, on_line, on_close, NULL);
*   arktcp_telnet_start(0);                  // 0 = 默认端口
*   arktcp_telnet_puts(s, "ark> ");
* @endcode
*
* 回调都在协议栈上下文执行，不得阻塞。
*/
#ifndef ARKTCP_TELNET_H
#define ARKTCP_TELNET_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 默认端口 */
#define ARKTCP_TELNET_PORT 23u

/* Telnet 命令（RFC 854） */
#define ARKTCP_TELNET_IAC  255u
#define ARKTCP_TELNET_DONT 254u
#define ARKTCP_TELNET_DO   253u
#define ARKTCP_TELNET_WONT 252u
#define ARKTCP_TELNET_WILL 251u
#define ARKTCP_TELNET_SB   250u
#define ARKTCP_TELNET_GA   249u
#define ARKTCP_TELNET_SE   240u

/* 选项 */
#define ARKTCP_TELNET_OPT_BINARY   0u
#define ARKTCP_TELNET_OPT_ECHO     1u
#define ARKTCP_TELNET_OPT_SGA      3u
#define ARKTCP_TELNET_OPT_TTYPE    24u
#define ARKTCP_TELNET_OPT_NAWS     31u
#define ARKTCP_TELNET_OPT_LINEMODE 34u

/** 会话句柄（不透明）。 */
typedef struct arktcp_telnet_session arktcp_telnet_session_t;

/** 新会话建立（已发完初始协商）。 */
typedef void (*arktcp_telnet_open_fn)(arktcp_telnet_session_t *s, void *arg);
/** 收到数据：行模式下为一行（不含 CR/LF），原始模式下为一块字节。 */
typedef void (*arktcp_telnet_data_fn)(arktcp_telnet_session_t *s,
                                      const uint8_t *data, uint16_t len,
                                      void *arg);
/** 会话结束（对端关闭、错误、空闲超时或被中止）。 */
typedef void (*arktcp_telnet_close_fn)(arktcp_telnet_session_t *s, void *arg);

/** 统计计数 */
typedef struct {
    uint32_t accepts;    /**< 成功建立并分配槽位的会话数 */
    uint32_t opens;      /**< 完成初始协商并回调 open 的会话数 */
    uint32_t closes;     /**< 关闭的会话数 */
    uint32_t lines;      /**< 行模式下提交的行数 */
    uint32_t msgs;       /**< 原始模式下的数据块数 */
    uint32_t bytes_in;   /**< 收到的（解码后）字节数 */
    uint32_t bytes_out;  /**< 发出的字节数（含转义/协商） */
    uint32_t rejects;    /**< 因槽位耗尽被拒绝的连接数 */
    uint32_t errors;     /**< 协商/协议错误次数 */
} arktcp_telnet_stats_t;

/** 登记回调（可在 start 前后任意时刻调用；NULL 表示清除）。 */
void arktcp_telnet_set_handler(arktcp_telnet_open_fn on_open,
                               arktcp_telnet_data_fn on_data,
                               arktcp_telnet_close_fn on_close, void *arg);

/** 初始化模块（可重复调用，完整复位会话池与监听状态）。 */
arktcp_err_t arktcp_telnet_init(void);

/** 启动监听；port=0 使用 ARKTCP_CFG_TELNET_PORT。重复调用幂等。 */
arktcp_err_t arktcp_telnet_start(uint16_t port);

/** 停止监听并中止全部会话。 */
void arktcp_telnet_stop(void);

/** 是否正在监听。 */
int arktcp_telnet_running(void);

/** 发送原始字节（自动转义 0xFF）；返回写出字节数，<0 为错误。 */
int arktcp_telnet_send(arktcp_telnet_session_t *s, const void *data,
                       uint16_t len);

/** 发送 NUL 结尾字符串（自动转义 0xFF）。 */
int arktcp_telnet_puts(arktcp_telnet_session_t *s, const char *str);

/** 主动关闭会话（先冲刷发送队列，随后中止）。 */
void arktcp_telnet_close(arktcp_telnet_session_t *s);

/** 当前活动会话数。 */
uint16_t arktcp_telnet_active(void);

/** 快照统计。 */
void arktcp_telnet_stats(arktcp_telnet_stats_t *out);

/** 清零统计。 */
void arktcp_telnet_reset_stats(void);

/** 周期任务：空闲超时检查。 */
void arktcp_telnet_tmr(uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_TELNET_H */

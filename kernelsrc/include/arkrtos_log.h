/**
* @file arkrtos_log.h
* @brief Ark RTOS 内核日志：分级输出 + 运行期过滤（内核侧接口）
* @details 设计沿用 mcu_framework 的 log 组件思路，并补上 Ark RTOS 需要的一环：
*
*            - 级别：NONE(0) < ERROR(1) < WARNING(2) < INFO(3) < DEBUG(4)，
*              数值越大越啰嗦（定义见 arkrtos_log_defs.h，与用户态共用）。
*            - 编译期裁剪：ARKRTOS_LOG_LEVEL 低于某条日志的级别时，该宏整体展开为
*              空语句，格式化代码根本不进二进制（省 Flash 也省栈）。
*            - 运行期过滤：arkrtos_log_set_level() 可随时收紧/放宽，配合 shell 的
*              `log <level>` 命令，现场不用重新烧写就能看细节。
*            - 输出格式（dmesg 风格）：[运行时间] <syslog 优先级>tag:行号 正文，
*              形如 "[    1.234] <6>VFS:347 mounted /mnt/data"。优先级按 syslog
*              取值：err=3 / warning=4 / info=6 / debug=7，与 Linux 的 `dmesg`
*              输出习惯一致；颜色只加在时间戳与优先级这段前缀上。
*            - 日志环（ARKRTOS_USE_LOG_RING，默认开）：保留最近若干字节的完整
*              日志行，供 shell 的 `dmesg` 命令事后回看。
*
*          与用户态（App / 驱动）的关系：
*            内核侧用本文件的 ARKRTOS_LOGE/W/I/D 宏，直接写串口，不做 SVC 切换；
*            用户态的对应接口在 arkrtos_ulog.h，格式串在用户侧格式化后经
*            SVC 0x19 交内核，由内核统一做级别过滤与输出——
*            这样「运行期级别」是全局一致的，shell 改一次，内核与所有 App
*            的日志同时变。
*
* @note 输出走控制台串口（SHELL_DEV_NAME），首次使用时惰性打开。日志只能在
*       任务上下文调用：设备框架的写接口不保证可重入，中断里请用调试器变量。
*/

#ifndef __ARKRTOS_LOG_H__
#define __ARKRTOS_LOG_H__

#include "arkrtos_types.h"
#include "arkrtos_log_defs.h"
#include <stdio.h>              /* snprintf：日志宏在栈缓冲里完成格式化 */

/* 返回码：值不得单独修改（多个名字共用 -1 是有意的，分名只为表意）。 */
#define ARKRTOS_LOG_ERR_DEVICE   (-1)   /* 没有可写的控制台设备 */
#define ARKRTOS_LOG_ERR_PARAM    (-1)   /* 消息指针为空 */
#define ARKRTOS_LOG_ERR_DISABLED (-1)   /* 日志服务未编入（#else 桩） */


#ifdef __cplusplus
extern "C" {
#endif

/* 单条日志正文缓冲（栈上分配，函数返回即释放，无动态内存） */
#ifndef ARKRTOS_LOG_BUF_SIZE
#define ARKRTOS_LOG_BUF_SIZE  (128)
#endif

/* dmesg 日志环容量（字节，见 ARKRTOS_USE_LOG_RING）。存整行格式化日志，
 * 满时覆盖最旧。 */
#ifndef ARKRTOS_LOG_RING_SIZE
#define ARKRTOS_LOG_RING_SIZE  (4096)
#endif

/* ============================================================
 * 内核侧 API
 * ============================================================ */

/**
* @brief 日志模块初始化（打开控制台串口，装载配置里的初始级别）
* @details 需在设备框架初始化之后、调度启动之前调用；重复调用无害。
*/
void   arkrtos_log_init(void);

/**
* @brief 设置运行期日志级别
* @param level ARKRTOS_LOG_NONE..ARKRTOS_LOG_DEBUG
* @note 超出范围的值不改变当前级别（避免误配导致全体静音）。
*/
void   arkrtos_log_set_level(uint32 level);

/**
* @brief 取当前运行期日志级别
*/
uint32 arkrtos_log_get_level(void);

/**
* @brief 输出一条已完成格式化的日志（内核内部与 SVC 0x19 共用此出口）
* @param level 级别；高于当前运行期级别时直接丢弃
* @param tag   标签（短字符串，通常是大写模块名）
* @param line  源码行号；用户态传 0 时不打印行号
* @param msg   正文（已格式化，为空时直接返回）
*/
void   arkrtos_log_emit(uint32 level, const char *tag, uint32 line, const char *msg);

/**
* @brief SVC 0x19 的服务入口（用户态 App / 驱动调用）
* @param level 级别
* @param tag   标签字符串地址（已由分发层校验）
* @param msg   正文地址（已由分发层校验）
* @return 0=已处理（含被级别过滤），-1=参数非法
*/
int32  arkrtos_log_svc(uint32 level, const char *tag, const char *msg);

/* ============================================================
 * Console sink (SHELL_DEV_NAME)
 *
 * One physical serial port carries three writers that can talk at the
 * same time: kernel log lines (task context), the shell (task context)
 * and user mode output relayed by the kernel through SVC 0x10 (handler
 * context).  Without a common lock a line gets cut in half by another
 * writer - and the console is exactly the channel you rely on once
 * something has already gone wrong.
 *
 * Every writer therefore pushes one complete output unit through here.
 *
 * The lock is a plain busy flag, deliberately WITHOUT masking interrupts:
 * the console device is interrupt driven, so masking them stops the
 * transmit FIFO from draining and the line gets shredded by dropped bytes.
 * Acquisition spins for a bounded time and then gives up - the caller
 * writes anyway.  Losing the guarantee (a rare splice) is acceptable;
 * dropping output or deadlocking a handler that waits for a task which
 * cannot run is not.
 *
 * Byte pacing: each byte of a unit waits for room in the transmit pipe
 * (128 bytes, drained by the TXE interrupt) instead of being dropped when
 * the pipe is full, so a burst longer than the pipe stays intact.  See
 * ARKRTOS_CONSOLE_TX_WAIT in arkrtos_log.c.
 *
 * Held time must stay short.  Do not hold it across a blocking wait.
 * ============================================================ */

/**
* @brief Console device handle, negative while the console is not open
*/
int32  arkrtos_console_handle(void);

/**
* @brief Is this handle the console device?
* @return 1 = yes, 0 = no
*/
int32  arkrtos_console_is_handle(int32 handle);

/**
* @brief Write one complete output unit atomically
* @param p_data byte stream, need not be NUL terminated
* @param len    byte count
* @return bytes accepted, -1 when the console is not open
*/
int32  arkrtos_console_write(const uint8 *p_data, uint32 len);

/**
* @brief Console bytes the writer gave up on (real output loss)
* @details Counts bytes that were still not accepted after the whole wait
*          budget, i.e. output that never left the MCU.  Distinguishes a
*          retry (FIFO full, room appeared) from a loss.  Non zero means
*          the transmit pipe stayed full for the entire budget; raise
*          ARKRTOS_CONSOLE_TX_WAIT or slow the producers down.
*/
uint32 arkrtos_console_tx_drop_count(void);

/**
* @brief Take the console across several write calls
* @details For composite output such as colour escape + prompt + reset.
* @return 1 = held, 0 = console stayed busy and the caller must not release
*/
int32  arkrtos_console_lock(void);

/**
* @brief Release the console
* @note Must only be called when arkrtos_console_lock() returned 1.
*/
void   arkrtos_console_unlock(void);

/**
* @brief One output line assembled from several raw writes (kernel tasks only)
* @details arkrtos_board_puts()/putu() 是板级的裸字节出口，它们不加锁：
*          由几段拼出来的一行（例如演示任务的心跳行）会被「拿着控制台锁
*          的写者」从中间劈开——内核日志行、Shell 一次命令输出、用户态经
*          SVC 转发的写都走 arkrtos_console_write()，它们都持锁。所以
*          自拼行的内核任务必须整行持锁：
*
*              int32 held = ARKRTOS_CONSOLE_LINE_BEGIN();
*              arkrtos_board_puts("[A] round="); ... arkrtos_board_puts("\n");
*              ARKRTOS_CONSOLE_LINE_END(held);
*
*          ARKRTOS_USE_LOG=0 时锁退化为「没拿到」，宏照常展开，调用方直写。
*          持锁时间必须是一行的量级：不要在锁内做阻塞等待或长计算。
* @return 1 = 已持有，0 = 控制台一直忙（照写，但不要解别人持有的锁）
*/
#define ARKRTOS_CONSOLE_LINE_BEGIN()      arkrtos_console_lock()

/**
* @brief Release a line taken by ARKRTOS_CONSOLE_LINE_BEGIN()
* @param held ARKRTOS_CONSOLE_LINE_BEGIN() 的返回值
*/
#define ARKRTOS_CONSOLE_LINE_END(held)    \
    do { if((held) != 0) { arkrtos_console_unlock(); } } while(0)

/* 整行缓冲：一次性格式化的那一行能写多长（超出截断，不拆行） */
#ifndef ARKRTOS_CONSOLE_LINE_BUF_SIZE
#define ARKRTOS_CONSOLE_LINE_BUF_SIZE     (192)
#endif

/**
* @brief 写出一整行（取一次控制台锁，整串交给板级出口）
* @details 「一行 = 一次调用」的推荐写口。与 arkrtos_board_puts() 的区别只有
*          一点：整串在锁内写完，别人插不进来。示例里的心跳行、报告行都应
*          走这个入口（或下面的 ARKRTOS_CONSOLE_PRINTF），而不是几次 board
*          裸写自己拼。
* @param s NUL 结尾的字符串；板级出口负责 '\n' -> "\r\n"
* @return 写出的字符数；参数为空返回 ARKRTOS_LOG_ERR_PARAM
*/
int32  arkrtos_console_puts(const char *s);

/**
* @brief How many times a console unit was written without the lock
* @details Non zero means the console was busy for longer than the bounded
*          spin budget; output is intact but may have been spliced.  A
*          diagnostic counter, not an error path.
*/
uint32 arkrtos_console_busy_count(void);

/* ============================================================
 * dmesg 日志环（ARKRTOS_USE_LOG_RING）
 *
 * 保留最近 ARKRTOS_LOG_RING_SIZE 字节的完整日志行（含时间戳/优先级前缀与
 * 行尾），满时覆盖最旧。整块可编译期关闭：关掉后 ring 相关调用仍在，
 * capacity() 返回 0，shell 的 dmesg 命令据此回一条明确提示而不是空白。
 * ============================================================ */

/**
* @brief 日志环容量（字节）；0 表示环被编译期关闭
*/
uint32 arkrtos_log_ring_capacity(void);

/**
* @brief 环内当前有效的字节数
*/
uint32 arkrtos_log_ring_used(void);

/**
* @brief 把环内容按「最旧→最新」顺序交给回调（可能分两段调用，跨越环尾）
* @param put 回调：data/len 为一段连续字节（不保证 NUL 结尾）
* @param arg 透传给回调
* @return 交给回调的总字节数（= arkrtos_log_ring_used()）
*/
uint32 arkrtos_log_ring_dump(void (*put)(const char *data, uint32 len, void *arg), void *arg);

/**
* @brief 清空日志环
*/
void   arkrtos_log_ring_clear(void);

#ifdef __cplusplus
}
#endif

/* ============================================================
 * 整行格式化输出（任务上下文）
 *
 * 一次调用 = 一次格式化 + 一次取锁 + 一整行写出，所以任何持锁写者都插不进
 * 这一行的中间。用法：
 *
 *     ARKRTOS_CONSOLE_PRINTF("[sched] r=%u cur1=%08x q=%u\n", round, out[0], out[1]);
 *
 * 格式串走的是 libc 的 snprintf（与 ARKRTOS_LOGI 一族同一依赖），加上下面这
 * 个「一行 = 一次调用」的整行出口——两者合起来是内核与示例的默认写法。
 * 超长行按 ARKRTOS_CONSOLE_LINE_BUF_SIZE 截断（宁可少字，不劈行）。
 * ============================================================ */
#define ARKRTOS_CONSOLE_PRINTF(...)                                          \
    do {                                                                  \
        char arkrtos_line_buf_[ARKRTOS_CONSOLE_LINE_BUF_SIZE];                \
        (void)snprintf(arkrtos_line_buf_, sizeof(arkrtos_line_buf_), __VA_ARGS__); \
        (void)arkrtos_console_puts(arkrtos_line_buf_);                        \
    } while(0)

/* ============================================================
 * 内核侧日志宏
 *
 * 用法：
 *     ARKRTOS_LOGI("LOADER", "slot %u installed, %u bytes", slot, size);
 *
 * 展开后先做编译期判定（级别不够则整条消失），再做运行期判定，
 * 最后格式化到栈缓冲再交给 arkrtos_log_emit()。
 * ============================================================ */

#define ARKRTOS_LOG_EMIT_(lvl, tag, ...)                                    \
    do {                                                                  \
        char arkrtos_log_buf_[ARKRTOS_LOG_BUF_SIZE];                          \
        (void)snprintf(arkrtos_log_buf_, sizeof(arkrtos_log_buf_), __VA_ARGS__); \
        arkrtos_log_emit((lvl), (tag), (uint32)__LINE__, arkrtos_log_buf_);    \
    } while(0)

#if (ARKRTOS_LOG_LEVEL >= ARKRTOS_LOG_ERROR)
#define ARKRTOS_LOGE(tag, ...)                                              \
    do {                                                                  \
        if(arkrtos_log_get_level() >= ARKRTOS_LOG_ERROR)                      \
        {                                                                 \
            ARKRTOS_LOG_EMIT_(ARKRTOS_LOG_ERROR, tag, __VA_ARGS__);            \
        }                                                                 \
    } while(0)
#else
#define ARKRTOS_LOGE(tag, ...)    do { } while(0)
#endif

#if (ARKRTOS_LOG_LEVEL >= ARKRTOS_LOG_WARNING)
#define ARKRTOS_LOGW(tag, ...)                                              \
    do {                                                                  \
        if(arkrtos_log_get_level() >= ARKRTOS_LOG_WARNING)                    \
        {                                                                 \
            ARKRTOS_LOG_EMIT_(ARKRTOS_LOG_WARNING, tag, __VA_ARGS__);          \
        }                                                                 \
    } while(0)
#else
#define ARKRTOS_LOGW(tag, ...)    do { } while(0)
#endif

#if (ARKRTOS_LOG_LEVEL >= ARKRTOS_LOG_INFO)
#define ARKRTOS_LOGI(tag, ...)                                              \
    do {                                                                  \
        if(arkrtos_log_get_level() >= ARKRTOS_LOG_INFO)                       \
        {                                                                 \
            ARKRTOS_LOG_EMIT_(ARKRTOS_LOG_INFO, tag, __VA_ARGS__);             \
        }                                                                 \
    } while(0)
#else
#define ARKRTOS_LOGI(tag, ...)    do { } while(0)
#endif

#if (ARKRTOS_LOG_LEVEL >= ARKRTOS_LOG_DEBUG)
#define ARKRTOS_LOGD(tag, ...)                                              \
    do {                                                                  \
        if(arkrtos_log_get_level() >= ARKRTOS_LOG_DEBUG)                      \
        {                                                                 \
            ARKRTOS_LOG_EMIT_(ARKRTOS_LOG_DEBUG, tag, __VA_ARGS__);            \
        }                                                                 \
    } while(0)
#else
#define ARKRTOS_LOGD(tag, ...)    do { } while(0)
#endif

#endif /* __ARKRTOS_LOG_H__ */

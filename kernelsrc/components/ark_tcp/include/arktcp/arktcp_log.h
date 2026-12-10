/**
* @file arktcp_log.h
* @brief 分级日志。核心内部只调用 ARKTCP_LOG_x() 宏，日志的去向（串口、
*        RTT、环形缓冲、丢弃）完全由移植层/应用决定。
*
* 两级过滤：
*   1. 编译期：ARKTCP_CFG_LOG_LEVEL 作为默认级别（默认 0 = 全关），
*      配合链接期裁剪时可以把 arktcp_logf 整个去掉；
*   2. 运行期：arktcp_log_set_level() 可在现场动态调整（例如现场排查
*      时临时开到 DEBUG），不改变已编译进去的调用点。
*
* 线程模型：与协议栈一致，日志应在同一执行上下文中输出；移植层若在
*   arktcp_port_log() 里写阻塞串口，请注意不要在 ISR 中直接调用日志。
*/
#ifndef ARKTCP_LOG_H
#define ARKTCP_LOG_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 级别定义（数值越大越啰嗦） */
#define ARKTCP_LOG_NONE   0
#define ARKTCP_LOG_ERROR  1
#define ARKTCP_LOG_WARN   2
#define ARKTCP_LOG_INFO   3
#define ARKTCP_LOG_DEBUG  4

/** 日志输出钩子。level 为上面的级别；msg 保证以 NUL 结尾。 */
typedef void (*arktcp_log_fn)(int level, const char *msg);

/** 设置运行期级别（0 = 全关）。返回值无。 */
void arktcp_log_set_level(int level);

/** 读取当前运行期级别。 */
int arktcp_log_get_level(void);

/** 安装自定义输出钩子；传 NULL 恢复默认（转调 arktcp_port_log）。 */
void arktcp_log_set_handler(arktcp_log_fn fn);

/** 输出一条已格式化的消息。level 高于当前级别时直接丢弃。 */
void arktcp_log(int level, const char *msg);

/** printf 风格输出。超过 ARKTCP_CFG_LOG_BUF-1 字节时截断（仍保证 NUL）。
 *  ARKTCP_CFG_LOG_FORMAT=0 时不格式化，直接输出 fmt 原文（可变参数被忽略），
 *  用于不链接 stdio 的裁剪构建。 */
void arktcp_logf(int level, const char *fmt, ...);

/** 当前级别是否会输出 level。 */
#define ARKTCP_LOG_ENABLED(level) ((level) <= arktcp_log_get_level())

/** 便捷输出宏（级别常量与宏名区分，避免同名冲突）。 */
#define ARKTCP_LOGE(...)   arktcp_logf(ARKTCP_LOG_ERROR, __VA_ARGS__)
#define ARKTCP_LOGW(...)   arktcp_logf(ARKTCP_LOG_WARN, __VA_ARGS__)
#define ARKTCP_LOGI(...)   arktcp_logf(ARKTCP_LOG_INFO, __VA_ARGS__)
#define ARKTCP_LOGD(...)   arktcp_logf(ARKTCP_LOG_DEBUG, __VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_LOG_H */

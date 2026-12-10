/**
* @file arktcp_shell.h
* @brief 网络命令行（net shell）：命令注册 + 行解析 + 内置诊断命令。
*
* 对标 Zephyr 的 `net shell`：把协议栈状态通过一个极小的命令表
* 暴露给串口/控制台/Telnet，便于现场排查。设计约定：
*   - 不依赖 stdio：输出统一走 `arktcp_shell_out_fn` 回调，由应用决定
*     写串口、写 Telnet 会话还是丢进环形缓冲；
*   - 不分配内存：命令表与行缓冲都是静态槽位；
*   - 只读为主：内置命令不改协议栈配置（`log` 除外，它改运行期日志级别）；
*   - 可裁剪：`ARKTCP_CFG_SHELL=0` 时全部为空实现，符号仍在。
*
* 用法：
*   arktcp_shell_register("app_ctl", "app_ctl <start|stop>", my_cmd, my_ctx);
*   arktcp_shell_exec("netstat", out_fn, uart_ctx);
*
* 内置命令：`help`、`version`、`iface`、`netstat`、`log`。
*/
#ifndef ARKTCP_SHELL_H
#define ARKTCP_SHELL_H

#include "arktcp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 输出回调：返回实际写出的字节数（<0 表示失败，命令执行会中止）。 */
typedef int (*arktcp_shell_out_fn)(void *arg, const char *text, uint16_t len);

/** 命令处理函数：argc/argv 已经按空白切分，argv[0] 是命令名。
 *  返回 0 表示成功，非 0 会作为执行的返回值透传。 */
typedef int (*arktcp_shell_cmd_fn)(int argc, char **argv, void *arg);

/** 注册命令（同名以先注册者为准）。name 会被拷贝，其余指针按值保存
 *  （help 与 arg 必须长期有效）。 */
arktcp_err_t arktcp_shell_register(const char *name, const char *help,
                                   arktcp_shell_cmd_fn fn, void *arg);

/** 注销命令。 */
arktcp_err_t arktcp_shell_unregister(const char *name);

/** 已注册命令数（含内置）。 */
int arktcp_shell_count(void);

/** 执行一行命令。line 会被复制到内部缓冲，调用方可以传常量字符串。
 *  返回 0 = 成功，<0 = 无此命令/参数错误/输出失败。 */
int arktcp_shell_exec(const char *line, arktcp_shell_out_fn out, void *out_arg);

/** 打印帮助（等价执行 "help"）。 */
int arktcp_shell_help(arktcp_shell_out_fn out, void *out_arg);

#ifdef __cplusplus
}
#endif

#endif /* ARKTCP_SHELL_H */

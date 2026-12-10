/**
* @file arktcp_log.c
* @brief 分级日志的默认实现：级别过滤 + 转交移植层钩子。
*/
#include "arktcp.h"
#include "arktcp_priv.h"
#include "arktcp_log.h"

#include <stdarg.h>
#if ARKTCP_CFG_LOG_FORMAT
#include <stdio.h>
#endif

static int g_log_level = ARKTCP_CFG_LOG_LEVEL;
static arktcp_log_fn g_log_fn;

void arktcp_log_set_level(int level)
{
    if (level < ARKTCP_LOG_NONE) {
        level = ARKTCP_LOG_NONE;
    } else if (level > ARKTCP_LOG_DEBUG) {
        level = ARKTCP_LOG_DEBUG;
    }
    g_log_level = level;
}

int arktcp_log_get_level(void)
{
    return g_log_level;
}

void arktcp_log_set_handler(arktcp_log_fn fn)
{
    g_log_fn = fn;
}

void arktcp_log(int level, const char *msg)
{
    if (level > g_log_level || msg == NULL) {
        return;
    }
    if (g_log_fn != NULL) {
        g_log_fn(level, msg);
    } else {
        arktcp_port_log(level, msg);
    }
}

void arktcp_logf(int level, const char *fmt, ...)
{
#if ARKTCP_CFG_LOG_FORMAT
    char buf[ARKTCP_CFG_LOG_BUF];
    va_list ap;
    int n;

    if (level > g_log_level || fmt == NULL) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) {
        buf[0] = '\0';
    }
    buf[sizeof(buf) - 1u] = '\0';
    arktcp_log(level, buf);
#else
    /* 不链接 stdio 的裁剪构建：忽略可变参数，只输出格式串原文 */
    arktcp_log(level, fmt);
#endif
}

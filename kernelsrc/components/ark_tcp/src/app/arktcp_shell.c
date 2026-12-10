/**
* @file arktcp_shell.c
* @brief net shell 实现：静态命令表 + 行解析 + 内置诊断命令。
*
* 解析规则：按空格/TAB 切分，最多 ARKTCP_CFG_SHELL_ARGS 个参数，
* 行长度上限 ARKTCP_CFG_SHELL_LINE（超出被截断）。输出统一走回调，
* 内部用定长栈缓冲拼装，不依赖 printf / malloc。
*
* 内置命令在执行期通过 g_sh_out/g_sh_out_arg 拿到输出回调（协议栈是单
* 执行上下文，命令执行不会重入），因此命令表里的函数签名保持简洁。
*/
#include "arktcp_priv.h"
#include "arktcp.h"
#include "arktcp_shell.h"

#include <string.h>

#if ARKTCP_CFG_SHELL

#define SH_CMDS  ARKTCP_CFG_SHELL_CMDS
#define SH_ARGS  ARKTCP_CFG_SHELL_ARGS
#define SH_LINE  ARKTCP_CFG_SHELL_LINE

typedef struct {
    const char *name;
    const char *help;
    arktcp_shell_cmd_fn fn;
    void *arg;
} sh_cmd_t;

static void sh_install_builtins(void);

static sh_cmd_t g_sh_cmds[SH_CMDS];
static int g_sh_used;
static char g_sh_line[SH_LINE];
static char g_sh_argbuf[SH_ARGS][24];
static arktcp_shell_out_fn g_sh_out;
static void *g_sh_out_arg;

/* ---------------- 输出辅助 ---------------- */

static int sh_out(const char *text, uint16_t len)
{
    if (g_sh_out == NULL) {
        return (int)len;
    }
    return g_sh_out(g_sh_out_arg, text, len);
}

static int sh_str(const char *s)
{
    return sh_out(s, (uint16_t)strlen(s));
}

static void sh_app(char *buf, uint16_t max, uint16_t *pos, const char *s)
{
    while (*s != '\0' && (uint16_t)(*pos + 1u) < max) {
        buf[(*pos)++] = *s++;
    }
    buf[*pos] = '\0';
}

static void sh_app_num(char *buf, uint16_t max, uint16_t *pos, uint32_t v)
{
    char b[12];
    int i = (int)sizeof(b);

    b[--i] = '\0';
    do {
        b[--i] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && i > 0);
    sh_app(buf, max, pos, &b[i]);
}

/** 点分十进制（addr 为网络序 32 位，不能按字节直接打印：小端序会反过来）。 */
static void sh_app_ip(char *buf, uint16_t max, uint16_t *pos,
                      const arktcp_ip4_addr_t *ip)
{
    uint32_t v = ip->addr;

    sh_app_num(buf, max, pos, (v >> 24) & 0xFFu);
    sh_app(buf, max, pos, ".");
    sh_app_num(buf, max, pos, (v >> 16) & 0xFFu);
    sh_app(buf, max, pos, ".");
    sh_app_num(buf, max, pos, (v >> 8) & 0xFFu);
    sh_app(buf, max, pos, ".");
    sh_app_num(buf, max, pos, v & 0xFFu);
}

static int sh_flush(char *buf, uint16_t max, uint16_t *pos)
{
    int rc;

    if ((uint16_t)(*pos + 1u) < max) {
        buf[(*pos)++] = '\n';
    }
    buf[*pos] = '\0';
    rc = sh_out(buf, *pos);
    *pos = 0;
    return rc;
}

/* ---------------- 命令表 ---------------- */

static sh_cmd_t *sh_find(const char *name)
{
    int i;

    for (i = 0; i < g_sh_used; i++) {
        if (strcmp(g_sh_cmds[i].name, name) == 0) {
            return &g_sh_cmds[i];
        }
    }
    return NULL;
}

arktcp_err_t arktcp_shell_register(const char *name, const char *help,
                                   arktcp_shell_cmd_fn fn, void *arg)
{
    if (name == NULL || name[0] == '\0' || fn == NULL) {
        return ARKTCP_ERR_VAL;
    }
    if (sh_find(name) != NULL) {
        return ARKTCP_ERR_USE;
    }
    if (g_sh_used >= (int)SH_CMDS) {
        return ARKTCP_ERR_MEM;
    }
    g_sh_cmds[g_sh_used].name = name;
    g_sh_cmds[g_sh_used].help = help;
    g_sh_cmds[g_sh_used].fn = fn;
    g_sh_cmds[g_sh_used].arg = arg;
    g_sh_used++;
    return ARKTCP_ERR_OK;
}

arktcp_err_t arktcp_shell_unregister(const char *name)
{
    int i;

    for (i = 0; i < g_sh_used; i++) {
        if (strcmp(g_sh_cmds[i].name, name) == 0) {
            int j;

            for (j = i; j + 1 < g_sh_used; j++) {
                g_sh_cmds[j] = g_sh_cmds[j + 1];
            }
            g_sh_used--;
            return ARKTCP_ERR_OK;
        }
    }
    return ARKTCP_ERR_NOTFOUND;
}

int arktcp_shell_count(void)
{
    sh_install_builtins();
    return g_sh_used;
}

/* ---------------- 内置命令 ---------------- */

static int sh_builtin_help(int argc, char **argv, void *arg)
{
    int i;
    char line[96];

    ARKTCP_UNUSED(argc);
    ARKTCP_UNUSED(argv);
    ARKTCP_UNUSED(arg);
    if (sh_str("commands:\n") < 0) {
        return -1;
    }
    for (i = 0; i < g_sh_used; i++) {
        uint16_t pos = 0;

        sh_app(line, sizeof(line), &pos, "  ");
        sh_app(line, sizeof(line), &pos, g_sh_cmds[i].name);
        if (g_sh_cmds[i].help != NULL) {
            sh_app(line, sizeof(line), &pos, " - ");
            sh_app(line, sizeof(line), &pos, g_sh_cmds[i].help);
        }
        if (sh_flush(line, sizeof(line), &pos) < 0) {
            return -1;
        }
    }
    return 0;
}

static int sh_builtin_version(int argc, char **argv, void *arg)
{
    char line[48];
    uint16_t pos = 0;

    ARKTCP_UNUSED(argc);
    ARKTCP_UNUSED(argv);
    ARKTCP_UNUSED(arg);
    sh_app(line, sizeof(line), &pos, "ark_tcp ");
    sh_app_num(line, sizeof(line), &pos, (uint32_t)ARKTCP_VERSION_MAJOR);
    sh_app(line, sizeof(line), &pos, ".");
    sh_app_num(line, sizeof(line), &pos, (uint32_t)ARKTCP_VERSION_MINOR);
    sh_app(line, sizeof(line), &pos, ".");
    sh_app_num(line, sizeof(line), &pos, (uint32_t)ARKTCP_VERSION_PATCH);
    return sh_flush(line, sizeof(line), &pos) < 0 ? -1 : 0;
}

static int sh_builtin_iface(int argc, char **argv, void *arg)
{
    arktcp_netif_t *n;
    uint32_t idx = 0;

    ARKTCP_UNUSED(argc);
    ARKTCP_UNUSED(argv);
    ARKTCP_UNUSED(arg);
    for (n = arktcp_netif_list(); n != NULL; n = n->next) {
        char line[128];
        uint16_t pos = 0;

        sh_app(line, sizeof(line), &pos, "if");
        sh_app_num(line, sizeof(line), &pos, idx++);
        sh_app(line, sizeof(line), &pos, ": ");
        sh_app_ip(line, sizeof(line), &pos, &n->ip);
        sh_app(line, sizeof(line), &pos, "/");
        sh_app_ip(line, sizeof(line), &pos, &n->netmask);
        sh_app(line, sizeof(line), &pos, " gw ");
        sh_app_ip(line, sizeof(line), &pos, &n->gw);
        sh_app(line, sizeof(line), &pos, " mtu ");
        sh_app_num(line, sizeof(line), &pos, n->mtu);
        sh_app(line, sizeof(line), &pos,
               (n->flags & ARKTCP_NETIF_FLAG_UP) != 0u ? " up" : " down");
        if ((n->flags & ARKTCP_NETIF_FLAG_LINK_UP) != 0u) {
            sh_app(line, sizeof(line), &pos, " link-up");
        }
        if (sh_flush(line, sizeof(line), &pos) < 0) {
            return -1;
        }
    }
    return 0;
}

static int sh_builtin_netstat(int argc, char **argv, void *arg)
{
    char buf[768];

    ARKTCP_UNUSED(argc);
    ARKTCP_UNUSED(argv);
    ARKTCP_UNUSED(arg);
    (void)arktcp_netstat_format(buf, (uint32_t)sizeof(buf));
    return sh_str(buf) < 0 ? -1 : 0;
}

static int sh_builtin_log(int argc, char **argv, void *arg)
{
    char line[48];
    uint16_t pos = 0;

    ARKTCP_UNUSED(arg);
    if (argc < 2) {
        sh_app(line, sizeof(line), &pos, "log level: ");
        sh_app_num(line, sizeof(line), &pos, (uint32_t)arktcp_log_get_level());
        return sh_flush(line, sizeof(line), &pos) < 0 ? -1 : 0;
    }
    if (argv[1][1] != '\0' || argv[1][0] < '0' || argv[1][0] > '4') {
        return -1;
    }
    arktcp_log_set_level((int)(argv[1][0] - '0'));
    return 0;
}

static const struct {
    const char *name;
    const char *help;
    arktcp_shell_cmd_fn fn;
} g_sh_builtins[] = {
    { "help",    "列出所有命令",                        sh_builtin_help },
    { "version", "协议栈版本",                          sh_builtin_version },
    { "iface",   "网卡列表（地址/掩码/网关/MTU/状态）", sh_builtin_iface },
    { "netstat", "连接表 + 网卡计数快照",               sh_builtin_netstat },
    { "log",     "log [0-4]：查看/设置运行期日志级别",  sh_builtin_log }
};

static void sh_install_builtins(void)
{
    uint16_t i;
    uint16_t n = (uint16_t)(sizeof(g_sh_builtins) / sizeof(g_sh_builtins[0]));

    for (i = 0; i < n; i++) {
        /* 已注册（例如被 unregister 过又重新装载）时忽略 ERR_USE */
        (void)arktcp_shell_register(g_sh_builtins[i].name,
                                    g_sh_builtins[i].help,
                                    g_sh_builtins[i].fn, NULL);
    }
}

int arktcp_shell_help(arktcp_shell_out_fn out, void *out_arg)
{
    arktcp_shell_out_fn old_out = g_sh_out;
    void *old_arg = g_sh_out_arg;
    int rc;

    sh_install_builtins();
    g_sh_out = out;
    g_sh_out_arg = out_arg;
    rc = sh_builtin_help(0, NULL, NULL);
    g_sh_out = old_out;
    g_sh_out_arg = old_arg;
    return rc;
}

int arktcp_shell_exec(const char *line, arktcp_shell_out_fn out, void *out_arg)
{
    char *argv[SH_ARGS];
    int argc = 0;
    uint16_t i = 0;
    uint16_t n = 0;
    sh_cmd_t *cmd;
    arktcp_shell_out_fn old_out;
    void *old_arg;
    int rc;

    if (line == NULL) {
        return ARKTCP_ERR_VAL;
    }
    sh_install_builtins();
    /* 复制并切分（原地按空格/TAB 断开），参数超长截断。 */
    while (line[i] != '\0' && n + 1u < (uint16_t)SH_LINE) {
        g_sh_line[n++] = line[i++];
    }
    g_sh_line[n] = '\0';

    i = 0;
    while (g_sh_line[i] != '\0' && argc < (int)SH_ARGS) {
        uint16_t k = 0;

        while (g_sh_line[i] == ' ' || g_sh_line[i] == '\t') {
            i++;
        }
        if (g_sh_line[i] == '\0') {
            break;
        }
        while (g_sh_line[i] != '\0' && g_sh_line[i] != ' ' &&
               g_sh_line[i] != '\t') {
            if (k + 1u < (uint16_t)sizeof(g_sh_argbuf[argc])) {
                g_sh_argbuf[argc][k++] = g_sh_line[i];
            }
            i++;
        }
        g_sh_argbuf[argc][k] = '\0';
        argv[argc] = g_sh_argbuf[argc];
        argc++;
    }
    if (argc == 0) {
        return 0;
    }
    old_out = g_sh_out;
    old_arg = g_sh_out_arg;
    g_sh_out = out;
    g_sh_out_arg = out_arg;
    cmd = sh_find(argv[0]);
    if (cmd == NULL) {
        rc = sh_str("unknown command: ");
        if (rc >= 0) {
            (void)sh_str(argv[0]);
            (void)sh_str("\n");
        }
        g_sh_out = old_out;
        g_sh_out_arg = old_arg;
        return ARKTCP_ERR_NOTFOUND;
    }
    rc = cmd->fn(argc, argv, cmd->arg);
    g_sh_out = old_out;
    g_sh_out_arg = old_arg;
    return rc;
}

#endif /* ARKTCP_CFG_SHELL */

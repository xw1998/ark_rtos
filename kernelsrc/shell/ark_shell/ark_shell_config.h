/* ============================================================
 * ark_shell_config.h - Shell Global Configuration
 *
 * All tunable parameters are centralized here. Modify this file
 * when changing MCU or adjusting features.
 * ============================================================ */
#ifndef ARK_SHELL_CONFIG_H
#define ARK_SHELL_CONFIG_H

/* 先经 arkrtos_types.h 吃 autoconf：粗粒度 Linux 兼容全档（T149）的子开关
 * 展开块在那里、必须赶在 autoconf 的 #ifndef ... 0 之前；shell 的翻译单元
 * 最早包含的是本文件，所以这里也得走同一条路。 */
#include <arkrtos_types.h>
/* Pull the generated Kconfig header so a Kconfig override reaches this file.
 * Every default below is #ifndef-guarded, so an absent header changes nothing. */
#include <arkrtos_autoconf.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Basic Configuration ---- */

/* Maximum command line length (including '\0') */
#define ARK_SHELL_LINE_SIZE           128

/* Maximum number of arguments (including command name itself) */
#define ARK_SHELL_MAX_ARGS            16

/* Maximum capacity of command registry.  Must stay above the next free slot
 * plus the `need` upper bound in register_kernel_commands() (5 built-ins +
 * 49 kernel commands = 54, plus 9 optional ones, plus the 4 downloadable-
 * module commands), with headroom for app/driver commands that share the
 * same table.  80 leaves room for another feature without touching this. */
#define ARK_SHELL_MAX_COMMANDS        80

/* Prompt string (fallback when ARKRTOS_SHELL_PROMPT_LINUX is 0) */
#define ARK_SHELL_PROMPT              "ark> "

/* Linux-style prompt: user@host:cwd$ with a working directory. */
#ifndef ARKRTOS_SHELL_PROMPT_LINUX
#define ARKRTOS_SHELL_PROMPT_LINUX    1
#endif

/* Shell operators: quotes and escapes, command sequences (; && ||),
 * pipelines (|) and file redirection (> >> <).  Defaulted on here so
 * the framework still builds when no Kconfig header is generated. */
#ifndef ARKRTOS_SHELL_REDIRECT
#define ARKRTOS_SHELL_REDIRECT        1
#endif

/* Console gate -------------------------------------------------------
 * When the kernel enables a console gate (ARKRTOS_USE_SHELL_AUTH), the gate
 * decides whether a word may run at all.  The hook sits in run_stage() before
 * the command lookup, so it covers the kernel command table *and* the
 * exec fallback that turns "./prog" into a program - a gate that only hid
 * commands would leave the back door open.
 * Off (the default) compiles the call site out entirely.
 * ------------------------------------------------------------------- */
#ifndef ARK_SHELL_ENABLE_GATE
#if defined(ARKRTOS_USE_SHELL_AUTH) && (ARKRTOS_USE_SHELL_AUTH == 1)
#define ARK_SHELL_ENABLE_GATE         1
#else
#define ARK_SHELL_ENABLE_GATE         0
#endif
#endif

/* Bytes per capture slot; a pipeline alternates two of them. */
#ifndef ARKRTOS_SHELL_REDIRECT_BUF
#define ARKRTOS_SHELL_REDIRECT_BUF    1024
#endif

/* Exec fallback -------------------------------------------------------
 * When an unknown command word looks like a path (/x, ./x, ../x), hand it to
 * the platform before printing "command not found".  That is what makes a
 * typed program name behave like a shell rather than like a menu.
 *
 * Tied to ARKRTOS_USE_ELF: the board header (or the generated autoconf) sets
 * it, and every other build keeps the macro at 0, which compiles the call site
 * out entirely - no size change, no link dependency on the loader.
 * ------------------------------------------------------------------- */
#ifndef ARK_SHELL_ENABLE_EXEC_FALLBACK
#if defined(ARKRTOS_USE_ELF) && (ARKRTOS_USE_ELF == 1)
#define ARK_SHELL_ENABLE_EXEC_FALLBACK 1
#else
#define ARK_SHELL_ENABLE_EXEC_FALLBACK 0
#endif
#endif

/* Identity shown in the Linux-style prompt, and the working-directory limits. */
#define ARK_SHELL_USER                "ark"
#define ARK_SHELL_HOSTNAME            "arkrtos"
#define ARK_SHELL_HOME                "/"
#define ARK_SHELL_PATH_SIZE           96
#define ARK_SHELL_PROMPT_SIZE         96

/* Welcome message ----------------------------------------------------
 * Ark RTOS: the product banner goes here, not in arkrtos_shell.c, because
 * ark_shell_init() prints this string and only then draws the prompt -
 * anything the kernel task prints after init would land below an
 * already-drawn prompt.  The art is plain ASCII: figlet "standard" rendering
 * of "ARK RTOS" (44 columns, 5 rows); set ARK_SHELL_WELCOME_ART to 0 for the
 * plain line.  Regenerate it whenever the product name changes - this art
 * still spelled the pre-rename "SVCRTOS" until 2026-11-05.
 * ------------------------------------------------------------------- */
#define ARK_SHELL_WELCOME_ART         1
#if (ARK_SHELL_WELCOME_ART == 1)
#define ARK_SHELL_WELCOME             \
    "\r\n"                        \
    "    _    ____  _  __  ____ _____ ___  ____\r\n"  \
    "   / \\  |  _ \\| |/ / |  _ \\_   _/ _ \\/ ___|\r\n"  \
    "  / _ \\ | |_) | ' /  | |_) || || | | \\___ \\\r\n"  \
    " / ___ \\|  _ <| . \\  |  _ < | || |_| |___) |\r\n"  \
    "/_/   \\_\\_| \\_\\_|\\_\\ |_| \\_\\|_| \\___/|____/\r\n"  \
    "\r\n"                        \
    "Ark RTOS kernel shell - type 'help' for commands.\r\n\r\n"
#else
#define ARK_SHELL_WELCOME             \
    "\r\n"                        \
    "Ark Shell v1.0\r\n"          \
    "Type 'help' for commands.\r\n\r\n"
#endif

/* ---- History System Configuration ---- */
#define ARK_SHELL_HISTORY_CAPACITY    8      /* Number of history entries.
                                              * Ark RTOS: lowered from upstream 32 to 8;
                                              * the history buffer lives in the kernel RAM
                                              * budget (8 x 128 = 1KB instead of 4KB). */
#define ARK_SHELL_HISTORY_LINE_SIZE   128    /* Max length per history entry */

/* ---- Autocomplete Configuration ---- */
#define ARK_SHELL_MAX_COMPLETIONS     16     /* Max candidates shown by Tab */
#define ARK_SHELL_TAB_COLS            4      /* Max columns per row in the Tab candidate list */
#define ARK_SHELL_TERM_COLS           80     /* Terminal width in columns; the candidate list is
                                              * packed to fit it (see ark_shell_autocomplete.c) */

/* ---- ESC Sequence Buffer ---- */
#define ARK_SHELL_ESC_BUF_SIZE        16     /* Max length of escape sequence */

/* ---- ESC Timeout (milliseconds) ---- */
#define ARK_SHELL_ESC_TIMEOUT_MS      50

/* ---- Feature Switches (1=enable, 0=disable) ----
 * Every switch is #ifndef-guarded and falls back to its Kconfig symbol
 * (ARKRTOS_SHELL_*, generated into arkrtos_autoconf.h) when the compiler
 * line does not set the ARK_SHELL_ENABLE_* macro directly.  Turning a
 * switch off compiles the feature out: history drops the command ring and
 * arrow-key navigation, history search drops Ctrl+R (and is forced off
 * whenever history itself is off), autocomplete drops the Tab probe, and
 * color turns every escape sequence into an empty string. */
#ifndef ARK_SHELL_ENABLE_HISTORY
#if defined(ARKRTOS_SHELL_HISTORY) && (ARKRTOS_SHELL_HISTORY == 0)
#define ARK_SHELL_ENABLE_HISTORY      0
#else
#define ARK_SHELL_ENABLE_HISTORY      1
#endif
#endif

#ifndef ARK_SHELL_ENABLE_AUTOCOMPLETE
#if defined(ARKRTOS_SHELL_AUTOCOMPLETE) && (ARKRTOS_SHELL_AUTOCOMPLETE == 0)
#define ARK_SHELL_ENABLE_AUTOCOMPLETE 0
#else
#define ARK_SHELL_ENABLE_AUTOCOMPLETE 1
#endif
#endif

#ifndef ARK_SHELL_ENABLE_HISTORY_SEARCH
#if !ARK_SHELL_ENABLE_HISTORY
#define ARK_SHELL_ENABLE_HISTORY_SEARCH 0
#elif defined(ARKRTOS_SHELL_HISTORY_SEARCH)
#define ARK_SHELL_ENABLE_HISTORY_SEARCH (ARKRTOS_SHELL_HISTORY_SEARCH ? 1 : 0)
#else
#define ARK_SHELL_ENABLE_HISTORY_SEARCH 1
#endif
#endif
#if !ARK_SHELL_ENABLE_HISTORY && ARK_SHELL_ENABLE_HISTORY_SEARCH
#undef ARK_SHELL_ENABLE_HISTORY_SEARCH
#define ARK_SHELL_ENABLE_HISTORY_SEARCH 0
#endif

#ifndef ARK_SHELL_ENABLE_COLOR
#if defined(ARKRTOS_SHELL_COLOR) && (ARKRTOS_SHELL_COLOR == 0)
#define ARK_SHELL_ENABLE_COLOR        0
#else
#define ARK_SHELL_ENABLE_COLOR        1
#endif
#endif

/* ---- Color Definitions ---- */
#if ARK_SHELL_ENABLE_COLOR
#define ARK_SHELL_COLOR_PROMPT        "\x1b[1;32m"  /* Bright green */
#define ARK_SHELL_COLOR_ERROR         "\x1b[1;31m"  /* Bright red */
#define ARK_SHELL_COLOR_INFO          "\x1b[36m"    /* Cyan */
#define ARK_SHELL_COLOR_RESET         "\x1b[0m"     /* Reset */
#else
#define ARK_SHELL_COLOR_PROMPT        ""
#define ARK_SHELL_COLOR_ERROR         ""
#define ARK_SHELL_COLOR_INFO          ""
#define ARK_SHELL_COLOR_RESET         ""
#endif

#ifdef __cplusplus
}
#endif

#endif /* ARK_SHELL_CONFIG_H */

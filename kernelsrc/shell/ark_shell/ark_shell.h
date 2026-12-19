/* ============================================================
 * ark_shell.h - Shell Main Struct and Core API
 *
 * This is the top-level header of the entire Ark Shell framework.
 * It contains:
 *   - ark_shell_t main struct (packs all subsystem states together)
 *   - ark_shell_init() initialization
 *   - ark_shell_run() main loop (non-blocking, processes one byte per call)
 *   - ark_shell_set_uart_mode() runtime UART mode switching
 *
 * Typical usage:
 *   #include "ark_shell.h"
 *   ark_shell_t g_shell;
 *   ark_shell_init(&g_shell, 115200);
 *   while (1) {
 *       ark_shell_run(&g_shell);
 *       // ... other tasks ...
 *   }
 * ============================================================ */
#ifndef ARK_SHELL_H
#define ARK_SHELL_H

#include "ark_shell_config.h"
#include "platform.h"
#include "ark_shell_line_editor.h"
#include "ark_shell_history.h"
#include "ark_shell_commands.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================
 * ark_shell_state_t - Byte processing state machine states
 * ============================================================ */
typedef enum {
    STATE_NORMAL = 0,   /* Normal state */
    STATE_ESC,          /* Received ESC(0x1B), waiting for next byte */
    STATE_ESC_BRACKET,  /* Received ESC[ or ESCO, waiting for sequence end */
    STATE_SEARCH        /* Ctrl+R history search in progress (optional) */
} ark_shell_state_t;

/* ============================================================
 * ark_shell_t - Shell main struct
 *
 * The entire Shell needs only this one global instance variable.
 * ============================================================ */
/* Maximum candidates a completer may return in one Tab press. */
#define ARK_SHELL_COMPLETE_MAX        32

/* External completion provider.  Given the word under the cursor and whether
 * it is the first word on the line, fill cand[] with up to max NUL-terminated
 * candidates and return how many were written.  The core only knows command
 * names; a provider (e.g. the VFS path completer) covers the rest.  A
 * directory candidate must end with '/' so Tab does not stop at it. */
struct ark_shell_s;
typedef int (*ark_shell_complete_fn)(struct ark_shell_s *shell,
                                     const char *word, int is_first,
                                     char cand[][ARK_SHELL_LINE_SIZE],
                                     int max);

/* Console gate.  Called with the command word about to run (after alias
 * expansion, before the lookup); returning non-zero refuses it, and the gate
 * is responsible for saying why.  The kernel installs one for the console
 * login (SEC-G01); the shell core only knows the signature. */
typedef int (*ark_shell_gate_fn)(const char *name);

typedef struct ark_shell_s {
    line_editor_t     editor;                              /* Line editor */
#if ARK_SHELL_ENABLE_HISTORY
    history_t         history;                             /* Command history */
#endif
    ark_shell_state_t state;                               /* State machine current state */
    int               ctrl_c_flag;                         /* Ctrl+C interrupt flag */
    uart_mode_t       uart_mode;                           /* Current UART working mode */
    char              cwd[ARK_SHELL_PATH_SIZE];            /* Working directory (Linux prompt) */
    char              prompt_buf[ARK_SHELL_PROMPT_SIZE];   /* Runtime prompt (editor.prompt points here) */
    char              status_str[12];                      /* Text of "$?" for expansion */
    int               last_status;                         /* Last command return value ($?) */
    char              esc_buf[ARK_SHELL_ESC_BUF_SIZE];     /* ESC sequence buffer */
    int               esc_len;                             /* ESC sequence received length */
    uint32_t          esc_start_time;                      /* Timestamp when entering ESC state */
    uint8_t           last_was_cr;                         /* Previous NORMAL byte was CR (swallow the LF of CRLF) */
#if ARK_SHELL_ENABLE_HISTORY_SEARCH
    char              search_buf[ARK_SHELL_LINE_SIZE];     /* Search keyword */
    int               search_len;                          /* Search keyword length */
    const char       *search_match;                        /* Search match result */
#endif
    ark_shell_complete_fn complete_fn;                     /* External completer, or NULL */
#if ARK_SHELL_ENABLE_GATE
    ark_shell_gate_fn gate_fn;                             /* Console gate, or NULL */
#endif
} ark_shell_t;

/* ============================================================
 * ark_shell_set_completer - Install an external completion provider
 *
 * Passing NULL removes it.  Used by the kernel to add VFS path completion
 * without the shell core needing to know about the filesystem.
 * ============================================================ */
void ark_shell_set_completer(ark_shell_t *shell, ark_shell_complete_fn fn);

/* ============================================================
 * ark_shell_set_gate - Install the console gate (NULL removes it)
 *
 * Only compiled when a gate exists (ARK_SHELL_ENABLE_GATE); a build without
 * one has neither the field nor this function.
 * ============================================================ */
#if ARK_SHELL_ENABLE_GATE
void ark_shell_set_gate(ark_shell_t *shell, ark_shell_gate_fn fn);
#endif

/* ============================================================
 * ark_shell_init - Shell initialization
 *
 * Parameters:
 *   shell    - Shell instance pointer
 *   baudrate - UART baud rate (e.g. 115200)
 * Calls platform_uart_init(), initializes editor, history, state machine
 * ============================================================ */
void ark_shell_init(ark_shell_t *shell, uint32_t baudrate);

/* ============================================================
 * ark_shell_run - Shell main loop (non-blocking)
 *
 * Parameters: shell - Shell instance pointer
 * Reads one byte from UART and processes it. Returns immediately if no data.
 * Call repeatedly in main() while(1) loop.
 * ============================================================ */
void ark_shell_run(ark_shell_t *shell);

/* ============================================================
 * ark_shell_process_byte - Process a single byte (state machine entry)
 *
 * Parameters:
 *   shell - Shell instance pointer
 *   byte  - received byte
 * ============================================================ */
void ark_shell_process_byte(ark_shell_t *shell, unsigned char byte);

/* ============================================================
 * ark_shell_execute_line - Execute current command in editor
 *
 * Steps: add to history -> tokenize -> lookup table -> execute -> clear editor
 * ============================================================ */
void ark_shell_execute_line(ark_shell_t *shell);

/* ============================================================
 * ark_shell_set_uart_mode - Switch UART working mode at runtime
 *
 * Parameters:
 *   shell - Shell instance pointer
 *   mode  - new mode (POLL / IRQ / DMA)
 * Wraps platform_uart_set_mode(), updates shell internal state
 * ============================================================ */
void ark_shell_set_uart_mode(ark_shell_t *shell, uart_mode_t mode);

/* ============================================================
 * ark_shell_printf - Formatted output to UART (needs platform snprintf)
 *
 * Parameters: similar to printf
 * Can be disabled if platform lacks snprintf
 * ============================================================ */
void ark_shell_printf(const char *fmt, ...);

/* ============================================================
 * Working directory / Linux path helpers
 *
 * These let kernel command handlers (which only receive argc/argv) work with
 * the shell working directory: resolve a relative or ~ path to an absolute
 * normalised path, read/set the cwd, and query aliases and the last status.
 * ============================================================ */

/* Home directory ("/"). */
const char *ark_shell_home(void);

/* Copy the working directory into out (always NUL terminated). */
void        ark_shell_get_cwd(const ark_shell_t *shell, char *out, uint32_t cap);

/* Set the working directory (no file-system check; the caller validates). */
void        ark_shell_set_cwd(ark_shell_t *shell, const char *path);

/* Resolve "in" against the cwd into an absolute, normalised path.
 * Handles "", ".", "..", "~", "~/x" and absolute inputs.  No fs check. */
void        ark_shell_resolve(const ark_shell_t *shell, const char *in,
                              char *out, uint32_t cap);

/* If name is an alias, return its target command and optional fixed args
 * (arg1/arg2 may be NULL), else return NULL. */
const char *ark_shell_alias_target(const char *name,
                                   const char **arg1, const char **arg2);

/* Last command return value, for "$?". */
int         ark_shell_last_status(const ark_shell_t *shell);

#ifdef __cplusplus
}
#endif

#endif /* ARK_SHELL_H */

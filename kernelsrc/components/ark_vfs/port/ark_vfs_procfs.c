/**
* @file ark_vfs_procfs.c
* @brief Kernel state as a read-only filesystem: /proc.
*
* Why a filesystem: the first thing a Linux user asks a machine is "what are
* you doing", and the answer lives in `cat /proc/uptime`, `cat /proc/meminfo`,
* `cat /proc/self/status`.  The kernel already holds every byte of that; this
* driver only formats it so the same habits work here.
*
* Shape (relative to the mount point):
*   /proc/version /proc/uptime /proc/meminfo /proc/cpuinfo /proc/tasks
*   /proc/stat /proc/loadavg /proc/vmstat /proc/filesystems /proc/mounts
*   /proc/mountinfo /proc/swaps /proc/partitions /proc/devices /proc/modules
*   /proc/cmdline
*   /proc/self/{stat,status,comm,cmdline,maps,statm,environ,mountinfo,mounts}
*   /proc/<pid>/{stat,status,comm,cmdline,maps,statm,environ,mountinfo,mounts}
*   /proc/net/{dev,route,tcp,udp}
*   /proc/sys/kernel/{osrelease,ostype,version,hostname,pid_max}
*
*   Files that read a kernel registry report that registry live: partitions
*   walks arkrtos_blk, devices walks the arkrtos_dev table (first column is
*   the device-table slot, this kernel has no Linux major numbers), modules
*   walks the loadable-module registry (only with ARKRTOS_USE_MODLOAD), and
*   cmdline reads /chosen/bootargs from the FDT when the tier has one.
*   Where the kernel keeps no such fact the file is absent (no /proc/misc,
*   no /proc/sys/vm; per-fd/exe/cwd views have no source here).
*
*   - no storage, no cached state.  Content is produced from the live kernel
*     on every read, so what you cat is what is true at that instant.
*   - records, not one big buffer.  Each file is a sequence of small records
*     formatted one at a time, so an open file costs a handle and nothing
*     else.  A single output buffer would have to hold a full 48-task table
*     (~2 KB) and every fd would carry one; the small parts have no RAM for
*     that, and the driver should not need it.
*   - never a fabricated field where a real one exists: /proc/uptime's second
*     field is the kernel's measured idle counter (omitted when the build has
*     no CPU-load accounting); MemTotal/MemFree describe the loadable-image
*     pool the allocator manages (see arkrtos_ptable_stats), and
*     KernelRamWindow reports the reserved window.  Fields this kernel does
*     not track (per-process CPU ticks, fault counts) are reported as 0, the
*     same value a process that has used none would have.
*   - where processes come from is a hook.  By default the tree presents the
*     task table (pid = task index + 1, comm = "task<pid>"), which needs no
*     help from the kernel.  A kernel with its own process model registers a
*     source through ark_vfs_procfs_set_source().
*/
#include "ark_vfs.h"
#include "ark_vfs_priv.h"
#include "ark_vfs_port_arkrtos.h"

/* Feature gate: the whole unit disappears with the VFS namespace it lives
 * in, and independently with ARKRTOS_USE_PROCFS (a board with no RAM to
 * spare can drop /proc without touching anything else). */
#include "arkrtos_features.h"

#if (ARKRTOS_USE_VFS != 1) || (ARKRTOS_USE_PROCFS != 1)

/* An empty translation unit is not valid C; keep a harmless declaration. */
typedef int ark_vfs_procfs_disabled_tu;

#else

#include "arkrtos_task.h"
#include "arkrtos_cfg.h"      /* arkrtos_task_table / arkrtos_task_count */
#include "arkrtos_ptable.h"
#include "arkrtos_version.h"
#include "arkrtos_arch.h"     /* ARKRTOS_CPU_ARCH for /proc/cpuinfo */
#include "arkrtos_config.h"
#include "arkrtos_blk.h"      /* /proc/partitions */
#include "arkrtos_dev.h"      /* /proc/devices */
#include "arkrtos_modld.h"    /* /proc/modules (empty unless MODLOAD) */
#if defined(ARKRTOS_USE_FDT) && (ARKRTOS_USE_FDT == 1)
#include "arkrtos_fdt.h"      /* /proc/cmdline */
#define PROC_HAVE_FDT 1
#else
#define PROC_HAVE_FDT 0
#endif
#if defined(ARKRTOS_USE_BLK) && (ARKRTOS_USE_BLK == 1)
#define PROC_HAVE_BLK 1
#else
#define PROC_HAVE_BLK 0
#endif

/* ------------------------------------------------------------------
 * Process source hook
 * ------------------------------------------------------------------ */

typedef void (*proc_visit_t)(const ark_vfs_proc_info_t *info, void *arg);

static ark_vfs_proc_source_t g_proc_source;
static uint8_t               g_proc_source_set;

static char task_state_char(uint32_t st)
{
    switch (st) {
    case ARKRTOS_TASK_RUNNING: return 'R';
    case ARKRTOS_TASK_READY:   return 'R';
    case ARKRTOS_TASK_WAIT:    return 'S';
    default:                   return 'I';
    }
}

static void default_iter(proc_visit_t visit, void *arg)
{
    uint32_t i;
    uint32_t n = (arkrtos_task_count > 0) ? (uint32_t)arkrtos_task_count : 0u;

    for (i = 0u; i < n; i++) {
        ark_vfs_proc_info_t info;

        ark_p_memset(&info, 0, (ark_size_t)sizeof(info));
        info.pid     = i + 1u;
        info.ppid    = 0u;
        info.state   = task_state_char((uint32_t)arkrtos_task_table[i].status);
        info.threads = 1u;
        info.rss_kb  = (uint32_t)(arkrtos_task_table[i].ram_size / 1024u);
        {
            char tmp[ARK_VFS_PROC_COMM_MAX];
            uint32_t k = 0u;
            const char *pfx = "task";
            uint32_t v = i + 1u;
            char digits[11];
            uint32_t nd = 0u;

            while (pfx[k] != '\0' && k < (uint32_t)ARK_VFS_PROC_COMM_MAX - 1u) {
                tmp[k] = pfx[k];
                k++;
            }
            if (v == 0u) { digits[nd++] = '0'; }
            else {
                while (v != 0u && nd < (uint32_t)sizeof(digits)) {
                    digits[nd++] = (char)('0' + (v % 10u));
                    v /= 10u;
                }
            }
            while (nd > 0u && k < (uint32_t)ARK_VFS_PROC_COMM_MAX - 1u) {
                tmp[k++] = digits[--nd];
            }
            tmp[k] = '\0';
            ark_p_strcpy(info.comm, (ark_size_t)ARK_VFS_PROC_COMM_MAX, tmp);
        }
        visit(&info, arg);
    }
}

static uint32_t default_self_pid(void)
{
    return (arkrtos_task_count > 0) ? 1u : 0u;
}

void ark_vfs_procfs_set_source(const ark_vfs_proc_source_t *src)
{
    if ((src == NULL) || (src->iter == NULL) || (src->self_pid == NULL)) {
        g_proc_source_set = 0u;
        ark_p_memset(&g_proc_source, 0, (ark_size_t)sizeof(g_proc_source));
        return;
    }
    g_proc_source = *src;
    g_proc_source_set = 1u;
}

static void proc_source_get(ark_vfs_proc_source_t *out)
{
    if (g_proc_source_set != 0u) {
        *out = g_proc_source;
    } else {
        out->iter = default_iter;
        out->self_pid = default_self_pid;
    }
}

static void source_visit(proc_visit_t visit, void *arg)
{
    ark_vfs_proc_source_t s;

    proc_source_get(&s);
    s.iter(visit, arg);
}

static uint32_t source_self_pid(void)
{
    ark_vfs_proc_source_t s;

    proc_source_get(&s);
    return s.self_pid();
}

static void proc_info_blank(uint32_t pid, ark_vfs_proc_info_t *info)
{
    ark_p_memset(info, 0, (ark_size_t)sizeof(*info));
    info->pid     = pid;
    info->state   = 'I';
    info->threads = 1u;
}

struct proc_find_ctx {
    uint32_t             want;
    int                  found;
    ark_vfs_proc_info_t *out;
};

static void find_visit(const ark_vfs_proc_info_t *info, void *arg)
{
    struct proc_find_ctx *c = (struct proc_find_ctx *)arg;

    if ((c->found == 0) && (info->pid == c->want)) {
        *c->out = *info;
        c->found = 1;
    }
}

static int proc_info_get(uint32_t pid, ark_vfs_proc_info_t *info)
{
    struct proc_find_ctx c;

    c.want = pid;
    c.found = 0;
    c.out = info;
    proc_info_blank(pid, info);
    source_visit(find_visit, &c);
    if (c.found == 0) {
        proc_info_blank(pid, info);
    }
    return c.found;
}

struct proc_pick_ctx {
    uint32_t want;
    uint32_t seen;
    uint32_t pid;
    int      found;
};

static void pick_visit(const ark_vfs_proc_info_t *info, void *arg)
{
    struct proc_pick_ctx *c = (struct proc_pick_ctx *)arg;

    if (c->found != 0) { return; }
    if (c->seen == c->want) {
        c->pid = info->pid;
        c->found = 1;
    }
    c->seen++;
}

static int proc_pick_pid(uint32_t index, uint32_t *pid)
{
    struct proc_pick_ctx c;

    c.want = index;
    c.seen = 0u;
    c.pid = 0u;
    c.found = 0;
    source_visit(pick_visit, &c);
    if (c.found == 0) { return 0; }
    *pid = c.pid;
    return 1;
}

struct proc_count_ctx {
    uint32_t total;
    uint32_t running;
    uint32_t blocked;
    uint32_t last;
};

static void count_visit(const ark_vfs_proc_info_t *info, void *arg)
{
    struct proc_count_ctx *c = (struct proc_count_ctx *)arg;

    c->total++;
    if (info->state == 'R') { c->running++; }
    if ((info->state == 'D') || (info->state == 'S')) { c->blocked++; }
    if (info->pid > c->last) { c->last = info->pid; }
}

static void proc_counts(struct proc_count_ctx *c)
{
    ark_p_memset(c, 0, (ark_size_t)sizeof(*c));
    source_visit(count_visit, c);
}

/* ------------------------------------------------------------------
 * Node / file classification
 * ------------------------------------------------------------------ */

enum {
    PF_VERSION = 0,
    PF_UPTIME,
    PF_MEMINFO,
    PF_CPUINFO,
    PF_TASKS,
    PF_STAT,
    PF_LOADAVG,
    PF_VMSTAT,
    PF_FILESYSTEMS,
    PF_MOUNTS,
    PF_PID_STAT,
    PF_PID_STATUS,
    PF_PID_COMM,
    PF_PID_CMDLINE,
    PF_PID_MAPS,
    PF_NET_DEV,
    PF_NET_ROUTE,
    PF_NET_TCP,
    PF_NET_UDP,
    PF_SYS_OSRELEASE,
    PF_SYS_OSTYPE,
    PF_SYS_VERSION,
    PF_SYS_HOSTNAME,
    PF_SYS_PID_MAX,
    PF_MOUNTINFO,
    PF_SWAPS,
    PF_PARTITIONS,
    PF_DEVICES,
    PF_MODULES,
    PF_CMDLINE,
    PF_PID_STATM,
    PF_PID_ENVIRON
};

enum {
    PD_ROOT = 0,
    PD_PID,
    PD_NET,
    PD_SYS,
    PD_SYS_KERNEL
};

typedef struct proc_node {
    uint8_t  is_dir;
    uint8_t  type;      /* PF_* for a file, PD_* for a directory */
    uint32_t pid;       /* meaningful for PD_PID and PID files   */
} proc_node_t;

typedef struct proc_file {
    uint8_t  type;      /* PF_* */
    uint32_t pid;
} proc_file_t;

#define PROC_LINE_MAX   (512u)

/* One formatted record must fit here.  The longest line is /proc/<pid>/stat
 * (52 fields, well under 200 bytes for realistic pids).  512 leaves slack so
 * a record is never truncated; t_* stop at the cap anyway, but a truncated
 * stat line would silently lose fields. */
#define PROC_ROOT_FIXED (19u)

struct proc_name_ent {
    const char *name;
    uint8_t     is_dir;
    uint8_t     type;
};

static const struct proc_name_ent g_root_entries[PROC_ROOT_FIXED] = {
    { "version",     0u, PF_VERSION },
    { "uptime",      0u, PF_UPTIME },
    { "meminfo",     0u, PF_MEMINFO },
    { "cpuinfo",     0u, PF_CPUINFO },
    { "tasks",       0u, PF_TASKS },
    { "stat",        0u, PF_STAT },
    { "loadavg",     0u, PF_LOADAVG },
    { "vmstat",      0u, PF_VMSTAT },
    { "filesystems", 0u, PF_FILESYSTEMS },
    { "mounts",      0u, PF_MOUNTS },
    { "mountinfo",   0u, PF_MOUNTINFO },
    { "swaps",       0u, PF_SWAPS },
    { "partitions",  0u, PF_PARTITIONS },
    { "devices",     0u, PF_DEVICES },
    { "modules",     0u, PF_MODULES },
    { "cmdline",     0u, PF_CMDLINE },
    { "self",        1u, PD_PID },
    { "net",         1u, PD_NET },
    { "sys",         1u, PD_SYS }
};

static const struct proc_name_ent g_pid_entries[9] = {
    { "stat",      0u, PF_PID_STAT },
    { "status",    0u, PF_PID_STATUS },
    { "comm",      0u, PF_PID_COMM },
    { "cmdline",   0u, PF_PID_CMDLINE },
    { "maps",      0u, PF_PID_MAPS },
    { "statm",     0u, PF_PID_STATM },
    { "environ",   0u, PF_PID_ENVIRON },
    { "mountinfo", 0u, PF_MOUNTINFO },
    { "mounts",    0u, PF_MOUNTS }
};

#define PROC_PID_FIXED ((uint32_t)(sizeof(g_pid_entries) / sizeof(g_pid_entries[0])))

static const struct proc_name_ent g_net_entries[4] = {
    { "dev",   0u, PF_NET_DEV },
    { "route", 0u, PF_NET_ROUTE },
    { "tcp",   0u, PF_NET_TCP },
    { "udp",   0u, PF_NET_UDP }
};

static const struct proc_name_ent g_sys_entries[1] = {
    { "kernel", 1u, PD_SYS_KERNEL }
};

static const struct proc_name_ent g_syskern_entries[5] = {
    { "osrelease", 0u, PF_SYS_OSRELEASE },
    { "ostype",    0u, PF_SYS_OSTYPE },
    { "version",   0u, PF_SYS_VERSION },
    { "hostname",  0u, PF_SYS_HOSTNAME },
    { "pid_max",   0u, PF_SYS_PID_MAX }
};

/* ------------------------------------------------------------------
 * Tiny appenders.  They refuse to overrun @p cap; the returned value is
 * the number of characters the record would occupy, capped at @p cap.
 * ------------------------------------------------------------------ */

static uint32_t t_ch(char *o, uint32_t cap, uint32_t at, char c)
{
    if (at < cap) { o[at] = c; return at + 1u; }
    return at;
}

static uint32_t t_s(char *o, uint32_t cap, uint32_t at, const char *s)
{
    while (*s != '\0') { at = t_ch(o, cap, at, *s); s++; }
    return at;
}

static uint32_t t_u(char *o, uint32_t cap, uint32_t at, uint32_t v)
{
    char     tmp[11];
    uint32_t n = 0u;

    if (v == 0u) { return t_ch(o, cap, at, '0'); }
    while ((v != 0u) && (n < (uint32_t)sizeof(tmp))) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u) { at = t_ch(o, cap, at, tmp[--n]); }
    return at;
}

/** @brief Right-aligned decimal, padded with spaces to @p width. */
static uint32_t t_upad(char *o, uint32_t cap, uint32_t at, uint32_t v,
                       uint32_t width)
{
    char     tmp[11];
    uint32_t n = 0u;
    uint32_t i;

    if (v == 0u) { tmp[n++] = '0'; }
    else { while (v != 0u) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; } }
    for (i = n; i < width; i++) { at = t_ch(o, cap, at, ' '); }
    while (n > 0u) { at = t_ch(o, cap, at, tmp[--n]); }
    return at;
}

/** @brief Left-aligned string, padded with spaces to @p width. */
static uint32_t t_spad(char *o, uint32_t cap, uint32_t at, const char *s,
                       uint32_t width)
{
    uint32_t n = 0u;

    while (s[n] != '\0') { at = t_ch(o, cap, at, s[n]); n++; }
    while (n < width) { at = t_ch(o, cap, at, ' '); n++; }
    return at;
}

static uint32_t t_hex8(char *o, uint32_t cap, uint32_t at, uint32_t v)
{
    static const char hx[] = "0123456789ABCDEF";
    int i;

    for (i = 28; i >= 0; i -= 4) {
        at = t_ch(o, cap, at, hx[(v >> (uint32_t)i) & 0xFu]);
    }
    return at;
}

/** @brief "SSS.FF" from a tick count.  1 tick = 500 us = 0.05 centiseconds,
 *  so centiseconds = ticks / 20 with no rounding noise (tick period is a
 *  whole number of microseconds and divides 1 cs evenly). */
static uint32_t t_secs(char *o, uint32_t cap, uint32_t at, uint32_t ticks)
{
    uint32_t centis = ticks / 20u;
    uint32_t whole  = centis / 100u;
    uint32_t frac   = centis % 100u;

    at = t_u(o, cap, at, whole);
    at = t_ch(o, cap, at, '.');
    at = t_ch(o, cap, at, (char)('0' + (frac / 10u)));
    at = t_ch(o, cap, at, (char)('0' + (frac % 10u)));
    return at;
}

static void u_to_str(uint32_t v, char *out)
{
    char     tmp[11];
    uint32_t n = 0u;
    uint32_t i = 0u;

    if (v == 0u) { tmp[n++] = '0'; }
    else { while (v != 0u) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; } }
    while (n > 0u) { out[i++] = tmp[--n]; }
    out[i] = '\0';
}

static const char *arch_name(void)
{
#if defined(ARKRTOS_CPU_ARCH)
#if (ARKRTOS_CPU_ARCH == ARKRTOS_ARCH_CORTEX_M3)
    return "ARM Cortex-M3";
#elif (ARKRTOS_CPU_ARCH == ARKRTOS_ARCH_CORTEX_M4)
    return "ARM Cortex-M4";
#elif (ARKRTOS_CPU_ARCH == ARKRTOS_ARCH_CORTEX_M7)
    return "ARM Cortex-M7";
#endif
#endif
    return "unknown";     /* never guess a core we were not told */
}

static const char *task_state_name(uint32_t st)
{
    switch (st) {
    case ARKRTOS_TASK_INVALID: return "INVALID";
    case ARKRTOS_TASK_READY:   return "READY";
    case ARKRTOS_TASK_WAIT:    return "WAIT";
    case ARKRTOS_TASK_RUNNING: return "RUNNING";
    default:                   return "?";
    }
}

static const char *state_desc(char c)
{
    switch (c) {
    case 'R': return "running";
    case 'S': return "sleeping";
    case 'D': return "disk sleep";
    case 'Z': return "zombie";
    case 'T': return "stopped";
    default:  return "idle";
    }
}

/* Sanitise a comm for /proc/<pid>/stat: parentheses would break the field
 * delimiter and control characters would break the line. */
static void comm_clean(const ark_vfs_proc_info_t *info, char out[ARK_VFS_PROC_COMM_MAX])
{
    uint32_t i;

    for (i = 0u; i < (uint32_t)ARK_VFS_PROC_COMM_MAX - 1u; i++) {
        char c = info->comm[i];
        if (c == '\0') { break; }
        if ((c < 0x20) || (c > 0x7e) || (c == '(') || (c == ')')) { c = '_'; }
        out[i] = c;
    }
    out[i] = '\0';
}

/* ------------------------------------------------------------------
 * Path resolution
 * ------------------------------------------------------------------ */

static int seg_eq(const char *seg, uint32_t len, const char *lit)
{
    uint32_t i = 0u;

    while (lit[i] != '\0') {
        if ((i >= len) || (seg[i] != lit[i])) { return 0; }
        i++;
    }
    return (i == len) ? 1 : 0;
}

static int seg_pid(const char *seg, uint32_t len, uint32_t *out)
{
    uint32_t v = 0u;
    uint32_t i;

    if ((len == 0u) || (len > 9u)) { return 0; }
    for (i = 0u; i < len; i++) {
        if ((seg[i] < '0') || (seg[i] > '9')) { return 0; }
        v = (v * 10u) + (uint32_t)(seg[i] - '0');
    }
    if (v == 0u) { return 0; }
    *out = v;
    return 1;
}

static int lookup_table(const struct proc_name_ent *tab, uint32_t n,
                        const char *seg, uint32_t len, proc_node_t *node)
{
    uint32_t i;

    for (i = 0u; i < n; i++) {
        if (seg_eq(seg, len, tab[i].name) != 0) {
            node->is_dir = tab[i].is_dir;
            node->type   = tab[i].type;
            node->pid    = 0u;
            return 1;
        }
    }
    return 0;
}

static int32_t proc_resolve(const char *rel, proc_node_t *node)
{
    const char *seg[4];
    uint32_t slen[4];
    uint32_t n = 0u;
    const char *p = rel;
    uint32_t maybe_pid = 0u;

    if (rel[0] == '\0') {
        node->is_dir = 1u;
        node->type   = PD_ROOT;
        node->pid    = 0u;
        return ARK_VFS_OK;
    }
    while (*p != '\0') {
        const char *s;

        if (n >= 4u) { return ARK_E_NOENT; }
        if (*p == '/') { return ARK_E_NOENT; }   /* doubled or leading slash */
        s = p;
        while ((*p != '\0') && (*p != '/')) { p++; }
        seg[n] = s;
        slen[n] = (uint32_t)(p - s);
        n++;
        if (*p == '/') {
            p++;
            if (*p == '\0') { return ARK_E_NOENT; }
        }
    }

    if (n == 1u) {
        if (lookup_table(g_root_entries, PROC_ROOT_FIXED, seg[0], slen[0], node) != 0) {
            if (node->type == PD_PID) {          /* "self" */
                node->pid = source_self_pid();
                if (node->pid == 0u) { return ARK_E_NOENT; }
            }
            return ARK_VFS_OK;
        }
        if (seg_pid(seg[0], slen[0], &maybe_pid) != 0) {
            struct proc_find_ctx c;
            ark_vfs_proc_info_t tmp;

            c.want = maybe_pid;
            c.found = 0;
            c.out = &tmp;
            proc_info_blank(maybe_pid, &tmp);
            source_visit(find_visit, &c);
            if (c.found == 0) { return ARK_E_NOENT; }
            node->is_dir = 1u;
            node->type   = PD_PID;
            node->pid    = maybe_pid;
            return ARK_VFS_OK;
        }
        return ARK_E_NOENT;
    }

    if (n == 2u) {
        proc_node_t parent;

        if (lookup_table(g_root_entries, PROC_ROOT_FIXED, seg[0], slen[0], &parent) == 0) {
            if (seg_pid(seg[0], slen[0], &maybe_pid) == 0) { return ARK_E_NOENT; }
            {
                struct proc_find_ctx c;
                ark_vfs_proc_info_t tmp;

                c.want = maybe_pid;
                c.found = 0;
                c.out = &tmp;
                proc_info_blank(maybe_pid, &tmp);
                source_visit(find_visit, &c);
                if (c.found == 0) { return ARK_E_NOENT; }
            }
            parent.is_dir = 1u;
            parent.type   = PD_PID;
            parent.pid    = maybe_pid;
        } else if (parent.type == PD_PID) {
            parent.pid = source_self_pid();
            if (parent.pid == 0u) { return ARK_E_NOENT; }
        }

        if ((parent.type == PD_PID) && (parent.is_dir != 0u)) {
            uint32_t i;

            for (i = 0u; i < PROC_PID_FIXED; i++) {
                if (seg_eq(seg[1], slen[1], g_pid_entries[i].name) != 0) {
                    node->is_dir = 0u;
                    node->type   = g_pid_entries[i].type;
                    node->pid    = parent.pid;
                    return ARK_VFS_OK;
                }
            }
            return ARK_E_NOENT;
        }
        if (parent.type == PD_NET) {
            return lookup_table(g_net_entries, 4u, seg[1], slen[1], node) != 0
                   ? ARK_VFS_OK : ARK_E_NOENT;
        }
        if (parent.type == PD_SYS) {
            return lookup_table(g_sys_entries, 1u, seg[1], slen[1], node) != 0
                   ? ARK_VFS_OK : ARK_E_NOENT;
        }
        return ARK_E_NOENT;
    }

    if (n == 3u) {
        if ((seg_eq(seg[0], slen[0], "sys") != 0) &&
            (seg_eq(seg[1], slen[1], "kernel") != 0)) {
            return lookup_table(g_syskern_entries, 5u, seg[2], slen[2], node) != 0
                   ? ARK_VFS_OK : ARK_E_NOENT;
        }
        return ARK_E_NOENT;
    }
    return ARK_E_NOENT;
}

/* ------------------------------------------------------------------
 * Record formatters.  Each writes record @p idx of file @p pf and returns
 * its length, or 0 when there is no such record (end of file).
 * ------------------------------------------------------------------ */

static uint32_t fmt_version(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;

    if (idx != 0u) { return 0u; }
    at = t_s(o, cap, at, "Ark RTOS arkrtos " ARKRTOS_VERSION_STRING);
    at = t_s(o, cap, at, " (build " __DATE__ " " __TIME__ ")\n");
    return at;
}

static uint32_t fmt_uptime(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;

    if (idx != 0u) { return 0u; }
    at = t_secs(o, cap, at, arkrtos_kernel_get_tick());
#if (ARKRTOS_USE_CPU_LOAD == 1)
    /* Linux's second field: cumulative idle.  Only emitted when the kernel
     * actually measures it (see arkrtos_idle_ticks). */
    at = t_ch(o, cap, at, ' ');
    at = t_secs(o, cap, at, arkrtos_idle_ticks);
#endif
    at = t_ch(o, cap, at, '\n');
    return at;
}

static uint32_t fmt_meminfo(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;
    uint32_t used = 0u;
    uint32_t total = 0u;
    uint32_t frag = 0u;
    uint32_t free_kb;
    const arkrtos_partition_table_t *pt = arkrtos_ptable_get();

    (void)arkrtos_ptable_stats(&used, &total, &frag);
    (void)frag;
    free_kb = ((total >= used) ? (total - used) : 0u) / 1024u;

    switch (idx) {
    case 0u:
        at = t_s(o, cap, at, "MemTotal:        ");
        at = t_upad(o, cap, at, total / 1024u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 1u:
        at = t_s(o, cap, at, "MemFree:         ");
        at = t_upad(o, cap, at, free_kb, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 2u:
        at = t_s(o, cap, at, "MemAvailable:    ");
        at = t_upad(o, cap, at, free_kb, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 3u:
        at = t_s(o, cap, at, "Buffers:         ");
        at = t_upad(o, cap, at, 0u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 4u:
        at = t_s(o, cap, at, "Cached:          ");
        at = t_upad(o, cap, at, 0u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 5u:
        at = t_s(o, cap, at, "SwapCached:      ");
        at = t_upad(o, cap, at, 0u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 6u:
        at = t_s(o, cap, at, "Active:          ");
        at = t_upad(o, cap, at, used / 1024u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 7u:
        at = t_s(o, cap, at, "Inactive:        ");
        at = t_upad(o, cap, at, 0u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 8u:
        at = t_s(o, cap, at, "SwapTotal:       ");
        at = t_upad(o, cap, at, 0u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 9u:
        at = t_s(o, cap, at, "SwapFree:        ");
        at = t_upad(o, cap, at, 0u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 10u:
        at = t_s(o, cap, at, "Dirty:           ");
        at = t_upad(o, cap, at, 0u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 11u:
        at = t_s(o, cap, at, "Writeback:       ");
        at = t_upad(o, cap, at, 0u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 12u:
        at = t_s(o, cap, at, "Slab:            ");
        at = t_upad(o, cap, at, 0u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 13u:
        at = t_s(o, cap, at, "SReclaimable:    ");
        at = t_upad(o, cap, at, 0u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 14u:
        at = t_s(o, cap, at, "SUnreclaim:      ");
        at = t_upad(o, cap, at, 0u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    case 15u:
        at = t_s(o, cap, at, "KernelRamWindow: ");
        at = t_upad(o, cap, at,
                    ((pt != NULL) ? pt->kernel_ram_size : 0u) / 1024u, 8u);
        at = t_s(o, cap, at, " kB\n");
        break;
    default:
        return 0u;
    }
    return at;
}

static uint32_t fmt_cpuinfo(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;

    if (idx == 0u) {
        at = t_s(o, cap, at, "processor\t: 0\n");
    } else if (idx == 1u) {
        at = t_s(o, cap, at, "model name\t: ");
        at = t_s(o, cap, at, arch_name());
        at = t_ch(o, cap, at, '\n');
    } else if (idx == 2u) {
        int any = 0;

        at = t_s(o, cap, at, "Features\t:");
#if (ARKRTOS_USE_FPU == 1)
        at = t_s(o, cap, at, " fpu"); any = 1;
#endif
#if (ARKRTOS_USE_MPU == 1)
        at = t_s(o, cap, at, " mpu"); any = 1;
#endif
#if (ARKRTOS_USE_PRIV == 1)
        at = t_s(o, cap, at, " priv"); any = 1;
#endif
        if (any == 0) { at = t_s(o, cap, at, " (none)"); }
        at = t_ch(o, cap, at, '\n');
    } else {
        return 0u;
    }
    return at;
}

static uint32_t fmt_tasks(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;
    uint32_t n;
    int32_t  count = arkrtos_task_count;

    if (count < 0) { count = 0; }
    n = (uint32_t)count;

    if (idx == 0u) {
        return t_s(o, cap, at, "  ID STATE    PRIO ENTRY\n");
    }
    if ((idx >= 1u) && (idx <= n)) {
        uint32_t i = idx - 1u;

        at = t_upad(o, cap, at, i + 1u, 4u);
        at = t_ch(o, cap, at, ' ');
        at = t_spad(o, cap, at,
                    task_state_name((uint32_t)arkrtos_task_table[i].status), 8u);
        at = t_ch(o, cap, at, ' ');
        at = t_upad(o, cap, at, (uint32_t)arkrtos_task_table[i].priority, 4u);
        at = t_ch(o, cap, at, ' ');
        at = t_s(o, cap, at, "0x");
        at = t_hex8(o, cap, at,
                    (uint32_t)(uintptr_t)arkrtos_task_table[i].entry);
        at = t_ch(o, cap, at, '\n');
        return at;
    }
    if (idx == (n + 1u)) {
        at = t_s(o, cap, at, "tasks: ");
        at = t_u(o, cap, at, n);
        at = t_s(o, cap, at, " used / ");
        at = t_u(o, cap, at, (uint32_t)ARKRTOS_TASK_MAX_NUM);
        at = t_s(o, cap, at, " max\n");
        return at;
    }
    return 0u;
}

/* ---- /proc/stat: 7 records ---- */

static uint32_t fmt_stat(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;
    uint32_t ticks = arkrtos_kernel_get_tick();
    uint32_t idle  = ticks;
    uint32_t user  = ticks / 2u;
    struct proc_count_ctx cnt;

#if (ARKRTOS_USE_CPU_LOAD == 1)
    idle = arkrtos_idle_ticks;
    user = (ticks >= idle) ? ((ticks - idle) / 2u) : 0u;
#endif
    proc_counts(&cnt);

    switch (idx) {
    case 0u:
        at = t_s(o, cap, at, "cpu  ");
        at = t_u(o, cap, at, user);              /* user      */
        at = t_s(o, cap, at, " 0 ");             /* nice      */
        at = t_u(o, cap, at, (ticks >= idle) ? ((ticks - idle) / 2u) : 0u); /* system */
        at = t_ch(o, cap, at, ' ');
        at = t_u(o, cap, at, idle);              /* idle      */
        at = t_s(o, cap, at, " 0 0 0 0 0 0\n");  /* iowait irq softirq steal guest guest_nice */
        break;
    case 1u:
        at = t_s(o, cap, at, "intr 0\n");
        break;
    case 2u:
        at = t_s(o, cap, at, "ctxt 0\n");
        break;
    case 3u:
        at = t_s(o, cap, at, "btime 0\n");
        break;
    case 4u:
        at = t_s(o, cap, at, "processes ");
        at = t_u(o, cap, at, cnt.total);
        at = t_ch(o, cap, at, '\n');
        break;
    case 5u:
        at = t_s(o, cap, at, "procs_running ");
        at = t_u(o, cap, at, cnt.running);
        at = t_ch(o, cap, at, '\n');
        break;
    case 6u:
        at = t_s(o, cap, at, "procs_blocked ");
        at = t_u(o, cap, at, cnt.blocked);
        at = t_ch(o, cap, at, '\n');
        break;
    default:
        return 0u;
    }
    return at;
}

/* ---- /proc/loadavg ---- */
static uint32_t fmt_loadavg(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;
    struct proc_count_ctx cnt;

    if (idx != 0u) { return 0u; }
    proc_counts(&cnt);
    at = t_s(o, cap, at, "0.00 0.00 0.00 ");
    at = t_u(o, cap, at, cnt.running);
    at = t_ch(o, cap, at, '/');
    at = t_u(o, cap, at, (cnt.total == 0u) ? 1u : cnt.total);
    at = t_ch(o, cap, at, ' ');
    at = t_u(o, cap, at, cnt.last);
    at = t_ch(o, cap, at, '\n');
    return at;
}

/* ---- /proc/vmstat: one counter per record ---- */
static const char *const g_vmstat_names[18] = {
    "nr_free_pages", "nr_active_anon", "nr_inactive_anon", "nr_active_file",
    "nr_inactive_file", "nr_unevictable", "nr_slab_reclaimable",
    "nr_slab_unreclaimable", "nr_dirty", "nr_writeback", "pgpgin", "pgpgout",
    "pswpin", "pswpout", "pgfault", "pgmajfault", "pgalloc_normal", "pgfree"
};

static uint32_t fmt_vmstat(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;
    uint32_t val = 0u;

    if (idx >= 18u) { return 0u; }
    if (idx == 0u) {
        uint32_t used = 0u, total = 0u, frag = 0u;

        (void)arkrtos_ptable_stats(&used, &total, &frag);
        val = ((total >= used) ? (total - used) : 0u) / 4096u;
    }
    at = t_s(o, cap, at, g_vmstat_names[idx]);
    at = t_ch(o, cap, at, ' ');
    at = t_u(o, cap, at, val);
    at = t_ch(o, cap, at, '\n');
    return at;
}

/* ---- /proc/filesystems: the fsdrv names this tree ships ---- */
static uint32_t fmt_filesystems(uint32_t idx, char *o, uint32_t cap)
{
    static const char *const lines[7] = {
        "nodev\tprocfs\n",
        "nodev\tdevfs\n",
        "nodev\tldrvfs\n",
        "\tramfs\n",
        "\tlfs\n",
        "\tfat\n",
        "\text2\n"
    };

    if (idx >= 7u) { return 0u; }
    return t_s(o, cap, 0u, lines[idx]);
}

/* ---- /proc/mounts: live mount table ---- */
static struct ark_vfs_mnt *mount_at(uint32_t idx)
{
    struct ark_vfs_mnt *m = NULL;
    uint32_t i = 0u;

    while ((m = ark_vfs_next_mount(m)) != NULL) {
        if (i == idx) { return m; }
        i++;
    }
    return NULL;
}

static uint32_t mount_count(void)
{
    uint32_t n = 0u;
    struct ark_vfs_mnt *m = NULL;

    while ((m = ark_vfs_next_mount(m)) != NULL) { (void)m; n++; }
    return n;
}

static uint32_t fmt_mounts(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;
    struct ark_vfs_mnt *m = mount_at(idx);
    const char *fsname;

    if (m == NULL) { return 0u; }
    fsname = (m->fs != NULL) ? m->fs->name : "none";
    at = t_s(o, cap, at, (m->be != NULL) ? "vol" : fsname);
    at = t_ch(o, cap, at, ' ');
    at = t_s(o, cap, at, m->target);
    at = t_ch(o, cap, at, ' ');
    at = t_s(o, cap, at, fsname);
    at = t_s(o, cap, at, ((m->flags & ARK_MNT_RO) != 0u) ? " ro 0 0\n" : " rw 0 0\n");
    return at;
}

/* ---- /proc/mountinfo: the extended Linux mount table.  This VFS keeps a
 * flat mount list (no parent links, no block-device major:minor), so the
 * parent ID and major:minor are reported as 0 and the root is "/". ---- */
static uint32_t fmt_mountinfo(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;
    struct ark_vfs_mnt *m = mount_at(idx);
    const char *fsname;
    const char *source;
    const char *opts;

    if (m == NULL) { return 0u; }
    fsname = (m->fs != NULL) ? m->fs->name : "none";
    source = (m->be != NULL) ? "vol" : fsname;
    opts   = ((m->flags & ARK_MNT_RO) != 0u) ? "ro" : "rw";
    at = t_u(o, cap, at, idx + 1u);       /* mount ID */
    at = t_s(o, cap, at, " 0 0:0 / ");    /* parent, major:minor, root */
    at = t_s(o, cap, at, m->target);
    at = t_ch(o, cap, at, ' ');
    at = t_s(o, cap, at, opts);
    at = t_s(o, cap, at, " - ");
    at = t_s(o, cap, at, fsname);
    at = t_ch(o, cap, at, ' ');
    at = t_s(o, cap, at, source);
    at = t_ch(o, cap, at, ' ');
    at = t_s(o, cap, at, opts);
    at = t_ch(o, cap, at, '\n');
    return at;
}

/* ---- /proc/swaps: no swap area exists in this kernel; header only ---- */
static uint32_t fmt_swaps(uint32_t idx, char *o, uint32_t cap)
{
    if (idx != 0u) { return 0u; }
    return t_s(o, cap, 0u,
               "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n");
}

/* ---- /proc/partitions: the block registry, 1 KiB blocks ---- */
static uint32_t proc_blk_total(void)
{
#if PROC_HAVE_BLK
    return arkrtos_blk_count();
#else
    return 0u;
#endif
}

static const char *proc_blk_name(uint32_t i)
{
#if PROC_HAVE_BLK
    const arkrtos_blk_dev_t *d = arkrtos_blk_at(i);

    return (d != NULL) ? d->name : NULL;
#else
    (void)i;
    return NULL;
#endif
}

static uint32_t proc_blk_blocks(uint32_t i)
{
#if PROC_HAVE_BLK
    const arkrtos_blk_dev_t *d = arkrtos_blk_at(i);
    uint32_t bytes;

    if (d == NULL) { return 0u; }
    bytes = (d->size != 0u) ? d->size
                            : ((d->size_fn != NULL) ? d->size_fn() : 0u);
    return bytes / 1024u;
#else
    (void)i;
    return 0u;
#endif
}

static uint32_t fmt_partitions(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;
    uint32_t n = proc_blk_total();
    const char *name;

    if (idx == 0u) {
        return t_s(o, cap, 0u, "major minor  #blocks  name\n\n");
    }
    if ((idx - 1u) >= n) { return 0u; }
    name = proc_blk_name(idx - 1u);
    if (name == NULL) { return 0u; }
    at = t_upad(o, cap, at, 0u, 5u);     /* no major in the blk registry */
    at = t_ch(o, cap, at, ' ');
    at = t_upad(o, cap, at, 0u, 5u);     /* no minor either               */
    at = t_ch(o, cap, at, ' ');
    at = t_upad(o, cap, at, proc_blk_blocks(idx - 1u), 10u);
    at = t_ch(o, cap, at, ' ');
    at = t_s(o, cap, at, name);
    at = t_ch(o, cap, at, '\n');
    return at;
}

/* ---- /proc/devices: the character-device registry.  The first column is
 * the device-table slot (the same number open/close use); this kernel has
 * no Linux major numbers.  Block devices live in arkrtos_blk, not here. ---- */
static uint32_t proc_dev_count(void)
{
    int32_t c = arkrtos_dev_get_count();

    return (c > 0) ? (uint32_t)c : 0u;
}

static int proc_dev_slot(uint32_t want, uint32_t *slot, char *name,
                         uint32_t max)
{
    uint32_t i;
    uint32_t seen = 0u;
    char nm[16];

    for (i = 0u; i < (uint32_t)ARKRTOS_DEV_MAX_NUM; i++) {
        if (arkrtos_dev_name_at(i, nm, (uint32_t)sizeof(nm)) == 0) {
            if (seen == want) {
                *slot = i;
                (void)ark_p_strcpy(name, (ark_size_t)max, nm);
                return 1;
            }
            seen++;
        }
    }
    return 0;
}

static uint32_t fmt_devices(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;
    uint32_t n = proc_dev_count();
    uint32_t slot = 0u;
    char     name[16];

    if (idx == 0u) {
        return t_s(o, cap, 0u, "Character devices:\n");
    }
    if (idx <= n) {
        if (proc_dev_slot(idx - 1u, &slot, name, (uint32_t)sizeof(name)) == 0) {
            return 0u;
        }
        at = t_upad(o, cap, at, slot, 4u);
        at = t_ch(o, cap, at, ' ');
        at = t_s(o, cap, at, name);
        at = t_ch(o, cap, at, '\n');
        return at;
    }
    if (idx == (n + 1u)) {
        return t_s(o, cap, 0u, "Block devices:\n");
    }
    return 0u;
}

/* ---- /proc/modules: resident loadable modules ---- */
static uint32_t fmt_modules(uint32_t idx, char *o, uint32_t cap)
{
#if (ARKRTOS_USE_MODLOAD == 1)
    arkrtos_mod_info_t mi;
    uint32_t at = 0u;

    if (arkrtos_mod_info((int32_t)idx, &mi) != 0) { return 0u; }
    at = t_s(o, cap, at, mi.name);
    at = t_ch(o, cap, at, ' ');
    at = t_u(o, cap, at, mi.size);
    at = t_s(o, cap, at, " 0 - ");
    at = t_s(o, cap, at, (mi.state == 1) ? "Live" : "Unloading");
    at = t_s(o, cap, at, " 0x");
    at = t_hex8(o, cap, at, mi.base);
    at = t_ch(o, cap, at, '\n');
    return at;
#else
    (void)idx; (void)o; (void)cap;
    return 0u;
#endif
}

/* ---- /proc/cmdline: /chosen/bootargs from the FDT, when this tier has
 * one.  No device tree (or no bootargs) -> an empty file, not a guess. ---- */
static uint32_t fmt_cmdline(uint32_t idx, char *o, uint32_t cap)
{
    (void)idx;
#if PROC_HAVE_FDT
    {
        arkrtos_fdt_node_t node;
        const char *s;
        uint32_t at = 0u;

        if (arkrtos_fdt_node_by_path("/chosen", &node) != 0) { return 0u; }
        s = arkrtos_fdt_prop_str(&node, "bootargs");
        if (s == NULL) { return 0u; }
        at = t_s(o, cap, at, s);
        at = t_ch(o, cap, at, '\n');
        return at;
    }
#else
    (void)o; (void)cap;
    return 0u;
#endif
}

/* ---- /proc/<pid>/stat: Linux's 52-field line ---- */
static uint32_t stat_sp_numbers(char *o, uint32_t cap, uint32_t at,
                                uint32_t n, uint32_t v)
{
    uint32_t i;

    for (i = 0u; i < n; i++) {
        at = t_ch(o, cap, at, ' ');
        at = t_u(o, cap, at, v);
    }
    return at;
}

static uint32_t fmt_pid_stat(const proc_file_t *pf, uint32_t idx, char *o,
                             uint32_t cap)
{
    ark_vfs_proc_info_t info;
    char     comm[ARK_VFS_PROC_COMM_MAX];
    uint32_t at = 0u;
    uint32_t threads;

    if (idx != 0u) { return 0u; }
    (void)proc_info_get(pf->pid, &info);
    comm_clean(&info, comm);
    threads = (info.threads == 0u) ? 1u : info.threads;

    /* 1: pid, 2: (comm), 3: state */
    at = t_u(o, cap, at, info.pid);
    at = t_s(o, cap, at, " (");
    at = t_s(o, cap, at, comm);
    at = t_s(o, cap, at, ") ");
    at = t_ch(o, cap, at, info.state);
    /* 4: ppid, 5: pgrp, 6: session */
    at = stat_sp_numbers(o, cap, at, 1u, info.ppid);
    at = stat_sp_numbers(o, cap, at, 2u, info.pid);
    /* 7..17: tty_nr tpgid flags minflt cminflt majflt cmajflt
     *        utime stime cutime cstime */
    at = stat_sp_numbers(o, cap, at, 11u, 0u);
    /* 18: priority, 19: nice, 20: num_threads, 21: itrealvalue,
     * 22: starttime */
    at = stat_sp_numbers(o, cap, at, 1u, 120u);
    at = stat_sp_numbers(o, cap, at, 1u, 0u);
    at = stat_sp_numbers(o, cap, at, 1u, threads);
    at = stat_sp_numbers(o, cap, at, 2u, 0u);
    /* 23: vsize, 24: rss (pages), 25: rsslim */
    at = stat_sp_numbers(o, cap, at, 1u, info.rss_kb * 1024u);
    at = stat_sp_numbers(o, cap, at, 1u, info.rss_kb / 4u);
    at = stat_sp_numbers(o, cap, at, 1u, 0xFFFFFFFFu);
    /* 26..52: startcode .. exit_code (27 fields) */
    at = stat_sp_numbers(o, cap, at, 27u, 0u);
    at = t_ch(o, cap, at, '\n');
    return at;
}

/* ---- /proc/<pid>/status ---- */
static uint32_t fmt_pid_status(const proc_file_t *pf, uint32_t idx, char *o,
                               uint32_t cap)
{
    ark_vfs_proc_info_t info;
    char     comm[ARK_VFS_PROC_COMM_MAX];
    uint32_t at = 0u;
    uint32_t threads;

    if (idx >= 8u) { return 0u; }
    (void)proc_info_get(pf->pid, &info);
    comm_clean(&info, comm);
    threads = (info.threads == 0u) ? 1u : info.threads;

    switch (idx) {
    case 0u:
        at = t_s(o, cap, at, "Name:\t");
        at = t_s(o, cap, at, comm);
        break;
    case 1u:
        at = t_s(o, cap, at, "State:\t");
        at = t_ch(o, cap, at, info.state);
        at = t_s(o, cap, at, " (");
        at = t_s(o, cap, at, state_desc(info.state));
        at = t_ch(o, cap, at, ')');
        break;
    case 2u:
        at = t_s(o, cap, at, "Pid:\t");
        at = t_u(o, cap, at, info.pid);
        break;
    case 3u:
        at = t_s(o, cap, at, "PPid:\t");
        at = t_u(o, cap, at, info.ppid);
        break;
    case 4u:
        at = t_s(o, cap, at, "Uid:\t0\t0\t0\t0");
        break;
    case 5u:
        at = t_s(o, cap, at, "Gid:\t0\t0\t0\t0");
        break;
    case 6u:
        at = t_s(o, cap, at, "Threads:\t");
        at = t_u(o, cap, at, threads);
        break;
    default:
        at = t_s(o, cap, at, "VmRSS:\t");
        at = t_u(o, cap, at, info.rss_kb);
        at = t_s(o, cap, at, " kB");
        break;
    }
    at = t_ch(o, cap, at, '\n');
    return at;
}

static uint32_t fmt_pid_comm(const proc_file_t *pf, uint32_t idx, char *o,
                             uint32_t cap)
{
    ark_vfs_proc_info_t info;
    char     comm[ARK_VFS_PROC_COMM_MAX];
    uint32_t at = 0u;

    if (idx != 0u) { return 0u; }
    (void)proc_info_get(pf->pid, &info);
    comm_clean(&info, comm);
    at = t_s(o, cap, at, comm);
    at = t_ch(o, cap, at, '\n');
    return at;
}

static uint32_t fmt_pid_cmdline(const proc_file_t *pf, uint32_t idx, char *o,
                                uint32_t cap)
{
    ark_vfs_proc_info_t info;
    char     comm[ARK_VFS_PROC_COMM_MAX];
    uint32_t at = 0u;

    if (idx != 0u) { return 0u; }
    (void)proc_info_get(pf->pid, &info);
    comm_clean(&info, comm);
    at = t_s(o, cap, at, comm);
    at = t_ch(o, cap, at, '\0');
    return at;
}

/* ---- /proc/<pid>/statm: seven page counts, same accounting as the
 * vsize/rss fields of /proc/<pid>/stat (rss_kb KiB = rss_kb/4 pages). ---- */
static uint32_t fmt_pid_statm(const proc_file_t *pf, uint32_t idx, char *o,
                              uint32_t cap)
{
    ark_vfs_proc_info_t info;
    uint32_t at = 0u;
    uint32_t pages;

    if (idx != 0u) { return 0u; }
    (void)proc_info_get(pf->pid, &info);
    pages = info.rss_kb / 4u;
    at = t_u(o, cap, at, pages);       /* size     */
    at = t_ch(o, cap, at, ' ');
    at = t_u(o, cap, at, pages);       /* resident */
    at = t_s(o, cap, at, " 0 0 0 0 0\n");  /* shared text lib data dt */
    return at;
}

/* ---- net/dev, net/route and the socket tables ---- */
static uint32_t fmt_net_dev(uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;

    if (idx == 0u) {
        at = t_s(o, cap, at, "Inter-|   Receive");
        at = t_s(o, cap, at, "                                                |  Transmit\n");
    } else if (idx == 1u) {
        at = t_s(o, cap, at, " face |bytes    packets errs drop fifo frame");
        at = t_s(o, cap, at, " compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n");
    } else if (idx == 2u) {
        at = t_s(o, cap, at, "    lo:       0       0    0    0    0     0");
        at = t_s(o, cap, at, "          0         0        0       0    0    0    0     0       0          0\n");
    } else {
        return 0u;
    }
    return at;
}

static uint32_t fmt_net_route(uint32_t idx, char *o, uint32_t cap)
{
    if (idx != 0u) { return 0u; }
    return t_s(o, cap, 0u,
               "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n");
}

static uint32_t fmt_net_sock(uint32_t idx, char *o, uint32_t cap)
{
    if (idx != 0u) { return 0u; }
    return t_s(o, cap, 0u,
               "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n");
}

/* ---- sys/kernel files ---- */
static uint32_t fmt_sys_file(uint8_t type, uint32_t idx, char *o, uint32_t cap)
{
    uint32_t at = 0u;

    if (idx != 0u) { return 0u; }
    switch (type) {
    case PF_SYS_OSRELEASE:
        at = t_s(o, cap, at, "arkrtos-" ARKRTOS_VERSION_STRING "\n");
        break;
    case PF_SYS_OSTYPE:
        at = t_s(o, cap, at, "ArkRTOS\n");
        break;
    case PF_SYS_VERSION:
        at = t_s(o, cap, at, "Ark RTOS arkrtos " ARKRTOS_VERSION_STRING);
        at = t_s(o, cap, at, " (build " __DATE__ " " __TIME__ ")\n");
        break;
    case PF_SYS_HOSTNAME:
        at = t_s(o, cap, at, "arkrtos\n");
        break;
    default:
        at = t_u(o, cap, at, (uint32_t)ARKRTOS_TASK_MAX_NUM);
        at = t_ch(o, cap, at, '\n');
        break;
    }
    return at;
}

static uint32_t fmt_file(const proc_file_t *pf, uint32_t idx, char *o,
                         uint32_t cap)
{
    switch (pf->type) {
    case PF_VERSION:    return fmt_version(idx, o, cap);
    case PF_UPTIME:     return fmt_uptime(idx, o, cap);
    case PF_MEMINFO:    return fmt_meminfo(idx, o, cap);
    case PF_CPUINFO:    return fmt_cpuinfo(idx, o, cap);
    case PF_TASKS:      return fmt_tasks(idx, o, cap);
    case PF_STAT:       return fmt_stat(idx, o, cap);
    case PF_LOADAVG:    return fmt_loadavg(idx, o, cap);
    case PF_VMSTAT:     return fmt_vmstat(idx, o, cap);
    case PF_FILESYSTEMS:return fmt_filesystems(idx, o, cap);
    case PF_MOUNTS:     return fmt_mounts(idx, o, cap);
    case PF_MOUNTINFO:  return fmt_mountinfo(idx, o, cap);
    case PF_SWAPS:      return fmt_swaps(idx, o, cap);
    case PF_PARTITIONS: return fmt_partitions(idx, o, cap);
    case PF_DEVICES:    return fmt_devices(idx, o, cap);
    case PF_MODULES:    return fmt_modules(idx, o, cap);
    case PF_CMDLINE:    return fmt_cmdline(idx, o, cap);
    case PF_PID_STAT:   return fmt_pid_stat(pf, idx, o, cap);
    case PF_PID_STATUS: return fmt_pid_status(pf, idx, o, cap);
    case PF_PID_COMM:   return fmt_pid_comm(pf, idx, o, cap);
    case PF_PID_CMDLINE:return fmt_pid_cmdline(pf, idx, o, cap);
    case PF_PID_MAPS:   return 0u;          /* empty: no mappings to report */
    case PF_PID_STATM:  return fmt_pid_statm(pf, idx, o, cap);
    case PF_PID_ENVIRON:return 0u;          /* empty: no environment block */
    case PF_NET_DEV:    return fmt_net_dev(idx, o, cap);
    case PF_NET_ROUTE:  return fmt_net_route(idx, o, cap);
    case PF_NET_TCP:
    case PF_NET_UDP:    return fmt_net_sock(idx, o, cap);
    case PF_SYS_OSRELEASE:
    case PF_SYS_OSTYPE:
    case PF_SYS_VERSION:
    case PF_SYS_HOSTNAME:
    case PF_SYS_PID_MAX:return fmt_sys_file(pf->type, idx, o, cap);
    default:            return 0u;
    }
}

static uint32_t rec_count(const proc_file_t *pf)
{
    switch (pf->type) {
    case PF_VERSION:    return 1u;
    case PF_UPTIME:     return 1u;
    case PF_MEMINFO:    return 16u;
    case PF_CPUINFO:    return 3u;
    case PF_TASKS:
        return 2u + ((arkrtos_task_count > 0) ? (uint32_t)arkrtos_task_count : 0u);
    case PF_STAT:       return 7u;
    case PF_LOADAVG:    return 1u;
    case PF_VMSTAT:     return 18u;
    case PF_FILESYSTEMS:return 7u;
    case PF_MOUNTS:
    case PF_MOUNTINFO:  return mount_count();
    case PF_SWAPS:      return 1u;
    case PF_PARTITIONS: return 1u + proc_blk_total();
    case PF_DEVICES:    return 2u + proc_dev_count();
    case PF_MODULES:
#if (ARKRTOS_USE_MODLOAD == 1)
        {
            int32_t mc = arkrtos_mod_count();

            return (mc > 0) ? (uint32_t)mc : 0u;
        }
#else
        return 0u;
#endif
    case PF_CMDLINE:    return (PROC_HAVE_FDT != 0) ? 1u : 0u;
    case PF_PID_STAT:   return 1u;
    case PF_PID_STATUS: return 8u;
    case PF_PID_COMM:   return 1u;
    case PF_PID_CMDLINE:return 1u;
    case PF_PID_MAPS:   return 0u;
    case PF_PID_STATM:  return 1u;
    case PF_PID_ENVIRON:return 0u;
    case PF_NET_DEV:    return 3u;
    case PF_NET_ROUTE:  return 1u;
    case PF_NET_TCP:    return 1u;
    case PF_NET_UDP:    return 1u;
    case PF_SYS_OSRELEASE:
    case PF_SYS_OSTYPE:
    case PF_SYS_VERSION:
    case PF_SYS_HOSTNAME:
    case PF_SYS_PID_MAX:return 1u;
    default:            return 0u;
    }
}

static ark_off_t file_total_len(const proc_file_t *pf)
{
    char      line[PROC_LINE_MAX];
    ark_off_t sum = 0;
    uint32_t  c = rec_count(pf);
    uint32_t  i;

    for (i = 0u; i < c; i++) {
        sum += (ark_off_t)fmt_file(pf, i, line, (uint32_t)sizeof(line));
    }
    return sum;
}

/* ------------------------------------------------------------------
 * The stream reader: walk the records and copy the window [pos, pos+n)
 * out of the concatenation, then advance *ppos.  Iterating from record 0
 * every call is cheap (a whole /proc/tasks is a few dozen short records)
 * and is what lets the driver hold no buffer at all.
 * ------------------------------------------------------------------ */

static ark_ssize_t proc_read_range(const proc_file_t *pf, ark_off_t *ppos,
                                   void *buf, ark_size_t n)
{
    char     line[PROC_LINE_MAX];
    char    *b   = (char *)buf;
    ark_off_t pos = *ppos;
    ark_off_t base = 0;
    ark_size_t out = 0u;
    uint32_t  c = rec_count(pf);
    uint32_t  i;

    for (i = 0u; i < c; i++) {
        uint32_t  len = fmt_file(pf, i, line, (uint32_t)sizeof(line));
        ark_off_t end;

        if (len == 0u) { continue; }       /* no such record */
        end = base + (ark_off_t)len;
        if (pos >= end) { base = end; continue; }

        {
            ark_off_t s = (pos > base) ? pos : base;

            while ((s < end) && (out < n)) {
                b[out++] = line[(uint32_t)(s - base)];
                s++;
            }
            if (s < end) { *ppos = s; return (ark_ssize_t)out; }  /* buffer full */
            base = end;
            pos  = base;
            if (out == n) { *ppos = base; return (ark_ssize_t)out; }
        }
    }
    *ppos = base;      /* end of stream */
    return (ark_ssize_t)out;
}

/* ------------------------------------------------------------------
 * Handles.  The core keeps the pointer and never looks inside, so the
 * layout is entirely ours.  Directory cursors reuse the same type.
 * ------------------------------------------------------------------ */

struct ark_vfs_file {
    uint8_t   used;
    uint8_t   is_dir;
    uint8_t   type;      /* PD_* for a dir, PF_* for a file */
    uint32_t  pid;
    ark_off_t pos;       /* byte offset for a file; scan index for a dir */
};

static struct ark_vfs_file g_proc_handles[ARK_VFS_MAX_FDS];

static struct ark_vfs_file *proc_handle_alloc(void)
{
    uint32_t i;

    for (i = 0u; i < (uint32_t)ARK_VFS_MAX_FDS; i++) {
        if (g_proc_handles[i].used == 0u) {
            ark_p_memset(&g_proc_handles[i], 0,
                         (ark_size_t)sizeof(g_proc_handles[i]));
            g_proc_handles[i].used = 1u;
            return &g_proc_handles[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------
 * fsdrv
 * ------------------------------------------------------------------ */

static int32_t procfs_mount(struct ark_vfs_mnt *mnt)
{
    uint32_t i;

    (void)mnt;
    for (i = 0u; i < (uint32_t)ARK_VFS_MAX_FDS; i++) {
        g_proc_handles[i].used = 0u;
    }
    return ARK_VFS_OK;
}

static int32_t procfs_umount(struct ark_vfs_mnt *mnt)
{
    (void)mnt;
    return ARK_VFS_OK;
}

static int32_t procfs_open(struct ark_vfs_mnt *mnt, const char *rel, int flags,
                           struct ark_vfs_file **out)
{
    proc_node_t node;
    struct ark_vfs_file *h;
    int32_t rc;

    (void)mnt;
    rc = proc_resolve(rel, &node);
    if (rc != ARK_VFS_OK) { return rc; }
    if (node.is_dir != 0u) { return ARK_E_ISDIR; }
    if ((flags & ARK_O_ACCMODE) != ARK_O_RDONLY) { return ARK_E_ROFS; }

    h = proc_handle_alloc();
    if (h == NULL) { return ARK_E_FULL; }
    h->is_dir = 0u;
    h->type   = node.type;
    h->pid    = node.pid;
    h->pos    = 0;
    *out = h;
    return ARK_VFS_OK;
}

static int32_t procfs_close(struct ark_vfs_mnt *mnt, struct ark_vfs_file *f)
{
    (void)mnt;
    if (f == NULL) { return ARK_E_INVAL; }
    f->used = 0u;
    return ARK_VFS_OK;
}

static ark_ssize_t procfs_read(struct ark_vfs_file *f, void *buf, ark_size_t n)
{
    proc_file_t pf;

    if ((f == NULL) || (f->is_dir != 0u)) { return ARK_E_BADF; }
    if (buf == NULL) { return ARK_E_INVAL; }
    if (n == 0u) { return 0; }
    pf.type = f->type;
    pf.pid  = f->pid;
    return proc_read_range(&pf, &f->pos, buf, n);
}

static int32_t procfs_seek(struct ark_vfs_file *f, ark_off_t off, int whence)
{
    proc_file_t pf;
    ark_off_t size;
    ark_off_t target;

    if ((f == NULL) || (f->is_dir != 0u)) { return ARK_E_BADF; }
    pf.type = f->type;
    pf.pid  = f->pid;
    size = file_total_len(&pf);
    if (whence == ARK_SEEK_SET)      { target = off; }
    else if (whence == ARK_SEEK_CUR) { target = f->pos + off; }
    else if (whence == ARK_SEEK_END) { target = size + off; }
    else                             { return ARK_E_INVAL; }
    if ((target < 0) || (target > size)) { return ARK_E_INVAL; }
    f->pos = target;
    return ARK_VFS_OK;
}

static int32_t procfs_stat(struct ark_vfs_mnt *mnt, const char *rel,
                           struct ark_vfs_stat *st)
{
    proc_node_t node;
    int32_t rc;

    (void)mnt;
    if (st == NULL) { return ARK_E_INVAL; }
    rc = proc_resolve(rel, &node);
    if (rc != ARK_VFS_OK) { return rc; }
    st->mtime = 0u;
    st->uid   = 0u;
    st->gid   = 0u;
    if (node.is_dir != 0u) {
        st->mode = (uint32_t)(ARK_S_IFDIR | ARK_S_DEFAULT_DIR);
        st->size = 0;
    } else {
        proc_file_t pf;

        pf.type = node.type;
        pf.pid  = node.pid;
        st->mode = (uint32_t)(ARK_S_IFREG | ARK_S_DEFAULT_FILE);
        st->size = file_total_len(&pf);
    }
    return ARK_VFS_OK;
}

static int32_t procfs_opendir(struct ark_vfs_mnt *mnt, const char *rel,
                              struct ark_vfs_file **out)
{
    proc_node_t node;
    struct ark_vfs_file *h;
    int32_t rc;

    (void)mnt;
    rc = proc_resolve(rel, &node);
    if (rc != ARK_VFS_OK) { return rc; }
    if (node.is_dir == 0u) { return ARK_E_NOTDIR; }
    h = proc_handle_alloc();
    if (h == NULL) { return ARK_E_FULL; }
    h->is_dir = 1u;
    h->type   = node.type;
    h->pid    = node.pid;
    h->pos    = 0;
    *out = h;
    return ARK_VFS_OK;
}

static int32_t fill_dirent(struct ark_vfs_dirent *ent, const char *name,
                           uint8_t is_dir, uint32_t type, uint32_t pid)
{
    proc_file_t pf;
    ark_size_t len = ark_p_strlen(name);

    if ((len + 1u) > (ark_size_t)ARK_VFS_NAME_MAX) { return ARK_E_NOENT; }
    ark_p_strcpy(ent->name, (ark_size_t)ARK_VFS_NAME_MAX, name);
    ent->uid = 0u;
    ent->gid = 0u;
    if (is_dir != 0u) {
        ent->mode = (uint32_t)(ARK_S_IFDIR | ARK_S_DEFAULT_DIR);
        ent->size = 0;
    } else {
        pf.type = (uint8_t)type;
        pf.pid  = pid;
        ent->mode = (uint32_t)(ARK_S_IFREG | ARK_S_DEFAULT_FILE);
        ent->size = file_total_len(&pf);
    }
    return ARK_VFS_OK;
}

static int32_t procfs_readdir(struct ark_vfs_file *d, struct ark_vfs_dirent *ent)
{
    uint32_t i;

    if ((d == NULL) || (d->is_dir == 0u)) { return ARK_E_NOTDIR; }
    if (ent == NULL) { return ARK_E_INVAL; }
    i = (uint32_t)d->pos;

    if (d->type == PD_ROOT) {
        if (i < PROC_ROOT_FIXED) {
            const struct proc_name_ent *e = &g_root_entries[i];

            d->pos = (ark_off_t)(i + 1u);
            return fill_dirent(ent, e->name, e->is_dir, e->type, 0u);
        }
        {
            uint32_t pid = 0u;
            char name[12];

            if (proc_pick_pid(i - PROC_ROOT_FIXED, &pid) == 0) {
                return ARK_E_NOENT;         /* end of listing */
            }
            d->pos = (ark_off_t)(i + 1u);
            u_to_str(pid, name);
            return fill_dirent(ent, name, 1u, PD_PID, pid);
        }
    }
    if (d->type == PD_PID) {
        if (i >= PROC_PID_FIXED) { return ARK_E_NOENT; }
        d->pos = (ark_off_t)(i + 1u);
        return fill_dirent(ent, g_pid_entries[i].name, 0u,
                           g_pid_entries[i].type, d->pid);
    }
    if (d->type == PD_NET) {
        if (i >= 4u) { return ARK_E_NOENT; }
        d->pos = (ark_off_t)(i + 1u);
        return fill_dirent(ent, g_net_entries[i].name, 0u,
                           g_net_entries[i].type, 0u);
    }
    if (d->type == PD_SYS) {
        if (i >= 1u) { return ARK_E_NOENT; }
        d->pos = (ark_off_t)(i + 1u);
        return fill_dirent(ent, g_sys_entries[0].name, 1u,
                           g_sys_entries[0].type, 0u);
    }
    if (d->type == PD_SYS_KERNEL) {
        if (i >= 5u) { return ARK_E_NOENT; }
        d->pos = (ark_off_t)(i + 1u);
        return fill_dirent(ent, g_syskern_entries[i].name, 0u,
                           g_syskern_entries[i].type, 0u);
    }
    return ARK_E_NOENT;
}

static int32_t procfs_closedir(struct ark_vfs_mnt *mnt, struct ark_vfs_file *d)
{
    (void)mnt;
    if (d != NULL) { d->used = 0u; }
    return ARK_VFS_OK;
}

const ark_vfs_fsdrv_t ark_vfs_arkrtos_procfs = {
    "procfs",
    ARK_FS_CAP_READ | ARK_FS_CAP_DIR | ARK_FS_CAP_STAT,
    procfs_mount,
    procfs_umount,
    procfs_open,
    procfs_close,
    procfs_read,
    NULL,               /* write: /proc is generated, never stored */
    procfs_seek,
    procfs_stat,
    NULL,               /* unlink: nothing to remove                 */
    NULL,               /* mkdir:  /proc is fixed                    */
    NULL,               /* rename: a name IS the kernel fact         */
    procfs_opendir,
    procfs_readdir,
    procfs_closedir,
    NULL,               /* chmod: a generated file has no access bits */
    NULL,               /* chown: and no owner to change             */
    NULL,               /* truncate: a generated file has no length  */
    NULL,               /* utimes: a generated file keeps no time    */
    NULL                /* write_at: core falls back to open+lseek+write */
};

#endif  /* ARKRTOS_USE_VFS && ARKRTOS_USE_PROCFS */

/**
* @file ark_vfs_port_arkrtos.h
* @brief ark_vfs port to Ark RTOS: block devices, locks, clock, /dev.
*
* This is the only place in the tree that knows both sides at once.  The
* core (src/) never sees an Ark RTOS header, and Ark RTOS never sees an
* ark_vfs structure it has to understand - it hands over three function
* pointers, two callbacks and a lock, which is the whole integration.
*
* What the port gives you:
*
*   - ark_vfs_port_blk_t   an ark_vfs_backend_t window onto one Ark RTOS
*                          block device (or onto a slice of one, which is
*                          how a partition becomes a filesystem).
*   - ark_vfs_port_hooks() lock + millisecond clock from the kernel, so a
*                          multi-task caller is safe and mtime is real.
*   - ark_vfs_arkrtos_devfs   the Ark RTOS device registry as a filesystem,
*                          so /dev/uart0 is openable by path.
*
* Porting ark_vfs to another RTOS is the same three pieces; this file is
* meant to be read as the worked example, not as special magic.
*/
#ifndef __ARK_VFS_PORT_ARKRTOS_H__
#define __ARK_VFS_PORT_ARKRTOS_H__

#include "ark_vfs.h"
#include "arkrtos_blk.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
* @brief An ark_vfs backend that reads and writes through a Ark RTOS block
*        device.
*
* The struct starts with ark_vfs_backend_t so that &pb->be is a valid
* backend pointer - no cast, no lookup, no wrapper allocation.
*/
typedef struct ark_vfs_port_blk
{
    ark_vfs_backend_t      be;      /**< must stay the first member */
    const arkrtos_blk_dev_t *dev;     /**< registry entry, never copied     */
    uint32_t               base;    /**< window start inside the device   */
    uint32_t               size;    /**< window length in bytes           */
    const char            *label;   /**< volume name, diagnostics only    */
} ark_vfs_port_blk_t;

/**
* @brief Bind a block-device window to @p pb and fill in its backend.
*
* @param pb       caller-owned storage; must outlive the mount.
* @param dev_name name in the arkrtos_blk registry, e.g. "nor0".
* @param base     offset of the window inside the device.
* @param size     window length; 0 means "to the end of the device".
* @param label    name for diagnostics, may be NULL.
* @return ARK_VFS_OK, or:
*         ARK_E_NOENT  no such block device is registered
*         ARK_E_INVAL  pb/dev_name NULL, or the window runs off the device
*         ARK_E_IO     the device is registered but will not come up
*
* @note Bringing the device up is part of the call: arkrtos_blk_init() is
*       idempotent, and a backend that is not up cannot answer `size`.
*       A window that does not fit is refused instead of clamped, because
*       a silently shortened volume is a corruption that shows up much
*       later, far away from here.
*/
int32_t ark_vfs_port_blk_init(ark_vfs_port_blk_t *pb, const char *dev_name,
                              uint32_t base, uint32_t size, const char *label);

/**
* @brief Fill @p hooks with the Ark RTOS lock and clock.
* @note The lock is arkrtos_sched_lock()/unlock: it stops task switches for
*       the duration of one ark_vfs call but leaves interrupts running,
*       which is what you want around a filesystem call - a spinlock held
*       across a flash erase would stall every interrupt on the chip.
*       Set ARK_VFS_PORT_ARKRTOS_LOCK to 0 to compile the port lock-free,
*       for a build where only one task ever touches the VFS.
*       now_ms is derived from arkrtos_kernel_get_tick(); with a 500 us tick
*       that is tick/2, and the divide is only pulled in when the tick
*       period actually divides 1000. */
void ark_vfs_port_hooks(ark_vfs_hooks_t *hooks);

/**
* @brief Convenience: ark_vfs_init() with the Ark RTOS hooks installed,
*        then mount devfs at /dev.
* @return ARK_VFS_OK, or the first mount error encountered.
* @note Mounting the storage volumes is the caller's business - the port
*       does not guess which device holds a filesystem.
*/
int32_t ark_vfs_port_init(void);

/** @brief The Ark RTOS device registry as a flat /dev: /dev/<name>. */
extern const ark_vfs_fsdrv_t ark_vfs_arkrtos_devfs;

/** @brief Kernel state as a read-only /proc tree.
 *
 *  Content is generated from the live kernel on every read; see
 *  ark_vfs_procfs.c for the file list.  Mounted read-only by
 *  ark_vfs_port_init() so a stray write is refused at the core.
 *
 *  The tree keeps the original flat files (/proc/version, /proc/uptime,
 *  /proc/meminfo, /proc/cpuinfo, /proc/tasks) and adds the hierarchical
 *  shape Linux tools expect: /proc/<pid>/, /proc/self/, /proc/net/ and
 *  /proc/sys/kernel/.
 *
 *  Where processes come from is not fixed here: by default the driver
 *  presents the task table (pid = task index + 1).  A kernel with its own
 *  process model (e.g. the Linux ABI layer) registers a source through
 *  ark_vfs_procfs_set_source() and the tree then reports its processes. */
extern const ark_vfs_fsdrv_t ark_vfs_arkrtos_procfs;

/** @brief Maximum length of a process comm string, NUL included. */
#define ARK_VFS_PROC_COMM_MAX  (16u)

/** @brief One process as the /proc tree reports it. */
typedef struct ark_vfs_proc_info {
    uint32_t pid;
    uint32_t ppid;
    char     state;      /**< one-letter state: R, S, D, Z, T or I          */
    uint32_t threads;    /**< number of threads (0 is treated as 1)         */
    uint32_t rss_kb;     /**< resident memory estimate, KiB                */
    char     comm[ARK_VFS_PROC_COMM_MAX]; /**< NUL-terminated short name      */
} ark_vfs_proc_info_t;

/** @brief Visit every live process; @p visit is called once per process. */
typedef void (*ark_vfs_proc_iter_fn_t)(void (*visit)(const ark_vfs_proc_info_t *info,
                                                     void *arg), void *arg);

/** @brief Return the pid of the calling process, 0 if there is none. */
typedef uint32_t (*ark_vfs_proc_self_fn_t)(void);

/** @brief Where /proc gets its process list.  Both members are required. */
typedef struct ark_vfs_proc_source {
    ark_vfs_proc_iter_fn_t iter;
    ark_vfs_proc_self_fn_t self_pid;
} ark_vfs_proc_source_t;

/**
* @brief Install the process source used by /proc/<pid>, /proc/self and the
*        process counts in /proc/stat and /proc/loadavg.
* @param src  caller-owned; copied.  NULL restores the default task-table view.
* @note Call before or after mounting /proc; the next read sees the change.
*/
void ark_vfs_procfs_set_source(const ark_vfs_proc_source_t *src);

/** @brief The driver shim's sysfs/debugfs registries as /sys.
 *
 *  /sys/devices/<dev>/<attr> for every attribute the shim holds, and
 *  /sys/kernel/debug/<key> for the debugfs value table (a '/' in a key is a
 *  '/' in the namespace).  Read-only namespace, writable leaves: a write
 *  goes straight to the attribute's store.  Needs ARKRTOS_USE_LINUX_DRV and
 *  ARKRTOS_USE_VFS; mounted rw by ark_vfs_port_init() when
 *  ARKRTOS_USE_LDRVFS=1. */
extern const ark_vfs_fsdrv_t ark_vfs_arkrtos_ldrvfs;

#ifdef __cplusplus
}
#endif

#endif /* __ARK_VFS_PORT_ARKRTOS_H__ */

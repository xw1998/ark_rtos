/**
* @file ark_vfs_ldrvfs.c
* @brief The driver shim's sysfs/debugfs tables as a filesystem: /sys.
*
* Why a filesystem: the shim (ARKRTOS_USE_LINUX_DRV) already keeps two
* registries - the per-device `sysfs` attribute list and the global debugfs
* value table - and both are exactly "a name plus a read/write callback".
* Until now they were reachable only through C entry points
* (`arkrtos_ldrv_sysfs_read()` and friends).  A driver ported from Linux
* expects to *say* `cat /sys/devices/tmp105/temp1_max` and have the shell do
* the lookup, so this driver turns the two registries into a namespace.
* Nothing below the fsdrv callbacks changes: this file only spells paths.
*
* Shape:
*   - two fixed subtrees, mirroring Linux closely enough to build habits:
*
*       /sys/devices/<dev>/<attr>      one file per registered attribute
*       /sys/kernel/debug/<path>       the debugfs value table, '/' in a
*                                      name meaning "/" in the namespace
*
*     There is no /sys/class, /sys/bus, /sys/module ...: those hierarchies
*     exist in Linux to answer "which devices are of this kind", and this
*     shim has no class or bus model to answer with.  A fabricated one would
*     only teach the wrong reflex.
*   - content is produced from the live table on every read, never cached, so
*     `cat` shows what is true at that instant (same promise as /proc).
*   - read-only namespace, writable leaves.  The directory tree and the file
*     set are the registry's, so create/unlink/rename/mkdir are not offered
*     (the core answers ARK_E_NOSYS).  Writing a leaf goes straight to the
*     attribute's store / the debugfs value, which is the whole point of a
*     writable sysfs attribute.
*   - never a fabricated name.  A path that is not in the registry is
*     ARK_E_NOENT; the driver does not invent an entry so that `ls` looks
*     fuller.  Two devices with the same name are one entry - the first
*     registered wins - because this layer has no bus id to disambiguate
*     with, and inventing a suffix would produce a name no driver knows.
*   - a name that does not fit ARK_VFS_NAME_MAX is skipped in listings (not
*     truncated into a different name), and a path that does not fit
*     ARK_DEBUGFS_NAME_MAX is ARK_E_NOENT.
*/
#include "ark_vfs.h"
#include "ark_vfs_priv.h"
#include "ark_vfs_port_arkrtos.h"

/* Feature gate: gone with the VFS, and independently with LDRVFS (a board
 * that keeps the driver shim but has no use for /sys drops only this file).
 * LDRVFS itself cannot be on without the shim (arkrtos_config.h checks). */
#include "arkrtos_features.h"

#if (ARKRTOS_USE_VFS != 1) || (ARKRTOS_USE_LDRVFS != 1)

/* An empty translation unit is not valid C; keep a harmless declaration. */
typedef int ark_vfs_ldrvfs_disabled_tu;

#else

#include "arkrtos_ldrv.h"
#include <linux/device.h>     /* dev_name() */
#include <linux/sysfs.h>      /* ARK_SYSFS_PAGE_SIZE */
#include <linux/debugfs.h>    /* ARK_DEBUGFS_NAME_MAX */
#include <linux/errno.h>      /* ENOENT/EACCES/... from the shim callbacks */

/* One render page for every entry read.  The shim renders into a page of
 * its own and truncates there; using the same size here means "what a read
 * returns" and "what stat reports as size" can never disagree.  Shared by
 * all handles: the content is produced per call and copied out, so no open
 * file ever carries a page. */
static char s_page[ARK_SYSFS_PAGE_SIZE];

/* ------------------------------------------------------------------
 * Namespace nodes
 * ------------------------------------------------------------------ */

enum {
    LN_ROOT = 1,   /* ""                            */
    LN_DEVICES,    /* devices                       */
    LN_DEV,        /* devices/<dev>                 */
    LN_KERNEL,     /* kernel                        */
    LN_DEBUG,      /* kernel/debug                  */
    LN_DBGDIR,     /* kernel/debug/<dir...>         */
    LN_SYSFS,      /* devices/<dev>/<attr>          */
    LN_DBGFILE     /* kernel/debug/<key>            */
};

struct lnode {
    uint8_t        kind;
    struct device *dev;                            /* LN_DEV, LN_SYSFS */
    char           name[ARK_VFS_NAME_MAX];         /* attr name        */
    char           key[ARK_DEBUGFS_NAME_MAX];      /* debugfs path     */
};

/* Handles.  The core keeps the pointer and never looks inside, so the layout
 * is entirely ours.  A directory cursor reuses the same type, with `pos`
 * holding the index of the next entry to emit. */
struct ark_vfs_file {
    uint8_t   used;
    uint8_t   is_dir;
    ark_off_t pos;
    struct lnode n;
};

static struct ark_vfs_file g_handles[ARK_VFS_MAX_FDS];

static struct ark_vfs_file *h_alloc(void)
{
    uint32_t i;

    for (i = 0u; i < (uint32_t)ARK_VFS_MAX_FDS; i++) {
        if (g_handles[i].used == 0u) {
            ark_p_memset(&g_handles[i], 0, (ark_size_t)sizeof(g_handles[i]));
            g_handles[i].used = 1u;
            return &g_handles[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------
 * Small path helpers
 * ------------------------------------------------------------------ */

/* Length of the first '/'-separated component of @p s. */
static uint32_t comp_len(const char *s)
{
    uint32_t n = 0u;

    while ((s[n] != '\0') && (s[n] != '/')) { n++; }
    return n;
}

/* Copy the first component of @p s into @p out and point @p rest at what
 * follows the separator (or at the terminating NUL). */
static int32_t take_first(const char *s, char *out, uint32_t cap,
                          const char **rest)
{
    uint32_t n = comp_len(s);
    uint32_t i;

    if (n == 0u) { return ARK_E_INVAL; }
    if ((n + 1u) > cap) { return ARK_E_NAMETOOLONG; }
    for (i = 0u; i < n; i++) { out[i] = s[i]; }
    out[n] = '\0';
    if (s[n] == '/') { *rest = s + n + 1u; }
    else             { *rest = s + n; }
    return ARK_VFS_OK;
}

/* ------------------------------------------------------------------
 * Registry lookups (the shim is the single source of truth)
 * ------------------------------------------------------------------ */

static struct device *dev_by_name(const char *name)
{
    uint32_t i;
    uint32_t n = arkrtos_ldrv_devs_count();

    for (i = 0u; i < n; i++) {
        struct device *d = arkrtos_ldrv_devs_at(i);

        if ((d != NULL) && (ark_p_strcmp(dev_name(d), name) == 0)) {
            return d;
        }
    }
    return NULL;
}

static int sysfs_has(const struct device *dev, const char *name)
{
    uint32_t i;
    uint32_t n = arkrtos_ldrv_sysfs_count(dev);

    for (i = 0u; i < n; i++) {
        const char *nm = arkrtos_ldrv_sysfs_name(dev, i);

        if ((nm != NULL) && (ark_p_strcmp(nm, name) == 0)) {
            return 1;
        }
    }
    return 0;
}

/* Index of a registered debugfs entry by full path, or -1. */
static int32_t dbg_find(const char *path)
{
    uint32_t i;
    uint32_t n = arkrtos_ldrv_debugfs_count();

    for (i = 0u; i < n; i++) {
        const char *nm = arkrtos_ldrv_debugfs_name(i);

        if ((nm != NULL) && (ark_p_strcmp(nm, path) == 0)) {
            return (int32_t)i;
        }
    }
    return -1;
}

/* Is @p path a directory in the debugfs namespace?  1 yes, 0 no.  Two ways
 * to be one: it is a registered directory entry (`debugfs_create_dir`), or
 * some other entry lives underneath it.  A registered *value* entry with no
 * children stays a file - which is why the entry kind is asked for instead
 * of guessing from the children alone. */
static int dbg_is_dir(const char *path)
{
    uint32_t i;
    uint32_t n = arkrtos_ldrv_debugfs_count();
    uint32_t plen = ark_p_strlen(path);

    for (i = 0u; i < n; i++) {
        const char *nm = arkrtos_ldrv_debugfs_name(i);

        if (nm == NULL) { break; }
        if (ark_p_strcmp(nm, path) == 0) {
            if (arkrtos_ldrv_debugfs_isdir(i) == 1) { return 1; }
        } else if ((ark_p_strncmp(nm, path, plen) == 0) &&
                   (nm[plen] == '/')) {
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------
 * Path -> node
 * ------------------------------------------------------------------ */

static int32_t resolve(const char *rel, struct lnode *n)
{
    char seg[ARK_VFS_PATH_MAX];
    const char *rest;

    ark_p_memset(n, 0, (ark_size_t)sizeof(*n));
    if (rel[0] == '\0') { n->kind = (uint8_t)LN_ROOT; return ARK_VFS_OK; }

    if (take_first(rel, seg, (uint32_t)sizeof(seg), &rest) != ARK_VFS_OK) {
        return ARK_E_NOENT;
    }

    if (ark_p_strcmp(seg, "devices") == 0) {
        struct device *dev;

        if (rest[0] == '\0') { n->kind = (uint8_t)LN_DEVICES; return ARK_VFS_OK; }
        if (take_first(rest, seg, (uint32_t)sizeof(seg), &rest) != ARK_VFS_OK) {
            return ARK_E_NOENT;
        }
        dev = dev_by_name(seg);
        if (dev == NULL) { return ARK_E_NOENT; }
        if (rest[0] == '\0') {
            n->kind = (uint8_t)LN_DEV;
            n->dev  = dev;
            return ARK_VFS_OK;
        }
        if (take_first(rest, seg, (uint32_t)sizeof(seg), &rest) != ARK_VFS_OK) {
            return ARK_E_NOENT;
        }
        if (rest[0] != '\0') { return ARK_E_NOENT; }   /* no deeper */
        if (sysfs_has(dev, seg) == 0) { return ARK_E_NOENT; }
        n->kind = (uint8_t)LN_SYSFS;
        n->dev  = dev;
        (void)ark_p_strcpy(n->name, (ark_size_t)sizeof(n->name), seg);
        return ARK_VFS_OK;
    }

    if (ark_p_strcmp(seg, "kernel") == 0) {
        if (rest[0] == '\0') { n->kind = (uint8_t)LN_KERNEL; return ARK_VFS_OK; }
        if (take_first(rest, seg, (uint32_t)sizeof(seg), &rest) != ARK_VFS_OK) {
            return ARK_E_NOENT;
        }
        if (ark_p_strcmp(seg, "debug") != 0) { return ARK_E_NOENT; }
        if (rest[0] == '\0') { n->kind = (uint8_t)LN_DEBUG; return ARK_VFS_OK; }
        /* The rest is one debugfs key, '/' included. */
        if ((ark_p_strlen(rest) + 1u) > (ark_size_t)sizeof(n->key)) {
            return ARK_E_NOENT;
        }
        (void)ark_p_strcpy(n->key, (ark_size_t)sizeof(n->key), rest);
        {
            /* A registered entry keeps its registered kind: a directory
             * created by debugfs_create_dir is a directory even though its
             * name is in the table, and a value file with the same shape is
             * a file.  Only names that are not entries themselves fall back
             * to "has something below it -> directory". */
            int32_t idx = dbg_find(rest);

            if (idx >= 0) {
                n->kind = (arkrtos_ldrv_debugfs_isdir((uint32_t)idx) == 1)
                              ? (uint8_t)LN_DBGDIR : (uint8_t)LN_DBGFILE;
                return ARK_VFS_OK;
            }
        }
        if (dbg_is_dir(rest) != 0) {
            n->kind = (uint8_t)LN_DBGDIR;
            return ARK_VFS_OK;
        }
        return ARK_E_NOENT;
    }

    return ARK_E_NOENT;
}

/* ------------------------------------------------------------------
 * Rendering a leaf and mapping the shim's errno onto ark_vfs codes
 * ------------------------------------------------------------------ */

static int32_t map_err(int32_t rc)
{
    switch (-rc) {
    case ENOENT:  return ARK_E_NOENT;
    case EINVAL:  return ARK_E_INVAL;
    case EISDIR:  return ARK_E_ISDIR;
    case ENOSPC:  return ARK_E_NOSPC;
    case EACCES:  return ARK_E_ROFS;     /* closest code: "not allowed" */
    default:      return ARK_E_IO;
    }
}

static int32_t render(const struct lnode *n, char *out, uint32_t cap)
{
    int32_t rc;

    if (n->kind == (uint8_t)LN_SYSFS) {
        rc = arkrtos_ldrv_sysfs_read(n->dev, n->name, out, cap);
    } else if (n->kind == (uint8_t)LN_DBGFILE) {
        rc = arkrtos_ldrv_debugfs_read(n->key, out, cap);
    } else {
        return ARK_E_INVAL;
    }
    if (rc < 0) { return map_err(rc); }
    return rc;
}

/* Leaf size without running a show callback.  Linux reports PAGE_SIZE for a
 * sysfs attribute and 0 for a debugfs value file; both are upper bounds, not
 * the length of the next read, and copying that keeps `ls -l` from touching
 * hardware just to print a number. */
static ark_off_t leaf_size(const struct lnode *n)
{
    if (n->kind == (uint8_t)LN_SYSFS) { return (ark_off_t)ARK_SYSFS_PAGE_SIZE; }
    return 0;
}

/* ------------------------------------------------------------------
 * fsdrv: mount / umount
 * ------------------------------------------------------------------ */

static int32_t ldrvfs_mount(struct ark_vfs_mnt *mnt)
{
    uint32_t i;

    (void)mnt;
    for (i = 0u; i < (uint32_t)ARK_VFS_MAX_FDS; i++) {
        g_handles[i].used = 0u;
    }
    return ARK_VFS_OK;
}

static int32_t ldrvfs_umount(struct ark_vfs_mnt *mnt)
{
    (void)mnt;
    return ARK_VFS_OK;
}

/* ------------------------------------------------------------------
 * fsdrv: files
 * ------------------------------------------------------------------ */

static int32_t ldrvfs_open(struct ark_vfs_mnt *mnt, const char *rel, int flags,
                           struct ark_vfs_file **out)
{
    struct lnode n;
    struct ark_vfs_file *h;
    int32_t rc;

    (void)mnt;
    rc = resolve(rel, &n);
    if (rc != ARK_VFS_OK) { return rc; }
    if ((n.kind != (uint8_t)LN_SYSFS) && (n.kind != (uint8_t)LN_DBGFILE)) {
        return ARK_E_ISDIR;
    }
    /* Read and write both go to the shim, which refuses what an attribute
     * does not allow (-EACCES -> ARK_E_ROFS) - the same division Linux makes
     * between open() and write().  O_CREAT/O_TRUNC are meaningless here: the
     * file set is the registry, so they are ignored rather than honoured. */
    (void)flags;
    h = h_alloc();
    if (h == NULL) { return ARK_E_FULL; }
    h->is_dir = 0u;
    h->pos    = 0;
    h->n      = n;
    *out = h;
    return ARK_VFS_OK;
}

static int32_t ldrvfs_close(struct ark_vfs_mnt *mnt, struct ark_vfs_file *f)
{
    (void)mnt;
    if (f == NULL) { return ARK_E_INVAL; }
    f->used = 0u;
    return ARK_VFS_OK;
}

static ark_ssize_t ldrvfs_read(struct ark_vfs_file *f, void *buf, ark_size_t n)
{
    int32_t len;
    uint32_t copy;
    uint32_t i;
    char *b = (char *)buf;

    if ((f == NULL) || (f->is_dir != 0u)) { return ARK_E_BADF; }
    if (b == NULL) { return ARK_E_INVAL; }
    if (n == 0u) { return 0; }
    len = render(&f->n, s_page, (uint32_t)sizeof(s_page));
    if (len < 0) { return len; }
    if (f->pos >= (ark_off_t)len) { return 0; }
    copy = (uint32_t)((ark_off_t)len - f->pos);
    if (copy > n) { copy = n; }
    for (i = 0u; i < copy; i++) { b[i] = s_page[(uint32_t)f->pos + i]; }
    f->pos += (ark_off_t)copy;
    return (ark_ssize_t)copy;
}

static ark_ssize_t ldrvfs_write(struct ark_vfs_file *f, const void *buf,
                                ark_size_t n)
{
    int32_t rc;

    if ((f == NULL) || (f->is_dir != 0u)) { return ARK_E_BADF; }
    if (buf == NULL) { return ARK_E_INVAL; }
    if (f->n.kind == (uint8_t)LN_SYSFS) {
        rc = arkrtos_ldrv_sysfs_write(f->n.dev, f->n.name, (const char *)buf,
                                      (uint32_t)n);
    } else if (f->n.kind == (uint8_t)LN_DBGFILE) {
        rc = arkrtos_ldrv_debugfs_write(f->n.key, (const char *)buf,
                                        (uint32_t)n);
    } else {
        return ARK_E_BADF;
    }
    if (rc < 0) { return map_err(rc); }
    return (ark_ssize_t)rc;
}

static int32_t ldrvfs_seek(struct ark_vfs_file *f, ark_off_t off, int whence)
{
    ark_off_t len;
    ark_off_t target;

    if ((f == NULL) || (f->is_dir != 0u)) { return ARK_E_BADF; }
    len = leaf_size(&f->n);
    if (whence == ARK_SEEK_SET)      { target = off; }
    else if (whence == ARK_SEEK_CUR) { target = f->pos + off; }
    else if (whence == ARK_SEEK_END) { target = len + off; }
    else                             { return ARK_E_INVAL; }
    if ((target < 0) || (target > len)) { return ARK_E_INVAL; }
    f->pos = target;
    return ARK_VFS_OK;
}

/* ------------------------------------------------------------------
 * fsdrv: metadata
 * ------------------------------------------------------------------ */


static void fill_dir(struct ark_vfs_stat *st)
{
    st->mode  = (uint32_t)(ARK_S_IFDIR | ARK_S_DEFAULT_DIR);
    st->size  = 0;
    st->mtime = 0u;
    st->uid   = 0u;
    st->gid   = 0u;
}

static int32_t ldrvfs_stat(struct ark_vfs_mnt *mnt, const char *rel,
                           struct ark_vfs_stat *st)
{
    struct lnode n;
    int32_t rc;

    (void)mnt;
    if (st == NULL) { return ARK_E_INVAL; }
    rc = resolve(rel, &n);
    if (rc != ARK_VFS_OK) { return rc; }
    if ((n.kind == (uint8_t)LN_SYSFS) || (n.kind == (uint8_t)LN_DBGFILE)) {
        /* 0644 for every leaf: the shim knows the real bits, this layer does
         * not expose them; a write to a read-only attribute still fails at
         * the shim with ARK_E_ROFS, so nothing is silently accepted. */
        st->mode  = (uint32_t)(ARK_S_IFREG | ARK_S_DEFAULT_FILE);
        st->size  = leaf_size(&n);
        st->mtime = 0u;
        st->uid   = 0u;
        st->gid   = 0u;
        return ARK_VFS_OK;
    }
    fill_dir(st);
    return ARK_VFS_OK;
}

/* ------------------------------------------------------------------
 * fsdrv: directories
 * ------------------------------------------------------------------ */

static int32_t ldrvfs_opendir(struct ark_vfs_mnt *mnt, const char *rel,
                              struct ark_vfs_file **out)
{
    struct lnode n;
    struct ark_vfs_file *h;
    int32_t rc;

    (void)mnt;
    rc = resolve(rel, &n);
    if (rc != ARK_VFS_OK) { return rc; }
    if ((n.kind == (uint8_t)LN_SYSFS) || (n.kind == (uint8_t)LN_DBGFILE)) {
        return ARK_E_NOTDIR;
    }
    h = h_alloc();
    if (h == NULL) { return ARK_E_FULL; }
    h->is_dir = 1u;
    h->pos    = 0;
    h->n      = n;
    *out = h;
    return ARK_VFS_OK;
}

/* Emit one entry.  A name that cannot fit ARK_VFS_NAME_MAX is skipped
 * (never truncated into a different name); the caller loops past it. */
static int32_t emit(struct ark_vfs_dirent *ent, const char *name, int is_dir,
                    ark_off_t size)
{
    if ((ark_p_strlen(name) + 1u) > (ark_size_t)ARK_VFS_NAME_MAX) {
        return ARK_E_NOENT;   /* caller treats as "skip" */
    }
    (void)ark_p_strcpy(ent->name, (ark_size_t)ARK_VFS_NAME_MAX, name);
    if (is_dir != 0) {
        ent->mode = (uint32_t)(ARK_S_IFDIR | ARK_S_DEFAULT_DIR);
        ent->size = 0;
    } else {
        ent->mode = (uint32_t)(ARK_S_IFREG | ARK_S_DEFAULT_FILE);
        ent->size = size;
    }
    ent->uid = 0u;
    ent->gid = 0u;
    return ARK_VFS_OK;
}

static int32_t list_root(struct ark_vfs_file *d, struct ark_vfs_dirent *ent)
{
    if ((uint32_t)d->pos == 0u) {
        d->pos = 1;
        return emit(ent, "devices", 1, 0);
    }
    if ((uint32_t)d->pos == 1u) {
        d->pos = 2;
        return emit(ent, "kernel", 1, 0);
    }
    return ARK_E_NOENT;
}

static int32_t list_devices(struct ark_vfs_file *d, struct ark_vfs_dirent *ent)
{
    uint32_t idx = (uint32_t)d->pos;
    uint32_t n   = arkrtos_ldrv_devs_count();

    while (idx < n) {
        struct device *dev = arkrtos_ldrv_devs_at(idx);

        idx++;
        if (dev == NULL) { continue; }
        if (emit(ent, dev_name(dev), 1, 0) == ARK_VFS_OK) {
            d->pos = (ark_off_t)idx;
            return ARK_VFS_OK;
        }
    }
    d->pos = (ark_off_t)idx;
    return ARK_E_NOENT;
}

static int32_t list_dev_attrs(struct ark_vfs_file *d,
                              struct ark_vfs_dirent *ent)
{
    uint32_t idx = (uint32_t)d->pos;
    uint32_t n   = arkrtos_ldrv_sysfs_count(d->n.dev);

    while (idx < n) {
        const char *nm = arkrtos_ldrv_sysfs_name(d->n.dev, idx);

        idx++;
        if (nm == NULL) { continue; }
        if (emit(ent, nm, 0, (ark_off_t)ARK_SYSFS_PAGE_SIZE) == ARK_VFS_OK) {
            d->pos = (ark_off_t)idx;
            return ARK_VFS_OK;
        }
    }
    d->pos = (ark_off_t)idx;
    return ARK_E_NOENT;
}

static int32_t list_kernel(struct ark_vfs_file *d, struct ark_vfs_dirent *ent)
{
    if ((uint32_t)d->pos != 0u) { return ARK_E_NOENT; }
    d->pos = 1;
    return emit(ent, "debug", 1, 0);
}

/* Top level of the debugfs namespace: entries whose name has no '/'. */
static int32_t list_debug_root(struct ark_vfs_file *d,
                               struct ark_vfs_dirent *ent)
{
    uint32_t idx = (uint32_t)d->pos;
    uint32_t n   = arkrtos_ldrv_debugfs_count();

    while (idx < n) {
        const char *nm = arkrtos_ldrv_debugfs_name(idx);
        int32_t isdir;

        idx++;
        if (nm == NULL) { continue; }
        {
            uint32_t k;

            for (k = 0u; nm[k] != '\0'; k++) {
                if (nm[k] == '/') { break; }
            }
            if (nm[k] == '/') { continue; }   /* lives under a subdirectory */
        }
        isdir = arkrtos_ldrv_debugfs_isdir(idx - 1u);
        if (isdir < 0) { continue; }
        if (emit(ent, nm, isdir, 0) == ARK_VFS_OK) {
            d->pos = (ark_off_t)idx;
            return ARK_VFS_OK;
        }
    }
    d->pos = (ark_off_t)idx;
    return ARK_E_NOENT;
}

/* Has the child component [child, child+clen) already been emitted by an
 * earlier entry below @p key?  Names are stored in creation order, so the
 * first entry with that child is the one the listing must show. */
static int child_seen(const char *key, uint32_t plen, const char *child,
                      uint32_t clen, uint32_t upto)
{
    uint32_t j;

    for (j = 0u; j < upto; j++) {
        const char *nm = arkrtos_ldrv_debugfs_name(j);
        const char *c2;

        if (nm == NULL) { return 0; }
        if ((ark_p_strncmp(nm, key, plen) != 0) || (nm[plen] != '/')) {
            continue;
        }
        c2 = nm + plen + 1u;
        if ((ark_p_strncmp(c2, child, clen) == 0) &&
            ((c2[clen] == '/') || (c2[clen] == '\0'))) {
            return 1;
        }
    }
    return 0;
}

/* Is key/child a directory?  The question is about the full path, so the
 * two halves are joined before asking: "dbg/sub" is a directory whether the
 * table has an entry of that exact name (a registered dir) or only entries
 * below it.  Returns -1 if key/child is longer than a name can be. */
static int dbg_child_is_dir(const char *key, const char *child)
{
    char full[ARK_DEBUGFS_NAME_MAX];
    uint32_t n = 0u;

    while (*key != '\0') {
        if ((n + 1u) >= (uint32_t)sizeof(full)) { return -1; }
        full[n++] = *key++;
    }
    if ((n + 1u) >= (uint32_t)sizeof(full)) { return -1; }
    full[n++] = '/';
    while (*child != '\0') {
        if ((n + 1u) >= (uint32_t)sizeof(full)) { return -1; }
        full[n++] = *child++;
    }
    full[n] = '\0';
    return dbg_is_dir(full);
}

/* A synthesized directory inside debugfs: list the distinct first components
 * that follow @p key in each entry's name. */
static int32_t list_dbg_subdir(struct ark_vfs_file *d,
                               struct ark_vfs_dirent *ent)
{
    const char *key = d->n.key;
    uint32_t plen   = ark_p_strlen(key);
    uint32_t n      = arkrtos_ldrv_debugfs_count();
    uint32_t i;
    uint32_t seen = 0u;
    uint32_t want = (uint32_t)d->pos;

    for (i = 0u; i < n; i++) {
        const char *nm = arkrtos_ldrv_debugfs_name(i);
        const char *child;
        uint32_t clen;
        char buf[ARK_DEBUGFS_NAME_MAX];
        int32_t isdir;
        uint32_t k;

        if (nm == NULL) { break; }
        if ((ark_p_strncmp(nm, key, plen) != 0) || (nm[plen] != '/')) {
            continue;
        }
        child = nm + plen + 1u;
        clen  = comp_len(child);
        if (clen == 0u) { continue; }
        if (child_seen(key, plen, child, clen, i) != 0) { continue; }
        if (seen++ < want) { continue; }
        for (k = 0u; k < clen; k++) { buf[k] = child[k]; }
        buf[clen] = '\0';
        d->pos = (ark_off_t)(seen);
        isdir = dbg_child_is_dir(key, buf);
        if (isdir < 0) { continue; }
        return emit(ent, buf, isdir, 0);
    }
    d->pos = (ark_off_t)seen;
    return ARK_E_NOENT;
}

static int32_t ldrvfs_readdir(struct ark_vfs_file *d, struct ark_vfs_dirent *e)
{
    if ((d == NULL) || (d->is_dir == 0u)) { return ARK_E_NOTDIR; }
    if (e == NULL) { return ARK_E_INVAL; }
    switch (d->n.kind) {
    case LN_ROOT:     return list_root(d, e);
    case LN_DEVICES:  return list_devices(d, e);
    case LN_DEV:      return list_dev_attrs(d, e);
    case LN_KERNEL:   return list_kernel(d, e);
    case LN_DEBUG:    return list_debug_root(d, e);
    case LN_DBGDIR:   return list_dbg_subdir(d, e);
    default:          return ARK_E_NOTDIR;
    }
}

static int32_t ldrvfs_closedir(struct ark_vfs_mnt *mnt, struct ark_vfs_file *d)
{
    (void)mnt;
    if (d != NULL) { d->used = 0u; }
    return ARK_VFS_OK;
}

/* ------------------------------------------------------------------
 * fsdrv table
 * ------------------------------------------------------------------ */

const ark_vfs_fsdrv_t ark_vfs_arkrtos_ldrvfs = {
    "ldrvfs",
    ARK_FS_CAP_READ | ARK_FS_CAP_WRITE | ARK_FS_CAP_DIR | ARK_FS_CAP_STAT,
    ldrvfs_mount,
    ldrvfs_umount,
    ldrvfs_open,
    ldrvfs_close,
    ldrvfs_read,
    ldrvfs_write,
    ldrvfs_seek,
    ldrvfs_stat,
    NULL,               /* unlink: the file set IS the registry        */
    NULL,               /* mkdir:  the tree IS the registry            */
    NULL,               /* rename: a name is the driver's own string   */
    ldrvfs_opendir,
    ldrvfs_readdir,
    ldrvfs_closedir,
    NULL,               /* chmod: the shim keeps the access bits       */
    NULL,               /* chown: no ownership is modelled             */
    NULL,               /* truncate: a rendered attribute has no length */
    NULL,               /* utimes: a registry entry keeps no time      */
    NULL                /* write_at: core falls back to open+lseek+write */
};

#endif  /* ARKRTOS_USE_VFS && ARKRTOS_USE_LDRVFS */

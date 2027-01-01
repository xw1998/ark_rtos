/**
* @file ark_vfs_core.c
* @brief Mount table, path resolution and the fd table.
*
* The core deliberately knows nothing about storage.  It answers three
* questions and hands the rest down:
*
*   - which mount point owns this path?   (longest prefix wins)
*   - is that path allowed to be written? (the mount's ARK_MNT_RO flag;
*     ark_vfs_fsdrv_t.caps is declarative metadata, not a gate)
*   - which open file does this fd name?  (a fixed table, no allocation)
*
* Everything below the fsdrv line sees only a normalised path relative to a
* mount root.  That is what keeps a filesystem driver portable: it never
* learns where it was mounted, and it cannot tell a partition from a whole
* chip.
*/
#include "ark_vfs.h"
#include "ark_vfs_priv.h"

/* ------------------------------------------------------------
 * State.  All of it is static: the library has no heap and no globals that
 * grow.  Footprint = MAX_MOUNTS * sizeof(mnt) + MAX_FDS * sizeof(fd).
 * ------------------------------------------------------------ */

struct ark_vfs_fd_slot {
    uint8_t              used;
    uint8_t              is_dir;
    uint8_t              flags;
    struct ark_vfs_mnt  *mnt;
    struct ark_vfs_file *file;
};

static struct ark_vfs_mnt    g_mounts[ARK_VFS_MAX_MOUNTS];
static uint8_t               g_mount_used[ARK_VFS_MAX_MOUNTS];
static struct ark_vfs_fd_slot g_fds[ARK_VFS_MAX_FDS];

#if ARK_VFS_ENABLE_SOCK_NODES
/* Named socket nodes live here, in the core, not in a filesystem: every
 * mount gets them for free and no fsdrv has to learn a new file type. */
struct ark_vfs_sock_node {
    uint8_t              used;
    struct ark_vfs_mnt  *mnt;
    char                 path[ARK_VFS_PATH_MAX];
    uint32_t             mode;
    uint32_t             uid;
    uint32_t             gid;
    uint32_t             mtime;
};
static struct ark_vfs_sock_node g_socks[ARK_VFS_MAX_SOCKS];
static uint8_t               g_dir_sock_idx[ARK_VFS_MAX_FDS];
#endif

#if ARK_VFS_ENABLE_SPECIAL_NODES
/* T141: special nodes kept by the core: FIFOs, device nodes (char/block),
 * symbolic links and hard-link aliases, plus inode pins that keep a file's
 * identity stable once its original name goes away.  Like socket nodes they
 * belong to the core so every filesystem gets them without the fsdrv
 * contract having to learn a new file type. */
enum {
    ARK_SPECIAL_FIFO    = 1,
    ARK_SPECIAL_CHR     = 2,
    ARK_SPECIAL_BLK     = 3,
    ARK_SPECIAL_SYMLINK = 4,
    ARK_SPECIAL_LINK    = 5,    /* hard-link alias: path names target's inode */
    ARK_SPECIAL_PIN     = 6     /* a real file whose inode number is pinned */
};
struct ark_vfs_special_node {
    uint8_t              used;
    uint8_t              kind;
    struct ark_vfs_mnt  *mnt;
    char                 path[ARK_VFS_PATH_MAX];
    char                 target[ARK_VFS_PATH_MAX];  /* symlink text / link target */
    uint32_t             rdev;
    uint32_t             mode;
    uint32_t             uid;
    uint32_t             gid;
    uint32_t             mtime;
    uint64_t             ino;
};
static struct ark_vfs_special_node g_special[ARK_VFS_MAX_SPECIALS];
static uint8_t               g_dir_spec_idx[ARK_VFS_MAX_FDS];
#endif

#if ARK_VFS_ENABLE_SOCK_NODES || ARK_VFS_ENABLE_SPECIAL_NODES
/* Per-open-directory listing state: which directory was opened and how far
 * the core-node walk has got.  Same reasoning as g_dir_mask. */
static char                  g_dir_path[ARK_VFS_MAX_FDS][ARK_VFS_PATH_MAX];
#endif

#if ARK_VFS_MERGE_MOUNTS
/* Per-directory merge state, indexed by fd.  A bitmask of the child mounts
 * (bit i = g_mounts[i]) and the cursor used to walk them.  Kept out of
 * struct ark_vfs_fd_slot on purpose: that layout is pointer-aligned, and two
 * extra bytes inside it would grow every slot by a full word. */
static uint8_t               g_dir_mask[ARK_VFS_MAX_FDS];
static uint8_t               g_dir_idx[ARK_VFS_MAX_FDS];
#endif
static ark_vfs_hooks_t       g_hooks;
static ark_size_t            g_open_count;
static uint8_t               g_inited;

/* ------------------------------------------------------------
 * Locking.  Every public entry point takes the recursive lock if one was
 * handed in, and does nothing if none was.  The inner functions never lock,
 * so the library cannot deadlock against itself when one call is built on
 * top of another (read_all is open + read + close).
 * ------------------------------------------------------------ */

static void *ark_p_enter(void)
{
    if (g_hooks.lock != NULL)
    {
        return g_hooks.lock(g_hooks.user);
    }
    return NULL;
}

static void ark_p_exit(void *token)
{
    if (g_hooks.unlock != NULL)
    {
        g_hooks.unlock(g_hooks.user, token);
    }
}

static void ark_p_warn(const char *msg, const char *detail)
{
    if (g_hooks.log != NULL)
    {
        g_hooks.log(g_hooks.user, "%s%s", msg, (detail != NULL) ? detail : "");
    }
}

/* ------------------------------------------------------------
 * Static tables
 * ------------------------------------------------------------ */

void ark_vfs_init(const ark_vfs_hooks_t *hooks)
{
    int i;

    for (i = 0; i < ARK_VFS_MAX_MOUNTS; i++)
    {
        g_mount_used[i] = 0u;
        g_mounts[i].target[0] = '\0';
        g_mounts[i].fs = NULL;
        g_mounts[i].be = NULL;
        g_mounts[i].flags = 0u;
        g_mounts[i].fs_priv = NULL;
        g_mounts[i].user = NULL;
    }
    for (i = 0; i < ARK_VFS_MAX_FDS; i++)
    {
        g_fds[i].used = 0u;
        g_fds[i].is_dir = 0u;
        g_fds[i].flags = 0u;
        g_fds[i].mnt = NULL;
        g_fds[i].file = NULL;
#if ARK_VFS_MERGE_MOUNTS
        g_dir_mask[i] = 0u;
        g_dir_idx[i] = 0u;
#endif
#if ARK_VFS_ENABLE_SOCK_NODES || ARK_VFS_ENABLE_SPECIAL_NODES
        g_dir_path[i][0] = '\0';
#endif
#if ARK_VFS_ENABLE_SOCK_NODES
        g_dir_sock_idx[i] = 0u;
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
        g_dir_spec_idx[i] = 0u;
#endif
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    for (i = 0; i < ARK_VFS_MAX_SOCKS; i++)
    {
        g_socks[i].used = 0u;
        g_socks[i].mnt = NULL;
        g_socks[i].path[0] = '\0';
        g_socks[i].mode = 0u;
        g_socks[i].uid = 0u;
        g_socks[i].gid = 0u;
        g_socks[i].mtime = 0u;
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    for (i = 0; i < ARK_VFS_MAX_SPECIALS; i++)
    {
        g_special[i].used = 0u;
        g_special[i].kind = 0u;
        g_special[i].mnt = NULL;
        g_special[i].path[0] = '\0';
        g_special[i].target[0] = '\0';
        g_special[i].rdev = 0u;
        g_special[i].mode = 0u;
        g_special[i].uid = 0u;
        g_special[i].gid = 0u;
        g_special[i].mtime = 0u;
        g_special[i].ino = 0u;
    }
#endif
    g_open_count = 0u;

    if (hooks != NULL)
    {
        g_hooks = *hooks;
    }
    else
    {
        ark_p_memset(&g_hooks, 0, (ark_size_t)sizeof(g_hooks));
    }
    g_inited = 1u;
}

int32_t ark_vfs_is_ready(void)
{
    return (g_inited != 0u) ? 1 : 0;
}

void ark_vfs_deinit(void)
{
    int i;

    if (g_inited == 0u)
    {
        return;         /* already down; a second sweep would be a no-op anyway */
    }

    for (i = 0; i < ARK_VFS_MAX_MOUNTS; i++)
    {
        if (g_mount_used[i] != 0u)
        {
            (void)ark_vfs_umount(g_mounts[i].target);
        }
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    for (i = 0; i < ARK_VFS_MAX_SOCKS; i++)
    {
        g_socks[i].used = 0u;
        g_socks[i].mnt = NULL;
        g_socks[i].path[0] = '\0';
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    for (i = 0; i < ARK_VFS_MAX_SPECIALS; i++)
    {
        g_special[i].used = 0u;
        g_special[i].kind = 0u;
        g_special[i].mnt = NULL;
        g_special[i].path[0] = '\0';
        g_special[i].target[0] = '\0';
        g_special[i].rdev = 0u;
        g_special[i].mode = 0u;
        g_special[i].uid = 0u;
        g_special[i].gid = 0u;
        g_special[i].mtime = 0u;
        g_special[i].ino = 0u;
    }
#endif
    ark_p_memset(&g_hooks, 0, (ark_size_t)sizeof(g_hooks));
    g_inited = 0u;
}

/* ------------------------------------------------------------
 * Path normalisation
 *
 * Written as an explicit segment walk rather than a string rewrite, because
 * ".." has to be applied against what came before it: the only correct way
 * to normalise "/a/b/../c" is to forget "b" first.
 * ------------------------------------------------------------ */

static int32_t ark_p_normalize_impl(const char *path, char *out,
                                    ark_size_t out_size, int clamp)
{
    ark_size_t seg[ARK_VFS_PATH_MAX / 2u + 2u];   /* start offset per level */
    ark_size_t o = 1u;
    ark_size_t depth = 0u;
    ark_size_t i = 0u;

    if ((path == NULL) || (out == NULL) || (out_size < 2u))
    {
        return ARK_E_INVAL;
    }
    if (path[0] == '\0')
    {
        return ARK_E_INVAL;
    }

    out[0] = '/';
    out[1] = '\0';

    while (path[i] == '/')
    {
        i++;
    }

    while (path[i] != '\0')
    {
        ark_size_t start = i;
        ark_size_t len;

        while ((path[i] != '\0') && (path[i] != '/'))
        {
            i++;
        }
        len = i - start;

        if ((len == 1u) && (path[start] == '.'))
        {
            /* "current directory": nothing to do, but it is a real segment */
        }
        else if ((len == 2u) && (path[start] == '.') && (path[start + 1u] == '.'))
        {
            if (depth == 0u)
            {
                if (clamp != 0)
                {
                    /* Symlink targets such as "../x" resolve against the
                     * root: ".." at the root is the root (Linux behaviour),
                     * not an escape. */
                }
                else
                {
                    /* Walking above the root is a caller bug: report it instead
                     * of quietly turning "../../etc" into "/etc". */
                    out[0] = '\0';
                    return ARK_E_LOOP;
                }
            }
            else
            {
                depth--;
                o = seg[depth];
                out[o] = '\0';
            }
        }
        else if (len > 0u)
        {
            ark_size_t need;

            if (len >= ARK_VFS_NAME_MAX)
            {
                out[0] = '\0';
                return ARK_E_NAMETOOLONG;
            }
            need = ((o > 1u) ? 1u : 0u) + len + 1u;
            if ((o + need) > out_size)
            {
                out[0] = '\0';
                return ARK_E_NAMETOOLONG;
            }
            seg[depth] = o;
            if (o > 1u)
            {
                out[o] = '/';
                o++;
            }
            depth++;
            ark_p_memcpy(&out[o], &path[start], len);
            o += len;
            out[o] = '\0';
        }
        else
        {
            /* empty segment: "//" or a trailing '/', already collapsed */
        }

        while (path[i] == '/')
        {
            i++;
        }
    }

    return ARK_VFS_OK;
}

int32_t ark_vfs_normalize(const char *path, char *out, ark_size_t out_size)
{
    return ark_p_normalize_impl(path, out, out_size, 0);
}

/* ------------------------------------------------------------
 * Mount table
 * ------------------------------------------------------------ */

static struct ark_vfs_mnt *ark_p_mount_at(const char *norm_target)
{
    int i;

    for (i = 0; i < ARK_VFS_MAX_MOUNTS; i++)
    {
        if ((g_mount_used[i] != 0u) &&
            (ark_p_strcmp(g_mounts[i].target, norm_target) == 0))
        {
            return &g_mounts[i];
        }
    }
    return NULL;
}

/* Longest prefix match with a component boundary check, so "/mnt/n" does
 * not match the mount point "/mnt/nor".
 *
 * The boundary test has to treat "/" as an empty prefix: its own trailing
 * separator is the boundary, and every normalised path already starts with
 * that character.  Comparing "/" literally instead would make the root
 * mount match nothing but the root itself. */
static struct ark_vfs_mnt *ark_p_mount_for(const char *norm, ark_size_t *out_tlen)
{
    struct ark_vfs_mnt *best = NULL;
    ark_size_t best_len = 0u;
    int i;

    for (i = 0; i < ARK_VFS_MAX_MOUNTS; i++)
    {
        ark_size_t tlen;
        ark_size_t plen;

        if (g_mount_used[i] == 0u)
        {
            continue;
        }
        tlen = ark_p_strlen(g_mounts[i].target);
        plen = (tlen > 1u) ? tlen : 0u;
        if (ark_p_strncmp(norm, g_mounts[i].target, plen) != 0)
        {
            continue;
        }
        if ((norm[plen] != '\0') && (norm[plen] != '/'))
        {
            continue;
        }
        if (tlen >= best_len)
        {
            best = &g_mounts[i];
            best_len = tlen;
        }
    }
    if (out_tlen != NULL)
    {
        *out_tlen = best_len;
    }
    return best;
}

/* ------------------------------------------------------------
 * Core-kept special nodes (T141)
 * ------------------------------------------------------------ */

/* Path identity: the same 64-bit FNV-1a hash the Linux ABI's lx_ino_of()
 * computes, so a path that never grew a core node reports the same st_ino it
 * always did, and a core node reports the hash of its canonical path. */
static uint64_t ark_p_hash_path(const char *path)
{
    uint64_t h = 1469598103934665603ull;
    uint32_t i;

    for (i = 0u; path[i] != '\0'; i++)
    {
        h ^= (uint64_t)(uint8_t)path[i];
        h *= 1099511628211ull;
    }
    return (h == 0u) ? 1u : h;
}

#if ARK_VFS_ENABLE_SPECIAL_NODES
static int32_t ark_p_spec_find(const char *norm)
{
    int i;

    for (i = 0; i < ARK_VFS_MAX_SPECIALS; i++)
    {
        if ((g_special[i].used != 0u) &&
            (ark_p_strcmp(g_special[i].path, norm) == 0))
        {
            return i;
        }
    }
    return -1;
}

static void ark_p_spec_clear(struct ark_vfs_special_node *n)
{
    n->used = 0u;
    n->kind = 0u;
    n->mnt = NULL;
    n->path[0] = '\0';
    n->target[0] = '\0';
    n->rdev = 0u;
    n->mode = 0u;
    n->uid = 0u;
    n->gid = 0u;
    n->mtime = 0u;
    n->ino = 0u;
}

static int32_t ark_p_spec_alloc(void)
{
    int i;

    for (i = 0; i < ARK_VFS_MAX_SPECIALS; i++)
    {
        if (g_special[i].used == 0u)
        {
            ark_p_spec_clear(&g_special[i]);
            g_special[i].used = 1u;
            return i;
        }
    }
    return ARK_E_FULL;
}

static int32_t ark_p_link_first(const char *canon)
{
    int i;

    for (i = 0; i < ARK_VFS_MAX_SPECIALS; i++)
    {
        if ((g_special[i].used != 0u) &&
            (g_special[i].kind == ARK_SPECIAL_LINK) &&
            (ark_p_strcmp(g_special[i].target, canon) == 0))
        {
            return i;
        }
    }
    return -1;
}

static uint32_t ark_p_link_count(const char *canon)
{
    uint32_t n = 0u;
    int i;

    for (i = 0; i < ARK_VFS_MAX_SPECIALS; i++)
    {
        if ((g_special[i].used != 0u) &&
            (g_special[i].kind == ARK_SPECIAL_LINK) &&
            (ark_p_strcmp(g_special[i].target, canon) == 0))
        {
            n++;
        }
    }
    return n;
}

static void ark_p_links_retarget(const char *old_norm, const char *new_norm)
{
    int i;

    for (i = 0; i < ARK_VFS_MAX_SPECIALS; i++)
    {
        if ((g_special[i].used != 0u) &&
            (g_special[i].kind == ARK_SPECIAL_LINK) &&
            (ark_p_strcmp(g_special[i].target, old_norm) == 0))
        {
            (void)ark_p_strcpy(g_special[i].target,
                               (ark_size_t)sizeof(g_special[i].target), new_norm);
        }
    }
}

static uint32_t ark_p_spec_nlink(const struct ark_vfs_special_node *n)
{
    uint32_t count = 0u;
    int i;

    for (i = 0; i < ARK_VFS_MAX_SPECIALS; i++)
    {
        if ((g_special[i].used != 0u) &&
            (g_special[i].kind == n->kind) &&
            (g_special[i].ino == n->ino))
        {
            count++;
        }
    }
    return (count == 0u) ? 1u : count;
}

static void ark_p_spec_fill_stat(const struct ark_vfs_special_node *n,
                                 struct ark_vfs_stat *st)
{
    ark_p_memset(st, 0, (ark_size_t)sizeof(*st));
    st->mode = n->mode;
    st->size = (n->kind == ARK_SPECIAL_SYMLINK)
               ? (ark_off_t)ark_p_strlen(n->target) : 0;
    st->mtime = n->mtime;
    st->uid = n->uid;
    st->gid = n->gid;
    st->ino = n->ino;
    st->rdev = n->rdev;
    st->nlink = ark_p_spec_nlink(n);
}

/* Rewrite a normalised path until no core-kept symbolic link or hard-link
 * alias sits in it.  follow_final == 0 stops at a final symlink or alias so
 * the caller can act on the directory entry itself (lstat, readlink, unlink,
 * rename); otherwise the final component is followed like any other. */
static int32_t ark_p_expand_links(const char *in, char *out, ark_size_t cap,
                                  int follow_final)
{
    char cur[ARK_VFS_PATH_MAX];
    char next[ARK_VFS_PATH_MAX];
    int depth;

    if (ark_p_strcpy(cur, (ark_size_t)sizeof(cur), in) < 0)
    {
        return ARK_E_NAMETOOLONG;
    }
    for (depth = 0; depth <= ARK_VFS_MAX_SYMLINK_DEPTH; depth++)
    {
        int best = -1;
        ark_size_t best_len = 0u;
        ark_size_t i;

        for (i = 0u; i < (ark_size_t)ARK_VFS_MAX_SPECIALS; i++)
        {
            struct ark_vfs_special_node *n = &g_special[i];
            ark_size_t pl;

            if (n->used == 0u)
            {
                continue;
            }
            if ((n->kind != ARK_SPECIAL_SYMLINK) && (n->kind != ARK_SPECIAL_LINK))
            {
                continue;
            }
            pl = ark_p_strlen(n->path);
            if (ark_p_strncmp(cur, n->path, pl) != 0)
            {
                continue;
            }
            if ((cur[pl] != '\0') && (cur[pl] != '/'))
            {
                continue;
            }
            if ((best < 0) || (pl < best_len))
            {
                best = (int)i;
                best_len = pl;
            }
        }
        if (best < 0)
        {
            if (ark_p_strcpy(out, cap, cur) < 0)
            {
                return ARK_E_NAMETOOLONG;
            }
            return ARK_VFS_OK;
        }
        {
            struct ark_vfs_special_node *n = &g_special[best];
            int is_final = (cur[best_len] == '\0') ? 1 : 0;
            const char *target;
            const char *rest;
            ark_size_t nlen;
            ark_size_t plen;
            ark_size_t tlen;
            ark_size_t rlen;
            ark_size_t o = 0u;
            int32_t r;

            if ((is_final != 0) && (follow_final == 0))
            {
                if (ark_p_strcpy(out, cap, cur) < 0)
                {
                    return ARK_E_NAMETOOLONG;
                }
                return ARK_VFS_OK;
            }
            target = n->target;
            rest = &cur[best_len];
            /* Parent directory of the node path: the text up to (not
             * including) the last '/'.  Root-level nodes get plen == 0. */
            nlen = best_len;
            while ((nlen > 0u) && (n->path[nlen - 1u] != '/'))
            {
                nlen--;
            }
            plen = (nlen > 1u) ? (nlen - 1u) : 0u;
            tlen = ark_p_strlen(target);
            rlen = ark_p_strlen(rest);
            if (target[0] == '/')
            {
                if ((tlen + rlen + 1u) > (ark_size_t)sizeof(next))
                {
                    return ARK_E_NAMETOOLONG;
                }
                ark_p_memcpy(next, target, tlen);
                o = tlen;
            }
            else
            {
                if ((plen + 1u + tlen + rlen + 1u) > (ark_size_t)sizeof(next))
                {
                    return ARK_E_NAMETOOLONG;
                }
                if (plen > 0u)
                {
                    ark_p_memcpy(next, n->path, plen);
                    o = plen;
                }
                next[o] = '/';
                o++;
                ark_p_memcpy(&next[o], target, tlen);
                o += tlen;
            }
            if (rlen > 0u)
            {
                ark_p_memcpy(&next[o], rest, rlen);
                o += rlen;
            }
            next[o] = '\0';
            r = ark_p_normalize_impl(next, cur, (ark_size_t)sizeof(cur), 1);
            if (r != ARK_VFS_OK)
            {
                return r;
            }
        }
    }
    return ARK_E_LOOP;
}

/* The real file at norm is being removed, but hard-link aliases still name
 * its inode: move the file to the first alias, turn that alias into a PIN
 * carrying the old inode number, and retarget the other aliases. */
static int32_t ark_p_detach_links(struct ark_vfs_mnt *mnt, const char *rel,
                                  const char *norm, int32_t pi)
{
    int32_t li = ark_p_link_first(norm);
    char alias[ARK_VFS_PATH_MAX];
    char alias_rel[ARK_VFS_PATH_MAX];
    ark_size_t tlen = 0u;
    const char *p;
    uint64_t ino = (pi >= 0) ? g_special[pi].ino : ark_p_hash_path(norm);
    int32_t r;
    int i;

    if (li < 0)
    {
        return ARK_E_NOENT;
    }
    (void)ark_p_strcpy(alias, (ark_size_t)sizeof(alias), g_special[li].path);
    if (ark_p_mount_for(alias, &tlen) != mnt)
    {
        return ARK_E_NOSYS;     /* aliases never cross a mount boundary */
    }
    p = &alias[tlen];
    while (*p == '/')
    {
        p++;
    }
    if (ark_p_strcpy(alias_rel, (ark_size_t)sizeof(alias_rel), p) < 0)
    {
        return ARK_E_NAMETOOLONG;
    }
    if (mnt->fs->rename == NULL)
    {
        return ARK_E_NOSYS;
    }
    r = mnt->fs->rename(mnt, rel, alias_rel);
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    if (pi >= 0)
    {
        ark_p_spec_clear(&g_special[pi]);
    }
    /* The alias node becomes the pin at the file's new home. */
    g_special[li].kind = ARK_SPECIAL_PIN;
    g_special[li].ino = ino;
    g_special[li].target[0] = '\0';
    g_special[li].mode = 0u;
    g_special[li].rdev = 0u;
    g_special[li].mtime = 0u;
    for (i = 0; i < ARK_VFS_MAX_SPECIALS; i++)
    {
        if ((i != li) && (g_special[i].used != 0u) &&
            (g_special[i].kind == ARK_SPECIAL_LINK) &&
            (ark_p_strcmp(g_special[i].target, norm) == 0))
        {
            (void)ark_p_strcpy(g_special[i].target,
                               (ark_size_t)sizeof(g_special[i].target), alias);
        }
    }
    return ARK_VFS_OK;
}
#endif /* ARK_VFS_ENABLE_SPECIAL_NODES */

static int32_t ark_p_resolve_ex(const char *path, struct ark_vfs_mnt **out_mnt,
                                char *rel, char *norm_out, int follow_final)
{
    char norm[ARK_VFS_PATH_MAX];
    ark_size_t tlen = 0u;
    struct ark_vfs_mnt *mnt;
    int32_t r;

    r = ark_vfs_normalize(path, norm, (ark_size_t)sizeof(norm));
    if (r != ARK_VFS_OK)
    {
        return r;
    }
#if ARK_VFS_ENABLE_SPECIAL_NODES
    {
        char ex[ARK_VFS_PATH_MAX];

        r = ark_p_expand_links(norm, ex, (ark_size_t)sizeof(ex), follow_final);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if (ark_p_strcpy(norm, (ark_size_t)sizeof(norm), ex) < 0)
        {
            return ARK_E_NAMETOOLONG;
        }
    }
#else
    (void)follow_final;
#endif

    mnt = ark_p_mount_for(norm, &tlen);
    if (mnt == NULL)
    {
        return ARK_E_NOENT;
    }

    if (rel != NULL)
    {
        const char *p = &norm[tlen];

        while (*p == '/')
        {
            p++;
        }
        if (ark_p_strcpy(rel, ARK_VFS_PATH_MAX, p) < 0)
        {
            return ARK_E_NAMETOOLONG;
        }
    }
    if (norm_out != NULL)
    {
        if (ark_p_strcpy(norm_out, ARK_VFS_PATH_MAX, norm) < 0)
        {
            return ARK_E_NAMETOOLONG;
        }
    }

    if (out_mnt != NULL)
    {
        *out_mnt = mnt;
    }
    return ARK_VFS_OK;
}

int32_t ark_vfs_resolve(const char *path, struct ark_vfs_mnt **out_mnt, char *rel)
{
    return ark_p_resolve_ex(path, out_mnt, rel, NULL, 1);
}

/* Entry-level resolve that still follows a final hard-link alias: hard links
 * name the same inode, so every operation except unlinking or renaming the
 * entry itself applies to the canonical file. */
static int32_t ark_p_resolve_inode(const char *path, struct ark_vfs_mnt **out_mnt,
                                   char *rel, char *norm_out, int follow_final)
{
    int32_t r = ark_p_resolve_ex(path, out_mnt, rel, norm_out, follow_final);

#if ARK_VFS_ENABLE_SPECIAL_NODES
    if (r == ARK_VFS_OK)
    {
        int32_t si = ark_p_spec_find(norm_out);

        if ((si >= 0) && (g_special[si].kind == ARK_SPECIAL_LINK))
        {
            r = ark_p_resolve_ex(path, out_mnt, rel, norm_out, 1);
        }
    }
#endif
    return r;
}

int32_t ark_vfs_mount(const char *source, const char *target,
                      const ark_vfs_fsdrv_t *fs, ark_vfs_backend_t *be,
                      uint32_t flags, void *user)
{
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    int32_t r;
    int i;
    void *token;

    (void)source;   /* kept by the caller for listing; the core does not read it */

    if ((target == NULL) || (fs == NULL))
    {
        return ARK_E_INVAL;
    }
    r = ark_vfs_normalize(target, norm, (ark_size_t)sizeof(norm));
    if (r != ARK_VFS_OK)
    {
        return r;
    }

    token = ark_p_enter();

    if (ark_p_mount_at(norm) != NULL)
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
    for (i = 0; i < ARK_VFS_MAX_MOUNTS; i++)
    {
        if (g_mount_used[i] == 0u)
        {
            mnt = &g_mounts[i];
            break;
        }
    }
    if (mnt == NULL)
    {
        ark_p_exit(token);
        return ARK_E_FULL;
    }

    (void)ark_p_strcpy(mnt->target, ARK_VFS_PATH_MAX, norm);
    mnt->fs = fs;
    mnt->be = be;
    mnt->flags = (uint8_t)flags;
    mnt->fs_priv = NULL;
    mnt->user = user;
    g_mount_used[i] = 1u;

    /* Bring up storage first, then the filesystem that sits on it.  A
     * failure at either step leaves no trace: the slot goes back to free,
     * so a failed mount cannot be mistaken for a successful one. */
    if ((be != NULL) && (be->open != NULL))
    {
        if (be->open(be) != 0)
        {
            g_mount_used[i] = 0u;
            ark_p_exit(token);
            return ARK_E_IO;
        }
    }
    if ((fs->mount != NULL) && (fs->mount(mnt) != ARK_VFS_OK))
    {
        if ((be != NULL) && (be->close != NULL))
        {
            be->close(be);
        }
        g_mount_used[i] = 0u;
        mnt->fs = NULL;
        mnt->be = NULL;
        ark_p_exit(token);
        return ARK_E_IO;
    }

    ark_p_exit(token);
    return ARK_VFS_OK;
}

int32_t ark_vfs_umount(const char *target)
{
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt;
    int32_t r;
    int i;
    void *token;

    if (target == NULL)
    {
        return ARK_E_INVAL;
    }
    r = ark_vfs_normalize(target, norm, (ark_size_t)sizeof(norm));
    if (r != ARK_VFS_OK)
    {
        return r;
    }

    token = ark_p_enter();
    mnt = ark_p_mount_at(norm);
    if (mnt == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOENT;
    }

    /* Anything still open under this mount would be left pointing at a
     * filesystem that no longer exists.  Refuse instead. */
    for (i = 0; i < ARK_VFS_MAX_FDS; i++)
    {
        if ((g_fds[i].used != 0u) && (g_fds[i].mnt == mnt))
        {
            ark_p_exit(token);
            ark_p_warn("ark_vfs: refusing to unmount ", mnt->target);
            return ARK_E_BUSY;
        }
    }

    if ((mnt->fs != NULL) && (mnt->fs->umount != NULL))
    {
        (void)mnt->fs->umount(mnt);
    }
    if ((mnt->be != NULL) && (mnt->be->close != NULL))
    {
        mnt->be->close(mnt->be);
    }

#if ARK_VFS_ENABLE_SOCK_NODES
    for (i = 0; i < ARK_VFS_MAX_SOCKS; i++)
    {
        if ((g_socks[i].used != 0u) && (g_socks[i].mnt == mnt))
        {
            g_socks[i].used = 0u;
            g_socks[i].mnt = NULL;
            g_socks[i].path[0] = '\0';
        }
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    for (i = 0; i < ARK_VFS_MAX_SPECIALS; i++)
    {
        if ((g_special[i].used != 0u) && (g_special[i].mnt == mnt))
        {
            ark_p_spec_clear(&g_special[i]);
        }
    }
#endif
    for (i = 0; i < ARK_VFS_MAX_MOUNTS; i++)
    {
        if (&g_mounts[i] == mnt)
        {
            g_mount_used[i] = 0u;
            break;
        }
    }
    mnt->target[0] = '\0';
    mnt->fs = NULL;
    mnt->be = NULL;
    mnt->fs_priv = NULL;
    mnt->user = NULL;

    ark_p_exit(token);
    return ARK_VFS_OK;
}

struct ark_vfs_mnt *ark_vfs_find_mount(const char *target)
{
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt;
    void *token;

    if (target == NULL)
    {
        return NULL;
    }
    if (ark_vfs_normalize(target, norm, (ark_size_t)sizeof(norm)) != ARK_VFS_OK)
    {
        return NULL;
    }
    token = ark_p_enter();
    mnt = ark_p_mount_at(norm);
    ark_p_exit(token);
    return mnt;
}

struct ark_vfs_mnt *ark_vfs_next_mount(struct ark_vfs_mnt *prev)
{
    int start = 0;
    int i;

    if (prev != NULL)
    {
        start = (int)(prev - &g_mounts[0]) + 1;
        if (start < 0)
        {
            start = 0;
        }
    }
    for (i = start; i < ARK_VFS_MAX_MOUNTS; i++)
    {
        if (g_mount_used[i] != 0u)
        {
            return &g_mounts[i];
        }
    }
    return NULL;
}

#if ARK_VFS_MERGE_MOUNTS
/* ------------------------------------------------------------
 * Mount-point merging.
 *
 * A mount whose target is a direct child of a directory has to appear as an
 * entry of that directory, the way "/dev" shows up in "ls /" on Linux.  The
 * parent filesystem does not know it was mounted over, so the core
 * synthesises the entry here rather than asking the parent for an empty
 * placeholder directory: the parent may be read-only, and a placeholder would
 * outlive an unmount as a stray empty directory.
 * ------------------------------------------------------------ */

/* True when "target" is a direct child of the normalised directory "dir":
 * dir "/" and target "/x", or target == dir + "/x" - always exactly one
 * component deeper, never more. */
static int ark_p_child_of_dir(const char *target, const char *dir)
{
    ark_size_t dlen = ark_p_strlen(dir);
    const char *rest;

    if (dlen == 0u)
    {
        return 0;
    }
    if ((dlen == 1u) && (dir[0] == '/'))
    {
        if (target[0] != '/')
        {
            return 0;
        }
        rest = target + 1;
    }
    else
    {
        if (ark_p_strncmp(target, dir, dlen) != 0)
        {
            return 0;
        }
        if (target[dlen] != '/')
        {
            return 0;
        }
        rest = target + dlen + 1;
    }
    if (*rest == '\0')
    {
        return 0;
    }
    while (*rest != '\0')
    {
        if (*rest == '/')
        {
            return 0;       /* deeper than one component */
        }
        rest++;
    }
    return 1;
}

/* Last component of a normalised target: "/dev" -> "dev", "/a/b" -> "b".
 * The root mount "/" yields an empty name and is never anybody's child. */
static const char *ark_p_mount_base(const char *target)
{
    const char *p = target;
    const char *last = target;

    while (*p != '\0')
    {
        if (*p == '/')
        {
            last = p;
        }
        p++;
    }
    return last + 1;
}

/* Bitmask of the mounts whose target is a direct child of "dir". */
static uint8_t ark_p_dir_mask(const char *dir)
{
    uint8_t mask = 0u;
    int i;

    for (i = 0; i < ARK_VFS_MAX_MOUNTS; i++)
    {
        if ((g_mount_used[i] != 0u) &&
            (ark_p_child_of_dir(g_mounts[i].target, dir) != 0))
        {
            mask |= (uint8_t)(1u << i);
        }
    }
    return mask;
}

/* True when a name read from the parent filesystem is shadowed by a child
 * mount of the same name.  The mount wins, as it does on Linux, so the name
 * is listed once - by the merge phase - not twice. */
static int ark_p_shadowed(const char *name, uint8_t mask)
{
    int i;

    for (i = 0; i < ARK_VFS_MAX_MOUNTS; i++)
    {
        if ((mask & (uint8_t)(1u << i)) == 0u)
        {
            continue;
        }
        if (ark_p_strcmp(name, ark_p_mount_base(g_mounts[i].target)) == 0)
        {
            return 1;
        }
    }
    return 0;
}
#endif /* ARK_VFS_MERGE_MOUNTS */

#if ARK_VFS_ENABLE_SOCK_NODES || ARK_VFS_ENABLE_SPECIAL_NODES
/* Split a normalised path into its parent directory (also normalised). */
static int32_t ark_p_path_parent(const char *norm, char *parent,
                                 ark_size_t cap)
{
    ark_size_t len = ark_p_strlen(norm);
    ark_size_t cut;

    if ((norm[0] != '/') || (len <= 1u))
    {
        return ARK_E_INVAL;
    }
    cut = len;
    while ((cut > 0u) && (norm[cut - 1u] != '/'))
    {
        cut--;
    }
    if (cut <= 1u)
    {
        if (cap < 2u)
        {
            return ARK_E_NAMETOOLONG;
        }
        parent[0] = '/';
        parent[1] = '\0';
        return ARK_VFS_OK;
    }
    if (cut > cap)
    {
        return ARK_E_NAMETOOLONG;
    }
    ark_p_memcpy(parent, norm, cut - 1u);
    parent[cut - 1u] = '\0';
    return ARK_VFS_OK;
}

static const char *ark_p_path_base(const char *norm)
{
    ark_size_t len = ark_p_strlen(norm);
    ark_size_t i = len;

    while ((i > 0u) && (norm[i - 1u] != '/'))
    {
        i--;
    }
    return norm + i;
}
#endif

#if ARK_VFS_ENABLE_SOCK_NODES
/* ------------------------------------------------------------
 * Named socket node helpers
 * ------------------------------------------------------------ */

static int32_t ark_p_sock_find(const char *norm)
{
    int i;

    for (i = 0; i < ARK_VFS_MAX_SOCKS; i++)
    {
        if ((g_socks[i].used != 0u) &&
            (ark_p_strcmp(g_socks[i].path, norm) == 0))
        {
            return i;
        }
    }
    return -1;
}

static void ark_p_sock_fill_stat(const struct ark_vfs_sock_node *n,
                                 struct ark_vfs_stat *st)
{
    ark_p_memset(st, 0, (ark_size_t)sizeof(*st));
    st->mode = n->mode;
    st->size = 0;
    st->mtime = n->mtime;
    st->uid = n->uid;
    st->gid = n->gid;
    st->ino = 0u;
    st->rdev = 0u;
    st->nlink = 1u;
}
#endif /* ARK_VFS_ENABLE_SOCK_NODES */

#if ARK_VFS_ENABLE_SOCK_NODES || ARK_VFS_ENABLE_SPECIAL_NODES
/* The parent of a node to be created or renamed must exist and be a
 * directory (and cannot itself be a socket or special leaf). */
static int32_t ark_p_parent_ok(const char *parent_norm)
{
    char rel[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *pmnt = NULL;
    struct ark_vfs_stat pst;
    int32_t r;

#if ARK_VFS_ENABLE_SOCK_NODES
    if (ark_p_sock_find(parent_norm) >= 0)
    {
        return ARK_E_NOTDIR;
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    if (ark_p_spec_find(parent_norm) >= 0)
    {
        return ARK_E_NOTDIR;
    }
#endif
    r = ark_p_resolve_ex(parent_norm, &pmnt, rel, NULL, 1);
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    if (rel[0] == '\0')
    {
        return ARK_VFS_OK;      /* the mount root is always a directory */
    }
    if (pmnt->fs->stat == NULL)
    {
        return ARK_E_NOSYS;
    }
    ark_p_memset(&pst, 0, (ark_size_t)sizeof(pst));
    r = pmnt->fs->stat(pmnt, rel, &pst);
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    if ((pst.mode & (uint32_t)ARK_S_IFMT) != (uint32_t)ARK_S_IFDIR)
    {
        return ARK_E_NOTDIR;
    }
    return ARK_VFS_OK;
}
#endif

/* ------------------------------------------------------------
 * fd table
 * ------------------------------------------------------------ */

static int32_t ark_p_fd_alloc(struct ark_vfs_mnt *mnt, struct ark_vfs_file *file,
                              int flags, int is_dir)
{
    int i;

    for (i = 0; i < ARK_VFS_MAX_FDS; i++)
    {
        if (g_fds[i].used == 0u)
        {
            g_fds[i].used = 1u;
            g_fds[i].is_dir = (uint8_t)((is_dir != 0) ? 1u : 0u);
            g_fds[i].flags = (uint8_t)flags;
            g_fds[i].mnt = mnt;
            g_fds[i].file = file;
#if ARK_VFS_MERGE_MOUNTS
            g_dir_mask[i] = 0u;
            g_dir_idx[i] = 0u;
#endif
#if ARK_VFS_ENABLE_SOCK_NODES || ARK_VFS_ENABLE_SPECIAL_NODES
            g_dir_path[i][0] = '\0';
#endif
#if ARK_VFS_ENABLE_SOCK_NODES
            g_dir_sock_idx[i] = 0u;
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
            g_dir_spec_idx[i] = 0u;
#endif
            g_open_count++;
            return i;
        }
    }
    return ARK_E_FULL;
}

static struct ark_vfs_fd_slot *ark_p_fd_get(int fd)
{
    if ((fd < 0) || (fd >= ARK_VFS_MAX_FDS))
    {
        return NULL;
    }
    if (g_fds[fd].used == 0u)
    {
        return NULL;
    }
    return &g_fds[fd];
}

static int ark_p_write_intent(int flags)
{
    if ((flags & ARK_O_ACCMODE) != ARK_O_RDONLY)
    {
        return 1;
    }
    if ((flags & (ARK_O_CREAT | ARK_O_TRUNC)) != 0)
    {
        return 1;
    }
    return 0;
}

int32_t ark_vfs_open(const char *path, int flags)
{
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    struct ark_vfs_file *file = NULL;
    int32_t r;
    int fd;
    int is_dir;
    void *token;

    token = ark_p_enter();
    r = ark_p_resolve_ex(path, &mnt, rel, norm, 1);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    if (ark_p_sock_find(norm) >= 0)
    {
        ark_p_exit(token);
        return ARK_E_NXIO;
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    {
        int32_t si = ark_p_spec_find(norm);

        if ((si >= 0) && (g_special[si].kind != ARK_SPECIAL_PIN))
        {
            ark_p_exit(token);
            return ARK_E_NXIO;
        }
    }
#endif
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        if (ark_p_write_intent(flags) != 0)
        {
            ark_p_exit(token);
            return ARK_E_ROFS;
        }
    }

    is_dir = ((flags & ARK_O_DIRECTORY) != 0) ? 1 : 0;
    if (is_dir != 0)
    {
        if (mnt->fs->opendir == NULL)
        {
            ark_p_exit(token);
            return ARK_E_NOSYS;
        }
        r = mnt->fs->opendir(mnt, rel, &file);
    }
    else
    {
        if (mnt->fs->open == NULL)
        {
            ark_p_exit(token);
            return ARK_E_NOSYS;
        }
        r = mnt->fs->open(mnt, rel, flags, &file);
    }
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }

    fd = ark_p_fd_alloc(mnt, file, flags, is_dir);
    if (fd < 0)
    {
        /* No slot: undo the open so the filesystem does not leak a handle
         * the caller will never be able to close. */
        if (is_dir != 0)
        {
            if (mnt->fs->closedir != NULL)
            {
                (void)mnt->fs->closedir(mnt, file);
            }
        }
        else if (mnt->fs->close != NULL)
        {
            (void)mnt->fs->close(mnt, file);
        }
        ark_p_exit(token);
        return fd;
    }

#if ARK_VFS_MERGE_MOUNTS
    if (is_dir != 0)
    {
        g_dir_mask[fd] = ark_p_dir_mask(norm);
        g_dir_idx[fd] = 0u;
    }
#endif
#if ARK_VFS_ENABLE_SOCK_NODES || ARK_VFS_ENABLE_SPECIAL_NODES
    if (is_dir != 0)
    {
        (void)ark_p_strcpy(g_dir_path[fd], (ark_size_t)sizeof(g_dir_path[fd]), norm);
#if ARK_VFS_ENABLE_SOCK_NODES
        g_dir_sock_idx[fd] = 0u;
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
        g_dir_spec_idx[fd] = 0u;
#endif
    }
#endif

    ark_p_exit(token);
    return fd;
}

int32_t ark_vfs_close(int fd)
{
    struct ark_vfs_fd_slot *slot;
    int32_t r = ARK_VFS_OK;
    void *token;

    token = ark_p_enter();
    slot = ark_p_fd_get(fd);
    if (slot == NULL)
    {
        ark_p_exit(token);
        return ARK_E_BADF;
    }

    if (slot->is_dir != 0u)
    {
        if ((slot->mnt->fs->closedir != NULL) && (slot->file != NULL))
        {
            r = slot->mnt->fs->closedir(slot->mnt, slot->file);
        }
    }
    else
    {
        if ((slot->mnt->fs->close != NULL) && (slot->file != NULL))
        {
            r = slot->mnt->fs->close(slot->mnt, slot->file);
        }
    }

    slot->used = 0u;
    slot->file = NULL;
    slot->mnt = NULL;
    if (g_open_count > 0u)
    {
        g_open_count--;
    }

    ark_p_exit(token);
    return r;
}

ark_ssize_t ark_vfs_read(int fd, void *buf, ark_size_t n)
{
    struct ark_vfs_fd_slot *slot;
    ark_ssize_t r;
    void *token;

    if ((buf == NULL) && (n > 0u))
    {
        return ARK_E_INVAL;
    }
    token = ark_p_enter();
    slot = ark_p_fd_get(fd);
    if (slot == NULL)
    {
        ark_p_exit(token);
        return ARK_E_BADF;
    }
    if (slot->is_dir != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ISDIR;
    }
    if (slot->mnt->fs->read == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    r = slot->mnt->fs->read(slot->file, buf, n);
    ark_p_exit(token);
    return r;
}

ark_ssize_t ark_vfs_write(int fd, const void *buf, ark_size_t n)
{
    struct ark_vfs_fd_slot *slot;
    ark_ssize_t r;
    void *token;

    if ((buf == NULL) && (n > 0u))
    {
        return ARK_E_INVAL;
    }
    token = ark_p_enter();
    slot = ark_p_fd_get(fd);
    if (slot == NULL)
    {
        ark_p_exit(token);
        return ARK_E_BADF;
    }
    if ((slot->flags & ARK_O_ACCMODE) == ARK_O_RDONLY)
    {
        ark_p_exit(token);
        return ARK_E_BADF;      /* opened read-only */
    }
    if ((slot->mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (slot->mnt->fs->write == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    r = slot->mnt->fs->write(slot->file, buf, n);
    ark_p_exit(token);
    return r;
}

int32_t ark_vfs_lseek(int fd, ark_off_t off, int whence)
{
    struct ark_vfs_fd_slot *slot;
    int32_t r;
    void *token;

    token = ark_p_enter();
    slot = ark_p_fd_get(fd);
    if (slot == NULL)
    {
        ark_p_exit(token);
        return ARK_E_BADF;
    }
    if (slot->mnt->fs->seek == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    r = slot->mnt->fs->seek(slot->file, off, whence);
    ark_p_exit(token);
    return r;
}

/* ------------------------------------------------------------
 * Path operations
 * ------------------------------------------------------------ */

static int32_t ark_p_stat_common(const char *path, struct ark_vfs_stat *st,
                                 int follow)
{
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    int32_t r;
    void *token;
#if ARK_VFS_ENABLE_SPECIAL_NODES
    int32_t pin = -1;
#endif

    if (st == NULL)
    {
        return ARK_E_INVAL;
    }
    token = ark_p_enter();
    r = ark_p_resolve_inode(path, &mnt, rel, norm, follow);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    {
        int32_t si = ark_p_sock_find(norm);

        if (si >= 0)
        {
            ark_p_sock_fill_stat(&g_socks[si], st);
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    {
        int32_t si = ark_p_spec_find(norm);

        if (si >= 0)
        {
            if (g_special[si].kind == ARK_SPECIAL_PIN)
            {
                pin = si;       /* a real file: its fs entry supplies the rest */
            }
            else
            {
                ark_p_spec_fill_stat(&g_special[si], st);
                ark_p_exit(token);
                return ARK_VFS_OK;
            }
        }
    }
#endif
    if (rel[0] == '\0')
    {
        /* The mount root always exists and is always a directory, even if
         * the filesystem has no stat callback to say so. */
        ark_p_memset(st, 0, (ark_size_t)sizeof(*st));
        st->mode = (uint32_t)(ARK_S_IFDIR | ARK_S_DEFAULT_DIR);
        st->size = 0;
        st->mtime = 0u;
        st->uid = 0u;
        st->gid = 0u;
        st->ino = ark_p_hash_path(norm);
        st->rdev = 0u;
        st->nlink = 2u;
        ark_p_exit(token);
        return ARK_VFS_OK;
    }
    if (mnt->fs->stat == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    ark_p_memset(st, 0, (ark_size_t)sizeof(*st));
    r = mnt->fs->stat(mnt, rel, st);
    if (r == ARK_VFS_OK)
    {
        uint32_t type = st->mode & (uint32_t)ARK_S_IFMT;

        st->rdev = 0u;
#if ARK_VFS_ENABLE_SPECIAL_NODES
        if (pin >= 0)
        {
            st->ino = g_special[pin].ino;
            st->nlink = 1u + ark_p_link_count(norm);
        }
        else
        {
            st->ino = ark_p_hash_path(norm);
            st->nlink = ((type == (uint32_t)ARK_S_IFDIR) ? 2u : 1u) +
                        ark_p_link_count(norm);
        }
#else
        st->ino = ark_p_hash_path(norm);
        st->nlink = (type == (uint32_t)ARK_S_IFDIR) ? 2u : 1u;
#endif
    }
    ark_p_exit(token);
    return r;
}

int32_t ark_vfs_stat(const char *path, struct ark_vfs_stat *st)
{
    return ark_p_stat_common(path, st, 1);
}

int32_t ark_vfs_lstat(const char *path, struct ark_vfs_stat *st)
{
    return ark_p_stat_common(path, st, 0);
}

int32_t ark_vfs_mkdir(const char *path)
{
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    int32_t r;
    void *token;

    token = ark_p_enter();
    r = ark_p_resolve_ex(path, &mnt, rel, norm, 0);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_EXIST;     /* the mount root is already a directory */
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    if (ark_p_sock_find(norm) >= 0)
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    if (ark_p_spec_find(norm) >= 0)
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
#endif
    if (mnt->fs->mkdir == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    r = mnt->fs->mkdir(mnt, rel);
    ark_p_exit(token);
    return r;
}

int32_t ark_vfs_unlink(const char *path)
{
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    int32_t r;
    void *token;

    token = ark_p_enter();
    r = ark_p_resolve_ex(path, &mnt, rel, norm, 0);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_INVAL;     /* cannot remove a mount point this way */
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    {
        int32_t si = ark_p_sock_find(norm);

        if (si >= 0)
        {
            g_socks[si].used = 0u;
            g_socks[si].mnt = NULL;
            g_socks[si].path[0] = '\0';
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    {
        int32_t si = ark_p_spec_find(norm);

        if (si >= 0)
        {
            if (g_special[si].kind == ARK_SPECIAL_PIN)
            {
                /* The real file lives here under a pinned inode.  If hard
                 * links still name it, hand the file over to the first one
                 * instead of destroying their inode. */
                if (ark_p_link_first(norm) >= 0)
                {
                    r = ark_p_detach_links(mnt, rel, norm, si);
                    ark_p_exit(token);
                    return r;
                }
                if (mnt->fs->unlink == NULL)
                {
                    ark_p_exit(token);
                    return ARK_E_NOSYS;
                }
                r = mnt->fs->unlink(mnt, rel);
                if (r == ARK_VFS_OK)
                {
                    ark_p_spec_clear(&g_special[si]);
                }
                ark_p_exit(token);
                return r;
            }
            /* A symbolic link, FIFO, device node or hard-link alias lives
             * only in the core table: dropping the entry is the unlink. */
            ark_p_spec_clear(&g_special[si]);
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
        if (ark_p_link_first(norm) >= 0)
        {
            r = ark_p_detach_links(mnt, rel, norm, -1);
            ark_p_exit(token);
            return r;
        }
    }
#endif
    if (mnt->fs->unlink == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    r = mnt->fs->unlink(mnt, rel);
    ark_p_exit(token);
    return r;
}

int32_t ark_vfs_rmdir(const char *path)
{
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    struct ark_vfs_stat st;
    int32_t r;
    void *token;

    token = ark_p_enter();
    r = ark_p_resolve_ex(path, &mnt, rel, norm, 0);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_INVAL;     /* cannot remove a mount point this way */
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    if (ark_p_sock_find(norm) >= 0)
    {
        ark_p_exit(token);
        return ARK_E_NOTDIR;
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    if (ark_p_spec_find(norm) >= 0)
    {
        ark_p_exit(token);
        return ARK_E_NOTDIR;
    }
#endif
    if (mnt->fs->stat == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    /* POSIX rmdir removes a directory and nothing else.  The filesystem
     * unlink already refuses a non-empty directory, but it would happily
     * take a plain file; removing a file here would be exactly the
     * plausible-but-wrong answer this tree is meant to avoid.  So ask what
     * the entry is first. */
    ark_p_memset(&st, 0, (ark_size_t)sizeof(st));
    r = mnt->fs->stat(mnt, rel, &st);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if ((st.mode & (uint32_t)ARK_S_IFMT) != (uint32_t)ARK_S_IFDIR)
    {
        ark_p_exit(token);
        return ARK_E_NOTDIR;
    }
    if (mnt->fs->unlink == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    r = mnt->fs->unlink(mnt, rel);
    ark_p_exit(token);
    return r;
}

int32_t ark_vfs_rename(const char *old_path, const char *new_path)
{
    char old_rel[ARK_VFS_PATH_MAX];
    char new_rel[ARK_VFS_PATH_MAX];
    char old_norm[ARK_VFS_PATH_MAX];
    char new_norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *old_mnt = NULL;
    struct ark_vfs_mnt *new_mnt = NULL;
    int32_t r;
    void *token;

    token = ark_p_enter();
    r = ark_p_resolve_ex(old_path, &old_mnt, old_rel, old_norm, 0);
    if (r == ARK_VFS_OK)
    {
        r = ark_p_resolve_ex(new_path, &new_mnt, new_rel, new_norm, 0);
    }
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if (old_mnt != new_mnt)
    {
        /* A cross-mount rename would be a copy in disguise; say so rather
         * than pretending to have moved something. */
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    if ((old_mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if ((old_rel[0] == '\0') || (new_rel[0] == '\0'))
    {
        ark_p_exit(token);
        return ARK_E_INVAL;
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    {
        int32_t oi = ark_p_sock_find(old_norm);
        int32_t ni = ark_p_sock_find(new_norm);

        if ((ni >= 0) && (oi < 0))
        {
            ark_p_exit(token);
            return ARK_E_EXIST;
        }
        if (oi >= 0)
        {
            char parent[ARK_VFS_PATH_MAX];
            struct ark_vfs_stat nst;

            if (ni >= 0)
            {
                ark_p_exit(token);
                return ARK_E_EXIST;
            }
#if ARK_VFS_ENABLE_SPECIAL_NODES
            if (ark_p_spec_find(new_norm) >= 0)
            {
                ark_p_exit(token);
                return ARK_E_EXIST;
            }
#endif
            if (old_mnt->fs->stat != NULL)
            {
                ark_p_memset(&nst, 0, (ark_size_t)sizeof(nst));
                if (old_mnt->fs->stat(old_mnt, new_rel, &nst) == ARK_VFS_OK)
                {
                    ark_p_exit(token);
                    return ARK_E_EXIST;
                }
            }
            r = ark_p_path_parent(new_norm, parent, (ark_size_t)sizeof(parent));
            if (r == ARK_VFS_OK)
            {
                r = ark_p_parent_ok(parent);
            }
            if (r != ARK_VFS_OK)
            {
                ark_p_exit(token);
                return r;
            }
            r = ark_p_strcpy(g_socks[oi].path,
                             (ark_size_t)sizeof(g_socks[oi].path), new_norm);
            if (r < 0)
            {
                ark_p_exit(token);
                return r;
            }
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    {
        int32_t osi = ark_p_spec_find(old_norm);
        int32_t nsi = ark_p_spec_find(new_norm);

        if (nsi >= 0)
        {
            ark_p_exit(token);
            return ARK_E_EXIST;
        }
#if ARK_VFS_ENABLE_SOCK_NODES
        if (ark_p_sock_find(new_norm) >= 0)
        {
            ark_p_exit(token);
            return ARK_E_EXIST;
        }
#endif
        if ((osi >= 0) && (g_special[osi].kind != ARK_SPECIAL_PIN))
        {
            /* A core-kept leaf (symlink, FIFO, device node or hard-link
             * alias): renaming it only moves its name. */
            char parent[ARK_VFS_PATH_MAX];
            struct ark_vfs_stat nst;

            if (old_mnt->fs->stat != NULL)
            {
                ark_p_memset(&nst, 0, (ark_size_t)sizeof(nst));
                if (old_mnt->fs->stat(old_mnt, new_rel, &nst) == ARK_VFS_OK)
                {
                    ark_p_exit(token);
                    return ARK_E_EXIST;
                }
            }
            r = ark_p_path_parent(new_norm, parent, (ark_size_t)sizeof(parent));
            if (r == ARK_VFS_OK)
            {
                r = ark_p_parent_ok(parent);
            }
            if (r != ARK_VFS_OK)
            {
                ark_p_exit(token);
                return r;
            }
            r = ark_p_strcpy(g_special[osi].path,
                             (ark_size_t)sizeof(g_special[osi].path), new_norm);
            if (r < 0)
            {
                ark_p_exit(token);
                return r;
            }
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
        if ((osi >= 0) || (ark_p_link_first(old_norm) >= 0))
        {
            /* The real file at old_norm has a pinned inode and/or hard-link
             * aliases: rename the file and carry its identity to the new
             * name so stat() keeps reporting the same inode. */
            int32_t pin_alloc = -1;

            if (old_mnt->fs->rename == NULL)
            {
                ark_p_exit(token);
                return ARK_E_NOSYS;
            }
            if ((osi < 0) && (ark_p_link_first(old_norm) >= 0))
            {
                pin_alloc = ark_p_spec_alloc();
                if (pin_alloc < 0)
                {
                    ark_p_exit(token);
                    return pin_alloc;
                }
            }
            r = old_mnt->fs->rename(old_mnt, old_rel, new_rel);
            if (r != ARK_VFS_OK)
            {
                if (pin_alloc >= 0)
                {
                    ark_p_spec_clear(&g_special[pin_alloc]);
                }
                ark_p_exit(token);
                return r;
            }
            if (osi >= 0)
            {
                (void)ark_p_strcpy(g_special[osi].path,
                                   (ark_size_t)sizeof(g_special[osi].path), new_norm);
            }
            else if (pin_alloc >= 0)
            {
                g_special[pin_alloc].kind = ARK_SPECIAL_PIN;
                g_special[pin_alloc].mnt = old_mnt;
                g_special[pin_alloc].ino = ark_p_hash_path(old_norm);
                (void)ark_p_strcpy(g_special[pin_alloc].path,
                                   (ark_size_t)sizeof(g_special[pin_alloc].path),
                                   new_norm);
            }
            ark_p_links_retarget(old_norm, new_norm);
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
    }
#endif
    if (old_mnt->fs->rename == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    r = old_mnt->fs->rename(old_mnt, old_rel, new_rel);
    ark_p_exit(token);
    return r;
}

/* ------------------------------------------------------------
 * Directories
 * ------------------------------------------------------------ */

int32_t ark_vfs_chmod(const char *path, uint32_t mode)
{
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    int32_t r;
    void *token;

    token = ark_p_enter();
    r = ark_p_resolve_inode(path, &mnt, rel, norm, 1);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_INVAL;     /* the mount root is not a changeable node */
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    {
        int32_t si = ark_p_sock_find(norm);

        if (si >= 0)
        {
            g_socks[si].mode = (uint32_t)(ARK_S_IFSOCK | (mode & (uint32_t)ARK_S_PERM));
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    {
        int32_t si = ark_p_spec_find(norm);

        if ((si >= 0) && (g_special[si].kind != ARK_SPECIAL_PIN))
        {
            g_special[si].mode = (g_special[si].mode & (uint32_t)ARK_S_IFMT) |
                                 (mode & (uint32_t)ARK_S_PERM);
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
    }
#endif
    if (mnt->fs->chmod == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    r = mnt->fs->chmod(mnt, rel, mode & (uint32_t)ARK_S_PERM);
    ark_p_exit(token);
    return r;
}

uint32_t ark_vfs_now_sec(void)
{
    if (g_hooks.now_ms == NULL)
    {
        return 0u;          /* no clock: 0 keeps meaning "no time known" */
    }
    return (uint32_t)(g_hooks.now_ms(g_hooks.user) / 1000u);
}

static int32_t ark_p_chown_impl(const char *path, uint32_t uid, uint32_t gid,
                                int follow)
{
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    int32_t r;
    void *token;

    token = ark_p_enter();
    r = ark_p_resolve_inode(path, &mnt, rel, norm, follow);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_INVAL;
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    {
        int32_t si = ark_p_sock_find(norm);

        if (si >= 0)
        {
            g_socks[si].uid = uid;
            g_socks[si].gid = gid;
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    {
        int32_t si = ark_p_spec_find(norm);

        if ((si >= 0) && (g_special[si].kind != ARK_SPECIAL_PIN))
        {
            if (uid != 0xFFFFFFFFu)
            {
                g_special[si].uid = uid;
            }
            if (gid != 0xFFFFFFFFu)
            {
                g_special[si].gid = gid;
            }
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
    }
#endif
    if (mnt->fs->chown == NULL)
    {
        /* No chown callback: the filesystem does not store an owner (littlefs).
         * This kernel has a single identity (0:0) and no privilege model, so
         * asking to set it to that same owner -- or to "leave it alone" with
         * -1 -- is a no-op that succeeds; asking for any other owner is what
         * Linux refuses with EPERM for an unprivileged caller.  Reporting
         * NOSYS here made tar/sqlite3 think the kernel lacked fchown(). */
        if (((uid == 0u) || (uid == 0xFFFFFFFFu)) &&
            ((gid == 0u) || (gid == 0xFFFFFFFFu)))
        {
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
        ark_p_exit(token);
        return ARK_E_PERM;
    }
    r = mnt->fs->chown(mnt, rel, uid, gid);
    ark_p_exit(token);
    return r;
}

int32_t ark_vfs_chown(const char *path, uint32_t uid, uint32_t gid)
{
    return ark_p_chown_impl(path, uid, gid, 1);
}

int32_t ark_vfs_lchown(const char *path, uint32_t uid, uint32_t gid)
{
    return ark_p_chown_impl(path, uid, gid, 0);
}

static int32_t ark_p_utimes_impl(const char *path, uint32_t mtime, int follow)
{
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    int32_t r;
    void *token;

    token = ark_p_enter();
    r = ark_p_resolve_inode(path, &mnt, rel, norm, follow);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_INVAL;     /* the mount root is not a changeable node */
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    {
        int32_t si = ark_p_sock_find(norm);

        if (si >= 0)
        {
            g_socks[si].mtime = mtime;
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    {
        int32_t si = ark_p_spec_find(norm);

        if ((si >= 0) && (g_special[si].kind != ARK_SPECIAL_PIN))
        {
            g_special[si].mtime = mtime;
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
    }
#endif
    if (mnt->fs->utimes == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    r = mnt->fs->utimes(mnt, rel, mtime);
    ark_p_exit(token);
    return r;
}

int32_t ark_vfs_utimes(const char *path, uint32_t mtime)
{
    return ark_p_utimes_impl(path, mtime, 1);
}

int32_t ark_vfs_lutimes(const char *path, uint32_t mtime)
{
    return ark_p_utimes_impl(path, mtime, 0);
}

int32_t ark_vfs_ftruncate(int fd, ark_off_t size)
{
    struct ark_vfs_fd_slot *slot;
    void *token;
    int32_t r;

    if (size < 0)
    {
        return ARK_E_INVAL;     /* a negative length is never a "big file" */
    }
    token = ark_p_enter();
    slot = ark_p_fd_get(fd);
    if (slot == NULL)
    {
        ark_p_exit(token);
        return ARK_E_BADF;
    }
    if (slot->is_dir != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ISDIR;
    }
    if ((slot->mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (slot->mnt->fs->truncate == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;     /* the filesystem cannot resize at all */
    }
    /* The access mode is deliberately NOT checked here: ark_vfs_truncate()
     * itself opens the file read only, because on some filesystems opening
     * for write already empties it.  Write permission is enforced by the
     * mount flag above and by whoever owns the descriptor. */
    r = slot->mnt->fs->truncate(slot->mnt, slot->file, size);
    ark_p_exit(token);
    return r;
}

int32_t ark_vfs_truncate(const char *path, ark_off_t size)
{
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    struct ark_vfs_stat st;
    void *token;
    int fd;
    int32_t r;

    if (path == NULL)
    {
        return ARK_E_INVAL;
    }
    if (size < 0)
    {
        return ARK_E_INVAL;
    }
    token = ark_p_enter();
    r = ark_p_resolve_inode(path, &mnt, rel, norm, 1);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_ISDIR;     /* the mount root */
    }
#if ARK_VFS_ENABLE_SPECIAL_NODES
    {
        int32_t si = ark_p_spec_find(norm);

        if ((si >= 0) && (g_special[si].kind != ARK_SPECIAL_PIN))
        {
            ark_p_exit(token);
            return ARK_E_INVAL;     /* only a regular file can be resized */
        }
    }
#endif
    if (mnt->fs->truncate == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    /* Ask what the path is first: truncate is for files, and it must never
     * create. A missing path is ENOENT here, not "make an empty file". */
    if (mnt->fs->stat == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }
    r = mnt->fs->stat(mnt, rel, &st);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if ((st.mode & (uint32_t)ARK_S_IFMT) == (uint32_t)ARK_S_IFDIR)
    {
        ark_p_exit(token);
        return ARK_E_ISDIR;
    }
    /* Open read only on purpose (see the note in ark_vfs_ftruncate): the
     * core must not destroy the content on its way to resizing it. */
    fd = ark_vfs_open(path, ARK_O_RDONLY);
    if (fd < 0)
    {
        ark_p_exit(token);
        return fd;
    }
    r = ark_vfs_ftruncate(fd, size);
    (void)ark_vfs_close(fd);
    ark_p_exit(token);
    return r;
}

int32_t ark_vfs_opendir(const char *path)
{
    return ark_vfs_open(path, ARK_O_RDONLY | ARK_O_DIRECTORY);
}

int32_t ark_vfs_readdir(int fd, struct ark_vfs_dirent *ent)
{
    struct ark_vfs_fd_slot *slot;
    int32_t r;
    void *token;
#if ARK_VFS_MERGE_MOUNTS
    uint8_t mask;
#endif

    if (ent == NULL)
    {
        return ARK_E_INVAL;
    }
    token = ark_p_enter();
    slot = ark_p_fd_get(fd);
    if (slot == NULL)
    {
        ark_p_exit(token);
        return ARK_E_BADF;
    }
    if (slot->is_dir == 0u)
    {
        ark_p_exit(token);
        return ARK_E_NOTDIR;
    }
    if (slot->mnt->fs->readdir == NULL)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;
    }

    r = slot->mnt->fs->readdir(slot->file, ent);
#if ARK_VFS_MERGE_MOUNTS
    mask = g_dir_mask[fd];
    /* Drop parent entries that a child mount shadows, so a name is listed
     * once (from the mount) rather than twice.  A directory with no child
     * mounts keeps mask == 0 and takes the plain path below. */
    while ((r == ARK_VFS_OK) && (mask != 0u) &&
           (ark_p_shadowed(ent->name, mask) != 0))
    {
        r = slot->mnt->fs->readdir(slot->file, ent);
    }
#endif
    if (r == ARK_VFS_OK)
    {
        ark_p_exit(token);
        return ARK_VFS_OK;
    }
    if (r != ARK_E_NOENT)
    {
        ark_p_exit(token);
        return r;               /* a real read error, not the end of listing */
    }
#if ARK_VFS_MERGE_MOUNTS
    if (mask != 0u)
    {
        /* Parent filesystem exhausted: emit the mounted children, one per
         * call, in mount-table order.  A mount unmounted mid-walk simply
         * disappears from the rest of the listing. */
        while ((int)g_dir_idx[fd] < ARK_VFS_MAX_MOUNTS)
        {
            int i = (int)g_dir_idx[fd];
            const char *base;
            ark_size_t nlen;

            g_dir_idx[fd] = (uint8_t)(i + 1);
            if (((mask & (uint8_t)(1u << i)) == 0u) || (g_mount_used[i] == 0u))
            {
                continue;
            }
            base = ark_p_mount_base(g_mounts[i].target);
            nlen = ark_p_strlen(base);
            if ((nlen == 0u) || ((nlen + 1u) > (ark_size_t)ARK_VFS_NAME_MAX))
            {
                continue;       /* cannot be represented; skip, do not fake */
            }
            ark_p_memcpy(ent->name, base, nlen + 1u);
            ent->mode = (uint32_t)(ARK_S_IFDIR | ARK_S_DEFAULT_DIR);
            ent->size = 0;
            ent->uid  = 0u;
            ent->gid  = 0u;
            ark_p_exit(token);
            return ARK_VFS_OK;
        }
    }
#endif
#if ARK_VFS_ENABLE_SOCK_NODES || ARK_VFS_ENABLE_SPECIAL_NODES
#if ARK_VFS_ENABLE_SOCK_NODES
    while ((int)g_dir_sock_idx[fd] < ARK_VFS_MAX_SOCKS)
    {
        int si = (int)g_dir_sock_idx[fd];
        char parent[ARK_VFS_PATH_MAX];
        const char *base;
        ark_size_t nlen;

        g_dir_sock_idx[fd] = (uint8_t)(si + 1);
        if (g_socks[si].used == 0u)
        {
            continue;
        }
        if (ark_p_path_parent(g_socks[si].path, parent, (ark_size_t)sizeof(parent)) != ARK_VFS_OK)
        {
            continue;
        }
        if (ark_p_strcmp(parent, g_dir_path[fd]) != 0)
        {
            continue;
        }
        base = ark_p_path_base(g_socks[si].path);
        nlen = ark_p_strlen(base);
        if ((nlen == 0u) || ((nlen + 1u) > (ark_size_t)ARK_VFS_NAME_MAX))
        {
            continue;
        }
        ark_p_memcpy(ent->name, base, nlen + 1u);
        ent->mode = g_socks[si].mode;
        ent->size = 0;
        ent->uid = g_socks[si].uid;
        ent->gid = g_socks[si].gid;
        ark_p_exit(token);
        return ARK_VFS_OK;
    }
#endif
#if ARK_VFS_ENABLE_SPECIAL_NODES
    while ((int)g_dir_spec_idx[fd] < ARK_VFS_MAX_SPECIALS)
    {
        int si = (int)g_dir_spec_idx[fd];
        char parent[ARK_VFS_PATH_MAX];
        const char *base;
        ark_size_t nlen;

        g_dir_spec_idx[fd] = (uint8_t)(si + 1);
        if (g_special[si].used == 0u)
        {
            continue;
        }
        if (g_special[si].kind == ARK_SPECIAL_PIN)
        {
            continue;       /* a real file: the filesystem lists it */
        }
        if (ark_p_path_parent(g_special[si].path, parent,
                              (ark_size_t)sizeof(parent)) != ARK_VFS_OK)
        {
            continue;
        }
        if (ark_p_strcmp(parent, g_dir_path[fd]) != 0)
        {
            continue;
        }
        base = ark_p_path_base(g_special[si].path);
        nlen = ark_p_strlen(base);
        if ((nlen == 0u) || ((nlen + 1u) > (ark_size_t)ARK_VFS_NAME_MAX))
        {
            continue;
        }
        ark_p_memcpy(ent->name, base, nlen + 1u);
        if (g_special[si].kind == ARK_SPECIAL_LINK)
        {
            struct ark_vfs_stat lst;

            if (ark_p_stat_common(g_special[si].target, &lst, 1) == ARK_VFS_OK)
            {
                ent->mode = lst.mode;
                ent->size = lst.size;
                ent->uid = lst.uid;
                ent->gid = lst.gid;
            }
            else
            {
                ent->mode = g_special[si].mode;
                ent->size = 0;
                ent->uid = g_special[si].uid;
                ent->gid = g_special[si].gid;
            }
        }
        else
        {
            ent->mode = g_special[si].mode;
            ent->size = (g_special[si].kind == ARK_SPECIAL_SYMLINK)
                        ? (ark_off_t)ark_p_strlen(g_special[si].target) : 0;
            ent->uid = g_special[si].uid;
            ent->gid = g_special[si].gid;
        }
        ark_p_exit(token);
        return ARK_VFS_OK;
    }
#endif
#endif
    ark_p_exit(token);
    return ARK_E_NOENT;
}

int32_t ark_vfs_closedir(int fd)
{
    struct ark_vfs_fd_slot *slot;

    slot = ark_p_fd_get(fd);
    if (slot == NULL)
    {
        return ARK_E_BADF;
    }
    if (slot->is_dir == 0u)
    {
        return ARK_E_NOTDIR;
    }
    return ark_vfs_close(fd);
}

/* ------------------------------------------------------------
 * Convenience: whole file, in one call
 * ------------------------------------------------------------ */

int32_t ark_vfs_read_all(const char *path, void *buf, ark_size_t max,
                         ark_size_t *out_len)
{
    int fd;
    ark_size_t total = 0u;

    if (out_len != NULL)
    {
        *out_len = 0u;
    }
    if ((buf == NULL) || (max == 0u))
    {
        return ARK_E_INVAL;
    }

    fd = ark_vfs_open(path, ARK_O_RDONLY);
    if (fd < 0)
    {
        return fd;
    }

    for (;;)
    {
        ark_ssize_t got;

        if (total >= max)
        {
            /* Buffer is full but the file may not be: find out rather than
             * returning a truncated file as if it were complete. */
            uint8_t probe;
            got = ark_vfs_read(fd, &probe, 1u);
            if (got > 0)
            {
                (void)ark_vfs_close(fd);
                return ARK_E_NOSPC;
            }
            break;
        }
        got = ark_vfs_read(fd, (uint8_t *)buf + total, max - total);
        if (got < 0)
        {
            (void)ark_vfs_close(fd);
            return (int32_t)got;
        }
        if (got == 0)
        {
            break;
        }
        total += (ark_size_t)got;
    }

    (void)ark_vfs_close(fd);
    if (out_len != NULL)
    {
        *out_len = total;
    }
    return ARK_VFS_OK;
}

int32_t ark_vfs_write_all(const char *path, const void *buf, ark_size_t len)
{
    int fd;
    ark_size_t done = 0u;

    if ((buf == NULL) && (len > 0u))
    {
        return ARK_E_INVAL;
    }
    fd = ark_vfs_open(path, ARK_O_WRONLY | ARK_O_CREAT | ARK_O_TRUNC);
    if (fd < 0)
    {
        return fd;
    }
    while (done < len)
    {
        ark_ssize_t put = ark_vfs_write(fd, (const uint8_t *)buf + done, len - done);

        if (put <= 0)
        {
            (void)ark_vfs_close(fd);
            return (put < 0) ? (int32_t)put : ARK_E_IO;
        }
        done += (ark_size_t)put;
    }
    if (ark_vfs_close(fd) != ARK_VFS_OK)
    {
        return ARK_E_IO;
    }
    return ARK_VFS_OK;
}

int32_t ark_vfs_write_at(const char *path, const void *buf, ark_size_t len,
                         ark_off_t off, ark_size_t *out_written)
{
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    ark_size_t written = 0u;
    int32_t r;
    void *token;

    if (out_written != NULL)
    {
        *out_written = 0u;
    }
    if ((path == NULL) || ((buf == NULL) && (len > 0u)) || (off < 0))
    {
        return ARK_E_INVAL;
    }

    token = ark_p_enter();
    r = ark_p_resolve_inode(path, &mnt, rel, norm, 1);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_ISDIR;
    }
#if ARK_VFS_ENABLE_SPECIAL_NODES
    {
        int32_t si = ark_p_spec_find(norm);

        if ((si >= 0) && (g_special[si].kind != ARK_SPECIAL_PIN))
        {
            ark_p_exit(token);
            return ARK_E_INVAL;     /* not a regular file */
        }
    }
#endif
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (mnt->fs->write_at != NULL)
    {
        r = mnt->fs->write_at(mnt, rel, buf, len, off, &written);
        ark_p_exit(token);
        if (out_written != NULL)
        {
            *out_written = written;
        }
        return r;
    }
    /* The lock is a plain (non-recursive) hook: drop it before calling the
     * public API below, or a locking hook deadlocks on itself. */
    ark_p_exit(token);

    if (len == 0u)
    {
        return ARK_VFS_OK;
    }
    {
        int fd = ark_vfs_open(path, ARK_O_RDWR);
        if (fd < 0)
        {
            return fd;
        }
        if (off != 0)
        {
            int32_t pos = ark_vfs_lseek(fd, off, ARK_SEEK_SET);
            if (pos < 0)
            {
                (void)ark_vfs_close(fd);
                return pos;
            }
        }
        while (written < len)
        {
            ark_ssize_t put = ark_vfs_write(fd, (const uint8_t *)buf + written,
                                            len - written);
            if (put < 0)
            {
                (void)ark_vfs_close(fd);
                if (out_written != NULL)
                {
                    *out_written = written;
                }
                return (int32_t)put;
            }
            if (put == 0)
            {
                break;
            }
            written += (ark_size_t)put;
        }
        r = ark_vfs_close(fd);
        if (out_written != NULL)
        {
            *out_written = written;
        }
        return (r == ARK_VFS_OK) ? ARK_VFS_OK : ARK_E_IO;
    }
}

int32_t ark_vfs_exists(const char *path)
{
    struct ark_vfs_stat st;
    int32_t r = ark_vfs_stat(path, &st);

    if (r == ARK_VFS_OK)
    {
        return 1;
    }
    if (r == ARK_E_NOENT)
    {
        return 0;
    }
    return r;
}

int32_t ark_vfs_sock_bind(const char *path)
{
#if ARK_VFS_ENABLE_SOCK_NODES
    char norm[ARK_VFS_PATH_MAX];
    char parent[ARK_VFS_PATH_MAX];
    char rel[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    int32_t r;
    int i;
    void *token;

    token = ark_p_enter();
    r = ark_p_resolve_ex(path, &mnt, rel, norm, 0);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_EXIST;     /* the mount root is a directory */
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (ark_p_sock_find(norm) >= 0)
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
#if ARK_VFS_ENABLE_SPECIAL_NODES
    if (ark_p_spec_find(norm) >= 0)
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
#endif
    if (mnt->fs->stat != NULL)
    {
        struct ark_vfs_stat st;

        ark_p_memset(&st, 0, (ark_size_t)sizeof(st));
        r = mnt->fs->stat(mnt, rel, &st);
        if (r == ARK_VFS_OK)
        {
            ark_p_exit(token);
            return ARK_E_EXIST;
        }
        if ((r != ARK_E_NOENT) && (r != ARK_E_NOSYS))
        {
            ark_p_exit(token);
            return r;
        }
    }
    r = ark_p_path_parent(norm, parent, (ark_size_t)sizeof(parent));
    if (r == ARK_VFS_OK)
    {
        r = ark_p_parent_ok(parent);
    }
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    for (i = 0; i < ARK_VFS_MAX_SOCKS; i++)
    {
        if (g_socks[i].used == 0u)
        {
            break;
        }
    }
    if (i >= ARK_VFS_MAX_SOCKS)
    {
        ark_p_exit(token);
        return ARK_E_FULL;
    }
    g_socks[i].used = 1u;
    g_socks[i].mnt = mnt;
    (void)ark_p_strcpy(g_socks[i].path, (ark_size_t)sizeof(g_socks[i].path), norm);
    g_socks[i].mode = (uint32_t)(ARK_S_IFSOCK | ARK_S_DEFAULT_SOCK);
    g_socks[i].uid = 0u;
    g_socks[i].gid = 0u;
    g_socks[i].mtime = ark_vfs_now_sec();
    ark_p_exit(token);
    return ARK_VFS_OK;
#else
    (void)path;
    return ARK_E_NOSYS;
#endif
}

int32_t ark_vfs_sock_release(const char *path)
{
#if ARK_VFS_ENABLE_SOCK_NODES
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    int32_t r;
    int32_t si;
    void *token;

    token = ark_p_enter();
    r = ark_p_resolve_ex(path, &mnt, NULL, norm, 0);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    si = ark_p_sock_find(norm);
    if (si < 0)
    {
        ark_p_exit(token);
        return ARK_E_NOENT;
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    g_socks[si].used = 0u;
    g_socks[si].mnt = NULL;
    g_socks[si].path[0] = '\0';
    ark_p_exit(token);
    return ARK_VFS_OK;
#else
    (void)path;
    return ARK_E_NOSYS;
#endif
}

int32_t ark_vfs_sock_exists(const char *path)
{
#if ARK_VFS_ENABLE_SOCK_NODES
    char norm[ARK_VFS_PATH_MAX];
    int32_t r;
    void *token;

    token = ark_p_enter();
    r = ark_vfs_normalize(path, norm, (ark_size_t)sizeof(norm));
    if (r == ARK_VFS_OK)
    {
        r = (ark_p_sock_find(norm) >= 0) ? 1 : 0;
    }
    ark_p_exit(token);
    return r;
#else
    (void)path;
    return ARK_E_NOSYS;
#endif
}


/* ------------------------------------------------------------
 * T141: core-kept special nodes
 * ------------------------------------------------------------ */

#if ARK_VFS_ENABLE_SPECIAL_NODES
/* Does anything (core node or filesystem entry) occupy the path?
 * 1 = yes, 0 = no, <0 = a real error from the filesystem. */
static int32_t ark_p_exists_at(struct ark_vfs_mnt *mnt, const char *rel,
                               const char *norm)
{
    struct ark_vfs_stat st;
    int32_t r;

    if (rel[0] == '\0')
    {
        return 1;               /* the mount root is a directory */
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    if (ark_p_sock_find(norm) >= 0)
    {
        return 1;
    }
#endif
    if (ark_p_spec_find(norm) >= 0)
    {
        return 1;
    }
    if (mnt->fs->stat == NULL)
    {
        return 0;
    }
    ark_p_memset(&st, 0, (ark_size_t)sizeof(st));
    r = mnt->fs->stat(mnt, rel, &st);
    if (r == ARK_VFS_OK)
    {
        return 1;
    }
    if ((r == ARK_E_NOENT) || (r == ARK_E_NOSYS))
    {
        return 0;
    }
    return r;
}
#endif

int32_t ark_vfs_symlink(const char *target, const char *linkpath)
{
#if ARK_VFS_ENABLE_SPECIAL_NODES
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    char parent[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    int32_t si;
    int32_t r;
    void *token;

    if ((target == NULL) || (linkpath == NULL) || (target[0] == '\0'))
    {
        return ARK_E_INVAL;
    }
    if (ark_p_strlen(target) >= (ark_size_t)ARK_VFS_PATH_MAX)
    {
        return ARK_E_NAMETOOLONG;
    }
    token = ark_p_enter();
    r = ark_p_resolve_ex(linkpath, &mnt, rel, norm, 0);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    r = ark_p_exists_at(mnt, rel, norm);
    if (r < 0)
    {
        ark_p_exit(token);
        return r;
    }
    if (r > 0)
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
    r = ark_p_path_parent(norm, parent, (ark_size_t)sizeof(parent));
    if (r == ARK_VFS_OK)
    {
        r = ark_p_parent_ok(parent);
    }
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    si = ark_p_spec_alloc();
    if (si < 0)
    {
        ark_p_exit(token);
        return si;
    }
    g_special[si].kind = ARK_SPECIAL_SYMLINK;
    g_special[si].mnt = mnt;
    (void)ark_p_strcpy(g_special[si].path,
                       (ark_size_t)sizeof(g_special[si].path), norm);
    (void)ark_p_strcpy(g_special[si].target,
                       (ark_size_t)sizeof(g_special[si].target), target);
    g_special[si].mode = (uint32_t)(ARK_S_IFLNK | ARK_S_DEFAULT_LNK);
    g_special[si].rdev = 0u;
    g_special[si].uid = 0u;
    g_special[si].gid = 0u;
    g_special[si].mtime = ark_vfs_now_sec();
    g_special[si].ino = ark_p_hash_path(norm);
    ark_p_exit(token);
    return ARK_VFS_OK;
#else
    (void)target;
    (void)linkpath;
    return ARK_E_NOSYS;
#endif
}

int32_t ark_vfs_readlink(const char *path, char *buf, ark_size_t cap,
                         ark_size_t *out_len)
{
#if ARK_VFS_ENABLE_SPECIAL_NODES
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    int32_t si;
    int32_t r;
    void *token;

    if (out_len != NULL)
    {
        *out_len = 0u;
    }
    if (path == NULL)
    {
        return ARK_E_INVAL;
    }
    if ((buf == NULL) && (cap > 0u))
    {
        return ARK_E_INVAL;
    }
    token = ark_p_enter();
    r = ark_p_resolve_ex(path, &mnt, rel, norm, 0);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    si = ark_p_spec_find(norm);
    if (si >= 0)
    {
        ark_size_t len;
        ark_size_t copy;

        if (g_special[si].kind != ARK_SPECIAL_SYMLINK)
        {
            ark_p_exit(token);
            return ARK_E_INVAL;
        }
        len = ark_p_strlen(g_special[si].target);
        copy = (len < cap) ? len : cap;
        if (copy > 0u)
        {
            ark_p_memcpy(buf, g_special[si].target, copy);
        }
        if (out_len != NULL)
        {
            *out_len = len;
        }
        ark_p_exit(token);
        return ARK_VFS_OK;
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    if (ark_p_sock_find(norm) >= 0)
    {
        ark_p_exit(token);
        return ARK_E_INVAL;
    }
#endif
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_INVAL;
    }
    if (mnt->fs->stat != NULL)
    {
        struct ark_vfs_stat st;

        ark_p_memset(&st, 0, (ark_size_t)sizeof(st));
        r = mnt->fs->stat(mnt, rel, &st);
        if (r == ARK_VFS_OK)
        {
            ark_p_exit(token);
            return ARK_E_INVAL;     /* exists, but not a symbolic link */
        }
        if (r != ARK_E_NOENT)
        {
            ark_p_exit(token);
            return r;
        }
    }
    ark_p_exit(token);
    return ARK_E_NOENT;
#else
    (void)path;
    (void)buf;
    (void)cap;
    if (out_len != NULL)
    {
        *out_len = 0u;
    }
    return ARK_E_NOSYS;
#endif
}

int32_t ark_vfs_link(const char *old_path, const char *new_path, int follow)
{
#if ARK_VFS_ENABLE_SPECIAL_NODES
    char old_rel[ARK_VFS_PATH_MAX];
    char old_norm[ARK_VFS_PATH_MAX];
    char new_rel[ARK_VFS_PATH_MAX];
    char new_norm[ARK_VFS_PATH_MAX];
    char parent[ARK_VFS_PATH_MAX];
    char target[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *old_mnt = NULL;
    struct ark_vfs_mnt *new_mnt = NULL;
    uint8_t kind;
    uint32_t mode;
    uint32_t rdev;
    uint32_t uid;
    uint32_t gid;
    uint32_t mtime;
    uint64_t ino;
    int32_t osi;
    int32_t si;
    int32_t r;
    void *token;

    if ((old_path == NULL) || (new_path == NULL))
    {
        return ARK_E_INVAL;
    }
    token = ark_p_enter();
    r = ark_p_resolve_ex(old_path, &old_mnt, old_rel, old_norm, (follow != 0) ? 1 : 0);
    if (r == ARK_VFS_OK)
    {
        r = ark_p_resolve_ex(new_path, &new_mnt, new_rel, new_norm, 0);
    }
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if (old_mnt != new_mnt)
    {
        ark_p_exit(token);
        return ARK_E_XDEV;
    }
    if ((new_mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    if (old_rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_PERM;      /* a directory has no hard links */
    }
    if (new_rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
#if ARK_VFS_ENABLE_SOCK_NODES
    if (ark_p_sock_find(old_norm) >= 0)
    {
        ark_p_exit(token);
        return ARK_E_NOSYS;     /* socket nodes do not carry an inode */
    }
    if (ark_p_sock_find(new_norm) >= 0)
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
#endif
    osi = ark_p_spec_find(old_norm);
    if ((osi >= 0) && (g_special[osi].kind != ARK_SPECIAL_PIN))
    {
        /* A core-kept node: the new name is a second node with the same
         * kind and inode number, so both names report nlink == 2 and
         * unlinking one leaves the other untouched.  A hard-link alias
         * copies its target so the chain never grows. */
        kind = g_special[osi].kind;
        (void)ark_p_strcpy(target, (ark_size_t)sizeof(target),
                           g_special[osi].target);
        mode = g_special[osi].mode;
        rdev = g_special[osi].rdev;
        uid = g_special[osi].uid;
        gid = g_special[osi].gid;
        mtime = g_special[osi].mtime;
        ino = g_special[osi].ino;
    }
    else
    {
        struct ark_vfs_stat ost;

        if (old_mnt->fs->stat == NULL)
        {
            ark_p_exit(token);
            return ARK_E_NOSYS;
        }
        ark_p_memset(&ost, 0, (ark_size_t)sizeof(ost));
        r = old_mnt->fs->stat(old_mnt, old_rel, &ost);
        if (r != ARK_VFS_OK)
        {
            ark_p_exit(token);
            return r;
        }
        if ((ost.mode & (uint32_t)ARK_S_IFMT) == (uint32_t)ARK_S_IFDIR)
        {
            ark_p_exit(token);
            return ARK_E_PERM;
        }
        kind = ARK_SPECIAL_LINK;
        (void)ark_p_strcpy(target, (ark_size_t)sizeof(target), old_norm);
        mode = ost.mode;
        rdev = 0u;
        uid = ost.uid;
        gid = ost.gid;
        mtime = ark_vfs_now_sec();
        ino = (osi >= 0) ? g_special[osi].ino : ark_p_hash_path(old_norm);
    }
    r = ark_p_exists_at(new_mnt, new_rel, new_norm);
    if (r < 0)
    {
        ark_p_exit(token);
        return r;
    }
    if (r > 0)
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
    r = ark_p_path_parent(new_norm, parent, (ark_size_t)sizeof(parent));
    if (r == ARK_VFS_OK)
    {
        r = ark_p_parent_ok(parent);
    }
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    si = ark_p_spec_alloc();
    if (si < 0)
    {
        ark_p_exit(token);
        return si;
    }
    g_special[si].kind = kind;
    g_special[si].mnt = new_mnt;
    (void)ark_p_strcpy(g_special[si].path,
                       (ark_size_t)sizeof(g_special[si].path), new_norm);
    (void)ark_p_strcpy(g_special[si].target,
                       (ark_size_t)sizeof(g_special[si].target), target);
    g_special[si].mode = mode;
    g_special[si].rdev = rdev;
    g_special[si].uid = uid;
    g_special[si].gid = gid;
    g_special[si].mtime = mtime;
    g_special[si].ino = ino;
    ark_p_exit(token);
    return ARK_VFS_OK;
#else
    (void)old_path;
    (void)new_path;
    (void)follow;
    return ARK_E_NOSYS;
#endif
}

int32_t ark_vfs_mknod(const char *path, uint32_t mode, uint32_t rdev)
{
#if ARK_VFS_ENABLE_SPECIAL_NODES
    char rel[ARK_VFS_PATH_MAX];
    char norm[ARK_VFS_PATH_MAX];
    char parent[ARK_VFS_PATH_MAX];
    struct ark_vfs_mnt *mnt = NULL;
    uint32_t type = mode & (uint32_t)ARK_S_IFMT;
    uint8_t kind;
    int32_t si;
    int32_t r;
    void *token;

    if (path == NULL)
    {
        return ARK_E_INVAL;
    }
    if (type == (uint32_t)ARK_S_IFIFO)
    {
        kind = ARK_SPECIAL_FIFO;
    }
    else if (type == (uint32_t)ARK_S_IFCHR)
    {
        kind = ARK_SPECIAL_CHR;
    }
    else if (type == (uint32_t)ARK_S_IFBLK)
    {
        kind = ARK_SPECIAL_BLK;
    }
    else
    {
        return ARK_E_INVAL;     /* only FIFO, char and block nodes live here */
    }
    token = ark_p_enter();
    r = ark_p_resolve_ex(path, &mnt, rel, norm, 0);
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    if (rel[0] == '\0')
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        ark_p_exit(token);
        return ARK_E_ROFS;
    }
    r = ark_p_exists_at(mnt, rel, norm);
    if (r < 0)
    {
        ark_p_exit(token);
        return r;
    }
    if (r > 0)
    {
        ark_p_exit(token);
        return ARK_E_EXIST;
    }
    r = ark_p_path_parent(norm, parent, (ark_size_t)sizeof(parent));
    if (r == ARK_VFS_OK)
    {
        r = ark_p_parent_ok(parent);
    }
    if (r != ARK_VFS_OK)
    {
        ark_p_exit(token);
        return r;
    }
    si = ark_p_spec_alloc();
    if (si < 0)
    {
        ark_p_exit(token);
        return si;
    }
    g_special[si].kind = kind;
    g_special[si].mnt = mnt;
    (void)ark_p_strcpy(g_special[si].path,
                       (ark_size_t)sizeof(g_special[si].path), norm);
    g_special[si].target[0] = '\0';
    g_special[si].mode = (uint32_t)(type | (mode & (uint32_t)ARK_S_PERM));
    g_special[si].rdev = rdev;
    g_special[si].uid = 0u;
    g_special[si].gid = 0u;
    g_special[si].mtime = ark_vfs_now_sec();
    g_special[si].ino = ark_p_hash_path(norm);
    ark_p_exit(token);
    return ARK_VFS_OK;
#else
    (void)path;
    (void)mode;
    (void)rdev;
    return ARK_E_NOSYS;
#endif
}

int32_t ark_vfs_canonicalize(const char *path, char *out, ark_size_t out_size,
                             int follow_final)
{
    char norm[ARK_VFS_PATH_MAX];
    int32_t r;
    void *token;

    if ((path == NULL) || (out == NULL) || (out_size < 2u))
    {
        return ARK_E_INVAL;
    }
    token = ark_p_enter();
    r = ark_p_resolve_ex(path, NULL, NULL, norm, (follow_final != 0) ? 1 : 0);
    if (r == ARK_VFS_OK)
    {
        r = ark_p_strcpy(out, out_size, norm);
        if (r >= 0)
        {
            r = ARK_VFS_OK;
        }
    }
    ark_p_exit(token);
    return r;
}

/* ------------------------------------------------------------
 * Diagnostics
 * ------------------------------------------------------------ */

const char *ark_vfs_version(void)
{
    return "ark_vfs 0.1.0";
}

const char *ark_vfs_error_name(int32_t err)
{
    switch (err)
    {
    case ARK_VFS_OK:        return "OK";
    case ARK_E_NOENT:       return "no such file or mount";
    case ARK_E_INVAL:       return "invalid argument";
    case ARK_E_FULL:        return "table full";
    case ARK_E_BADF:        return "bad file descriptor";
    case ARK_E_ISDIR:       return "is a directory";
    case ARK_E_NOTDIR:      return "not a directory";
    case ARK_E_EXIST:       return "already exists";
    case ARK_E_NOTEMPTY:    return "directory not empty";
    case ARK_E_ROFS:        return "read-only";
    case ARK_E_NOSPC:       return "no space";
    case ARK_E_IO:          return "backend error";
    case ARK_E_NOSYS:       return "not supported by this filesystem";
    case ARK_E_NAMETOOLONG: return "name too long";
    case ARK_E_LOOP:        return "path escapes its root";
    case ARK_E_BUSY:        return "busy";
    case ARK_E_NXIO:        return "no such device or address";
    case ARK_E_PERM:        return "operation not permitted";
    case ARK_E_XDEV:        return "cross-device link";
    default:                return "unknown";
    }
}

ark_size_t ark_vfs_open_count(void)
{
    return g_open_count;
}

/**
* @file ark_vfs_ext2.c
* @brief Read-only ext2 over an ark_vfs block backend - see ark_vfs_ext2.h
*
* All metadata is parsed straight from the volume: no heap, no libc, no
* block cache.  Reads are byte-addressed through the backend, sized to
* the caller's buffer, so a file read never allocates a block-sized
* scratch buffer on the stack.
*/

#include "ark_vfs_ext2.h"
#include "ark_vfs_priv.h"

#define EXT2_SUPER_OFF       1024u
#define EXT2_SUPER_MAGIC     0xEF53u
#define EXT2_INODE_MIN       128u
#define EXT2_INODE_BASE      128u
#define EXT2_ROOT_INO        2u

#define EXT2_FT_REG_FILE     1u
#define EXT2_FT_DIR          2u

#define EXT2_MODE_FMT        0xF000u
#define EXT2_MODE_DIR        0x4000u
#define EXT2_MODE_REG        0x8000u

#define EXT2_INCOMPAT_FTYPE  0x0002u

typedef struct
{
    uint16_t mode;
    uint16_t uid;
    uint16_t gid;
    uint32_t size;
    uint32_t mtime;
    uint32_t blocks[15];       /* 12 direct, single, double, triple */
} ext2_inode_t;

typedef struct
{
    ark_vfs_backend_t *be;
    uint8_t  mounted;
    uint32_t block_size;
    uint32_t blocks_count;
    uint32_t inodes_count;
    uint32_t blocks_per_group;
    uint32_t inodes_per_group;
    uint32_t inode_size;
    uint32_t first_data_block;
    uint32_t gdt_block;
    uint32_t groups;
    int32_t  last_error;
} ext2_vol_t;

struct ark_vfs_file
{
    uint8_t      used;
    uint8_t      is_dir;
    uint32_t     ino;
    ext2_inode_t inode;
    uint32_t     pos;          /* file offset, or directory byte cursor */
};

static ext2_vol_t g_ext2;
static struct ark_vfs_file g_ext2_h[ARK_VFS_MAX_FDS];

/* ============================================================
 * Small helpers
 * ============================================================ */
static uint16_t p_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t p_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t p_fail(int32_t err)
{
    g_ext2.last_error = err;
    return err;
}

static int32_t p_rd(uint32_t off, void *buf, uint32_t len)
{
    int32_t r;

    if (g_ext2.be == NULL)
    {
        return ARK_E_IO;
    }
    if ((off > g_ext2.be->size) || (len > (g_ext2.be->size - off)))
    {
        return ARK_E_IO;
    }
    if (len == 0u)
    {
        return ARK_VFS_OK;
    }
    if (g_ext2.be->read == NULL)
    {
        return ARK_E_IO;
    }
    r = g_ext2.be->read(g_ext2.be, off, buf, len);
    return (r == (int32_t)len) ? ARK_VFS_OK : ARK_E_IO;
}

static uint32_t p_ptrs_per_block(void)
{
    return g_ext2.block_size / 4u;
}

/* ============================================================
 * Inodes
 * ============================================================ */
static int32_t inode_read(uint32_t ino, ext2_inode_t *out)
{
    uint8_t raw[EXT2_INODE_BASE];
    uint32_t group, index, gdt_off, table_block, off;
    int32_t r;
    int i;

    if ((ino < 1u) || (ino > g_ext2.inodes_count))
    {
        return ARK_E_NOENT;
    }
    group = (ino - 1u) / g_ext2.inodes_per_group;
    index = (ino - 1u) % g_ext2.inodes_per_group;
    if (group >= g_ext2.groups)
    {
        return ARK_E_IO;
    }
    gdt_off = (g_ext2.gdt_block * g_ext2.block_size) + (group * 32u) + 8u;
    r = p_rd(gdt_off, raw, 4u);
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    table_block = p_le32(raw);
    if ((table_block == 0u) || (table_block >= g_ext2.blocks_count))
    {
        return ARK_E_IO;
    }
    off = table_block * g_ext2.block_size + index * g_ext2.inode_size;
    r = p_rd(off, raw, EXT2_INODE_BASE);
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    ark_p_memset(out, 0, (ark_size_t)sizeof(*out));
    out->mode = p_le16(raw + 0);
    out->uid = p_le16(raw + 2);
    out->size = p_le32(raw + 4);
    out->mtime = p_le32(raw + 16);
    out->gid = p_le16(raw + 24);
    for (i = 0; i < 15; i++)
    {
        out->blocks[i] = p_le32(raw + 40 + (uint32_t)i * 4u);
    }
    return ARK_VFS_OK;
}

static int inode_is_dir(const ext2_inode_t *in)
{
    return ((in->mode & EXT2_MODE_FMT) == EXT2_MODE_DIR) ? 1 : 0;
}

static int inode_is_reg(const ext2_inode_t *in)
{
    return ((in->mode & EXT2_MODE_FMT) == EXT2_MODE_REG) ? 1 : 0;
}

/* ============================================================
 * Block mapping (direct + indirect)
 * ============================================================ */
/** @brief Read one pointer from an indirect block.  *out == 0 is a hole. */
static int32_t ind_read(uint32_t block, uint32_t idx, uint32_t *out)
{
    uint8_t b[4];
    int32_t r;

    if (block == 0u)
    {
        *out = 0u;
        return ARK_VFS_OK;
    }
    if ((block >= g_ext2.blocks_count) || (idx >= p_ptrs_per_block()))
    {
        return ARK_E_IO;
    }
    r = p_rd(block * g_ext2.block_size + idx * 4u, b, 4u);
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    *out = p_le32(b);
    return ARK_VFS_OK;
}

static int32_t map_block(const ext2_inode_t *in, uint32_t lb, uint32_t *phys)
{
    uint32_t ppb = p_ptrs_per_block();
    uint32_t b = 0u;
    int32_t r;

    if (lb < 12u)
    {
        b = in->blocks[lb];
    }
    else
    {
        uint32_t x = lb - 12u;

        if (x < ppb)
        {
            r = ind_read(in->blocks[12], x, &b);
            if (r != ARK_VFS_OK)
            {
                return r;
            }
        }
        else
        {
            x -= ppb;
            if (x < ppb * ppb)
            {
                uint32_t i1 = 0u;

                r = ind_read(in->blocks[13], x / ppb, &i1);
                if (r != ARK_VFS_OK)
                {
                    return r;
                }
                r = ind_read(i1, x % ppb, &b);
                if (r != ARK_VFS_OK)
                {
                    return r;
                }
            }
            else
            {
                uint32_t i2 = 0u, i1 = 0u;

                x -= ppb * ppb;
                if (x >= ppb * ppb * ppb)
                {
                    return ARK_E_IO;
                }
                r = ind_read(in->blocks[14], x / (ppb * ppb), &i2);
                if (r != ARK_VFS_OK)
                {
                    return r;
                }
                r = ind_read(i2, (x / ppb) % ppb, &i1);
                if (r != ARK_VFS_OK)
                {
                    return r;
                }
                r = ind_read(i1, x % ppb, &b);
                if (r != ARK_VFS_OK)
                {
                    return r;
                }
            }
        }
    }
    if ((b != 0u) && (b >= g_ext2.blocks_count))
    {
        return ARK_E_IO;
    }
    *phys = b;
    return ARK_VFS_OK;
}

/** @brief Read @p len bytes at @p offset; unallocated blocks read as zero. */
static int32_t inode_read_at(const ext2_inode_t *in, uint32_t offset,
                             uint8_t *buf, uint32_t len, uint32_t *got)
{
    uint32_t total = 0u;
    uint32_t bs = g_ext2.block_size;

    *got = 0u;
    if (offset >= in->size)
    {
        return ARK_VFS_OK;
    }
    if (len > (in->size - offset))
    {
        len = in->size - offset;
    }
    while (total < len)
    {
        uint32_t pos = offset + total;
        uint32_t lb = pos / bs;
        uint32_t in_b = pos % bs;
        uint32_t chunk = len - total;
        uint32_t phys = 0u;
        int32_t r;

        if (chunk > (bs - in_b))
        {
            chunk = bs - in_b;
        }
        r = map_block(in, lb, &phys);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if (phys == 0u)
        {
            ark_p_memset(buf + total, 0, (ark_size_t)chunk);
        }
        else
        {
            r = p_rd(phys * bs + in_b, buf + total, chunk);
            if (r != ARK_VFS_OK)
            {
                return r;
            }
        }
        total += chunk;
    }
    *got = total;
    return ARK_VFS_OK;
}

/* ============================================================
 * Directories
 * ============================================================ */
typedef struct
{
    uint32_t ino;
    uint16_t rec_len;
    uint8_t  name_len;
    uint8_t  file_type;
    char     name[256];
} ext2_dirent_t;

static int name_is_dot(const char *name, uint32_t len)
{
    if ((len == 1u) && (name[0] == '.'))
    {
        return 1;
    }
    if ((len == 2u) && (name[0] == '.') && (name[1] == '.'))
    {
        return 1;
    }
    return 0;
}

/** @brief Read one directory entry at byte @p off of directory @p dir. */
static int32_t dir_entry_at(const ext2_inode_t *dir, uint32_t off,
                            ext2_dirent_t *de)
{
    uint8_t hdr[8];
    uint32_t bs = g_ext2.block_size;
    uint32_t in_b = off % bs;
    int32_t r;

    if ((off + 8u) > dir->size)
    {
        return ARK_E_NOENT;
    }
    r = inode_read_at(dir, off, hdr, 8u, &(uint32_t){ 0u });
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    de->ino = p_le32(hdr);
    de->rec_len = p_le16(hdr + 4);
    de->name_len = hdr[6];
    de->file_type = hdr[7];
    de->name[0] = '\0';
    if ((de->rec_len < 8u) || ((de->rec_len & 3u) != 0u) ||
        (de->rec_len > (bs - in_b)) ||
        ((uint32_t)de->rec_len > (dir->size - off)))
    {
        return ARK_E_IO;
    }
    if (de->ino == 0u)
    {
        return ARK_VFS_OK;
    }
    if ((uint32_t)de->name_len > ((uint32_t)de->rec_len - 8u))
    {
        return ARK_E_IO;
    }
    if (de->name_len > 0u)
    {
        uint8_t tmp[256];
        uint32_t got = 0u;

        r = inode_read_at(dir, off + 8u, tmp, de->name_len, &got);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if (got != (uint32_t)de->name_len)
        {
            return ARK_E_IO;
        }
        ark_p_memcpy(de->name, tmp, de->name_len);
        de->name[de->name_len] = '\0';
    }
    return ARK_VFS_OK;
}

static int32_t dir_lookup(uint32_t dir_ino, const char *name,
                          uint32_t *out_ino, ext2_inode_t *out_inode)
{
    ext2_inode_t dir;
    uint32_t off = 0u;
    int32_t r;

    r = inode_read(dir_ino, &dir);
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    if (inode_is_dir(&dir) == 0)
    {
        return ARK_E_NOTDIR;
    }
    while (off + 8u <= dir.size)
    {
        ext2_dirent_t de;

        ark_p_memset(&de, 0, (ark_size_t)sizeof(de));
        r = dir_entry_at(&dir, off, &de);
        if (r == ARK_E_NOENT)
        {
            break;
        }
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if ((de.ino != 0u) && (de.name_len > 0u))
        {
            if ((ark_p_strcmp(de.name, name) == 0))
            {
                if (out_inode != NULL)
                {
                    r = inode_read(de.ino, out_inode);
                    if (r != ARK_VFS_OK)
                    {
                        return r;
                    }
                }
                if (out_ino != NULL)
                {
                    *out_ino = de.ino;
                }
                return ARK_VFS_OK;
            }
        }
        off += (uint32_t)de.rec_len;
    }
    return ARK_E_NOENT;
}

/** @brief Resolve a normalised relative path to an inode. */
static int32_t path_resolve(const char *rel, uint32_t *out_ino,
                            ext2_inode_t *out_inode)
{
    uint32_t cur = EXT2_ROOT_INO;
    const char *p = rel;
    ext2_inode_t cur_inode;

    if ((rel == NULL) || (rel[0] == '\0'))
    {
        if (out_ino != NULL)
        {
            *out_ino = EXT2_ROOT_INO;
        }
        if (out_inode != NULL)
        {
            return inode_read(EXT2_ROOT_INO, out_inode);
        }
        return ARK_VFS_OK;
    }
    if (inode_read(cur, &cur_inode) != ARK_VFS_OK)
    {
        return ARK_E_IO;
    }
    while (*p != '\0')
    {
        char comp[ARK_VFS_NAME_MAX];
        uint32_t len = 0u;
        uint32_t next = 0u;

        while ((p[len] != '\0') && (p[len] != '/'))
        {
            if ((len + 1u) >= (uint32_t)sizeof(comp))
            {
                return ARK_E_NAMETOOLONG;
            }
            comp[len] = p[len];
            len++;
        }
        comp[len] = '\0';
        if (inode_is_dir(&cur_inode) == 0)
        {
            return ARK_E_NOTDIR;
        }
        {
            int32_t r = dir_lookup(cur, comp, &next, &cur_inode);

            if (r != ARK_VFS_OK)
            {
                return r;
            }
        }
        cur = next;
        p += len;
        while (*p == '/')
        {
            p++;
        }
    }
    if (out_inode != NULL)
    {
        *out_inode = cur_inode;
    }
    if (out_ino != NULL)
    {
        *out_ino = cur;
    }
    return ARK_VFS_OK;
}

/* ============================================================
 * Handles
 * ============================================================ */
static struct ark_vfs_file *p_handle_alloc(void)
{
    uint32_t i;

    for (i = 0u; i < (uint32_t)ARK_VFS_MAX_FDS; i++)
    {
        if (g_ext2_h[i].used == 0u)
        {
            ark_p_memset(&g_ext2_h[i], 0, (ark_size_t)sizeof(g_ext2_h[i]));
            g_ext2_h[i].used = 1u;
            return &g_ext2_h[i];
        }
    }
    return NULL;
}

static void p_handles_reset(void)
{
    uint32_t i;

    for (i = 0u; i < (uint32_t)ARK_VFS_MAX_FDS; i++)
    {
        g_ext2_h[i].used = 0u;
    }
}

/* ============================================================
 * Driver entry points
 * ============================================================ */
static int32_t ext2_mount(struct ark_vfs_mnt *mnt)
{
    uint8_t sb[132];
    uint32_t inodes_count, blocks_count, log_bs, blocks_per_group;
    uint32_t inodes_per_group, first_data, gdt_block, groups, bs, isize;
    uint32_t incompat;
    int32_t r;
    uint64_t need;

    if ((mnt == NULL) || (mnt->be == NULL) || (mnt->be->read == NULL))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (mnt->be->size < (2u * 1024u))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (g_ext2.mounted != 0u)
    {
        return (g_ext2.be == mnt->be) ? ARK_VFS_OK : p_fail(ARK_E_BUSY);
    }
    ark_p_memset(&g_ext2, 0, (ark_size_t)sizeof(g_ext2));
    g_ext2.be = mnt->be;

    if (g_ext2.be->read(g_ext2.be, EXT2_SUPER_OFF, sb, (uint32_t)sizeof(sb)) !=
        (int32_t)sizeof(sb))
    {
        r = p_fail(ARK_E_IO);
        goto fail;
    }
    if (p_le16(sb + 56) != EXT2_SUPER_MAGIC)
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    inodes_count = p_le32(sb + 0);
    blocks_count = p_le32(sb + 4);
    first_data = p_le32(sb + 20);
    log_bs = p_le32(sb + 24);
    blocks_per_group = p_le32(sb + 32);
    inodes_per_group = p_le32(sb + 40);
    incompat = p_le32(sb + 96);
    isize = p_le16(sb + 88);
    if ((p_le32(sb + 76) == 0u) || (isize == 0u))
    {
        isize = EXT2_INODE_MIN;        /* revision 0 fixed inode size */
    }
    if ((isize < EXT2_INODE_MIN) || ((isize & (isize - 1u)) != 0u) ||
        (log_bs > 2u) || (inodes_count < 2u) || (blocks_count < 4u) ||
        (blocks_per_group == 0u) || (inodes_per_group == 0u))
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    if ((incompat & ~EXT2_INCOMPAT_FTYPE) != 0u)
    {
        r = p_fail(ARK_E_NOSYS);
        goto fail;
    }
    bs = 1024u << log_bs;
    if ((isize > bs) || (first_data > 1u))
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    need = (uint64_t)blocks_count * (uint64_t)bs;
    if (need > (uint64_t)mnt->be->size)
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    gdt_block = first_data + 1u;
    groups = (blocks_count + blocks_per_group - 1u) / blocks_per_group;
    if ((groups == 0u) ||
        ((gdt_block * bs + groups * 32u) > mnt->be->size))
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }

    g_ext2.block_size = bs;
    g_ext2.blocks_count = blocks_count;
    g_ext2.inodes_count = inodes_count;
    g_ext2.blocks_per_group = blocks_per_group;
    g_ext2.inodes_per_group = inodes_per_group;
    g_ext2.inode_size = isize;
    g_ext2.first_data_block = first_data;
    g_ext2.gdt_block = gdt_block;
    g_ext2.groups = groups;

    /* Verify the root inode is a directory before declaring success. */
    {
        ext2_inode_t root;
        int32_t rr = inode_read(EXT2_ROOT_INO, &root);

        if ((rr != ARK_VFS_OK) || (inode_is_dir(&root) == 0))
        {
            r = p_fail(ARK_E_INVAL);
            goto fail;
        }
    }

    g_ext2.mounted = 1u;
    g_ext2.last_error = 0;
    p_handles_reset();
    mnt->flags |= (uint8_t)ARK_MNT_RO;
    return ARK_VFS_OK;

fail:
    ark_p_memset(&g_ext2, 0, (ark_size_t)sizeof(g_ext2));
    g_ext2.last_error = r;
    return r;
}

static int32_t ext2_umount(struct ark_vfs_mnt *mnt)
{
    (void)mnt;
    p_handles_reset();
    ark_p_memset(&g_ext2, 0, (ark_size_t)sizeof(g_ext2));
    return ARK_VFS_OK;
}

static int32_t ext2_open(struct ark_vfs_mnt *mnt, const char *rel, int flags,
                         struct ark_vfs_file **out)
{
    uint32_t ino = 0u;
    ext2_inode_t inode;
    struct ark_vfs_file *h;
    int32_t r;

    (void)mnt;
    if ((rel == NULL) || (out == NULL))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (g_ext2.mounted == 0u)
    {
        return p_fail(ARK_E_INVAL);
    }
    if (((flags & ARK_O_ACCMODE) != ARK_O_RDONLY) ||
        ((flags & (ARK_O_CREAT | ARK_O_TRUNC)) != 0))
    {
        return p_fail(ARK_E_ROFS);
    }
    if (rel[0] == '\0')
    {
        return p_fail(ARK_E_ISDIR);
    }
    r = path_resolve(rel, &ino, &inode);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    if (inode_is_dir(&inode) != 0)
    {
        return p_fail(ARK_E_ISDIR);
    }
    if (inode_is_reg(&inode) == 0)
    {
        return p_fail(ARK_E_NOSYS);    /* symlinks / devices are not opened */
    }
    h = p_handle_alloc();
    if (h == NULL)
    {
        return p_fail(ARK_E_FULL);
    }
    h->is_dir = 0u;
    h->ino = ino;
    h->inode = inode;
    h->pos = 0u;
    *out = h;
    return ARK_VFS_OK;
}

static int32_t ext2_close(struct ark_vfs_mnt *mnt, struct ark_vfs_file *f)
{
    (void)mnt;
    if (f == NULL)
    {
        return ARK_E_INVAL;
    }
    f->used = 0u;
    return ARK_VFS_OK;
}

static ark_ssize_t ext2_read(struct ark_vfs_file *f, void *buf, ark_size_t n)
{
    uint32_t got = 0u;
    int32_t r;

    if ((f == NULL) || (f->is_dir != 0u))
    {
        return ARK_E_BADF;
    }
    if (buf == NULL)
    {
        return ARK_E_INVAL;
    }
    if (g_ext2.mounted == 0u)
    {
        return ARK_E_IO;
    }
    if (n == 0u)
    {
        return 0;
    }
    if (f->pos >= f->inode.size)
    {
        return 0;
    }
    r = inode_read_at(&f->inode, f->pos, (uint8_t *)buf, n, &got);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    f->pos += got;
    return (ark_ssize_t)got;
}

static int32_t ext2_seek(struct ark_vfs_file *f, ark_off_t off, int whence)
{
    int64_t base, np;

    if (f == NULL)
    {
        return ARK_E_BADF;
    }
    if (f->is_dir != 0u)
    {
        return ARK_E_INVAL;
    }
    if (whence == ARK_SEEK_SET)
    {
        base = 0;
    }
    else if (whence == ARK_SEEK_CUR)
    {
        base = (int64_t)f->pos;
    }
    else if (whence == ARK_SEEK_END)
    {
        base = (int64_t)f->inode.size;
    }
    else
    {
        return ARK_E_INVAL;
    }
    np = base + off;
    if ((np < 0) || (np > (int64_t)0xFFFFFFFFu))
    {
        return ARK_E_INVAL;
    }
    f->pos = (uint32_t)np;
    return ARK_VFS_OK;
}

static int32_t ext2_stat(struct ark_vfs_mnt *mnt, const char *rel,
                         struct ark_vfs_stat *st)
{
    uint32_t ino = 0u;
    ext2_inode_t inode;
    int32_t r;
    int is_dir;

    (void)mnt;
    if ((rel == NULL) || (st == NULL))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (g_ext2.mounted == 0u)
    {
        return p_fail(ARK_E_INVAL);
    }
    r = path_resolve(rel, &ino, &inode);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    is_dir = inode_is_dir(&inode);
    ark_p_memset(st, 0, (ark_size_t)sizeof(*st));
    st->mode = (uint32_t)(inode.mode & (EXT2_MODE_FMT | 0x0FFFu));
    st->size = (is_dir != 0) ? 0 : (ark_off_t)inode.size;
    st->mtime = inode.mtime;
    st->uid = (uint32_t)inode.uid;
    st->gid = (uint32_t)inode.gid;
    return ARK_VFS_OK;
}

static int32_t ext2_unlink(struct ark_vfs_mnt *mnt, const char *rel)
{
    (void)mnt;
    (void)rel;
    return p_fail(ARK_E_ROFS);
}

static int32_t ext2_mkdir(struct ark_vfs_mnt *mnt, const char *rel)
{
    (void)mnt;
    (void)rel;
    return p_fail(ARK_E_ROFS);
}

static int32_t ext2_rename(struct ark_vfs_mnt *mnt, const char *old_rel,
                           const char *new_rel)
{
    (void)mnt;
    (void)old_rel;
    (void)new_rel;
    return p_fail(ARK_E_ROFS);
}

static int32_t ext2_opendir(struct ark_vfs_mnt *mnt, const char *rel,
                            struct ark_vfs_file **out)
{
    uint32_t ino = 0u;
    ext2_inode_t inode;
    struct ark_vfs_file *h;
    int32_t r;

    (void)mnt;
    if ((rel == NULL) || (out == NULL))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (g_ext2.mounted == 0u)
    {
        return p_fail(ARK_E_INVAL);
    }
    r = path_resolve(rel, &ino, &inode);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    if (inode_is_dir(&inode) == 0)
    {
        return p_fail(ARK_E_NOTDIR);
    }
    h = p_handle_alloc();
    if (h == NULL)
    {
        return p_fail(ARK_E_FULL);
    }
    h->is_dir = 1u;
    h->ino = ino;
    h->inode = inode;
    h->pos = 0u;
    *out = h;
    return ARK_VFS_OK;
}

static int32_t ext2_readdir(struct ark_vfs_file *d, struct ark_vfs_dirent *ent)
{
    if (d == NULL)
    {
        return ARK_E_NOTDIR;
    }
    if (d->is_dir == 0u)
    {
        return ARK_E_NOTDIR;
    }
    if (ent == NULL)
    {
        return ARK_E_INVAL;
    }
    if (g_ext2.mounted == 0u)
    {
        return ARK_E_IO;
    }
    while (d->pos + 8u <= d->inode.size)
    {
        ext2_dirent_t de;
        uint32_t off = d->pos;
        int32_t r;
        ext2_inode_t inode;

        ark_p_memset(&de, 0, (ark_size_t)sizeof(de));
        r = dir_entry_at(&d->inode, off, &de);
        if (r == ARK_E_NOENT)
        {
            return ARK_E_NOENT;
        }
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
        d->pos = off + (uint32_t)de.rec_len;
        if ((de.ino == 0u) || (de.name_len == 0u))
        {
            continue;
        }
        if (name_is_dot(de.name, (uint32_t)de.name_len) != 0)
        {
            continue;
        }
        r = inode_read(de.ino, &inode);
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
        if ((uint32_t)de.name_len >= (uint32_t)ARK_VFS_NAME_MAX)
        {
            return p_fail(ARK_E_NAMETOOLONG);
        }
        ark_p_memset(ent, 0, (ark_size_t)sizeof(*ent));
        ark_p_memcpy(ent->name, de.name, (ark_size_t)de.name_len + 1u);
        ent->mode = (uint32_t)(inode.mode & (EXT2_MODE_FMT | 0x0FFFu));
        ent->size = (inode_is_dir(&inode) != 0) ? (ark_off_t)0
                                                : (ark_off_t)inode.size;
        ent->uid = (uint32_t)inode.uid;
        ent->gid = (uint32_t)inode.gid;
        return ARK_VFS_OK;
    }
    return ARK_E_NOENT;
}

static int32_t ext2_closedir(struct ark_vfs_mnt *mnt, struct ark_vfs_file *d)
{
    (void)mnt;
    if (d != NULL)
    {
        d->used = 0u;
    }
    return ARK_VFS_OK;
}

static ark_ssize_t ext2_write(struct ark_vfs_file *f, const void *buf,
                              ark_size_t n)
{
    (void)f;
    (void)buf;
    (void)n;
    return p_fail(ARK_E_ROFS);
}

static int32_t ext2_truncate(struct ark_vfs_mnt *mnt, struct ark_vfs_file *f,
                             ark_off_t size)
{
    (void)mnt;
    (void)f;
    (void)size;
    return p_fail(ARK_E_ROFS);
}

int32_t ark_vfs_ext2_last_error(void)
{
    return g_ext2.last_error;
}

const char *ark_vfs_ext2_error_name(int32_t err)
{
    switch (err)
    {
        case ARK_VFS_OK:        return "ok";
        case ARK_E_NOENT:       return "ARK_E_NOENT";
        case ARK_E_INVAL:       return "ARK_E_INVAL";
        case ARK_E_FULL:        return "ARK_E_FULL";
        case ARK_E_BADF:        return "ARK_E_BADF";
        case ARK_E_ISDIR:       return "ARK_E_ISDIR";
        case ARK_E_NOTDIR:      return "ARK_E_NOTDIR";
        case ARK_E_ROFS:        return "ARK_E_ROFS";
        case ARK_E_IO:          return "ARK_E_IO";
        case ARK_E_NOSYS:       return "ARK_E_NOSYS";
        case ARK_E_NAMETOOLONG: return "ARK_E_NAMETOOLONG";
        case ARK_E_BUSY:        return "ARK_E_BUSY";
        default:                return "unknown";
    }
}

/* 20 fields, in the order ark_vfs.h declares them.  This driver is
 * read-only: mount() forces ARK_MNT_RO so the core refuses writes before
 * they reach here, and the mutation callbacks answer ARK_E_ROFS as well. */
const ark_vfs_fsdrv_t ark_vfs_ext2_fsdrv = {
    "ext2",
    ARK_FS_CAP_READ | ARK_FS_CAP_DIR | ARK_FS_CAP_STAT,
    ext2_mount,
    ext2_umount,
    ext2_open,
    ext2_close,
    ext2_read,
    ext2_write,
    ext2_seek,
    ext2_stat,
    ext2_unlink,
    ext2_mkdir,
    ext2_rename,
    ext2_opendir,
    ext2_readdir,
    ext2_closedir,
    NULL,           /* chmod    */
    NULL,           /* chown    */
    ext2_truncate,
    NULL,           /* utimes   */
    NULL            /* write_at: core falls back to open+lseek+write */
};

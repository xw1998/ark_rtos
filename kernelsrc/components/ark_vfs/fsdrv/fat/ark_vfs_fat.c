/**
* @file ark_vfs_fat.c
* @brief FAT12/FAT16/FAT32 over an ark_vfs block backend - see ark_vfs_fat.h
*
* Layout on disk (all little endian, 512 byte sectors):
*
*   [boot][reserved...][FAT 0][FAT 1]...[root dir (FAT12/16)][data clusters...]
*
* One static volume state lives in .bss: one FAT volume is mounted at a time.
* No heap, no libc, no cache other than the caller's buffers - every read and
* write goes straight to the backend at the byte offset it belongs to.  That
* is why the driver stays small: FAT's structures are all fixed-size byte
* records, and the backend contract already lets us read/write any slice.
*/

#include "ark_vfs_fat.h"
#include "ark_vfs_priv.h"

/* ============================================================
 * Constants
 * ============================================================ */
#define FAT_BPS              512u      /* sector size; mount accepts 512 only */
#define FAT_DIRENT           32u
#define FAT_MAX_SPC          128u

#define FAT_ATTR_READONLY    0x01u
#define FAT_ATTR_VOLID       0x08u
#define FAT_ATTR_DIR         0x10u
#define FAT_ATTR_ARCHIVE     0x20u
#define FAT_ATTR_LFN         0x0Fu

#define FAT_MIN_CLUSTERS_16  4085u
#define FAT_MIN_CLUSTERS_32  65525u

/* A single zero sector used for clearing clusters and metadata areas. */
static const uint8_t g_fat_zero[FAT_BPS] = { 0 };

/* ============================================================
 * State
 * ============================================================ */
typedef struct
{
    uint32_t start_cluster;    /* 0 = fixed root directory (FAT12/16) */
} fat_dir_t;

typedef struct
{
    ark_vfs_backend_t *be;
    uint8_t  mounted;
    uint8_t  fat_type;         /* 12, 16 or 32 */
    uint8_t  spc;              /* sectors per cluster */
    uint8_t  num_fats;
    uint16_t reserved;
    uint16_t root_entries;
    uint32_t cluster_size;
    uint32_t root_dir_sectors;
    uint32_t fat_size;         /* sectors per FAT */
    uint32_t total_sectors;
    uint32_t first_fat_sector;
    uint32_t first_root_sector;
    uint32_t first_data_sector;
    uint32_t root_cluster;     /* FAT32 only */
    uint32_t cluster_count;    /* clusters 2 .. cluster_count+1 are valid */
    uint32_t max_cluster;
    uint32_t alloc_hint;
    int32_t  last_error;
} fat_vol_t;

typedef struct
{
    uint16_t units[ARK_VFS_NAME_MAX - 1u];
    uint8_t  valid;
    uint8_t  total;
    uint8_t  seen;
    uint8_t  expected;
    uint8_t  checksum;
} fat_lfn_t;

typedef struct
{
    fat_dir_t dir;
    uint32_t  next_index;
    fat_lfn_t lfn;
} fat_scan_t;

typedef struct
{
    fat_dir_t dir;
    uint32_t  short_index;
    uint8_t   n_lfn;
    uint8_t   short_name[11];
    uint8_t   ntres;
    uint8_t   attr;
    uint32_t  first_cluster;
    uint32_t  size;
    uint16_t  wrt_time;
    uint16_t  wrt_date;
    char      name[ARK_VFS_NAME_MAX];
} fat_info_t;

struct ark_vfs_file
{
    uint8_t   used;
    uint8_t   is_dir;
    uint8_t   writable;
    uint32_t  pos;
    /* file handles */
    fat_dir_t dir;             /* directory holding the entry */
    uint8_t   short_name[11];
    uint32_t  first_cluster;
    uint32_t  size;
    /* directory handles */
    fat_scan_t scan;
};

static fat_vol_t g_fat;
static struct ark_vfs_file g_fat_h[ARK_VFS_MAX_FDS];

/* ============================================================
 * Small helpers (no libc)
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

static void p_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void p_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static char p_upper(char c)
{
    if ((c >= 'a') && (c <= 'z'))
    {
        return (char)(c - 'a' + 'A');
    }
    return c;
}

static char p_lower(char c)
{
    if ((c >= 'A') && (c <= 'Z'))
    {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static int p_ci_equal(const char *a, const char *b)
{
    while ((*a != '\0') && (*b != '\0'))
    {
        if (p_upper(*a) != p_upper(*b))
        {
            return 0;
        }
        a++;
        b++;
    }
    return (*a == *b) ? 1 : 0;
}

static int p_bytes_eq(const uint8_t *a, const uint8_t *b, ark_size_t n)
{
    ark_size_t i;

    for (i = 0u; i < n; i++)
    {
        if (a[i] != b[i])
        {
            return 0;
        }
    }
    return 1;
}

static int32_t p_fail(int32_t err)
{
    g_fat.last_error = err;
    return err;
}

/* ============================================================
 * Backend I/O (byte granular, bounds checked against be->size)
 * ============================================================ */
static int32_t p_rd(uint32_t off, void *buf, uint32_t len)
{
    int32_t r;

    if ((g_fat.be == NULL) || (g_fat.be->read == NULL))
    {
        return ARK_E_IO;
    }
    if ((off > g_fat.be->size) || (len > (g_fat.be->size - off)))
    {
        return ARK_E_IO;
    }
    r = g_fat.be->read(g_fat.be, off, buf, len);
    return (r == (int32_t)len) ? ARK_VFS_OK : ARK_E_IO;
}

static int32_t p_wr(uint32_t off, const void *buf, uint32_t len)
{
    int32_t r;

    if ((g_fat.be == NULL) || (g_fat.be->write == NULL))
    {
        return ARK_E_IO;
    }
    if ((off > g_fat.be->size) || (len > (g_fat.be->size - off)))
    {
        return ARK_E_IO;
    }
    r = g_fat.be->write(g_fat.be, off, buf, len);
    return (r == (int32_t)len) ? ARK_VFS_OK : ARK_E_IO;
}

/* ============================================================
 * Geometry helpers
 * ============================================================ */
static uint32_t p_cluster_size(void)
{
    return (uint32_t)g_fat.spc * FAT_BPS;
}

static int p_cluster_valid(uint32_t c)
{
    return (c >= 2u) && (c <= g_fat.max_cluster);
}

static uint32_t p_cluster_sector(uint32_t c)
{
    return g_fat.first_data_sector + (c - 2u) * (uint32_t)g_fat.spc;
}

static int p_is_eoc(uint32_t v)
{
    if (g_fat.fat_type == 12u)
    {
        return (v >= 0xFF8u) ? 1 : 0;
    }
    if (g_fat.fat_type == 16u)
    {
        return (v >= 0xFFF8u) ? 1 : 0;
    }
    return (v >= 0x0FFFFFF8u) ? 1 : 0;
}

static int p_is_bad(uint32_t v)
{
    if (g_fat.fat_type == 12u)
    {
        return (v == 0xFF7u) ? 1 : 0;
    }
    if (g_fat.fat_type == 16u)
    {
        return (v == 0xFFF7u) ? 1 : 0;
    }
    return (v == 0x0FFFFFF7u) ? 1 : 0;
}

static uint32_t p_eoc_value(void)
{
    if (g_fat.fat_type == 12u)
    {
        return 0xFFFu;
    }
    if (g_fat.fat_type == 16u)
    {
        return 0xFFFFu;
    }
    return 0x0FFFFFFFu;
}

/* ============================================================
 * FAT table access
 * ============================================================ */
static int32_t p_fat_get(uint32_t cluster, uint32_t *out)
{
    uint8_t b[4];
    uint32_t base = g_fat.first_fat_sector * FAT_BPS;
    int32_t r;

    if (cluster > g_fat.max_cluster)
    {
        return ARK_E_IO;
    }
    if (g_fat.fat_type == 12u)
    {
        uint32_t v;

        r = p_rd(base + cluster + (cluster >> 1), b, 2u);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        v = (uint32_t)b[0] | ((uint32_t)b[1] << 8);
        *out = ((cluster & 1u) != 0u) ? (v >> 4) : (v & 0x0FFFu);
    }
    else if (g_fat.fat_type == 16u)
    {
        r = p_rd(base + cluster * 2u, b, 2u);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        *out = (uint32_t)b[0] | ((uint32_t)b[1] << 8);
    }
    else
    {
        r = p_rd(base + cluster * 4u, b, 4u);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        *out = p_le32(b) & 0x0FFFFFFFu;
    }
    return ARK_VFS_OK;
}

/* Write one entry into every FAT copy.  @p cluster is trusted: the caller
 * (format) also uses this for entries 0 and 1, which are not data clusters. */
static int32_t p_fat_set_raw(uint32_t cluster, uint32_t value)
{
    uint32_t f;

    for (f = 0u; f < (uint32_t)g_fat.num_fats; f++)
    {
        uint32_t base = (g_fat.first_fat_sector + f * g_fat.fat_size) * FAT_BPS;
        int32_t r;

        if (g_fat.fat_type == 12u)
        {
            uint8_t b[2];
            uint32_t v;

            r = p_rd(base + cluster + (cluster >> 1), b, 2u);
            if (r != ARK_VFS_OK)
            {
                return r;
            }
            v = (uint32_t)b[0] | ((uint32_t)b[1] << 8);
            if ((cluster & 1u) != 0u)
            {
                v = (v & 0x000Fu) | ((value & 0x0FFFu) << 4);
            }
            else
            {
                v = (v & 0xF000u) | (value & 0x0FFFu);
            }
            b[0] = (uint8_t)(v & 0xFFu);
            b[1] = (uint8_t)((v >> 8) & 0xFFu);
            r = p_wr(base + cluster + (cluster >> 1), b, 2u);
        }
        else if (g_fat.fat_type == 16u)
        {
            uint8_t b[2];

            b[0] = (uint8_t)(value & 0xFFu);
            b[1] = (uint8_t)((value >> 8) & 0xFFu);
            r = p_wr(base + cluster * 2u, b, 2u);
        }
        else
        {
            uint8_t b[4];
            uint32_t cur;

            r = p_rd(base + cluster * 4u, b, 4u);
            if (r != ARK_VFS_OK)
            {
                return r;
            }
            cur = (p_le32(b) & 0xF0000000u) | (value & 0x0FFFFFFFu);
            p_wr32(b, cur);
            r = p_wr(base + cluster * 4u, b, 4u);
        }
        if (r != ARK_VFS_OK)
        {
            return r;
        }
    }
    return ARK_VFS_OK;
}

static int32_t p_fat_set(uint32_t cluster, uint32_t value)
{
    if (!p_cluster_valid(cluster))
    {
        return ARK_E_IO;
    }
    return p_fat_set_raw(cluster, value);
}

/** @brief Next cluster of a chain.  ARK_E_NOENT means "end of chain". */
static int32_t p_fat_next(uint32_t cluster, uint32_t *out)
{
    uint32_t v;
    int32_t r = p_fat_get(cluster, &v);

    if (r != ARK_VFS_OK)
    {
        return r;
    }
    if (p_is_eoc(v) != 0)
    {
        return ARK_E_NOENT;
    }
    if ((p_is_bad(v) != 0) || !p_cluster_valid(v))
    {
        return ARK_E_IO;
    }
    *out = v;
    return ARK_VFS_OK;
}

/** @brief The n-th cluster of a chain (0 = first). */
static int32_t p_chain_nth(uint32_t first, uint32_t n, uint32_t *out)
{
    uint32_t c = first;
    uint32_t i;

    if (!p_cluster_valid(first))
    {
        return ARK_E_IO;
    }
    if (n >= g_fat.cluster_count)
    {
        return ARK_E_NOENT;
    }
    for (i = 0u; i < n; i++)
    {
        int32_t r = p_fat_next(c, &c);

        if (r != ARK_VFS_OK)
        {
            return r;
        }
    }
    *out = c;
    return ARK_VFS_OK;
}

static int32_t p_chain_count(uint32_t first, uint32_t *count)
{
    uint32_t c = first;
    uint32_t n = 0u;

    if (!p_cluster_valid(first))
    {
        return ARK_E_IO;
    }
    for (;;)
    {
        uint32_t v;
        int32_t r = p_fat_get(c, &v);

        if (r != ARK_VFS_OK)
        {
            return r;
        }
        n++;
        if (p_is_eoc(v) != 0)
        {
            break;
        }
        if ((p_is_bad(v) != 0) || !p_cluster_valid(v))
        {
            return ARK_E_IO;
        }
        if (n > g_fat.cluster_count)
        {
            return ARK_E_IO;
        }
        c = v;
    }
    *count = n;
    return ARK_VFS_OK;
}

static int32_t p_chain_last(uint32_t first, uint32_t *last)
{
    uint32_t c = first;
    uint32_t n = 0u;

    if (!p_cluster_valid(first))
    {
        return ARK_E_IO;
    }
    for (;;)
    {
        uint32_t v;
        int32_t r = p_fat_get(c, &v);

        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if (p_is_eoc(v) != 0)
        {
            *last = c;
            return ARK_VFS_OK;
        }
        if ((p_is_bad(v) != 0) || !p_cluster_valid(v))
        {
            return ARK_E_IO;
        }
        if (++n > g_fat.cluster_count)
        {
            return ARK_E_IO;
        }
        c = v;
    }
}

static int32_t p_zero_sectors(uint32_t sector, uint32_t count)
{
    uint32_t i;

    for (i = 0u; i < count; i++)
    {
        int32_t r = p_wr((sector + i) * FAT_BPS, g_fat_zero, FAT_BPS);

        if (r != ARK_VFS_OK)
        {
            return r;
        }
    }
    return ARK_VFS_OK;
}

static int32_t p_zero_cluster(uint32_t c)
{
    return p_zero_sectors(p_cluster_sector(c), (uint32_t)g_fat.spc);
}

static int32_t p_free_chain(uint32_t first)
{
    uint32_t c = first;
    uint32_t guard = 0u;

    if (!p_cluster_valid(first))
    {
        return ARK_E_IO;
    }
    while (guard++ <= g_fat.cluster_count)
    {
        uint32_t next;
        int32_t r = p_fat_get(c, &next);

        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_fat_set(c, 0u);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if (p_is_eoc(next) != 0)
        {
            return ARK_VFS_OK;
        }
        if ((p_is_bad(next) != 0) || !p_cluster_valid(next))
        {
            return ARK_E_IO;
        }
        c = next;
    }
    return ARK_E_IO;
}

/** @brief Claim one free cluster, mark it EOC and clear its bytes. */
static int32_t p_alloc_cluster(uint32_t *out)
{
    uint32_t start = g_fat.alloc_hint;
    uint32_t i;

    if ((start < 2u) || (start > g_fat.max_cluster))
    {
        start = 2u;
    }
    for (i = 0u; i < g_fat.cluster_count; i++)
    {
        uint32_t c = 2u + ((start - 2u + i) % g_fat.cluster_count);
        uint32_t v;
        int32_t r = p_fat_get(c, &v);

        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if (v == 0u)
        {
            r = p_fat_set(c, p_eoc_value());
            if (r != ARK_VFS_OK)
            {
                return r;
            }
            r = p_zero_cluster(c);
            if (r != ARK_VFS_OK)
            {
                (void)p_fat_set(c, 0u);
                return r;
            }
            g_fat.alloc_hint = (c < g_fat.max_cluster) ? (c + 1u) : 2u;
            *out = c;
            return ARK_VFS_OK;
        }
    }
    return ARK_E_NOSPC;
}

/* ============================================================
 * Time: DOS date/time <-> seconds (UTC, from ark_vfs_now_sec())
 * ============================================================ */
static void p_dos_now(uint16_t *date, uint16_t *time)
{
    uint32_t secs = ark_vfs_now_sec();
    uint32_t days, rem, h, mi, s, z, era, doe, yoe, yy, doy, mp, d, m;

    if (secs == 0u)
    {
        *date = 0u;
        *time = 0u;
        return;
    }
    days = secs / 86400u;
    rem = secs % 86400u;
    h = rem / 3600u;
    rem %= 3600u;
    mi = rem / 60u;
    s = rem % 60u;
    z = days + 719468u;
    era = z / 146097u;
    doe = z - era * 146097u;
    yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    yy = yoe + era * 400u;
    doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    mp = (5u * doy + 2u) / 153u;
    d = doy - (153u * mp + 2u) / 5u + 1u;
    m = (mp < 10u) ? (mp + 3u) : (mp - 9u);
    if (m <= 2u)
    {
        yy += 1u;
    }
    if (yy < 1980u)
    {
        *date = 0u;
        *time = 0u;
        return;
    }
    if (yy > 2107u)
    {
        yy = 2107u;
    }
    *date = (uint16_t)(((yy - 1980u) << 9) | (m << 5) | d);
    *time = (uint16_t)((h << 11) | (mi << 5) | (s / 2u));
}

static uint32_t p_dos_to_unix(uint16_t date, uint16_t time)
{
    uint32_t y, mo, d, h, mi, s, yoe, doe;
    int32_t yy, era, doy;
    int64_t days;

    if (date == 0u)
    {
        return 0u;
    }
    y = 1980u + (uint32_t)(date >> 9);
    mo = (uint32_t)((date >> 5) & 0x0Fu);
    d = (uint32_t)(date & 0x1Fu);
    h = (uint32_t)(time >> 11);
    mi = (uint32_t)((time >> 5) & 0x3Fu);
    s = (uint32_t)(time & 0x1Fu) * 2u;
    if ((mo < 1u) || (mo > 12u) || (d < 1u) || (d > 31u))
    {
        return 0u;
    }
    yy = (int32_t)y - ((mo <= 2u) ? 1 : 0);
    era = (yy >= 0 ? yy : yy - 399) / 400;
    yoe = (uint32_t)(yy - era * 400);
    doy = (153 * ((int32_t)mo + ((mo > 2u) ? -3 : 9)) + 2) / 5 + (int32_t)d - 1;
    doe = yoe * 365u + yoe / 4u - yoe / 100u + (uint32_t)doy;
    days = (int64_t)era * 146097 + (int64_t)doe - 719468;
    if (days < 0)
    {
        return 0u;
    }
    return (uint32_t)days * 86400u + h * 3600u + mi * 60u + s;
}

/* ============================================================
 * 8.3 and LFN names
 * ============================================================ */
static uint8_t p_lfn_checksum(const uint8_t short11[11])
{
    uint8_t sum = 0u;
    uint32_t i;

    for (i = 0u; i < 11u; i++)
    {
        sum = (uint8_t)(((sum & 1u) != 0u ? 0x80u : 0u) + (sum >> 1) + short11[i]);
    }
    return sum;
}

static void p_lfn_reset(fat_lfn_t *l)
{
    uint32_t i;

    l->valid = 0u;
    l->total = 0u;
    l->seen = 0u;
    l->expected = 0u;
    l->checksum = 0u;
    for (i = 0u; i < (uint32_t)(ARK_VFS_NAME_MAX - 1u); i++)
    {
        l->units[i] = 0xFFFFu;
    }
}

static const uint8_t g_lfn_off[13] = { 1u, 3u, 5u, 7u, 9u, 14u, 16u, 18u, 20u, 22u, 24u, 28u, 30u };

static void p_lfn_store(fat_lfn_t *l, uint8_t num, const uint8_t *raw)
{
    uint32_t base = (uint32_t)(num - 1u) * 13u;
    uint32_t j;

    for (j = 0u; j < 13u; j++)
    {
        uint32_t pos = base + j;

        if (pos < (uint32_t)(ARK_VFS_NAME_MAX - 1u))
        {
            l->units[pos] = p_le16(raw + g_lfn_off[j]);
        }
    }
}

static void p_lfn_feed(fat_lfn_t *l, const uint8_t *raw)
{
    uint8_t seq = raw[0];
    uint8_t num = (uint8_t)(seq & 0x1Fu);

    if ((seq & 0x80u) != 0u)
    {
        l->valid = 0u;
        return;
    }
    if ((seq & 0x40u) != 0u)
    {
        /* First LFN slot on disk: highest sequence number. */
        p_lfn_reset(l);
        if ((num < 1u) || (num > 20u))
        {
            return;
        }
        l->valid = 1u;
        l->total = num;
        l->seen = 1u;
        l->expected = (uint8_t)(num - 1u);
        l->checksum = raw[13];
        p_lfn_store(l, num, raw);
        return;
    }
    if ((l->valid == 0u) || (num == 0u) || (num != l->expected) ||
        (raw[13] != l->checksum) || (l->seen >= l->total))
    {
        l->valid = 0u;
        return;
    }
    p_lfn_store(l, num, raw);
    l->seen++;
    l->expected = (uint8_t)(num - 1u);
}

static int p_lfn_complete(const fat_lfn_t *l, const uint8_t short11[11])
{
    if ((l->valid == 0u) || (l->expected != 0u) || (l->seen != l->total))
    {
        return 0;
    }
    return (l->checksum == p_lfn_checksum(short11)) ? 1 : 0;
}

static void p_lfn_decode(const fat_lfn_t *l, char *out, uint32_t cap)
{
    uint32_t i, n = 0u;

    for (i = 0u; i < (uint32_t)(ARK_VFS_NAME_MAX - 1u); i++)
    {
        uint16_t u = l->units[i];

        if ((u == 0x0000u) || (u == 0xFFFFu))
        {
            break;
        }
        if ((n + 1u) >= cap)
        {
            break;
        }
        out[n++] = ((u >= 0x20u) && (u < 0x7Fu)) ? (char)u : '?';
    }
    out[n] = '\0';
}

static void p_short_decode(const uint8_t short11[11], uint8_t ntres, char *out, uint32_t cap)
{
    uint32_t i, n = 0u;
    char base[9];
    char ext[4];
    uint32_t bl = 0u;
    uint32_t el = 0u;

    for (i = 0u; i < 8u; i++)
    {
        uint8_t c = short11[i];

        if (c == ' ')
        {
            break;
        }
        if ((i == 0u) && (c == 0x05u))
        {
            c = 0xE5u;
        }
        base[bl++] = (char)c;
    }
    for (i = 0u; i < 3u; i++)
    {
        uint8_t c = short11[8u + i];

        if (c == ' ')
        {
            break;
        }
        ext[el++] = (char)c;
    }
    if ((ntres & 0x08u) != 0u)
    {
        for (i = 0u; i < bl; i++)
        {
            base[i] = p_lower(base[i]);
        }
    }
    if ((ntres & 0x10u) != 0u)
    {
        for (i = 0u; i < el; i++)
        {
            ext[i] = p_lower(ext[i]);
        }
    }
    for (i = 0u; (i < bl) && ((n + 1u) < cap); i++)
    {
        out[n++] = base[i];
    }
    if ((el > 0u) && ((n + 1u) < cap))
    {
        out[n++] = '.';
    }
    for (i = 0u; (i < el) && ((n + 1u) < cap); i++)
    {
        out[n++] = ext[i];
    }
    out[n] = '\0';
}

static int p_name_char_ok(char c)
{
    unsigned char u = (unsigned char)c;

    if ((u < 0x20u) || (u >= 0x7Fu))
    {
        return 0;
    }
    switch (c)
    {
        case ' ':
        case '"':
        case '*':
        case '+':
        case ',':
        case '/':
        case ':':
        case ';':
        case '<':
        case '=':
        case '>':
        case '?':
        case '[':
        case '\\':
        case ']':
        case '|':
            return 0;
        default:
            return 1;
    }
}

/** @brief Client name -> 8.3 short name.  LFN write is not supported. */
static int32_t p_name_encode(const char *name, uint8_t out[11], uint8_t *ntres_out)
{
    uint32_t len = ark_p_strlen(name);
    uint32_t i, dot = len;
    uint32_t base_len, ext_len;
    int has_upper_b = 0, has_lower_b = 0, has_letter_b = 0;
    int has_upper_e = 0, has_lower_e = 0, has_letter_e = 0;
    uint8_t ntres = 0u;

    if (len == 0u)
    {
        return ARK_E_INVAL;
    }
    if (len > 12u)
    {
        return ARK_E_NAMETOOLONG;
    }
    for (i = 0u; i < len; i++)
    {
        if (name[i] == '.')
        {
            dot = i;
        }
    }
    if (dot == 0u)
    {
        return ARK_E_INVAL;         /* ".name" needs LFN */
    }
    if (dot < len)
    {
        base_len = dot;
        ext_len = len - dot - 1u;
    }
    else
    {
        base_len = len;
        ext_len = 0u;
    }
    if ((base_len == 0u) || (base_len > 8u) || (ext_len > 3u))
    {
        return ARK_E_NAMETOOLONG;
    }
    for (i = 0u; i < base_len; i++)
    {
        if (name[i] == '.')
        {
            return ARK_E_INVAL;
        }
    }
    for (i = 0u; i < ext_len; i++)
    {
        if (name[dot + 1u + i] == '.')
        {
            return ARK_E_INVAL;
        }
    }
    ark_p_memset(out, ' ', 11u);
    for (i = 0u; i < base_len; i++)
    {
        char c = name[i];

        if (p_name_char_ok(c) == 0)
        {
            return ARK_E_INVAL;
        }
        if ((c >= 'a') && (c <= 'z'))
        {
            has_lower_b = 1;
            has_letter_b = 1;
            c = (char)(c - 'a' + 'A');
        }
        else if ((c >= 'A') && (c <= 'Z'))
        {
            has_upper_b = 1;
            has_letter_b = 1;
        }
        out[i] = (uint8_t)c;
    }
    for (i = 0u; i < ext_len; i++)
    {
        char c = name[dot + 1u + i];

        if (p_name_char_ok(c) == 0)
        {
            return ARK_E_INVAL;
        }
        if ((c >= 'a') && (c <= 'z'))
        {
            has_lower_e = 1;
            has_letter_e = 1;
            c = (char)(c - 'a' + 'A');
        }
        else if ((c >= 'A') && (c <= 'Z'))
        {
            has_upper_e = 1;
            has_letter_e = 1;
        }
        out[8u + i] = (uint8_t)c;
    }
    if ((has_letter_b != 0) && (has_lower_b != 0) && (has_upper_b == 0))
    {
        ntres |= 0x08u;
    }
    if ((has_letter_e != 0) && (has_lower_e != 0) && (has_upper_e == 0))
    {
        ntres |= 0x10u;
    }
    *ntres_out = ntres;
    return ARK_VFS_OK;
}

/* ============================================================
 * Directory entries
 * ============================================================ */
static void p_dir_root(fat_dir_t *d)
{
    d->start_cluster = (g_fat.fat_type == 32u) ? g_fat.root_cluster : 0u;
}

static int p_is_root(const fat_dir_t *d)
{
    uint32_t root_start = (g_fat.fat_type == 32u) ? g_fat.root_cluster : 0u;

    return (d->start_cluster == root_start) ? 1 : 0;
}

static void p_scan_init(fat_scan_t *sc, const fat_dir_t *dir)
{
    sc->dir = *dir;
    sc->next_index = 0u;
    p_lfn_reset(&sc->lfn);
}

static int32_t p_dir_slot_off(const fat_dir_t *d, uint32_t idx, uint32_t *off)
{
    if (d->start_cluster == 0u)
    {
        if (idx >= (uint32_t)g_fat.root_entries)
        {
            return ARK_E_NOENT;
        }
        *off = (g_fat.first_root_sector * FAT_BPS) + idx * FAT_DIRENT;
        return ARK_VFS_OK;
    }
    else
    {
        uint32_t epc = p_cluster_size() / FAT_DIRENT;
        uint32_t ci = idx / epc;
        uint32_t c;
        int32_t r;

        if (!p_cluster_valid(d->start_cluster))
        {
            return ARK_E_IO;
        }
        if (ci >= g_fat.cluster_count)
        {
            return ARK_E_NOENT;
        }
        r = p_chain_nth(d->start_cluster, ci, &c);
        if (r == ARK_E_NOENT)
        {
            return ARK_E_NOENT;
        }
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        *off = (p_cluster_sector(c) * FAT_BPS) + ((idx % epc) * FAT_DIRENT);
        return ARK_VFS_OK;
    }
}

/** @brief Next real entry of a directory (LFN assembled, deleted/volume dots
 *  skipped).  Returns ARK_E_NOENT at the end. */
static int32_t p_scan_next(fat_scan_t *sc, fat_info_t *info)
{
    for (;;)
    {
        uint32_t idx = sc->next_index;
        uint32_t off;
        uint8_t raw[FAT_DIRENT];
        fat_info_t tmp;
        int32_t r;

        r = p_dir_slot_off(&sc->dir, idx, &off);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_rd(off, raw, FAT_DIRENT);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        sc->next_index++;

        if (raw[0] == 0x00u)
        {
            return ARK_E_NOENT;           /* end-of-directory marker */
        }
        if (raw[0] == 0xE5u)
        {
            p_lfn_reset(&sc->lfn);
            continue;
        }
        if (raw[11] == FAT_ATTR_LFN)
        {
            p_lfn_feed(&sc->lfn, raw);
            continue;
        }

        ark_p_memset(&tmp, 0, (ark_size_t)sizeof(tmp));
        tmp.dir = sc->dir;
        tmp.short_index = idx;
        ark_p_memcpy(tmp.short_name, raw, 11u);
        tmp.ntres = raw[12];
        tmp.attr = raw[11];
        tmp.first_cluster = (uint32_t)p_le16(raw + 26);
        if (g_fat.fat_type == 32u)
        {
            tmp.first_cluster |= ((uint32_t)p_le16(raw + 20) << 16);
        }
        tmp.first_cluster &= 0x0FFFFFFFu;
        tmp.size = p_le32(raw + 28);
        tmp.wrt_time = p_le16(raw + 22);
        tmp.wrt_date = p_le16(raw + 24);

        if (p_lfn_complete(&sc->lfn, tmp.short_name) != 0)
        {
            tmp.n_lfn = sc->lfn.total;
            p_lfn_decode(&sc->lfn, tmp.name, (uint32_t)sizeof(tmp.name));
        }
        else
        {
            tmp.n_lfn = 0u;
            p_short_decode(tmp.short_name, tmp.ntres, tmp.name, (uint32_t)sizeof(tmp.name));
        }
        p_lfn_reset(&sc->lfn);

        if ((tmp.attr & FAT_ATTR_VOLID) != 0u)
        {
            continue;                     /* volume label, not a file */
        }
        if ((tmp.name[0] == '.') &&
            ((tmp.name[1] == '\0') ||
             ((tmp.name[1] == '.') && (tmp.name[2] == '\0'))))
        {
            continue;                     /* "." and ".." */
        }
        if (info != NULL)
        {
            *info = tmp;
        }
        return ARK_VFS_OK;
    }
}

static int32_t p_dir_find(const fat_dir_t *dir, const char *name, fat_info_t *out)
{
    fat_scan_t sc;
    fat_info_t info;

    p_scan_init(&sc, dir);
    for (;;)
    {
        int32_t r = p_scan_next(&sc, &info);

        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if (p_ci_equal(info.name, name) != 0)
        {
            if (out != NULL)
            {
                *out = info;
            }
            return ARK_VFS_OK;
        }
    }
}

static void p_put_short(uint8_t raw[FAT_DIRENT], const uint8_t short11[11],
                        uint8_t ntres, uint8_t attr, uint32_t cluster,
                        uint32_t size, uint16_t ddate, uint16_t dtime)
{
    ark_p_memset(raw, 0, FAT_DIRENT);
    ark_p_memcpy(raw, short11, 11u);
    raw[11] = attr;
    raw[12] = ntres;
    raw[13] = 0u;
    p_wr16(raw + 14, dtime);
    p_wr16(raw + 16, ddate);
    p_wr16(raw + 18, ddate);
    if (g_fat.fat_type == 32u)
    {
        p_wr16(raw + 20, (uint16_t)(cluster >> 16));
    }
    p_wr16(raw + 22, dtime);
    p_wr16(raw + 24, ddate);
    p_wr16(raw + 26, (uint16_t)(cluster & 0xFFFFu));
    p_wr32(raw + 28, size);
}

/** @brief Append one 32-byte slot to a directory, growing cluster dirs. */
static int32_t p_dir_append_raw(const fat_dir_t *dir, const uint8_t raw[FAT_DIRENT],
                                uint32_t *out_idx)
{
    uint32_t idx;
    int32_t r;

    if (dir->start_cluster == 0u)
    {
        uint32_t i;

        for (i = 0u; i < (uint32_t)g_fat.root_entries; i++)
        {
            uint32_t off;
            uint8_t fb;

            r = p_dir_slot_off(dir, i, &off);
            if (r != ARK_VFS_OK)
            {
                return r;
            }
            r = p_rd(off, &fb, 1u);
            if (r != ARK_VFS_OK)
            {
                return r;
            }
            if ((fb == 0x00u) || (fb == 0xE5u))
            {
                idx = i;
                goto have_slot;
            }
        }
        return ARK_E_FULL;
    }

    for (idx = 0u; ; idx++)
    {
        uint32_t off;
        uint8_t fb;

        r = p_dir_slot_off(dir, idx, &off);
        if (r == ARK_E_NOENT)
        {
            break;
        }
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_rd(off, &fb, 1u);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if ((fb == 0x00u) || (fb == 0xE5u))
        {
            goto have_slot;
        }
    }
    {
        /* All slots used: add a cluster to the directory chain. */
        uint32_t epc = p_cluster_size() / FAT_DIRENT;
        uint32_t nclusters = idx / epc;
        uint32_t last;
        uint32_t nc;

        if (nclusters == 0u)
        {
            return ARK_E_IO;
        }
        r = p_chain_nth(dir->start_cluster, nclusters - 1u, &last);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_alloc_cluster(&nc);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_fat_set(last, nc);
        if (r != ARK_VFS_OK)
        {
            (void)p_free_chain(nc);
            return r;
        }
    }

have_slot:
    {
        uint32_t off;

        r = p_dir_slot_off(dir, idx, &off);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_wr(off, raw, FAT_DIRENT);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
    }
    if (out_idx != NULL)
    {
        *out_idx = idx;
    }
    return ARK_VFS_OK;
}

static int32_t p_dir_delete_slots(const fat_info_t *info)
{
    uint32_t first = info->short_index - (uint32_t)info->n_lfn;
    uint32_t i;
    const uint8_t del = 0xE5u;

    for (i = first; i <= info->short_index; i++)
    {
        uint32_t off;
        int32_t r = p_dir_slot_off(&info->dir, i, &off);

        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_wr(off, &del, 1u);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
    }
    return ARK_VFS_OK;
}

static int32_t p_dir_find_short(const fat_dir_t *dir, const uint8_t short11[11],
                                fat_info_t *out)
{
    fat_scan_t sc;
    fat_info_t info;

    p_scan_init(&sc, dir);
    for (;;)
    {
        int32_t r = p_scan_next(&sc, &info);

        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if (p_bytes_eq(info.short_name, short11, 11u) != 0)
        {
            if (out != NULL)
            {
                *out = info;
            }
            return ARK_VFS_OK;
        }
    }
}

static int32_t p_dir_update_entry(const fat_dir_t *dir, const uint8_t short11[11],
                                  uint32_t cluster, uint32_t size)
{
    fat_info_t info;
    uint32_t off;
    uint8_t raw[FAT_DIRENT];
    uint16_t ddate, dtime;
    int32_t r;

    r = p_dir_find_short(dir, short11, &info);
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    r = p_dir_slot_off(dir, info.short_index, &off);
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    r = p_rd(off, raw, FAT_DIRENT);
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    p_dos_now(&ddate, &dtime);
    if (g_fat.fat_type == 32u)
    {
        p_wr16(raw + 20, (uint16_t)(cluster >> 16));
    }
    p_wr16(raw + 26, (uint16_t)(cluster & 0xFFFFu));
    p_wr32(raw + 28, size);
    p_wr16(raw + 22, dtime);
    p_wr16(raw + 24, ddate);
    return p_wr(off, raw, FAT_DIRENT);
}

static int32_t p_create_entry(const fat_dir_t *dir, const uint8_t short11[11],
                              uint8_t ntres, uint8_t attr, uint32_t cluster,
                              uint32_t size, fat_info_t *out)
{
    uint8_t raw[FAT_DIRENT];
    uint16_t ddate, dtime;
    uint32_t idx;
    int32_t r;

    p_dos_now(&ddate, &dtime);
    p_put_short(raw, short11, ntres, attr, cluster, size, ddate, dtime);
    r = p_dir_append_raw(dir, raw, &idx);
    if (r != ARK_VFS_OK)
    {
        return r;
    }
    if (out != NULL)
    {
        ark_p_memset(out, 0, (ark_size_t)sizeof(*out));
        out->dir = *dir;
        out->short_index = idx;
        out->n_lfn = 0u;
        ark_p_memcpy(out->short_name, short11, 11u);
        out->ntres = ntres;
        out->attr = attr;
        out->first_cluster = cluster;
        out->size = size;
        out->wrt_date = ddate;
        out->wrt_time = dtime;
        p_short_decode(short11, ntres, out->name, (uint32_t)sizeof(out->name));
    }
    return ARK_VFS_OK;
}

/* ============================================================
 * Path resolution
 * ============================================================ */
/** @brief Split a relative path into its parent directory and leaf name. */
static int32_t p_resolve_parent(const char *rel, fat_dir_t *parent, char *leaf,
                                uint32_t leaf_cap)
{
    const char *slash = NULL;
    const char *lf;
    uint32_t i, len, dir_len, comp_pos;
    fat_dir_t cur;

    if ((rel == NULL) || (rel[0] == '\0'))
    {
        return ARK_E_INVAL;
    }
    len = ark_p_strlen(rel);
    for (i = 0u; i < len; i++)
    {
        if (rel[i] == '/')
        {
            slash = rel + i;
        }
    }
    dir_len = (slash != NULL) ? (uint32_t)(slash - rel) : 0u;
    p_dir_root(&cur);
    comp_pos = 0u;
    while (comp_pos < dir_len)
    {
        uint32_t comp_end = comp_pos;
        uint32_t clen;
        char comp[ARK_VFS_NAME_MAX];
        fat_info_t info;
        int32_t r;

        while ((comp_end < dir_len) && (rel[comp_end] != '/'))
        {
            comp_end++;
        }
        clen = comp_end - comp_pos;
        if ((clen == 0u) || (clen >= (uint32_t)ARK_VFS_NAME_MAX))
        {
            return ARK_E_INVAL;
        }
        for (i = 0u; i < clen; i++)
        {
            comp[i] = rel[comp_pos + i];
        }
        comp[clen] = '\0';
        r = p_dir_find(&cur, comp, &info);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if ((info.attr & FAT_ATTR_DIR) == 0u)
        {
            return ARK_E_NOTDIR;
        }
        if (!p_cluster_valid(info.first_cluster))
        {
            return ARK_E_IO;
        }
        cur.start_cluster = info.first_cluster;
        comp_pos = comp_end;
        while ((comp_pos < dir_len) && (rel[comp_pos] == '/'))
        {
            comp_pos++;
        }
    }
    lf = (slash != NULL) ? (slash + 1) : rel;
    len = ark_p_strlen(lf);
    if (len == 0u)
    {
        return ARK_E_INVAL;
    }
    if ((len + 1u) > leaf_cap)
    {
        return ARK_E_NAMETOOLONG;
    }
    if (ark_p_strcpy(leaf, leaf_cap, lf) < 0)
    {
        return ARK_E_NAMETOOLONG;
    }
    *parent = cur;
    return ARK_VFS_OK;
}

/* ============================================================
 * File data helpers
 * ============================================================ */
static int32_t p_zero_raw(uint32_t first, uint32_t start, uint32_t end)
{
    uint32_t pos = start;
    uint32_t cs = p_cluster_size();

    while (pos < end)
    {
        uint32_t ci = pos / cs;
        uint32_t in_c = pos % cs;
        uint32_t chunk = end - pos;
        uint32_t c;
        int32_t r;

        if (chunk > FAT_BPS - (pos % FAT_BPS))
        {
            chunk = FAT_BPS - (pos % FAT_BPS);
        }
        if (chunk > cs - in_c)
        {
            chunk = cs - in_c;
        }
        r = p_chain_nth(first, ci, &c);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_wr((p_cluster_sector(c) * FAT_BPS) + in_c, g_fat_zero, chunk);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        pos += chunk;
    }
    return ARK_VFS_OK;
}

static int32_t p_read_raw(uint32_t first, uint32_t size, uint32_t offset,
                          uint8_t *buf, uint32_t len, uint32_t *got)
{
    uint32_t total = 0u;
    uint32_t cs = p_cluster_size();

    if ((offset >= size) || (len == 0u))
    {
        *got = 0u;
        return ARK_VFS_OK;
    }
    if (len > (size - offset))
    {
        len = size - offset;
    }
    if (!p_cluster_valid(first))
    {
        return ARK_E_IO;
    }
    {
        /* Validate the chain up front: a cycle (self-loop) or a chain that
         * ends before the recorded size is corruption, not end of file. */
        uint32_t cnt = 0u;
        uint32_t need = (offset + len + cs - 1u) / cs;
        int32_t rc = p_chain_count(first, &cnt);

        if (rc != ARK_VFS_OK)
        {
            return rc;
        }
        if (cnt < need)
        {
            return ARK_E_IO;
        }
    }
    while (total < len)
    {
        uint32_t pos = offset + total;
        uint32_t ci = pos / cs;
        uint32_t in_c = pos % cs;
        uint32_t chunk = len - total;
        uint32_t c;
        int32_t r;

        if (chunk > cs - in_c)
        {
            chunk = cs - in_c;
        }
        r = p_chain_nth(first, ci, &c);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_rd((p_cluster_sector(c) * FAT_BPS) + in_c, buf + total, chunk);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        total += chunk;
    }
    *got = total;
    return ARK_VFS_OK;
}

static int32_t p_grow_first(uint32_t *first, uint32_t end)
{
    uint32_t cs = p_cluster_size();
    uint32_t need, have = 0u, last = 0u;
    int32_t r;

    if (end == 0u)
    {
        return ARK_VFS_OK;
    }
    need = (end + cs - 1u) / cs;
    if (need > g_fat.cluster_count)
    {
        return ARK_E_NOSPC;
    }
    if (*first >= 2u)
    {
        r = p_chain_count(*first, &have);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_chain_last(*first, &last);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
    }
    while (have < need)
    {
        uint32_t nc;

        r = p_alloc_cluster(&nc);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if (have == 0u)
        {
            *first = nc;
            last = nc;
        }
        else
        {
            r = p_fat_set(last, nc);
            if (r != ARK_VFS_OK)
            {
                (void)p_free_chain(nc);
                return r;
            }
            last = nc;
        }
        have++;
    }
    return ARK_VFS_OK;
}

/** @brief Set a file's length (grow zero-fills, shrink frees tail clusters). */
static int32_t p_resize(uint32_t *first, uint32_t *size, uint32_t newsize)
{
    int32_t r;

    if (newsize > *size)
    {
        r = p_grow_first(first, newsize);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_zero_raw(*first, *size, newsize);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        *size = newsize;
    }
    else if (newsize < *size)
    {
        if (newsize == 0u)
        {
            if (*first >= 2u)
            {
                r = p_free_chain(*first);
                if (r != ARK_VFS_OK)
                {
                    return r;
                }
            }
            *first = 0u;
        }
        else if (*first >= 2u)
        {
            uint32_t cs = p_cluster_size();
            uint32_t keep = (newsize + cs - 1u) / cs;
            uint32_t last, nxt;

            r = p_chain_nth(*first, keep - 1u, &last);
            if (r != ARK_VFS_OK)
            {
                return r;
            }
            r = p_chain_nth(*first, keep, &nxt);
            if (r == ARK_VFS_OK)
            {
                r = p_fat_set(last, p_eoc_value());
                if (r != ARK_VFS_OK)
                {
                    return r;
                }
                r = p_free_chain(nxt);
                if (r != ARK_VFS_OK)
                {
                    return r;
                }
            }
            else if (r != ARK_E_NOENT)
            {
                return r;
            }
        }
        *size = newsize;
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
        if (g_fat_h[i].used == 0u)
        {
            ark_p_memset(&g_fat_h[i], 0, (ark_size_t)sizeof(g_fat_h[i]));
            g_fat_h[i].used = 1u;
            return &g_fat_h[i];
        }
    }
    return NULL;
}

static void p_handles_reset(void)
{
    uint32_t i;

    for (i = 0u; i < (uint32_t)ARK_VFS_MAX_FDS; i++)
    {
        g_fat_h[i].used = 0u;
    }
}

static int32_t p_sync_handle(const struct ark_vfs_file *h)
{
    return p_dir_update_entry(&h->dir, h->short_name, h->first_cluster, h->size);
}

/* ============================================================
 * Format geometry
 * ============================================================ */
typedef struct
{
    uint8_t  fat_type;
    uint8_t  spc;
    uint8_t  num_fats;
    uint16_t reserved;
    uint16_t root_entries;
    uint32_t root_dir_sectors;
    uint32_t fat_size;
    uint32_t total_sectors;
    uint32_t first_fat_sector;
    uint32_t first_root_sector;
    uint32_t first_data_sector;
    uint32_t root_cluster;
    uint32_t cluster_count;
    uint32_t max_cluster;
} fat_geom_t;

static uint32_t p_fat_bytes(uint8_t type, uint32_t entries)
{
    if (type == 12u)
    {
        return (entries * 3u + 1u) / 2u;
    }
    if (type == 16u)
    {
        return entries * 2u;
    }
    return entries * 4u;
}

static uint32_t p_fat_capacity(uint8_t type, uint32_t fat_bytes)
{
    if (type == 12u)
    {
        return (fat_bytes * 2u) / 3u;
    }
    if (type == 16u)
    {
        return fat_bytes / 2u;
    }
    return fat_bytes / 4u;
}

static int p_calc_geometry(uint32_t total_sectors, uint8_t spc, uint8_t type,
                           fat_geom_t *g)
{
    uint32_t reserved, root_entries, root_dir_sectors, fat_size, clusters;
    uint32_t data_sec, i;

    if ((type != 12u) && (type != 16u) && (type != 32u))
    {
        return 0;
    }
    reserved = (type == 32u) ? 32u : 1u;
    root_entries = (type == 32u) ? 0u : 512u;
    root_dir_sectors = (root_entries * FAT_DIRENT + FAT_BPS - 1u) / FAT_BPS;
    if (total_sectors <= (reserved + root_dir_sectors + 2u))
    {
        return 0;
    }
    fat_size = 1u;
    for (i = 0u; i < 16u; i++)
    {
        uint32_t need_fs;

        if (total_sectors <= (reserved + root_dir_sectors + 2u * fat_size))
        {
            return 0;
        }
        data_sec = total_sectors - reserved - root_dir_sectors - 2u * fat_size;
        clusters = data_sec / spc;
        if (clusters == 0u)
        {
            return 0;
        }
        need_fs = p_fat_bytes(type, clusters + 2u);
        need_fs = (need_fs + FAT_BPS - 1u) / FAT_BPS;
        if (need_fs < 1u)
        {
            need_fs = 1u;
        }
        if (need_fs == fat_size)
        {
            break;
        }
        fat_size = need_fs;
    }
    for (i = 0u; i < 4u; i++)
    {
        uint32_t cap;

        if (total_sectors <= (reserved + root_dir_sectors + 2u * fat_size))
        {
            return 0;
        }
        data_sec = total_sectors - reserved - root_dir_sectors - 2u * fat_size;
        clusters = data_sec / spc;
        if (clusters == 0u)
        {
            return 0;
        }
        cap = p_fat_capacity(type, fat_size * FAT_BPS);
        if ((clusters + 2u) <= cap)
        {
            break;
        }
        fat_size++;
    }
    data_sec = total_sectors - reserved - root_dir_sectors - 2u * fat_size;
    clusters = data_sec / spc;
    if ((clusters == 0u) || ((clusters + 2u) > p_fat_capacity(type, fat_size * FAT_BPS)))
    {
        return 0;
    }
    if ((type == 12u) && (clusters >= FAT_MIN_CLUSTERS_16))
    {
        return 0;
    }
    if ((type == 16u) && ((clusters < FAT_MIN_CLUSTERS_16) || (clusters >= FAT_MIN_CLUSTERS_32)))
    {
        return 0;
    }
    if ((type == 32u) && (clusters < FAT_MIN_CLUSTERS_32))
    {
        return 0;
    }
    if ((type != 32u) && (fat_size > 0xFFFFu))
    {
        return 0;
    }
    ark_p_memset(g, 0, (ark_size_t)sizeof(*g));
    g->fat_type = type;
    g->spc = spc;
    g->num_fats = 2u;
    g->reserved = (uint16_t)reserved;
    g->root_entries = (uint16_t)root_entries;
    g->root_dir_sectors = root_dir_sectors;
    g->fat_size = fat_size;
    g->total_sectors = total_sectors;
    g->first_fat_sector = reserved;
    g->first_root_sector = reserved + 2u * fat_size;
    g->first_data_sector = g->first_root_sector + root_dir_sectors;
    g->root_cluster = (type == 32u) ? 2u : 0u;
    g->cluster_count = clusters;
    g->max_cluster = clusters + 1u;
    return 1;
}

static void p_put_boot(uint8_t *b, const fat_geom_t *g)
{
    ark_p_memset(b, 0, FAT_BPS);
    b[0] = 0xEBu;
    b[1] = 0x3Cu;
    b[2] = 0x90u;
    ark_p_memcpy(b + 3, "ARKVFS  ", 8u);
    p_wr16(b + 11, FAT_BPS);
    b[13] = g->spc;
    p_wr16(b + 14, g->reserved);
    b[16] = g->num_fats;
    p_wr16(b + 17, g->root_entries);
    if (g->total_sectors <= 0xFFFFu)
    {
        p_wr16(b + 19, (uint16_t)g->total_sectors);
    }
    b[21] = 0xF8u;
    if (g->fat_type != 32u)
    {
        p_wr16(b + 22, (uint16_t)g->fat_size);
    }
    p_wr16(b + 24, 63u);
    p_wr16(b + 26, 255u);
    if (g->total_sectors > 0xFFFFu)
    {
        p_wr32(b + 32, g->total_sectors);
    }
    if (g->fat_type == 32u)
    {
        p_wr32(b + 36, g->fat_size);
        p_wr16(b + 40, 0u);
        p_wr16(b + 42, 0u);
        p_wr32(b + 44, g->root_cluster);
        p_wr16(b + 48, 1u);
        p_wr16(b + 50, 6u);
        b[64] = 0x80u;
        b[66] = 0x29u;
        p_wr32(b + 67, 0x41524B56u);
        ark_p_memcpy(b + 71, "ARKVFS     ", 11u);
        ark_p_memcpy(b + 82, "FAT32   ", 8u);
    }
    else
    {
        b[36] = 0x80u;
        b[38] = 0x29u;
        p_wr32(b + 39, 0x41524B56u);
        ark_p_memcpy(b + 43, "ARKVFS     ", 11u);
        if (g->fat_type == 12u)
        {
            ark_p_memcpy(b + 54, "FAT12   ", 8u);
        }
        else
        {
            ark_p_memcpy(b + 54, "FAT16   ", 8u);
        }
    }
    b[510] = 0x55u;
    b[511] = 0xAAu;
}

static void p_put_fsinfo(uint8_t *b, uint32_t free_count, uint32_t next_free)
{
    ark_p_memset(b, 0, FAT_BPS);
    p_wr32(b + 0, 0x41615252u);
    p_wr32(b + 484, 0x61417272u);
    p_wr32(b + 488, free_count);
    p_wr32(b + 492, next_free);
    p_wr32(b + 508, 0xAA550000u);
}

/* ============================================================
 * Public: format / last_error / error_name
 * ============================================================ */
int32_t ark_vfs_fat_format(ark_vfs_backend_t *be, uint8_t fat_type,
                           uint8_t sectors_per_cluster)
{
    fat_geom_t g;
    uint8_t boot[FAT_BPS];
    uint32_t total, i;
    int32_t r;

    if ((be == NULL) || (be->read == NULL) || (be->write == NULL))
    {
        return ARK_E_INVAL;
    }
    if (g_fat.mounted != 0u)
    {
        return ARK_E_BUSY;
    }
    if (sectors_per_cluster == 0u)
    {
        sectors_per_cluster = 1u;
    }
    if ((sectors_per_cluster > FAT_MAX_SPC) ||
        ((sectors_per_cluster & (sectors_per_cluster - 1u)) != 0u))
    {
        return ARK_E_INVAL;
    }
    if (be->size < (64u * FAT_BPS))
    {
        return ARK_E_INVAL;
    }
    total = be->size / FAT_BPS;
    if (fat_type == ARK_VFS_FAT_AUTO)
    {
        static const uint8_t order[3] = { 12u, 16u, 32u };
        int ok = 0;

        for (i = 0u; i < 3u; i++)
        {
            if (p_calc_geometry(total, sectors_per_cluster, order[i], &g) != 0)
            {
                ok = 1;
                break;
            }
        }
        if (ok == 0)
        {
            return ARK_E_INVAL;
        }
    }
    else
    {
        if (p_calc_geometry(total, sectors_per_cluster, fat_type, &g) == 0)
        {
            return ARK_E_INVAL;
        }
    }

    ark_p_memset(&g_fat, 0, (ark_size_t)sizeof(g_fat));
    g_fat.be = be;
    g_fat.fat_type = g.fat_type;
    g_fat.spc = g.spc;
    g_fat.num_fats = g.num_fats;
    g_fat.reserved = g.reserved;
    g_fat.root_entries = g.root_entries;
    g_fat.cluster_size = (uint32_t)g.spc * FAT_BPS;
    g_fat.root_dir_sectors = g.root_dir_sectors;
    g_fat.fat_size = g.fat_size;
    g_fat.total_sectors = g.total_sectors;
    g_fat.first_fat_sector = g.first_fat_sector;
    g_fat.first_root_sector = g.first_root_sector;
    g_fat.first_data_sector = g.first_data_sector;
    g_fat.root_cluster = g.root_cluster;
    g_fat.cluster_count = g.cluster_count;
    g_fat.max_cluster = g.max_cluster;
    g_fat.alloc_hint = 2u;

    p_put_boot(boot, &g);
    r = p_wr(0u, boot, FAT_BPS);
    if ((r == ARK_VFS_OK) && (g.reserved > 1u))
    {
        r = p_zero_sectors(1u, (uint32_t)g.reserved - 1u);
    }
    if ((r == ARK_VFS_OK) && (g.fat_type == 32u))
    {
        uint8_t fsinfo[FAT_BPS];

        p_put_fsinfo(fsinfo, g.cluster_count - 1u, 3u);
        r = p_wr(FAT_BPS, fsinfo, FAT_BPS);
        if (r == ARK_VFS_OK)
        {
            r = p_wr(6u * FAT_BPS, boot, FAT_BPS);
        }
    }
    if (r == ARK_VFS_OK)
    {
        r = p_zero_sectors(g.first_fat_sector, (uint32_t)g.num_fats * g.fat_size);
    }
    if (r == ARK_VFS_OK)
    {
        if (g.fat_type == 32u)
        {
            r = p_zero_sectors(p_cluster_sector(g.root_cluster), (uint32_t)g.spc);
        }
        else
        {
            r = p_zero_sectors(g.first_root_sector, g.root_dir_sectors);
        }
    }
    if (r == ARK_VFS_OK)
    {
        if (g.fat_type == 12u)
        {
            r = p_fat_set_raw(0u, 0xFF8u);
            if (r == ARK_VFS_OK)
            {
                r = p_fat_set_raw(1u, 0xFFFu);
            }
        }
        else if (g.fat_type == 16u)
        {
            r = p_fat_set_raw(0u, 0xFFF8u);
            if (r == ARK_VFS_OK)
            {
                r = p_fat_set_raw(1u, 0xFFFFu);
            }
        }
        else
        {
            r = p_fat_set_raw(0u, 0x0FFFFFF8u);
            if (r == ARK_VFS_OK)
            {
                r = p_fat_set_raw(1u, 0x0FFFFFFFu);
            }
            if (r == ARK_VFS_OK)
            {
                r = p_fat_set_raw(2u, 0x0FFFFFFFu);
            }
        }
    }
    ark_p_memset(&g_fat, 0, (ark_size_t)sizeof(g_fat));
    return r;
}

int32_t ark_vfs_fat_last_error(void)
{
    return g_fat.last_error;
}

const char *ark_vfs_fat_error_name(int32_t err)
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
        case ARK_E_EXIST:       return "ARK_E_EXIST";
        case ARK_E_NOTEMPTY:    return "ARK_E_NOTEMPTY";
        case ARK_E_ROFS:        return "ARK_E_ROFS";
        case ARK_E_NOSPC:       return "ARK_E_NOSPC";
        case ARK_E_IO:          return "ARK_E_IO";
        case ARK_E_NOSYS:       return "ARK_E_NOSYS";
        case ARK_E_NAMETOOLONG: return "ARK_E_NAMETOOLONG";
        case ARK_E_BUSY:        return "ARK_E_BUSY";
        default:                return "unknown";
    }
}

/* ============================================================
 * fsdrv callbacks
 * ============================================================ */
static int32_t fat_mount(struct ark_vfs_mnt *mnt)
{
    uint8_t boot[FAT_BPS];
    uint32_t bps, spc, reserved, num_fats, root_entries, total, fat_size;
    uint32_t root_dir_sectors, first_root, first_data, clusters, cap, root_cluster;
    uint8_t type;
    int32_t r;

    if ((mnt == NULL) || (mnt->be == NULL) || (mnt->be->read == NULL))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (mnt->be->size < (64u * FAT_BPS))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (g_fat.mounted != 0u)
    {
        return (g_fat.be == mnt->be) ? ARK_VFS_OK : p_fail(ARK_E_BUSY);
    }
    ark_p_memset(&g_fat, 0, (ark_size_t)sizeof(g_fat));
    g_fat.be = mnt->be;
    r = p_rd(0u, boot, FAT_BPS);
    if (r != ARK_VFS_OK)
    {
        ark_p_memset(&g_fat, 0, (ark_size_t)sizeof(g_fat));
        return p_fail(ARK_E_IO);
    }
    if ((boot[510] != 0x55u) || (boot[511] != 0xAAu))
    {
        ark_p_memset(&g_fat, 0, (ark_size_t)sizeof(g_fat));
        return p_fail(ARK_E_INVAL);
    }
    bps = p_le16(boot + 11);
    spc = boot[13];
    reserved = p_le16(boot + 14);
    num_fats = boot[16];
    root_entries = p_le16(boot + 17);
    total = p_le16(boot + 19);
    if (total == 0u)
    {
        total = p_le32(boot + 32);
    }
    fat_size = p_le16(boot + 22);
    if (fat_size == 0u)
    {
        fat_size = p_le32(boot + 36);
    }
    if ((bps != FAT_BPS) || (spc == 0u) || (spc > FAT_MAX_SPC) ||
        ((spc & (spc - 1u)) != 0u) || (reserved == 0u) ||
        (num_fats == 0u) || (fat_size == 0u))
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    if ((total > (mnt->be->size / FAT_BPS)) ||
        ((root_entries * FAT_DIRENT) > 0x10000u))
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    root_dir_sectors = ((root_entries * FAT_DIRENT) + FAT_BPS - 1u) / FAT_BPS;
    first_root = reserved + num_fats * fat_size;
    first_data = first_root + root_dir_sectors;
    if (total <= first_data)
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    clusters = (total - first_data) / spc;
    if (clusters == 0u)
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    if (clusters < FAT_MIN_CLUSTERS_16)
    {
        type = 12u;
    }
    else if (clusters < FAT_MIN_CLUSTERS_32)
    {
        type = 16u;
    }
    else
    {
        type = 32u;
    }
    root_cluster = (type == 32u) ? p_le32(boot + 44) : 0u;
    if ((type == 32u) && (root_entries != 0u))
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    if ((type != 32u) && (root_entries == 0u))
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    if ((type == 32u) &&
        ((root_cluster < 2u) || (root_cluster > (clusters + 1u))))
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    cap = p_fat_capacity(type, fat_size * FAT_BPS);
    if ((clusters + 2u) > cap)
    {
        r = p_fail(ARK_E_INVAL);
        goto fail;
    }
    g_fat.mounted = 1u;
    g_fat.fat_type = type;
    g_fat.spc = (uint8_t)spc;
    g_fat.num_fats = (uint8_t)num_fats;
    g_fat.reserved = (uint16_t)reserved;
    g_fat.root_entries = (uint16_t)root_entries;
    g_fat.cluster_size = spc * FAT_BPS;
    g_fat.root_dir_sectors = root_dir_sectors;
    g_fat.fat_size = fat_size;
    g_fat.total_sectors = total;
    g_fat.first_fat_sector = reserved;
    g_fat.first_root_sector = first_root;
    g_fat.first_data_sector = first_data;
    g_fat.root_cluster = root_cluster;
    g_fat.cluster_count = clusters;
    g_fat.max_cluster = clusters + 1u;
    g_fat.alloc_hint = 2u;
    g_fat.last_error = 0;
    p_handles_reset();
    return ARK_VFS_OK;

fail:
    ark_p_memset(&g_fat, 0, (ark_size_t)sizeof(g_fat));
    return p_fail(r);
}

static int32_t fat_umount(struct ark_vfs_mnt *mnt)
{
    (void)mnt;
    p_handles_reset();
    ark_p_memset(&g_fat, 0, (ark_size_t)sizeof(g_fat));
    return ARK_VFS_OK;
}

static int32_t fat_open(struct ark_vfs_mnt *mnt, const char *rel, int flags,
                        struct ark_vfs_file **out)
{
    char leaf[ARK_VFS_NAME_MAX];
    fat_dir_t parent;
    fat_info_t info;
    uint8_t short11[11];
    uint8_t ntres = 0u;
    int want_write;
    int32_t r;
    struct ark_vfs_file *h;

    if ((mnt == NULL) || (rel == NULL) || (out == NULL))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (g_fat.mounted == 0u)
    {
        return p_fail(ARK_E_INVAL);
    }
    if (rel[0] == '\0')
    {
        return p_fail(ARK_E_ISDIR);
    }
    want_write = (((flags & ARK_O_ACCMODE) != ARK_O_RDONLY) ||
                  ((flags & (ARK_O_CREAT | ARK_O_TRUNC)) != 0)) ? 1 : 0;
    if ((want_write != 0) && ((mnt->flags & ARK_MNT_RO) != 0u))
    {
        return p_fail(ARK_E_ROFS);
    }
    r = p_resolve_parent(rel, &parent, leaf, (uint32_t)sizeof(leaf));
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    r = p_dir_find(&parent, leaf, &info);
    if (r == ARK_E_NOENT)
    {
        fat_info_t created;

        if ((flags & ARK_O_CREAT) == 0)
        {
            return p_fail(ARK_E_NOENT);
        }
        r = p_name_encode(leaf, short11, &ntres);
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
        r = p_dir_find_short(&parent, short11, NULL);
        if (r == ARK_VFS_OK)
        {
            return p_fail(ARK_E_EXIST);
        }
        if (r != ARK_E_NOENT)
        {
            return p_fail(r);
        }
        r = p_create_entry(&parent, short11, ntres, FAT_ATTR_ARCHIVE, 0u, 0u,
                           &created);
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
        info = created;
    }
    else if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    else if ((info.attr & FAT_ATTR_DIR) != 0u)
    {
        return p_fail(ARK_E_ISDIR);
    }

    h = p_handle_alloc();
    if (h == NULL)
    {
        return p_fail(ARK_E_FULL);
    }
    h->is_dir = 0u;
    h->writable = (uint8_t)((want_write != 0) ? 1u : 0u);
    h->dir = parent;
    ark_p_memcpy(h->short_name, info.short_name, 11u);
    h->first_cluster = info.first_cluster;
    h->size = info.size;

    if (((flags & ARK_O_TRUNC) != 0) && (h->size != 0u))
    {
        r = p_resize(&h->first_cluster, &h->size, 0u);
        if (r != ARK_VFS_OK)
        {
            h->used = 0u;
            return p_fail(r);
        }
        r = p_sync_handle(h);
        if (r != ARK_VFS_OK)
        {
            h->used = 0u;
            return p_fail(r);
        }
    }
    if ((flags & ARK_O_APPEND) != 0)
    {
        h->pos = h->size;
    }
    *out = h;
    return ARK_VFS_OK;
}

static int32_t fat_close(struct ark_vfs_mnt *mnt, struct ark_vfs_file *f)
{
    (void)mnt;
    if (f == NULL)
    {
        return ARK_E_INVAL;
    }
    f->used = 0u;
    return ARK_VFS_OK;
}

static ark_ssize_t fat_read(struct ark_vfs_file *f, void *buf, ark_size_t n)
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
    if (g_fat.mounted == 0u)
    {
        return ARK_E_IO;
    }
    if (n == 0u)
    {
        return 0;
    }
    if (f->pos >= f->size)
    {
        return 0;
    }
    r = p_read_raw(f->first_cluster, f->size, f->pos, (uint8_t *)buf, n, &got);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    f->pos += got;
    return (ark_ssize_t)got;
}

static ark_ssize_t fat_write(struct ark_vfs_file *f, const void *buf,
                             ark_size_t n)
{
    const uint8_t *src = (const uint8_t *)buf;
    uint32_t cs, written = 0u, end;
    int32_t r;

    if ((f == NULL) || (f->is_dir != 0u))
    {
        return ARK_E_BADF;
    }
    if (f->writable == 0u)
    {
        return ARK_E_BADF;
    }
    if (buf == NULL)
    {
        return ARK_E_INVAL;
    }
    if (g_fat.mounted == 0u)
    {
        return ARK_E_IO;
    }
    if (n == 0u)
    {
        return 0;
    }
    if (n > (ark_size_t)(0xFFFFFFFFu - f->pos))
    {
        return p_fail(ARK_E_NOSPC);
    }
    end = f->pos + n;
    r = p_grow_first(&f->first_cluster, end);
    if (r != ARK_VFS_OK)
    {
        if (f->first_cluster >= 2u)
        {
            (void)p_sync_handle(f);
        }
        return p_fail(r);
    }
    if (f->pos > f->size)
    {
        r = p_zero_raw(f->first_cluster, f->size, f->pos);
        if (r != ARK_VFS_OK)
        {
            (void)p_sync_handle(f);
            return p_fail(r);
        }
    }
    cs = p_cluster_size();
    while (written < n)
    {
        uint32_t p = f->pos + written;
        uint32_t ci = p / cs;
        uint32_t in_c = p % cs;
        uint32_t chunk = n - written;
        uint32_t c;

        if (chunk > (cs - in_c))
        {
            chunk = cs - in_c;
        }
        r = p_chain_nth(f->first_cluster, ci, &c);
        if (r != ARK_VFS_OK)
        {
            (void)p_sync_handle(f);
            return p_fail(r);
        }
        r = p_wr((p_cluster_sector(c) * FAT_BPS) + in_c, src + written, chunk);
        if (r != ARK_VFS_OK)
        {
            (void)p_sync_handle(f);
            return p_fail(ARK_E_IO);
        }
        written += chunk;
    }
    f->pos = end;
    if (end > f->size)
    {
        f->size = end;
    }
    r = p_sync_handle(f);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    return (ark_ssize_t)n;
}

static int32_t fat_seek(struct ark_vfs_file *f, ark_off_t off, int whence)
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
        base = (int64_t)f->size;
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

static int32_t fat_stat(struct ark_vfs_mnt *mnt, const char *rel,
                        struct ark_vfs_stat *st)
{
    char leaf[ARK_VFS_NAME_MAX];
    fat_dir_t parent;
    fat_info_t info;
    int32_t r;

    (void)mnt;
    if ((rel == NULL) || (st == NULL))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (g_fat.mounted == 0u)
    {
        return p_fail(ARK_E_INVAL);
    }
    ark_p_memset(st, 0, (ark_size_t)sizeof(*st));
    if (rel[0] == '\0')
    {
        st->mode = ARK_S_IFDIR | ARK_S_DEFAULT_DIR;
        return ARK_VFS_OK;
    }
    r = p_resolve_parent(rel, &parent, leaf, (uint32_t)sizeof(leaf));
    if (r != ARK_VFS_OK)
    {
        if (r == ARK_E_NOENT)
        {
            return p_fail(ARK_E_NOENT);
        }
        return p_fail(r);
    }
    r = p_dir_find(&parent, leaf, &info);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    if ((info.attr & FAT_ATTR_DIR) != 0u)
    {
        st->mode = ARK_S_IFDIR | ARK_S_DEFAULT_DIR;
        st->size = 0;
    }
    else
    {
        st->mode = ARK_S_IFREG | ARK_S_DEFAULT_FILE;
        st->size = (ark_off_t)info.size;
    }
    st->mtime = p_dos_to_unix(info.wrt_date, info.wrt_time);
    st->uid = 0u;
    st->gid = 0u;
    return ARK_VFS_OK;
}

static int32_t fat_unlink(struct ark_vfs_mnt *mnt, const char *rel)
{
    char leaf[ARK_VFS_NAME_MAX];
    fat_dir_t parent;
    fat_info_t info;
    uint32_t first;
    int is_dir;
    int32_t r;

    if ((mnt == NULL) || (rel == NULL))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (g_fat.mounted == 0u)
    {
        return p_fail(ARK_E_INVAL);
    }
    if (rel[0] == '\0')
    {
        return p_fail(ARK_E_INVAL);
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        return p_fail(ARK_E_ROFS);
    }
    r = p_resolve_parent(rel, &parent, leaf, (uint32_t)sizeof(leaf));
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    r = p_dir_find(&parent, leaf, &info);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    is_dir = ((info.attr & FAT_ATTR_DIR) != 0u) ? 1 : 0;
    first = info.first_cluster;
    if (is_dir != 0)
    {
        fat_dir_t d;
        fat_scan_t sc;
        fat_info_t child;

        if (!p_cluster_valid(first))
        {
            return p_fail(ARK_E_IO);
        }
        d.start_cluster = first;
        p_scan_init(&sc, &d);
        r = p_scan_next(&sc, &child);
        if (r == ARK_VFS_OK)
        {
            return p_fail(ARK_E_NOTEMPTY);
        }
        if (r != ARK_E_NOENT)
        {
            return p_fail(r);
        }
    }
    else if ((info.size != 0u) && !p_cluster_valid(first))
    {
        return p_fail(ARK_E_IO);
    }
    r = p_dir_delete_slots(&info);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    if (p_cluster_valid(first))
    {
        r = p_free_chain(first);
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
    }
    return ARK_VFS_OK;
}

static int32_t fat_mkdir(struct ark_vfs_mnt *mnt, const char *rel)
{
    char leaf[ARK_VFS_NAME_MAX];
    fat_dir_t parent;
    fat_info_t info;
    uint8_t short11[11];
    uint8_t ntres = 0u;
    uint8_t dot[FAT_DIRENT];
    uint32_t nc, dotdot;
    uint16_t ddate, dtime;
    uint32_t soff;
    int32_t r;

    if ((mnt == NULL) || (rel == NULL))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (g_fat.mounted == 0u)
    {
        return p_fail(ARK_E_INVAL);
    }
    if (rel[0] == '\0')
    {
        return p_fail(ARK_E_EXIST);
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        return p_fail(ARK_E_ROFS);
    }
    r = p_resolve_parent(rel, &parent, leaf, (uint32_t)sizeof(leaf));
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    r = p_dir_find(&parent, leaf, &info);
    if (r == ARK_VFS_OK)
    {
        return p_fail(ARK_E_EXIST);
    }
    if (r != ARK_E_NOENT)
    {
        return p_fail(r);
    }
    r = p_name_encode(leaf, short11, &ntres);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    r = p_dir_find_short(&parent, short11, NULL);
    if (r == ARK_VFS_OK)
    {
        return p_fail(ARK_E_EXIST);
    }
    if (r != ARK_E_NOENT)
    {
        return p_fail(r);
    }
    r = p_alloc_cluster(&nc);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    p_dos_now(&ddate, &dtime);
    soff = p_cluster_sector(nc) * FAT_BPS;
    {
        uint8_t dot11[11];
        uint8_t dotdot11[11];

        ark_p_memset(dot11, ' ', 11u);
        dot11[0] = '.';
        ark_p_memset(dotdot11, ' ', 11u);
        dotdot11[0] = '.';
        dotdot11[1] = '.';
        dotdot = (parent.start_cluster == 0u) ? 0u : parent.start_cluster;
        if ((g_fat.fat_type == 32u) && (p_is_root(&parent) != 0))
        {
            dotdot = 0u;
        }
        p_put_short(dot, dot11, 0u, FAT_ATTR_DIR, nc, 0u, ddate, dtime);
        r = p_wr(soff, dot, FAT_DIRENT);
        if (r == ARK_VFS_OK)
        {
            p_put_short(dot, dotdot11, 0u, FAT_ATTR_DIR, dotdot, 0u, ddate,
                        dtime);
            r = p_wr(soff + FAT_DIRENT, dot, FAT_DIRENT);
        }
    }
    if (r == ARK_VFS_OK)
    {
        r = p_create_entry(&parent, short11, ntres, FAT_ATTR_DIR, nc, 0u, NULL);
    }
    if (r != ARK_VFS_OK)
    {
        (void)p_free_chain(nc);
        return p_fail(r);
    }
    return ARK_VFS_OK;
}

static int32_t p_set_dotdot(const fat_dir_t *dir, uint32_t parent_cluster)
{
    uint32_t idx;

    for (idx = 0u; ; idx++)
    {
        uint32_t off;
        uint8_t raw[FAT_DIRENT];
        int32_t r = p_dir_slot_off(dir, idx, &off);

        if (r == ARK_E_NOENT)
        {
            return ARK_E_IO;
        }
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        r = p_rd(off, raw, FAT_DIRENT);
        if (r != ARK_VFS_OK)
        {
            return r;
        }
        if (raw[0] == 0x00u)
        {
            return ARK_E_IO;
        }
        if ((raw[0] == '.') && (raw[1] == '.') && (raw[2] == ' '))
        {
            if (g_fat.fat_type == 32u)
            {
                p_wr16(raw + 20, (uint16_t)(parent_cluster >> 16));
            }
            p_wr16(raw + 26, (uint16_t)(parent_cluster & 0xFFFFu));
            return p_wr(off, raw, FAT_DIRENT);
        }
    }
    return ARK_E_IO;
}

static int32_t fat_rename(struct ark_vfs_mnt *mnt, const char *old_rel,
                          const char *new_rel)
{
    char old_leaf[ARK_VFS_NAME_MAX];
    char new_leaf[ARK_VFS_NAME_MAX];
    fat_dir_t old_parent, new_parent;
    fat_info_t oi, ni;
    uint8_t new11[11];
    uint8_t ntres = 0u;
    uint32_t off;
    uint8_t raw[FAT_DIRENT];
    int same_dir, same_entry;
    int32_t r;

    if ((mnt == NULL) || (old_rel == NULL) || (new_rel == NULL))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (g_fat.mounted == 0u)
    {
        return p_fail(ARK_E_INVAL);
    }
    if ((old_rel[0] == '\0') || (new_rel[0] == '\0'))
    {
        return p_fail(ARK_E_INVAL);
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        return p_fail(ARK_E_ROFS);
    }
    r = p_resolve_parent(old_rel, &old_parent, old_leaf,
                         (uint32_t)sizeof(old_leaf));
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    r = p_resolve_parent(new_rel, &new_parent, new_leaf,
                         (uint32_t)sizeof(new_leaf));
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    r = p_dir_find(&old_parent, old_leaf, &oi);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    r = p_name_encode(new_leaf, new11, &ntres);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    same_dir = (old_parent.start_cluster == new_parent.start_cluster) ? 1 : 0;
    r = p_dir_find(&new_parent, new_leaf, &ni);
    if (r == ARK_VFS_OK)
    {
        same_entry = (same_dir != 0) &&
                     (p_bytes_eq(oi.short_name, ni.short_name, 11u) != 0);
        if (same_entry != 0)
        {
            if (oi.n_lfn == 0u)
            {
                r = p_dir_slot_off(&oi.dir, oi.short_index, &off);
                if (r != ARK_VFS_OK)
                {
                    return p_fail(r);
                }
                r = p_rd(off, raw, FAT_DIRENT);
                if (r != ARK_VFS_OK)
                {
                    return p_fail(r);
                }
                raw[12] = ntres;
                r = p_wr(off, raw, FAT_DIRENT);
                if (r != ARK_VFS_OK)
                {
                    return p_fail(r);
                }
            }
            return ARK_VFS_OK;
        }
        if (((oi.attr & FAT_ATTR_DIR) != 0u) ||
            ((ni.attr & FAT_ATTR_DIR) != 0u))
        {
            return p_fail(ARK_E_EXIST);
        }
        r = p_dir_delete_slots(&ni);
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
        if (p_cluster_valid(ni.first_cluster))
        {
            r = p_free_chain(ni.first_cluster);
            if (r != ARK_VFS_OK)
            {
                return p_fail(r);
            }
        }
    }
    else if (r != ARK_E_NOENT)
    {
        return p_fail(r);
    }

    if ((same_dir != 0) && (oi.n_lfn == 0u))
    {
        r = p_dir_slot_off(&oi.dir, oi.short_index, &off);
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
        r = p_rd(off, raw, FAT_DIRENT);
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
        ark_p_memcpy(raw, new11, 11u);
        raw[12] = ntres;
        r = p_wr(off, raw, FAT_DIRENT);
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
        return ARK_VFS_OK;
    }

    r = p_create_entry(&new_parent, new11, ntres, oi.attr, oi.first_cluster,
                       oi.size, NULL);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    if ((oi.attr & FAT_ATTR_DIR) != 0u)
    {
        fat_dir_t moved;
        uint32_t pcl;

        moved.start_cluster = oi.first_cluster;
        pcl = (new_parent.start_cluster == 0u) ? 0u : new_parent.start_cluster;
        r = p_set_dotdot(&moved, pcl);
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
    }
    r = p_dir_delete_slots(&oi);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    return ARK_VFS_OK;
}

static int32_t fat_opendir(struct ark_vfs_mnt *mnt, const char *rel,
                           struct ark_vfs_file **out)
{
    char leaf[ARK_VFS_NAME_MAX];
    fat_dir_t d;
    fat_info_t info;
    struct ark_vfs_file *h;
    int32_t r;

    if ((mnt == NULL) || (rel == NULL) || (out == NULL))
    {
        return p_fail(ARK_E_INVAL);
    }
    if (g_fat.mounted == 0u)
    {
        return p_fail(ARK_E_INVAL);
    }
    if (rel[0] == '\0')
    {
        p_dir_root(&d);
    }
    else
    {
        fat_dir_t parent;

        r = p_resolve_parent(rel, &parent, leaf, (uint32_t)sizeof(leaf));
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
        r = p_dir_find(&parent, leaf, &info);
        if (r != ARK_VFS_OK)
        {
            return p_fail(r);
        }
        if ((info.attr & FAT_ATTR_DIR) == 0u)
        {
            return p_fail(ARK_E_NOTDIR);
        }
        if (!p_cluster_valid(info.first_cluster))
        {
            return p_fail(ARK_E_IO);
        }
        d.start_cluster = info.first_cluster;
    }
    h = p_handle_alloc();
    if (h == NULL)
    {
        return p_fail(ARK_E_FULL);
    }
    h->is_dir = 1u;
    h->pos = 0u;
    p_scan_init(&h->scan, &d);
    *out = h;
    return ARK_VFS_OK;
}

static int32_t fat_readdir(struct ark_vfs_file *d, struct ark_vfs_dirent *ent)
{
    fat_info_t info;
    int32_t r;

    if ((d == NULL) || (d->is_dir == 0u))
    {
        return ARK_E_NOTDIR;
    }
    if (ent == NULL)
    {
        return ARK_E_INVAL;
    }
    if (g_fat.mounted == 0u)
    {
        return ARK_E_IO;
    }
    r = p_scan_next(&d->scan, &info);
    if (r != ARK_VFS_OK)
    {
        return (r == ARK_E_NOENT) ? ARK_E_NOENT : p_fail(r);
    }
    ark_p_memset(ent, 0, (ark_size_t)sizeof(*ent));
    (void)ark_p_strcpy(ent->name, (uint32_t)ARK_VFS_NAME_MAX, info.name);
    if ((info.attr & FAT_ATTR_DIR) != 0u)
    {
        ent->mode = ARK_S_IFDIR | ARK_S_DEFAULT_DIR;
        ent->size = 0;
    }
    else
    {
        ent->mode = ARK_S_IFREG | ARK_S_DEFAULT_FILE;
        ent->size = (ark_off_t)info.size;
    }
    ent->uid = 0u;
    ent->gid = 0u;
    return ARK_VFS_OK;
}

static int32_t fat_closedir(struct ark_vfs_mnt *mnt, struct ark_vfs_file *d)
{
    (void)mnt;
    if (d != NULL)
    {
        d->used = 0u;
    }
    return ARK_VFS_OK;
}

static int32_t fat_truncate(struct ark_vfs_mnt *mnt, struct ark_vfs_file *f,
                            ark_off_t size)
{
    int32_t r;

    if (f == NULL)
    {
        return ARK_E_BADF;
    }
    if (f->is_dir != 0u)
    {
        return ARK_E_ISDIR;
    }
    if ((size < 0) || (size > (ark_off_t)0xFFFFFFFFu))
    {
        return p_fail(ARK_E_INVAL);
    }
    if ((mnt == NULL) || (g_fat.mounted == 0u))
    {
        return p_fail(ARK_E_INVAL);
    }
    if ((mnt->flags & ARK_MNT_RO) != 0u)
    {
        return p_fail(ARK_E_ROFS);
    }
    r = p_resize(&f->first_cluster, &f->size, (uint32_t)size);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    r = p_sync_handle(f);
    if (r != ARK_VFS_OK)
    {
        return p_fail(r);
    }
    if (f->pos > (uint32_t)size)
    {
        f->pos = (uint32_t)size;
    }
    return ARK_VFS_OK;
}

/* 20 fields, in the order ark_vfs.h declares them.  FAT keeps no permission
 * bits, ownership or settable time, so chmod/chown/utimes stay NULL and the
 * core answers ARK_E_NOSYS. */
const ark_vfs_fsdrv_t ark_vfs_fat_fsdrv = {
    "fat",
    ARK_FS_CAP_READ | ARK_FS_CAP_WRITE | ARK_FS_CAP_CREATE | ARK_FS_CAP_UNLINK |
    ARK_FS_CAP_RENAME | ARK_FS_CAP_MKDIR | ARK_FS_CAP_DIR | ARK_FS_CAP_STAT |
    ARK_FS_CAP_TRUNC,
    fat_mount,
    fat_umount,
    fat_open,
    fat_close,
    fat_read,
    fat_write,
    fat_seek,
    fat_stat,
    fat_unlink,
    fat_mkdir,
    fat_rename,
    fat_opendir,
    fat_readdir,
    fat_closedir,
    NULL,           /* chmod    */
    NULL,           /* chown    */
    fat_truncate,
    NULL,           /* utimes   */
    NULL            /* write_at: core falls back to open+lseek+write */
};

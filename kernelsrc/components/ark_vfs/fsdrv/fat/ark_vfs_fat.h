/**
* @file ark_vfs_fat.h
* @brief FAT12/FAT16/FAT32 over an ark_vfs block backend (fsdrv "fat")
*
* A compact FAT driver written for the same three promises as the rest of
* ark_vfs: no heap, no libc, no hidden blocking.  Everything lives in one
* static volume state, so one FAT volume is mounted at a time (the same
* rule the littlefs binding uses).
*
* Supported:
*   - FAT12, FAT16 and FAT32 volumes with 512 byte sectors;
*   - mount (BPB parsing), stat, open/read/write/seek, truncate,
*     opendir/readdir/closedir, mkdir, unlink (files and empty
*     directories), rename;
*   - 8.3 names on create/rename, and long file names (LFN) on read:
*     lookups and directory listings see the LFN, existing LFN entries are
*     kept untouched while other files are added (we never rewrite a
*     directory entry we did not create).
*
* Honest boundaries:
*   - LFN is read-only: a newly created or renamed entry gets an 8.3 name
*     only.  A name that does not fit 8.3 returns ARK_E_NAMETOOLONG (or
*     ARK_E_INVAL for names that 8.3 cannot express at all, such as a
*     leading dot or embedded dots); nothing is silently truncated.
*   - Only 512 byte sectors are accepted on mount.
*   - exFAT is not supported.
*   - No chmod/chown/utimes: FAT keeps no permission bits, so those
*     callbacks are NULL and the core answers ARK_E_NOSYS.
*   - Timestamps are stored in DOS format (2 second resolution).  A zero
*     DOS date reads back as mtime 0 ("the volume keeps no time").
*
* The backend must allow byte-granular read/write at any offset inside
* be->size (the contract of ark_vfs_backend_t; a RAM disk satisfies it
* directly, a raw sector device needs a small read-modify-write wrapper).
* erase/open/close are optional; erase is never called.
*/
#ifndef __ARK_VFS_FAT_H__
#define __ARK_VFS_FAT_H__

#include "ark_vfs.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Special value for ark_vfs_fat_format(): pick the type by size. */
#define ARK_VFS_FAT_AUTO     0u
#define ARK_VFS_FAT_12       12u
#define ARK_VFS_FAT_16       16u
#define ARK_VFS_FAT_32       32u

/**
 * @brief Format @p be as FAT (no mount is left active).
 *
 * @param be                     backend; be->size must be at least 64 sectors
 *                               (32 KiB) and is rounded down to whole sectors.
 * @param fat_type               ARK_VFS_FAT_AUTO / _12 / _16 / _32.  AUTO picks
 *                               the first type whose cluster-count range fits
 *                               (FAT12 below 4085 clusters, FAT16 below 65525,
 *                               FAT32 above); an explicit type whose volume
 *                               cannot reach its range is refused.
 * @param sectors_per_cluster    1, 2, 4, ... 128 (power of two); 0 means 1.
 * @return ARK_VFS_OK, ARK_E_INVAL for unusable geometry, ARK_E_BUSY while a
 *         volume is mounted, ARK_E_IO when the backend refused a write.
 * @note  Destructive.  Only the FAT tables, root directory and boot sectors
 *        are written; data clusters are cleared when they are allocated.
 */
int32_t ark_vfs_fat_format(ark_vfs_backend_t *be, uint8_t fat_type,
                           uint8_t sectors_per_cluster);

/** @brief Last failure seen by the driver (an ARK_E_* value, 0 after OK). */
int32_t ark_vfs_fat_last_error(void);

/** @brief Symbol name of an error code, for reports and test output. */
const char *ark_vfs_fat_error_name(int32_t err);

/**
 * @brief The FAT filesystem driver, named "fat".
 *
 * mount() reads the BPB from mnt->be and derives the FAT type from the
 * cluster count (the on-disk rule, not the BPB string), so a FAT12 image
 * mounted through this driver is handled as FAT12 even if the label says
 * otherwise.  A volume that is already mounted on the same backend pointer
 * is reused; a different backend while one is mounted returns ARK_E_BUSY.
 */
extern const ark_vfs_fsdrv_t ark_vfs_fat_fsdrv;

#ifdef __cplusplus
}
#endif

#endif /* __ARK_VFS_FAT_H__ */

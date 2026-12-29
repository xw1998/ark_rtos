/**
* @file ark_vfs_ext2.h
* @brief Read-only ext2 over an ark_vfs block backend (fsdrv "ext2")
*
* The driver mounts an ext2 revision 0/1 volume read-only and exposes
* stat, open/read/seek, and opendir/readdir/closedir.  It reads the real
* on-disk layout: superblock at byte 1024, block group descriptor table,
* 128-byte-or-larger inodes, 12 direct blocks plus single, double and
* triple indirect blocks, and directory entries walked by rec_len.
*
* Honest boundaries:
*   - Read-only: mount() marks the mount ARK_MNT_RO, and every mutation
*     entry point answers ARK_E_ROFS.  No write path exists.
*   - Block sizes 1024, 2048 and 4096 bytes (s_log_block_size 0..2).
*   - ext2 only: a volume whose s_feature_incompat carries bits other
*     than FILETYPE (e.g. a journaled ext3/ext4) is refused.
*   - Sparse files read as zeros for unallocated blocks.
*   - chmod/chown/utimes are NULL: the volume is read-only, so the core
*     answers ARK_E_NOSYS.
*   - No symlink traversal, no extended attributes, no hash-indexed
*     directory trees (classic linear directories only).
*
* The backend only needs byte-granular read; write/erase are never called.
*/
#ifndef __ARK_VFS_EXT2_H__
#define __ARK_VFS_EXT2_H__

#include "ark_vfs.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Last failure seen by the driver (an ARK_E_* value, 0 after OK). */
int32_t ark_vfs_ext2_last_error(void);

/** @brief Symbol name of an error code, for reports and test output. */
const char *ark_vfs_ext2_error_name(int32_t err);

/**
 * @brief The ext2 filesystem driver, named "ext2".
 *
 * mount() validates the superblock (magic, geometry, feature bits) and
 * builds the in-memory volume description; it never writes to the backend.
 * A backend that is already mounted is reused; a different backend while
 * one is mounted returns ARK_E_BUSY.
 */
extern const ark_vfs_fsdrv_t ark_vfs_ext2_fsdrv;

#ifdef __cplusplus
}
#endif

#endif /* __ARK_VFS_EXT2_H__ */

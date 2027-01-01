/**
* @file ark_vfs_config.h
* @brief Compile time limits.  Override by putting your own copy earlier on
*        the include path, or by defining these on the command line.
*
* Nothing here allocates: these are array sizes, so the whole library has a
* fixed, known footprint before the first line of code runs.
*/
#ifndef __ARK_VFS_CONFIG_H__
#define __ARK_VFS_CONFIG_H__

/** @brief How many mount points can exist at once.
 *
 *  8 is the largest value ARK_VFS_MERGE_MOUNTS can pack into its uint8_t
 *  child-mount mask.  Four was not enough once a board mounts its pseudo
 *  filesystems (/dev, /proc, /sys) next to / and data volumes: adding a
 *  second volume (e.g. a FAT card under /mnt/fat) failed with ARK_E_FULL. */
#ifndef ARK_VFS_MAX_MOUNTS
#define ARK_VFS_MAX_MOUNTS      8
#endif

/** @brief How many files/directories can be open at once. */
#ifndef ARK_VFS_MAX_FDS
#define ARK_VFS_MAX_FDS         8
#endif

/** @brief Longest accepted path, including the terminating NUL.
 *
 *  T134: an MMU build can hand down a larger value through the Ark RTOS
 *  board header (ARKRTOS_VFS_PATH_MAX / ARKRTOS_VFS_NAME_MAX) because the
 *  RAM budget there is not the MCU one.  Without such a definition the
 *  historical 64 / 32 defaults stay, so every MCU board is byte-for-byte
 *  unchanged.  The concrete numbers live in the board config (QEMU LA64:
 *  256 / 64) and in kernelsrc/include/arkrtos_vfs.h. */
#ifndef ARK_VFS_PATH_MAX
#ifdef ARKRTOS_VFS_PATH_MAX
#define ARK_VFS_PATH_MAX        ARKRTOS_VFS_PATH_MAX
#else
#define ARK_VFS_PATH_MAX        64
#endif
#endif

/** @brief Longest single path component, including the terminating NUL. */
#ifndef ARK_VFS_NAME_MAX
#ifdef ARKRTOS_VFS_NAME_MAX
#define ARK_VFS_NAME_MAX        ARKRTOS_VFS_NAME_MAX
#else
#define ARK_VFS_NAME_MAX        32
#endif
#endif

/** @brief Set to 1 to compile in the argument checks that cost cycles.
 *
 *  Off by default.  Even when off, NULL and empty paths are still refused -
 *  those are cheap checks that stop a crash rather than a bug. */
#ifndef ARK_VFS_STRICT_ARGS
#define ARK_VFS_STRICT_ARGS     0
#endif

/** @brief Merge child mount points into their parent directory listing.
 *
 *  With this on, "ls /" lists the mounts whose target is a direct child of
 *  "/" (e.g. "/dev", "/proc") even though the root filesystem was never told
 *  they were mounted over it.  It costs two bytes per open directory
 *  (ARK_VFS_MAX_FDS * 2 in total) and nothing at all for directories that
 *  have no child mounts.  Set to 0 to compile the merging out completely: the
 *  library then behaves exactly as it did before this option existed. */
#ifndef ARK_VFS_MERGE_MOUNTS
#define ARK_VFS_MERGE_MOUNTS    1
#endif

/** @brief Compile in the named socket node table (POSIX AF_UNIX pathname
 *  sockets without a filesystem behind them).
 *
 *  A socket node is a leaf that lives in the core's own small table: bind
 *  creates it, unlink removes it, stat/readdir report it as ARK_S_IFSOCK,
 *  and open() refuses it with ARK_E_NXIO.  Set to 0 to compile the table and
 *  every socket-node path out completely: the public entry points then
 *  return ARK_E_NOSYS and nothing else changes. */
#ifndef ARK_VFS_ENABLE_SOCK_NODES
#define ARK_VFS_ENABLE_SOCK_NODES 1
#endif

/** @brief How many socket nodes can exist at once (only used when
 *  ARK_VFS_ENABLE_SOCK_NODES is 1). */
#ifndef ARK_VFS_MAX_SOCKS
#define ARK_VFS_MAX_SOCKS       8
#endif

/** @brief T141: compile in the core-kept special node table (FIFOs, device
 *  nodes, symbolic links, hard-link aliases and inode pins).
 *
 *  Without them a path is just a path: stat() never follows anything and
 *  open() refuses the leaf types.  Set to 0 to compile the table and every
 *  special-node path out completely: the public entry points then return
 *  ARK_E_NOSYS and resolution behaves as it did before. */
#ifndef ARK_VFS_ENABLE_SPECIAL_NODES
#define ARK_VFS_ENABLE_SPECIAL_NODES 1
#endif

/** @brief How many special nodes can exist at once (only used when
 *  ARK_VFS_ENABLE_SPECIAL_NODES is 1). */
#ifndef ARK_VFS_MAX_SPECIALS
#define ARK_VFS_MAX_SPECIALS    16
#endif

/** @brief How many symlink/alias expansions one path resolution may perform
 *  before giving up with ARK_E_LOOP. */
#ifndef ARK_VFS_MAX_SYMLINK_DEPTH
#define ARK_VFS_MAX_SYMLINK_DEPTH 8
#endif

#if ARK_VFS_MERGE_MOUNTS && (ARK_VFS_MAX_MOUNTS > 8)
#error "ARK_VFS_MERGE_MOUNTS packs the child-mount set into a uint8_t; widen the mask or lower ARK_VFS_MAX_MOUNTS."
#endif

#define ARK_VFS_VERSION_MAJOR   0
#define ARK_VFS_VERSION_MINOR   1
#define ARK_VFS_VERSION_PATCH   0

#endif /* __ARK_VFS_CONFIG_H__ */

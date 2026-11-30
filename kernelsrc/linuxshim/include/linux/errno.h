/**
* @file linux/errno.h
* @brief Linux 驱动 shim：错误码（自研）
* @details 内核约定「函数返回负的 errno」，所以这里定义的是**正值**，驱动里
*          写 `return -EINVAL;`。数值取 Linux 通用表（asm-generic/errno-base.h
*          那一套），与宿主 libc 的 errno 数值一致，宿主门禁可以直接对账。
*/
#ifndef _LINUX_ERRNO_H
#define _LINUX_ERRNO_H

#define EPERM        1  /* Operation not permitted */
#define ENOENT       2  /* No such file or directory */
#define EINTR        4  /* Interrupted system call */
#define EIO          5  /* I/O error */
#define ENXIO        6  /* No such device or address */
#define E2BIG        7  /* Argument list too long */
#define EAGAIN      11  /* Try again */
#define ENOMEM      12  /* Out of memory */
#define EACCES      13  /* Permission denied */
#define EFAULT      14  /* Bad address */
#define EBUSY       16  /* Device or resource busy */
#define EEXIST      17  /* File exists */
#define ENODEV      19  /* No such device */
#define EINVAL      22  /* Invalid argument */
#define ENOSPC      28  /* No space left on device */
#define ERANGE      34  /* Result too large */
#define EOVERFLOW   75  /* Value too large for defined data type */
#define ENOSYS      38  /* Function not implemented */
#define EOPNOTSUPP  95  /* Operation not supported on transport endpoint */

/* 内核里判断「返回值是不是错误」的惯用写法 */
#define MAX_ERRNO 4095
#ifndef IS_ERR
#define IS_ERR_VALUE(x) ((unsigned long)(x) >= (unsigned long)-MAX_ERRNO)
static inline long arkrtos_ldrv_err_ptr(long error)
{
    return (long)error;
}
#define IS_ERR(ptr)        IS_ERR_VALUE((unsigned long)(ptr))
#define PTR_ERR(ptr)       ((long)(ptr))
#define ERR_PTR(error)     ((void *)arkrtos_ldrv_err_ptr(error))
#endif

#endif /* _LINUX_ERRNO_H */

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
#define EBADF        9  /* Bad file number（描述符已释放/不归我们） */
#define ENXIO        6  /* No such device or address */
#define E2BIG        7  /* Argument list too long */
#define EAGAIN      11  /* Try again */
#define ENOMEM      12  /* Out of memory */
#define EACCES      13  /* Permission denied */
#define EFAULT      14  /* Bad address */
#define EBUSY       16  /* Device or resource busy */
#define EEXIST      17  /* File exists */
#define ENODEV      19  /* No such device */
#define ENOTDIR     20  /* Not a directory（debugfs 的父句柄必须是目录） */
#define EISDIR      21  /* Is a directory（对目录做了值文件的读写） */
#define EINVAL      22  /* Invalid argument */
#define ENOSPC      28  /* No space left on device */
#define ERANGE      34  /* Result too large */
#define ENAMETOOLONG 36 /* File name too long（clk 句柄名装不下就拒绝，不截断） */
#define ETIMEDOUT   110 /* Connection timed out（轮询超时：控制器没在预算内回 ICF） */
#define EOVERFLOW   75  /* Value too large for defined data type */
#define ENOSYS      38  /* Function not implemented */
#define EOPNOTSUPP  95  /* Operation not supported on transport endpoint */
#define ENOTSUP     EOPNOTSUPP  /* 同一数值：pinctrl_select_state 等用它 */

/* 内核里判断「返回值是不是错误」的惯用写法。
 *
 * 指针与整数的转换一律走 `arkrtos_uptr_t`（与指针同宽）：
 *   - `IS_ERR_VALUE` 用指针宽度比较，LLP64（Win64）与 LP64 都对；
 *   - `ERR_PTR` 不做函数调用再强转（那会被 -Wbad-function-cast 抓），
 *     直接两次整数转换，符号扩展由调用者传进来的 long 负责。 */
#define MAX_ERRNO 4095
#ifndef IS_ERR
#define IS_ERR_VALUE(x) ((arkrtos_uptr_t)(x) >= (arkrtos_uptr_t)-MAX_ERRNO)
#define IS_ERR(ptr)        IS_ERR_VALUE((arkrtos_uptr_t)(ptr))
#define PTR_ERR(ptr)       ((long)(arkrtos_uptr_t)(ptr))
#define ERR_PTR(error)     ((void *)(arkrtos_uptr_t)(long)(error))
#endif

#endif /* _LINUX_ERRNO_H */

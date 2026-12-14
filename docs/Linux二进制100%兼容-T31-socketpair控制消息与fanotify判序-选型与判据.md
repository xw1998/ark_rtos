# T31：socketpair 的 sendmsg/recvmsg + SCM_RIGHTS/SCM_CREDENTIALS，fanotify 两号判序订正（选型与判据，起批前冻结）

日期：2026-12-14　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

号表已经 100%（327/327），这批判的不是"再加号"，而是**号表之后仍在错答的地方**：
`sendmsg`/`recvmsg` 对 socketpair 端点回 `-ENOTSOCK`（Linux 上它就是 socket），
以及 `fanotify_init`/`fanotify_mark` 回 `-ENOSYS`（内核里这两个号永远编进来，
第一条判定是能力检查，不是"没这个号"）。顺带把本层唯一能真传 fd 的通道
（`SCM_RIGHTS`）做成真实现。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（判据永远是 §2 那四条，这张表只排期）

| 候选 | 现状 | 本批判定 | 理由（对着内核源码） |
|------|------|---------|--------------------|
| `ptrace`(117) 受限真实现 | `-ENOSYS` | **不做** | 改点落在 `kernelsrc/src/arkrtos_task.c` / `arkrtos_task.h`，这两份是用户 WIP（本轮未获授权碰）。语义上真做要"信号投递前停下 + 父进程 `wait4` 回 `WIFSTOPPED` + `PTRACE_CONT` 续跑"，缺 task 侧停点接口就无从挂；硬写一个只记账不真停的 ptrace 就是假通过 |
| `userfaultfd`(282) | `-ENOSYS` | **不改** | 本内核等价于 `CONFIG_USERFAULTFD=n` 的内核：那条路在 `kernel/sys_ni.c` 里落到 `sys_ni_syscall`，**任何 flags 都是 `-ENOSYS`**。改成 `-EPERM`（未编译档上 `userfaultfd_syscall_allowed()` 走不到）反而变成"我们子系统齐全，只是没权限"——那是撒谎。选"没编这块"这条路，errno 就是同义答复 |
| `fanotify_init`(262) / `fanotify_mark`(263) | `-ENOSYS` | **改（判序订正）** | `fs/notify/fanotify/` 永远编进内核，`fanotify_init` 第一条是 `if (!capable(CAP_SYS_ADMIN)) { if ((flags & FANOTIFY_ADMIN_INIT_FLAGS) \|\| !fid_mode) return -EPERM; ... }`；本层 `capget` 全 0（无任何 capability），常见调用 `fanotify_init(0, 0)` 的第一步就 `-EPERM`。`-ENOSYS` 是错答 |
| `pkey_mprotect`/`pkey_alloc`/`pkey_free`(288/289/290) | `-ENOSYS` | **不动** | 本架构 Kconfig 无 `ARCH_HAS_PKEYS`，三号落 `sys_ni_syscall`，`-ENOSYS` 就是 Linux 同义答复 |
| `nfsservctl`(42) | `-ENOSYS` | **不动** | 3.1 起从内核删除，`sys_ni_syscall` 同义 |
| `arch_specific_syscall`(244) | `-ENOSYS` | **不动** | asm-generic 号表占位，本架构没挂任何实现 |
| `shm*`(194–197) 在关 `ARKRTOS_USE_PAGING_SHM` 档 | `-ENOSYS` | **不动** | 端口没有"同 PA 跨空间映射"时，整块能力确实不存在；开档时是真实现（T21/T22） |
| `sendmsg`(211)/`recvmsg`(212) 对 socketpair fd | `-ENOTSOCK` | **改（真实现）** | Linux 上 socketpair 端点就是 socket，`sendmsg`/`recvmsg` 走 `unix_stream_sendmsg`/`unix_dgram_sendmsg` + `scm_recv_unix`。本层判断在 `lx_sock_idx()` 里要求 `kind==LX_FD_SOCKET`，socketpair（`LX_FD_SOCKPAIR`）被挡在门外——这条边界挡住的不只是 errno，还挡住了 SCM |
| `SCM_RIGHTS` / `SCM_CREDENTIALS` | 无（`sendmsg` 带 control 一律 `-EOPNOTSUPP`） | **做（真实现）** | 判序与常量可逐条对 `net/core/scm.c`、`include/net/scm.h`、`net/unix/af_unix.c`：`__scm_send()` 的校验顺序、`scm_detach_fds()` 的 `MSG_CTRUNC`/`MSG_CMSG_CLOEXEC` 条件都是可机械判定的 |
| AF_INET 上的 control 消息 | `-EOPNOTSUPP` | **不动** | net 服务接口只有"地址 + 长度"，没有 control 通路；凭空收下 `SCM_RIGHTS` 再丢掉，等于告诉程序"传过去了" |
| 命名 socket / SO_PASSCRED / SO_PASSPIDFD | 无 | **不做** | 命名 socket 要文件系统里的 socket 节点；`SO_PASSCRED` 是"接收侧自动补凭证"的开关，与"发方显式带凭证"是两件事，本批只做后者并如实 `-ENOPROTOOPT` |

### 1.2 诚实边界（先说清楚不做什么）

1. **只有 socketpair**（AF_UNIX 匿名对）。AF_INET 侧一律维持 `-EOPNOTSUPP`，理由见上表最后两行。
2. **单条报文 ≤ `LX_PIPE_BUF`=256 B**，与 T23 的通道同一条边界；超过如实 `-EMSGSIZE`（Linux 对超出缓冲的 UDP 也这么答，这里不冒充"分段"）。
3. **fd 条数上限 = 本层 fd 表能给的**：Linux `SCM_MAX_FD=253`；本层 `LX_MAX_FD=8`，单条消息最多带 `LX_SP_SCM_FD_MAX=4` 个 fd，超了如实 `-EINVAL`（这是本层的小表，不是 Linux 的上限）。
4. **fd 的真实语义是"发方引用被钉住"**：发的那一刻对每个 fd 做一次 `lx_obj_inc`/`pipe` 计数，收方 `recvmsg` 时按同一对象装新 fd（再 `inc` 一次），消息被丢弃/关闭时把那份引用还回去。所以"发方先 close、收方后 recv"仍能拿到可用 fd（与 Linux 一致）；差异是**跨进程不成立**（本层一个进程槽，没有跨进程 fd 传递的场景）。
5. **没有 `SO_PASSCRED` 自动补凭证**：`recvmsg` 只回"发方显式带的"`SCM_CREDENTIALS`；`getsockopt(SO_PASSCRED)` 仍 `-ENOPROTOOPT`。
6. **fanotify 只做到"判序正确"**：`fanotify_init` 在能走到"建组"之前的路径上给 Linux 同义答复（`-EPERM`/`-EINVAL`）；真能建组的那一小块（无 `CAP_SYS_ADMIN` 但带了 `FAN_REPORT_FID` 系 flags）仍如实 `-ENOSYS`——本层没有 fsnotify 事件源，给个假 fd 比拒绝更糟。`fanotify_mark` 同理：参数判序 + `f_op` 判别（合法非 fanotify fd → `-EINVAL`）全做，永远走不到"真打标记"。

### 1.3 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`：`lx_sendmsg_core()` / `lx_recvmsg_core()`（约 10691/10766 行）、`lx_sock_idx()`（约 8286 行，"kind 必须 `LX_FD_SOCKET`"就是本批要放宽的那一条）、socketpair 段 `lx_sp_fd()` / `lx_sp_read()` / `lx_sp_write()`（约 4423/4515/4645 行）、`lx_obj_inc()` / `lx_obj_dec()`（约 2401/2431 行）、表态表 `s_lx_unsup[]`（约 25219 行，262/263 两行要移出）与 `lx_unsup_precheck()`。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t30()` 之后接 `t_t31()`。
- 判据文档：`docs/Linux二进制100%兼容-口径与路线图.md` §3.2 / §4。

## 2. 判据（起批前冻结，逐条机械可判）

### 2.1 正向判据

1. **宿主用例全绿**：`test_linux_abi_host` 新档 `t_t31()` 内所有断言通过；默认档 checks 数只增不减（T30 之后是 3446）。
2. **`sendmsg`/`recvmsg` 认 socketpair**：`SOCK_STREAM` / `SOCK_DGRAM` / `SOCK_SEQPACKET` 三种类型的端点都能走 `sendmsg`/`recvmsg`（不再 `-ENOTSOCK`）；`MSG_PEEK` 不消费、`MSG_TRUNC` 回整条长度、`MSG_DONTWAIT` 空队列 `-EAGAIN`、`MSG_NOSIGNAL` 写闭端不投 `SIGPIPE`、零长消息可收发、对流端 EOF 回 0。
3. **`SCM_RIGHTS` 真传递**：发方 `sendmsg` 带一个 fd，收方 `recvmsg` 拿到 `SOL_SOCKET`/`SCM_RIGHTS` 的 cmsg 且 `cmsg_len == CMSG_LEN(4)`；新 fd 可 `read` 出同样的字节（用管道当载荷最省事），`close` 它之后原 fd 仍可用。
4. **`MSG_CMSG_CLOEXEC`**：带该 flag 收到的新 fd 其 `FD_CLOEXEC` 置位（`fcntl(F_GETFD)` 读出 `FD_CLOEXEC`）；不带则未置位。
5. **`MSG_CTRUNC` 条件**：`msg_control==NULL` 但消息里带 fd → 置 `MSG_CTRUNC` 且**一个 fd 都不装**（收完原 fd 仍活着、fd 表计数不掉）；control 缓冲只够 1 个 fd 而消息带 2 个 → 装 1 个并置 `MSG_CTRUNC`。
6. **发侧判序**：`num = (cmsg_len - sizeof(struct cmsghdr)) / sizeof(int)`；`num > SCM_MAX_FD` → `-EINVAL`；`fd < 0` 或不存在 → `-EBADF`；`cmsg_len` 小于 `sizeof(struct cmsghdr)`（`CMSG_OK` 失败）→ `-EINVAL`；`cmsg_level != SOL_SOCKET` 的 cmsg **被忽略而不是报错**（Linux 是 `continue`）；`SOL_SOCKET` 下未知 `cmsg_type` → `-EINVAL`。
7. **`SCM_CREDENTIALS` 判序**：`cmsg_len != CMSG_LEN(sizeof(struct ucred))` → `-EINVAL`；`pid`/`uid`/`gid` 必须是"当前任务 + 0/0"（本层单用户、无 capability），否则 `-EPERM`；`pid` 指向不存在的任务 → `-ESRCH`。
8. **fanotify 判序**：`fanotify_init(0, 0)` → `-EPERM`（不是 `-ENOSYS`）；`fanotify_init(FAN_CLASS_CONTENT, 0)` → `-EPERM`；`fanotify_init(FAN_REPORT_DIR_FID|FAN_REPORT_NAME, 0)`（fid_mode 合法）→ `-ENOSYS`；`fanotify_init(FAN_REPORT_DIR_FID, 0)`（fid_mode 不全）→ `-EPERM`。`fanotify_mark`：`mask` 高 32 位非 0 → `-EINVAL`；`flags` 越出 `FANOTIFY_MARK_FLAGS(0x7FF)` → `-EINVAL`；`mark_type` 非法 → `-EINVAL`；`FAN_MARK_ADD` 且 `mask==0` → `-EINVAL`；坏 fd → `-EBADF`（在参数检查之后）；合法但非 fanotify 的 fd（普通文件/管道）→ `-EINVAL`（因为 `f_op` 不对，Linux 在这里不返 `EBADF`）。
9. **覆盖率**：`coverage_gate.py` 的 `arkrtos_linux_abi` 并集 **≥ 97.60（基线只许上提，禁止 `--update`）**。
10. **子门禁**：`linux_abi_gate` 14 passed；`warn_gate` 320 TU 零告警；全量 `ci_gate --jobs 1` **143 passed / 0 failed / 0 skipped**。
11. **`icount-stack` 不变**：十档合成镜像的判据行（含 `[fork] socket round trips ... < 800 ms`）读数不劣化，`-icount` 档零 FATAL。

### 2.2 反假绿（坏样本必须被判红）

1. 把 `SCM_RIGHTS` 发侧改成"只记 fd 号、不钉引用"：发方 `close` 后收方 `recvmsg` 拿到坏 fd → 用例② 必须红。
2. 把 `MSG_CTRUNC` 条件写成 `i <= count`（永远置位）或整段删掉：用例⑤ 必须红。
3. 把 `fanotify_init` 的 `-EPERM` 分支去掉（退回 `-ENOSYS`）：用例⑧ 必须红。
4. 把 `cmsg_level != SOL_SOCKET` 从"忽略"改成"报错"：用例⑥ 必须红。
5. 把 `MSG_CMSG_CLOEXEC` 无条件置位（或不置位）：用例④ 必须红。
6. 改动后 `coverage_gate` 掉到 97.60 以下：必须红（不许 `--update`）。

## 3. 实现要点（判序照内核，边界照 §1.2）

- **cmsg 布局两套**：`struct cmsghdr { size_t cmsg_len; int cmsg_level; int cmsg_type; }`，ILP32 是 12 字节、LP64 是 16 字节；`CMSG_LEN(n) = CMSG_ALIGN(sizeof(cmsghdr)) + n`（对齐量 = `sizeof(size_t)`）。两套偏移都要在宿主上被断言（`FORCE32`/`FORCE64` 两档），与 `msghdr` 已有的两套偏移同一套写法。
- **发侧**（`__scm_send`）：逐条 `for_each_cmsghdr` → `CMSG_OK` → `level != SOL_SOCKET` 跳过 → `SCM_RIGHTS`（要求 `PF_UNIX`，本层 socketpair 恒是）→ `scm_fp_copy` → `SCM_CREDENTIALS`（`scm_check_creds`）→ 其它 `-EINVAL`。
- **收侧**（`scm_detach_fds` + `__scm_recv_common`）：`msg_control==NULL` 且有待传 fd → 置 `MSG_CTRUNC` 并销毁（不装）；否则 `fdmax = min((controllen - sizeof(cmsghdr))/sizeof(int), count)`，装 `fdmax` 个、写 `cmsg_len = CMSG_LEN(fdmax*4)`、`cmsg_level=SOL_SOCKET`、`cmsg_type=SCM_RIGHTS`；`i < count` 或 `count && fdmax<=0` → `MSG_CTRUNC`。
- **装 fd**：复用 `lx_fd_dup_to(fd, -1)` 的同一条"新槽 + 对象 `inc`"路径，不新造一套；`O_CLOEXEC` 按 `MSG_CMSG_CLOEXEC` 决定。
- **socketpair 的 `sendmsg`**：把 iovec 拼进 `s_msg_buf`（已有），整条交给 `lx_sp_write()`；`recvmsg` 先 `lx_sp_read()` 把报文读进 `s_msg_buf`，再按 `iov` 摊回去（DGRAM 的报文边界不能拆成多次 `write`）。
- **fanotify**：262/263 从 `s_lx_unsup[]` 移出，改走 `lx_fanotify_init()` / `lx_fanotify_mark()` 两个函数，判序与常量按 §2.1 第 8 条；`lx_unsup_precheck()` 不用改（它管的是 umount2/swapon 的 flags 白名单）。

## 4. 交付物与门禁

| 交付物 | 内容 |
|--------|------|
| 内核 | `kernelsrc/src/arkrtos_linux_abi.c`：cmsg 解析、`SCM_RIGHTS`/`SCM_CREDENTIALS`、socketpair 上的 `sendmsg`/`recvmsg`、`lx_fanotify_init`/`lx_fanotify_mark`、表态表两行移出 |
| 用例 | `kernelsrc/tests/test_linux_abi_host.c`：`t_t31()`（§2.1 第 2–8 条逐条一断言） |
| 文档 | 本文；`口径与路线图.md` §3.2/§4；`docs/README.md` 与 `README.en.md` 索引 |
| 门禁 | 宿主各档 + `linux_abi_gate` + `coverage_gate` + `warn_gate` + 全量 `ci_gate`（143/0/0）+ `icount-stack` |

## 5. 本批不做（保持表态，理由在 §1.1）

`ptrace`(117)（改点在用户 WIP 的 task.c，且缺停点接口）、`userfaultfd`(282)（等价 `CONFIG_USERFAULTFD=n`，`-ENOSYS` 即同义）、pkey 三号、`nfsservctl`、`arch_specific_syscall`、关档时的 `shm*`、AF_INET 的 control 消息、命名 socket、`SO_PASSCRED`/`SO_PASSPIDFD` 自动补凭证。

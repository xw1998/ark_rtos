# T76：userfaultfd 受限真实现：userfaultfd(282) / UFFDIO_API / 范围注册表 / COPY-ZEROPAGE-WRITEPROTECT 真实内存操作（选型与判据，起批前冻结）

日期：2026-12-18　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

路线图 §3.2 的 `userfaultfd`(282) 此前整号 `-ENOSYS`（§7「不做」清单）。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2，`/proc/sys/vm/unprivileged_userfaultfd=0`，无任何 capability）
探针 `t76_probe1.c`～`t76_probe7.c` 实测，一次性补齐受限真实现（八档全编入）：`userfaultfd` 按 flags 判序建 fd（模拟无 CAP_SYS_ADMIN，
缺 `UFFD_USER_MODE_ONLY` → `-EPERM`），`UFFDIO_API` 判序握手（api=0xAA、features 掩码 0x1FFFF、`EVENT_FORK` → `-EPERM`、二次调用 `-EINVAL`），
每 fd 4 槽注册范围表（MISSING/WP 掩码、页填充位图与写保护位图），`UFFDIO_COPY`/`UFFDIO_ZEROPAGE` 经 `copy_from_user/to_user` 真实搬运/清零内存并维护页状态
（`-EEXIST`/`-ENOENT`/`-EFAULT`/`-EINVAL`），`UFFDIO_WRITEPROTECT` 写保护位置位/清除、`UFFDIO_UNREGISTER`/`UFFDIO_WAKE` 范围校验，
fd 行为（`F_GETFL`/`F_GETFD`/`lseek` 恒 0/`write` → `-EBADF`/`read` 小缓冲 `-EINVAL`、非阻塞 `-EAGAIN`、阻塞挂起重放/`poll` API 前 `POLLERR`、API 后 0）。
并如实写明边界：本层内存预映射，**没有按需缺页上呼通路**，不会产生 `UFFD_EVENT_PAGEFAULT` 等任何事件（read 恒无事件）；
本层无共享映射（八档 `ARKRTOS_USE_PAGING_SHM=0`），`MODE_MINOR` 恒 `-EINVAL`、`UFFDIO_CONTINUE` 不可成功；`UFFDIO_MOVE`/`UFFDIO_POISON` 不做，恒 `-EOPNOTSUPP`，
`ioctls` 位图只如实声明已实现命令位；注册范围 ≤16 页、表 4 槽、对象池 2 槽。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，无任何 capability；`t76_probe1.c`～`t76_probe7.c`，注意 x86_64 `SYS_userfaultfd=323`、本仓 asm-generic 号表 `LX_SYS_USERFAULTFD=282`）：

| 用例 | WSL 6.18 实测 | 本层现状（T75） | 本批判定 |
|------|---------------|------------------|---------|
| `userfaultfd(flags)` 判序 | flags 合法位 `O_CLOEXEC(0x80000)｜O_NONBLOCK(0x800)｜UFFD_USER_MODE_ONLY(1)`；含未知位（如 `0x3`）→ `-EINVAL`；`(flags & 1)==0`（无 `UFFD_USER_MODE_ONLY`，`unprivileged_userfaultfd=0`）→ `-EPERM`；`0x801`/`0x80001` 成功建 fd | 号表 `{282u, -LX_ENOSYS}` | **同：`(flags & ~(0x80000｜0x800｜1))!=0` → `-EINVAL`；`(flags & 1)==0` → `-EPERM`；合法建 `LX_FD_USERFAULTFD(22)` fd，对象池 2 槽（满 `-ENFILE`）** |
| fd 状态 | 无 `O_RDWR`；`F_GETFL = (NONBLOCK?0x800:0)`；`F_GETFD = (CLOEXEC?1:0)`；`lseek(fd,任意,SEEK_SET/CUR/END)=0`（noop_llseek，不改游标）；`write(fd,"x",1)` → `-EBADF`；`dup` 共享同一 ctx（关原 fd 后 dup 仍可用） | 无 fd | **同：`lx_fd_install(22, oi, NONBLOCK?LX_FOBJ_NONBLOCK:0 ｜ CLOEXEC?LX_FOBJ_CLOEXEC:0)`；lseek 恒回 0；write → `-EBADF`；dup 走 `lx_obj_inc/dec` 共用对象、fork 不复制对象类 fd** |
| API 前行为 | `read(fd,buf,64)`（count≥32）→ `-EINVAL`；`poll(POLLIN｜POLLOUT)` 返回 1、`revents=POLLERR(0x8)`；所有 `UFFDIO_*` ioctl（REGISTER/UNREGISTER/WAKE/COPY/ZEROPAGE/WRITEPROTECT/CONTINUE）→ `-EINVAL` | 无 | **同：API 前 read → `-EINVAL`；poll 恒并入 `POLLERR`；所有 UFFDIO_* ioctl → `-EINVAL`（API ioctl 自身除外）** |
| `UFFDIO_API`(0xC018AA3F) | 结构 24B `{u64 api, u64 features, u64 ioctls}`；arg NULL → `-EFAULT`；`api != 0xAA` → `-EINVAL`；`features & ~0x1FFFF`（如 `0x20000+`）→ `-EINVAL`；`features & 0x2(UFFD_FEATURE_EVENT_FORK)` → `-EPERM`；其余位 0..0x10000 接受；成功写回 `features=0x1FFFF`、`ioctls=0x8000000000000003`（bit0 REGISTER｜bit1 UNREGISTER｜bit63 API）；同一 fd 第二次 API → `-EINVAL` | 无 | **同：按该判序，成功写回 `features=0x1FFFF`、`ioctls=0x8000000000000003`，二次 `-EINVAL`（features 位为能力回声，本层不产生事件，边界见 §1.2）** |
| `UFFDIO_REGISTER`(0xC020AA00) 校验 | 结构 32B `{range{start,len}, mode, ioctls}`；地址未页对齐、len=0、len 非 0x1000 倍数、地址回绕、addr=0、未映射地址（含 ELF 起始/已映射后紧随的未映射页）→ `-EINVAL`；mode=0 或未知位（8、1<<33）→ `-EINVAL`；已映射地址（含 PROT_NONE、MAP_SHARED anon）→ 0；`MISSING(1)｜WP(2)=3` 接受；`MINOR(4)` 仅 MAP_SHARED/shmem 接受，anon private → `-EINVAL`；同页重复 REGISTER（不同 mode）→ 0 | 无 | **同：先 `addr&0xFFF`、`len==0`、`len&0xFFF`、回绕、`mode==0`、`mode & ~7` → `-EINVAL`；`MINOR` 位 → `-EINVAL`（本层无共享映射，等同 anon-private）；地址须落在已分配堆窗口 `[lx_heap_base(), s_heap_cur)` 内否则 `-EINVAL`；范围 ≤16 页（`LX_UFFD_MAX_PAGES`，超出 `-ENOMEM`）；4 槽表（重叠合并 mode，满 `-ENOMEM`）；成功写回 `ioctls` 为已实现命令位（MISSING → `0x1c` = WAKE｜COPY｜ZEROPAGE；含 WP → 加 `0x40` WRITEPROTECT → `0x5c`，与 WSL 0x13c/0x17c 的差是 MOVE/POISON 未实现，见边界 4）** |
| `UFFDIO_UNREGISTER`(0x8010AA01) / `UFFDIO_WAKE`(0x8010AA02) | 结构 16B `{start,len}`；未对齐 / len=0 / 非页长 → `-EINVAL`；未注册地址（对齐）→ 0；跨注册/未注册范围 → 0（部分解除）；解除后可重新 REGISTER；WAKE 对已注册/未注册/未映射的对齐范围 → 0 | 无 | **同：判对齐/非零/页长后 UNREGISTER 裁剪/移除覆盖槽并返回 0（从未注册也 0）；WAKE 校验后恒 0** |
| `UFFDIO_COPY`(0xC028AA03) | 结构 40B `{u64 dst,src,len,mode, s64 copy}`；dst 未对齐/len=0/非页长/mode 含未知位(4) → `-EINVAL`；dst 未注册 → `-ENOENT`；src NULL → `-EFAULT`；已存在页且无 MODE_WP → `-EEXIST(17)`；`MODE_DONTWAKE(1)` 接受；`MODE_WP(2)` 仅 WP 注册范围接受（MISSING-only 用 MODE_WP → `-EINVAL`），WP 范围 COPY MODE_WP 成功；成功 `copy=len`、返回 0 | 无 | **同：判序 对齐/len/mode → dst 覆盖在 MISSING 注册范围（否则 `-ENOENT`）→ src NULL `-EFAULT` → MODE_WP 需该范围含 WP（否则 `-EINVAL`）→ 页已填充 `-EEXIST`；成功用 `copy_from_user`+`copy_to_user` 真搬 len 字节、置填充位（及 MODE_WP 写保护位）、写 `copy=len` 返回 0；失败写 `copy=-errno`** |
| `UFFDIO_ZEROPAGE`(0xC020AA04) | 结构 32B `{range, mode, s64 zeropage}`；len=0/未对齐/非页长 → `-EINVAL`；mode 只认 `DONTWAKE(1)`（mode=2 → `-EINVAL`）；未注册 → `-ENOENT`；已存在页 → `-EEXIST`（失败时写 `zeropage=-17`） | 无 | **同：按判序；成功用 `copy_to_user` 真清零、置填充位、`zeropage=0` 返回 0；失败写 `zeropage=-errno`** |
| `UFFDIO_WRITEPROTECT`(0xC018AA06) | 结构 24B `{range, mode}`；mode 合法位 `WP(1)｜DONTWAKE(2)`；mode 含 bit2 或 `WP｜DONTWAKE(3)` → `-EINVAL`（mode 校验优先于范围）；未对齐/len=0 → `-EINVAL`；未注册或无 WP 注册 → `-ENOENT`；WP 注册范围上设置/清除 → 0 | 无 | **同：先参数（对齐/len）与 mode（`(mode & ~3)!=0 ｜｜ mode==3` → `-EINVAL`），再范围须覆盖在含 WP 的注册槽（否则 `-ENOENT`），按 mode&1 置/清写保护位图返回 0（只记账，无硬件写保护，边界 7）** |
| `UFFDIO_CONTINUE`(0xC020AA07) | 结构 32B `{range, mode, s64 mapped}`；MISSING-only 范围 → `-EINVAL`；未注册 → `-ENOENT`；MINOR shared-anon 上 → `-EFAULT(14)`（未落 page cache）；mode 含未知位 → `-EINVAL` | 无 | **同：参数与 mode(`& ~3`) 校验 `-EINVAL`；未注册 `-ENOENT`；因 MINOR 恒不可注册，已注册范围恒 `-EINVAL`（写 `mapped=-errno`），不声称成功** |
| `UFFDIO_MOVE`(0xC028AA05) / `UFFDIO_POISON`(0xC020AA08) | WSL：MOVE 未注册范围 `-EINVAL`；POISON `0` | 无 | **不做：恒 `-EOPNOTSUPP`（如实声明未实现，不返回 0 冒充成功，见边界 3）** |
| `read` 行为 | 需 `count >= 32`（`sizeof(struct uffd_msg)`；31、0 → `-EINVAL`）；API 后无事件 + `O_NONBLOCK` → `-EAGAIN`；无事件阻塞应等待 | 无 | **同：`want < 32` → `-EINVAL`；API 前 `-EINVAL`；无事件非阻塞 `-EAGAIN`；阻塞走 `lx_sig_pending_unblocked()`→`-EINTR`、`arkrtos_port_svc_restart`→`-EAGAIN`、`arkrtos_task_block_in_critical(LX_WAIT_SLICE_MS)`+`LX_RET_RETRY`；本层无事件源，永不返回 uffd_msg** |
| `poll` 行为 | API 前 `revents=POLLERR(0x8)`（poll 返回 1）；API 后无事件 `revents=0` | 无 | **同：`lx_poll_revents`/AIO poll 在 API 前恒并入 `POLLERR`，API 后无就绪位；读/写就绪判定 0** |
| 槽位与档位 | — | 无 | **`LX_FD_USERFAULTFD(22)`；`LX_UFFD_MAX=2` 对象池、`LX_UFFD_REG_MAX=4` 注册表、`LX_UFFD_MAX_PAGES=16`（64KB 范围上界）；八档全编入（不挂 SELECT/SOCKET 守卫）；静态 RAM ≈2×(4×(2×8+2×8+16+16)+~32) ≈1KB；0 告警** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只做 userfaultfd 受限真实现，八档全编入；新 fd 种类 `LX_FD_USERFAULTFD(22)`、对象池 `LX_UFFD_MAX=2`（第 3 个 `-ENFILE`）、注册表 `LX_UFFD_REG_MAX=4` 槽（第 5 个或跨度超 `LX_UFFD_MAX_PAGES=16` 页 → `-ENOMEM`）。
2. **没有按需缺页上呼通路**：本层用户内存预映射（静态窗口 + 堆游标），没有「访问缺页 → 内核发 `UFFD_EVENT_PAGEFAULT`」机制，也没有 fork/remap/remove/unmap 事件源；`read` 永不返回 `uffd_msg`（恒 `-EINVAL`/`-EAGAIN`/`-EINTR`/阻塞重放），`features=0x1FFFF` 是 API 能力回声（与 WSL 同读数），不代表本层会投递这些事件。
3. `UFFDIO_MOVE`、`UFFDIO_POISON` 不实现，恒 `-EOPNOTSUPP`（WSL 上 MOVE 未注册回 `-EINVAL`、POISON 回 0，本层不冒充成功，差异如实记录）。
4. `UFFDIO_REGISTER` 成功写回的 `ioctls` 位图只声明已实现命令位：MISSING only → `0x1c`（WAKE bit2｜COPY bit3｜ZEROPAGE bit4）；含 WP → `0x5c`（加 WRITEPROTECT bit6）；不声明 MOVE(bit5)/POISON(bit8)/CONTINUE(bit7)（WSL 为 `0x13c`/`0x17c`，差在未实现命令，见边界 3）。
5. `MODE_MINOR(4)` 恒 `-EINVAL`：本层八档 `ARKRTOS_USE_PAGING_SHM=0`，没有共享映射（`MAP_SHARED` anon `-ENOSYS`），与 WSL 对 anon-private 的实测一致；因此 `UFFDIO_CONTINUE` 不可成功（未注册 `-ENOENT`、已注册 `-EINVAL`）。
6. 「已映射」判定是堆窗口游标 `[lx_heap_base(), s_heap_cur)`（`brk`/`mmap` 推进），不是 VMA 表：程序映像、解释器区、栈区、文件映射段不在范围内；`MAP_FIXED` 档丢弃后再注册的页按映射窗口处理。
7. 页填充位图与写保护位图是每注册槽的记账（`pop[]`/`wp[]` 各 16 字节）：`REGISTER` 后槽内页视为未填充，`COPY`/`ZEROPAGE` 真写内存并置填充位，第二次 `COPY`/`ZEROPAGE` 命中已填充页 `-EEXIST`；**用户直接读写那段内存不经过本层记账**，`WRITEPROTECT`/`COPY MODE_WP` 只置/清 `wp[]` 记账位，**不做硬件写保护、不产生缺页**。
8. `userfaultfd(flags)` 缺 `UFFD_USER_MODE_ONLY(1)` 恒 `-EPERM`（模拟 WSL `unprivileged_userfaultfd=0`、无 CAP_SYS_ADMIN）；`UFFDIO_API` 的 `features & UFFD_FEATURE_EVENT_FORK(0x2)` 恒 `-EPERM`（同上）；`features` 其他位 0..0x10000 接受。
9. `read` 阻塞按 `LX_WAIT_SLICE_MS` 时间片重放：`lx_sig_pending_unblocked()` → `-EINTR`，`arkrtos_port_svc_restart` → `-EAGAIN`，否则返回 `LX_RET_RETRY`；`want < 32` 先于 API 状态判定（0/31 均 `-EINVAL`）。
10. `write(uffd_fd)` 恒 `-EBADF`（fd 非可写）；`lseek` 任意 whence/offset 恒返回 0 且不改游标（noop_llseek）；`dup` 共用同一对象（`lx_obj_inc/dec` 维护 refs，最后一份关闭清对象），`fork` 不复制对象类 fd。
11. `poll` API 前 `POLLERR`（不受 events 掩码约束），API 后 `revents=0`；AIO poll 同口径（API 前 `POLLERR`，API 后无就绪位）；`select` 读/写就绪恒 0，`lx_fd_rw_ok` 接受该 fd。
12. `UFFDIO_COPY` 失败时把 `copy` 写为 `-errno`，`UFFDIO_ZEROPAGE` 失败时把 `zeropage` 写为 `-errno`，`UFFDIO_CONTINUE` 失败时把 `mapped` 写为 `-errno`（WSL 实测 zeropage=-17）；成功时分别为 `len`/`0`/`0`。
13. `UFFDIO_REGISTER` 重叠/重复注册合并进已有槽（mode 取并集）；跨多槽覆盖按首槽判断（重叠范围仍按各自槽查 MISSING/WP，未覆盖的页 `-ENOENT`/`-EINVAL`，边界 6 已注明表小）。
14. 宿主用例覆盖上述全部正向与反假绿判据；T30 旧的 `userfaultfd` `-ENOSYS` 断言按新行为订正，其他 T 批行为不变；`linux_abi_gate` 中原「未知号样本 282 userfaultfd」若仍以 282 作未知号样例，改用其他仍未实现号（如 `pkey_mprotect 288`）并如实记录。
15. 本批按用户指示**全部功能做完后统一测试**（实现 + 宿主用例 + 覆盖率补测 + 八档构建 + 三门禁 + A7 + 全量 `ci_gate.py --jobs 8`，门禁串行），一次性回填文档并逐文件 `git add` 提交推送；覆盖率基线 97.60 只升不降、不改阈值、禁 `--update`；不碰 17 个用户 WIP 文件，不 add `docs/api/Ark RTOS_API参考.md`；`kernelsrc/src/arkrtos_linux_abi.c` 与 `kernelsrc/tests/test_linux_abi_host.c` 保持纯 CRLF，`docs/README.md`/`docs/README.en.md`/`docs/已知限制.md` 保持纯 LF，本判据文档纯 CRLF。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t76` 经 `call(c, T_NR_USERFAULTFD / ...)` 与真实 ioctl/read/write/lseek/poll/mmap/brk 假入口断言，八档全编入全档执行真路径）：
1. syscall 判序：`flags` 含未知位（`0x2`、`0x4`、`0x1000`、`0x3`、`0x802` 等）→ `-EINVAL`；合法位组合但缺 bit0（`0`、`0x800`、`0x80000`、`0x80800`）→ `-EPERM`；`0x1`/`0x801`/`0x80001`/`0x80801` 成功建 fd（`fd>=3`）；对象池 2 槽，第 3 个 `-ENFILE`；`F_GETFL` 仅 NONBLOCK 位（0 或 0x800，无 O_RDWR）；`F_GETFD` 随 CLOEXEC（0/1）。
2. fd 基础行为：`lseek(fd, any, SEEK_SET/CUR/END)` 恒 0；`write(fd, "x", 1)` → `-EBADF`；API 前 `read(fd, buf, >=32)` → `-EINVAL`；API 前 `poll` 返回 1 且 `revents & POLLERR`（即使 events 只给 POLLIN）；API 前所有 UFFDIO_*（REGISTER/UNREGISTER/WAKE/COPY/ZEROPAGE/WRITEPROTECT/CONTINUE/MOVE/POISON）→ `-EINVAL`；非 uffd fd 上用 UFFDIO_* → `-ENOTTY`；未知 cmd `0x12345` → `-ENOTTY`。
3. API 判序：`arg=0` → `-EFAULT`；`api!=0xAA` → `-EINVAL`；`features & ~0x1FFFF`（`0x20000`、`0x100000`）→ `-EINVAL`；`features & 0x2`（`0x2`、`0x3`、`0x1FFFF` 均含 0x2）→ `-EPERM`；`features=0`/`0x1`/`0x1FFFD` 成功且写回 `features==0x1FFFF`、`ioctls==0x8000000000000003`；同 fd 第二次任何合法 API（含 `features=0`）→ `-EINVAL`；坏 `features` 不置 API 已完成。
4. REGISTER 判序矩阵：未对齐（addr+1）/len=0/len 非页长（0x1001、0x800）/回绕/addr=0/未映射地址（窗口外、窗口内未分配、超过 `s_heap_cur`）→ `-EINVAL`；mode=0、mode 含未知位（8、1<<33）→ `-EINVAL`；mode 含 MINOR（4、5、6、7）→ `-EINVAL`；MISSING(1)、WP(2)、MISSING|WP(3) 合法 → 0；成功写回 `ioctls`：MISSING → `0x1c`，WP-only → `0x5c`，MISSING|WP → `0x5c`；范围 >16 页（17 页）→ `-ENOMEM`；第 5 槽（4 段不重叠注册后）→ `-ENOMEM`；同页重复注册（不同 mode）→ 0 且 mode 合并。
5. UNREGISTER / WAKE：未对齐/len=0/非页长 → `-EINVAL`；未注册地址对齐范围 → 0；跨注册/未注册范围部分解除 → 0，解除后可重新 REGISTER 且新槽 mode 生效；WAKE 对已注册/未注册/未映射的对齐范围 → 0。
6. COPY 正向：在已注册 MISSING 页上从真实 src 区拷贝 → 0、`copy==len`、目标内存逐字节等于源、填充位生效（再次 COPY → `-EEXIST` 且目标字节不被覆盖）；`MODE_DONTWAKE(1)` 接受；WP 注册范围 `MODE_WP(2)` → 0 且目标字节真实写入；`MODE_WP|DONTWAKE(3)` 接受。
7. COPY 错误面：dst 未对齐/len=0/非页长/mode 含 bit2(4)/mode 含位 3 → `-EINVAL`；dst 未注册（落在未注册页）→ `-ENOENT`；dst 落在 WP-only 注册范围（无 MISSING）→ `-ENOENT`；src=NULL → `-EFAULT`；src 越出窗口不可读 → `-EFAULT` 且目标不被写入；已填充页 → `-EEXIST`；MISSING-only 范围用 `MODE_WP(2)` → `-EINVAL`（且目标不被写入）；失败时 `copy==-errno`。
8. ZEROPAGE 正向与错误面：已注册未填充页 → 0、`zeropage==0`、整页被真实清零（先写满 0xAA 验证）、填充位生效；未对齐/len=0/非页长/mode=2/mode=4 → `-EINVAL`；`MODE_DONTWAKE(1)` 接受；未注册 → `-ENOENT`；WP-only 范围 → `-ENOENT`；已填充页 → `-EEXIST` 且 `zeropage==-17`（内存不被清零）。
9. WRITEPROTECT：未对齐/len=0 → `-EINVAL`；mode=3（WP|DONTWAKE）、mode=4、mode=8 → `-EINVAL`（mode 校验优先于范围，未注册范围也回 `-EINVAL`）；未注册范围 → `-ENOENT`；MISSING-only 注册范围 → `-ENOENT`；WP 注册范围设置（mode=1）/清除（mode=0）/DONTWAKE（mode=2）→ 0，写保护位记录正确（随后 COPY MODE_WP 生效/清除可观察）。
10. CONTINUE：未对齐/len=0/mode 含未知位 → `-EINVAL`；未注册范围 → `-ENOENT`（`mapped==-errno`）；已注册（MISSING/WP³）范围 → `-EINVAL`（`mapped==-errno`），不得返回 0。
11. MOVE / POISON：恒 `-EOPNOTSUPP`（不返回 0 不返回 `-EINVAL` 冒充未注册）。
12. read 行为：`want=0/1/31` → `-EINVAL`（API 前后均先于状态判）；API 后 `want=32` 非阻塞 → `-EAGAIN`；阻塞且无事件 → 信号挂起 `-EINTR`、端口不可重放 `-EAGAIN`、可重放路径触发 `block_in_critical(LX_WAIT_SLICE_MS)` 并返回 `LX_RET_RETRY`；`poll` API 后 `revents==0`（POLLIN|POLLOUT 均不置）。
13. 生命周期与不回归：`dup` 后关原 fd，dup 副本仍可用（同对象）；最后一份关闭后对象槽释放可再建；fork 不复制对象类 fd；`arkrtos_linux_abi_reset` 清空池（复用后第 1 槽可建）；T30 旧 `userfaultfd == -ENOSYS` 断言订正；八档 0 告警。
14. 反假绿——不得假成功：COPY 必须真经 `copy_from_user/to_user` 搬运字节（用不同源模式断言目标内存真变）；ZEROPAGE 必须真清零（预填 0xAA 断言变 0）；已填充页必须 `-EEXIST` 且不覆盖；未注册必须 `-ENOENT`；MOVE/POISON 不得返回 0；CONTINUE 不得返回 0；API 未调用前 REGISTER/COPY 等必须 `-EINVAL`；features 含 EVENT_FORK 必须 `-EPERM`。
15. 反假绿——覆盖率与范围：八档 0 failed 且 0 告警；`linux_abi_gate` 14 passed / 0 failed（或如 282 未知号样本调整，读数如实记录）；`warn_gate` 全量零告警；`icount_stack_gate` 10 passed / 0 failed；覆盖率并集 ≥97.60（禁 `--update`、不改阈值）；全量 `ci_gate.py --jobs 8 --timeout 2400` 中 `doc-index` 通过（`api-doc` 因 17 WIP 注释预期 stale 失败如实说明，`imx6ul-linux` 如再现既有 WIP 串口撕裂如实记录）；不改系统调用号表语义（282 从表态表移入真实现分派）、不碰 17 个用户 WIP 文件；换行约束同 §1.2 边界 15。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：`LX_FD_USERFAULTFD(22)`、`LX_UFFD_*` 常量、`lx_uffd_t`/`lx_uffd_reg_t` 对象池 `s_uffd[LX_UFFD_MAX]`；`lx_userfaultfd()` 系统调用真实现（flags 判序 + 建 fd + 池满 `-ENFILE`）；`lx_uffd_ioctl()`（API/REGISTER/UNREGISTER/WAKE/COPY/ZEROPAGE/WRITEPROTECT/CONTINUE/MOVE/POISON 判序与真实内存操作）；`lx_uffd_read()`；`lx_ioctl` case 分派；`lx_read`/`lx_write`/`lx_seek_core`/`lx_poll_revents`/`lx_aio_poll_revents`/`lx_fd_read_ready`/`lx_fd_write_ready`/`lx_fd_rw_ok`/`lx_obj_inc`/`lx_obj_dec`/`arkrtos_linux_abi_reset` 分派；从 `s_lx_unsup` 删除 282 行。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t76`（含覆盖率补测，如 `t_t76cov`）与 main 接线；T30 旧 `userfaultfd` 断言订正。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。

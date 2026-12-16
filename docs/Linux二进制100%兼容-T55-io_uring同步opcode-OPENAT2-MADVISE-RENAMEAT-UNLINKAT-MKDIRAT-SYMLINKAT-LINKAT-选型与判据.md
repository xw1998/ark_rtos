# T55：io_uring 同步 opcode 扩展：OPENAT2 / MADVISE / RENAMEAT / UNLINKAT / MKDIRAT / SYMLINKAT / LINKAT（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T54 已把 `FALLOCATE(17)`/`OPENAT(18)`/`STATX(21)`/`FADVISE(24)` 做成同步内联完成真实现，
但 `MADVISE(25)`/`OPENAT2(28)`/`RENAMEAT(35)`/`UNLINKAT(36)`/`MKDIRAT(37)`/`SYMLINKAT(38)`/`LINKAT(39)`
仍落 SQE `res=-EINVAL`。本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针
`t55_probe.c`～`t55_probe4.c` 实测，把七个同步 opcode 按 Linux SQE 字段布局与判序补真实现
（复用本层既有 `lx_openat2`/`lx_madvise`/`lx_renameat`/`lx_unlinkat`/`lx_mkdirat`/`lx_symlinkat`/`lx_linkat`
语义与 VFS 门面/ino 钩子），并接入 `lx_uring_op_supported()`。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426)`）：

| 用例 | WSL 6.18 实测 | 本层现状（T54） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`MADVISE=25`/`OPENAT2=28`/`RENAMEAT=35`/`UNLINKAT=36`/`MKDIRAT=37`/`SYMLINKAT=38`/`LINKAT=39` | 头文件与内核一致 | `-EINVAL` | **做成真实现** |
| `MADVISE` 字段：`addr@16`、`len` 取 `off@8` 非零否则回退 `len@24`、`advice@28`、`fd` 忽略 | 合法地址+advice 回 0；两种长度来源均 0；`fd=999` 仍 0 | `-EINVAL` | **做成真实现（复用 `lx_madvise` 核心）** |
| `MADVISE` 非页对齐地址 | `-EINVAL`(22) | — | **同 errno** |
| `MADVISE` 未知 advice(6/99) | `-EINVAL`(22) | — | **同 errno** |
| `MADVISE` `buf_index=1` | `-EINVAL`(22) | — | **做成校验** |
| `MADVISE` `IOSQE_FIXED_FILE` | 0（非文件 opcode 忽略） | — | **同（不拒绝）** |
| `OPENAT2` 字段：`fd`=dfd、`addr`=路径、`off@8(addr2)`=`open_how*`、`len`=`sizeof(open_how)`、`open_flags@28` 忽略 | 合法 `open_how` 回新 fd | `-EINVAL` | **做成真实现（复用 `lx_openat2` 核心）** |
| `OPENAT2` `len<24`（含 0） | `-EINVAL`(22) | — | **同 errno（先于路径拷贝）** |
| `OPENAT2` `addr2=NULL` | `-EFAULT`(14) | — | **同 errno** |
| `OPENAT2` 未知 resolve 位 `0x80000000` | `-EINVAL`(22) | — | **同 errno** |
| `OPENAT2` 相对路径 + 坏 dfd | `-EBADF`(9) | — | **同 errno** |
| `OPENAT2` `addr=NULL`（路径空指针） | `-EFAULT`(14) | — | **同 errno** |
| `OPENAT2` 不存在路径 | `-ENOENT`(2) | — | **同 errno** |
| `OPENAT2` `IOSQE_FIXED_FILE` | `-EBADF`(9) | — | **做成校验** |
| `OPENAT2` `buf_index=1` | `-EINVAL`(22) | — | **做成校验** |
| `RENAMEAT` 字段：`fd`=olddfd、`addr`=oldpath、`len`=newdfd、`off@8(addr2)`=newpath、`rename_flags@28` | 合法旧新路径回 0 且真改名 | `-EINVAL` | **做成真实现** |
| `RENAMEAT` `oldpath/newpath=NULL` | `-EFAULT`(14) | — | **同 errno** |
| `RENAMEAT` 空 old/new 路径 | `-ENOENT`(2)（先于 flags 校验） | — | **同判序** |
| `RENAMEAT` 未知/非零 `rename_flags`（如 `0x80000000`/NOREPLACE） | 未知位 `-EINVAL`；NOREPLACE 生效 | `-EINVAL` | **本层只支持 flags=0（同本层 `renameat2` 口径），非零一律 `-EINVAL`** |
| `RENAMEAT` 相对路径 + 坏 olddfd/newdfd | `-EBADF`(9) | — | **同 errno** |
| `RENAMEAT` 绝对路径 + 坏 dfd | 忽略 dfd | — | **同现有 `lx_dirfd_check` 口径** |
| `RENAMEAT` `IOSQE_FIXED_FILE` | `-EBADF`(9)；`fixed+buf_index` 先 `-EINVAL` | — | **做成校验（buf_index 先判）** |
| `UNLINKAT` 字段：`fd`=dfd、`addr`=path、`unlink_flags@28` | flags=0 删文件、`AT_REMOVEDIR` 删目录均 0 | `-EINVAL` | **做成真实现** |
| `UNLINKAT` 未知 flags `0x80000000` | `-EINVAL`(22)（先于路径拷贝/空指针） | — | **同判序（本层 `unlinkat` 共用核心一并收紧未知位 `-EINVAL`）** |
| `UNLINKAT` 相对路径 + 坏 dfd | `-EBADF`(9) | — | **同 errno** |
| `UNLINKAT` `addr=NULL` / 空路径 / 不存在 | `-EFAULT`/`-ENOENT`/`-ENOENT` | — | **同 errno** |
| `UNLINKAT` `IOSQE_FIXED_FILE` / `buf_index=1` | `-EBADF` / `-EINVAL`（fixed+buf_index 先 `-EINVAL`） | — | **做成校验** |
| `MKDIRAT` 字段：`fd`=dfd、`addr`=path、`len`=mode | 合法路径+mode 回 0（mode0 也 0）；已存在 `-EEXIST`(17) | `-EINVAL` | **做成真实现（mode 本层忽略，同 `mkdirat`）** |
| `MKDIRAT` `addr=NULL` / 空路径 / 无父目录 | `-EFAULT`(14) / `-ENOENT`(2) / `-ENOENT`(2) | — | **同 errno** |
| `MKDIRAT` 相对路径 + 坏 dfd | `-EBADF`(9)（路径拷贝先于 dfd） | — | **同判序** |
| `MKDIRAT` `IOSQE_FIXED_FILE` / `buf_index=1` | `-EBADF` / `-EINVAL`（fixed+nullpath 先 `-EBADF`） | — | **做成校验** |
| `SYMLINKAT` 字段：`fd`=newdfd、`addr`=target、`off@8(addr2)`=linkpath | 合法参数回 0（建符号链接） | `-EINVAL` | **做成真实现（VFS 无 symlink：已存在 `-EEXIST` 否则 `-EROFS`，同 `symlinkat`）** |
| `SYMLINKAT` target=NULL / 空 target | `-EFAULT`(14) / `-ENOENT`(2)（先于 linkpath） | — | **同判序** |
| `SYMLINKAT` linkpath=NULL / 空 linkpath | `-EFAULT`(14) / `-ENOENT`(2) | — | **同 errno** |
| `SYMLINKAT` 相对 linkpath + 坏 newdfd | `-EBADF`(9) | — | **同 errno** |
| `SYMLINKAT` `IOSQE_FIXED_FILE` | `-EBADF`(9)（先于 target 拷贝） | — | **做成校验** |
| `LINKAT` 字段：`fd`=olddfd、`addr`=oldpath、`len`=newdfd、`off@8(addr2)`=newpath、`hardlink_flags@28` | 合法参数回 0；`AT_SYMLINK_FOLLOW` 接受；已有目标 `-EEXIST`(17) | `-EINVAL` | **做成真实现（VFS 无硬链接：已存在 `-EEXIST` 否则 `-EROFS`，同 `linkat`）** |
| `LINKAT` old/new 路径 NULL / 空 | `-EFAULT`(14) / `-ENOENT`(2)（两串拷贝先于 flags） | — | **同判序** |
| `LINKAT` 未知 `hardlink_flags`（如 1/0x80000000） | `-EINVAL`(22) | — | **同（只认 0 与 `AT_SYMLINK_FOLLOW`）** |
| `LINKAT` 相对 oldpath + 坏 olddfd | `-EBADF`(9) | — | **同 errno（共用核心补 olddirfd 校验）** |
| `LINKAT` 相对 newpath + 坏 newdfd | `-EBADF`(9)；绝对 newpath 忽略 newdfd | — | **同现有 `lx_dirfd_check` 口径** |
| `LINKAT` `IOSQE_FIXED_FILE` | `-EBADF`(9)（先于 oldpath 拷贝） | — | **做成校验** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `MADVISE(25)`/`OPENAT2(28)`/`RENAMEAT(35)`/`UNLINKAT(36)`/`MKDIRAT(37)`/`SYMLINKAT(38)`/`LINKAT(39)`
   七个同步 opcode；其余 SQE opcode（`POLL_ADD`/`TIMEOUT`/`SENDMSG`/`SPLICE` 等）仍 `res=-EINVAL`，
   `lx_uring_op_supported` 只多标这七位（既有 13 位仍为 1）。
2. `OPENAT2` 复用既有 `lx_openat2` 核心：`open_how` 先于路径判序（空指针 `-EFAULT`、`len<24` `-EINVAL`、
   尾部扩展非 0 `-E2BIG`、未知 flags/resolve `-EINVAL`、`BENEATH|IN_ROOT` 互斥 `-EINVAL`），
   再拷路径并走 T43 的 `RESOLVE_*` 边界解析与 `lx_open_core`；忽略 `sqe->open_flags`，
   `file_index`/注册目录槽不做，只读卷写/创建仍 `-EROFS`。
3. `MADVISE` 复用既有 `lx_madvise` 核心：只校验 `addr` 4K 对齐（`-EINVAL`）与 advice 白名单
   （`<=15` 或 `18..21`，其余 `-EINVAL`），**不校验也不使用 len、地址 0 回 0（Linux 回 `-ENOMEM`）、
   不真正丢页**（本层无页表/swap，与既有 `madvise(2)` 同为无操作真答复）；`fd` 忽略，`IOSQE_FIXED_FILE`
   被接受且忽略（同 WSL 非文件 opcode 行为），`buf_index!=0` `-EINVAL`。
4. `RENAMEAT`/`UNLINKAT`/`MKDIRAT` 复用既有 VFS 门面与 inotify 事件钩子（成功返回点发 `IN_MOVED_FROM|TO`、
   `IN_DELETE[|ISDIR]|IN_DELETE_SELF|IN_IGNORED`、`IN_CREATE|IN_ISDIR`），与对应 syscall 语义一致；
   `RENAMEAT` 的 `rename_flags` 非 0 一律 `-EINVAL`（`RENAME_NOREPLACE|EXCHANGE|WHITEOUT` 本层 VFS 不支持，
   与本层 `renameat2` 只认 flags=0 同口径）；`MKDIRAT` 的 `mode` 不生效（VFS 固定 0755，同 `mkdirat`）。
   `UNLINKAT` 未知 `unlink_flags` 位（`~AT_REMOVEDIR`）本批收紧为 `-EINVAL`（WSL 对齐；syscall `unlinkat`
   共用核心一并生效，既有用例无相反断言）。
5. `SYMLINKAT`/`LINKAT` 复用 `lx_create_ro`/`lx_linkat` 语义：本层 VFS 无 symlink/硬链接/设备节点，**不建对象**；
   校验读串/空串/合法 flags/dirfd 后，目标已存在 `-EEXIST` 先于只读卷 `-EROFS`。`LINKAT` 只认
   `flags∈{0, AT_SYMLINK_FOLLOW}`，`AT_SYMLINK_FOLLOW` 接受但无 symlink 可跟随；本批共用核心补上
   olddirfd/dirfd 解析（相对 oldpath + 坏 olddfd 回 `-EBADF`，与 WSL 一致），但仍**不检查 oldpath 是否存在**
   （Linux 缺旧路径 `-ENOENT`，本层如实落在 `-EEXIST`/`-EROFS` 二选一，这是既有 `linkat` 边界）。
6. `buf_index!=0` 对七个 opcode 一律 `-EINVAL`（且先于 fixed 判定，同 WSL `fixed+buf_index` 读数为 `-EINVAL`）；
   `IOSQE_FIXED_FILE`：除 `MADVISE` 接受并忽略外，其余六个 opcode 一律 `-EBADF`；未知 SQE flags 仍由
   T52/T53 顶层检查 `-EINVAL`。
7. 仍同步内联完成、无原生异步工作队列；不新增系统调用号、不改号表、不触碰 17 个用户 WIP 文件；
   本批按用户指示不跑全量 `ci_gate`/`coverage_gate`（留长期目标收尾统一跑）。
8. 错误判序以 WSL 6.18 探针为准，`openclose.c`/`advise.c` 只用于核对字段位置（`fs.c` 未取到，fs 族
   opcode 全靠 `t55_probe.c`～`t55_probe4.c` 差分实测）；旧 T54 E 段断言 `probe op25(MADVISE)=0`
   按本批升级订正为 1。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t55` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. `MADVISE`：合法页对齐地址 + advice=0/DONTNEED 回 0 且 CQE.user_data 回显；`off=4096,len=0` 与
   `off=0,len=4096` 两种长度来源均回 0；`addr=0` 回 0（本层 `lx_madvise` 口径）；非页对齐地址 `-EINVAL`；
   advice=16/99 `-EINVAL`（16 在本层白名单外）；`fd=999` 仍 0（忽略 fd）；`IOSQE_FIXED_FILE` 合法参数回 0；
   `buf_index=1` `-EINVAL`（即使 addr/advice 非法也先 `-EINVAL`）。
2. `OPENAT2`：合法相对路径 + `open_how{flags=O_RDONLY,resolve=0}` 成功回 fd(≥3)、`g_stat_path` 为解析后绝对路径；
   `RESOLVE_NO_SYMLINKS` 打开成功；`how.flags` 生效（`sqe->open_flags` 不参与）；`len=8/0` `-EINVAL`；
   `addr2=NULL` `-EFAULT`；未知 resolve 位 `-EINVAL`；`addr=NULL` `-EFAULT`；不存在路径 `-ENOENT`；
   相对路径+坏 dfd `-EBADF`；`IOSQE_FIXED_FILE` `-EBADF`；`buf_index=1` `-EINVAL`。
3. `RENAMEAT`：`fd=AT_FDCWD,addr=old,len=AT_FDCWD,off(addr2)=new,flags@28=0` 回 0 且 `g_vfs_last=='r'`、
   `g_vfs_path==old`、`g_vfs_path2==new`；非零 `rename_flags`（1 / `0x80000000`）`-EINVAL`；
   `VFS 返回 -EROFS` 时结果 `-EROFS`；`oldpath/newpath=NULL` `-EFAULT`；空 old/new 路径 `-ENOENT`
   （空串优先于非零 flags）；相对路径 + 坏 olddfd / build newdfd `-EBADF`；`IOSQE_FIXED_FILE` `-EBADF`；
   `buf_index=1` `-EINVAL`；`fixed+buf_index` 先 `-EINVAL`。
4. `UNLINKAT`：flags=0 走 `app_unlink` 回 0（`g_vfs_last=='u'`）、`AT_REMOVEDIR` 走 `app_rmdir` 回 0
   （`g_vfs_last=='d'`）；未知 flags `0x80000000` `-EINVAL`（含 `addr=NULL` 时仍先 `-EINVAL`）；
   `addr=NULL` `-EFAULT`；空路径/不存在 `-ENOENT`；相对路径 + 坏 dfd `-EBADF`；
   `IOSQE_FIXED_FILE` `-EBADF`；`buf_index=1` `-EINVAL`；`fixed+buf_index` 先 `-EINVAL`。
5. `MKDIRAT`：`fd=AT_FDCWD,addr=path,len=0755` 回 0 且 `g_vfs_last=='m'`、`g_vfs_path` 为解析后路径；
   VFS `-EROFS` 时 `-EROFS`；`addr=NULL` `-EFAULT`；空路径 `-ENOENT`；不存在父路径 `-ENOENT`；
   相对路径+坏 dfd `-EBADF`；`IOSQE_FIXED_FILE` `-EBADF`（先于路径拷贝）；`buf_index=1` `-EINVAL`。
6. `SYMLINKAT`：`fd=newdfd,addr=target,off(addr2)=linkpath`；目标不存在（`g_stat_rc=-1`）→ `-EROFS`；
   目标已存在（`g_stat_rc=0`）→ `-EEXIST`；target=NULL `-EFAULT`；空 target `-ENOENT`；linkpath=NULL `-EFAULT`；
   空 linkpath `-ENOENT`；相对 linkpath+坏 newdfd `-EBADF`；`IOSQE_FIXED_FILE` `-EBADF`；
   `buf_index=1` `-EINVAL`。
7. `LINKAT`：`fd=olddfd,addr=oldpath,len=newdfd,off(addr2)=newpath,flags@28`；新名不存在→ `-EROFS`；
   已存在→ `-EEXIST`；`flags=AT_SYMLINK_FOLLOW` 接受（仍 `-EROFS`/`-EEXIST`）；`flags=1`/`0x80000000`
   `-EINVAL`；oldpath/newpath=NULL `-EFAULT`；空 old/new `-ENOENT`；相对 oldpath+坏 olddfd `-EBADF`；
   相对 newpath+坏 newdfd `-EBADF`；`IOSQE_FIXED_FILE` `-EBADF`；`buf_index=1` `-EINVAL`。
8. `lx_uring_op_supported`：`REGISTER_PROBE` 对 op 25/28/35/36/37/38/39 标 1，既有 13 个 opcode
   （0/1/2/3/4/5/17/18/19/21/22/23/24）仍为 1；仍不支持位（POLL_ADD=6、TIMEOUT=11、FSYNC 之外未实现如 20）
   为 0；旧 T54 断言 op25=0 订正为 1。
9. 既有 T19/T52/T53/T54 全部用例保持全绿（四 opcode 不再走 `-EINVAL` 默认分支）。
10. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；
    `linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
11. 不得把 `OPENAT2` 的 `open_how*` 错读成 `sqe->addr` 或 `open_flags@28`（否则 `how.flags=O_RDONLY +
    sqe->open_flags=O_WRONLY` 差分与 `addr2=NULL` → `-EFAULT` 必红）；不得忽略 `len`（`len=8` 必 `-EINVAL`）。
12. 不得把 `RENAMEAT` 的 newpath 错读成 `addr` 或 `len`（差分：`oldpath` 放 `addr`、`newpath` 放 `off(addr2)`、
    `newdfd` 放 `len`，若读错必不能写出 `g_vfs_path/g_vfs_path2` 的预期值或报 `-EFAULT`）。
13. `UNLINKAT`/`LINKAT` 的 `flags@28` 必须真读并校验（非零非法 flags 必须 `-EINVAL`，不得静默当 0 删除/建链）；
    `UNLINKAT` 未知 flags 必须先于路径拷贝（`badflag+nullpath` 必须 `-EINVAL` 而非 `-EFAULT`）。
14. `IOSQE_FIXED_FILE`：六个路径/文件 opcode 必须 `-EBADF`，不得静默走普通路径；`MADVISE` 必须接受
    fixed（不得错返 `-EBADF`）；`buf_index!=0` 必须 `-EINVAL`，且先于 fixed（`fixed+buf_index` 必须是 `-EINVAL`）。
15. `SYMLINKAT`/`LINKAT` 不得为了「成功」伪造 symlink/硬链接对象或改 `g_stat_path` 冒充创建；
    必须按既有口径走 `-EEXIST`/`-EROFS`。不得把未实现的 opcode 标进 `lx_uring_op_supported` 凑 probe 数；
    不得改号表/碰 17 个 WIP 文件。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：T55 实现（7 opcode + 复用核心 helper + op_supported）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t55` 用例、main 接线、旧 T54 E 断言订正。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。

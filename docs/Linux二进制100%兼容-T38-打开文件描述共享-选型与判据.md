# T38：打开文件描述（OFD）共享——dup/dup3/F_DUPFD/fork/pidfd_getfd 共享偏移与状态标志（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

本层的 fd 槽把 `off`/`fl`/`owner` 各存一份，`dup` 只复制槽、`fork` 只照抄槽：
两个描述符各自推进文件偏移、`F_SETFL`/`F_SETOWN` 只在同一进程内按对象邻扫同步，
`fork` 后父子互不可见，且 `docs/已知限制.md` 第 60 行明确记着这条取舍。本批在
`arkrtos_linux_abi.c` 引入真正的**打开文件描述表** `s_ofd[LX_OFD_MAX]`（引用计数 +
单调 ofd 号），把 fd 的 `off`/`fl`/`owner` 移进 OFD 条目，`dup`/`dup3`/`F_DUPFD`/
`F_DUPFD_CLOEXEC`/`fork` 继承/`pidfd_getfd`/`SCM_RIGHTS` 快照都按引用共享同一 OFD，
`close` 最后一个引用才回收；`FD_CLOEXEC`/`cloexec` 仍按每个 fd 独立。不改号表、
不动 VFS、不动用户 WIP 文件。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

| 候选 | 现状 | 本批判定 | 理由 |
|------|------|---------|------|
| `dup`/`dup2`/`dup3`/`F_DUPFD`/`F_DUPFD_CLOEXEC` 的共享状态 | 只复制槽，`off`/`fl`/`owner` 各走各的 | **改（真 OFD 表共享）** | Linux 两个描述符共享一份 `struct file`：偏移一个游标、`F_SETFL`/`F_SETOWN` 立即互相可见 |
| `fork` 子进程继承的 fd | 槽逐项照抄，`off`/`fl`/`owner` 是两份拷贝 | **改（共享 OFD，引用计数 +1）** | Linux 父子共享打开文件描述；子 `lseek`/`F_SETFL` 父可见，一方 close 不影响另一方 |
| `F_SETFL`(O_APPEND/O_NONBLOCK/O_ASYNC) 与 `F_SETOWN` | 仅 SIGIO 档在同一进程内对管道/同 net socket 邻扫同步 | **改（直接写 OFD）** | 不再依赖邻扫；非 SIGIO 档、fork 后、文件/目录 fd 全部即时共享 |
| socket 的 `sflags` 镜像 | `F_SETFL` 时邻扫同 net 句柄同步 | **不动（保留邻扫）** | `sflags` 是 socket 层读的镜像，仍按本进程 fd 槽同步；socket 不跨 fork 继承的旧边界不变 |
| `pidfd_getfd` 取到的 fd | `lx_fd_clone_fromp` 复制槽 | **改（共享同一 OFD，ref+1）** | 取到的是同一打开文件描述的副本 |
| `SCM_RIGHTS` 快照 | 快照持有对象引用，装出 fd 时克隆槽 | **改（快照额外持 OFD 引用）** | 发端 close 后 OFD 不消失，接收端拿到同一 OFD |
| `FD_CLOEXEC`（`F_SETFD`/`F_SETFD` 位/`O_CLOEXEC`） | 每 fd 独立 | **不动（仍按 fd 独立）** | Linux 的 `FD_CLOEXEC` 是描述符标志，不是文件状态标志 |
| `flock` 锁身份 / `kcmp` 的 ofd 号 | 用 `fd.ofd` 单调号 | **不动语义（号由 OFD 条目持有）** | 同一 OFD 的副本仍相等；不同 open 仍不等；`flock` 最后引用关闭才放锁 |
| `pread`/`pwrite`、`sendfile` 显式偏移 | 不动共享偏移 | **不动（回归断言）** | 显式偏移不推进 OFD 的 `off` |
| 记录锁（POSIX fcntl 锁） | 按进程槽 + 路径 | **不动** | 与 OFD 无关；`docs/已知限制.md` 仍记其按进程语义 |
| 其它号 | T37 等已冻结 | **不动** | 不同批 |

### 1.2 诚实边界

1. **OFD 池是固定大小**：`LX_OFD_MAX = 64u`（覆盖最大活 fd 槽 7×8=56 再加少量在途
   快照）。池满时 open/pipe/socketpair/对象 fd 安装如实回 `-ENFILE`（与 fd 表满同一
   口径），不静默复用、不假装成功。极端情形下大量 `SCM_RIGHTS` 快照积压会占住 OFD。
2. **socket 与对象类 fd 不跨 fork 继承的旧边界不变**：子进程这些槽被清空（不引用
   OFD、不占 OFD 引用）；本批只让**继承下来的** FILE/DIR/pipe/console 与父共享 OFD。
3. **`O_PATH` 不存在**：本层无 `O_PATH`，不涉及它特有的偏移/标志语义。
4. **`sflags` 仍是本进程 fd 槽上的 socket 镜像**：`F_SETFL` 改 OFD 后照旧按同 net
   句柄在本进程扫一遍写回各副本的 `sflags`；跨 fork 的 socket 本来就不继承，无差。
5. **记录锁不按 OFD**：POSIX 记录锁仍是本层既有的「进程槽 + 路径」记账，关闭任意
   一个该文件 fd 即释放该进程的记录锁；本批不改它的语义。
6. **`execve` 只关 `FD_CLOEXEC` 槽**：带 `FD_CLOEXEC` 的 fd 退槽时释放它那一份 OFD
   引用；不带 CLOEXEC 的 fd 与 exec 前共享同一 OFD（Linux 同义：exec 不换 `struct file`）。
7. **console 0/1/2 本体没有 fd 槽**：标准流别名（dup/dup3 到 0..2 占的真槽）有自己的
   OFD；`dup2(fd, 1)` 产生的别名与源 fd 共享同一 OFD。
8. **`ofd` 号仍单调递增（uint16）**，放在 OFD 条目里；fd 槽保留该号用于 `flock` 与
   `kcmp` 的身份比较。回绕边界沿用既有 16 位取舍（6 万次 open 内不撞活 OFD）。
9. **`S_OFF` 类偏移仍是 32 位**：`off` 沿用既有 `uint32`，不改大文件支持范围。
10. **不声称与 Linux 的 `struct file` 逐字段等价**：只共享本层可见的三项
    （偏移 `off`、文件状态标志 `fl`、`O_ASYNC` 主人 `owner`）；其余（路径、`size`、
    socket 句柄等）仍按 fd 槽存。

### 1.3 起批时的代码位置（便于复核）

- `kernelsrc/src/arkrtos_linux_abi.c`（CRLF-pure）：
  - 新增 `LX_OFD_MAX`(64) 与 `lx_ofd_t { used, refs, id, fl, off, owner }`、`s_ofd[]`、
    `s_ofd_seq`、`lx_ofd_next()`、`lx_ofd_alloc()`、`lx_ofd_f()`、`lx_ofd_ref_by_idx()`、
    `lx_ofd_unref_by_idx()`；`lx_fd_t` 增 `uint8 ofdi`，删 `fl`/`off`/`owner` 三字段
    （让编译器在各档抓出遗漏引用）。
  - 各创建点（console_fill/pipe2/socketpair/open_core/lx_sock_fill/lx_fd_install）
    调 `lx_ofd_alloc` 绑定 `ofdi` 与 `ofd`；失败回 `-ENFILE`。
  - `lx_fd_clone_fromp` 复制 `ofdi`/`ofd` 并 `lx_ofd_ref_by_idx`；`lx_scm_ref_inc` /
    `lx_scm_ref_dec` 增/减 OFD 引用；`lx_proc_fork_child` 对继承槽加 OFD 引用、
    被清空的 socket/对象槽清 `ofdi`/`ofd` 不引用。
  - `lx_fd_release`/`lx_proc_zero` 退槽时 `lx_ofd_unref_by_idx`；`arkrtos_linux_abi_reset`
    清空 `s_ofd[]`；`lx_flock_ofd_closed` 改为按 OFD 引用判最后一份。
  - `lx_fd_set_fl`/`lx_fd_owner_cmd` 直接写 OFD；`lx_fd_sync_peer` 仅在 SIGIO 档保留
    （管道不再需要，socket `sflags` 邻扫保留）。
- `kernelsrc/tests/test_linux_abi_host.c`（CRLF-pure）：新增 `t_t38()`（按档守卫）。
- 判据文档：本文 + `docs/README.md`/`docs/README.en.md`（LF-only）索引 +
  `docs/Linux二进制100%兼容-口径与路线图.md` §3/§3.1/§3.2/§4/§7 回填 +
  `docs/已知限制.md` 第 60 行去掉旧取舍表述。

## 2. 判据（起批前冻结，逐条机械可判）

### 2.1 正向判据

1. **宿主用例全绿**：`t_t38()` 全部断言通过；旧断言原样通过；default/socket/64/fork
   四档 checks 只增不减、0 failed；SELECT+FILEMAP 组合档 `-Wall -Wextra` 零告警、0 failed。
2. **文件 fd 的 dup 共享偏移**：打开/创建文件写入内容后 `lseek`/读推进偏移，`dup`
   副本从共享位置继续读；任一副本 `lseek` 后另一副本 `read` 位置随之改变。
3. **dup3 / F_DUPFD / F_DUPFD_CLOEXEC 与标准流别名同样共享**：`dup3(fd, 7, 0)`、
   `fcntl(fd, F_DUPFD, ...)`/`F_DUPFD_CLOEXEC` 的副本与源共享偏移；`dup2(fd, 1)`
   （别名槽）与源共享偏移，写后源 `lseek`/读位置一致。
4. **`F_SETFL` 经 OFD 共享**：对 dup 任一副本 `F_SETFL` 置/清 `O_NONBLOCK`、`O_APPEND`，
   另一副本 `F_GETFL` 立即可见（default/socket 档均成立，不依赖 SIGIO）；`O_APPEND`
   写入在共享 OFD 上仍追加到文件尾。
5. **`FD_CLOEXEC` 仍按 fd 独立**：dup 副本默认不带 `FD_CLOEXEC`；对源设 `F_SETFD
   FD_CLOEXEC` 后副本 `F_GETFD` 不带该位，且副本设/清不影响源。
6. **目录 fd 的 `getdents64` 游标经 dup 共享**：同一目录 fd dup 后，副本接续源推进
   到的目录位置读下一条；`lseek(dirfd, 0, SEEK_SET)` 后两副本都从第一条重新读。
7. **memfd dup 共享读偏移**：写入 memfd 后 dup，读推进后副本续读；另一副本 `lseek`
   改变共享偏移。
8. **FORK 档父子共享继承的 FILE fd**：子进程 `lseek`/`read` 推进后父进程读续接共享
   偏移；子 `F_SETFL` 置 `O_NONBLOCK`/`O_APPEND` 后父 `F_GETFL` 可见；一方 close 后
   另一方仍可继续读写，OFD 不被提前回收。
9. **`pidfd_getfd` 共享同一 OFD**：取到另一个进程的文件 fd 副本后，双方 `read`/`lseek`
   共享偏移、`F_SETFL` 共享；`kcmp(pid1, pid2, KCMP_FILE, ...)` 对源与取到的副本判等。
10. **独立 open 的 OFD 不同**：两次 `open` 同一文件，偏移独立、`kcmp` 不等、`flock`
    一把冲突仍拒绝；dup 副本的 `flock` 共用一把锁，先关一个副本锁仍在，最后副本
    关闭后别的 open 可拿到（保留既有 flock 断言并加 dup+fork 共享下的最后引用语义）。
11. **`pread64` 不动共享偏移**：共享 OFD 上 `pread64` 读到指定位置内容后，另一副本
    `read` 仍从原共享偏移继续。
12. **`O_APPEND` 位共享可见**：以 `O_APPEND` 打开（或 `F_SETFL` 设置），dup 副本
    `F_GETFL` 可见 `O_APPEND`，经副本 `write` 仍追加到文件尾（共享偏移落到尾部）。
13. **OFD 回收与复用**：反复 open/dup/close 100 次不泄漏 OFD（每次都应成功，不因池
    耗尽回 `-ENFILE`）；`arkrtos_linux_abi_reset()` 后 OFD 表清零（重新 open 可用）。
14. **旧语义不回归**：普通单 fd 文件读写/lseek/getdents/memfd/pread/pwrite/splice/
    sendfile、socket 的 `F_SETFL` 同步、管道阻塞/非阻塞、T37 之前全部宿主断言原样通过。
15. **子门禁（每批快速验证）**：四档宿主构建/用例全绿、SELECT+FILEMAP 组合档 0 failed
    与零告警、`linux_abi_gate` 14 passed、`warn_gate` 零告警、`icount_stack_gate`
    10 passed；全量 `ci_gate` 与覆盖率门禁按用户指示留长期目标收尾统一跑并回填。

### 2.2 反假绿（坏样本必须被判红）

1. 只做 dup 时深拷贝 `off` 不同步：判据 2/3/8 副本从旧位置读，红。
2. `fl` 仍按 fd 槽存（即使 dup 时复制值）：判据 4 副本 `F_GETFL` 看不到另一副本
   `F_SETFL` 的改动，红。
3. fork 子进程照抄槽但不加 OFD 引用/不共享：判据 8 父子偏移不互见或子 close 后父
   的 OFD 被回收，红。
4. close 一个副本就回收 OFD（不以引用计数判最后一份）：另一副本读偏移归零/`F_GETFL`
   变 0，判据 2/8/13 红。
5. close 一个 dup 副本就释放 `flock`：判据 10 另一方持有锁时被抢，红。
6. `pidfd_getfd` 新建 OFD 而不是克隆共享：判据 9 偏移不共享、`kcmp` 不等，红。
7. `reset` 不清 `s_ofd[]`：判据 13 反复 open 后池耗尽 `-ENFILE`，红。
8. `F_SETFD` 误写进共享 OFD：判据 5 副本 `F_GETFD` 跟着变，红。
9. `pread` 误推进共享偏移：判据 11 另一副本读位置变了，红。
10. 目录游标仍在 fd 槽/各自独立：判据 6 副本从头重读，红。
11. `SCM_RIGHTS` 快照不持 OFD 引用或接收端新建 OFD：发端 close 后接收端读到空/
    偏移不共享（在 socket 档用例中验证），红。
12. 池满静默复用已有 OFD：判据 4/8 不同 OFD 互相串状态（用两个独立 open 的
    `F_SETFL` 互不可见断言抓出），红。

# T41：fcntl 文件租约——F_SETLEASE / F_GETLEASE（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

`lx_fcntl` 目前只认 fd 标志、记录锁（含 T39 OFD 锁）、seal 与 T40 异步通知扩展，
`F_SETLEASE(1024)` / `F_GETLEASE(1025)` 落 default 分支回 `-EINVAL`（Linux 对这两条
真支持，普通文件上会成功或回 `-EAGAIN`，不该回 `-EINVAL`）。本批把两条做成
**受限真实现**：新增 8 格租约表 `s_lease[]`（`used/type/owner/path`，一个路径至多
一条租约，owner 是任务号），`F_SETLEASE` 按 `LX_RDLCK/LX_WRLCK/LX_UNLCK` 登记、升级、
降级、解锁并校验本层可见的打开冲突，`F_GETLEASE` 回读当前任务在该路径上的租约类型
（无则 `F_UNLCK`）；租约被打开 / 截断（`truncate` / `ftruncate`）冲突时**立即打破**并向
租约持有人投递 `SIGIO(29)`（`si_code = SI_KERNEL(128)`，与真机探测一致）。不改号表、
不动既有记录锁 / flock / T40 语义、不动用户 WIP 文件。

选型前已在 WSL2 Ubuntu 24.04 原生 ext4 上用小程序实测过 Linux 6.x 行为：
`O_RDONLY` fd 上 `F_SETLEASE(F_RDLCK)` / `F_WRLCK` 均回 0；`F_GETLEASE` 依次回
`1(W_RDLCK)` / `2(F_UNLCK)`；`F_UNLCK` 成功后 `F_GETLEASE` 回 2，无租约时再
`F_UNLCK` 回 `-EAGAIN`；`F_WRLCK` 在已有另一个 fd（哪怕只读）打开时回 `-EAGAIN`，
`F_RDLCK` 在已有写打开时回 `-EAGAIN`、只读多开允许；别的进程持租约时本进程
`F_SETLEASE(WRLCK)` 与 `F_UNLCK` 均回 `-EAGAIN`、`F_GETLEASE` 回 2；管道
`F_SETLEASE` 回 `-EINVAL`、`F_GETLEASE` 回 2；坏 fd 两条都回 `-EBADF`；租约被
别的 open 冲突时发出 `SIGIO`（`si_code=128`）并在租约释放前阻塞 open（本层不做阻塞，
见 §1.2 边界 1）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

| 候选 | 现状 | 本批判定 | 理由 |
|------|------|---------|------|
| `F_SETLEASE(1024)` | `lx_fcntl` default → `-EINVAL` | **改（真实现）** | Linux asm-generic 标准命令，普通文件上是常规 IPC；按 `arg` 白名单、对象类型、其他所有者租约、打开冲突逐层判定 |
| `F_GETLEASE(1025)` | default → `-EINVAL` | **改（真实现）** | 与 `F_SETLEASE` 成对；普通文件回当前任务持有类型，否则 / 非普通文件回 `F_UNLCK(2)`；坏 fd 仍 `-EBADF`（`lx_fcntl` 入口先判） |
| 租约表 | 不存在 | **新增 `s_lease[LX_LEASE_MAX=8]`** | 每格 `{used, type, owner(task_id), path[LX_PATH_MAX]}`；**一个路径至多一条租约**（与 Linux 一个 inode 一份 lease 的常用形态一致），满表 `-ENOLCK`，不淘汰他人租约 |
| 打开冲突点 | `lx_open_core` 无租约检查 | **改（打破 + 通知）** | 在所有前置拒绝（不存在 `-ENOENT`、目录写开 `-EISDIR`、文件写开 `-EROFS`、landlock 拒绝）之后、真正分配 fd 之前：写租约与任意 open 冲突；读租约只与写打开（`wr != 0`，本层仅 FILEMAP 档 O_RDWR）冲突。冲突 = 删租约 + 通知持有人，open 继续成功 |
| 截断冲突点 | `lx_truncate` / `lx_ftruncate` 无租约检查 | **改（打破 + 通知）** | 写访问语义：`truncate` 在路径判空之后、VFS 调用之前打破；`ftruncate` 在对象类 / 只读 fd 前置检查（`-EINVAL`）之后、VFS 调用之前打破（与真机「O_RDONLY fd ftruncate 先回 EINVAL、不触发 break」一致） |
| 关闭释放 | `lx_fd_release` 无租约 | **改（释放同 owner 同路径）** | 在清 path 之前（紧邻既有 `lx_rslk_release_path`）：释放本槽所属任务在该路径上的租约（真机 lease 随 close 失效） |
| 进程槽重置 / reset | 无 | **改（清表）** | `lx_proc_zero` 调 `lx_lease_release_slot(slot)`（FORK 档按任务→槽映射清该任务的租约，非 FORK 档清全部）；`arkrtos_linux_abi_reset` 兜底清空 `s_lease[]` |
| T40 异步通知 / 记录锁 / flock | 已实现 | **不动** | 不改既有语义；T40 文档中「不改动不在本批的 F_SETLEASE/F_GETLEASE」边界由本批更新 |
| unlink / rename / 其他写路径 | 存在 | **本批不接**（**T91 订正**：`unlink`/`rename` 已接 break） | 本层 unlink/rename 未接 break，如实写为边界；不做 lease-break-time 阻塞等待。**T91 订正**：`lx_unlinkat_core`/`lx_renameat_core` 与 ARM 入口 `lx_arm_unlink`/`lx_arm_rmdir`/`lx_arm_rename` 在 VFS 调用前对路径调 `lx_lease_break_path(..., 1u)`（`rename` 对 old/new 各一次；前置参数校验失败不 break）；`open(O_TRUNC)` 等其余写路径仍不接（见 [T91 判据](Linux二进制100%兼容-T91-§3.2剩余语义欠账收口IV-选型与判据.md) §1.2） |

### 1.2 诚实边界

1. **不阻塞等待**：Linux 在冲突 open/truncate 时会先向持有人发 SIGIO 并最多等
   `lease-break-time` 秒（持有人释放或到期）再继续；本层**立即**删租约 + 发信号让
   open/truncate 继续成功，没有阻塞窗口，也没有超时强拆。这是单任务协作式宿主下
   能真验的部分；`open` 永远不会因租约回 `-EAGAIN`/`-EINTR`。
2. **租约按「路径 + 任务号」记账，不是 inode/OFD**：本层文件身份就是规范路径，
   硬链接/绑定挂载分不出；同一路径全局至多一条租约，其他任务（或同任务）持租约时
   `F_SETLEASE(RDLCK/WRLCK/UNLCK)` 一律 `-EAGAIN`、`F_GETLEASE` 回 `F_UNLCK`。
3. **F_UNLCK 无租约回 `-EAGAIN`**：与真机实测一致；不是「幂等成功」。
4. **对象类型**：只认普通文件 `LX_FD_FILE`（`idx < 0` 控制台本体、目录、管道、
   套接字、memfd、secretmem 一律 `F_SETLEASE` → `-EINVAL`）。真机探测里目录上
   `F_SETLEASE` 回的是 `-EACCES`（errno 13），本层按「非普通文件统一 `-EINVAL`」
   收口并在此记差异；这些对象的 `F_GETLEASE` 统一回 `F_UNLCK(2)`（与真机管道/目录一致）。
5. **打开冲突扫全部进程槽的 fd 表**（唯一真源），排除本次 `F_SETLEASE` 的这一个 fd 槽：
   - `F_WRLCK`：同路径存在任何其他已打开 fd（任意任务、任意只读/读写）→ `-EAGAIN`；
   - `F_RDLCK`：同路径存在其他写打开 fd（`fl & O_ACCMODE == O_RDWR`）→ `-EAGAIN`，多只读打开允许。
   同任务同一类型重复设置直接回 0（不重扫冲突）；同任务升级 `RDLCK→WRLCK` 要过
   冲突检查（真机实测有第二个只读 fd 时升级回 `-EAGAIN`），降级直接成功。
6. **break 信号**：`lx_sig_send(owner, 29, LX_SI_KERNEL)`（新增常量 128，对齐真机
   `si_code=128`），不区分 `O_ASYNC`/`F_SETOWN`（租约持有人本身就是要收信号的人）。
   信号子系统默认动作是终止任务，与 Linux `SIGIO` 默认语义一致；调用方不处理/忽略时
   任务会按默认动作结束。FORK 档跨任务投递仍受 `lx_sig_send` 既有约束（目标任务表
   status 必须有效，否则 `-ESRCH` 丢弃，但租约照样已打破）。
7. **close 释放粒度是任务 + 路径**：本层失去的 fd 只要路径匹配就释放该任务在该路径上
   的租约（不区分是不是最初那个 fd / 是否还有 dup 副本）；`lx_proc_zero` 也清。
8. **不接写路径**：`unlink` / `rename` / `open(O_TRUNC)` 等不触发 break（其中
   `open` 的 `O_TRUNC` 本身在 `lx_open_core` 前置就回 `-EROFS`，不放行）。 **T91 订正**：`unlink` / `rename`（含 ARM 入口）自 T91 起在 VFS 调用前调 `lx_lease_break_path(..., 1u)` 触发 break，写/读租约都被打破；`open(O_TRUNC)` 等其余写路径仍不接（见 T91 判据文档 §1.2）。
9. **无 `/proc/locks` 租约视图、无 SIGIO 排队/实时信号**：租约打破通知走普通信号位。
10. **F_SETLEASE 不受 SIGIO 编译开关限制**：两条命令在所有档编译（信号投递本身全档
    都存在）；关 SIGIO 档时只是没有 `O_ASYNC`/`F_SETOWN` 那套异步 I/O 登记，不影响租约。
11. **不新增 fd 表字段、不改 T38 OFD 结构**：租约独立 8 格静态表；`s_ofd[]` 不动。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - fcntl 命令号区：新增 `LX_F_SETLEASE(1024)` / `LX_F_GETLEASE(1025)`；
  - 信号常量区：新增 `LX_SI_KERNEL (128)`；
  - 记录锁表附近：新增 `lx_lease_t` / `s_lease[LX_LEASE_MAX=8]` 与
    `lx_lease_find_path` / `lx_lease_has_other_open` / `lx_lease_release_path` /
    `lx_lease_release_slot` / `lx_lease_break_path`；
  - `lx_proc_zero`：调用 `lx_lease_release_slot(slot)`；
  - `lx_fcntl`：新增 `LX_F_SETLEASE` / `LX_F_GETLEASE` case，走 `lx_fcntl_lease()`；
  - `lx_open_core`：前置检查后、分配 fd 前调用 `lx_lease_break_path(path, wr)`；
  - `lx_truncate` / `lx_ftruncate`：VFS 调用前调用 `lx_lease_break_path(..., 1u)`；
  - `lx_fd_release`：清 path 前调用 `lx_lease_release_path(slot, path)`；
  - `arkrtos_linux_abi_reset`：兜底清空 `s_lease[]`。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t41()` 并接入 `main`（全档运行，
  跨槽与跨任务 SIGIO 段 `#if ARKRTOS_USE_LINUX_FORK == 1`，写打开段
  `#if ARKRTOS_USE_PAGING_FILEMAP == 1`）。

## 2. 判据

### 2.1 正向判据（全部要兑现）

1. 路由与参数面：普通文件上 `F_SETLEASE(F_RDLCK/F_WRLCK/F_UNLCK)` 不再回 `-EINVAL`；
   `arg` 为 3 / `0xFFFFFFFF` 等非 0/1/2 → `-EINVAL`；坏 fd 两条命令均 `-EBADF`；
   控制台本体、管道、目录、memfd 上 `F_SETLEASE` → `-EINVAL`、`F_GETLEASE` → `F_UNLCK(2)`。
2. 初始态：未设租约的普通文件 `F_GETLEASE` 回 `F_UNLCK(2)`。
3. 闭环：`F_SETLEASE(RDLCK)` 回 0 → `F_GETLEASE` 回 `0`；升级 `WRLCK` 回 0 → 回 `1`；
   降级 `RDLCK` 回 0 → 回 `0`；`UNLCK` 回 0 → 回 `2`；无租约再 `UNLCK` → `-EAGAIN`；
   同类型重复设置回 0 且状态不变；错误参数/错误对象/失败冲突不改原租约。
4. 设租约时的打开冲突：同路径第二个只读 fd 存在时 `F_SETLEASE(WRLCK)` → `-EAGAIN`
   且原状态不变；同路径有写打开（FILEMAP 档 O_RDWR）时 `F_SETLEASE(RDLCK)` → `-EAGAIN`；
   `RDLCK` 下再打开只读 fd 允许；`RDLCK→WRLCK` 升级在有第二个只读 fd 时 → `-EAGAIN`。
5. 打开触发 break：持 `WRLCK` 的路径上任何 open（同任务另一 fd 或 FORK 档另一任务）
   → open 成功、租约被删（`F_GETLEASE` 回 2）；持 `RDLCK` 的路径上只读 open 不打破
   （仍回 0）；持 `RDLCK` 的路径上写打开（FILEMAP 档 O_RDWR）成功且打破；非 FILEMAP
   档 O_RDWR 被 `-EROFS` 拒绝且不打破租约。
6. 截断触发 break：`truncate(path)` 对 `RDLCK` 与 `WRLCK` 都打破（先回 0、再
   `F_GETLEASE` 回 2）；只读 fd 上 `ftruncate` 先回 `-EINVAL`、租约保持；FILEMAP 档
   O_RDWR fd 上 `ftruncate` 成功且打破租约。
7. 持有权冲突（同档用切换任务号模拟）：任务 5 持租约后，任务 7 在同路径 `F_SETLEASE`
   （任意类型）、`F_UNLCK` 均 `-EAGAIN`，`F_GETLEASE` 回 2；任务 5 自己的 `F_GETLEASE`
   仍是原类型且 `F_UNLCK` 回 0；解锁后任务 7 可设置。
8. 通知：break 向持有人投递 `SIGIO(29)`；同任务触发时本次/下一次系统调用返回路径铺帧
   到 SIGIO 处理函数（`a0=29`、`era=处理函数`）；FORK 档跨任务 break 时目标任务的
   待处理位被置上并在其下一次系统调用返回时铺帧（目标任务表 status 有效）；
   `SIG_IGN` 时只打破租约、不改变系统调用返回值。
9. 关闭与槽重置：关闭该路径 fd 释放租约；`arkrtos_linux_abi_reset()` 清空全部租约
   （reset 后重开 fd `F_GETLEASE` 回 2）；表容量 8：8 个不同路径各设一条成功，第 9 条
   `-ENOLCK`，释放一条后第 9 条成功（不泄漏不淘汰）。
10. 既有回归：记录锁 / OFD 锁 / flock / seal / SIGIO 既有断言全过；非 SIGIO 档
    `F_SETLEASE`/`F_GETLEASE` 同样工作（不受开关影响）。

### 2.2 反假绿判据（任一成立即本批不算过）

1. `F_SETLEASE` 只记在 fd 槽而不落表，关 fd/dup 后租约凭空消失或跨 fd 看不见。
2. `F_GETLEASE` 永远回 `F_UNLCK` 或永远回上次设置值（不按 owner 区分）。
3. 其他任务持租约时仍允许本任务 `F_SETLEASE`/`F_UNLCK` 成功。
4. `F_SETLEASE(WRLCK)` 忽略同路径其他打开直接成功；或 `F_SETLEASE(RDLCK)` 把只读多开
   误判成冲突。
5. open/truncate 冲突后租约仍在（只发信号不删）；或非冲突只读 open 也把 `RDLCK` 打破。
6. `ftruncate` 破坏前置检查顺序：只读 fd 先 break 再回 `-EINVAL`（半截状态）。
7. break 不发信号，或只打破「当前任务」的租约不按 owner 投递；或只改 fd 槽不删表项。
8. 失败分支先改租约再回 `-EAGAIN`/`-EINVAL`（半截状态），或 `F_UNLCK` 把别人的租约删了。
9. close / reset 不清租约导致 no 泄漏（第 9 条不 `-ENOLCK`）或下次 fresh 读到旧租约。
10. 只在测试自建对象上自洽、真实 open/truncate 路径没接 break。
11. 改既有 T39/T40 断言迁就实现，或绕过 syscall 入口直接写内部表。
12. 表满时淘汰别人的租约（应 `-ENOLCK` 且原租约仍在）。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`（租约表 + 两命令 + open/truncate/ftruncate 冲突点 + close/reset 清理）
- `kernelsrc/tests/test_linux_abi_host.c`（`t_t41()` + `main` 接线）
- `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`
- `docs/README.md`、`docs/README.en.md`（T41 文档索引）
- 本文件

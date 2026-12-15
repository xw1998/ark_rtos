# T42：fcntl 管道容量与写寿命提示——F_GETPIPE_SZ / F_SETPIPE_SZ / F_GET_RW_HINT / F_SET_RW_HINT（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

`lx_fcntl` 的 default 分支对下列 Linux 标准命令仍回 `-EINVAL`：
`F_SETPIPE_SZ(1031)` / `F_GETPIPE_SZ(1032)`、`F_GET_RW_HINT(1035)` / `F_SET_RW_HINT(1036)`。
本批把四条做成**受限真实现**：管道容量按本层固定的 `LX_PIPE_BUF=256` 字节如实回报/拒绝，
`F_SETPIPE_SZ` 不做真正的扩缩容；写寿命提示（0..5）按「inode 身份」存起来并可回读
（普通文件/目录按路径、管道按管道对象两端共享、控制台本体一格、其余对象按 OFD）。
`F_GET_FILE_RW_HINT(1037)` / `F_SET_FILE_RW_HINT(1038)` 自 Linux 5.18 起内核已删除、
返回 `-EINVAL`（上游 commit "fs: remove fs.f_write_hint"），本层保持 `-EINVAL` 与真机一致；
`F_NOTIFY(1026)` 本层没有 dnotify，保持 `-EINVAL`。不改号表、不动既有记录锁 / flock /
seal / 租约 / T40 语义、不动用户 WIP 文件。

选型前已在 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）上用小程序实测 Linux 行为：
- `F_GETPIPE_SZ(p[0]/p[1])` 回 65536；普通文件 fd、坏 fd 回 `-1 errno=9 (-EBADF)`；
- `F_SETPIPE_SZ(p, 0/1/4096/4097)` 回 `4096/4096/4096/8192`（按页向上取整）；
  `1048577` / `INT_MAX` 回 `-1 errno=1 (-EPERM)`；`0x100000000` 被截成 32 位 0 后回 4096；
  管道里有 4096 字节时缩到 4096 成功；普通文件与坏 fd 回 `-EBADF`；
- `F_SET_RW_HINT(&u64)`：自有 inode 上回 0，值 0..5 合法，6 与全 1 回 `-EINVAL`，
  NULL 回 `-EFAULT`，坏 fd 回 `-EBADF`；`F_GET_RW_HINT` 回读成立；pipe 两端共享；
  普通文件 close 后重开仍保留；socketpair 两端各自独立；memfd 每个对象独立；
  非自有 inode 回 `-EPERM`（6.13+ 要求 inode_owner_or_capable，本层任务即 uid 0 属主，按可写处理）；
- `F_GET_FILE_RW_HINT` / `F_SET_FILE_RW_HINT` 在 6.18 上回 `-1 errno=22 (-EINVAL)`；
- `F_NOTIFY` 在开 CONFIG_DNOTIFY 的内核上回 0。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

| 候选 | 现状 | 本批判定 | 理由 |
|------|------|---------|------|
| `F_GETPIPE_SZ(1032)` | default → `-EINVAL` | **改（真实现）** | 只认管道 fd（`LX_FD_PIPE_R` / `LX_FD_PIPE_W`），回 `LX_PIPE_BUF(256)`；非管道 fd（普通文件/目录/控制台/套接字/socketpair/memfd/对象类）回 `-EBADF`（与实测一致；坏 fd 入口已 `-EBADF`） |
| `F_SETPIPE_SZ(1031)` | default → `-EINVAL` | **改（受限真实现）** | 只认管道 fd；`arg` 按 32 位无符号截断（对齐实测 `0x100000000`→0）；截断值 `> LX_PIPE_BUF` → `-EPERM`（超过本层最大容量，等价 pipe-max-size 上限不可提权）；否则回 `LX_PIPE_BUF(256)`（容量固定 256，不真正扩缩容，返回值 ≥ 请求值） |
| `F_GET_RW_HINT(1035)` | default → `-EINVAL` | **改（真实现-存储面）** | `arg` 是 u64 指针（8 字节小端）；入口先判 fd（坏 fd `-EBADF`），再拷贝（NULL/坏指针 `-EFAULT`）；按 inode 身份回本层存的提示（默认 0），写回 u64 |
| `F_SET_RW_HINT(1036)` | default → `-EINVAL` | **改（真实现-存储面）** | 先判 fd，再 u64 拷贝（`-EFAULT`），值 `> 5` → `-EINVAL`（不半截修改），否则存进 inode 身份 |
| 提示存储（inode 身份） | 无 | **新增** | 普通文件/目录按路径表 `s_fhint[LX_FHINT_MAX=8]`（`used/hint/path`）；管道按 `s_pipe[].rw_hint`（两端共享）；控制台本体/别名 `s_console_rw_hint`；其余对象按 OFD 条目 `rw_hint`（sockpair 每端独立、memfd/socket/eventfd/timerfd… 单对象一 OFD，dup/fork 共享）；reset 全清 |
| `F_GET_FILE_RW_HINT(1037)` / `F_SET_FILE_RW_HINT(1038)` | default → `-EINVAL` | **不动（显式 `-EINVAL`）** | Linux 5.18 起已删除，6.18 实测 `-EINVAL`；与真机一致 |
| `F_NOTIFY(1026)` | default → `-EINVAL` | **不动** | 本层无 dnotify（等价内核准入关闭）；Linux 开 CONFIG_DNOTIFY 回 0，记差异 |
| 既有表/语义 | 已实现 | **不动** | 记录锁/flock/seal/租约/T40 全不变 |

### 1.2 诚实边界

1. **管道容量固定**：`LX_PIPE_BUF=256` 字节（静态环形缓冲），`F_SETPIPE_SZ` **不真正扩缩容**；
   请求 ≤256 时回 256（≥ 请求），>256 如实 `-EPERM`；Linux 最小单位是页（4096），本层是字节，
   没有页取整，也没有 `/proc/sys/fs/pipe-max-size` 与 `CAP_SYS_RESOURCE` 提权路径。
2. **参数截断**：`F_SETPIPE_SZ` 的 `arg` 按 Linux 实测行为截成 32 位无符号。
3. **写寿命提示只是存储与回读**：本层没有块设备写回/调度层，提示不影响任何 I/O 行为
   （Linux 上它也只是提示）。
4. **文件（含目录）提示存 `s_fhint[8]` 路径表**：按规范路径记身份（硬链接/绑定挂载分不出）；
   表满时新路径 `F_SET_RW_HINT` 回 `-ENOSPC`（Linux 无此限制，本层固定表边界）；
   条目只在 reset 时清，不随 unlink/close 删除（close 后重开仍保留，与真机 inode 语义一致）。
5. **各对象身份口径**：管道提示存管道对象（读写两端共享）；socketpair 每端独立（各自 OFD）；
   memfd/socket/eventfd/timerfd 等按 OFD 存（本层每个对象只有一个 OFD，dup/fork 共享）；
   本层能被「两次独立 open 同一个 inode」摸到的只有普通文件与目录（走路径表）。
6. **权限**：Linux 6.13+ 对 `F_SET_RW_HINT` 要求 inode owner 或 CAP_FOWNER；本层单一
   uid 0 语义下所有对象都归当前任务，不做额外权限判定。
7. **u64 指针协议**：读/写 8 字节小端；只接受 0..5（`RWH_WRITE_LIFE_*`），其它 `-EINVAL`；
   坏指针 `-EFAULT`。
8. `F_GET_FILE_RW_HINT`/`F_SET_FILE_RW_HINT` 不实现（Linux 已删除），`F_NOTIFY` 不实现（无 dnotify）。
9. 不新增号、不改号表、不改默认档/关闭档语义，只在 `lx_ofd_t`/`lx_pipe_t` 各加一格 `rw_hint`。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - 常量：`LX_F_SETPIPE_SZ(1031)` / `LX_F_GETPIPE_SZ(1032)` / `LX_F_GET_RW_HINT(1035)` /
    `LX_F_SET_RW_HINT(1036)` / `LX_F_GET_FILE_RW_HINT(1037)` / `LX_F_SET_FILE_RW_HINT(1038)`，
    `LX_RWH_MAX(5u)`；
  - `lx_ofd_t` 增 `uint8 rw_hint`（`lx_ofd_alloc` / `lx_ofd_unref_by_idx` / reset 清零）；
  - `lx_pipe_t` 增 `uint8 rw_hint`（`lx_pipe_alloc` / reset 清零）；
  - `s_console_rw_hint`、`lx_fhint_t s_fhint[LX_FHINT_MAX=8]` 与
    `lx_fhint_find/get/set`；
  - `lx_fcntl_pipe_size(idx, cmd, arg)`（1031/1032）；
  - `lx_fcntl_rw_hint(idx, cmd, arg)`（1035/1036；1037/1038 显式 `-EINVAL`）；
  - `lx_fcntl` 新增对应 case；`arkrtos_linux_abi_reset` 清表与 `rw_hint`。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t42()` 并接入 `main`（全档运行）。

## 2. 判据

### 2.1 正向判据（全部要兑现）

1. `F_GETPIPE_SZ`：管道读端/写端回 `256`；普通文件 fd、目录、控制台本体 fd0、memfd、
   socketpair 端点、坏 fd(999) 均 `-EBADF`。
2. `F_SETPIPE_SZ` 管道：`arg` 0/1/256 → `256`；`arg` 257/65536/1048576 → `-EPERM` 且容量仍 256；
   `arg` 0x100000000 → 截断为 0 → `256`；`arg` 0x7FFFFFFF → `-EPERM`；非管道 fd → `-EBADF`；
   被拒之后管道读写仍按 256 字节容量工作。
3. `F_GET_RW_HINT` 默认回 0：8 字节缓冲区预填 0xAA，调用后 8 字节全 0（写回 u64 小端）。
4. `F_SET_RW_HINT` 值 0..5 均成功且可回读；6、`0xFFFFFFFFFFFFFFFE`（>5）回 `-EINVAL` 且旧值不变；
   `arg` 为 NULL 的 SET/GET 均 `-EFAULT`；坏 fd(999) 的 SET/GET 均 `-EBADF`（坏 fd 优先于坏指针）。
5. 普通文件 inode 语义：同路径两次独立 open 共享提示；close 后重开仍保留；不同路径互不影响。
6. 管道：在写端 SET 后读端 GET 可见；另一条管道互不影响；close 管道后再建新管道默认 0。
7. 控制台：fd0 本体 SET/GET 成功且持久；`dup` 出来的控制台别名与控制台本体共享同一格。
8. 其余对象：memfd 的 dup 共享、两个不同 memfd 互不影响；socketpair 两端独立、同端 dup 共享；
   对象 fd 的提示在 dup 后可见。
9. 路径表容量 8：8 个不同路径各设一条成功；第 9 条路径 SET 回 `-ENOSPC` 且原 8 条不变；
   `arkrtos_linux_abi_reset()` 后全部归零（普通文件/管道/控制台/对象 fd 均回默认 0），第 9 条可成功。
10. `F_GET_FILE_RW_HINT`/`F_SET_FILE_RW_HINT` 在普通文件与管道 fd 上都回 `-EINVAL`；
    `F_NOTIFY(1026)` 回 `-EINVAL`；既有记录锁/flock/seal/租约/T40 断言全过。

### 2.2 反假绿判据（任一成立即本批不算过）

1. `F_GETPIPE_SZ` 恒回 256 而不判 fd 类型（非管道也回 256）。
2. `F_SETPIPE_SZ` 对 >256 回 0/256 假成功，或改了缓冲区却仍自称容量 256（半截状态）。
3. `F_SETPIPE_SZ` 不做 32 位截断（`0x100000000` 回 `-EPERM` 而非 `256`）。
4. `F_GET_RW_HINT`/`F_SET_RW_HINT` 忽略 `arg` 是 8 字节 u64 指针（按 32 位 int 只搬 4 字节）。
5. 不校验值范围（6/大值被接受），或先存值再回 `-EINVAL`（半截状态）。
6. 按 OFD 而不是 inode 身份存普通文件提示：同路径两次独立 open 看不到彼此的值、
   或 close 后重开丢失。
7. 管道两端不共享提示，或 socketpair 两端误共享提示。
8. 坏 fd 与坏指针判定顺序反了（坏 fd + NULL 回 `-EFAULT`），或写出窗口外内存。
9. 路径表满时覆盖别人的路径提示（应 `-ENOSPC` 且原条目不变）。
10. reset 不清提示，导致新镜像读到旧值。
11. 把 `F_GET_FILE_RW_HINT`/`F_SET_FILE_RW_HINT` 假实现成成功（Linux 5.18+ 已删除）。
12. 改既有 T39/T40/T41 断言迁就实现，或绕过 syscall 入口直接写内部表。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`（提示存储 + 管道容量两命令 + 写寿命提示两命令 + 表清理）
- `kernelsrc/tests/test_linux_abi_host.c`（`t_t42()` + `main` 接线）
- `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`
- `docs/README.md`、`docs/README.en.md`（T42 文档索引）
- 本文件

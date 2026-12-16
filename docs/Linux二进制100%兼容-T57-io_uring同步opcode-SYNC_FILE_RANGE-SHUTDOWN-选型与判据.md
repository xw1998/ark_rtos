# T57：io_uring 同步 opcode 扩展：SYNC_FILE_RANGE / SHUTDOWN（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

本层已有 `sync_file_range`(84) 与 `shutdown`(210)（对 socketpair 端点的本地实现 + 对 net socket 的 `ARKRTOS_NET_SUB_SHUTDOWN`），
但 io_uring 的 `SYNC_FILE_RANGE(8)` 与 `SHUTDOWN(34)` 两个同步 opcode 仍落 SQE `res=-EINVAL`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t57_probe.c`～`t57_probe4.c` 实测，
把两个 opcode 按 Linux SQE 字段布局与判序补真实现并接入 `lx_uring_op_supported()`；
同组候选 `SPLICE(30)`/`TEE(33)` 需要把 `lx_splice`/`lx_tee` 拆成接受 `lx_fd_t*` 快照的非阻塞核心（本批不做，留下一批）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426)`）：

| 用例 | WSL 6.18 实测 | 本层现状（T56） | 本批判定 |
|------|---------------|------------------|---------|
| opcode 号：`SYNC_FILE_RANGE=8`、`SHUTDOWN=34` | 头文件枚举与内核一致 | `-EINVAL` | **做成真实现** |
| `SYNC_FILE_RANGE` 字段：`fd@4`=目标、`off@8`=offset、`len@24`=nbytes、`sync_range_flags@28`=flags、`addr@16` 必须为 0 | `fd=file off=0 len=4096 flags=0` 回 0；`flags=0x1/0x2/0x4/0x7` 回 0 | `-EINVAL` | **做成真实现** |
| `SYNC_FILE_RANGE` 未知 flags（`0x8`） | `-EINVAL`(22)，但坏 fd + `flags=0x8` → `-EBADF`(9)（fd 解析先于 flags 校验） | — | **同判序：fd 先于 flags** |
| `SYNC_FILE_RANGE` `addr != 0`（`0x1234`） | `-EINVAL`(22)，且坏 fd + `addr=0x1234` 仍 `-EINVAL`（prep 先于 fd） | — | **同判序：prep 最先** |
| `SYNC_FILE_RANGE` `off < 0`（-1 / -5） | `-EINVAL`(22) | — | **同 errno** |
| `SYNC_FILE_RANGE` `len` 任意（0 / `0xffffffff`） | 均回 0（不校验） | — | **不校验** |
| `SYNC_FILE_RANGE` `ioprio != 0` / `buf_index != 0` / `splice_fd_in != 0` | 均 `-EINVAL`(22)（prep） | — | **同 errno** |
| `SYNC_FILE_RANGE` 坏 fd / fixed 未注册槽 | `-EBADF`(9) | — | **同 errno** |
| `SYNC_FILE_RANGE` 对象种类：目录 / O_RDONLY 普通文件 | 回 0 | — | **同：DIR/FILE/MEMFD 回 0** |
| `SYNC_FILE_RANGE` 非普通文件（管道读端/写端、stdout、/dev/null） | `-ESPIPE`(29)；管道 + 坏 flags → `-EINVAL`（flags 先于种类） | — | **同判序：flags 后于 fd、先于种类** |
| `SHUTDOWN` 字段：`fd@4`=目标、`len@24`=how（0/1/2） | socketpair 上 `how=0/1/2` 回 0 | `-EINVAL` | **做成真实现** |
| `SHUTDOWN` `how > 2` | 合法 socket 上 `how=3` → `-EINVAL`(22)；坏 fd + `how=3` → `-EBADF`(9)（fd 先于 how）；pipe + `how=3` → `-ENOTSOCK`(88)（种类先于 how） | — | **同判序：fd → 种类 → how** |
| `SHUTDOWN` 非 socket：管道 / 普通文件 | `-ENOTSOCK`(88) | — | **同 errno** |
| `SHUTDOWN` `off != 0` / `addr != 0` / `buf_index != 0` / `ioprio != 0` / `splice_fd_in != 0` | 均 `-EINVAL`(22)（prep） | — | **同 errno** |
| `SHUTDOWN` 坏 fd / fixed 未注册槽 | `-EBADF`(9) | — | **同 errno** |
| `SHUTDOWN` 无任务身份（本层 net socket 路径） | —（Linux 无此概念） | syscall `shutdown` 回 `-ENOSYS`（既有宿主断言） | **同 syscall 口径 `-ENOSYS`** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `SYNC_FILE_RANGE(8)` 与 `SHUTDOWN(34)` 两个同步 opcode；其余 SQE opcode
   （`POLL_ADD`/`TIMEOUT`/`SENDMSG`/`SPLICE(30)`/`TEE(33)` 等）仍 `res=-EINVAL`，
   `lx_uring_op_supported` 只多标这两位（由 24 位变 26 位）。
2. `SYNC_FILE_RANGE` 与 syscall 版一样不真正回写/等待：本层 VFS 没有脏页缓存，参数校验通过即回 0；
   不校验 `off + len` 溢出、不读 `len`。
3. `SYNC_FILE_RANGE` 种类判定的「普通文件/目录」按本层 fd 种类：`LX_FD_FILE`/`LX_FD_MEMFD`/`LX_FD_DIR` 回 0，
   其余对象（管道、socketpair、console/标准流、eventfd 等）回 `-ESPIPE`（对齐 WSL 6.18 管道/stdout 读数）。
4. `SHUTDOWN` 的 socket 路径复用本层既有实现：socketpair 端点走 `lx_sp_shutdown_ep`（只置本端点 `shut_rd`/`shut_wr` 位并唤醒对端等待者），
   net socket 走 `lx_sock_submit(..., ARKRTOS_NET_SUB_SHUTDOWN, ...)`（需要任务身份，无任务身份回 `-ENOSYS`，与 syscall 版同口径）；
   非 socket 对象回 `-ENOTSOCK`；不新增系统调用号、不改号表。
5. 判序按 WSL 6.18 实测：
   - `SYNC_FILE_RANGE`：prep（`ioprio`/`buf_index`/`splice_fd_in`/`addr` 非 0、`off < 0` → `-EINVAL`）→ fd 解析（普通 fd 或 `IOSQE_FIXED_FILE`，坏/未注册 `-EBADF`）→ flags 未知位（`~0x7`）`-EINVAL` → 种类 `-ESPIPE` → 0。
   - `SHUTDOWN`：prep（`off`/`addr`/`buf_index`/`ioprio`/`splice_fd_in` 非 0 → `-EINVAL`）→ fd 解析（`-EBADF`）→ 种类非 socket `-ENOTSOCK` → `how > 2` `-EINVAL` → 取消连接（0 / net 错误）。
6. 固定文件槽：`IOSQE_FIXED_FILE` 用本层 T52 固定文件表快照（`lx_uring_pick_file`），未注册/越界 `-EBADF`；
   socketpair 快照仍能取到 `pipe`/`wr` 两个字段，net socket 快照取 `net` 句柄，均与普通 fd 同语义。
7. `SHUTDOWN` 在 `ARKRTOS_USE_LINUX_SOCKET` 关档（默认档）时对非 socketpair 的合法非 socket 对象仍回 `-ENOTSOCK`；
   对形态上无法成为 socket 的对象不做 net 调用。
8. 仍同步内联完成、无原生异步工作队列；不触碰 17 个用户 WIP 文件；本批按用户指示不跑全量 `ci_gate`/`coverage_gate`
   （留长期目标收尾统一跑）。
9. 旧 `T55 H` 段 probe 循环的 keep 集合（T56 订正为 24 位）在本批需再订正为 26 位（加 8/34），否则新标位必红。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t57` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. `SYNC_FILE_RANGE` 成功面：真实普通文件 fd `off=0 len=4096 flags=0` 回 0 且 `user_data` 回显；
   `flags=0x1/0x2/0x4/0x7` 均回 0；`len=0` 与 `len=0xffffffff` 回 0；目录 fd 回 0。
2. `SYNC_FILE_RANGE` flags 面：`flags=0x8` → `-EINVAL`；坏 fd + `flags=0x8` → `-EBADF`（fd 先于 flags 的差分必须红/绿分明）。
3. `SYNC_FILE_RANGE` prep 面：`addr=0x1234` → `-EINVAL`，且坏 fd + `addr=0x1234` → `-EINVAL`；
   `off=-1`/`off=-5` → `-EINVAL`；`ioprio=1`、`buf_index=1`、`splice_fd_in=1` 均 `-EINVAL`；坏 fd → `-EBADF`；
   `IOSQE_FIXED_FILE` 未注册槽 → `-EBADF`。
4. `SYNC_FILE_RANGE` 种类面：管道读端/写端 fd → `-ESPIPE`；管道 + `flags=0x8` → `-EINVAL`（flags 先于种类）；
   固定文件表注册普通文件后以槽号 + `IOSQE_FIXED_FILE` 回 0。
5. `SHUTDOWN` 成功面：socketpair 端点 `how=0/1/2` 回 0（`SHUT_WR` 后对端读侧见 EOF/`shutdown` 位生效——用既有 socketpair 探针方式验证端点状态变化）；
   `user_data` 回显。
6. `SHUTDOWN` 错误面：`how=3` → `-EINVAL`；坏 fd → `-EBADF`；坏 fd + `how=3` → `-EBADF`（fd 先于 how）；
   管道 fd → `-ENOTSOCK`，管道 + `how=3` → `-ENOTSOCK`（种类先于 how）；普通文件 fd → `-ENOTSOCK`；
   `off=1` / `addr=1` / `buf_index=1` / `ioprio=1` / `splice_fd_in=1` 均 `-EINVAL`；`IOSQE_FIXED_FILE` 未注册槽 → `-EBADF`。
7. 固定文件槽：把 socketpair 端点 fd 注册进固定文件表后，`SHUTDOWN` 以槽号 + `IOSQE_FIXED_FILE` 回 0（并生效）；
   未注册槽 `-EBADF`。
8. `lx_uring_op_supported`：`REGISTER_PROBE` 对 op 8/34 标 1；既有 24 位
   （0/1/2/3/4/5/17/18/19/21/22/23/24/25/28/35/36/37/38/39/41/42/43/44）仍为 1；仍不支持位（6/11/30/33 等）为 0；
   `T56 H`/`T55 H` 段循环订正为 26 位 keep 集合并断言 op8/op34 = 1。
9. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；
   `linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
10. 不得把 `SYNC_FILE_RANGE` 的 `len` 错当成 `addr` 或把 `off` 错读成 `flags`：必须用 `off<0` → `-EINVAL`、
    `addr=0x1234` → `-EINVAL`、`flags=0x8` → `-EINVAL`、`len=0xffffffff` → 0 四向差分证明字段位置正确。
11. 不得把 `SYNC_FILE_RANGE` 的 `flags` 校验提前到 fd 解析之前（坏 fd + 坏 flags 必须 `-EBADF`），
    也不得把 prep 校验挪到 fd 解析之后（坏 fd + `addr=0x1234` 必须 `-EINVAL`）。
12. 不得对非普通文件对象一律回 0：管道 fd 必须 `-ESPIPE`，且坏 flags 在管道上必须先回 `-EINVAL`。
13. `SHUTDOWN` 必须真按 `SOCKPAIR` 本地语义改端点状态（`SHUT_WR` 后对端读见 EOF），不得只 `return 0` 空实现；
    `how>2` 必须在种类判定之后（pipe + `how=3` 必须 `-ENOTSOCK`），坏 fd 必须在种类判定之前（坏 fd + `how=3` 必须 `-EBADF`）。
14. `SHUTDOWN` 不得把 `len` 当成长度或把 `how` 读成 `off`：必须 `how=3` → `-EINVAL` 与 `len=0/1/2` 成功两向差分；
    不得把 `off`/`addr`/`buf_index`/`splice_fd_in` 当忽略字段（非 0 必须 `-EINVAL`）。
15. 不得把未实现的 opcode（`SPLICE(30)`/`TEE(33)` 等）标进 `lx_uring_op_supported`；不得改号表/碰 17 个 WIP 文件。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：T57 实现（2 opcode + socketpair shutdown helper + op_supported）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t57` 用例、main 接线、`T56/T55 H` probe 循环订正。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。

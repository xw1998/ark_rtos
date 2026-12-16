# T54：io_uring 同步 opcode 扩展：FALLOCATE / OPENAT / STATX / FADVISE（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T19/T52/T53 把 io_uring 三号（setup/enter/register）与 9 个 SQE opcode 做成同步内联完成真实现，
但 `FALLOCATE(17)`/`OPENAT(18)`/`STATX(21)`/`FADVISE(24)` 仍落 SQE `res=-EINVAL`。
本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）探针 `t54_probe.c`～`t54_probe3.c`
实测，把四个同步 opcode 按 Linux SQE 字段布局与判序补真实现（复用本层既有
`lx_open_core`/`lx_statx`/`lx_fallocate`/`lx_fadvise64` 语义），并接入 `lx_uring_op_supported()`。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（LP64，用户 `xw`，手工环 `syscall(425/426)`）：

| 用例 | WSL 6.18 实测 | 本层现状（T53） | 本批判定 |
|------|---------------|------------------|---------|
| `OPENAT` 字段：`fd`=dfd、`addr`=路径、`len`=mode、`open_flags@28` | 绝对路径 `O_RDONLY` 回新 fd | `-EINVAL` | **做成真实现** |
| `OPENAT` 不存在路径 | `-ENOENT`(2) | `-EINVAL` | **同 errno** |
| `OPENAT` 相对路径 + 坏 dfd | `-EBADF`(9) | `-EINVAL` | **同 errno** |
| `OPENAT` 绝对路径 + 坏 dfd(999) | 成功回新 fd（绝对路径不看 dfd） | — | **同现有 `lx_dirfd_check` 口径** |
| `OPENAT` `addr=NULL` | `-EFAULT`(14) | `-EINVAL` | **同 errno** |
| `OPENAT` `IOSQE_FIXED_FILE` | `-EBADF`(9) | — | **做成校验** |
| `OPENAT` `buf_index!=0` | `-EINVAL`(22) | — | **做成校验** |
| `STATX` 字段：`fd`=dfd、`addr`=路径、`off`(addr2)=statx buf、`len`=mask、`statx_flags@28` | 成功回 0，`stx_size=4096`、`stx_mode=100644` | `-EINVAL` | **做成真实现** |
| `STATX` 不存在路径 | `-ENOENT`(2) | `-EINVAL` | **同 errno（路径先于 buffer）** |
| `STATX` 不存在路径 + `buf=NULL` | `-ENOENT`（路径先判） | — | **同判序** |
| `STATX` `buf=NULL`（路径存在） | `-EFAULT`(14) | — | **同 errno** |
| `STATX` `addr=NULL` | `-EFAULT`(14) | — | **同 errno** |
| `STATX` 相对路径 + 坏 dfd | `-EBADF`(9) | — | **同 errno** |
| `STATX` `IOSQE_FIXED_FILE` | `-EBADF`(9) | — | **做成校验** |
| `STATX` `buf_index!=0` | `-EINVAL`(22) | — | **做成校验** |
| `STATX` 未知 mask / 未知 flags | 0（透传，不拒绝） | — | **沿用 `lx_statx` 口径** |
| `FALLOCATE` 字段：`fd`、`off`、`addr`=长度、`len`=mode | mode=0 len=8192 成功 0；mode=3(PUNCH\|KEEP) 0 | `-EINVAL` | **做成真实现（长度取 `sqe->addr`，mode 取 `sqe->len`）** |
| `FALLOCATE` 非法 mode `0x80000000` | `-EOPNOTSUPP`(95) | — | **同 errno** |
| `FALLOCATE` 负 off / 长度 0 | `-EINVAL`(22) | — | **同 errno** |
| `FALLOCATE` 坏 fd | `-EBADF`(9) | — | **同 errno** |
| `FALLOCATE` `IOSQE_FIXED_FILE` | `-EBADF`(9) | — | **做成校验** |
| `FALLOCATE` `buf_index!=0` | `-EINVAL`(22) | — | **做成校验** |
| `FADVISE` 字段：`off`、`addr`=长度（`addr==0` 时回退 `len`）、`advice@28` | 两种长度来源均 0 | `-EINVAL` | **做成真实现** |
| `FADVISE` advice=6（越界） | `-EINVAL`(22) | — | **同 errno** |
| `FADVISE` 坏 fd | `-EBADF`(9) | — | **同 errno** |
| `FADVISE` 负 off | 0（不校验） | — | **同（沿用 `lx_fadvise64` 口径）** |
| `FADVISE` `IOSQE_FIXED_FILE` 未注册 | `-EBADF`(9) | — | **同（走固定文件表）** |
| `FADVISE` `buf_index!=0` | `-EINVAL`(22) | — | **做成校验** |

### 1.2 诚实边界（本层限制，不声称与 Linux 100%）

1. 本批只补 `FALLOCATE(17)`/`OPENAT(18)`/`STATX(21)`/`FADVISE(24)` 四个同步 opcode；其余 SQE opcode
   （`POLL_ADD`/`TIMEOUT`/`SENDMSG`/`OPENAT2`/`MADVISE` 等）仍 `res=-EINVAL`，`lx_uring_op_supported`
   只多标这四位。
2. `OPENAT` 只接 `lx_open_core` 既有旗标语义：本层无 Unix 权限模型，`sqe->len` 传入的 mode **不生效**
   （不建 inode 权限）；写/创建在只读卷仍 `-EROFS`；不单独实现 `O_DIRECTORY` 等额外 errno；
   `openat` 成功分配普通 fd，`file_index`/固定目录槽不做。
3. `STATX` 复用既有 `lx_statx` 核心：`ubuf=NULL` 在路径解析通过后 `-EFAULT`；未知 mask/flags 透传；
   输出字段为既有 `lx_statx` 固定集合（`stx_mask` 固定、`stx_blksize=4096`、无 atime/ctime 等），
   不因本批变化。
4. `FALLOCATE` 复用既有 `lx_fallocate` 核心：memfd 目标走 KEEP_SIZE/PUNCH_HOLE 真实现（其余 mode
   `-EOPNOTSUPP`）；普通只读卷文件合法参数仍 `-EROFS`；`addr` 当作长度按 `u64` 读，截断到 `long` 后
   走既有 `off<0 || len<=0` 判定。
5. `FADVISE` 复用既有 `lx_fadvise64`：只校验 fd 与 advice∈0..5，不校验负 off、不丢页、不回写；
   `addr` 非 0 时长度取 `addr`、`addr==0` 时回退取 `len`（对齐 Linux `io_fadvise_prep`）。
6. `buf_index` 非 0 对这四个 opcode 一律 `-EINVAL`；`IOSQE_FIXED_FILE`：`OPENAT`/`STATX`/`FALLOCATE`
   在 SQE 层直接 `-EBADF`，`FADVISE` 允许并走固定文件表（未注册槽 `-EBADF`）。
7. 仍同步内联完成、无原生异步工作队列；不新增系统调用号、不改号表、不触碰 17 个用户 WIP 文件；
   本批按用户指示不跑全量 `ci_gate`/`coverage_gate`（留长期目标收尾统一跑）。
8. 错误判序以 WSL 6.18 探针为准，未抓内核 6.18 源码；6.12 的 `openclose.c`/`statx.c`/`advise.c`
   只用于核对字段位置。

## 2. 判据（正向 + 反假绿）

正向（宿主 `t_t54` 经 `io_uring_setup`/`io_uring_enter` 入口断言）：
1. `OPENAT`：绝对路径打开既有文件回新 fd（≥3），CQE.res 为新 fd、CQE.user_data 回显；
   不存在路径 `-ENOENT`；`addr=NULL` `-EFAULT`；相对路径 + 坏 dfd `-EBADF`；绝对路径 + 坏 dfd 忽略 dfd。
2. `OPENAT`：`IOSQE_FIXED_FILE` `-EBADF`；`buf_index=1` `-EINVAL`；打开只读卷上文件写旗标按既有
   `lx_open_core` 口径回 `-EROFS`。
3. `STATX`：既有文件 `res=0` 且用户 `statx` 缓冲 `stx_size` 与后端文件大小一致、`stx_mode` 含
   `S_IFREG`；不存在路径 `-ENOENT`（即使 `off(buf)=NULL` 也先 `-ENOENT`）；`addr=NULL` `-EFAULT`；
   路径存在 + `buf=NULL` `-EFAULT`；相对路径 + 坏 dfd `-EBADF`；`IOSQE_FIXED_FILE` `-EBADF`；
   `buf_index=1` `-EINVAL`。
4. `FALLOCATE`：memfd 上 `off=0`、`addr`(长度)=4096、`len`(mode)=KEEP_SIZE|PUNCH_HOLE 回 0 且
   区间清零；非法 mode `0x80000000` `-EOPNOTSUPP`；负 off `-EINVAL`；长度 0 `-EINVAL`；
   坏 fd `-EBADF`；`IOSQE_FIXED_FILE` `-EBADF`；`buf_index=1` `-EINVAL`；
   只读普通文件合法参数 `-EROFS`。
5. `FADVISE`：合法 fd + advice=0 回 0；`addr=4096` 与 `addr=0,len=4096` 两种长度来源均回 0；
   advice=6 `-EINVAL`；坏 fd `-EBADF`；`buf_index=1` `-EINVAL`；`IOSQE_FIXED_FILE` 未注册 `-EBADF`；
   负 off 回 0（不校验）。
6. `lx_uring_op_supported`：`REGISTER_PROBE` 对 op 17/18/21/24 标 `LX_URING_OP_SUPPORTED` 且
   既有 9 个 opcode 仍为 1、其余（如 POLL_ADD=6、TIMEOUT=11、MADVISE=25）仍为 0。
7. 既有 T19/T52/T53 全部用例保持全绿（四 opcode 不再走 `-EINVAL` 默认分支）。
8. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；
   `linux_abi_gate` 14 passed / 0 failed；`warn_gate` OK；`icount_stack_gate` 10 passed / 0 failed。

反假绿：
9. 不得把 `FALLOCATE` 的长度误从 `sqe->len` 读、mode 误从 `@28` 读（探针差分：把 `len=0x80000000`
   放 `sqe->len` 必须 `-EOPNOTSUPP`，若误读为长度则不会通过）。
10. `STATX` 不得先拷贝 buffer 再判路径（否则「不存在路径 + NULL buffer」会假绿成 `-EFAULT`）。
11. `OPENAT`/`STATX`/`FALLOCATE` 的 `IOSQE_FIXED_FILE` 必须 `-EBADF`，不得静默走普通 fd；
    `FADVISE` 固定文件未注册必须 `-EBADF`，不得回退普通路径。
12. `buf_index!=0` 必须 `-EINVAL`，不得忽略；`FADVISE` `addr=0,len=4096` 必须回 0，不得只认 `addr`。
13. 不得把未实现的 opcode 一并标进 `lx_uring_op_supported` 凑 probe 数；不得改号表/碰 17 个 WIP。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：T54 实现（4 opcode + 复用核心 helper + op_supported）。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t54` 用例与 main 接线。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。

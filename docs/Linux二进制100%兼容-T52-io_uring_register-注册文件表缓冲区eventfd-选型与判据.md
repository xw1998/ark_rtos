# T52：io_uring_register 注册表真实现（固定文件表 / 注册缓冲区 / eventfd 通知 / probe）（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T19 把 `io_uring_setup`/`io_uring_enter`/`io_uring_register` 做成同步内联完成的最小环，
但 `io_uring_register` 对任何 opcode 一律 `-EINVAL`、SQE 的 `flags`（`IOSQE_FIXED_FILE`）
被忽略、也没有 `IORING_OP_READ_FIXED(4)`/`WRITE_FIXED(5)`。本批按 WSL2 Ubuntu 24.04
（内核 6.18.58.1-microsoft-standard-WSL2）8 个探针实测，把注册面做成真实注册表：
`REGISTER_BUFFERS(0)`/`UNREGISTER_BUFFERS(1)`/`REGISTER_FILES(2)`/`UNREGISTER_FILES(3)`/
`REGISTER_EVENTFD(4)`/`UNREGISTER_EVENTFD(5)`/`REGISTER_FILES_UPDATE(6)`/`REGISTER_PROBE(8)`
八个 opcode 真实现，配套 SQE `flags` 校验与 `IOSQE_FIXED_FILE(0x1)` 固定文件寻址、
`READ_FIXED`/`WRITE_FIXED` 在注册缓冲内按**绝对用户地址**读写；CQE 完成时已注册
eventfd 真通知（计数 +1）。其余 opcode（`REGISTER_EVENTFD_ASYNC(7)` 等）仍如实 `-EINVAL`。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定（WSL 6.18 实测）

WSL 6.18 实测读数（探针 `t52_probe.c`～`t52_probe8.c`，LP64，用户 `xw`；WSL 实测
`offsetof(struct io_uring_sqe, flags)=1`、`buf_index=40`、`addr=16`、`off=8`、
`sizeof(sqe)=64`、`cqe=16`、`probe=16`、`probe_op=8`）：

| 用例 | WSL 6.18 实测 | 本层现状（T19） | 本批判定 |
|------|---------------|----------------|---------|
| 未知 opcode（999） | `-EINVAL`(22) | `-EINVAL` | **同** |
| REGISTER_BUFFERS `nr_args==0` | `-EINVAL` | `-EINVAL` | **做成真实现** |
| REGISTER_BUFFERS `arg==NULL,nr>0` | `-EFAULT`(14) | `-EINVAL` | **做成真实现** |
| REGISTER_BUFFERS `iov_len==0` | `-EFAULT` | — | **做成真实现** |
| REGISTER_BUFFERS 坏指针 / 不可读可写页 | `-EFAULT` | — | **做成真实现（窗口内探测，见边界）** |
| REGISTER_BUFFERS 重复注册 | `-EBUSY`(16) | — | **做成真实现** |
| REGISTER_BUFFERS 成功（nr=260 也成功） | `0` | — | **本层上限受表容量约束（见边界）** |
| UNREGISTER_BUFFERS `nr_args!=0` | `-EINVAL`（先判） | — | **做成真实现** |
| UNREGISTER_BUFFERS 未注册 | `-ENXIO`(6) | — | **做成真实现** |
| UNREGISTER_BUFFERS 成功 | `0` | — | **做成真实现** |
| REGISTER_FILES `nr=0,arg=NULL` | `-EFAULT` | — | **做成真实现** |
| REGISTER_FILES `nr=0,arg!=NULL` | `-EINVAL` | — | **做成真实现** |
| REGISTER_FILES `nr>0,arg=NULL` | `-EFAULT` | — | **做成真实现** |
| REGISTER_FILES 坏 fd（999） | `-EBADF`(9) | — | **做成真实现** |
| REGISTER_FILES `fd==-1` 空槽 | 可作空槽 | — | **做成真实现** |
| REGISTER_FILES `fd<=-2` | `-EBADF` | — | **做成真实现** |
| REGISTER_FILES 重复注册 | `-EBUSY` | — | **做成真实现** |
| REGISTER_FILES `nr` 巨大（10000000） | `-EMFILE`(24) | — | **做成真实现（本层上限更小，超限 `-EMFILE`）** |
| UNREGISTER_FILES `nr!=0` / 未注册 | `-EINVAL` / `-ENXIO` | — | **做成真实现** |
| UNREGISTER_FILES 成功后重新注册 | 成功 | — | **做成真实现** |
| FILES_UPDATE `nr==0` | `-EINVAL` | — | **做成真实现** |
| FILES_UPDATE `nr>0,arg==NULL` | `-EFAULT` | — | **做成真实现** |
| FILES_UPDATE `resv!=0` | `-EINVAL` | — | **做成真实现** |
| FILES_UPDATE 未注册 files | `-ENXIO` | — | **做成真实现** |
| FILES_UPDATE `fds==NULL,count>0` | `-EFAULT` | — | **做成真实现** |
| FILES_UPDATE `offset+count` u32 溢出 | `-EOVERFLOW`(75) | — | **做成真实现** |
| FILES_UPDATE `offset+count>nr` 或 `offset>=nr` | `-EINVAL` | — | **做成真实现** |
| FILES_UPDATE 成功 | 返回更新条数（非 0） | — | **做成真实现** |
| FILES_UPDATE 中间坏 fd（[ok,bad] / [ok,bad,ok]） | 返回已更新条数（正），坏槽及其后槽全变无效 | — | **做成真实现** |
| FILES_UPDATE 首条坏 fd | `-EBADF`（负） | — | **做成真实现** |
| REGISTER_EVENTFD `nr!=1`（0 或 2） | `-EINVAL` | — | **做成真实现** |
| REGISTER_EVENTFD `arg==NULL` | `-EFAULT` | — | **做成真实现** |
| REGISTER_EVENTFD 非 eventfd 合法 fd / 坏 fd | `-EINVAL` / `-EBADF` | — | **做成真实现** |
| REGISTER_EVENTFD 重复注册 | `-EBUSY` | — | **做成真实现** |
| REGISTER_EVENTFD 成功 | `0` | — | **做成真实现** |
| UNREGISTER_EVENTFD `nr!=0` / 未注册 | `-EINVAL` / `-ENXIO` | — | **做成真实现** |
| 注册后 NOP 完成 | eventfd 计数 +1 | — | **做成真实现** |
| 注销后 NOP 完成 | 不再通知 | — | **做成真实现** |
| REGISTER_PROBE `arg==NULL` | `-EINVAL`（不是 EFAULT） | — | **做成真实现** |
| REGISTER_PROBE `nr==0` | 0，写 16B 头（`last_op=62,ops_len=0`） | — | **做成真实现** |
| REGISTER_PROBE `nr=4` | 0，`last_op=62,ops_len=4` | — | **做成真实现** |
| REGISTER_PROBE `nr=64` | 0，`ops_len=63`（=last_op+1） | — | **做成真实现** |
| SQE 未知 flag（NOP flags=0x80） | CQE `-EINVAL` | 忽略 flags | **做成真实现** |
| NOP + `IOSQE_FIXED_FILE` + 任意 fd（99） | res 0（NOP 不用 fd） | 忽略 flags | **做成真实现** |
| READ + FIXED_FILE，fd=越界/空槽 | CQE `-EBADF` | 无 | **做成真实现** |
| 原始 fd close 后固定槽仍可用 | 可读 | 无 | **做成真实现（持有引用）** |
| FSync 固定文件 | res 0 | 无 | **做成真实现** |
| CLOSE + `IOSQE_FIXED_FILE` | `-EBADF`（Linux 拒绝） | 无 | **做成真实现** |
| 不支持 opcode（POLL_ADD=6）+ fixed flag | `-EINVAL` | 无 | **同（未知 opcode 先回 -EINVAL）** |
| READ_FIXED `addr=buf+4` | 读进 buf+4（addr 是绝对用户地址，不是偏移） | 无 | **做成真实现** |
| READ_FIXED addr 越出注册 iov 尾 / buf_index 越界 / 未注册 | `-EFAULT` | 无 | **做成真实现** |
| READ_FIXED `len==0` | 0 | — | **做成真实现** |
| READ_FIXED 恰好到 iov 尾 | 成功 | — | **做成真实现** |
| READ_FIXED + FIXED_FILE 组合 | 成功 | — | **做成真实现** |
| WRITE_FIXED 可写文件 | 成功写 | — | **做成真实现** |
| 多缓冲区按 buf_index + addr 匹配 | idx1 配 b2 成功；idx1 配 buf1 地址 `-EFAULT` | — | **做成真实现** |

设计要点：
- **常量与布局**：`LX_URING_FIXED_FILES_MAX=16`、`LX_URING_FIXED_BUFS_MAX=4`；
  SQE `flags` 在偏移 1（`IOSQE_FIXED_FILE=0x1` 为唯一允许位，其余位 → CQE `-EINVAL`；
  该 flags 校验先于 opcode 分发）；`buf_index` 在偏移 40（u16 LE）；`user_data` 32；
  `file_index` 44 不解析（未注册 `IORING_REGISTER_INDEX_ALLOCATION` 等）。
- **固定文件表**：每 uring 槽持 `lx_fd_t ff[LX_URING_FIXED_FILES_MAX]` + `ff_used` 位图。
  注册时对每个非 -1 fd 调 `lx_uring_ref_inc(&s_fd[slot])` 快照引用（复用 `lx_fd_clone_fromp`
  语义：PIPE 加 readers/writers、SOCKPAIR `lx_sp_end_add`、obj `lx_obj_inc`、ofd 引用）；
  覆盖/注销/槽归零/reset 时对称 `lx_uring_ref_dec`。固定文件寻址时不再走 `lx_fd_find`，
  而直接拿快照 `const lx_fd_t *f`；`lx_uring_rw/rwv` 改为接受 `const lx_fd_t *f` + 槽号
  两种来源（内部统一按快照字段处理，memfd 路径新增按 `lx_fd_t*` 读写的 uring 专用 helper，
  不改动既有 `lx_memfd_read_at/write_at` 调用点）。CLOSE + FIXED_FILE 按实测 `-EBADF`。
- **注册缓冲区表**：每 uring 槽持 `{unsigned long base; unsigned long len;} bv[LX_URING_FIXED_BUFS_MAX]`
  + `nbuf`。注册读 `struct iovec` 数组（按指针宽度），每项 `len==0` 或窗口外/探测写回失败
  → `-EFAULT`；`nr_args > LX_URING_FIXED_BUFS_MAX` 本层如实 `-EINVAL`（Linux 无此上限，见边界）。
  `READ_FIXED`/`WRITE_FIXED`：`buf_index < nbuf` 且 `addr >= base`、`addr + len <= base + len`
  （防溢出），否则 `-EFAULT`；`len==0` 返回 0；随后按绝对用户地址走读写。
- **eventfd 通知**：`#if (ARKRTOS_USE_LINUX_SELECT == 1)` 下注册时用 `lx_fd_find`/`lx_std_slot`
  解析 `LX_FD_EVENTFD`，pin 事件计数对象引用；每写一条 CQE（完成）若已注册则计数饱和 +1
  （`<UINT64_MAX`）；`UNREGISTER_EVENTFD`/槽归零清 pin。未开 SELECT 档无 eventfd 对象，
  任何合法 fd 都判非 eventfd → `-EINVAL`（诚实边界注明）。
- **probe**：16B 头 `{u8 last_op=62; u8 ops_len; u16 resv; u32 resv2[3]}`，`ops_len=min(nr_args,63)`；
  随后 `ops_len` 个 8B 项 `{u8 opcode; u8 resv; u16 flags; u32 resv2}`；仅已实现 opcode
  （0,1,2,3,4,5,19,22,23）置 `flags=1`（`IO_URING_OP_SUPPORTED`），其余 0；`nr_args==0` 仍写头回 0；
  写用户内存失败 `-EFAULT`。
- **lx_uring_register 判序**：先解析 fd（坏 fd `-EBADF`、非 uring `-EINVAL`），再按 opcode 分支。
  `UNREGISTER_*` 先判 `nr_args!=0 → -EINVAL` 再判未注册 `-ENXIO`；`REGISTER_FILES` 先判
  `arg==NULL → -EFAULT` 再判 `nr==0 → -EINVAL`；`REGISTER_EVENTFD` 先判 `nr_args!=1 → -EINVAL`
  再判 `arg==NULL → -EFAULT`；`FILES_UPDATE` 判序 `nr==0→EINVAL`、`arg==NULL→EFAULT`、
  `resv!=0→EINVAL`、未注册→`ENXIO`、溢出→`EOVERFLOW`、越界→`EINVAL`，随后逐槽更新，
  遇坏 fd 即清该槽及其后全部槽并返回已更新条数（0 条则返回 `-EBADF`）。
- **生命周期**：uring 槽归零（`lx_obj_dec` 与 `arkrtos_linux_abi_reset`）释放固定文件/eventfd
  引用并清表；`lx_uring_mmap_ring` 等既有路径不变。

### 1.2 诚实边界

1. 本层无页级只读/写保护，注册缓冲只能以「窗口内地址 + copy 探测」近似判定 `-EFAULT`，
   对窗口内只读页无法像 Linux pin 那样拒绝（宿主测试用窗口外地址与 0 长度判 `-EFAULT`）。
2. 固定文件表上限 16（Linux 实际更高），超限 `-EMFILE`；注册缓冲表上限 4，超出本层 `-EINVAL`
   （Linux 可到更多）。
3. `READ_FIXED`/`WRITE_FIXED` 只支持 `FILE`/`MEMFD` 等本层支持寻址读写对象；固定文件是
   `lx_fd_t` 快照引用，不镜像原 fd 后续 `dup2` 覆盖，只有原 fd `close` 后槽仍有效。
4. `FILES_UPDATE` 部分失败语义按实测：坏 fd 起该槽及之后全清空，返回已更新条数；
   Linux 允许在单个 update 中把空槽填成新 fd，本层同样按顺序逐槽执行。
5. eventfd 通知只在 `ARKRTOS_USE_LINUX_SELECT==1` 档真正存在；同步内联完成下通知发生在
   `io_uring_enter` 返回前，没有异步事件标志差异；`REGISTER_EVENTFD_ASYNC(7)` 不支持 `-EINVAL`。
6. `REGISTER_PROBE` 的 `last_op=62` 取 WSL 6.18 读数常量，`ops_len` 只回已实现 opcode 的
   supported 位，不代表本层实现了所有 0..62 号 opcode（未实现 opcode 提交仍 `-EINVAL`）。
7. 其余 register opcode（`REGISTER_RESTRICTIONS(11)`/`REGISTER_IOWQ_*`/`REGISTER_PBUF_RING` 等）
   仍 `-EINVAL`；`IORING_OP_TIMEOUT`/`POLL_ADD` 等异步 opcode 不新增。
8. 不声称 100% 语义兼容；本批只把已登记语义欠账中的 register 面做成真实现并保持八档可编。

## 2. 判据（正向 + 反假绿）

正向：
1. 八档（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）全部编译通过，无新增告警。
2. `REGISTER_BUFFERS(0)` + `UNREGISTER_BUFFERS(1)`：注册成功回 0、重复 `-EBUSY`、`nr=0`
   `-EINVAL`、`arg==NULL` `-EFAULT`、坏 iov `-EFAULT`；注销 `nr!=0` `-EINVAL`、未注册 `-ENXIO`、
   成功回 0。
3. `REGISTER_FILES(2)` + `UNREGISTER_FILES(3)`：`fd=-1` 空槽可注册、坏 fd `-EBADF`、`fd<=-2`
   `-EBADF`、`nr=0/arg=NULL` `-EFAULT`、`nr=0/arg!=NULL` `-EINVAL`、重复 `-EBUSY`；固定文件
   `READ`/`WRITE`/`FSYNC` 在原始 fd close 后仍成功；越界/空槽 `-EBADF`；`CLOSE`+FIXED_FILE `-EBADF`。
4. `FILES_UPDATE(6)`：成功返回更新条数、`resv!=0` `-EINVAL`、未注册 `-ENXIO`、溢出 `-EOVERFLOW`、
   越界 `-EINVAL`、`fds==NULL` `-EFAULT`；中间坏 fd 返回已更新条数且后续槽无效；首条坏 `-EBADF`。
5. `REGISTER_EVENTFD(4)` + `UNREGISTER_EVENTFD(5)`（SELECT 相关档）：`nr!=1` `-EINVAL`、`arg==NULL`
   `-EFAULT`、非 eventfd `-EINVAL`、坏 fd `-EBADF`、重复 `-EBUSY`；注册后 NOP 完成使 eventfd
   计数增加、注销后不再增加且注销成功回 0；未注册注销 `-ENXIO`。
6. `REGISTER_PROBE(8)`：`arg==NULL` `-EINVAL`；`nr=0` 写头 `last_op=62,ops_len=0`；`nr=4` ops_len=4；
   `nr=64` ops_len=63；已实现 opcode supported=1。
7. SQE flags：`flags=0x80` → CQE `-EINVAL`；`NOP`+`IOSQE_FIXED_FILE` 任意 fd → res 0。
8. `READ_FIXED`/`WRITE_FIXED`：地址为注册缓冲内绝对用户地址、恰好到 iov 尾成功、越界/不匹配
   buf_index/未注册 `-EFAULT`、`len=0` → 0、与 `IOSQE_FIXED_FILE` 组合成功。
9. `linux_abi_gate.py` 14 passed/0 failed；`warn_gate.py` OK；`icount_stack_gate.py` 10 passed/0 failed。

反假绿：
10. 不得把未注册/已注销的固定槽或缓冲判成功；不得跳过 `arg==NULL`/`nr` 判序；
    `REGISTER_PROBE` `arg==NULL` 不得回 `-EFAULT` 冒充。
11. 固定文件引用要在注销/槽归零/reset 时真减，不得泄漏 fd 引用计数（用关闭后复用/重置场景核验）。
12. 旧断言保持：T19 register 坏 fd `-EBADF`、非 uring `-EINVAL`、未知 opcode `-EINVAL`；
    T48 io_uring fd PREAD 系列仍 `-EINVAL`；`nr_args==0` 的旧 register 断言按新语义核对。

## 3. 交付物

- 判据冻结文档（本文件）+ `docs/README.md`、`docs/README.en.md` 索引。
- `kernelsrc/src/arkrtos_linux_abi.c`：T52 实现。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t52` 用例与 main 接线。
- 路线图 §3/§3.2/§4/§7 与 `docs/已知限制.md` 回填。

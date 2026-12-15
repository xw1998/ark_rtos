# T48：POSIX AIO 补齐 timerfd / signalfd 受限真实现 + 其余非寻址对象提交期判序（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T47 把 POSIX AIO 对管道 / eventfd / socketpair 做成了受限真实现，但
timerfd / signalfd 的 AIO 读仍落到完成期 `-ESPIPE`，inotify / epoll /
pidfd / memfd_secret / io_uring / landlock 等无 `read_iter`/`write_iter`
的非寻址对象也仍在完成期回错（Linux 在 `io_submit` 提交期就回 `-EINVAL`，
inotify 写回 `-EBADF`）。本批按 WSL2 Ubuntu 24.04（内核
6.18.58.1-microsoft-standard-WSL2）实测，把 timerfd / signalfd 的
`PREAD`/`PREADV` 做成受限真实现，把其余非寻址对象的 AIO 提交期判序对齐
Linux，并把 timerfd / signalfd 共享 `read(2)` helper 的「先清计数/先出队
再拷贝」语义与 inotify `write(2)` 的 `-EBADF` 对齐。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

WSL 6.18 实测读数（探针 `t48_probe11.c`～`t48_probe18.c`，LP64，用户
`xw`；timerfd/signalfd 用 `TFD_NONBLOCK`/`SFD_NONBLOCK` 建 fd；AIO 三号
自己包 syscall）：

| 对象 / 操作 | WSL 6.18 实测 | 本层现状 | 本批判定 |
|------------|---------------|---------|---------|
| timerfd `PREAD n=4` / `n=0` 未到期 | 提交成功，完成 `-EINVAL`（长度检查先于到期） | 完成 `-ESPIPE` | **做成真实现** |
| timerfd `PREAD n=4` / `n=0` 已到期 | 完成 `-EINVAL`，ticks **不被消费**（随后 `n=8` 仍读到 1） | — | 同 |
| timerfd `PREAD n=8` 未到期（buf 正常或 `buf=0`） | 完成 `-EAGAIN`（空先于 buf 判） | — | 同 |
| timerfd `PREAD n=8` 到期 | 完成 `res=8`，写 8 字节 u64 小端 ticks | — | 同 |
| timerfd `PREAD n=16` 到期 | `res=8`，只写 8 字节，9..16 字节不碰 | — | 同 |
| timerfd `PREAD buf=0` 到期 | 完成 `-EFAULT`，且 ticks 已被清零（随后读 `-EAGAIN`） | — | 同（先清后拷） |
| timerfd `PREAD` `off=8` 到期 | 忽略 offset，正常读（`res=8`） | — | 同 |
| timerfd `PREAD off=-1` / `off=LLONG_MAX, n=8` | 提交期 `-EINVAL` | T45 已做 | **保持** |
| timerfd `PREAD n=8 off=LLONG_MAX-8` 未到期 | 提交成功（`off+total==LLONG_MAX` 不算溢出），完成 `-EAGAIN` | T45 已做 | **保持** |
| timerfd `PREADV` 总长 12（4+8）到期 | `res=8`：段 0 写 `01 00 00 00`，段 1 只写前 4 字节、余 4 字节不碰 | — | **做成真实现** |
| timerfd `PREADV` 总长 8（3+5）到期 | `res=8`，按 iovec 顺序散布（不按段对齐） | — | 同 |
| timerfd `PREADV` 总长 4 / 0（含 `cnt=0`） | 完成 `-EINVAL`，ticks 不被消费 | — | 同 |
| timerfd `PREADV` 坏 iovec 表指针 + `off=-1` | 提交期 `-EFAULT`（iovec 导入先于 offset 检查） | T45 已做（导入先于 offset） | **保持** |
| timerfd `PWRITE` / `PWRITEV` | 提交期 `-EINVAL`（无 write_iter） | 完成 `-ESPIPE` | **提交期 `-EINVAL`** |
| timerfd `FSYNC` | 提交期 `-EINVAL` | T45 白名单已做 | **保持** |
| signalfd `PREAD n=64`（无 pending / 有 pending） | 完成 `-EINVAL`，pending 不被消费 | 完成 `-ESPIPE` | **做成真实现** |
| signalfd `PREAD n=128` 无匹配 pending（buf 正常或 `buf=0`） | 完成 `-EAGAIN` | — | 同 |
| signalfd `PREAD n=128` 有 pending | 完成 `res=128`，写 128 字节 siginfo（`ssi_signo` 在偏移 0） | — | 同 |
| signalfd `PREAD n=200` 有 pending | `res=128`，只写 128 字节，128..199 不碰 | — | 同 |
| signalfd `PREAD buf=0` 有 pending | 完成 `-EFAULT`，且信号已被消费（随后读 `-EAGAIN`） | — | 同（先出队后拷） |
| signalfd `PREAD` `off=8` 有 pending | 忽略 offset，正常读（`res=128`） | — | 同 |
| signalfd `PREAD off=-1` | 提交期 `-EINVAL` | T45 已做 | **保持** |
| signalfd `PREADV` 4+124 有 pending | `res=128`，siginfo 按 iovec 顺序散布 | — | **做成真实现** |
| signalfd `PREADV` 64+129 总长 193 有 pending | `res=128`，只写 128 字节，多余 65 字节不碰 | — | 同 |
| signalfd `PREADV` 64+63 总长 127 有 pending | 完成 `-EINVAL`，pending 不被消费（随后 `n=128` 仍读到 signo 10） | — | 同 |
| signalfd `PWRITE` / `PWRITEV` | 提交期 `-EINVAL`（无 write_iter） | 完成 `-ESPIPE` | **提交期 `-EINVAL`** |
| signalfd `FSYNC` | 提交期 `-EINVAL` | T45 白名单已做 | **保持** |
| inotify `PREAD` / `PREADV`（含坏 iovec 表） | 提交期 `-EINVAL`（无 read_iter，先于 iovec 导入） | 完成 `-ESPIPE` | **提交期 `-EINVAL`** |
| inotify `PWRITE` / `PWRITEV`（含 `off=-1`） | 提交期 `-EBADF`（inotify fd 是 O_RDONLY） | 完成 `-ESPIPE` | **提交期 `-EBADF`** |
| inotify `FSYNC` | 提交期 `-EINVAL` | T45 白名单已做 | **保持** |
| epoll / pidfd PREAD/PREADV/PWRITE/PWRITEV | 提交期 `-EINVAL` | 完成 `-ESPIPE` | **提交期 `-EINVAL`** |
| memfd_secret PREAD/PREADV/PWRITE | 提交期 `-EINVAL` | 完成 `-ESPIPE` | **提交期 `-EINVAL`** |
| io_uring fd PREAD/PREADV/PWRITE（PWRITEV 同族） | 提交期 `-EINVAL` | 完成 `-ESPIPE` | **提交期 `-EINVAL`** |
| landlock ruleset fd PREAD/PREADV/PWRITE/PWRITEV | 提交期 `-EINVAL` | 完成 `-ESPIPE` | **提交期 `-EINVAL`** |
| bpf map/prog、perf fd | WSL 建 fd 失败（bpf `EPERM`、perf `EACCES`），未实测 | 完成 `-ESPIPE` | 按内核 fops 无 `read_iter`/`write_iter` 归提交期 `-EINVAL`，**如实标注未实测** |
| timerfd/signalfd `read(2)` 空/未到期 `buf=0` | `-EAGAIN`（空先于 buf） | 先判 `ua==0` → `-EFAULT` | **共享 helper 对齐** |
| timerfd/signalfd `read(2)` 到期/有 pending `buf=0` | `-EFAULT` 且计数/信号已消费 | signalfd 拷贝失败还回 pending | **对齐（先出队后拷）** |
| timerfd/signalfd `read(2)`/`write(2)` 空 | 读 `-EAGAIN`、写 `-EINVAL` | 已一致 | **保持** |
| inotify `write(2)` | `-EBADF`（O_RDONLY） | 本层 `-EINVAL`（T3 口径） | **对齐 `-EBADF`**（旧断言订正 1 处） |
| 阻塞 fd 的 AIO 读 timerfd/signalfd 未到期 | Linux 在 `io_submit` 里阻塞等 | — | **不做阻塞**：按一次非阻塞尝试回 `-EAGAIN`（同 T47 边界 1，如实登记） |
| eventfd / 管道 / socketpair / 文件 / memfd / dir | T47/T45/T9 已做 | 已做 | **保持** |

设计要点：
- `lx_aio_precheck` 在「访问模式检查之后、iovec 导入之前」插入对象能力
  检查（对齐 Linux `aio_read`/`aio_write` 先看 `f_mode` 与
  `f_op->read_iter`/`write_iter` 再 `import_iovec`）：
  - 读：`INOTIFY` / `EPOLL` / `PIDFD` / `SECMEM` / `URING` / `BPF_MAP` /
    `BPF_PROG` / `PERF` / `LANDLOCK` → `-EINVAL`；`TIMERFD` / `SIGNALFD`
    放行（走真实现）；`DIR` 保持既有 `-EINVAL`；
  - 写：`INOTIFY` → `-EBADF`（Linux fd 是 O_RDONLY；先于其他无 write_iter
    对象）；`TIMERFD` / `SIGNALFD` / `EPOLL` / `PIDFD` / `SECMEM` / `URING` /
    `BPF_MAP` / `BPF_PROG` / `PERF` / `LANDLOCK` → `-EINVAL`（eventfd 沿用
    T47 已有 `#if SELECT` 分支）；
  - offset `<0` / 溢出检查仍在其后（与 T45 一致）。
- 抽出共享取走原语，`read(2)` 与 AIO 用同一套「先取走再拷贝」语义：
  - `lx_tfd_take(idx, *p_out)`：更新到期计数；`ticks==0` 回 0；否则清零并
    交出 ticks（返回 1）；`lx_tfd_read` 与 AIO 都在拷贝前先调用它；
  - `lx_sfd_take(idx, info)`：在 `pending ∩ mask` 中找到最小号信号，清
    pending 位并铺 128 字节 siginfo（`info[0]=signo`，其余 0），返回信号号；
    否则 0；拷贝失败不回滚 pending（Linux 实测）。
- 新增 `lx_aio_scatter_imm(uvec, cnt, src, len)`：把内核缓冲前 `len` 字节按
  iovec 顺序散布到用户段，多余长度不碰，坏地址 `-EFAULT`；
  `lx_aio_vec_sum` 在完成期重扫 iovec 求总长（饱和到 32 位）。
- `lx_aio_tfd_read` / `lx_aio_sfd_read`（`PREAD` 单段与 `PREADV` 向量共用）：
  总长 `<8` / `<128` 先 `-EINVAL`（不碰状态）→ 取走失败/空 `-EAGAIN` →
  拷贝（单段或散布）失败 `-EFAULT` → 成功回 8 / 128；offset 忽略。
- `lx_aio_run_vec` 与 `lx_aio_run` 增加 `TIMERFD` / `SIGNALFD` 分派（放在
  通用 `nb==0` / `buf==0` 早判之前，避免被早判吃掉）。
- `write(2)` 分派把 `LX_FD_INOTIFY` 从 `-EINVAL` 组拆出回 `-EBADF`。

### 1.2 诚实边界

1. **仍是提交即同步完成模型**（沿用 T47）：阻塞 fd 的 AIO 读 timerfd /
   signalfd 未到期时按一次非阻塞尝试处理，完成 `-EAGAIN`，不像 Linux 在
   `io_submit` 里阻塞等待；到期/有 pending 时结果与 Linux 相同。不做假异步。
2. **timerfd / signalfd 的 siginfo 内容沿用本层既有 `read(2)` 口径**：
   signalfd 的 128 字节里只有 `ssi_signo`（偏移 0）有值，其余清零；不区分
   线程组/线程待投递与屏蔽字（`pending ∩ mask` 命中即交付）。signalfd 的
   `ssi_code`/`ssi_pid` 等字段本层不填（既有差异，T48 不改）。
3. **timerfd 的 ticks 粒度继承本层毫秒时钟**（`arkrtos_kernel_get_time`），
   周期到期次数与 `read(2)` 同源。
4. **其余非寻址对象只做提交期判序**：inotify / epoll / pidfd / memfd_secret /
   io_uring / landlock 的 AIO 读写在提交期回 `-EINVAL`（inotify 写
   `-EBADF`），与本层这些对象「不可作字节流读写」的既有语义一致；不让它们
   进入完成期。
5. **bpf map/prog、perf 的 fd 未能在 WSL 实测**（`bpf(BPF_MAP_CREATE)` 回
   `EPERM`、`perf_event_open` 回 `EACCES`，用户 `xw` 无权限）；按 Linux 内核
   `bpf_map_fops`/`perf_fops` 没有 `read_iter`/`write_iter` 的既有事实归入
   提交期 `-EINVAL`，如实标注未实测读数。
6. **只覆盖 POSIX AIO 提交期对象能力判序，不新增 `IOCB_CMD_POLL` / `NOOP`**；
   号表与 T44/T45 字段校验不变；`FSYNC`/`FDSYNC` 仍只认文件/memfd/目录。
7. **`read(2)`/`write(2)` 共享路径对齐范围**：timerfd / signalfd 的
   `read(2)` 改为「长度 → 空/未到期 `-EAGAIN` → 取走并清零 → 拷贝（失败
   `-EFAULT` 且不还回）」；inotify 的 `write(2)` 改 `-EBADF`。其它对象的
   `read(2)`/`write(2)`（epoll/pidfd/secmem/uring/landlock/inotify 读等）保持
   既有语义不变；旧宿主断言 4 处按 Linux 对齐订正（见 §2.3）。
8. **WSL 实测只作语义核对**：读数来自 WSL2 Ubuntu 24.04 内核 6.18 用户态
   探针，未抓内核源码，如实注明。
9. **AIO 向量读对 iovec 表在完成期重扫**：提交期已由 `lx_aio_precheck` 导入
   校验；完成期重扫只为散布与求总长，段地址坏 `-EFAULT`。
10. **不改号表、不触碰 17 个用户 WIP 文件**；本批按用户指示不跑全量
    `ci_gate`/覆盖率（留长期目标收尾统一跑），只跑八档宿主 + 三门禁快速验证。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - `lx_tfd_read`（约 3159）/`lx_sfd_read`（约 3212）：改用共享取走原语并
    对齐「先取走再拷贝」；新增 `lx_tfd_take` / `lx_sfd_take`；
  - 写分派 `LX_FD_INOTIFY`（约 12161）：拆出回 `-LX_EBADF`；
  - 新增 `lx_aio_vec_sum`、`lx_aio_scatter_imm`、`lx_aio_tfd_read`、
    `lx_aio_sfd_read`、`lx_aio_tfd_read_vec`、`lx_aio_sfd_read_vec`（放在
    `lx_aio_evfd_read_vec` 之后、`lx_aio_sp_vec_read` 之前）；
  - `lx_aio_precheck`（约 30352）：对象能力判序插在访问模式后、iovec 导入前；
  - `lx_aio_run_vec`（约 30773）/ `lx_aio_run`（约 30874）：TIMERFD/SIGNALFD
    分派；`lx_aio_run_vec` 的 `PREADV` 总长由 helper 完成期重扫。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t48`（t_t48_tfd /
  t_t48_sfd / t_t48_other，全部走真实 syscall 入口），在 `t_t47(&c);` 后
  接线；4 处旧断言按 §2.3 订正。

## 2. 判据

### 2.1 正向判据（全部要有宿主断言）

1. timerfd `PREAD n=4` / `n=0`（未到期与已到期）→ 完成 `-EINVAL`；到期时
   `n=4` 后 ticks 不被消费（随后 `n=8` 读到 1）。
2. timerfd `PREAD n=8` 未到期（正常 buf 与 `buf=0`）→ `-EAGAIN`；到期 →
   `res=8` 且 u64 ticks=1；`n=16` → `res=8` 且 9..16 字节不碰。
3. timerfd `PREAD buf=0` 到期 → `-EFAULT` 且 ticks 已清零（随后 `n=8`
   到期读为 `-EAGAIN`）；`off=8` 忽略 offset 正常读；`off=-1` /
   `off=LLONG_MAX` 提交期 `-EINVAL`；`off=LLONG_MAX-8, n=8` 提交成功。
4. timerfd `PREADV`：4+8 总长 12 → `res=8` 且段 0 为 `01 00 00 00`、段 1
   前 4 字节写 0、后 4 字节不碰；3+5 总长 8 → 按序散布；4+4 → 8；总长 4 /
   `cnt=0` → `-EINVAL` 且 ticks 不被消费；坏 iovec 表指针 + `off=-1`
   提交期 `-EFAULT`。
5. timerfd `PWRITE`/`PWRITEV` 提交期 `-EINVAL`；`FSYNC` 提交期 `-EINVAL`。
6. signalfd `PREAD n=64`（无/有 pending）→ `-EINVAL` 且 pending 不被消费；
   `n=128` 无 pending（正常 buf 与 `buf=0`）→ `-EAGAIN`。
7. signalfd `PREAD n=128` 有 pending → `res=128`、首 4 字节 signo=10；
   `n=200` → `res=128` 且 128..199 不碰；`buf=0` 有 pending → `-EFAULT`
   且信号已消费（随后读 `-EAGAIN`）；`off=8` 忽略 offset；`off=-1` 提交期
   `-EINVAL`。
8. signalfd `PREADV`：4+124 有 pending → `res=128` 按 iovec 散布（段 0 为
   signo，段 1 为 siginfo[4..127] 且多余字节不碰）；64+129 总长 193 →
   `res=128` 且多余 65 字节不碰；64+63 总长 127 → `-EINVAL` 且 pending 不丢
   （随后 `n=128` 读到 signo=10）。
9. signalfd `PWRITE`/`PWRITEV` 提交期 `-EINVAL`；`FSYNC` 提交期 `-EINVAL`。
10. 提交期判序：inotify `PREAD`/`PREADV`（含坏 iovec 表）→ 提交期
    `-EINVAL`；inotify `PWRITE`/`PWRITEV`（含 `off=-1`）→ 提交期 `-EBADF`；
    epoll / pidfd / memfd_secret / io_uring fd / landlock fd 的
    `PREAD`/`PWRITE` ≈ 提交期 `-EINVAL`；以上失败不压事件。
11. `read(2)`/`write(2)` 对齐：timerfd/signalfd 无事件时 `buf=0` 读 →
    `-EAGAIN`；到期/有 pending 时 `buf=0` 读 → `-EFAULT` 且状态已消费（随后
    读 `-EAGAIN`）；inotify `write(2)` → `-EBADF`。
12. 八档宿主（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）
    0 failed；组合与 SIGIO 档只允许 62 条 `ARKRTOS_IMAGE_SIGN_KEY redefined`
    噪音；`linux_abi_gate` 14 passed、`warn_gate` 322 TU 零告警、
    `icount_stack_gate` 10 passed。

### 2.2 反假绿判据（防「只把 -ESPIPE 换成 -EAGAIN」）

1. 如果 timerfd/signalfd 的 `PREAD` 仍落到通用 `nb==0 -> 0` / `buf==0 ->
   -EFAULT` 早判：判据 1 的 `n=0 -> -EINVAL`、判据 2 的未到期 `buf=0 ->
   -EAGAIN` 必红。
2. 如果不真读对象状态（只按长度回固定值）：判据 2/3 的 ticks=1 与清零后
   `-EAGAIN`、判据 7 的 signo=10 与消费后 `-EAGAIN` 必红。
3. 如果拷贝失败仍还回 ticks/pending（沿用旧 `read(2)` 语义）：判据 3 的
   「`buf=0` 到期 EFAULT 后 `-EAGAIN`」与判据 7 的「`buf=0` 有 pending
   EFAULT 后 `-EAGAIN`」必红。
4. 如果长度检查放在状态判断/取走之后：判据 1 的「到期 `n=4` 后 ticks 仍在」
   与判据 6/8 的「短长度 pending 仍在」必红。
5. 如果 `PREADV` 不按 iovec 顺序散布（直接写首段或只写 8/128 连续字节）：
   判据 4 的 4+8/3+5 与判据 8 的 4+124 必红。
6. 如果 `PREADV` 总长判断用 `aio_nbytes`（段数）或首段长度代替总长：判据 4
   的 `cnt=0`/3+5 与判据 8 的 64+63/64+129 必红。
7. 如果对象能力检查放在 iovec 导入之后：判据 4 的「坏 iovec 表 + `off=-1`
   → 提交期 `-EFAULT`」与判据 10 的「inotify 坏 iovec 表 → 提交期 `-EINVAL`」
   必红（前者必须 EFAULT、后者必须 EINVAL）。
8. 如果 inotify 写走了通用无 write_iter 的 `-EINVAL`：判据 10 的
   inotify `PWRITE -> -EBADF`（含 `off=-1`）必红；如果 inotify 检查落在
   offset 检查之后：`off=-1` 必红成 `-EINVAL`。
9. 如果只做提交期检查而让 timerfd/signalfd 写进入完成期：判据 5/9 的
   `io_submit` 返回 `-EINVAL`（而非提交成功后事件 `-ESPIPE`）必红。
10. 新用例必须走真实入口：`io_setup`/`io_submit`/`io_getevents` +
    `timerfd_create`/`timerfd_settime`/`signalfd4`/`rt_sigprocmask`/`kill`/
    `inotify_init1`/`epoll_create1`/`pidfd_open`/`memfd_secret`/
    `io_uring_setup`/`landlock_create_ruleset`，不得只调内部 helper。
11. 判据 10 中未在 WSL 实测的 bpf/perf 对象不在宿主强制断言（本层 fd 构造
    受权限/池限制的除外），但已实测对象逐一覆盖；未实测项必须在文档如实
    登记，不得写成已实测。
12. 三门禁（`linux_abi_gate`、`warn_gate`、`icount_stack_gate`）全绿；本批
    不跑全量 `ci_gate`/覆盖率（按用户指示留长期目标收尾统一跑）。

### 2.3 旧断言按 Linux 对齐订正（必须记录）

1. `timerfd 到期但缓冲越窗 → -EFAULT` 之后那条 `timerfd 读缓冲为 0`：
   Linux 第一次 EFAULT 已消费 ticks，第二次无到期且 `buf=0` → `-EAGAIN`
   （原断言 `-EFAULT` 依赖旧「先判 ua、失败不消费」语义）。
2. `signalfd 读缓冲越窗 → -EFAULT` 之后那条正常读：Linux 拷贝失败信号已被
   消费，随后读 `-EAGAIN`（原断言 `128 且信号仍在` 依赖旧「失败还回
   pending」语义；注释同步改成「已消费」）。
3. `signalfd 读 ua=0 → -EFAULT`（无 pending）：Linux 空先于 buf，回
   `-EAGAIN`。
4. `write(inotify) → -EINVAL`：Linux inotify fd 是 O_RDONLY，写回 `-EBADF`。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`：`lx_tfd_take`/`lx_sfd_take` + 读
  helper 判序订正 + 写分派 inotify `-EBADF` + `lx_aio_precheck` 对象能力
  判序 + timerfd/signalfd AIO 读/向量散布 + `lx_aio_run*` 分派。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t48` 正向/反假绿覆盖 + main
  接线 + 4 处旧断言订正。
- `docs/Linux二进制100%兼容-T48-POSIX-AIO-timerfd-signalfd与非寻址对象提交期判序-选型与判据.md`
  （本文，CRLF-pure）+ `docs/README.md` / `docs/README.en.md` 索引（LF-only）。
- 路线图 §3 / §3.2 新增 T48 行（并更新 §3 标题 / §4 里程碑 / §7 列表）、
  `docs/已知限制.md` 追一条边界。

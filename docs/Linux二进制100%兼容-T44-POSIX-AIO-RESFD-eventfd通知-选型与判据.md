# T44：POSIX AIO `IOCB_FLAG_RESFD` eventfd 完成通知 + 提交期校验判序（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T9 的 POSIX AIO 是「提交即同步完成 + 完成事件进环」，当时把 `IOCB_FLAG_RESFD`
连同 `eventfd` 内核侧入口一起拒掉（一律 `-EINVAL`），并把所有 iocb 字段校验都记进
`event.res`。本批把 `IOCB_FLAG_RESFD(1)` 做成**真实现**：提交时按 Linux v6.6
`__io_submit_one()` 的判序校验 `aio_fildes` → `aio_resfd`（必须是 eventfd）→ opcode，
校验失败作为**提交期错误**从 `io_submit` 返回（不产生事件、不通知）；每条被接受的
iocb 在完成事件压进环后对 eventfd 计数 +1（饱和到 `UINT64_MAX`，与
`eventfd_signal()` 一致，与 `EFD_SEMAPHORE` 无关）。同时按 v6.6 源码订正两处既有
偏差：`aio_flags` 未知位不再拒（内核只认 `RESFD`/`IOPRIO` 两位，其余位忽略）、
`IOCB_CMD_NOOP(6)` 在 v6.6 的 switch 里没有分支（`-EINVAL`），T9 原返回 0 是错的。
不改号表，不动用户 WIP 文件。

选型前已在 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）上实测
（`memfd_create` + `io_setup` + `eventfd`）：
- `RESFD` 成功：`io_submit` 返回 1；eventfd 读回 8 字节 `1`；完成事件照样进环
  （`io_getevents` 取到 1 条，`res=3` 字节数正确）；`EFD_SEMAPHORE` 的 eventfd
  同样被 `+1`（读回 `1`）；两条 iocb 同一 eventfd → 计数 `2`；
- `aio_resfd` 指向非 eventfd（管道读/写端、`/dev/null`、memfd）→ `io_submit` 返回
  `-1`，`errno = EINVAL`，环里无事件；`aio_resfd` 为坏 fd（999）→ `-EBADF`；
- 判序：`aio_fildes` 坏（888）+ 有效/坏 eventfd → `-EBADF`；坏 resfd + 坏 opcode
  → `-EBADF`；管道 resfd + 坏 opcode → `-EINVAL`；坏 opcode（POLL/99/NOOP）+
  合法 fd → `submit = -1`、`EINVAL`；`aio_offset = -1` → 提交期 `-EINVAL`；
  `aio_buf = 0/1` → 提交成功，完成事件 `res = -EFAULT`（且 RESFD 仍计数 `+1`）；
- 批量 `[合法 RESFD, 坏 resfd]` → 返回 `1`（短提交），第一条事件在环里且 eventfd
  计数 `1`，第二条无事件；
- `aio_flags` 未知位（0x4/0x8/0x10/0x6/0xFFFFFFFF）→ 提交成功、不通知；
  `RESFD|IOPRIO(0x3)` 正常通知；`dup2(eventfd, 0)` 后 `aio_resfd = 0` 正常通知；
- v6.6 `fs/aio.c` 源码佐证：`io_submit_one` 先判 `aio_reserved2 != 0 → -EINVAL`；
  `__io_submit_one` 先 `fget(aio_fildes)`（失败 `-EBADF`）再
  `eventfd_ctx_fdget(aio_resfd)`（`eventfd_ctx_fileget` 非 eventfd `-EINVAL`）再
  switch opcode；`aio_complete` 先发布环尾再 `eventfd_signal(ki_eventfd, 1)`；
  `eventfd_signal_mask` 把 `n` 钳到 `ULLONG_MAX - count`。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

| 候选 | 现状 | 本批判定 | 理由 |
|------|------|---------|------|
| `IOCB_FLAG_RESFD(1)` + `aio_resfd`(offset 60) | 位被拒 → 完成事件 `res = -EINVAL` | **改（真实现）** | 新增 `LX_IOCB_RESFD (60u)`；提交期解析 resfd：fd<0 或不存在 → `-EBADF`，存在但非 `LX_FD_EVENTFD` → `-EINVAL`（标准流别名经 `lx_std_slot` 解析，无别名的 0..2 是控制台 → `-EINVAL`）；校验失败从 `io_submit` 返回（短提交），不压事件、不通知 |
| eventfd 通知送达 | 无 | **新增** | 每条被接受的 iocb 在 `lx_aio_push` 之后对 eventfd 计数 `+= 1`，饱和到 `0xFFFFFFFFFFFFFFFFull`（等于 `eventfd_signal` 的 `min(n, MAX-count)`）；不看 `EFD_SEMAPHORE`；同时带 `EFD_NONBLOCK` 与否无关 |
| `aio_fildes` 存在性 | 在 `lx_aio_run` 里查，失败记进 `event.res = -EBADF` | **改为提交期校验** | 对齐 `__io_submit_one` 的 `fget` 在 resfd/opcode 之前：fd∈[0,2] 视为活动（控制台/别名），fd≥3 须在 `s_fd[]` 中；失败 `io_submit` 返回 `-EBADF`（短提交），不压事件、不通知 |
| opcode 校验 | `lx_aio_run` 内判，失败记进 `event.res = -EINVAL` | **改为提交期校验 + 订正 NOOP** | 对齐 v6.6 switch：合法 opcode 只有 `PREAD(0)/PWRITE(1)/FSYNC(2)/FDSYNC(3)/PREADV(7)/PWRITEV(8)`；`POLL(5)`（T9 边界，本批不动）、`NOOP(6)`（v6.6 无分支）、`4` 与其余值 → 提交期 `-EINVAL`（不压事件、不通知） |
| `aio_flags` 未知位 | 掩码外 → `-EINVAL` | **订正为忽略** | v6.6 只按位测试 `RESFD`/`IOPRIO`，没有「未知位即拒」；WSL 实测 0x4/0x8/0x10/0x6/0xFFFFFFFF 全部接受且不通知；`IOPRIO` 仍只接受不实现 |
| `aio_reserved2`(offset 48) | 不检 | **新增提交期 `-EINVAL`** | v6.6 `io_submit_one` 在 fget 之前判 `aio_reserved2 != 0 → -EINVAL` |
| `IOCB_CMD_NOOP(6)` | 返回完成 `res=0` | **订正为提交期 `-EINVAL`** | v6.6 `__io_submit_one` 的 switch 无 NOOP 分支；WSL 实测 POLL/NOOP/99 均 `submit=-1 EINVAL`（用合法 fd） |
| 完成事件仍进环 | 是 | **保持** | Linux `aio_complete` 先写环再 signal；本层保持先 `lx_aio_push` 再计数 `+1` |
| `io_submit` 短提交 | 环满/坏指针短提交 | **保持并扩展** | 校验失败时若 `submitted > 0` 返回已提交条数，否则返回负 errno（同 Linux `io_submit` 的 `i > 0 ? i : ret`） |
| `PREAD` 管道 / `PWRITE` 只读文件 / 偏移与长度校验 | T9 记进 `event.res` | **本批不动** | 见 §1.2 已知限制；本批只把提交期判序里 fildes/resfd/opcode/reserved2 四条对齐 |

### 1.2 诚实边界

1. **仍是「提交即同步完成」模型**：没有异步引擎，RESFD 的 `+1` 发生在 `io_submit`
   返回之前；不存在「提交后稍后才通知」的时序。对轮询 eventfd 的程序语义一致。
2. **不跨调用保活 eventfd 引用**：校验与通知在同一次 `io_submit` 里完成，期间
   用户态不可能关闭 fd；因此不需要 Linux 的 `eventfd_ctx_fget`/`eventfd_ctx_put`
   引用计数（本层 eventfd 对象自有 `used/refs` 表）。
3. **饱和语义无 EPOLLERR 溢出态**：计数到 `UINT64_MAX` 后 `+1` 被钳住不再增长
   （同 `eventfd_signal` 的钳制），但本层 eventfd 没有 Linux 的 `EPOLLERR` 溢出
   事件位（T3 既有边界），不声称一致。
4. **`EFD_SEMAPHORE` 不影响信号**：内核 `eventfd_signal` 直接加计数；读时
   `EFD_SEMAPHORE` 才逐次取 1。本层照此。
5. **提交期 / 完成期分界只搬了四条**：`aio_reserved2`、`aio_fildes`、`aio_resfd`、
   opcode。其余（`aio_offset<0`、`aio_nbytes` 上界、iovec 表坏/段数超限、
   `aio_buf` 空指针、`PREAD` 管道 `-ESPIPE`、`PWRITE` 只读文件 `-EROFS`、
   目录 `-EISDIR`）仍按 T9 口径记进 `event.res`（Linux 实际在提交期判一部分、
   且允许管道 `PREAD`），留后续批次，不在此批粉饰。
6. **aio_flags 位宽溢出检查未做**：Linux `io_submit_one` 的 `aio_buf` /
   `aio_nbytes` 目标宽度溢出检查（ILP32 读 64 位字段超 32 位 → `-EINVAL`）与
   `(ssize_t)aio_nbytes < 0` 检查不在本批；现有 T9 的「nbytes 超 2G = -EINVAL」
   在 LP64 目标上与 Linux 不同，本批不改。
7. **`IOPRIO` 仍只接受不校验 `ioprio_check_cap`**：T9 既有边界。
8. **`IOCB_CMD_POLL(5)` 仍 `-EINVAL`**：需要内核等待队列；本批未做。与 Linux
   的差别是 Linux 会接受并挂起等待；本层如实拒绝（提交期 `-EINVAL`）。
9. **批内执行顺序**：逐条 iocb 顺序校验 → 执行 → 压事件 → 通知；第 k 条提交期
   失败时返回前 k-1 条已提交数（不处理后面的）。
10. **T9 用例随之订正**：坏 fd 从「提交成功 + 事件 res=-EBADF」改为「提交期
    `-EBADF`、无事件」；`aio_flags` 未知位从 `-EINVAL` 改为接受；POLL/op4/op99/NOOP
    从完成事件 `-EINVAL` 改为提交期 `-EINVAL`；用 NOOP 当填料的 5 处改用
    `FSYNC(memfd)`（仍然完成 `res=0`）。文档如实记录这些是**对齐 Linux 的订正**。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - 常量：`LX_IOCB_RESVD2 (48u)`、`LX_IOCB_RESFD (60u)`；`LX_IOCB_CMD_NOOP` 保留
    仅作注释/不再接受；
  - 新助手 `lx_aio_fd_live(uint32 fd)`（fget 等价：0..2 活，≥3 查 `s_fd[]`）、
    `lx_aio_resfd_oi(uint32 resfd)`（解析标准流别名/普通 fd，校验
    `LX_FD_EVENTFD` 与对象 `used`，返回 eventfd 对象下标或负 errno）、
    `lx_evfd_signal_oi(uint8 oi)`（计数饱和 `+1`）；
  - `lx_aio_run`：删掉 `aio_flags` 掩码拒绝、删掉 RESFD 拒绝、删掉 NOOP 返回 0
    分支；
  - `lx_io_submit`：逐条先查 `aio_reserved2`、`lx_aio_fd_live`、RESFD 时的
    `lx_aio_resfd_oi`、opcode 白名单（POLL/NOOP/4/越界 → `-EINVAL`）；校验失败
    `return (submitted > 0) ? submitted : err`；成功路径 push 事件后
    `lx_evfd_signal_oi(oi)`。
- `kernelsrc/tests/test_linux_abi_host.c`：
  - 订正 T9 既有断言（见 §1.2 第 10 条）；
  - 新增 `t_t44()`：全档部分校验提交期判序/flags/NOOP/reserved2；eventfd 通知
    部分包在 `#if (ARKRTOS_USE_LINUX_SELECT == 1)`（eventfd2 只在 SELECT 档编进）；
    接入 `main`（在 `t_t43(&c);` 之后）。

## 2. 判据

### 2.1 正向判据（全部要兑现）

1. **基本通知**：memfd PREAD + `RESFD` + `aio_resfd=efd` → `io_submit` 返回 1；
   eventfd 读回 8 字节 `1`；`io_getevents` 取到 1 条且 `res` = 实际字节数、`data`/
   `obj` 正确；`res2=0`。
2. **多条累加**：一次 `io_submit` 两条 iocb 同一 eventfd → 返回 2，环里 2 条，
   eventfd 读回 `2`；`EFD_SEMAPHORE` eventfd 两条 → 两次读各回 `1`（`+1` 与
   semaphore 无关）。
3. **批量短提交**：`[合法 RESFD, 坏 resfd=999]` → `io_submit` 返回 `1`，环里只有
   1 条（第一条），eventfd 计数 `1`；`[坏 resfd, 合法]` → 返回 `-EBADF`，无事件，
   不被处理。
4. **resfd 校验**：`aio_resfd` 为坏 fd（999）→ 提交期 `-EBADF`；管道读/写端、
   memfd、无别名标准流 0 → 提交期 `-EINVAL`；`dup2(efd, 0)` 后 `aio_resfd=0` 成功
   并通知（读 fd 0 得 `1`）；这些失败路径都不压事件、不通知别的 eventfd。
5. **判序**：坏 `aio_fildes`(99) + 坏 `aio_resfd`(999) → `-EBADF`；坏 `aio_fildes`
   + 管道 resfd → `-EBADF`（fildes 先于 resfd）；坏 resfd + 坏 opcode → resfd 的
   错（`-EBADF`/`-EINVAL`）；`aio_reserved2 != 0` → 提交期 `-EINVAL`（即使其他字段
   合法）。
6. **opcode 提交期校验**：合法 fd 下 `POLL(5)` / `NOOP(6)` / `4` / `99` → `io_submit`
   返回 `-EINVAL`，无事件、不通知；`PREAD/PWRITE/FSYNC/FDSYNC/PREADV/PWRITEV` 之外
   无别的成功 opcode。
7. **aio_flags 未知位**：`0x4` / `0x8` / `0x10` / `0x6` / `0xFFFFFFFF` 均提交成功、
   正常完成（不通知）；`RESFD|0x4` 仍通知；`RESFD|IOPRIO(0x3)` 通知且 res 正确。
8. **饱和**：eventfd 计数先写 `UINT64_MAX - 1`，再 RESFD 完成 1 条 → 读回
   `UINT64_MAX`（不回绕）；再完成 1 条后仍可读回（计数被钳住，不报错）。
9. **错误完成也通知**：T9 模型下产生负 `event.res` 的完成（如只读文件 `PWRITE`
   → `-EROFS`）带 RESFD 时仍压事件并对 eventfd `+1`（对齐 Linux `aio_complete`
   对失败完成同样 signal）。
10. **既有订正后断言**：坏 fildes 提交期 `-EBADF` 无事件；T9 其余用例（PREAD/PWRITE/
    PREADV/PWRITEV/FSYNC/FDSYNC/环满短提交/pgetevents/取事件坏指针不丢事件）全部
    保持通过；T42/T43 断言全过。
11. **无 RESFD 时不碰 eventfd**：不带 RESFD 的 iocb（包括 `aio_resfd` 字段填了
    一个 eventfd fd 但 flags 没置位）不改变 eventfd 计数。

### 2.2 反假绿判据（任一成立即本批不算过）

1. RESFD 只校验不接受也不通知（或只返回 `event.res` 负值了事）。
2. 通知在「压事件之前」写 eventfd 且取事件失败丢事件时计数已涨（顺序反了）——
   事件先入环，再通知；取事件失败不消费事件也不回退通知。
3. `aio_resfd` 不查 fd 种类/存在性，对任何 fd 都当 eventfd 加计数（应 `-EINVAL`/
   `-EBADF`）。
4. resfd 校验失败被记成完成事件（`submit` 仍返回 1）而不是提交期错误。
5. 通知不看 `EFD_SEMAPHORE` 改按 semaphore 语义减/加，或计数溢出回绕成 0。
6. `aio_flags` 未知位仍被 `-EINVAL` 拒绝（反向白名单）。
7. NOOP 仍返回 `res=0` 或仍能成功提交。
8. 坏 `aio_fildes` 先于 resfd 判别的次序写反（坏 fildes + 管道 resfd 回 `-EINVAL`
   而不是 `-EBADF`）。
9. 批量第 2 条失败时已提交的第 1 条被回滚（丢事件或回退通知），或返回 0/负数。
10. 为迁就实现改 T9 以外的既有断言，或绕过 syscall 直接调 `lx_aio_*` 内部函数。
11. eventfd 通知部分在无 SELECT 档也假装跑 eventfd（应只在 SELECT 档编入并有读数）。
12. 只测 `io_submit` 返回值不读 eventfd 计数与 `io_getevents` 双验证（数字对不上）。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`（RESFD 校验 + eventfd 通知 + 提交期判序订正）
- `kernelsrc/tests/test_linux_abi_host.c`（T9 断言订正 + `t_t44()` + `main` 接线）
- `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`
- `docs/README.md`、`docs/README.en.md`（T44 文档索引）
- 本文件

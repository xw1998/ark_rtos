# T121：futex 族 8 处阻塞重放 `return 0` 改 `return LX_RET_RETRY`（选型与判据，起批前冻结）

日期：2026-12-26　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T120 起批时登记了一条未修欠账：「约 8 处 `arkrtos_port_svc_restart` 后仍 `return 0`
（nanosleep / clock_nanosleep / ppoll 类）」。本批动手前逐行实测，**归因是错的**：这 8 处
全在 futex 族（`lx_futex_wait_requeue_pi` 2 处、`lx_futex_pi` 2 处、`lx_futex` 2 处、
`lx_futex_waitv` 2 处），`nanosleep` / `clock_nanosleep` / `ppoll` 的阻塞尾部本来就是
`return LX_RET_RETRY`。归因更正已先单独提交（`61a7601`）。本批把这 8 处改
`return LX_RET_RETRY`（与全仓其余阻塞重放路径同一约定），并同步把宿主测试里 48 条
（执行 73 次）断言「阻塞尾回 0」改成 `ck_pending`（这次调用挂起、不写 `a0`）。

## 1. 选型

### 1.1 逐条事实（只读复核，2026-12-26）

- **8 处位置**（`kernelsrc/src/arkrtos_linux_abi.c`，按函数）：
  - `lx_futex_wait_requeue_pi()`：首次进入尾部（登记后睡一个时间片）与重放尾部（没被搬走、
    没超时、值没变、无信号）各 1 处；
  - `lx_futex_pi()`（`LOCK_PI`）：首次进入尾部（置 `WAITERS`、登记、抬持有者优先级后睡）
    与重放尾部（持有者可能换人，重算优先级后继续睡）各 1 处；
  - `lx_futex()`（`WAIT` / `WAIT_BITSET`）：重放尾部（时间片到了、值没变、无信号，继续睡）
    与首次进入尾部（登记后睡）各 1 处；
  - `lx_futex_waitv()`：重放尾部（槽里任一键都没变、无信号，继续睡）与首次进入尾部
    （登记后睡）各 1 处。
  这 8 处的共同形态是 `arkrtos_port_svc_restart(p_ctx) != 0 → return -LX_ENOSYS;` 之后的
  `(void)arkrtos_task_block_in_critical(LX_WAIT_SLICE_MS); return 0;`；同函数里
  「真被 WAKE 叫醒 / 值变了 / 接手了 PI 锁」的分支本来就是 `return 0`（这次调用真的完成了），
  **不改**。
- **为什么是缺陷**：`lx_finish()` 对普通返回值会把 `rc` 写进 trap 帧 `a0`，而 `a0` 是本次
  调用的第一参数（futex 的 `uaddr`）；同时 `lx_finish()` 还会走「本次调用已完成」的返回路径
  （写返回值、`lx_signal_deliver()` 投信号、`lx_ptrace_exit_hook` / `lx_ptrace_return_hook`
  停点）。阻塞尾部这次调用其实**还没结束**——`arkrtos_port_svc_restart()` 已把 ERA 退回
  `syscall` 指令，任务醒来后从用户态重放同一次调用。写 `a0 = 0` 把 `uaddr` 冲成 0，重放只能
  靠各函数已有的「按登记槽认重放」兜底（`lx_futex` 另有一条 `uaddr == 0` 的专门分支，见
  `lx_futex()` 入口注释）把地址与期望值从槽里取回来；信号投递与跟踪停点则会把半截现场当成
  完成态。
- **为什么此前没暴露**：四族函数都有登记槽兜底，QEMU 夹具（symtk 的 `[fork]` futex 段：跨时间片
  WAIT、PI 三档、条件变量 PI 变体、waitv）在 `return 0` 下照样通过——这恰恰说明它是一处
  「有兜底掩盖的约定违反」，不是靠夹具能证伪的。真正的判据落在宿主档：`ck_pending`
  断言「这次调用不写 `a0`」。
- **修法**：8 处 `return 0;` → `return LX_RET_RETRY;`（`(int32)0x7FFFFE00`；`lx_finish` 见到它
  直接 return：不写 `a0`、不投信号、不走 ptrace 返回停点）。各函数已有的登记槽重放识别与
  `lx_futex` 的 `uaddr == 0` 兜底**保留不动**（防御性，宿主用例仍在测它）。
- **为什么改宿主断言**：`kernelsrc/tests/test_linux_abi_host.c` 有 48 条（`ck_ret(c, 0, ...)`
  执行 73 次）断言的是旧语义（阻塞尾回 0 并被写进 `a0`）。语义修对之后这次调用是「挂起、
  不写 `a0`」，断言改为 `ck_pending`；条数不变（`linuxabifutex` 仍 15755 checks），不删不放宽。
  其中 6 条文案里写着「回 0」的一并改成「登记挂起（不写 a0）」。
- **归因更正**：T120 判据 §1.2③ / §4.2 / §4.3、`docs/已知限制.md`/`.en.md` T120 行、路线图
  T120 行、欠账盘点 T120 附注里把这 8 处写成 nanosleep / clock_nanosleep / ppoll 类，实测
  全在 futex 族，已由前一提交 `61a7601` 更正（只改归因文字，不改 T120 §2 判据数值）。

### 1.2 诚实边界

1. **改动范围**：`kernelsrc/src/arkrtos_linux_abi.c`（8 处返回值 + T121 注释）、
   `kernelsrc/tests/test_linux_abi_host.c`（48 条断言 `ck_ret`→`ck_pending`，6 条文案同步）、
   文档（本判据、README 索引 zh/en、已知限制 zh/en、路线图 1 行、欠账盘点 blob 法）。
   不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不 `--update`、不改档位集合。
2. **不改冻结判据数值**：T105–T120 及其他既有文档 §2 原文不动；本批只按 §4 回填读数。
3. **QEMU 不区分新旧**：四族函数有登记槽兜底，`return 0` 与 `LX_RET_RETRY` 在现有 QEMU
   夹具上都能过（symtk `[fork]` futex 段）。QEMU 在本批只作回归证据；语义判据在宿主档
   （`ck_pending`：这次调用不写 `a0`）。
4. **未新增夹具**：本批不新写「futex 等待期间来信号应回 `-EINTR` 而不是被当作完成态投递」
   的 QEMU 夹具；该路径的语义差异只由宿主断言与代码约定保证，如实登记。
5. **只 QEMU，不声称真机**；QEMU 是 L2 证据。
6. **用户 WIP 保护**：未跟踪 214 项历史残留不入提交、不删除；`docs/欠账盘点.md` 走 blob 法；
   逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`。
7. **全量门禁**：本批只跑局部检查（`linuxabifutex` 宿主档、`tools/warn_gate.py`、
   `tools/smp_sym_gate.py`、`check_encoding_eol()`、`check_doc_index()`）；全量 `ci_gate` /
   覆盖率并集按用户许可再跑（本批不跑）。
8. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文
   （README en 行同步）；不用 ASCII 示意图；`docs/Linux二进制100%兼容-口径与路线图.md` 保持 CRLF。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **宿主 futex 档（正向）**：`linuxabifutex` 打印 `LINUX-ABI HOST OK 15755 checks, 0 failed`
   （条数不变）；48 条阻塞尾部断言（执行 73 次）以 `ck_pending` 通过——即阻塞尾这次调用
   不写 `a0`。改断言前必须先看到同一档报 `LINUX-ABI HOST FAIL 73/15755` 且每条都是
   `ret not written`（证明断言确实在测这次语义变更，不是原本就过）。
2. **静态核对**：`arkrtos_port_svc_restart` 之后 25 行内的 `return 0;` 阻塞尾部 8 处清零
   （`grep` 核对）；同函数「被叫醒 / 值变了 / 接手 PI 锁」分支的 `return 0` 原样保留。
3. **QEMU 回归**：`tools/smp_sym_gate.py` 两 profile `SMP-SYM-GATE OK`、`EXIT=0`；串口含
   `[fork] PASS`、futex 跨时间片 `futex multislice WAIT returned 0 after being woken`、
   PI 与 waitv 段读数；零 `FAIL` / `FATAL`。
4. **告警**：`tools/warn_gate.py` 打印 `WARN-GATE OK`（十二条告警选项零告警）。
5. **文档一致性**：§4 回填；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；
   `docs/Linux二进制100%兼容-口径与路线图.md`（CRLF，1 行）；`docs/README.md`/`docs/README.en.md`
   索引；`check_encoding_eol()`、`check_doc_index()` 通过。
6. **提交流程**：冻结提交只含本判据 + 两个 README 索引；实现提交只含实现文件
   （`arkrtos_linux_abi.c`、`test_linux_abi_host.c`）；回填提交含 §4 与其余文档；逐文件
   `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：8 处阻塞尾部 `return 0` → `return LX_RET_RETRY`；宿主 48 条断言改 `ck_pending`。
- 局部验证读数（临时探针，不提交）：`linuxabifutex` 宿主档（改断言前后各一次）、
  `tools/warn_gate.py`、`tools/smp_sym_gate.py`。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；
  `docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现改动

- `kernelsrc/src/arkrtos_linux_abi.c`：8 处阻塞尾 `return 0;` → `return LX_RET_RETRY;`（每处前加两行 T121 注释），
  改后行号：
  - `lx_futex_wait_requeue_pi()`：29394（首次进入尾部）/ 29425（重放尾部）；
  - `lx_futex_pi()`：29698（首次进入尾部）/ 29763（重放尾部）；
  - `lx_futex()`：30067（重放尾部）/ 30134（首次进入尾部）；
  - `lx_futex_waitv()`：30226（重放尾部）/ 30376（首次进入尾部）。
  同函数「真被叫醒 / 值变了 / 接手 PI 锁」分支的 `return 0` 原样保留；各函数登记槽重放识别与
  `lx_futex()` 的 `uaddr == 0` 兜底保留不动。diff 32 行（8 删 + 24 增）。
- `kernelsrc/tests/test_linux_abi_host.c`：48 个唯一消息 / 50 个源码行 `ck_ret(c, 0, "<msg>")` →
  `ck_pending(c, "<msg>")`；其中 6 条文案同步改（「回 0（返回值被重放的那次覆盖）」/「回 0」→
  「挂起（不写 a0）」：futex WAIT、futex LOCK_PI 别人持有、WAIT_REQUEUE_PI、T15f waitv、
  T73 K2 FUTEX_WAIT、T73 K3 futex_waitv）。条数不变（`linuxabifutex` 仍 15755 checks），不删不放宽。
  diff 100 行（50 删 + 50 增）。

### 4.2 读数

1. **基线（改动前工作树）**：`linuxabifutex` 宿主档 `LINUX-ABI HOST OK 15755 checks, 0 failed`。
2. **反假绿（改 8 处源码、未改断言）**：同一档 `LINUX-ABI HOST FAIL 73/15755`，73 条全为
   `ret not written`（对应 48 个唯一消息、50 个源码行：其中「T86: futex WAIT 登记成功」1 行循环执行 24 次，
   「futex 再登记一次等待」「futex CMP_REQUEUE 前置：再登记一个等待者」各 2 行）——证明断言确实在测本次语义变更。
3. **改断言后**：`CASE linuxabifutex rc=0 checks=LINUX-ABI HOST OK 15755 checks, 0 failed nfail=0`（条数不变）。
4. **静态核对**：`arkrtos_port_svc_restart(` 之后 25 行内 `return 0;` 8 处清零；全文件仅剩 1 处命中
   `lx_sn_ioctl`（现 5664 行，`LX_SEC_IOC_NOTIF_RECV` 拿到通知后写用户缓冲成功的正常返回，其 restart
   分支本身已是 `return LX_RET_RETRY`，不是阻塞尾，不改）；8 处 T121 注释齐全。
5. **QEMU 回归**：`tools/smp_sym_gate.py` 两 profile `SMP-SYM-GATE OK`、`EXIT=0`（profile1 end tick=2019、
   profile2 end tick=4121、`[lxkill] group exit victims=1 waited=1 skipped=0`；完整档夹具断言 `[fork] PASS`
   与 futex multislice/PI/waitv 读数齐全，串口零 `FAIL`/`FATAL`）。
6. **告警**：`tools/warn_gate.py` `WARN-GATE OK`（322 个宿主可编 TU，十二条告警选项零告警）、`EXIT=0`。
7. **文档检查**：回填后 `check_encoding_eol()`、`check_doc_index()` 均通过（局部检查，未跑全量 `ci_gate`）。

### 4.3 提交、工作区与未达成项

- **提交链**（均逐文件 `git add`、只推 `origin master`）：`61a7601`（T120 归因修正：8 处属 futex 族）、
  `6a574ea`（T121 起批冻结：本判据 + `docs/README.md`/`docs/README.en.md` 索引行）、
  `49edf79`（T121 实现：源码 8 处 + 宿主 48 条断言）、回填提交（本 §4 + 已知限制 zh/en + 路线图 1 行 +
  欠账盘点 blob 法）。
- **工作区**：回填提交只含上述 5 个文档文件；214 项历史未跟踪残留原样保留、不入提交、不删除。
- **未达成项 / 边界**：① 未新增「futex 等待期间来信号应回 `-EINTR`」QEMU 夹具，该路径语义只由宿主断言与
  代码约定保证；② QEMU 夹具不区分新旧（四族函数有登记槽兜底，改前改后都过），语义判据在宿主档 `ck_pending`；
  ③ 本批未跑全量 `ci_gate` 与 13 档覆盖率并集（待用户许可；并集沿用 T118：24252/24647 = 98.3974%、未覆盖 395 行）；
  ④ 只 QEMU L2 证据，不声称真机。

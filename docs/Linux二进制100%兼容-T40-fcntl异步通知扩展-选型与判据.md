# T40：fcntl 异步通知扩展——F_SETOWN_EX / F_GETOWN_EX / F_SETSIG / F_GETSIG（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

U-29（`ARKRTOS_USE_LINUX_SIGIO=1`）只认 `F_SETOWN`/`F_GETOWN` 两条老命令，Linux 的
`F_SETOWN_EX(15)`/`F_GETOWN_EX(16)` 与 `F_SETSIG(10)`/`F_GETSIG(11)` 目前落到
`lx_fcntl` default 分支回 `-EINVAL`（Linux 对这四个命令都认真支持，不回 `EINVAL`）。
本批把四条做成**受限真实现**：在既有 `s_ofd[]` 打开文件描述里补 `owner_type` 与
`sigio_signo` 两格，`F_SETOWN_EX`/`F_GETOWN_EX` 按 `struct f_owner_ex{int type; int pid}`
读写主人类型与 pid，`F_SETSIG`/`F_GETSIG` 读写异步通知信号号（0 = 默认 `SIGIO(29)`），
管道可读时的 SIGIO 投递改用该 OFD 登记的信号号并同步改 `si_code=POLL_IN`/`si_band`/`si_fd`
的细节。不改号表、不改既有 `F_SETOWN`/`F_GETOWN` 语义、不动用户 WIP 文件。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

| 候选 | 现状 | 本批判定 | 理由 |
|------|------|---------|------|
| `F_SETOWN_EX(15)` | `lx_fcntl` default → `-EINVAL` | **改（真实现）** | Linux asm-generic 标准命令，内核永远支持；按 `fs/fcntl.c f_setown_ex()` 判序（结构体 `-EFAULT` → type 白名单 `-EINVAL` → pid 非负检查 → 存主人与类型） |
| `F_GETOWN_EX(16)` | default → `-EINVAL` | **改（真实现）** | 与 `F_SETOWN_EX` 成对；按 `f_getown_ex()`：无主人回 `{type=0,pid=0}`，有主人回登记类型与 pid；控制台本体同样写 `{0,0}` 并做 `-EFAULT` 检查 |
| `F_SETSIG(10)` | default → `-EINVAL` | **改（真实现）** | Linux 按 `arg < 0 \|\| arg > _NSIG` → `-EINVAL`，0 = 默认 `SIGIO`；本层信号只到 31（`LX_NSIG=32`，无实时信号），故 honest 接受 0..31，>31 或负数 `-EINVAL`（边界见 §1.2） |
| `F_GETSIG(11)` | default → `-EINVAL` | **改（真实现）** | 回读该 OFD 的异步通知信号号（0 = 默认 29） |
| `F_SETOWN(8)`/`F_GETOWN(9)` | U-29 既有 | **语义不动，补记类型** | `F_SETOWN` 仍 0=自己、正数=任务号、负数（进程组）`-EINVAL`+计数、不校验存活；成功时把 `owner_type` 记为 `F_OWNER_PID(1)`；`F_GETOWN` 仍只回 pid |
| 异步通知投递路径 | `lx_async_notify_pipe` 硬编码 29 | **改（跟随 OFD 信号号）** | `signo = sigio_signo ? sigio_signo : 29`；`lx_sig_send(owner, signo, SI_USER)` 与 `lx_sig_detail(slot, signo, POLL_IN, 0, fd)` 用同一个信号号；默认 0 时与 U-29 逐位一致 |
| 无 SIGIO 档（`ARKRTOS_USE_LINUX_SIGIO=0`） | 四条 default `-EINVAL` | **不动** | 与既有 `F_SETOWN` 同一条编译开关边界：SIGIO 关档时不定义这些 cmd，仍 `-EINVAL` |

### 1.2 诚实边界

1. **只随 `ARKRTOS_USE_LINUX_SIGIO=1` 档编译**：关档仍 default `-EINVAL`（与 U-29
   的 `F_SETOWN`/`F_GETOWN` 同一取舍）。
2. **`struct f_owner_ex` 固定 8 字节**：`int type` @0 + `int pid` @4；ILP32 与 LP64
   布局相同（`__kernel_pid_t` 两边都是 32 位 int），没有 32/64 位差异。
3. **主人类型只真区分 TID / PID 两个存储值，行为等价**：本层只有一个 pid 命名空间、
   没有线程组与任务组区分，`F_OWNER_TID(0)` 与 `F_OWNER_PID(1)` 都存同一个任务号，
   `F_GETOWN_EX` 原样回存进去的类型；`F_OWNER_PGRP(2)` 本层没有进程组 →
   `-EINVAL` 并计入 `s_sigio_pgrp_refused`（与 `F_SETOWN` 负参数同口径），不假装登记。
4. **不校验主人存活**：`pid > 0` 原样登记（与 U-29 `F_SETOWN` 同口径，允许先设主人
   再建任务）；投递时 `lx_sig_send` 找不到主人自己丢掉；`pid < 0` → `-EINVAL`
   （本层 pid 只认非负任务号；Linux 的 `find_vpid(负)` 回 `-ESRCH`，此处按本层口径
   明说差异）。
5. **`F_SETOWN_EX(..., pid=0)` 清主人**：`owner=0`、`owner_type=F_OWNER_TID(0)`；
   对无主人 fd 的 `F_GETOWN_EX` 回 `{0,0}`（与 Linux `f_getown_ex` 同义）。
6. **控制台本体（0..2 无别名，`idx=-1`）**：`F_SETOWN_EX`/`F_SETSIG` 无槽可写 →
   `-EINVAL`；`F_GETOWN_EX` 写 `{0,0}`（坏指针仍 `-EFAULT`）、`F_GETSIG` 回 0。
7. **信号号范围**：`F_SETSIG` 只接受 `0..31`（`LX_NSIG=32`），0 = 默认 `SIGIO(29)`；
   32..64（实时信号）与负数 `-EINVAL`——本层信号子系统明确不做实时信号，收下存着
   发不出去就是假成功；`F_GETSIG` 原样回存的值。
8. **自定义信号只改变“发哪个号”**：`si_code=POLL_IN`、`si_band=0x41`、`si_fd` 与
   U-29 相同；仍只在“管道变可读（含 EOF）”时发一次，没有 `POLLOUT` 通知，也没有
   边缘去重；`F_SETSIG` 的自定义信号走普通信号投递（无实时排队）。
9. **共享粒度是 OFD**：`owner`/`owner_type`/`sigio_signo` 都在 `s_ofd[]` 条目里，
   `dup`/`dup2`/`dup3`/`F_DUPFD`/`fork` 继承/`pidfd_getfd`/`SCM_RIGHTS` 共享同一份
   （T38 已建立）；最后一份 close 才回收。
10. **全量 reset 清两格**：`arkrtos_linux_abi_reset()` 把 `s_ofd[]` 整表清零
    （含 `owner_type`/`sigio_signo`），`s_sigio_pgrp_refused` 清零。
11. **不改动不在本批的 `F_SETLEASE`/`F_GETLEASE`**：仍 `-EINVAL`；不动记录锁/flock
    与 SIGIO 之外的信号语义。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - fcntl 命令号区：新增 `LX_F_SETSIG(10)`/`LX_F_GETSIG(11)`/`LX_F_SETOWN_EX(15)`/
    `LX_F_GETOWN_EX(16)` 与 `LX_F_OWNER_TID(0)`/`LX_F_OWNER_PID(1)`/`LX_F_OWNER_PGRP(2)`；
  - `lx_ofd_t`：新增 `uint8 owner_type`、`uint8 sigio_signo`；`lx_ofd_alloc` 清零两格；
  - `lx_fd_owner_cmd`（SIGIO 段内）：`F_SETOWN` 补记 `owner_type=F_OWNER_PID`；
    新增 `lx_fd_owner_ex_cmd`（F_SETOWN_EX/F_GETOWN_EX）与 `lx_fd_setsig_cmd`
    （F_SETSIG/F_GETSIG）；
  - `lx_fcntl` switch：SIGIO 档内新增四个 case；
  - `lx_async_notify_pipe`：信号号改用 `ofd->sigio_signo`（0 回退 29），
    `lx_sig_send` 与 `lx_sig_detail` 同号。
- `kernelsrc/tests/test_linux_abi_host.c`：在 `t_async_io` 后新增 `t_t40()`（SIGIO 档
  `#if` 包裹）并接入 `main`。

## 2. 判据

### 2.1 正向判据（全部要兑现）

1. 常量/结构体路由：`F_SETOWN_EX`/`F_GETOWN_EX` 在 SIGIO 档不再回 `-EINVAL`，
   `F_SETSIG`/`F_GETSIG` 同理；`F_SETOWN_EX` 写法与 `F_GETOWN_EX` 读法自洽。
2. 参数面：`F_SETOWN_EX` arg=0 / 窗口外 → `-EFAULT`；type=3/0xFFFFFFFF → `-EINVAL`；
   type=`F_OWNER_PGRP(2)` → `-EINVAL` 且计入 `s_sigio_pgrp_refused`、主人不变；
   pid=-1 → `-EINVAL`、主人不变；`F_GETOWN_EX` arg=0 / 窗口外 → `-EFAULT`；
   `F_SETSIG` 负值（`(unsigned long)-1`）/ 32 / 64 → `-EINVAL`、信号号不变。
3. 默认态：无主人 fd 上 `F_GETOWN_EX` 写 `{0,0}` 且返回 0；`F_GETSIG` 返回 0；
   控制台本体 `F_SETOWN_EX`/`F_SETSIG` → `-EINVAL`，`F_GETOWN_EX` 写 `{0,0}`，
   `F_GETSIG` 返回 0。
4. 写入/回读闭环：`{F_OWNER_TID,0}`、`{F_OWNER_PID,0}`、`{F_OWNER_TID,99}`、
   `{F_OWNER_PID,42}` 逐组 `F_SETOWN_EX` 回 0 → `F_GETOWN_EX` 回填相同 type/pid；
   `F_GETOWN` 同步回 pid；`pid=0` 清成 `{0,0}`。
5. 旧命令补类型：`F_SETOWN(fd, 0)` 后 `F_GETOWN_EX` 回 `{F_OWNER_PID, current}`；
   `F_SETOWN(fd, 99)` 后回 `{F_OWNER_PID, 99}`；`F_SETOWN(fd, -7)` 仍 `-EINVAL` +
   类型不变。
6. `F_SETSIG`/`F_GETSIG` 闭环：设 0/10/29/31 各回 0、`F_GETSIG` 读回同值；
   设 0 后投递信号号回默认 29。
7. 共享语义：`dup` 副本上 `F_SETOWN_EX`/`F_SETSIG` 写入，原 fd（及反向）立刻读到；
   `fork` 继承槽在 FORK 档共享同一 OFD 的 owner/type/sigio_signo（沿用 T38 的 OFD
   共享断言）。
8. 投递跟随信号号：管道读端设 `{F_OWNER_TID, self}` + `O_ASYNC`，`F_SETSIG(10)`
   后写端写入 → 待投递信号 10（`SIGUSR1`）铺帧、`si_signo=10`、`si_code=POLL_IN`、
   `si_band=0x41`、`si_fd=最小 fd`；未设 `F_SETSIG` 时仍投 29（U-29 回归）。
9. `F_SETSIG(0)` 回退：先设 10 投一次后设 0，下一节 fresh 管道写 → 投 29。
10. 不影响的既有断言：U-29 `t_async_io` 全段回归通过；非 SIGIO 档（default/socket/64）
    四条命令仍 default `-EINVAL`（反假绿第 10 条用源码/行为双验）。
11. 错误路径不丢主人：`F_SETOWN_EX` 坏结构体/坏 type/坏 pid/`F_SETSIG` 坏信号号
    被拒后，原 owner/type/sig 保持原值（逐条读回）。
12. 重置：`arkrtos_linux_abi_reset()` 后 `F_GETOWN_EX` 回 `{0,0}`、`F_GETSIG` 回 0；
    多次 fresh 复用无残留。
13. 资源与上限：管道对象、fd 表、OFD 表容量断言回归通过（不新增表）；控制台
    本体与坏 fd（`-EBADF`）的既有判序不变。
14. 构建/门禁：SIGIO 档（`-DARKRTOS_USE_LINUX_SIGIO=1`）编过且 `t_t40` 全绿；
    default/socket/64/fork/组合档 host checks 只增不减、0 failed；组合档
    `-Wall -Wextra` 零告警；`linux_abi_gate`/`warn_gate`/`icount_stack_gate` 全绿
    （按用户指示不跑全量 `ci_gate`/`coverage_gate`，覆盖率基线 97.60 不改）。

### 2.2 反假绿判据（任一成立即本批不算过）

1. `F_SETOWN_EX`/`F_GETOWN_EX` 只在测试自建对象上自洽、真实 fd 上仍回 `-EINVAL`。
2. `F_GETOWN_EX` 永远回 `{0,0}` 或忽略 `type`，测试只断言 pid。
3. `F_OWNER_PGRP` 被悄悄当成自己/pid 接受（应 `-EINVAL` + 计数且主人不变）。
4. `F_SETOWN_EX` 收下负 pid 或把负 pid 截断成正值。
5. `F_SETSIG` 接受 32..64（实时信号）却没真正投递对应号；或只存不发。
6. 投递路径仍硬编码 29，`si_signo` 与 `lx_sig_send` 用的号不一致（只改一处）。
7. `F_SETOWN_EX`/`F_SETSIG` 只改本 fd 槽副本，不写共享 OFD（dup/fork 后不同步）。
8. 错误分支先改主人/信号号再报 `-EINVAL`/`-EFAULT`（半截状态）。
9. `F_GETOWN_EX` 控制台下不检查 `-EFAULT`，或根本不写 `{0,0}`。
10. 关档（`ARKRTOS_USE_LINUX_SIGIO=0`）下把四条误实现成成功或改坏既有 `-EINVAL`。
11. `reset` 不清 `s_ofd[]`/`s_sigio_pgrp_refused`，导致下一次 fresh 读回上次的主人。
12. 只为过断言在测试里直接写内部表/绕过 syscall 入口，或改既有 U-29 断言迁就实现。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`（四命令 + OFD 两格 + 投递跟随信号号）
- `kernelsrc/tests/test_linux_abi_host.c`（`t_t40()` + `main` 接线）
- `docs/Linux二进制100%兼容-口径与路线图.md`、`docs/已知限制.md`
- 本文件

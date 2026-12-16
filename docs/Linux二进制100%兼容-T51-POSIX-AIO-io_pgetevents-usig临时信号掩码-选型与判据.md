# T51：POSIX AIO `io_pgetevents`/`io_pgetevents_time64` 第 6 参 `usig` 临时信号掩码（选型与判据，起批前冻结）

日期：2026-12-16　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

T50 把 `io_getevents`/`io_pgetevents`/`io_pgetevents_time64` 做成按 `min_nr`
与 `timeout` 真实等待的版本，但第 6 参 `usig` 仍沿用 T9 口径「只按形状不
解析」。本批按 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）
实测与 v6.18 `fs/aio.c` / `kernel/signal.c` 源码核对，把 `usig` 做成真正的
临时信号掩码：`usig` 指向 `struct __aio_sigset { sigmask; sigsetsize; }`，
首次进入按 Linux 判序（timeout 读 → usig 结构体拷贝 → 非 NULL sigmask 的
sigsetsize 校验与 sigset 拷贝 → ctx 查找 → 参数校验）后在等待期间换用这份
掩码（替换而非 OR，KILL/STOP 位丢弃），返回前（任何路径）恢复原掩码；等待
期间被 usig 遮住的待投递信号不打断等待，被 usig 解屏蔽的待投递信号立即
`-EINTR`；同时订正 T50 的 2 处旧口径（`got==0` 且有未屏蔽待投递信号时
`-EINTR` 优先于非阻塞/到期/`min0 nr0`；T50 判据 12 的 `usig=0x1234`）。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

WSL 6.18 实测读数（探针 `probe1.c`～`probe5.c`，LP64，用户 `xw`；AIO 号
自己包 syscall，x86_64 上 `io_pgetevents=333`；本层目标号
`io_pgetevents=292`、`io_pgetevents_time64=416`）：

| 用例 | WSL 6.18 实测 | 本层现状（T50） | 本批判定 |
|------|---------------|----------------|---------|
| `usig` 结构体可读字节 <16（1..15） | `-EFAULT` | 不读 usig | **做成真实现（按 `sizeof(struct __aio_sigset)` 拷）** |
| `usig` 结构体可读 >=16 且全 0 | `0` | 0 | **同** |
| `usig={NULL,0}` / `{NULL,8}` | `0` | 0 | **同（sigmask=NULL 不检查 sigsetsize）** |
| `usig={b1,4}` / `{b1,16}` | `-EINVAL`(22) | 不校验 | **做成真实现（`sigsetsize != 8` → -EINVAL）** |
| `usig={b1,8}` | `0` | 0 | **同** |
| `usig={badptr,8}` | `-EFAULT`(14) | 不读 | **做成真实现** |
| `usig=0x1234`（坏结构体指针） | `-EFAULT` | 不解析、不报错 | **做成真实现（旧断言订正 1 处）** |
| 坏 timeout + `{b1,4}` | `-EFAULT`（timeout 先于 usig） | timeout 先读 | **保持并补 usig 判序** |
| `ctx=0` + `{badptr,8}` | `-EFAULT`（usig 拷贝先于 ctx 查找） | `-EINVAL` | **做成真实现** |
| `ctx=0` + `{NULL,0}` | `-EINVAL`（ctx 校验） | `-EINVAL` | **同** |
| `ctx=0` + `{b1,4}` | `-EINVAL`（`set_user_sigmask` 校验也先于 ctx） | `-EINVAL` | **同** |
| M1 当前空掩码，usig 屏蔽 SIGUSR1，等待中 50ms 投 USR1，t=250ms | 睡满 250ms 返回 0；返回后 handler 执行（h=1）；返回后掩码恢复原样（0） | 不解析 usig，立即被信号打断 `-EINTR` | **做成真实现（等待中遮住的信号不打断）** |
| M2 当前屏蔽 SIGUSR1 且有 pending，usig=空掩码 | 立即 `-EINTR`(4)，dt=0；handler 执行；返回后掩码恢复（b1=1） | 不解析 usig：当前掩码仍屏蔽，误睡 | **做成真实现（usig 解屏蔽 → -EINTR）** |
| M3 当前屏蔽 SIGUSR1 pending，usig 也屏蔽 SIGUSR1，t=150ms | 睡满 150ms 返回 0；handler 未执行；pending 仍在；返回后掩码恢复（b1=1） | 不解析 usig：当前屏蔽 → 睡满（碰巧同） | **同（靠 usig 替换后的掩码判定）** |
| M4 同 M2 但 `timeout={0,0}`，`min1 nr1` | 仍立即 `-EINTR`；handler 执行；返回后原掩码 | 非阻塞分支直接回 0 | **做成真实现（信号优先于非阻塞，旧口径订正 2 处）** |
| M5 当前屏蔽 SIGUSR2 pending，usig=屏蔽 SIGUSR1（替换而非 OR） | 立即 `-EINTR`（USR2 被解屏蔽）；handler 内掩码 b1=1,b2=1；返回后原掩码（b1=0,b2=1） | 不解析 usig | **替换而非 OR（handler 内掩码差异见边界 1）** |
| M6 当前 b2；`min0 nr1`，usig=b1，t=0 | 返回 0；返回后原掩码 b2 | 0 | **同** |
| P1 当前 b1 pending USR1，usig=空，`min0 nr0` timeout=0 | **`-EINTR`**（不是 0），dt=0，handler 执行，返回后原掩码 b1=1 | `nr==0` 直接回 0 | **做成真实现（信号优先，旧口径订正）** |
| P4 usig 含 SIGKILL 位（`{SIGUSR1,SIGKILL}`） | 不报错；掩码里 KILL 位被丢弃（handler 内 kill=0）；返回后原掩码 | — | **同（`lx_ss_arm` 已有丢弃 KILL/STOP）** |
| P2 有 1 条事件 `min2 nr2 t=200ms` + pending USR1 被 usig=空解屏蔽 | 立即返回 `1`（已取条数，不 `-EINTR`）；data 正确 | T50 有事件先返回 got | **保持（`got>0` 返回已取）** |

设计要点：
- **`struct __aio_sigset` 布局按指针宽度**（与 `LX_ABI_ILP32` 同一判据）：
  - ILP32：8 字节 `{ u32 sigmask @0; u32 sigsetsize @4; }`；
  - LP64：16 字节 `{ u64 sigmask @0; u64 sigsetsize @8; }`。
  该结构只出现在 `io_pgetevents(292)` / `io_pgetevents_time64(416)` 的第 6 参；
  `io_getevents(4)` 没有 `usig`，不解析第 6 参。
- **sigmask 的宽度与校验**：`sigmask == NULL` 跳过（不检查 `sigsetsize`，
  不切掩码）；非 NULL 时 `sigsetsize != LX_SIGSET_BYTES(8)` → `-EINVAL`；
  再按 8 字节拷贝 sigset，坏指针 `-EFAULT`；KILL/STOP 位由 `lx_ss_arm`
  按既有口径丢弃。
- **首次进入判序**（对齐实测）：
  1) 重放判定（T50 既有）→ 重放**不重读** timeout 与 usig（不重新碰用户
     内存，沿用已 armed 的掩码）；
  2) 首次路径：读 timeout（`-EFAULT` 先于一切）→ `usig` 非 0 时拷结构体
     （坏指针 `-EFAULT`）→ `sigmask` 非 0 时校验 `sigsetsize`（`-EINVAL`）
     并拷 8 字节 sigset（`-EFAULT`）→ ctx 查找（`-EINVAL`）→ min/nr 校验
     （`-EINVAL`）；
  3) 参数校验通过后、判定 pending 之前 `lx_ss_arm(me, mask)`（`sigmask`
     为 NULL 不 arm）；
  4) `nr == 0` 不再直接回 0：看 `lx_sig_pending_unblocked()`，有则
     `-EINTR`，无则 0（P1）；
  5) 扫 pending + 取环。
- **判定顺序（T51 订正后）**：
  1) `got >= min_nr` → 恢复掩码/清等待槽，返回 `got`；
  2) 有未屏蔽待投递信号 `lx_sig_pending_unblocked()` → 恢复/清槽，返回
     `(got > 0) ? got : -EINTR`（P2 实证 `got>0` 返回已取；M4/P1 实证
     `got==0` 时信号优先于非阻塞/到期/`nr==0`）；
  3) 非阻塞（`!inf && ms == 0`）→ 返回 `got`；
  4) 到期（重放且到 deadline）→ 返回 `got`；
  5) 无任务身份 / 端口不能重放（`-EAGAIN`）与 T50 相同；
  6) 登记等待槽并睡 `min(LX_WAIT_SLICE_MS, rem)`，返回 `LX_RET_RETRY`
     （此时**不**恢复掩码，保持 armed 直到某次返回）。
- **恢复掩码**：所有返回路径（错误、非阻塞、`got`、`-EINTR`、`-EAGAIN`、
  到期、拷贝失败）都先 `lx_ss_restore(me)` 再清等待槽；只有
  `LX_RET_RETRY` 重放路径保留 armed 掩码。`lx_ss_restore` 幂等且只对
  armed 的任务生效，对未带 `usig` 的调用是 no-op。
- **清理**：`lx_io_destroy` / `arkrtos_linux_abi_reset` 清等待槽时同步
  `lx_ss_forget`（reset 已清 `s_ss_armed`）；任务退出 `lx_ss_forget` 既有。
- **三处分派**：`LX_SYS_IO_GETEVENTS` 传 `has_usig=0`，`LX_SYS_IO_PGETEVENTS`
  与 `LX_SYS_IO_PGETEVENTS_TIME64` 传 `has_usig=1`。

### 1.2 诚实边界

1. **handler 内看到的掩码与 Linux 有差异**：Linux 在信号打断时保留 usig
   掩码，handler 看到的是 `usig 掩码 | 本信号`，`sigreturn` 后才恢复调用前
   掩码；本层沿用 T32 口径「返回 `-EINTR` 前先 restore」，handler 看到的是
   调用前原掩码。返回后用户观察到的掩码与 Linux 一致（实测 M1/M2/M5/P4
   返回后均恢复原掩码）。不新增独立 `saved_sigmask` 槽。
2. **sigset 宽度统一 8 字节**：`sigsetsize` 只接受 `LX_SIGSET_BYTES(8)`，
   与 `rt_sigprocmask`/`ppoll`/`pselect6`/`epoll_pwait` 口径一致；ARM
   native 临时掩码语义里 `sigset_t` 可能是 4 字节，但本层不按 4 字节接受
   （与既有信号号口径一致，LX_NSIG=32 且固定 8 字节掩码）。
3. **结构体宽度按 ABI 判据**：ILP32 8 字节、LP64 16 字节；宿主
   `ARKRTOS_LX_ABI_FORCE64` 档按 16 字节布局造数据验证偏移与高 32 位为 0。
4. **重放不重读 usig**：usig 结构体与 sigset 只在首次进入读一次；睡眠期间
   用户改这份内存不影响已 armed 的掩码（T50 的 timeout 同理）。
5. **信号判定只看未屏蔽且会打断的信号**：复用 `lx_sig_pending_unblocked()`
   （排除 blocked、SIG_IGN、默认忽略），与 M3 实测「被 usig 或当前掩码
   遮住的 pending 不打断等待」一致。
6. **`got==0` 信号优先是对 T50 口径的订正**：T50 在 `!inf && ms==0` 与到期
   分支直接返回 `got`，未看 pending；Linux 外层 `signal_pending` 在
   `do_io_getevents` 返回 0 时覆盖为 `-ERESTARTNOHAND`（用户态 `-EINTR`）。
   `got>0` 仍返回已取条数（P2 实测）。
7. **旧断言订正 2 处**（见 §2.3）：T50 判据 12 用 `usig=0x1234` 当作
   「不解析不报错」；T50 §1.2 边界 6 写「usig 只做形状校验不解析」。两处
   均按 Linux 对齐订正。
8. **返回路径投递信号**：带 usig 的调用若带信号返回 `-EINTR`，恢复掩码后
   信号在系统调用返回路径投递（宿主用例用 0x1000 投递不到的 handler 留
   pending 观察）；与 T32 既有机制一致。
9. **不改既有口径**：不改号表、不改 T49 res 掩码、不改 ppoll/epoll_pwait/
   pselect6/rt_sigtimedwait 既有实现、不触碰 17 个用户 WIP 文件。
10. **本批按用户指示不跑全量 `ci_gate`/覆盖率**（留长期目标收尾统一跑），
    只跑八档宿主 + `linux_abi_gate` + `warn_gate` + `icount_stack_gate`。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - `lx_io_getevents`：签名加 `uint8 has_usig`；首次路径加 usig 结构体拷贝
    / sigmask 校验与拷贝，校验通过后 `lx_ss_arm`；所有返回路径
    `lx_ss_restore` + 等待槽清理；`nr==0` 与 `got==0` 的 pending 信号优先；
  - 分派 `LX_SYS_IO_GETEVENTS` / `LX_SYS_IO_PGETEVENTS` /
    `LX_SYS_IO_PGETEVENTS_TIME64` 传 `has_usig`；
  - `lx_io_destroy` 清等待槽时同步 `lx_ss_forget`；reset 既有清
    `s_ss_armed`。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `t_t51`（usig 结构体判序与
  校验 / 临时掩码等待期语义 / 替换而非 OR / KILL 位忽略 / 非阻塞与
  `min0 nr0` 的信号优先 / `got>0` / 返回后掩码复原 / 重放不重读 usig /
  清理），在 `t_t50(&c);` 后接线；订正 T50 判据 12 的 usig 值（见 §2.3）。

## 2. 判据

### 2.1 正向判据（全部要有宿主断言）

1. 判序与结构校验：
   - 坏 timeout + `usig={b1,4}` → `-EFAULT`（timeout 先）；
   - `usig=0x1234` → `-EFAULT`；`usig` 指针指向窗口末尾只够 4 字节 → `-EFAULT`；
   - `usig={NULL,0}` 与 `{NULL,8}` → 正常按无 usig 走（返回 0）；
   - `usig={b1,4}` / `{b1,16}` → `-EINVAL`；`{badptr,8}` → `-EFAULT`；
   - `ctx=0 + {badptr,8}` → `-EFAULT`；`ctx=0 + {NULL,0}` → `-EINVAL`；
   - `ctx=0 + {b1,4}` → `-EINVAL`。
2. usig 结构体宽度与偏移：按 `T_ABI_ILP32` 造 8/16 字节结构（`sigmask` 与
   `sigsetsize` 偏移正确），用 `{b1,8}` 正常生效；`{b1,4}` 必被
   `-EINVAL` 拒掉，证明读的是结构而非直接 sigset。
3. 等待期间遮蔽信号不打断（M1/M3）：当前掩码空、usig 屏蔽 SIGUSR1、
   等待中 `kill` 自己留下 pending USR1，`t=100ms` → 首次 `ck_pending`、
   睡 100ms，推进 `g_ms` 到 deadline 重放返回 `0`（不是 `-EINTR`）；返回后
   用 `rt_sigprocmask(SIG_BLOCK,NULL,old,8)` 读回掩码为原样（SIGUSR1 未屏蔽）。
4. 替换而非 OR（M5）：当前掩码屏蔽 SIGUSR2 且 pending USR2，usig 只屏蔽
   SIGUSR1、`timeout={0,0}` → 立即 `-EINTR`（USR2 被解屏蔽），不睡；
   返回后读回掩码仍为原样（USR2 屏蔽）。
5. 解屏蔽 pending 立即 `-EINTR`（M2/M4/P1）：
   - 当前屏蔽 SIGUSR1 且 pending，usig 为空，`min1 nr1 t=100ms` → `-EINTR`，
     `g_block_calls=0`，返回后掩码恢复（SIGUSR1 仍屏蔽）；
   - 同场景 `timeout={0,0}` → 仍 `-EINTR`（信号优先于非阻塞）；
   - 当前空掩码 pending，usig 为空，`min0 nr0 t=100ms` → `-EINTR`
     （信号优先于 `nr==0`）。
6. KILL/STOP 位忽略（P4）：usig 掩码 = SIGUSR1|SIGKILL，等待中通过
   `rt_sigprocmask(SIG_BLOCK,NULL,...)` 读当前掩码，SIGKILL 位为 0 且
   SIGUSR1 位为 1；返回后恢复原掩码。
7. 重放不重读 usig：首次带合法 usig（空掩码）与 `t=100ms` 登记后，把
   `usig` 内存改成坏指针（或把 sigset 改成遮挡 SIGUSR1），推进到 deadline
   重放 → 返回 `0`（不 `-EFAULT`、不重新切掩码）。
8. `got>0` 不被信号覆盖（P2）：管道读端 POLLIN 提交为 pending 后写 1
   字节，留下未屏蔽 pending 信号，`min1 nr2`（或已有 1 条事件 `min2 nr2`）
   + usig 空 → 返回已取条数（1），不返回 `-EINTR`；事件 data/res 正确。
9. 返回后掩码复原（全路径）：非阻塞/到期/`-EINTR`/`-EAGAIN`/usig 校验
   错误（未 arm）之后读回掩码均等于调用前掩码。
10. `io_getevents(4)` 语义不变：第 6 参非 0 不被解析（不报 `-EFAULT`）；
    `io_pgetevents(292)` 与 `io_pgetevents_time64(416)` 均走 usig 解析与
    临时掩码，两号布局按 `__kernel_timespec`。
11. 重放延续：带 usig 的等待在第一片 `LX_RET_RETRY` 后，掩码保持为 usig
    掩码（用 `rt_sigprocmask` 读回）；`io_destroy`/reset 后无残留 armed。
12. 不回退：T9/T44–T50 既有断言（按 §2.3 订正后）全部通过；八档宿主
    （default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；
    `linux_abi_gate` 14 passed、`warn_gate` 322 TU 零告警、
    `icount_stack_gate` 10 passed。

### 2.2 反假绿判据（防「只改注释不真解析」/「把 usig 当 sigset」）

1. 不拷 `struct __aio_sigset` 而是把 `usig` 直接当 sigset：判据 1/2 的
   `{badptr,8}`、`{b1,4}`、`usig=0x1234` 必红。
2. usig 结构体拷贝/校验放到 ctx 之后：判据 1 的 `ctx=0 + {badptr,8}` /
   `ctx=0 + {b1,4}` 会回 `-EINVAL` 而非 `-EFAULT`/仍 `-EINVAL` 中的
   `-EFAULT` 用例必红。
3. `sigmask==NULL` 也校验 sigsetsize：`{NULL,0}` 必红。
4. usig 与当前掩码做 OR 而非替换：M5（替换）与 M2（解屏蔽）必红。
5. 不调用 `lx_ss_arm` 只判 pending：判据 3 会立即 `-EINTR` 必红；不先
   restore 就返回：判据 3/4/5/9 读回掩码必红。
6. 每个时间片重放时重新读 usig：判据 7 改坏 usig 后重放必红。
7. `got==0` 时不看 pending：判据 5 的三个子用例（非阻塞、`min0 nr0`、
   阻塞）必红。
8. `got>0` 时被信号覆盖为 `-EINTR`：判据 8 必红。
9. KILL 位没丢：判据 6 读回掩码含 SIGKILL 位必红。
10. 只改写 `-EINTR` 判据却让 `nr==0` 永远 `-EINTR`：判据 1/10 正常
    `min0 nr0` 无信号回 0 必红。
11. 在错误路径上未 restore（如 `-EAGAIN`、拷贝失败）：判据 9 必红。
12. 三门禁（`linux_abi_gate`/`warn_gate`/`icount_stack_gate`）全绿；本批
    不跑全量 `ci_gate`/覆盖率（按用户指示留长期目标收尾统一跑）。

### 2.3 旧断言按 Linux 对齐订正（必须记录）

1. T50 判据 12 中 `io_pgetevents(292)` 的 `usig=0x1234` 原被当作「不解析、
   不报错」的形状值；按 Linux 该值是坏结构体指针，首次路径 `-EFAULT`，
   订正为 `usig=0`（另在 T51 新增 `usig=0x1234 → -EFAULT` 断言）。
2. T50 §1.2 边界 6「`usig` 仍只做形状校验不解析」按本批替换为 T51 的
   usig 真实现口径（文档回填时在路线图/已知限制注明）。
3. T50 的 `got==0` 信号优先（非阻塞/到期/`nr==0`）按 Linux 订正为
   `-EINTR`，T50 原有用例若无 pending 信号不受影响；新增 T51 判据 5 覆盖。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`：`lx_io_getevents` 解析 `usig`
  并在等待期临时换掩码、返回全路径恢复、`got==0` 信号优先、分派传
  `has_usig`、清理联动。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t51` 正向/反假绿覆盖 + main
  接线 + T50 判据 12 usig 值订正。
- `docs/Linux二进制100%兼容-T51-POSIX-AIO-io_pgetevents-usig临时信号掩码-选型与判据.md`
  （本文，CRLF-pure）+ `docs/README.md` / `docs/README.en.md` 索引（LF-only）。
- 路线图 §3 / §3.2 新增 T51 行（并更新 §3 标题 / §4 里程碑 / §7 列表）、
  `docs/已知限制.md` 追一条边界。

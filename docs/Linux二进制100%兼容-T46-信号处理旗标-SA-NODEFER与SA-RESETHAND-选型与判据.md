# T46：信号处理旗标 SA_NODEFER 与 SA_RESETHAND 对齐（选型与判据，起批前冻结）

日期：2026-12-15　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

`rt_sigaction(134)` 一直把 `sa_flags` 原样存下、原样读回，但除 `SA_SIGINFO`(4)
与 `SA_ONSTACK`(0x08000000) 外，其余位只是「记着不实现」：进入 handler 时
无条件把当前信号加进屏蔽字、动作装一次永久有效。本批按 asm-generic 的位定义
与 WSL2 Ubuntu 24.04（内核 6.18.58.1-microsoft-standard-WSL2）实测，把两个位
做成真实现：

- **`SA_NODEFER`(0x40000000 = 1<<30)**：进入 handler 时**不**把当前信号加入
  屏蔽字（`sa_mask` 与调用前已有的屏蔽字照旧保留）；`rt_sigaction` 装/读回
  原样。WSL 实测：带 `SA_NODEFER` 装 SIGUSR2，handler 内 `sigprocmask` 查
  自己**未被屏蔽**，handler 内 `raise(SIGUSR2)` 递归进入第二次（maxdepth=2）。
- **`SA_RESETHAND`(0x80000000 = 1<<31)**：投递时把该信号的 handler 重置为
  `SIG_DFL`（0），**flags 位原样保留**（WSL 裸 `rt_sigaction` 查询：装后
  `handler=0x… flags=0x84000000`，进 handler 时 `handler=nil flags=0x84000000`，
  交付后仍 `handler=nil flags=0x84000000`；`0x04000000` 是 libc 加的
  `SA_RESTORER`）；第二次投递走默认动作——WSL 实测 `SA_RESETHAND` handler 内
  再 `raise` 同一信号，进程被该信号杀死（退出码 10），证明**重置发生在 handler
  执行之前**；带 `SA_RESETHAND` 的单次投递里 handler 内查 `blocked_self=1`
  （阻塞规则不变）。
- 组合 `SA_NODEFER|SA_RESETHAND`：handler 内再 `raise` 仍是默认动作杀进程
  （重置先于 handler 体），不被递归保护救回。
- 其余位（`SA_RESTART` 等）仍按原样存回、不实现，写进已知限制；不改号表，
  不动用户 WIP 文件。

## 1. 选型：候选清单与判定

### 1.1 候选逐条判定

| 候选 | 现状 | 本批判定 | 理由 |
|------|------|---------|------|
| `SA_NODEFER`(1<<30) 自动屏蔽 | `lx_sig_install` 无条件 `s_sig_blocked |= lx_sig_bit(sig)` | **做成真实现** | 仅当 `(sa->flags & LX_SA_NODEFER) == 0` 才并入本信号位；`sa_mask` 与 `s_sig_blocked` 原有位照旧并入；`rt_sigaction` 读回原值不掩 |
| `SA_RESETHAND`(1<<31) 一次性动作 | 照原样记，handler 永久有效 | **做成真实现** | `lx_sig_install` 全部寄存器写成功后、`ARKRTOS_SVC_RET` 之前把 `s_sig[sig].handler = LX_SIG_DFL`；`flags`/`restorer`/`mask` 保持不动（WSL 实测内核 flags 位仍在） |
| 交付失败时是否重置 | 无此语义 | **不重置** | 帧铺不下、handler 指令取不到、寄存器写失败都走「pending 位放回去、返回 0」——未进入 handler 就不该消耗一次性动作；与 Linux `setup_rt_frame` 失败后强杀不同，如实记边界 |
| `SA_SIGINFO`(4) 组合 | 已实现（三参） | **保持** | 与两个新位正交；重置 handler 不改 flags，三参约定仍由 flags 决定 |
| `SA_ONSTACK`(0x08000000) 组合 | 已实现（备用栈铺帧） | **保持** | 与两个新位正交；WSL 只做源码位定义佐证 |
| `SA_RESTART`(0x10000000) | 照原样存不实现 | **仍不做** | 本层阻塞是 100 ms 时间片重放，不是内核可重启点；写进已知限制，不假装修复 |
| 未知 flags 位 | 原样存回 | **保持** | Linux 也不对未知位 `-EINVAL`；继续「存而不执行」 |
| `rt_sigreturn` 恢复屏蔽字 | 装回 `saved_blocked` | **保持** | 帧头存的是投递前的整份屏蔽字；`SA_NODEFER` 只影响 handler 期间的屏蔽字，返回后照旧复原 |
| 再次投递默认动作 | 既有默认动作表（结束任务 128+signo / 忽略） | **保持** | `SIG_DFL` 再投递不新增动作；宿主用例验证第二次投递不再进 handler |
| 号表/其他号 | 不变 | **不动** | 本批只动 `rt_sigaction` 旗标语义 |

### 1.2 诚实边界

1. **只实现 `SA_NODEFER` 与 `SA_RESETHAND` 两个位**；`SA_RESTART` 仍不实现
   （照原样存回、不重试被打断的系统调用），`SA_ONESHOT` 别名也不另设。
2. **重置时机**：Linux 在 `dequeue_signal` 之后、`setup_rt_frame` 之前重置
   handler，若帧建立失败会强杀进程；本层在 `lx_sig_install` 全部寄存器写成功
   后才重置，此前任何一步失败都保持原 handler 并把 pending 位放回去重试——
   不丢信号，也不提前消耗一次性动作。
3. **`SA_RESETHAND` 只重置 handler**（置 0/SIG_DFL），不清 flags 里的位、不动
   restorer/mask——与 WSL 实测的 `flags=0x84000000` 保持一致。
4. **`SA_NODEFER` 只影响「本信号是否自动屏蔽」**：不改变 `sa_mask`、不解除
   调用前已有的屏蔽字；嵌套递归深度受用户栈/帧空间与端口对重入的实际约束，
   本层不另设深度计数器。
5. **单步投递模型不变**：一次系统调用返回前只投一个未屏蔽信号；`rt_sigreturn`
   返回用户态后若有 pending，下一次系统调用退出点再投（没有即时抢占用户态）。
6. **两套 `sigaction` 布局共用同一份 `flags` 语义**：LP64 头里 flags 在第二个
   机器字，ARM EABI 在偏移 12 的 4 字节字；两个位在 32 位字里都能表示，
   实现共用，完整断言在 LP64 宿主档（ARM 档跑同一套编译，未另写旗标用例，
   如实注明）。
7. **handler 是 `SIG_IGN`/`SIG_DFL` 时**不存在交付，`SA_RESETHAND` 无可重置，
   行为不变（默认动作/忽略照旧）。
8. **默认动作仍是本层既有语义**：终止任务用退出码 `128+signo`（不是真信号
   死亡状态）；`SIGPIPE` 等仍是先回 `-EPIPE` 再置 pending，本批不改。
9. **未做 `sigaction` 的 `SA_EXPOSE_TAGBITS` 等新位**：未知位原样存回，不拒
   也不执行（与现有口径一致）。
10. **WSL 实测只作语义核对**：`SA_NODEFER` 递归、`SA_RESETHAND` 重置两种情形
    在 LP64 WSL 上实测，源码以 asm-generic 位定义与既有引用为准，未抓内核
    源码，如实注明。

### 1.3 代码位置

- `kernelsrc/src/arkrtos_linux_abi.c`：
  - 常量：`LX_SA_NODEFER (1UL << 30)`、`LX_SA_RESETHAND (1UL << 31)`（紧邻
    `LX_SA_ONSTACK`）；
  - `lx_sig_install`：本信号位并入屏蔽字改成条件（`SA_NODEFER` 不并入，
    `sa_mask` 照旧并入）；全部 `arkrtos_port_svc_set_user_reg` 与 `ARKRTOS_SVC_RET`
    成功后，若带 `SA_RESETHAND` 则把 `s_sig[sig].handler = LX_SIG_DFL`；
  - 信号段顶部与 `LX_SA_ONSTACK` 处注释同步更新（去掉「SA_NODEFER /
    SA_RESETHAND 不实现」的旧说法，保留 `SA_RESTART` 边界）。
- `kernelsrc/tests/test_linux_abi_host.c`：新增 `static void t_t46(t_ctx *c)`
  （在 `t_t45` 之后、`#endif /* ARKRTOS_LINUX_ABI_ARM_EABI != 1 */` 之前），
  `main` 中 `t_t45(&c);` 后接线。

## 2. 判据

### 2.1 正向判据（全部要有宿主断言）

1. `rt_sigaction` 装 `SA_NODEFER` 后读回 `flags` 仍含 `1<<30`（不丢位）。
2. 带 `SA_NODEFER` 装 SIGUSR2，投递一次：`era` 指向 handler、`a0 = 12`、
   屏蔽字查回不含 `1<<(12-1)`。
3. 不带 `SA_NODEFER` 装 SIGUSR2，投递一次：屏蔽字查回**含** `1<<(12-1)`
   （旧行为不回归）。
4. `SA_NODEFER | sa_mask(bit for SIGUSR1)`：投递后屏蔽字含 `sa_mask` 位但
   不含自身位（两件事互不覆盖）。
5. 带 `SA_RESETHAND` 装 SIGUSR2，投递一次后 `rt_sigaction` 查询：`handler=0`、
   `flags` 仍含 `1<<31`；`restorer`/`mask` 原样。
6. 带 `SA_RESETHAND` 再投第二次同一信号：不再进 handler，按默认动作结束任务
   （`ret`/任务退出语义与既有默认动作一致），不写 `era` 指向旧 handler。
7. `SA_RESETHAND|SA_NODEFER` 组合：一次投递后 handler 重置、屏蔽字不含自身位。
8. `SA_SIGINFO|SA_NODEFER`：仍三参（`a1` 指向 siginfo、`a2` 指向 ucontext）、
   `a0 = 信号号`、屏蔽字不含自身位；`SA_SIGINFO|SA_RESETHAND` 同样重置。
9. `rt_sigreturn` 装回快照后屏蔽字恢复成投递前那份（`SA_NODEFER` 分支不破坏
   恢复语义）。
10. 交付失败路径（端口无写寄存器能力/帧铺不下）时：handler 不被重置、pending
    位保留，重新查询 `rt_sigaction` 仍是原 handler。

### 2.2 反假绿判据（防「只记 flags 不干活」）

1. 如果只在 `rt_sigaction` 存读 flags 而不改 `lx_sig_install`：判据 2、5 必红。
2. 如果把 `SA_NODEFER` 实现成「整个屏蔽字都清掉」：判据 4（sa_mask 位还在）
   与判据 9（rt_sigreturn 完全恢复）会暴露。
3. 如果 `SA_RESETHAND` 在帧建立/校验前就重置：判据 10（失败后 handler 仍在）
   必红。
4. 如果 `SA_RESETHAND` 顺手清了 flags 位：判据 5（查询 flags 仍含 1<<31）必红。
5. 如果重置发生在 handler 返回之后：判据 6（第二次投递已走默认动作、不进
   handler）与 WSL 实测不符，宿主第二次投递的断言必红。
6. 如果 `SA_RESETHAND` 只重置 handler、没重置默认动作处理：判据 6 看
   「第二次投递不会再把 `era` 写到旧 handler」而不是只查一个计数。
7. 如果 `SA_NODEFER` 误把 SIGKILL/SIGSTOP 也放开：屏蔽字的 KILL/STOP 掩码
   收尾逻辑不得删除，既有信号用例仍须全过。
8. 非 ARM 档与 ARM 档都必须编过（共享同一份实现，不允许 `#if` 只改一档）。
9. 既有 `SA_ONSTACK`/signal 用例（t_sig_extra 等）必须回归全过，不能因为
   改了 `lx_sig_install` 屏蔽字行而破。
10. 新用例不得只调内部状态：必须经 `call(c, T_NR_RT_SIGACTION, ...)` /
    `T_NR_KILL` / `T_NR_RT_SIGPROCMASK` / `T_NR_RT_SIGRETURN` 入口走真实分派。
11. 断言用显式位常量（`1u << (sig-1)`、`1UL<<30`、`1UL<<31`），不把整个
    屏蔽字硬编码成某个数，避免别的位变动造成假绿/假红。
12. 八档（default/socket/64/fork/组合/sigio/sigio_socket/sigio_64）0 failed；
    只允许组合/SIGIO 档 62 条 `ARKRTOS_IMAGE_SIGN_KEY redefined` 噪音。

## 3. 交付物

- `kernelsrc/src/arkrtos_linux_abi.c`：两个位真实现 + 注释。
- `kernelsrc/tests/test_linux_abi_host.c`：`t_t46` 正向/反假绿覆盖 + main 接线。
- `docs/Linux二进制100%兼容-T46-信号处理旗标-SA-NODEFER与SA-RESETHAND-选型与判据.md`
  （本文）+ `docs/README.md` / `docs/README.en.md` 索引。
- 路线图 §3.2 新增 T46 行（并更新 §3 标题/§4 里程碑/§7 列表）、
  `docs/已知限制.md` 追一条边界。

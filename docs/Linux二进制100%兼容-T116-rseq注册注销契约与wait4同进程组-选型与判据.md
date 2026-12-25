# T116：rseq 注册/注销契约对齐 Linux 6.6 + `wait4(pid == 0)` 同进程组 + fork 继承父生效 pgid/sid（选型与判据，起批前冻结）

日期：2026-12-25　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按用户指令「继续，看下现在还剩下哪些欠账，决定开 T116」，把 T115 §1.2 第 2、3 条两条**偏差契约**收回成 Linux 真语义，并修掉一条 fork 继承缺口：(A) `lx_rseq()` 对齐 Linux 6.6 `kernel/rseq.c`——每槽多记 `len`/`sig`，`flags == RSEQ_FLAG_UNREGISTER` 要求已注册且 `area`/`len`/`sig` 全匹配（`sig` 不符 `-EPERM`），成功时按 `rseq_reset_rseq_cpu_node_id()` 写回 `cpu_id_start = 0`、`cpu_id = 0xFFFFFFFF`、`node_id = 0`、`mm_cid = 0`（写失败 `-EFAULT` 且不清登记）后清登记返 0；已注册再注册 `area`/`len` 不符 `-EINVAL`、`sig` 不符 `-EPERM`、全同 `-EBUSY`；`rseq(NULL, 32, 0, 0)` 未注册返 0（Linux 同形）、已注册 `-EINVAL`；未注册注册要求 `len >= 32` 且 32 字节对齐（`len == 20` 旧结构仍拒，登记为边界）；(B) `lx_wait4()` 的 `pid == 0` 改为按调用者生效 pgid 匹配（与 `lx_waitid` 的 P_PGID 同口径）；(C) `lx_proc_fork_child()` 在父无槽（`pslot < 0`）时也让子继承 `parent` 作为生效 pgid/sid（否则子 `eff_pgid` 退化成自己、`wait4(0)` 与 `getpgid` 都错）。先冻结本判据推 gitee，再实现、局部验证、回填。

## 1. 选型

### 1.1 逐条选型依据

- **A. rseq 注册/注销契约对齐 Linux 6.6（只读复核 HEAD `7af5fd3`；Linux 源码为 6.6 `kernel/rseq.c`）**：
  - `kernelsrc/src/arkrtos_linux_abi.c` 13119–13132 行：常量 `LX_RSEQ_BYTES (32u)`、`LX_RSEQ_ALIGN_MASK (0x1FUL)`、`LX_RSEQ_FLAG_UNREGISTER (1u)`；状态只有 `static unsigned long s_rseq_area[ARKRTOS_TASK_MAX_NUM]`（13132 行），**没有记 `len` 与 `sig`**。
  - `lx_rseq()`（13168 行）：13176 行 `len != 32 → -EINVAL`；13185 行 `flags` 非 0/非 1 → `-EINVAL`；13189 行 `flags == 1 && area != 0 → -EINVAL`（T115 偏差契约）；13193 行 `slot < 0 → -ESRCH`；13195 行 `area == 0 → 清 s_rseq_area[slot] 返 0`（不区分 flags）；13202 行未 32 字节对齐 `-EINVAL`；13208–13214 行写 `cpu_id_start`/`cpu_id` 失败 `-EFAULT`；13216 行 `s_rseq_area[slot] = area; return 0`。**已注册态重复注册没有判定（会直接改写登记并返 0），`sig` 完全被忽略（注释写「不看它」）**。
  - Linux 6.6 真语义（`SYSCALL_DEFINE4(rseq, ...)`）：
    - `flags & RSEQ_FLAG_UNREGISTER`：`flags & ~RSEQ_FLAG_UNREGISTER → -EINVAL`；未注册或 `rseq != current->rseq → -EINVAL`；`rseq_len != current->rseq_len → -EINVAL`；`current->rseq_sig != sig → -EPERM`；`rseq_reset_rseq_cpu_node_id(current)` 写回 `cpu_id_start = 0`、`cpu_id = RSEQ_CPU_ID_UNINITIALIZED(0xFFFFFFFF)`、`node_id = 0`、`mm_cid = 0`（任一次 `put_user` 失败 `-EFAULT`，不清登记）；全成功才 `current->rseq = NULL; current->rseq_sig = 0; current->rseq_len = 0; return 0`。
    - `flags` 其他非 0 值 → `-EINVAL`。
    - 已注册且 `flags == 0`：`current->rseq != rseq || rseq_len != current->rseq_len → -EINVAL`；`current->rseq_sig != sig → -EPERM`；全同 → `-EBUSY`。
    - 未注册且 `flags == 0`：`rseq_len < ORIG_RSEQ_SIZE(20)`，或 `rseq_len == 20` 未按 20 对齐，或 `rseq_len != 20` 时未按 `__alignof__(*rseq)(32)` 对齐或 `rseq_len < offsetof(struct rseq, end)(32)` → `-EINVAL`；`!access_ok(rseq, rseq_len) → -EFAULT`；登记 `rseq`/`rseq_len`/`rseq_sig` 返 0。`rseq == NULL`、`flags == 0` 时 `access_ok(NULL, 32)` 通过，登记成 `current->rseq = NULL`（等效未注册）返 0；此后若已注册，`rseq(NULL, 32, 0, 0)` 因 `current->rseq != rseq` 回 `-EINVAL`。
  - 修法（`lx_rseq()` 重写分支，`lx_rseq_fixup`/`arkrtos_linux_abi_rseq_cpu_update`/`arkrtos_linux_abi_rseq_preempt` 不动）：
    - 新状态 `static uint32 s_rseq_len[ARKRTOS_TASK_MAX_NUM];`、`static uint32 s_rseq_sig[ARKRTOS_TASK_MAX_NUM];` 与 `s_rseq_area[]` 同槽；三处清 `s_rseq_area` 的 reset 点（56492 行 `on_task_exit`、56687 行 fork 关档 `on_task_exit`、57150 行换程序）同步清 `len`/`sig`。
    - `flags` 非 `0`/`1` → `-EINVAL`；`slot < 0 → -ESRCH`。
    - `flags == 1`（UNREGISTER）：未注册（`s_rseq_area[slot] == 0`）或 `area != s_rseq_area[slot]` 或 `len != s_rseq_len[slot]` → `-EINVAL`；`sig != s_rseq_sig[slot]` → `-EPERM`；按 Linux 写回 `area+0 = 0`、`area+4 = 0xFFFFFFFF`、`area+24 = 0`、`area+28 = 0`（任一次写失败 `-EFAULT`，登记保留）；全成功清 `area`/`len`/`sig` 返 0（临界区内清）。
    - `flags == 0` 且已注册：`area`/`len` 不符 `-EINVAL`；`sig` 不符 `-EPERM`；全同 `-EBUSY`。
    - `flags == 0` 且未注册：`area == 0` → 返 0（Linux 同形）；`len < 32` 或未 32 字节对齐 → `-EINVAL`；写 `cpu_id_start`/`cpu_id` 失败 `-EFAULT`（不留半截登记）；登记 `area`/`len`/`sig` 返 0。
    - 新增常量 `LX_RSEQ_CPU_ID_UNINITIALIZED (0xFFFFFFFFu)`（`RSEQ_CPU_ID_UNINITIALIZED` 的 Linux 取值）。
  - 夹具与宿主旧断言的同步改写（见 §1.2 第 2 条）：`example/qemu_loongarch64/elf/linux_rseq.c` 624–628 行三条 check **条数不变**（16 / 线程档 20 条 pin 不动），第 2 条由「已注册态 `rseq(&s_rseq, 32, 1, 0) -> -EINVAL`」改为「`-> 0`（UNREGISTER 注销）」并改文案，第 3 条 `rseq(0, 32, 0, 0) -> 0` 在注销后（未注册）仍成立、文案改为说明未注册态；收尾 PASS 文案的尾句相应改为「invalid contract refused, UNREGISTER deregisters」（`tools/linux_abi_gate.py` 只 pin `[rseq] PASS: getcpu both outputs zero` 前缀与 check 条数 16，`tools/fork_gate.py` 只 pin 20 条，均不动）。宿主 `test_linux_abi_host.c` 10279 行「`rseq(NULL)` 注销」改为 `rseq(u_ptr(T_RSEQ_OFF), 32UL, 1UL, 0UL) -> 0`；64113 行 `t79_rseq_budget` 收尾的 `rseq(0,32,0,0)`（无断言、只为清登记）改为 `rseq(u_ptr(T_RSEQ_OFF), 32UL, 1UL, 0UL)`；T115 的 `t115_rseq_unregister`（83595–83621 行）按新契约改写（未注册 `rseq(0,32,1,0) -> -EINVAL`、注册后 `rseq(0,32,1,0) -> -EINVAL`、`rseq(area,32,1,0) -> 0` 注销）；新增 `t116_*` 断言覆盖完整契约（§2 判据 3）。
- **B. `wait4(pid == 0)` 同进程组（只读复核 HEAD `7af5fd3`）**：
  - `lx_wait4()`（27507 行）27526–27531 行只有 `pid < -1` 置 `match_pgid = 1u; want_pgid = (uint32)(0u - (uint32)pid);`；`pid == 0` 不置过滤，`s_child[]` 循环（27649–27651 行）与三处 tracee 调用（27563 `lx_pt_tracee_stop`、27593 `lx_pt_tracee_exit`、27800 `lx_pt_tracee_alive`）都按 any 处理。`lx_waitid()` 的 P_PGID 口径已是 `want_pgid = (id == 0) ? lx_proc_eff_pgid(me) : (uint32)id; match_pgid = 1u;`（28043/28061/28095 行附近）。
  - 修法：`if(pid == 0){ match_pgid = 1u; want_pgid = (uint32)lx_proc_eff_pgid(me); } else if(pid < -1){ ... }`；`s_child[]` 过滤与三处 tracee 调用已传 `match_pgid`/`want_pgid`，不改；`lx_waitid()`/`lx_pt_tracee_*`/`lx_proc_eff_pgid` 不动。`pid == -1` 仍 any，`pid > 0` 仍按 pid。
  - 旧断言改写（见 §1.2 第 3 条）：非父 tracer 用例（tracee 的 pgid 是父的组号，tracer 自己的组号不同）原先用 `wait4(0)` 取 any，现改为 `wait4(-1)`——`t99_wait_nonparent` 6 处、`t100_wait_nonparent_exit` 11 处、`t100_uring_nonparent` 5 处（`test_linux_abi_host.c` 80293–80921 行区间内 `T_NR_WAIT4, 0UL` 调用），**只换第一个参数、期望值与文案逐条不变**；T115 `t115_wait4_negpid` 的「`wait4(0)` 仍 any（收到组号 4 的子 4）」改写为真语义断言（异组 `-ECHILD`、同组命中）。其余 `wait4(0)` 调用点（`t_t13`、`t77_*`、`t_t90`、`t_t92`、`t_t95`）父子同组，语义下结果不变，**原样保留**（用临时探针实测确认）。
- **C. `lx_proc_fork_child()` 继承父生效 pgid/sid（只读复核 HEAD `7af5fd3`）**：
  - `lx_proc_fork_child()`（15706 行）：`pslot = lx_proc_find(parent)`；15718–15721 行在 `if(pslot >= 0)` 块内写 `s_proc[slot].pgid = (父槽 pgid != 0) ? 父槽 pgid : parent;`、`sid` 同款。**父无槽（`pslot < 0`）时子 `pgid`/`sid` 留 0**，`lx_proc_eff_pgid(child)`（5201 行，无槽或 `pgid == 0` 返回自身 pid）退化成子自己——Linux 里 fork 出来的子继承父的进程组与会话，不是自成一组。T115 起 `wait4(-pgid)` 与 `wait4(0)` 都依赖 `eff_pgid`，该缺口会直接让「父无槽」的用例（`fresh` 后直接 `clone` 的宿主夹具）判错。
  - 修法：把两行赋值移出 `if(pslot >= 0)` 块，紧跟 `lx_proc_zero(slot); s_proc[slot].ppid = parent;` 之后写成：
    `s_proc[slot].pgid = ((pslot >= 0) && (s_proc[(uint32)pslot].pgid != 0)) ? s_proc[(uint32)pslot].pgid : parent;`
    `s_proc[slot].sid  = ((pslot >= 0) && (s_proc[(uint32)pslot].sid != 0)) ? s_proc[(uint32)pslot].sid : parent;`
    块内其余继承项（seccomp/landlock/fd 表等）不动。

### 1.2 诚实边界

1. **改动范围**：`kernelsrc/src/arkrtos_linux_abi.c`（`lx_rseq` 重写分支 + `s_rseq_len`/`s_rseq_sig` + 三处 reset 清 len/sig；`lx_wait4` `pid == 0` 分支；`lx_proc_fork_child` pgid/sid 两行移位）、`example/qemu_loongarch64/elf/linux_rseq.c`（624–628 行三条 check 的期望/文案与收尾 PASS 尾句，条数不变）、`kernelsrc/tests/test_linux_abi_host.c`（rseq 旧断言同步 + T99/T100 非父 tracer `wait4(0) → wait4(-1)` + T115 断言改写 + 新增 `t116_*` 与 `t_t116` 注册）、本判据文档与回填文档（`docs/README.md`/`docs/README.en.md`、`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md` blob 法保持 `3 3`、`docs/Linux二进制100%兼容-口径与路线图.md` CRLF、`docs/Linux可执行文件兼容-系统调用ABI.md`/`.en.md` §8.14）。不改 QEMU 门禁脚本（`tools/linux_abi_gate.py`/`tools/fork_gate.py` 的 `[rseq]` 16/20 条 pin 不动）、不改 `tools/coverage_gate.py`/`tools/coverage_baseline.json`（不 `--update`）、不改 `lx_waitid`/`lx_pt_tracee_*`/`lx_proc_eff_pgid`/`lx_setpgid`、不改 `lx_rseq_fixup`/`arkrtos_linux_abi_rseq_cpu_update`/`arkrtos_linux_abi_rseq_preempt`。
2. **收回 T115 偏差契约 = 改写 T115 冻结的旧断言（如实登记）**：T115 §1.2 第 2 条（`flags == 1 && area != 0` 一律 `-EINVAL`）与 T115 §2 判据 3 里「`rseq(0,32,1)->0`（未注册幂等）」「`rseq(area,32,1)->-EINVAL`」及「注册后 `rseq(0,32,1)->0`」三组断言，按用户「不许用边界掩盖实际能做却没做的」收回为 Linux 真语义；T115 判据文档原文不动（不改已冻结 §2 数值），以本文 §1.1 A 与 §4 的偏离登记为准。连带改写：夹具 `linux_rseq.c` 625–626 行两条 check 的期望/文案（条数不变）、宿主 10279 行与 64113 行、`t115_rseq_unregister` 全文；宿主 10201 行「未注册态 `rseq(area,32,1) -> -EINVAL`」在新语义下仍成立，原样保留。
3. **收回 T115 的 `wait4(pid == 0)` any 偏差 = 改写旧调用点参数（如实登记）**：T115 §1.2 第 3 条与 §2 判据 3 里「`pid == 0` 仍 any」收回为 Linux 同进程组语义。T99 W3/W7/W8、T100 E1/E2/E5/E9/W10/U1/U2 等非父 tracer 用例原先把 `wait4(0)` 当 any 用，现只把第一个参数改成 `-1`（Linux 的 any 写法），**期望值、status 断言、文案一条不改**；T115 `t115_wait4_negpid` 的 `wait4(0)` 段改为真语义断言（异组 `-ECHILD`、同组命中）。父子同组的 `wait4(0)` 调用点（`t_t13`/`t77_*`/`t_t90`/`t_t92`/`t_t95`）保留原样，仍是 `pid == 0` 语义的现成回归。
4. **`rseq` 剩余边界（不改，登记）**：① 只实现 6.6 的 32 字节 `struct rseq` 布局：接受 `len >= 32` 且 32 字节对齐并记 `len`（注销时要求 `len` 相等），**`len == 20` 的 4.18 旧结构仍 `-EINVAL`**（Linux 对 20 字节按 20 对齐放行）；② 单核 `cpu_id` 恒 0，节点号/`mm_cid` 恒 0（既有边界）；③ 非法 `rseq_cs` 只清指针不投 SIGSEGV（既有边界）；④ 注册按任务记、不跨 fork 继承（Linux 每条线程各自注册，既有边界）。⑤ 注销写回的 4 个字段偏移按 6.6 `struct rseq`（0/4/24/28）；`len >= 32` 时全部落在用户声明的区内。
5. **`wait4` 剩余边界**：`pid == 0` 用 `lx_proc_eff_pgid(me)`（无槽或组号 0 → 自身 pid），与 `waitid` P_PGID 同口径；`pid < -1` 的 `INT32_MIN` 无符号减法不变；`wait4` 仍不支持阻塞、`rusage` 仍忽略（既有边界）。
6. **不碰用户 WIP**：16 个 WIP M 文件与 214 个未跟踪 WIP 原样，`tools/smp_sym_gate.py` 保持 `1 1`，`docs/欠账盘点.md` 走 blob 法保持 `3 3`，主工作区 `git status --porcelain` 保持 230 行。
7. **不自行跑全量门禁与覆盖率**：不自行跑全量 `ci_gate` / 13 档覆盖率并集（须用户明确确认）；只跑局部验证（受影响宿主档编译运行、夹具交叉编译构建、文档编码/换行/索引检查）。
8. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文（README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制/ABI 文档 LF、`docs/Linux二进制100%兼容-口径与路线图.md` CRLF；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`；`ci_gate.check_encoding_eol()` 与 `check_doc_index()` 通过。
9. **不改冻结判据数值**：T112/T113/T114/T115 及其他既有文档的 §2 原文不动；本批只按 §4 回填写读数。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **实现落点（正向）**：
   - `kernelsrc/src/arkrtos_linux_abi.c`：
     - 新常量 `LX_RSEQ_CPU_ID_UNINITIALIZED (0xFFFFFFFFu)`；新状态 `static uint32 s_rseq_len[ARKRTOS_TASK_MAX_NUM];`、`static uint32 s_rseq_sig[ARKRTOS_TASK_MAX_NUM];`；三处 reset（`on_task_exit` 两档 + 换程序）同步清 `len`/`sig`。
     - `lx_rseq()`：`flags` 仅 `0`/`1` 其余 `-EINVAL`；`slot < 0 → -ESRCH`；`flags == 1` 要求已注册且 `area`/`len` 等于登记、`sig` 等于登记（`sig` 不符 `-EPERM`），成功写回 `area+0 = 0`、`area+4 = 0xFFFFFFFF`、`area+24 = 0`、`area+28 = 0`（写失败 `-EFAULT` 且登记保留）后清三数组返 0；`flags == 0` 已注册：`area`/`len` 不符 `-EINVAL`、`sig` 不符 `-EPERM`、全同 `-EBUSY`；`flags == 0` 未注册：`area == 0` 返 0、`len < 32` 或未对齐 `-EINVAL`、写失败 `-EFAULT` 不登记、成功登记三值返 0。
     - `lx_wait4()`：`pid == 0` → `match_pgid = 1u; want_pgid = (uint32)lx_proc_eff_pgid(me);`；`pid < -1` 分支、`s_child[]` 过滤、三处 tracee 调用不变。
     - `lx_proc_fork_child()`：`pgid`/`sid` 两行移到 `if(pslot >= 0)` 外，父无槽时继承 `parent`；`if(pslot >= 0)` 块内其余继承项逐项不动。
   - `example/qemu_loongarch64/elf/linux_rseq.c`：624–628 行三条 check 仍三条：`rseq(&s_rseq,16,0,0) -> -EINVAL`；`rseq(&s_rseq,32,1,0) -> 0`（UNREGISTER 注销，文案同步）；`rseq(0,32,0,0) -> 0`（未注册态，文案同步）；收尾 PASS 行前缀 `[rseq] PASS: getcpu both outputs zero` 不动，尾句改为「invalid contract refused, UNREGISTER deregisters」；其余 check 逐条不动，`[rseq]` 条数保持 16 / 线程档 20。
   - `kernelsrc/tests/test_linux_abi_host.c`：10279 行、64113 行改为 `rseq(u_ptr(T_RSEQ_OFF),32,1,0)`；T99/T100 非父 tracer 的 `wait4(0)` 调用第一个参数改为 `(unsigned long)(int32)(-1)`（期望值与文案不动）；`t115_rseq_unregister` 与 `t115_wait4_negpid` 的偏差契约断言按新语义改写；新增 `t116_rseq_contract(c)`、`t116_wait4_pgid(c)` 与 `t_t116(c)` 并在 main 注册（在 `t_t115(&c);` 之后）。
2. **宿主测试（正向 + 反假绿，数值冻结）**：只改 `kernelsrc/tests/test_linux_abi_host.c`，在受影响的宿主档（`linuxabi` 与 `linuxabifork`，用 `tools/coverage_gate.py` 的用例定义编译运行）上 `0 failed`、`LINUX-ABI HOST OK`、改动文件 0 Warning（`tools/warn_gate.py` 十二条告警选项）。新增 `t116_*` 断言至少覆盖：
   - rseq（`linuxabi` 档即跑）：未注册 `rseq(area,32,1,0) -> -EINVAL`；未注册 `rseq(0,32,0,0) -> 0`；未注册 `rseq(area,32,0,0) -> 0` 注册；注册后 `rseq(area,32,0,0)`（同指针同 len 同 sig）`-> -EBUSY`；注册后 `rseq(area2,32,0,0) -> -EINVAL`（指针不符）；注册后 `rseq(area,32,0,7) -> -EPERM`（sig 不符）；注册后 `rseq(0,32,0,0) -> -EINVAL`；注册后 `rseq(0,32,1,0) -> -EINVAL`（注销要求指针匹配）；注册后 `rseq(area,32,1,7) -> -EPERM`（注销 sig 不符）；注册后 `rseq(area,32,1,0) -> 0` 且写回 `cpu_id_start == 0`、`cpu_id == 0xFFFFFFFF`、`node_id == 0`、`mm_cid == 0`，且 `arkrtos_linux_abi_rseq_preempt(c) == 0u`；注销后 `rseq(area,32,1,0) -> -EINVAL`（已注销）；注销写失败（`g_to_budget = 0` 注入）`-> -EFAULT` 且登记保留（随后 `rseq(area,32,1,0) -> 0` 仍能注销）；带 sig 注册（`sig = 0x12345678`）后 `rseq(area,32,1,0) -> -EPERM`、`rseq(area,32,1,0x12345678) -> 0`；`len = 40` 对齐注册 `-> 0`、`rseq(area,40,1,sig) -> 0` 注销、`rseq(area,32,1,sig) -> -EINVAL`（len 不符）；`len = 20` 仍 `-> -EINVAL`（登记边界）。
   - wait4(pid==0)（`ARKRTOS_USE_LINUX_FORK == 1` 守卫，`linuxabifork` 档跑）：父 7 fork 子 2（继承 pgid 7）、子 3 后 `setpgid(3,3)`；子 3 退出码 5、子 2 退出码 4：`wait4(0, WNOHANG) -> 2`（只命中同组子 2，status `4 << 8`）；再 `wait4(0, WNOHANG) -> -ECHILD`（子 3 异组不命中）；`wait4(-3, WNOHANG) -> 3`（status `5 << 8`）。父无槽 fork：`fresh(c)` 后直接把任务 7 设成无 `s_proc` 槽（`lx_proc` 表无 7 槽）再 `clone` 出子 2：`getpgid(2) -> 7`（继承父 pid），子 2 退出后 `wait4(0, WNOHANG) -> 2`；tracee 路径沿用 `t100_setup_nonparent(c, 7)`：tracee 2 的 eff pgid = 5，tracer 7（pgid 7）`wait4(0, WNOHANG) -> -ECHILD`、`wait4(-5, WNOHANG) -> 2`。
   - 既有断言通过：`rseq(area,32,1,0) -> -EINVAL`（宿主 10201 行未注册态）、`rseq(area,16,0,0) -> -EINVAL`、`rseq(area+4,32,0,0) -> -EINVAL`、`rseq(0x100,32,0,0) -> -EFAULT`、`rseq(0,32,0,0)` 未注册 `-> 0`、`t79_rseq_budget`、T99/T100 全部期望值原样通过。
3. **夹具构建（正向）**：干净副本交叉工具链按 `example/qemu_loongarch64/Makefile` 构建 `linux_rseq.elf`（默认档与 `EXTRA_CFLAGS=-DARKRTOS_USE_LINUX_FORK=1 -DARKRTOS_USE_LINUX_THREAD=1` 线程档）`rc=0`、0 Warning；`linux_rseq.c` 里 `check(` 调用总数默认档 16 / 线程档 20（与 `tools/linux_abi_gate.py` 的 `EXPECT_RSEQ_CHECKS`、`tools/fork_gate.py` 的 `RSEQ_THREAD_CHECKS` 一致）。不跑 QEMU 门禁（留给用户确认后的全量 `ci_gate`）。
4. **反假绿**：
   - 不删/放宽既有 check（T99/T100 只换 `wait4(0)` 为 `wait4(-1)`，期望值与文案逐条不变；rseq 旧断言按 §1.2 第 2 条如实登记）；不改门禁脚本与覆盖率基线；不改判据 §2 数值；不跑全量 `ci_gate` 冒充证据；
   - 临时副本、探针脚本、日志不写进主工作区或提交；提交后核对主工作区 `git status --porcelain` 保持 230、`grep -c "^ M"` = 16、`docs/欠账盘点.md` `git diff --numstat` = `3 3`、`tools/smp_sym_gate.py` 不动。
5. **文档一致性**：本判据 §4 回填；`docs/已知限制.md`/`.en.md`（rseq 边界 ④ 收窄、T115 行末尾「未跑全量（待用户确认）」同步为已跑读数、新增 T116 行）；`docs/Linux可执行文件兼容-系统调用ABI.md`/`.en.md`（§8.14 rseq 契约与 `wait4(pid == 0)` 表述）；`docs/欠账盘点.md`（blob 法：§〇.2 边界清单里 `wait4(pid<=0)` 简化语义收窄为仅 `pid == -1` any 是 Linux 同义、`rseq` 剩余边界改写）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF，T116 行）；`docs/README.md`/`docs/README.en.md` 索引同步；`check_encoding_eol()`、`check_doc_index()` 通过。
6. **提交流程**：冻结提交只含 T116 判据文档 + 两个 README 索引；实现提交含 `arkrtos_linux_abi.c`、`linux_rseq.c`、`test_linux_abi_host.c` 与 §4 回填（欠账盘点经 blob 法入 index，工作树 WIP 保留）；均逐文件 `git add`，不 `git add .`，不碰用户 WIP，只推 `origin master`；主工作区 `git status --porcelain` 保持 230 行。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：`kernelsrc/src/arkrtos_linux_abi.c`（rseq 契约对齐 Linux 6.6、`wait4(pid == 0)` 同进程组、`lx_proc_fork_child` pgid/sid 继承）；`example/qemu_loongarch64/elf/linux_rseq.c`（624–628 行两条 check 同步，条数不变）；`kernelsrc/tests/test_linux_abi_host.c`（旧断言同步 + `t116_*` 新增断言）。
- 局部验证读数（临时副本，不提交）：`linuxabi`/`linuxabifork` 宿主档编译运行结果（0 failed、0 Warning）、夹具交叉编译结果与 `check(` 条数、文档编码/换行/索引检查结论。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/Linux可执行文件兼容-系统调用ABI.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现落点（`git diff --numstat`）

- `kernelsrc/src/arkrtos_linux_abi.c`（102 26）：新常量 `LX_RSEQ_CPU_ID_UNINITIALIZED (0xFFFFFFFFu)`；`s_rseq_area[]` 旁新增 `s_rseq_len[]`、`s_rseq_sig[]`；`lx_rseq()` 整函数按 §1.1 A 重写（`flags` 0/1、`slot < 0 -> -ESRCH`、注销要求已注册且 `area`/`len`/`sig` 全匹配并按 0/4/24/28 写回 0/0xFFFFFFFF/0/0、已注册再注册 `-EBUSY`/`-EINVAL`/`-EPERM`、未注册 `area == 0 -> 0`、`len < 32` 或非 32 对齐 `-EINVAL`、注册写回当前核号并记三值）；三处 reset（`arkrtos_linux_abi_on_task_exit` 两档 + 换程序循环）同步清 `len`/`sig`；`lx_wait4()` 的 `pid == 0` 分支改为 `match_pgid = 1u; want_pgid = (uint32)lx_proc_eff_pgid(me);`；`lx_proc_fork_child()` 把 `pgid`/`sid` 两行移出 `if(pslot >= 0)`，父无槽或父组号为 0 时子继承 `parent`。
- `example/qemu_loongarch64/elf/linux_rseq.c`（6 3）：第 6 组三条 check 改为 `rseq len != 32 -> -EINVAL` / `rseq UNREGISTER deregisters`（`rseq(&s_rseq,32,1,0) -> 0`）/ `rseq(NULL) with flags 0 returns 0`（`rseq(0,32,0,0) -> 0`），PASS 尾句改为 `… invalid contract refused, UNREGISTER deregisters`；头注释第 6 条同步；条数不变。
- `kernelsrc/tests/test_linux_abi_host.c`（228 38）：10279 行与 `t79_rseq_budget` 收尾改为 `rseq(u_ptr(T_RSEQ_OFF),32,1,0)`；T99/T100 区间 23 处 `wait4(0)` 第一个参数改 `(unsigned long)(int32)(-1)`（期望值/文案不动）；`t115_rseq_unregister` 全文与 `t115_wait4_negpid` 的 `pid == 0` 段按新语义改写；新增 `t116_rseq_contract(c)`、`t116_wait4_pgid(c)`（`ARKRTOS_USE_LINUX_FORK == 1` 守卫）与 `t_t116(c)` 并在 `t_t115(&c);` 之后注册。

### 4.2 宿主测试读数（13 个含 `arkrtos_linux_abi.c` 的覆盖率档，局部编译运行）

| 档 | 末行读数 |
|---|---|
| `linuxabi` | `LINUX-ABI HOST OK 14526 checks, 0 failed`（T115 为 14495，+31） |
| `linuxabifork` | `LINUX-ABI HOST OK 17112 checks, 0 failed`（T115 为 17062，+50） |
| `linuxabi64` | `LINUX-ABI HOST OK 14756 checks, 0 failed` |
| `linuxabioff` | `LINUX-ABI HOST OFF OK 0 failed`（空目标） |
| `linuxabifutex` | `LINUX-ABI HOST OK 15723 checks, 0 failed` |
| `linuxabifilemap` | `LINUX-ABI HOST OK 14984 checks, 0 failed` |
| `linuxabiselect` | `LINUX-ABI HOST OK 18138 checks, 0 failed` |
| `linuxabisocket` | `LINUX-ABI HOST OK 23921 checks, 0 failed` |
| `linuxabi64sock` | `LINUX-ABI HOST OK 23467 checks, 0 failed` |
| `linuxabisched` | `LINUX-ABI HOST OK 14649 checks, 0 failed` |
| `linuxabiarm` | `LINUX-ABI ARM-HOST OK 124 checks, 0 failed` |
| `linuxabiarmfilemap` | `LINUX-ABI ARM-HOST OK 124 checks, 0 failed` |
| `linuxabisigio` | `LINUX-ABI HOST OK 14751 checks, 0 failed` |

- 13 档全部 `rc=0`、0 条 `FAIL`；编译选项与用例定义取自 `tools/coverage_gate.py`（`_case`/`find_cc`/`mingw_prefix`/`COMMON_INC`），临时输出不入库。
- 0 Warning：对 13 档每档 `[test] + mods + link` 的每个源文件按 `tools/warn_gate.py` 的十二条告警选项做 `-fsyntax-only`，全部 `rc=0`、`warnings=0`（改动文件 `test_linux_abi_host.c` 与 `arkrtos_linux_abi.c` 均含在内）。

### 4.3 夹具交叉编译读数

- `example/qemu_loongarch64/elf/linux_rseq.c` 按 `example/qemu_loongarch64/Makefile` 的夹具命令行（`-march=loongarch64 -mabi=lp64d -mstrict-align -O0 -ffreestanding -nostdlib -nostartfiles -fno-builtin -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,-Ttext=0x02000000 -Wl,-e,_start -Wl,--strip-all -Wl,-z,max-page-size=4096`）交叉编译：默认档与 `-DARKRTOS_USE_LINUX_THREAD=1` 线程档均 `rc=0`、`warning:` 计数 0。
- 预处理后 `check(` 计数 17 / 21（含定义行 1 条 ⇒ 实际调用 **16 / 20**），与 `tools/linux_abi_gate.py` 的 `EXPECT_RSEQ_CHECKS`、`tools/fork_gate.py` 的 `RSEQ_THREAD_CHECKS` 一致；未跑 QEMU 门禁。

### 4.4 偏离与诚实边界

1. **`len == 20` 旧结构仍拒**（§1.2 第 4 条①）：按 Linux 6.6 只接受 `len >= 32` 且 32 对齐并记 `len`，`len == 20` 的 4.18 布局回 `-EINVAL`，登记为剩余边界。
2. **旧冻结断言的改写清单**（§1.2 第 2、3 条，逐条登记）：夹具 `linux_rseq.c` 第 6 组两条 check（期望/文案，条数不变）；宿主 10279 行与 `t79_rseq_budget` 收尾；`t115_rseq_unregister` 全文；`t115_wait4_negpid` 的 `pid == 0` 段；T99/T100 非父 tracer `wait4(0) -> wait4(-1)` 23 处（期望值、status 断言、文案逐条不变）。T115 判据文档原文未动。
3. **`docs/欠账盘点.md` 的 §〇.2 原文未改**：工作树该文件有 3 行用户 WIP，判据 §2.4 要求 `git diff --numstat` 保持 `3 3`；`wait4(pid<=0)` 简化语义与 `rseq` 剩余边界的收窄登记在该文件 R 类行尾的 T116 附注里（同 T115 的做法），不改 §〇.2 的两行原文。
4. **QEMU 夹具读数未复取**：夹具第 6 组两条 check 文案已变，`docs/Linux可执行文件兼容-系统调用ABI.md`/`.en.md` 的 `[rseq]` 实测读数块保留改前原文并在其后注明新文案，新读数留给用户确认后的全量门禁。
5. **不自行跑全量**：未跑全量 `ci_gate` 与 13 档覆盖率并集；未改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、`tools/linux_abi_gate.py`、`tools/fork_gate.py`。

### 4.5 全量门禁与 13 档覆盖率并集

（待用户确认后复跑并回填。）

# T115：夹具配置戳依赖 + `RSEQ_FLAG_UNREGISTER` + `wait4` 负 pid 按 pgid 匹配（选型与判据，起批前冻结）

日期：2026-12-25　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按用户指令开 **T115 小批一**，三件事合一批：(A) `example/qemu_loongarch64/Makefile` 的夹具规则补配置戳依赖——`$(LXSIG_ELF)` 的编译开关随 `EXTRA_CFLAGS` 变（`ARK_LSX_OFF` 决定 `-mlsx -DLX_SIG_LSX=1` 与否）却不依赖 `$(CFG_STAMP)`，换档后旧夹具 ELF 会被原样塞进新镜像（T112 起连续登记未修）；同批复核发现 `$(LXRSEQ_ELF)` 同型缺口（`LXRSEQ_DEFS` 随 `ARK_THREAD_ON` 即 `EXTRA_CFLAGS` 变，同样缺 `$(CFG_STAMP)`），一并补；(B) `lx_rseq()` 接受 `RSEQ_FLAG_UNREGISTER`（`flags == 1`）——`flags == 1 && area == 0` 走既有注销分支（清登记、返 0、幂等），`flags == 1 && area != 0` 仍 `-EINVAL`（保持既有冻结断言），其余 flags 位仍 `-EINVAL`；(C) `lx_wait4()` 补 `pid < -1` 按 `pgid = -pid` 匹配——`s_child[]` 循环与三处非父 tracee 调用（`lx_pt_tracee_stop/exit/alive`）都传 `(match_pgid, want_pgid)`，`pid == -1` / `pid == 0` / `pid > 0` 行为不变（`pid == 0` 保持既有 any 语义，不改 Linux 同进程组语义，登记为边界）。先冻结本判据推 gitee，再实现、局部验证、回填读数。

## 1. 选型

### 1.1 逐条选型依据

- **A. Makefile 夹具配置戳依赖（只读复核 HEAD `c1c1f5f`）**：
  - `example/qemu_loongarch64/Makefile` 372–388 行：`CFG_STAMP := $(BUILD)/.cflags.stamp`，`CFG_SIG` 由 `CFLAGS|INCLUDES|USE_POSIX` 的 `cksum`（无则 `md5sum`）算得，签名变化时重写戳，`$(OBJS): $(CFG_STAMP)` 让所有 `.o` 比戳旧而重编。`CFLAGS` 已含 `$(EXTRA_CFLAGS)`（168 行），所以任何从 `EXTRA_CFLAGS` 派生的夹具开关都会改变 `CFG_SIG`、重写戳。
  - 814 行 `$(LXFORK_ELF): $(LXFORK_SRC) $(CFG_STAMP)` 是正确写法（夹具编译开关来自 `EXTRA_CFLAGS` 的 `LXFORK_DEFS`）。
  - **602 行 `$(LXSIG_ELF): $(LXSIG_SRC)` 缺 `$(CFG_STAMP)`**：`LXSIG_EXTRA` 由 `ARK_LSX_OFF := $(findstring ARKRTOS_USE_LSX=0,$(EXTRA_CFLAGS))` 决定（595–600 行），开/关 LSX 两档的 `linux_signal.elf` 内容不同（`-mlsx -DLX_SIG_LSX=1` 与空），但规则只看源文件时间戳——同一 `BUILD` 目录先按默认档编过、再用 `EXTRA_CFLAGS=-DARKRTOS_USE_LSX=0` 重跑 `make`，旧 ELF 不重建、`$(LXSIG_SIGNED)`/`$(LXSIG_H)`/`elf_demo.o` 一路不重编，新镜像里留下带 `-mlsx` 的夹具（LSX 关档构建或链接期与内核配置不符）。T112 §4 起连续登记未修。
  - **同型缺口 `$(LXRSEQ_ELF): $(LXRSEQ_SRC)`（665 行）**：`LXRSEQ_DEFS = $(if $(ARK_THREAD_ON),-DARKRTOS_USE_LINUX_THREAD=1,)`（663 行），`ARK_THREAD_ON` 由 `EXTRA_CFLAGS` 是否含 `ARKRTOS_USE_LINUX_THREAD=1` 决定；`linux_rseq.elf` 线程档多编出 tick 抢占中止段（`[rseq]` 16 条 vs 20 条，`tools/fork_gate.py` 的 `RSEQ_THREAD_CHECKS` 与 `tools/linux_abi_gate.py` 的 pin 都按档位区分），换档不重编会让门禁拿到旧档 ELF。同批补上，不另开批。
  - 其余 `_ELF` 规则（427/491/520/543/567/627/848/1025 行）已逐条核过：编译行只依赖常量或 `USE_POSIX`（目标本身只在 `USE_POSIX=1` 下存在），不从 `EXTRA_CFLAGS` 派生内容，本批不动。
  - 修法：两条规则依赖列表补 `$(CFG_STAMP)`：`$(LXSIG_ELF): $(LXSIG_SRC) $(CFG_STAMP)`、`$(LXRSEQ_ELF): $(LXRSEQ_SRC) $(CFG_STAMP)`，与 `$(LXFORK_ELF)` 同款；不改 `CFG_STAMP`/`CFG_SIG` 算法、不改编译命令行、不改任何开关变量。
- **B. `RSEQ_FLAG_UNREGISTER`（只读复核 HEAD `c1c1f5f`）**：
  - `kernelsrc/src/arkrtos_linux_abi.c` 13115 行起 `lx_rseq()`：常量只有 `LX_RSEQ_BYTES (32u)`、`LX_RSEQ_ALIGN_MASK (0x1FUL)`；开头 `if((flags != 0u) || (len != (uint32)LX_RSEQ_BYTES)) return -LX_EINVAL;`，随后 `slot < 0 → -LX_ESRCH`，`area == 0 → s_rseq_area[slot] = 0; return 0;`（注销），对齐检查 `(area & 0x1F) != 0 → -LX_EINVAL`，写 `cpu_id_start`/`cpu_id` 失败 `-LX_EFAULT`，登记 `s_rseq_area[slot] = area; return 0`。
  - **关键约束（冻结断言）**：QEMU 夹具 `example/qemu_loongarch64/elf/linux_rseq.c` 463 行注册 `&s_rseq`、625–627 行在**已注册**状态下断言 `rseq(&s_rseq, 32, 1) -> -EINVAL`；宿主 `kernelsrc/tests/test_linux_abi_host.c` 10200–10201 行断言 `rseq(u_ptr(T_RSEQ_OFF), 32, 1) -> -EINVAL`。Linux 真语义是「`flags == RSEQ_FLAG_UNREGISTER` 且 `area` 等于已注册指针 → 注销返 0，不等于 → `-EINVAL`」；照真语义实现会打破夹具 625 行的冻结断言（该处 `s_rseq` 正处于已注册态）。本批取**偏差契约**：`flags == 1 && area != 0` 一律 `-EINVAL`（与既有断言一致），`flags == 1 && area == 0` 走既有注销分支（清 `s_rseq_area[slot]` 返 0，幂等，未注册也返 0，与既有 `rseq(NULL, 32, 0)` 契约同形）。这样只放行「带注销旗标 + 空指针」这一种调用，不改任何既有断言；偏差写进已知限制与系统调用 ABI 文档。
  - 其余 flags 位（2、3 等）与 `len != 32` 仍 `-LX_EINVAL`；`slot < 0 → -LX_ESRCH` 检查次序不变（在 flags/len 之后、area 之前）；`lx_rseq_fixup()`、`arkrtos_linux_abi_rseq_preempt()`、`arkrtos_linux_abi_rseq_cpu_update()` 不动。
  - 不改 QEMU 夹具与门禁脚本：`tools/linux_abi_gate.py` 的 `[rseq]` check 条数 pin 与 `tools/fork_gate.py` 的 `RSEQ_CHECKS`/`RSEQ_THREAD_CHECKS`（16/20）均保持，新语义由宿主测试断言覆盖。
- **C. `wait4` 负 pid 按 pgid 匹配（只读复核 HEAD `c1c1f5f`）**：
  - `lx_wait4()`（27493 行起）只按 `pid > 0` 过滤 `s_child[]`（27619 行 `if((pid > 0) && (pid != s_child[i].pid)) continue;`），三处非父 tracee 调用（27538 `lx_pt_tracee_stop`、27568 `lx_pt_tracee_exit`、27770 `lx_pt_tracee_alive`）都传 `0u, 0u`（不按 pgid 过滤）——`wait4(-pgid, ...)` 实际按 any 处理（只要父身份/tracer 身份对得上）。
  - 三个 tracee 函数（26291/26333/26392 行）签名已是 `(int32 me, int32 want_pid, uint8 match_pgid, uint32 want_pgid)`，内部已实现 `if((want_pid > 0) && (tid != want_pid)) continue; if((match_pgid != 0u) && ((uint32)lx_proc_eff_pgid(tid) != want_pgid)) continue;`（exit 用 `e->pgid`）；`lx_waitid()` 已在用（28043/28061/28095 行），其 P_PGID 口径：`want_pgid = (id == 0) ? (uint32)lx_proc_eff_pgid(me) : (uint32)id; match_pgid = 1u;`，`s_child[]` 循环（27943 行）过滤 `if((match_pgid != 0u) && ((uint32)lx_proc_eff_pgid(s_child[i].pid) != want_pgid)) continue;`。
  - `lx_proc_eff_pgid(pid)`（5201 行）：无槽或 `pgid == 0` 时返回 pid；`lx_proc_fork_child` 令子 `pgid = 父 pgid != 0 ? 父 pgid : 父 pid`；`lx_setpgid` 允许父 `setpgid(child, pgid)`（同 session、`lx_pgrp_exists`），`setpgid(child, child)` 令子自成组（存 0 → eff 为自身 pid）。
  - 修法：`lx_wait4()` 在 `me <= 0` 检查后算 `if(pid < -1){ match_pgid = 1u; want_pgid = (uint32)(0u - (uint32)pid); }`（无符号减法，`INT32_MIN` 安全，不触发有符号溢出）；`s_child[]` 循环加与 `lx_waitid` 同款 pgid 过滤；三处 tracee 调用改传 `(match_pgid, want_pgid)`。`pid == -1` 仍 any（`match_pgid = 0`），`pid > 0` 仍按 pid（`match_pgid = 0`）。
  - **关键约束（冻结断言）**：`pid == 0` 保持现有 any 语义、**不**改成 Linux 的「同进程组」——T102 §1.1 第 5 条明写 T99 冻结用例 W3（`test_linux_abi_host.c` 80293 区域，tracer 7 pgid=7，tracee 2 是父 5 的子、pgid=5，`wait4(0, WNOHANG)` 期望报出 pid=2）会被破坏。故本批只补负值分支（用户原话「wait4 负 pid」），`pid == 0` 剩余简化继续登记为边界。
  - 不改 `lx_waitid()`、不改 `lx_pt_tracee_*` 内部实现、不改 `lx_proc_eff_pgid`/`lx_setpgid`/`lx_proc_fork_child`。

### 1.2 诚实边界

1. **改动范围**：`example/qemu_loongarch64/Makefile`（两行依赖）、`kernelsrc/src/arkrtos_linux_abi.c`（`lx_rseq` flags 分支 + 新常量、`lx_wait4` pgid 过滤）、`kernelsrc/tests/test_linux_abi_host.c`（新增 `t115_*` 测试与 `t_t115` 注册，不改既有 check）、本判据文档与回填文档（`docs/README.md`/`docs/README.en.md`、`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md` blob 法保持 `3 3`、`docs/Linux二进制100%兼容-口径与路线图.md` CRLF、`docs/Linux可执行文件兼容-系统调用ABI.md`/`.en.md` 的 rseq 边界 ④）。不改 QEMU 夹具、不改任何门禁脚本与覆盖率基线、不改 `lx_waitid`/`lx_pt_tracee_*`/`lx_proc_eff_pgid`、不改 `CFG_STAMP` 算法、不改 `tools/coverage_gate.py`/`tools/coverage_baseline.json`（不 `--update`）。
2. **`RSEQ_FLAG_UNREGISTER` 是偏差契约不是 Linux 真语义**：只接受 `flags == 1 && area == 0`（返 0，幂等注销）；`flags == 1 && area != 0` 仍 `-EINVAL`（Linux 对已注册指针会注销成功）。偏差原因：保持 QEMU 夹具 625 行与宿主 10201 行两条冻结断言；已知限制与系统调用 ABI 文档同步写明该偏差。
3. **`wait4(pid == 0)` 仍按 any，不是 Linux 的同进程组语义**：保持 T99 W3 冻结用例；`pid < -1` 的 pgid 匹配用 `lx_proc_eff_pgid`（无槽/组号 0 → 自身 pid），与 `waitid` 的 P_PGID 同口径；`pid == -1` 仍 any。
4. **不碰用户 WIP**：16 个 WIP M 文件与 214 个未跟踪 WIP 原样，`tools/smp_sym_gate.py` 保持 `1 1`，`docs/欠账盘点.md` 走 blob 法保持 `3 3`，主工作区 `git status --porcelain` 保持 230 行。
5. **不自行跑全量门禁与覆盖率**：不自行跑全量 `ci_gate` / 13 档覆盖率并集（须用户明确确认）；只跑局部验证（受影响宿主档编译运行、Makefile 依赖行为实测、文档编码/换行/索引检查）。
6. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文（README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制 LF、`docs/Linux二进制100%兼容-口径与路线图.md` CRLF；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`；`ci_gate.check_encoding_eol()` 与 `check_doc_index()` 通过。
7. **不改冻结判据数值**：T112/T113/T114 及其他既有文档的 §2 原文不动；本批只按 §4 回填写读数。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **实现落点（正向）**：
   - `example/qemu_loongarch64/Makefile`：`$(LXSIG_ELF)` 规则依赖为 `$(LXSIG_SRC) $(CFG_STAMP)`、`$(LXRSEQ_ELF)` 规则依赖为 `$(LXRSEQ_SRC) $(CFG_STAMP)`；两条规则的编译命令行、`LXSIG_EXTRA`/`LXRSEQ_DEFS`/`CFG_STAMP`/`CFG_SIG` 定义、其余夹具规则与变量均不动。
   - `kernelsrc/src/arkrtos_linux_abi.c` 的 `lx_rseq()`：新增常量 `LX_RSEQ_FLAG_UNREGISTER (1u)`；`len != 32` → `-EINVAL`；`flags` 仅接受 `0` 与 `1`，其余 → `-EINVAL`；`flags == 1 && area != 0` → `-EINVAL`；`flags == 1 && area == 0` 与 `flags == 0 && area == 0` 同一注销分支（清 `s_rseq_area[slot]` 返 0）；`flags == 0 && area != 0` 注册分支（对齐 `-EINVAL` / 写失败 `-EFAULT` / 登记返 0）逐字节保持；`slot < 0 → -ESRCH` 检查次序不变；`lx_rseq_fixup`、`arkrtos_linux_abi_rseq_preempt`、`arkrtos_linux_abi_rseq_cpu_update` 不动。
   - `kernelsrc/src/arkrtos_linux_abi.c` 的 `lx_wait4()`：`pid < -1` 时 `match_pgid = 1u`、`want_pgid = (uint32)(0u - (uint32)pid)`；`s_child[]` 循环在 pid 过滤后加 `if((match_pgid != 0u) && ((uint32)lx_proc_eff_pgid(s_child[i].pid) != want_pgid)) continue;`；`lx_pt_tracee_stop`、`lx_pt_tracee_exit`、`lx_pt_tracee_alive` 三处调用改传 `(match_pgid, want_pgid)`；`pid == -1`、`pid == 0`、`pid > 0` 行为不变；`lx_waitid()`、`lx_pt_tracee_*`、`lx_proc_eff_pgid` 不动。
2. **Makefile 依赖实测（正向 + 反假绿对照，数值冻结）**：
   - 干净副本（冻结提交 `git archive` 源码 + 本批 Makefile 改动）+ 独立 `BUILD`（命令行 `BUILD=` 覆盖到临时目录），交叉工具链由 Makefile 的 `TOOLCHAIN` 指定：先按默认档 `make -f example/qemu_loongarch64/Makefile BUILD=<dir> <dir>/linux_signal.elf` 与 `<dir>/linux_rseq.elf` 各构建一次，记 `sha256`；不删构建目录，仅改 `EXTRA_CFLAGS`（`-DARKRTOS_USE_LSX=0` 与 `-DARKRTOS_USE_LINUX_THREAD=1` 两档各测）重跑同一目标，两次目标 ELF 的 `sha256` 必须变化且编译命令行随之变化（`-mlsx` 消失 / `-DARKRTOS_USE_LINUX_THREAD=1` 出现），两次构建 `rc=0`、0 Warning。
   - **反假绿对照**：同一干净副本只把 Makefile 换回冻结提交 HEAD 原版（另独立 `BUILD`），同序列重跑：改 `EXTRA_CFLAGS` 后 `make` 判定目标 up to date、`linux_signal.elf`/`linux_rseq.elf` 的 `sha256` 不变（证明修的是真实缺口、不是测试自带假绿）。
3. **宿主测试（正向 + 反假绿，数值冻结）**：只改 `kernelsrc/tests/test_linux_abi_host.c`，新增 `t115_rseq_unregister(c)`、`t115_wait4_negpid(c)` 与 `t_t115(c)` 并在 main 注册（不改任何既有 check 文案/期望值/夹具）。在受影响的宿主档（`linuxabi` 与 `linuxabifork`，用 `tools/coverage_gate.py` 的用例定义编译运行）上 `0 failed`、`LINUX-ABI HOST OK`、改动文件 0 Warning；新增断言至少覆盖：
   - rseq（`linuxabi` 档即跑）：`rseq(0, 32, 1) -> 0`（未注册幂等）；`rseq(area, 32, 1) -> -EINVAL`；`rseq(area, 16, 1) -> -EINVAL`；`rseq(area, 32, 2) -> -EINVAL`；`rseq(area, 32, 3) -> -EINVAL`；`rseq(area, 32, 0) -> 0` 注册后 `rseq(0, 32, 1) -> 0` 且 `arkrtos_linux_abi_rseq_preempt(c) == 0u`（注销后中止点不动帧）；`rseq(0, 32, 0) -> 0`。
   - wait4 负 pid（`ARKRTOS_USE_LINUX_FORK == 1` 守卫，`linuxabifork` 档跑）：父 7 经两次 `clone` 得子 2、3（继承 pgid 7），`setpgid(3, 3) -> 0` 使子 3 自成组，子 2、3 分别以退出码 4、5 置退出：`wait4(-3, WNOHANG) -> 3` 且 status = `5 << 8`；`wait4(-2, WNOHANG) -> -ECHILD`（子 2 pgid=7 ≠ 2）；`wait4(-7, WNOHANG) -> 2` 且 status = `4 << 8`；`wait4(-2147483648, WNOHANG) -> -ECHILD`（`INT32_MIN` 不崩）；`pid == 0` 仍 any（子 5 自成组后 `wait4(0, WNOHANG)` 仍能收到 5）；tracee 路径用 `t100_setup_nonparent(c, 7)` 构造（父 5 的子 2、tracer 7，tracee eff pgid = 5）：入口停后 `wait4(-5, WNOHANG) -> 2`（`(SIGSTOP<<8)|0x7f`）、`wait4(-7, WNOHANG) -> -ECHILD`；已报后 `wait4(-5, WNOHANG) -> 0`（存活 tracee 按 pgid 匹配）、`wait4(-7, WNOHANG) -> -ECHILD`；`t100_exit2(0x2A, 1u, 0u)` 后 `wait4(-5, WNOHANG) -> 2` 且 status = `0x2A << 8`、`wait4(-7, WNOHANG) -> -ECHILD`。
   - 既有冻结断言不变：`rseq(area, 32, 1) -> -EINVAL`（宿主 10201 行）与 T99 W3 `wait4(0, WNOHANG) -> 2` 等原样通过。
4. **反假绿**：
   - 不删/改既有 check、不放宽 `==`、不改夹具与门禁脚本、不改判据文档 §2 数值；
   - Makefile 依赖判据必须有 HEAD 原版对照（不重建）证明缺口真实存在；
   - 不改 `tools/smp_sym_gate.py`（用户 WIP）、不改 `tools/coverage_gate.py` / `tools/coverage_baseline.json`、不 `--update`、不跑全量 `ci_gate` 冒充证据；不碰用户 WIP 与未跟踪 WIP；
   - 临时副本、探针脚本、日志不写进主工作区或提交；提交后核对主工作区 `git status --porcelain` 保持 230。
5. **文档一致性**：本判据 §4 回填；`docs/已知限制.md`/`.en.md`（rseq 边界 ④ 收窄 + 新增 T115 行）、`docs/Linux可执行文件兼容-系统调用ABI.md`/`.en.md`（rseq 边界 ④）、`docs/欠账盘点.md`（blob 法）、`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）、`docs/README.md`/`docs/README.en.md` 索引同步；`check_encoding_eol()`、`check_doc_index()` 通过。
6. **提交流程**：冻结提交只含 T115 判据文档 + 两个 README 索引；实现提交含 Makefile、`arkrtos_linux_abi.c`、`test_linux_abi_host.c` 与 §4 回填（欠账盘点经 blob 法入 index，工作树 WIP 保留）；均逐文件 `git add`，不 `git add .`，不碰用户 WIP，只推 `origin master`；主工作区 `git status --porcelain` 保持 230 行。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：`example/qemu_loongarch64/Makefile` 两条夹具规则补 `$(CFG_STAMP)`；`kernelsrc/src/arkrtos_linux_abi.c` 的 `lx_rseq` 放行 `RSEQ_FLAG_UNREGISTER`（空指针注销）与 `lx_wait4` 负 pid 按 pgid 匹配；`kernelsrc/tests/test_linux_abi_host.c` 新增 `t115_*` 断言。
- 局部验证读数（临时副本，不提交）：Makefile 依赖改前/改后对照（两档 `sha256` 变化 vs 不变、构建日志）、`linuxabi`/`linuxabifork` 宿主档编译运行结果（0 failed、0 Warning）、文档编码/换行/索引检查结论。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/Linux可执行文件兼容-系统调用ABI.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现落点（判据 1，成立）

- `example/qemu_loongarch64/Makefile`（`git diff --numstat` = `2 2`）：`$(LXSIG_ELF): $(LXSIG_SRC) $(CFG_STAMP)`、`$(LXRSEQ_ELF): $(LXRSEQ_SRC) $(CFG_STAMP)` 两行依赖补配置戳；编译命令行、`LXSIG_EXTRA`/`LXRSEQ_DEFS`/`CFG_STAMP`/`CFG_SIG` 定义、其余夹具规则与变量均未动（与 `$(LXFORK_ELF)` 同款）。
- `kernelsrc/src/arkrtos_linux_abi.c`（`git diff --numstat` = `34 4`）：
  - 新常量 `#define LX_RSEQ_FLAG_UNREGISTER (1u)`（`LX_RSEQ_BYTES` 旁）；
  - `lx_rseq()`：`len != 32` 单独判 `-LX_EINVAL`；`flags` 非 `0`/非 `1` → `-LX_EINVAL`；`flags == 1 && area != 0` → `-LX_EINVAL`；`flags == 1 && area == 0` 落到既有 `area == 0` 注销分支（清 `s_rseq_area[slot]` 返 0，幂等）；`flags == 0 && area != 0` 注册分支逐字节保持；`slot < 0 → -LX_ESRCH` 次序不变；`lx_rseq_fixup`/`arkrtos_linux_abi_rseq_preempt`/`arkrtos_linux_abi_rseq_cpu_update` 未动；
  - `lx_wait4()`：`me <= 0` 检查后加 `if(pid < -1){ match_pgid = 1u; want_pgid = (uint32)(0u - (uint32)pid); }`；`s_child[]` 循环在 pid 过滤后加与 `lx_waitid()` 同款 pgid 过滤 `if((match_pgid != 0u) && ((uint32)lx_proc_eff_pgid(s_child[i].pid) != want_pgid)) continue;`；`lx_pt_tracee_stop`/`lx_pt_tracee_exit`/`lx_pt_tracee_alive` 三处调用由 `(me, pid, 0u, 0u)` 改传 `(me, pid, match_pgid, want_pgid)`；`pid == -1`/`0`/`> 0` 行为不变；`lx_waitid()`/`lx_pt_tracee_*`/`lx_proc_eff_pgid` 未动。
- `kernelsrc/tests/test_linux_abi_host.c`（`git diff --stat` = `172 insertions(+), 0 deletions(-)`）：在 `/* T86-END */` 前的 `#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)` 块内新增 `t115_rseq_unregister(c)`、`t115_wait4_negpid(c)`（`#if (ARKRTOS_USE_LINUX_FORK == 1)` 守卫）与 `t_t115(c)`，main 在 `t_t103(&c);` 后注册 `t_t115(&c);`；既有 check 文案/期望值/夹具未改。
- 未改：QEMU 夹具、`tools/linux_abi_gate.py`（`[rseq]` 16 条 pin）、`tools/fork_gate.py`（`RSEQ_CHECKS`/`RSEQ_THREAD_CHECKS` 16/20 与 `[fork]` 310 条 pin）、`tools/coverage_gate.py`、`tools/coverage_baseline.json`（未 `--update`）。

### 4.2 Makefile 依赖实测（判据 2，正向 + 反假绿对照，成立）

口径：干净副本（冻结提交 `5b07515` 的 `git archive HEAD` 解包）——「改后」副本把 `example/qemu_loongarch64/Makefile` 换成工作树版本，「对照」副本保持 HEAD 原版；各用独立 `BUILD`（命令行 `BUILD=` 覆盖）；交叉工具链用 Makefile 默认 `TOOLCHAIN`/`CROSS`（`loongarch64-newlib-elf-`），每次构建 `rc=0`、日志 `warning:` 计数 0。

| 副本 | 目标 | 默认档 `sha256` | 换 `EXTRA_CFLAGS` 后 `sha256` | 结论 | 编译行变化 |
|---|---|---|---|---|---|
| 改后 | `linux_signal.elf` | `921af0dee03876f5852882213d84b07b22d4d7510e6b9e3eee609111f3c8cf19` | `702e1459a18f7e3951681ab5bddb950fdd81862e03751bc969d5ff9b886d9373`（`-DARKRTOS_USE_LSX=0`） | **重建且变化** | `-mlsx` 1 → 0 |
| 改后 | `linux_rseq.elf` | `92c82053f60955ab9a0ff6b8941030b068f2e2b3972b38dc2cab58e67acf105c` | `7390053cba60fc96fb946784d74737fbe9c94ad9be0ce28e89e8e99871ff4a1f`（`-DARKRTOS_USE_LINUX_FORK=1 -DARKRTOS_USE_LINUX_THREAD=1`） | **重建且变化** | `-DARKRTOS_USE_LINUX_THREAD=1` 0 → 1 |
| 对照（HEAD 原版） | `linux_signal.elf` | `921af0de…f19` | `921af0de…f19`（同 `-DARKRTOS_USE_LSX=0`） | **不重建、不变**（up to date） | `-mlsx` 仍 1（旧 ELF 被复用） |
| 对照（HEAD 原版） | `linux_rseq.elf` | `92c82053…05c` | `92c82053…05c`（同 fork+thread 叠档） | **不重建、不变**（up to date） | `-DARKRTOS_USE_LINUX_THREAD=1` 仍 0 |

- 改后副本两次构建均重新调用编译器（`linux_signal.c` / `linux_rseq.c` 出现在第二次 make 输出），对照副本第二次 make 无编译行 → 缺口真实存在，修法打中的是 `$(CFG_STAMP)` 这一条依赖。
- 单独 `EXTRA_CFLAGS=-DARKRTOS_USE_LINUX_THREAD=1`（不叠 fork 档）也在改后副本上跑过：仍触发重建（戳变），但命令行无 `-DARKRTOS_USE_LINUX_THREAD=1`、ELF `sha256` 不变——原因见 4.4 第 1 条（`ARK_THREAD_ON` 定义在 `ifneq ($(ARK_FORK_ON),)` 块内），故判据 2 的 rseq 一档按真实线程档（fork+thread 叠档）取读数。

### 4.3 宿主测试与 0 Warning（判据 3，成立）

- 用 `tools/coverage_gate.py` 的用例定义（`linuxabi` / `linuxabifork` 两档，同一份 `test_linux_abi_host.c` + `arkrtos_linux_abi.c`，带 `--coverage` 与各档 `ldflags`）编译运行：
  - `linuxabi`：`LINUX-ABI HOST OK 14495 checks, 0 failed`；覆盖率 91.39%（ex=15216 inst=16649，T114 为 15212/16645）。
  - `linuxabifork`：`LINUX-ABI HOST OK 17062 checks, 0 failed`；覆盖率 93.43%（ex=17182 inst=18390，T114 为 17170/18378）。
  - 两档 0 failed，既有冻结断言（宿主 10201 行 `rseq(area, 32, 1) -> -EINVAL`、T99 W3 `wait4(0, WNOHANG) -> 2`）原样通过。
- 新增断言覆盖：`rseq(0,32,1)->0`（未注册幂等）、`rseq(area,32,1)->-EINVAL`、`rseq(area,16,1)->-EINVAL`、`rseq(area,32,2)->-EINVAL`、`rseq(area,32,3)->-EINVAL`、`rseq(area,32,0)->0` 后 `rseq(0,32,1)->0` 且 `arkrtos_linux_abi_rseq_preempt(c)==0u`、`rseq(0,32,0)->0`；`wait4` 负 pid（`linuxabifork` 档）：`wait4(-3)->3`（`5<<8`）、`wait4(-2)->-ECHILD`、`wait4(-7)->2`（`4<<8`）、`wait4(0x80000000)->-ECHILD`、`wait4(-1)`/`wait4(0)` 仍 any；tracee 路径：入口停后 `wait4(-7)->-ECHILD` 且不写 status、`wait4(-5)->2`（`(19<<8)|0x7f`）、已报后 `wait4(-5,WNOHANG)->0` 与 `wait4(-7)->-ECHILD`、`t100_exit2(0x2A,1u,0u)` 后 `wait4(-7)->-ECHILD` 与 `wait4(-5)->2`（`0x2A<<8`）。
- 改动文件 0 Warning：按 `tools/warn_gate.py` 的十二条选项（`-Wall -Wextra -Wshadow -Wmissing-prototypes -Wstrict-prototypes -Wold-style-definition -Wconversion -Wcast-qual -Wwrite-strings -Wpointer-arith -Wundef -Wbad-function-cast`）对两档的 `test_linux_abi_host.c`、`arkrtos_linux_abi.c` 各做一次 `-fsyntax-only`（同一套 `defs`/`incs`）：四组全部 `rc=0 warnings=0`。

### 4.4 偏离与诚实边界

1. **rseq 线程档的 `EXTRA_CFLAGS` 必须叠在 fork 档上**：`ARK_THREAD_ON` 定义在 `ifneq ($(ARK_FORK_ON),)` 块内（`example/qemu_loongarch64/Makefile` 687 / 750 行，原文注释已写「它必须叠在 fork 档上」）。单独给 `-DARKRTOS_USE_LINUX_THREAD=1` 不是合法档位：改后副本仍重建（戳变）但命令行不含该宏、ELF 不变。判据 2 的 rseq 一档因此按真实线程档 `-DARKRTOS_USE_LINUX_FORK=1 -DARKRTOS_USE_LINUX_THREAD=1` 取读数（`sha256` 变化、编译行出现 `-DARKRTOS_USE_LINUX_THREAD=1`），判据 2 的数值未改。`LXRSEQ_DEFS` 与 `ARK_THREAD_ON` 的既有作用域不在本批改动范围内，只登记。
2. **`RSEQ_FLAG_UNREGISTER` 是偏差契约**（同 §1.2 第 2 条）：只接受 `flags == 1 && area == 0`（返 0，幂等注销），`flags == 1 && area != 0` 仍 `-EINVAL`（Linux 对已注册指针会注销成功）；原因保持 QEMU 夹具 625 行与宿主 10201 行两条冻结断言。
3. **`wait4(pid == 0)` 仍按 any**（同 §1.2 第 3 条），保持 T99 W3；`pid < -1` 用 `lx_proc_eff_pgid` 与 `waitid` 的 P_PGID 同口径；`pid == -1` 仍 any。
4. **局部验证 + 用户确认后复跑全量**：交付当时只跑局部验证（受影响宿主档编译运行、Makefile 依赖实测），两档覆盖率数字来自局部 `coverage_gate.measure` 单跑，基线文件未动、未 `--update`；用户 2026-12-25 确认后已复跑全量 `ci_gate` 与 13 档覆盖率并集，读数见 §4.5。
5. 临时副本、脚本与日志只在临时目录，不进主工作区、不提交；主工作区用户 WIP（16 个 M + 214 个未跟踪）原样。
6. 只验宿主档与交叉工具链夹具构建，**不声称 QEMU 夹具新语义**（夹具与门禁脚本按 §1.1 未改，`[rseq]`/`[fork]` 条数 pin 不变）。

### 4.5 全量门禁与 13 档覆盖率并集（用户确认后复跑，2026-12-25）

- **口径**：HEAD `7cf40f9`（工作树 = 该提交 + 既有 16 个未提交 WIP 与 214 个未跟踪 WIP，未动）；在进程树外由 WMI `Win32_Process.Create` 拉起 Git Bash 跑；环境为 `source env.sh` + `PATH` 前置 `ucrt64/bin`、`ARK_ANALYZER_CC` 指 `riscv64-unknown-elf-gcc-10.2.0`、`PYTHONUTF8=1`、`TMP/TEMP/TMPDIR` 用 Windows 绝对路径；**Python 直接调用**（不套 `env -u PYTHONHOME -u PYTHONPATH` 包装——msys2 的 `env` 会丢 `TMP/TEMP/TMPDIR`，`tempfile` 退到 `C:\Windows\Temp` 权限拒绝造成大面积假红）。
- **断点续跑**（沿用 T114 的临时续跑器，不入库，不改 `tools/ci_gate.py`、`tools/coverage_gate.py` 与覆盖率基线）：每个检查/用例独立子进程，读数逐项写盘；看门狗到点杀进程树记 `timeout`；互斥泳道沿用 `ci_gate` 的 `EXCLUSIVE_CHECKS`；`meta.json` 记录 HEAD + `git status --porcelain` 指纹 + 两个门禁脚本 sha256，本次按 HEAD `7cf40f9` 用 `--fresh` 重取读数。140 项检查与 157 个覆盖率用例均一次跑完（0 `timeout` / 0 `died`），未触发续跑；13 档并集由同一批覆盖率读数汇总（口径同 `union_stat.py`：`mods` 含 `arkrtos_linux_abi.c` 的 13 个用例）。
- **`tools/coverage_gate.py` 口径（并行 157 个用例 / 8 子进程，10:14:21–10:15:54，1 分 33 秒）** → `COVERAGE-GATE OK`（83 个模块，行覆盖率均不低于基线；`arkrtos_linux_abi` 98.14%，基线 97.60 未改、未 `--update`；157 个用例全部 `ok`、0 条 `FAIL`）。
- **13 档覆盖率并集**（同 HEAD、同一批读数）：逐档 `linuxabi` 91.39%（ex=15216 inst=16649）、`linuxabifork` 93.43%（17182/18390）、`linuxabi64` 91.48%（15354/16784）、`linuxabioff` 空目标、`linuxabifutex` 94.08%（16422/17455）、`linuxabifilemap` 91.55%（15683/17131）、`linuxabiselect` 94.62%（17821/18834）、`linuxabisocket` 97.65%（20497/20991）、`linuxabi64sock` 97.37%（20444/20996）、`linuxabisched` 91.56%（15536/16969）、`linuxabiarm` 9.89%（1651/16694）、`linuxabiarmfilemap` 9.80%（1684/17180）、`linuxabisigio` 91.48%（15350/16779）→ **UNION 98.14% ex=24148 inst=24606（98.1387%）**，未覆盖 458 行（与 T114 的 24136/24594、未覆盖 458 行相比，未覆盖行数持平，分母 +12 行来自本批新增代码）。
- **`tools/ci_gate.py --jobs 8 --timeout 2400`**（10:16:28–10:40:56，总耗时 24 分 28 秒）→ **141 passed / 2 failed / 0 skipped（local profile）**。两项 FAIL 如实记录、不属 T115 回归、不重跑挑绿：
  - `api-doc`：`reference is stale, regenerate and commit it`。该门禁按实现会把 `docs/api/Ark RTOS_API参考.md` 重生成到工作树再 `git diff`；本次差异来自用户未提交 WIP `kernelsrc/port/loongarch/la64/arkrtos_port.c` 的 `arkrtos_port_paging_install_space_window` 注释（7 行 + / 4 行 −），与 T113/T114 §4.5 同源同差异，属既有 WIP 欠账；门禁写出的生成结果已按规则还原，未提交（还原后工作树回到 230 行、16 个 ` M`）。
  - `smp-sym`（103.8s）：夹具输出 `x00000001 200/200 0x0000000a 0x00254a60 0x0045d7d0 guard=0x0000ed01`、`18: 0x00000002 14/14 0x000000ff 0x0025bdf0 0x004672e0 guard=0x0000ed01`、`19: 0x00000001 12/12 0x00000012 0x02000000 0x023fb760 guard=0x0000ed01`、`bogus=0x00000000`（四项全 0）——属 T110 已定性的 `smp-sym` 慢 tick 间歇项（T111/T114 均记录同类），非 T115 改动面（本批只动 `example/qemu_loongarch64/Makefile` 两条依赖、`arkrtos_linux_abi.c` 的 `lx_rseq`/`lx_wait4`、宿主测试）。
  - 其余与 T115 相关的项全绿：`linux-abi-host`（59.7s，14495 checks / 0 failed）、`linux-abi`（13.3s，QEMU 15 checks + exit 7）、`linux-abi-cov`（已实现 327 / `LX_SYS_*` 353，100.00%）、`warn-clean`（322 个宿主可编 TU）、`coverage-host`（83 个模块）、`la64-build`（0 warning / 0 error）、`fork`（十档 QEMU）、`encoding`（1 个 vendored 文件仍 GBK）、`doc-index`（222 docs pages）、`icount-stack`（十档构建 + `-icount shift=5` 纯跑）等。
- **口径**：§4.4 第 4 条是交付当时的局部验证状态，本小节是用户 2026-12-25 确认后的复跑读数；不声称全量 0 失败，两项 FAIL 如实记录（`api-doc` 为既有 WIP 欠账、`smp-sym` 为 T110 已定性间歇项），均不属 T115 回归。

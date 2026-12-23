# T107：LASX 向量上下文保存与 lxstat enosys=1 修复（选型与判据，起批前冻结）

日期：2026-12-23　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按用户指令「修复掉 LASX（$xr0..$xr31）不保存，用到 Ecode=13 INE；lxstat enosys=1」：两件事一起做掉——(1) 把 LoongArch LASX 的 `$xr0..$xr31`（每个 256 位）纳入任务上下文切换保存/恢复（帧长从 LSX 档的 1040 字节涨到 2080 字节，槽区 32×32 字节、`xvst`/`xvld` 32 字节对齐，EUEN.ASXE 置位，新开关 `ARKRTOS_USE_LASX` 在 qemu_loongarch64 板级默认开），并在 QEMU 上实跑出 `[lasx]` 跨切换自检读数；(2) 订正 T105/T106 把 `lxstat enosys=1` 说成「busybox 自带探测」的误读——真实未实现号是 **99 `set_robust_list`**（musl 启动无条件调用，futex 关档时该号落进 dispatch default 回 `-ENOSYS`，旧失败环写死占位符 `0xFFFFFFFF` 把号抹掉了），把 `set_robust_list`/`get_robust_list` 移出 `ARKRTOS_USE_LINUX_FUTEX` 档无条件编译、失败环改记真实号，并在 QEMU busybox 上复跑出 `lxstat enosys=0`；先冻结本判据推 gitee，再回填读数。

## 1. 选型

### 1.1 逐条选型依据

- **现状（缺口所在）**：
  - `kernelsrc/port/loongarch/la64/arkrtos_context.S` 的 `LA_FRAME_BYTES` 在 LSX 档为 1040（GPR 0..255、FPR 256..511、FCSR 512、LSX 槽 528..1039），只保存 `$vr0..$vr31`；`EUEN` 只置 SXE（bit1），ASXE（bit2）保持 0，真实 LASX 指令会落 Ecode=13 INE（T105/T106 列为已声明边界）。
  - `kernelsrc/src/arkrtos_linux_abi.c` 里 `set_robust_list`/`get_robust_list` 的 `case`、`lx_robust_set`/`lx_robust_get`、`s_robust_head/len` 数组与 `LX_ROBUST_LIST_LIMIT`/`LX_ROBUST_HEAD_MIN` 宏全部包在 `#if (ARKRTOS_USE_LINUX_FUTEX == 1)` 内，而 `config/qemu_loongarch64_defconfig` 未开 `ARKRTOS_USE_LINUX_FUTEX`（默认 0）→ 号 99/100 落 `lx_dispatch` 的 default → `-ENOSYS`。T106 诊断探针（`exec /mnt/ram/busybox echo hi` 后 `lxstat`）实证失败环最后两条为 `nr 99 set_robust_list ret -38 arg 2021a100 00000018 00000000` 与 `nr 78 ? ret -2 ...`；旧失败环写死 `lx_note_fail(0xFFFFFFFFu, ...)`，把 99 记成 `nr 4294967295`，才被误读成「busybox 自带探测」。
- **本批选型一：LASX 帧布局（方案 A，在既有 LSX 帧上向后追加槽区）**：
  - `LA_FRAME_BYTES`：`#if (ARKRTOS_USE_LASX == 1)` → 2080；`#elif (ARKRTOS_USE_LSX == 1)` → 1040；`#elif (ARKRTOS_USE_FPU == 1)` → 528；否则 256。`arkrtos_port.c` 同步：`LA_FR_SIZE (2080u)`、`LA_FR_WORDS (260u)`（在 `ARKRTOS_USE_LASX == 1` 分支，位于 LSX `#elif` 之前）。
  - LASX 槽区在帧偏移 1040..2079（32 个寄存器 × 32 字节）。`xvst`/`xvld` 硬性要求 32 字节对齐：保存/恢复各用一条对齐算式 `addi.d $t0, $base, 1056; srli.d $t0, $t0, 5; slli.d $t0, $t0, 5`——基址本身 32 对齐时得 1056、偏 16 时得 1040（两种帧基址对齐都能落到 32 对齐槽区），最大偏移 992+32=1024，槽区尾部不越界。`$t0` 原值已在帧偏移 88 保存，借用安全。
  - `LA_FP_SAVE` / `LA_FP_RESTORE` 在 FCSR 保存之前插入 `#if (ARKRTOS_USE_LASX == 1)` 段：对齐算式 + 32 条 `xvst $xrN, $t0, 32*N` / `xvld $xrN, $t0, 32*N`。
  - EUEN：`start.S` 与 `arkrtos_context.S` 次核入口 `arkrtos_smp_secondary_entry` 在 LASX 档置 ASXE（`ori $t1/$t2, $zero, 0x4`），LSX 段仍只置 SXE（0x2）；ASXE 未开时第一条 `xvld` 直接 Ecode=13 INE（显式故障，不会静默算错）。
  - 帧在任务栈上（`eentry` 与 `arkrtos_port_switch_task_inline` 用 `addi.d $sp, $sp, -LA_FRAME_BYTES`），2080 字节 > 原来 512 字（2048 字节）栈，所以 `example/qemu_loongarch64/main.c` 的 `TASK_STACK_WORDS` 与各夹具栈 `s_fcsr_stack_a/b`、`s_lsx_stack_a/b`、`STKGUARD_STACK_WORDS`、`s_lasx_stack_a/b` 统一调大到 1024 字；`config/qemu_loongarch64_defconfig` 的 `ARKRTOS_TIMER_TASK_STACK_WORDS` 512→1024 并用 `tools/kconfig/genboard.py --write` 重新生成板级头。
  - 开关：`kernelsrc/include/arkrtos_config.h` 新增 `ARKRTOS_USE_LASX` 裸默认 0，`#if (ARKRTOS_USE_LASX == 1) && (ARKRTOS_USE_LSX == 0)` → `#error`（LASX 依赖 LSX 档的帧与 EUEN 路径）；`config/kconfig/board/Kconfig.qemu_loongarch64` 新增 `config ARKRTOS_USE_LASX`，`config/qemu_loongarch64_defconfig` 加 `ARKRTOS_USE_LASX=y`；`tools/kconfig/genboard.py` 的 guard 列表加 `("guard", "ARKRTOS_USE_LASX", "bool")`（生成 `#ifndef` 默认 1 的 guard，`-DARKRTOS_USE_LASX=0` 仍可无告警压回）。
- **本批选型二：`set_robust_list`/`get_robust_list` 移出 FUTEX 档**：
  - Linux 语义下登记链头与 futex 是否启用无关（`set_robust_list` 永远成功，musl 进程启动代码无条件调用一次）。把 `s_robust_head/len` 数组、`LX_ROBUST_LIST_LIMIT`/`LX_ROBUST_HEAD_MIN` 宏、`lx_robust_set`/`lx_robust_get` 与 dispatch 的两个 `case` 全部移出 `#if (ARKRTOS_USE_LINUX_FUTEX == 1)`，无条件编译。
  - `lx_robust_exit`（退出时按链把挂着的字标 `FUTEX_OWNER_DIED` 的清理）仍留在 FUTEX 档——没有 futex 档时 `FUTEX_OWNER_DIED` 无法表达，如实列为边界；但 `arkrtos_linux_abi_on_task_exit` 两个分支（FORK/非 FORK）在 FUTEX 块之后无条件清 `s_robust_head/len[task_id-1]`（任务号会被复用，退出必须清槽，防新任务拿到旧任务的链头），`arkrtos_linux_abi_reset` 同样无条件归零两数组。
  - `lx_dispatch` 的 default 分支把 `lx_note_fail(0xFFFFFFFFu, ...)` 改为 `lx_note_fail(num, ...)`（记规范化之后的真实号，不再抹掉诊断线索）。
  - 宿主测试 `kernelsrc/tests/test_linux_abi_host.c`：订正旧断言「未知号在环里记成 0xFFFFFFFF」为真实号 300；新增 `t_t107`（`set_robust_list` 长度不足/未对齐/空指针 → `-22`、正常登记 → `0`；`get_robust_list` 查自己 → `0` 回读链头与长度、查别的 pid → `-3`；`arkrtos_linux_abi_on_task_exit(7)` 后回读为 0 且槽清零）。
- **本批选型三：QEMU 夹具与门禁扩展**：
  - `example/qemu_loongarch64/main.c` 新增 `#if (ARKRTOS_USE_LASX == 1)` 夹具：`LASX_ROUNDS 50`、`LASX_WORDS 256`（32×8 个 32 位字）、`s_lasx_pat_a/b`/`out_a/b` `aligned(32)`、`lasx_load_all`/`lasx_store_all`（32 条 `xvld`/`xvst`）、`lasx_fill_pattern`、`lasx_self_loop`（两个任务各拿一份不同图案，每轮全量装入 → 睡 1 ms 必被切走 → 全量存回 → 与自己的图案逐字比对；前置对照不经切换；打印 `[lasx] pre bad=0 ...` 与 `[lasx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (xr0..xr31 per task across switches)` 或 FAIL），在 LSX 注册块之后注册（优先级 17）。
  - `tools/lsx_gate.py` 原地扩展为 LSX+LASX 双向 + 三档构建：A1 `switch-default` 增 LASX 默认 0 + 依赖 `#error`；A2 `board-enable` 增 Kconfig/defconfig/guard；B `frame-size` 增 LASX 2080/260、32 条 `xvst`/`xvld`、对齐算式出现 ≥2 次；C `euen` 增 start.S 与次核入口 LASX 段 `ori ..., $zero, 0x4` 且 LSX 段仍只 0x2；D 默认档判据增 `[lasx] pre`×2 与跨切换 PASS 行（`[lasx]` 行数 = pre+1）；E 关档（`-DARKRTOS_USE_LSX=0`）须 0 条 `[lsx]`/`[lasx]`；E2 新增 `lasx-off-build`（`-DARKRTOS_USE_LASX=0` 重建 + QEMU：0 条 `[lasx]`、`[lsx]` PASS 与 `[fcsr]` PASS 仍在）；解析器自检扩到 LSX/LASX 各 4 种坏法 + 关档 4 种坏法。

### 1.2 诚实边界

1. **只改本批列出的文件**：`kernelsrc/port/loongarch/la64/arkrtos_context.S`、`kernelsrc/port/loongarch/la64/arkrtos_port.c`、`kernelsrc/include/arkrtos_config.h`、`example/qemu_loongarch64/start.S`、`example/qemu_loongarch64/main.c`、`board/qemu_loongarch64/arkrtos_board_config.h`、`config/kconfig/board/Kconfig.qemu_loongarch64`、`config/qemu_loongarch64_defconfig`、`tools/kconfig/genboard.py`、`kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`、`tools/lsx_gate.py`、本判据文档与回填文档；不碰用户 17 个 WIP M 文件与未跟踪 WIP（`arkrtos_port.c` 与 `docs/欠账盘点.md` 含用户 WIP，提交走 blob 法，只提交 HEAD blob + 本批改动）。
2. **LASX 只保存/恢复 `$xr0..$xr31` 的寄存器内容**：不含 `$xr0..$xr31` 之外的 LASX 控制/状态寄存器（无新增 CSR 保存）；不声称支持内核内使用 LASX 指令。
3. **帧长 2080 的代价**：任务栈必须 ≥ 2080 字节；本批把 example 夹具与定时器任务栈调到 1024 字（4096 字节），其它未调栈的配置在开 LASX 时可能栈溢出——由开关默认关（裸默认 0）兜住，只有板级 defconfig 显式 `=y` 才开。
4. **futex 关档时无 robust 退出清理**：`set_robust_list` 登记与 `get_robust_list` 回读成立，但进程退出时不会按链把挂着的 futex 字标 `FUTEX_OWNER_DIED`（无 futex 档时该位无法表达）；本批不打开 `ARKRTOS_USE_LINUX_FUTEX`，如实列边界。
5. **`lxstat enosys=1` 的订正只针对号 99**：QEMU 复跑以 `lxstat` 读数 `enosys=0` 为准；其它未实现号仍按 default 回 `-ENOSYS` 并如实计数（失败环现在记真实号）。
6. **不碰覆盖率与全量门禁**：不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不 `--update`；不自行跑全量门禁 / `ci_gate` / 13 档并集（须用户明确确认）；只跑局部：五档宿主构建与测试、`tools/lsx_gate.py`（默认 + LSX=0 + LASX=0 三档）、QEMU busybox `lxstat` 读数。
7. **不改以前冻结文档的判据原文**：T105/T106 及以前文档 §2 数值原样保留；本批只冻结 T107，并在回填时订正 T105/T106 里「enosys=1 是 busybox 自带探测」「LASX 未做属已声明边界」的表述为指向 T107 的现状说明（不改其 §2 判据数值）。
8. **QEMU 读数用同一份 Debian 官方 busybox**：沿用 T105 已签名的 `busybox.deb.signed`（2,111,248 B，sha256 `a66abe2d473bad5f24db6d347eeb8ff6392e21eb2ec1893262618cc1a62503d4`），不本地重编译；镜像参数沿用 `WIN_VA=0x120000000 EXTRA_CFLAGS="-DARKRTOS_LINUX_ABI_SYSSTAT=1"`。
9. **不含本机路径**：新增/修改的文档不写本机绝对路径、工具链路径、探针路径；`docs/欠账盘点.md` 修改走 blob 法，保持 `git diff --numstat -- docs/欠账盘点.md` 为 `2 2`，逐文件 `git add`，绝不 `git add .`。
10. **文档格式**：README/欠账盘点/已知限制 LF，`docs/Linux二进制100%兼容-口径与路线图.md` CRLF；中文页与英文页同步；`check_encoding_eol()` 与 `check_doc_index()` 直接调用通过。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **LASX 开关与板级默认（正向）**：`arkrtos_config.h` 有 `ARKRTOS_USE_LASX` 裸默认 0 且 LASX=1/ LSX=0 时 `#error`；`Kconfig.qemu_loongarch64` 有 `config ARKRTOS_USE_LASX`、defconfig 有 `ARKRTOS_USE_LASX=y`、板级头 guard 默认 1；`genboard.py --check` 通过。
2. **LASX 帧与 EUEN（正向）**：`arkrtos_context.S` 在 LASX 档 `LA_FRAME_BYTES 2080`、`arkrtos_port.c` `LA_FR_SIZE (2080u)`/`LA_FR_WORDS (260u)`；保存与恢复段各有 32 条 `xvst`/`xvld $xr{i}, $t0, 32*i` 且各含 32 字节对齐算式；`start.S` 与次核入口在 LASX 段置 `0x4`（ASXE），LSX 段仍只 `0x2`（SXE）。
3. **宿主测试（正向，数值冻结为「五档 0 failed、0 Warning」）**：五档宿主构建与运行（default / fork / 64 / socket / 64sock，沿用 T98 脚本）全 **0 failed、0 Warning**；`t_t107` 断言覆盖 `set_robust_list` 参数校验（长度不足/未对齐/空指针 → `-22`、正常 → `0`）、`get_robust_list` 回读与跨 pid `-3`、任务退出清槽；原「未知号记成 0xFFFFFFFF」断言订正为真实号 300。
4. **`tools/lsx_gate.py` 全项通过（数值冻结）**：`python tools/lsx_gate.py` 全部 8 项 PASS（`switch-default`、`board-enable`、`frame-size`、`euen`、`default-build`、`off-build`、`lasx-off-build`、解析器自检）；默认档与关档构建 **0 Warning**；默认档 QEMU 读数含两条 `[lasx] pre bad=0` 与一条 `[lasx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (xr0..xr31 per task across switches)`（`[lasx]` 行数 = pre+1），`[lsx]` 两条 pre + PASS 与 `[fcsr]` PASS 仍在；关 LSX 档（`-DARKRTOS_USE_LSX=0`）0 条 `[lsx]`/`[lasx]`；关 LASX 档（`-DARKRTOS_USE_LASX=0`）0 条 `[lasx]`、`[lsx]` PASS 与 `[fcsr]` PASS 仍在。
5. **QEMU busybox `lxstat` 正控（数值冻结）**：同一份签名 busybox（sha256 `a66abe2d…62503d4`）在默认档（含 `EXTRA_CFLAGS="-DARKRTOS_LINUX_ABI_SYSSTAT=1"`）上 `exec /mnt/ram/busybox echo hi` 后 `lxstat` 输出 **`enosys=0`**、`efault=0`、`mprotect=1`，失败环里不再有 `nr 99 set_robust_list` 与 `nr 4294967295`，`handled` 逐条计数原样回填 §4；全程 `app fault` 条数 **0**；`echo hi` 退出码 0、stdout 含 `hi`。
6. **反假绿**：
   - `[lasx]` 判据含前置对照（装完立刻存、不经切换）`pre bad=0` ×2，排掉「xvld/xvst 本身写错」；两份图案不同（`0xC3C30000` 与 `0x3C3C0000` 种子），跨切换 50 轮；ASXE 未开时 `xvld` 落 Ecode=13 INE（显式故障）；
   - 关 LASX 档（`-DARKRTOS_USE_LASX=0`）必须 0 条 `[lasx]` 且 `[lsx]` 仍 PASS，证明 `[lasx]` 读数来自开关；关 LSX 档必须 0 条 `[lsx]`/`[lasx]`；
   - 解析器自检覆盖 LSX/LASX 各 4 种坏法 + 关档 4 种坏法；
   - 宿主测试 `-Werror` 五档 0 Warning 必须真跑，不得只编一档；
   - 不得改 `tools/coverage_gate.py` / `tools/coverage_baseline.json` / `--update`，不得跑全量 `ci_gate` 冒充局部验证。
7. **文档一致性**：T107 §4 回填；`docs/欠账盘点.md`（blob 法，diff 保持 `2 2`）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）；`docs/已知限制.md`/`.en.md`（LF，去掉「LASX 不保存、Ecode=13 INE」边界与订正 `enosys=1` 说法，加 robust 登记/futex 关档清理边界与栈调大说明）；`docs/QEMU模拟器移植与验证.md`/`.en.md` 新增一节；`docs/功能开关.md`/`.en.md` 加 `ARKRTOS_USE_LASX`；`docs/真实Linux二进制-需求清单与差距.md`/`.en.md` 同步；`docs/README.md` 与 `docs/README.en.md` 索引各加 T107 行；如加证据行则同步 `tools/evidence_levels.tsv` 与 `docs/验证载体分级.md` 中英；编码/换行校验通过。
8. **提交流程**：冻结提交只含 T107 判据文档 + 两个 README 索引，逐文件 `git add` 后 `git commit` + `git push origin master`；实现提交只含本批代码/测试文件（`arkrtos_port.c` 走 blob 法，不带入用户 WIP）；回填提交只含 T107 §4 与各文档（`docs/欠账盘点.md` 走 blob 法）；均逐文件 add、不 `git add .`、不碰用户 WIP。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：`arkrtos_context.S`、`arkrtos_port.c`（blob 法）、`arkrtos_config.h`、`start.S`、`main.c`、`arkrtos_board_config.h`、`Kconfig.qemu_loongarch64`、`qemu_loongarch64_defconfig`、`genboard.py`、`arkrtos_linux_abi.c`、`test_linux_abi_host.c`、`lsx_gate.py`。
- 读数：五档宿主构建与测试读数（checks 数、0 failed、0 Warning）；`tools/lsx_gate.py` 8 项读数与三档构建 0 Warning；QEMU busybox `lxstat`（`enosys=0`）与 `app fault` 计数。
- 回填：本判据 §4；`docs/欠账盘点.md`（blob 法）；路线图（CRLF）；`docs/已知限制.md`/`.en.md`；`docs/QEMU模拟器移植与验证.md`/`.en.md`；`docs/功能开关.md`/`.en.md`；`docs/真实Linux二进制-需求清单与差距.md`/`.en.md`；T105/T106 相关表述订正；如加证据行则同步 `tools/evidence_levels.tsv` 与 `docs/验证载体分级.md` 中英。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

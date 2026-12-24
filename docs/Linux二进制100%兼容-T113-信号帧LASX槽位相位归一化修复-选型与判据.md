# T113：信号帧 LASX 槽位相位归一化修复 `[sig] lsx vr0 restored after sigreturn = 0 FAIL`（选型与判据，起批前冻结）

日期：2026-12-24　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

承接 T112 §4.3 的定性结论（LASX 槽位 32 字节相位在信号帧跨帧拷贝中翻转：保存帧基址 mod 32 = 0 → 槽在帧内偏移 1056，`rt_sigreturn` 恢复帧基址 mod 32 = 16 → `LA_FP_RESTORE` 的 `(base+1056)&~31` 取偏移 1040 读到 16 字节空隙全 0，`xvld $xr0` 把 `$vr0`（含 `$f0`）清零），开实现批 **T113**：在 LA64 port 层的信号帧导出/导入（`arkrtos_port_svc_frame_export` / `arkrtos_port_svc_frame_import`，全仓仅 `arkrtos_linux_abi.c` 的信号投递/`rt_sigreturn` 两处调用）做 **LASX 槽位相位归一化**——快照里的 LASX 数据统一存到规范位（帧内字节 1056..2079、字 132..259），1040..1055（字 130..131）恒为 0；导出按源帧基址相位取块，导入按目标帧基址相位写回并把非槽位空隙/尾部清 0。`LA_FP_SAVE/RESTORE` 的相位选槽算式与信号帧总长/`frame_reserve` 一概不动；`on_user=0`（内核静态 trap 栈，相位必翻）与 `on_user=1`（相位随内核栈深度可变）两条路径同时覆盖。先冻结本判据推 gitee，再实现、在干净副本重建 symtk 档复跑验证并回填。

## 1. 选型

### 1.1 逐条选型依据

- **T112 已确认的根因（已提交文档，只读复核）**：
  - `arkrtos_context.S` 的 `LA_FP_SAVE` / `LA_FP_RESTORE` 以帧基址相位选 LASX 槽起点：`t0 = (base+1056) & ~31`，基址 mod 32 = 0 时槽偏移 1056，mod 32 = 16 时槽偏移 1040（32 条 `xvst/xvld` 占 1024 字节，最大到帧尾 2080）。
  - 信号路径把 trap 帧经 `arkrtos_port_svc_frame_export` 整块 2080 字节线性拷进内核快照 `s_sigframe + LX_SIGFRAME_FIX_OFF`（592），再 `copy_to_user` 到 `fsp`；`rt_sigreturn` 时 `copy_from_user` 回来、`arkrtos_port_svc_frame_import` 整块线性装回当前 trap 帧。`frame_reserve` 的 `need = total + 128 = 2800`（≡16 mod 32），`fsp = (base - need) & ~15` 使信号帧基址与保存帧基址相位翻 16 字节（`on_user=0` 必翻；`on_user=1` 时 `base = sp_cur` 随内核栈深度可变 → 间歇）。
  - T112 内核仪表 13 次 FAIL 现场完全一致：保存帧基址 mod 32 = 0（槽偏移 1056 = A），`rt_sigreturn` 恢复帧基址 mod 32 = 16（按偏移 1040 取槽，读到 1040..1055 空隙 = 0）；未提交调试夹具归档 ③ 全 0（handler 内 `seen=A`、回主程序 `after` 全 0）。
- **为什么在 port 层做相位归一化（而不是其它候选）**：
  - 候选 ③（`frame_reserve` 把 `need` 向上取整到 32 的倍数）：只修 `on_user=0` 路径（`base = usp - 2080`，相位由 2080 与 need 决定），`on_user=1` 时 `base = min(usp-2080, sp_cur) = sp_cur`，相位仍随内核栈深度可变，不能根除；且改 `need` 会动 `frame_reserve` 的栈下界检查与总长语义。
  - 候选 ①（帧格式固定槽位、所有分配点基址 32 对齐）：要动 eentry/任务帧/栈初始化/`frame_reserve` 的 `base = usp - LA_FR_SIZE` 等全部假定，波及面最大、风险最高，本批不选。
  - 候选 ②（存相位位）：需要在快照里新增相位字段并改 `LA_FP_SAVE/RESTORE` 的选槽算式（`RESTORE` 读保存相位而非按当前基址算），同时动 `.S` 的保存/恢复宏与帧头布局，波及全部保存恢复点（eentry、次核入口、立即切换、resume 任务）。
  - **选定方案（导出/导入归一化）**：只动 `arkrtos_port.c` 的 `export/import` 两个函数、只影响 LA64 的信号快照路径（全仓仅 `linux_abi.c` 两处调用；宿主测试 `test_linux_abi_host.c` 用的是桩、不受影响）；`LA_FP_SAVE/RESTORE` 保持对称、`frame_reserve`/帧长/`LA_FR_WORDS` 不变；`on_user=0/1` 两条路径同时受益。快照规范布局：字 0..129（字节 0..1039，含 GPR/ERA/PRMD/FPR/FCSR/LSX）线性；字 130..131（1040..1055）恒 0；字 132..259（1056..2079）存 LASX 32×32 字节块。导出：源帧槽字偏移 `slot = ((((base + 1056) & ~31) - base) >> 3)` ∈ {130, 132}，前缀线性 + 空隙清 0 + 从 `src[slot .. slot+127]` 搬到 `dst[132..259]`；导入：`keep_plv = dst[PRMD] & 3`，前缀线性 + 按 `dst` 相位把 `src[132..259]` 写到 `dst[slot..slot+127]` + 其余空隙/尾部清 0 + 恢复 `PRMD` 低 2 位。非 LASX 档（`#if (ARKRTOS_USE_LASX == 1)` 为假）保持原线性拷贝指令不变。
- **调用点与契约核对（只读）**：`kernelsrc/include/arkrtos_hal.h` 的 `frame_export/import` 契约（帧长 `frame_bytes()`、import 只丢 `PRMD` 特权级两位）；`kernelsrc/port/loongarch/la64/arkrtos_port.c` 的 `frame_export/import` 现为整帧线性拷贝并保留 `PRMD` 低 2 位；`tools/smp_sym_gate.py` 为既有 gate（用户工作树有 1 行 WIP，不碰）；`docs/Linux二进制100%兼容-口径与路线图.md` 等文档同步按既有格式。
- **未在本批范围**：其它线性帧拷贝点（fork/clone/upcall 的帧落地）同样按 `LA_FR_WORDS` 整块拷贝，理论上也有相位翻转可能，但本批不声称已覆盖、不改、不测；`example/qemu_loongarch64/Makefile` 的夹具规则缺 `EXTRA_CFLAGS` 依赖仍只登记不修（T112 §1.1 已登记）；`[rseq] tick preemption aborted the critical section = 0 FAIL` 是 T110 未决的慢 tick 独立项，本批不涉。

### 1.2 诚实边界

1. **只改 LA64 port 的两个函数**：`kernelsrc/port/loongarch/la64/arkrtos_port.c` 的 `arkrtos_port_svc_frame_export` / `arkrtos_port_svc_frame_import`（`#if (ARKRTOS_USE_LASX == 1)` 分支），以及本判据文档、`docs/README.md`/`docs/README.en.md`、`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md`（blob 法，diff 保持 `3 3`）、`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。不改 `arkrtos_context.S`、不改 `frame_reserve`、不改 `LA_FR_WORDS`/`LA_FR_SIZE`、不改夹具与 Makefile、不改任何门禁脚本与覆盖率基线。
2. **不声称覆盖信号路径以外**：fork/clone/upcall 等其它整帧拷贝点本批不验不改；只声称 QEMU LA64 虚拟板（L2）信号帧路径验证通过，不声称真机。
3. **不把慢 tick 的 `[rseq]` FAIL 算作本批失败或修复对象**：慢 tick 下 `[rseq] tick preemption aborted the critical section = 0 FAIL` 是 T110 登记的独立既有项，本批只判 `[sig] ... restored after sigreturn = 1 ok` 行；`[rseq]` 逐次如实记录但不作为 T113 判据。fast tick 的 `[rseq] PASS` 仍照常记录（作为无回归旁证）。
4. **不碰用户 WIP**：16 个 WIP M 文件与 214 个未跟踪 WIP 原样，`tools/smp_sym_gate.py` 保持 `git diff --numstat`=`1 1`，`docs/欠账盘点.md` 走 blob 法保持 `3 3`，主工作区 `git status --porcelain` 保持 230 行。
5. **不自行跑全量门禁与覆盖率**：不自行跑全量 `ci_gate` / 13 档覆盖率并集（须用户明确确认）；只跑局部验证（干净副本 symtk 构建、QEMU fast/slow 复跑、`tools/lsx_gate.py` 局部门禁、文档编码/换行/索引检查）。
6. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文（README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制 LF、`docs/Linux二进制100%兼容-口径与路线图.md` CRLF；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`；`ci_gate.check_encoding_eol()` 与 `check_doc_index()` 通过。
7. **不改冻结判据数值**：T112 及其他既有文档的 §2 原文不动；本批只按 §4 回填写读数。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **实现落点（正向）**：`kernelsrc/port/loongarch/la64/arkrtos_port.c` 的 `arkrtos_port_svc_frame_export` / `arkrtos_port_svc_frame_import` 在 `ARKRTOS_USE_LASX == 1` 时按「前缀线性（字 0..129）+ 空隙字 130..131 清 0 + LASX 块规范位字 132..259（1024 字节）」做相位归一化；导出源槽偏移由源基址 `(((base + 1056) & ~31) - base)` 决定（∈ {1040, 1056} 字节），导入按目标基址同式选槽并把非槽位字清 0；`PRMD` 低 2 位保留不变；`LA_FP_SAVE/RESTORE`、`arkrtos_context.S`、`frame_reserve`、`LA_FR_WORDS`、`LA_FR_SIZE`、夹具与 Makefile 均不改；非 LASX 档编译结果与改动前逐指令等价（仅预处理器分支）。
2. **QEMU 验证（正向，数值冻结）**：干净副本（冻结提交 `git archive` 源码 + 仅本批改动的 port 文件）独立 `BUILD` 重建 symtk 档（19 个开关，夹具含 `lsx vr0` 文案）；**fast tick（无外加负载）连续 6 次**：每次必须出现 `[sig] lsx vr0 restored after sigreturn = 1 ok` 且无 `[sig] FAIL`（`[sig] ... PASS` 出现），并记录 `[rseq]` 行（预期 `[rseq] PASS`）；**slow tick（14 个 host spinner，0.5 s 拉起、30 s 撤，同 T112 手法）2 次**：每次必须出现 `[sig] lsx vr0 restored after sigreturn = 1 ok` 且无 `[sig] FAIL`，`[rseq]` 行如实记录（既有慢 tick FAIL 不计入本批判据）。逐次记录 `[sig]`/`[rseq]`/tick 率；fast tick 任一次 FAIL 即判修复不成立，如实回填、不重跑挑绿。
3. **局部门禁（正向）**：`tools/lsx_gate.py` 通过（默认/LSX=0/LASX=0 三档构建与 QEMU 双向对照 8 项 + 解析器自检）；构建日志对改动文件 0 Warning（GCC 0 Warning 要求；如构建输出存在既有其它文件告警，如实记录）。
4. **反假绿**：
   - 不删/改夹具 check、不把 `restored` 的 `==` 放宽、不改夹具文案、不改判据文档 §2 数值；
   - 不改 `arkrtos_context.S` 的保存/恢复算式、不改 `frame_reserve`/帧长来绕开相位问题；
   - 不重跑挑绿：6 次 fast + 2 次 slow 逐次记录（含任意 FAIL/PASS）；
   - 不把未提交调试仪表、探针脚本、日志写进主工作区或提交；
   - 不改 `tools/smp_sym_gate.py`（用户 WIP）、不改 `tools/coverage_gate.py` / `tools/coverage_baseline.json`、不 `--update`、不跑全量 `ci_gate` 冒充证据；不碰用户 WIP 与未跟踪 WIP。
5. **文档一致性**：本判据 §4 回填；`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md`（blob 法）、`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）、`docs/README.md`/`docs/README.en.md` 索引同步；`check_encoding_eol()`、`check_doc_index()` 通过。
6. **提交流程**：冻结提交只含 T113 判据文档 + 两个 README 索引；实现提交含 port 改动与 §4 回填（欠账盘点经 blob 法入 index，工作树 WIP 保留）；均逐文件 `git add`，不 `git add .`，不碰用户 WIP，只推 `origin master`；主工作区 `git status --porcelain` 保持 230 行。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：`kernelsrc/port/loongarch/la64/arkrtos_port.c` 的 `arkrtos_port_svc_frame_export` / `arkrtos_port_svc_frame_import` 相位归一化（非 LASX 档逐字节等价原线性拷贝）。
- 局部验证读数（临时干净副本，不提交）：symtk 重建日志、fast tick 6 次 + slow tick 2 次的逐次 `[sig]`/`[rseq]`/tick 率、`tools/lsx_gate.py` 结论。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现落点（判据 1，成立）

- 改动只在 `kernelsrc/port/loongarch/la64/arkrtos_port.c` 的 `#if (ARKRTOS_USE_LASX == 1)` 分支：
  - 新增 `LA_FR_LASX_GAP_WORD (130u)`（字节 1040）、`LA_FR_LASX_CANON_WORD (132u)`（字节 1056）、`LA_FR_LASX_WORDS (128u)`（32 × 32 字节）与 `static uint32 la_lasx_slot_word(const void *p_frame)`，算式 `(((base + 1056) & ~31) - base) >> 3`（与 `arkrtos_context.S` 的 `LA_FP_SAVE/RESTORE` 同一套 `(base+1056)&~31`，16 字节对齐帧基址得 130（mod 32 = 16）或 132（mod 32 = 0））；
  - `arkrtos_port_svc_frame_export`：前缀字 0..129（字节 0..1039，含 GPR/ERA/PRMD/FPR/FCSR/LSX）线性；空隙字 130..131 清 0；源帧槽 `src[slot .. slot+127]` 搬到快照规范位 `dst[132..259]`；
  - `arkrtos_port_svc_frame_import`：保留 `PRMD` 低 2 位；前缀字 0..129 线性；按目标帧基址 `slot` 把 `src[132..259]` 写回 `dst[slot .. slot+127]`；非槽位空隙（字 130..slot-1）与尾部（字 slot+128..259）清 0（`slot=132` 时清 130..131，`slot=130` 时清 258..259）；
  - `#else` 分支仍是原来的 `for(i = 0u; i < LA_FR_WORDS; i++) dst[i] = src[i];` 线性拷贝，非 LASX 档在预处理器层面与改动前逐指令等价。
- 未改：`arkrtos_context.S`（`LA_FP_SAVE/RESTORE` 的选槽算式）、`frame_reserve`、`LA_FR_SIZE`/`LA_FR_WORDS`、夹具、`example/qemu_loongarch64/Makefile`、任何门禁脚本与覆盖率基线。
- 提交隔离：该文件主工作树本身带用户既有 WIP（不属本批），实现按 blob 法入 index（HEAD blob + 本批 64 行纯插入）；`git diff --cached --numstat` = `64 0`，用户 WIP 不进提交。

### 4.2 QEMU 读数（判据 2）

口径：干净副本（冻结提交 `8b108cb` 的 `git archive` 源码 + 仅用本批 port blob 覆盖该文件，sha256 与 index blob 一致）+ 独立 `BUILD`（`build/qemu_la64_symtk`）+ symtk 档 19 个开关；构建 `rc=0`、日志 `warning:` 计数 **0**；夹具 ELF 含 `lsx vr0 restored after sigreturn` 文案 1 处、旧 `fpu reg restored after sigreturn` 0 处。QEMU `-machine virt -m 128M -smp 2 -nographic` 在进程树外跑；fast tick 不外加负载跑 6 次，slow tick 在第 0.5 s 起 14 个 host spinner、第 30 s 撤掉跑 2 次；每次读到 `[sig] FAIL: n checks failed` 即停，或等 NEED 令牌齐，墙钟上限 150 s。

| 次序 | 条件 | 墙钟用时 | 停止原因 | 最后一条 `[A]`（tick/ms） | `[sig]` 第 9 组读数 | `[sig]` 总结 | `[rseq]` | 备注 |
|---|---|---|---|---|---|---|---|---|
| fast_0 | 快 tick | 8.5 s | `alltokens` | 4002 / 2001 | seen in handler = 1 ok；restored = 1 ok | PASS | PASS | |
| fast_1 | 快 tick | 150.1 s | `timeout` | 104004 / 52002 | 未到达 | 无 | PASS（异常前已打印） | 既有独立故障：信号夹具报出前 `[DBG] out-of-window badv=0xfffff841 faults=128` + `FATAL: estat=d0800 ecode=0x0000000d era=0 badv=0 badi=29c1606c`，随后 `[sig] finished after 3000 ms, exit code (not reported)`、`[fork] FAIL: clone returned -11` |
| fast_2 | 快 tick | 7.1 s | `alltokens` | 4005 / 2002 | seen in handler = 1 ok；restored = 1 ok | PASS | PASS | |
| fast_3 | 快 tick | 150.0 s | `timeout` | 无（316 行止） | 未到达 | 无 | 未到达 | 既有独立挂起：日志停在 `[dup] PASS` 之后的 `TASK:5025 task 10 exits (self kill)`，无 `[rseq]`/`[sig]` 行、无 FATAL/DBG |
| fast_4 | 快 tick | 7.4 s | `alltokens` | 4005 / 2002 | seen in handler = 1 ok；restored = 1 ok | PASS | PASS | |
| fast_5 | 快 tick | 7.5 s | `alltokens` | 4004 / 2002 | seen in handler = 1 ok；restored = 1 ok | PASS | PASS | |
| slow_0 | 慢 tick | 34.6 s | `alltokens` | 4003 / 2001 | seen in handler = 1 ok；restored = 1 ok | PASS | PASS | |
| slow_1 | 慢 tick | 34.2 s | `alltokens` | 4002 / 2001 | seen in handler = 1 ok；restored = 1 ok | PASS | PASS | |

- 到达信号夹具的 6 次（fast_0/2/4/5 + slow_0/1）全部 `seen in handler = 1 ok` + `restored after sigreturn = 1 ok` + `[sig] PASS`；8 份日志合计 **0 条 `[sig] FAIL`、0 条 `restored = 0`**。
- 冻结判据 2 的字面「fast 6 次每次都出现 `restored = 1 ok`」中，2 次（fast_1、fast_3）**未到达**信号夹具——都是既有独立故障（见 4.4 第 1 条），既不是 `[sig] FAIL` 也不经过本批改动的 export/import 判定；按反假绿条款不补跑挑绿、原样记录。
- slow 组墙钟 34.6 / 34.2 s 与 30 s spinner 窗口一致，客端 tick/ms 与 fast 组同为 4002–4005 / 2001–2002 → 慢 tick 的拖慢只体现在墙钟上（约 4–5×）。
- `[rseq]`：8 次中 6 次打印 `[rseq] PASS`（fast_0/2/4/5、slow_0/1），fast_1 在 rseq 段之后异常前已打印 PASS，fast_3 未到达；T110 登记的慢 tick 下 `[rseq] tick preemption aborted ... = 0 FAIL` 本批 slow 2 次未复现（不作 T113 判据，也不声称已修）。

### 4.3 局部门禁与 0 Warning（判据 3，成立）

- `tools/lsx_gate.py` 在同一干净副本运行：`8 passed, 0 failed`、`LSX-GATE OK`。逐项：`switch-default`、`board-enable`、`frame-size`、`euen`、`parser-selfcheck`、`default-build`、`off-build`、`lasx-off-build`。默认档 QEMU 读数含 `[lsx] pre bad=0` ×2 + `[lsx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS`、`[lasx] pre bad=0` ×2 + `[lasx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (xr0..xr31 per task across switches)`、`[fcsr] ... -> PASS`；关档（`-DARKRTOS_USE_LSX=0 -DARKRTOS_USE_LASX=0`）0 条 `[lsx]`/`[lasx]` 且 `[fcsr] PASS` 仍在；关 LASX 档（`-DARKRTOS_USE_LASX=0`）0 条 `[lasx]` 且 `[lsx]`/`[fcsr]` PASS 仍在。
- 改动文件 0 Warning：symtk 构建日志 `warning:` 计数 0（含 `arkrtos_port.c`）；门禁三档构建均成功出镜像。

### 4.4 偏离与诚实边界

1. **fast 6 次有 2 次未到达信号夹具**（fast_1、fast_3），均为既有独立项、非 `[sig] FAIL`：fast_1 的 `out-of-window badv=0xfffff841` + `FATAL ecode=0x0000000d badi=29c1606c` 与 T112 未修复日志同签名（`run_01.log` 第 349 行 `badv=0xfffff841 faults=126`；`slow_1.log` 第 111 行、`dbg_3.log` 第 88 行 `badv=0xfffff838`），且崩溃发生在 `[rseq] PASS` 之后、`[sig]` 各组读数报出之前；fast_3 停在 `[dup] PASS` 之后的 `TASK:5025 task 10 exits (self kill)`，T112 的 `run_02.log`、`dbg5_5.log` 同型。故判为既有独立项而非 T113 引入；修复成立的实测依据是到达夹具的 6 次全 `restored = 1 ok`、8 份日志 0 次 `[sig] FAIL`。**未改 §2 数值、未补跑挑绿**。
2. **`[rseq]` 慢 tick FAIL 未复现**：本批 slow 2 次均为 `[rseq] PASS`，T110 登记的慢 tick `[rseq] tick preemption aborted the critical section = 0 FAIL` 属独立既有项，本批不判、不声称修掉。
3. 只验 QEMU LA64 虚拟板（L2），**不声称真机**。
4. 只改信号帧 `export/import` 两函数；fork/clone/upcall 等其它整帧拷贝点不验不改、不声称覆盖。
5. 全量 `ci_gate` / 13 档覆盖率并集在用户确认后复跑，读数见 §4.5；主工作区 `git status --porcelain` 保持 230，用户 WIP 原样。
6. `example/qemu_loongarch64/Makefile` 夹具规则缺 `EXTRA_CFLAGS` 依赖（T112 已登记）本批仍未修，仍只登记。


### 4.5 全量门禁与 13 档覆盖率并集（用户确认后复跑，2026-12-24）

- **口径**：HEAD `fd4e13e`（工作树 = 该提交 + 既有 16 个未提交 WIP 与 214 个未跟踪 WIP，未动）；在进程树外由 WMI `Win32_Process.Create` 拉起 Git Bash 跑（树内受运行时注入影响不可跑，见 T111 §4.3）；环境为 `source env.sh` + `PATH` 前置 `ucrt64/bin`、`ARK_ANALYZER_CC` 指 `riscv64-unknown-elf-gcc-10.2.0`、`PYTHONUTF8=1`、`TMP/TEMP/TMPDIR` 用 Windows 绝对路径；**Python 直接调用**。注：若像前几批那样套 `env -u PYTHONHOME -u PYTHONPATH python` 包装，msys2 的 `env` 会把 `TMP/TEMP/TMPDIR` 从子进程环境里丢掉 → `tempfile` 退到 `C:\Windows\Temp` 权限拒绝、宿主门禁大面积假红；本次首次尝试即此因作废（日志废弃、未作读数），改为直接调用后复跑。
- **`tools/ci_gate.py --jobs 8 --timeout 2400`**（22:42:07–23:05:10）→ **142 passed / 1 failed / 0 skipped（local profile）**。唯一 FAIL：
  - `api-doc`：`reference is stale, regenerate and commit it`。该门禁按实现会把 `docs/api/Ark RTOS_API参考.md` 重生成到工作树再 `git diff`；本次差异来自用户未提交 WIP `kernelsrc/port/loongarch/la64/arkrtos_port.c` 的 `arkrtos_port_paging_install_space_window` 注释（7 行 + / 4 行 −），属既有 WIP 欠账，非 T113 回归；门禁写出的生成结果已按规则还原，未提交。
  - 其余与 T113 相关的项全绿：`linux-abi`、`linux-abi-cov`、`linux-abi-host`、`la64-build`、`warn-clean`、`smp-sym`、`coverage-host`、`icount-stack`、`fork`、`musl-dyn`、`analyzer`、`encoding`、`doc-index` 等。
- **`tools/coverage_gate.py --jobs 8 --timeout 2400`**（23:05:10–23:06:19）→ `COVERAGE-GATE OK`（83 个模块，行覆盖率均不低于基线；`arkrtos_linux_abi` 98.14%，基线 97.60 未改、未 `--update`）。
- **同 HEAD 13 档覆盖率并集**（并行 157 个用例 / 8 个子进程）：逐档 `linuxabi` 91.39%（ex=15212 inst=16645）、`linuxabifork` 93.43%（17170/18378）、`linuxabi64` 91.48%（15350/16780）、`linuxabioff` 空目标、`linuxabifutex` 94.08%（16418/17451）、`linuxabifilemap` 91.55%（15679/17127）、`linuxabiselect` 94.62%（17817/18830）、`linuxabisocket` 97.65%（20493/20987）、`linuxabi64sock` 97.37%（20440/20992）、`linuxabisched` 91.55%（15532/16965）、`linuxabiarm` 9.89%（1651/16690）、`linuxabiarmfilemap` 9.80%（1684/17176）、`linuxabisigio` 91.48%（15346/16775）→ **UNION 98.14% ex=24136 inst=24594**，未覆盖 458 行 / 385 组（逐档与并集均与 T110/T111 读数持平）。
- **口径**：§4.4 第 5 条「未跑全量」是交付当时的状态，本小节是用户 2026-12-24 确认后的复跑读数；不声称全量 0 失败，唯一 FAIL `api-doc` 如实记录且不属 T113 回归。

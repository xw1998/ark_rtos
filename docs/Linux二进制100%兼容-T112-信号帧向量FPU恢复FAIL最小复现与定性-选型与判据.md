# T112：信号夹具 `[sig] fpu/lsx reg restored after sigreturn = 0 FAIL` 最小复现与定性（选型与判据，起批前冻结）

日期：2026-12-24　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

承接 T110 §1.2 第 4 条登记的未决项与 T111 §4.2 的实测（`[sig] fpu reg restored after sigreturn = 0 FAIL` 在快 tick 出现、`lsx vr0 restored after sigreturn = 0 FAIL` 在慢 tick 出现），开纯调查批 **T112**：在干净 HEAD 源码副本 + 独立构建目录上先重建 `-mlsx` 新夹具（把「旧非 LSX 夹具残留」与「内核恢复路径真错」分开），再用「快 tick 基线 4 次 + 慢 tick（14 个 host spinner，T110 手法）4 次」的最小复现口径抓 `restored=0` 的现场，用**未提交的调试夹具打印读回值**把失败归到四类之一（handler 的 B 保留 / 全 0 / 部分损坏 / 未能复现），并给出定性结论或如实留「未复现」。

本批为**纯调查 + 文档批**：不改生产代码、夹具、构建脚本、门禁脚本、QEMU/宿主；不声称修掉；所有调试仪表只在临时的干净副本里以未提交形式存在，绝不进主工作区。

## 1. 选型

### 1.1 逐条选型依据

- **失败形态（既有事实，来自已提交文档与只读核对）**：
  - 夹具 `example/qemu_loongarch64/elf/linux_signal.c` 第 9 组检查：主程序把 `$vr0`（LSX 档，128 位图案 A `i*3+1`）或 `$f0`（非 LSX 档，A=1.5）装好 → `kill` 自己 → handler 里先 peek（应仍是 A，check `… seen in handler`）再改成图案 B（`$vr0` 全 `0x5A` 字节 / `$f0`=-2.25）→ handler 返回经 restorer 做 `rt_sigreturn(139)` → 回到主程序读回 A 才算过（check `… restored after sigreturn`）。LSX 档把 f0/vr0 合在 vr0 一条里验（`$f0` 是 `$vr0` 的低 64 位），非 LSX 档单验 f0。`restored` 判据（非 LSX）= `(s_fp_after == s_fp_a) && (s_fp_kill_rc == 0)`。
  - 历史读数：T110 probe15 慢 tick（干净 worktree，detached `d7c6c7c`）`seen in handler = 1 ok` 且 `restored = 0 FAIL`；T110 历史 `g_0`–`g_5` 6/6 FAIL；T111 §4.2 在主工作区间接跑 profile2（快 tick，约 1250 tick/s）`[rseq] PASS` 且 `fpu reg restored after sigreturn = 0 FAIL`（历史 `h_0` 同组合）。三次现场共同点：**handler 里读到的导出值是 A（seen ok），返回后读回的不是 A（restored=0）**。
  - **两种文案的来源已定位（只读）**：主工作区 `build/qemu_la64_symtk/linux_signal.elf` 的 mtime 为 2026-12-13（早于 T105 2026-12-22 把 LSX 默认打开），二进制里只有 `fpu reg ...` 文案、没有 `lsx` 文案；`example/qemu_loongarch64/Makefile` 的夹具规则 `$(LXSIG_ELF): $(LXSIG_SRC)` 只依赖源文件、不依赖 `EXTRA_CFLAGS`/`LXSIG_EXTRA`（`CFG_STAMP` 只挂在 `$(OBJS)` 上、不覆盖夹具 ELF），所以复用旧 `BUILD` 目录翻档时夹具 ELF 不会重编。这解释 T111 的 `fpu reg` 文案与 T110 probe15 的 `lsx vr0` 文案差异，**但不解释 FAIL 本身**（内核 VLX 档 2080 字节帧同样保存 `f0`@256）。
  - **静态路径只读核对未见缺角**（T110 §4.2 已记）：`LX_SIGFRAME_MAX_WORDS 260`、`arkrtos_port_svc_frame_bytes()`=`LA_FR_SIZE` 2080、export/import 按 `LA_FR_WORDS` 整帧拷贝并保留 `PRMD` 低 2 位、`LA_FP_SAVE/RESTORE` 对称含 FPR/LSX/LASX/FCSR（`$t0` 借用处都在 88 槽存原值）、`lx_sig_install` 最后写 `ERA`、`lx_finish` 对 `LX_RET_PTR_DONE` 直接返回不投信号、`sms_sym_switch` 只换帧指针不拷帧。
- **候选机制（写入本批待验/待排除项，不预设结论）**：
  - (a) **用户栈重叠**：CPU0（`on_user=1`）`frame_reserve` 把帧放在 `usp - 2080 - (2080+128)` ≈ `usp - 4288`，reserve 之后 `fill_uc`/`export`/`copy_to_user`（可能触发按需缺页/PME 深调用链）下探超过 128 B 余量会覆盖帧顶（LASX/LSX 高位）。需要 ~1.9 KB 下探才会踩到 f0 槽（帧内偏移 256），先验可能性低，但可用读回值（部分损坏）区分。
  - (b) **trap 退出结算时的抢占/切换**：delivery（`lx_signal_deliver` → `lx_sig_build_frame` → `lx_sig_install`）在 `lx_finish`（SVC 返回处）完成，之后 `la_trap_c`/`la_smp_trap_c` 出口消费 `s_switch_pending` 换到别任务再切回；`arkrtos_port_switch_task_inline` / `arkrtos_port_resume_task` 也走 `LA_FP_SAVE/RESTORE`。需核对新帧的 FP 槽是否会被后续一次 `LA_FP_SAVE`（以当时硬件寄存器值）回写覆盖。
  - (c) **多核共享全局 `s_sigframe`**：`s_sigframe` 是单一静态缓冲（`lx_sig_build_frame` 写、`lx_rt_sigreturn` 经 `copy_from_user` 读回，`sigtimedwait` 也复用）；BKL 理论串行化，但需核对 `la_smp_trap_c` 出口 `bkl_leave()` 与 `arkrtos_smp_sched_prepare` 的窗口，以及两核同时走信号路径时是否可能互相覆写。
  - (d) **任务迁移 / 两核并行**：`sms_sym_switch` 只换帧指针；若任务在 handler/sigreturn 期间被迁到另一核，需核对切出时的 FP 保存时机（trap 入口 `LA_FP_SAVE`）与恢复次序（`LA_FP_RESTORE` 借 `$t0`）。
  - (e) **时间尺度**：慢 tick 是 `[rseq]` FAIL 的必然，`[sig]` FAIL 在快 tick（T111）也出现过，因此「慢 tick 直接相关」还是「宿主饱和下另一并发因素（如切换/迁移概率）」需用快/慢两组对照区分。
- **最小复现载体（不进主工作区）**：
  - 干净 HEAD 源码副本：`git archive HEAD` 解到临时目录（不含 16+ 个用户 WIP 与未跟踪 WIP），独立 `BUILD` 目录（不复用主工作区的 `build/qemu_la64_symtk`）→ 夹具按当前 Makefile 规则重编为 `-mlsx -DLX_SIG_LSX=1`（新夹具文案应为 `lsx vr0 …`）。
  - 构建/运行口径沿用 `tools/smp_sym_gate.py` 的 symtk 档：`SYMTK_DEFS` 19 个开关、`make -f example/qemu_loongarch64/Makefile BUILD=<build_rel> EXTRA_CFLAGS="<defs>" -j8`；QEMU `-machine virt -m 128M -smp 2 -nographic`；工具链 `loongarch64-newlib-elf-gcc` 与 `qemu-system-loongarch64`（宿主 PATH 前置 ucrt64）。所有子进程在**进程树外**（WMI `Win32_Process.Create` 拉起 Git Bash）运行（树内 64 位 gcc `0xC0000135` / `tempfile` 不可用属既有环境层结论）。
  - **快 tick 基线**：不外加负载，QEMU 跑满一次完整串口（取到 `[sig] PASS`/`FAIL` 与 `[rseq]` 结论即可），4 次。
  - **慢 tick 复现**：按 T110 手法，QEMU 启动后拉起 14 个 host spinner（`python -c "while True: pass"`）压满宿主 CPU 若干秒后撤掉，跑满串口，4 次；若快慢 8 次全无 FAIL 再补慢 tick 4 次（慢 tick 上限 8 次）。
- **定性手段（只在干净副本里未提交）**：给 `example/qemu_loongarch64/elf/linux_signal.c` 的副本加打印（不改判据、不删 check）：在 `restored` check 前后打印 `s_vec_after`（或 `s_fp_after`）的原始位模式、`s_vec_a`、`s_vec_b`、`s_vec_in_hdl`（`s_fp_in_hdl`）与 `s_fp_kill_rc`。按读回值四分类：等于 A（本次未复现）/ 等于 B（handler 的 B 保留下来 → 恢复路径未生效）/ 全 0（帧数据未写入或被清零）/ 其它（部分损坏）。同次记录 `seen in handler` 是否 ok（导出侧是否正常）。
- **副作用登记（不实现）**：`example/qemu_loongarch64/Makefile` 的 `$(LXSIG_ELF): $(LXSIG_SRC)` 缺 flag 依赖，导致 T105 之后复用旧 `BUILD` 目录时跑的是旧非 LSX 夹具（`fpu reg` 文案）；建议后续批次把夹具 ELF 规则挂到 `$(CFG_STAMP)`（或把 `$(LXSIG_EXTRA)` 计入签名），本批只登记、不动 Makefile。

### 1.2 诚实边界

1. **纯调查 + 文档批**：不改生产代码、测试、夹具、Makefile、门禁脚本（含用户 WIP 的 `tools/smp_sym_gate.py`）、`tools/coverage_gate.py` / `tools/coverage_baseline.json`（不 `--update`）、QEMU/宿主；交付是本文档 + 索引/限制/路线图/欠账盘点回填。
2. **调试仪表只在临时干净副本里以未提交形式存在**：不进入主工作区、不提交；probe 脚本与串口日志留临时目录、不入库。
3. **不声称修掉**：若复现成功，只定性到读回值四分类与机理推断；若未复现，如实写「未复现」，并把候选机制的状态（已验/未验）如实登记，不用「应该/估计」代替读数。
4. **不把两种夹具文案混为一次**：旧非 LSX 夹具的 `fpu reg` 与新 `-mlsx` 夹具的 `lsx vr0` 分别记录；重建夹具是大前提，先验证夹具文案再谈 FAIL。
5. **不改夹具/内核/构建脚本压绿**：不删 check、不放宽 `==` 判据、不改 `LXSIG_EXTRA` 默认、不重跑挑绿；每次运行逐次如实记录（含全绿与 FAIL 的次数）。
6. **不碰用户 WIP**：16 个 WIP M 文件与 214 个未跟踪 WIP 原样，`tools/smp_sym_gate.py` 保持 `git diff --numstat`=`1 1`，`docs/欠账盘点.md` 走 blob 法保持 `3 3`，主工作区 `git status --porcelain` 保持 230 行。
7. **不自行跑全量门禁与覆盖率**：不自行跑全量 `ci_gate` / 13 档覆盖率并集（须用户明确确认）；只跑文档编码/换行/索引检查与上述局部实验。
8. **读数只在 QEMU LA64 虚拟板（L2）**：不声称真机。
9. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文（README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制 LF、`docs/Linux二进制100%兼容-口径与路线图.md` CRLF；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`；`ci_gate.check_encoding_eol()` 与 `check_doc_index()` 通过。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **夹具文案归因（正向）**：干净 HEAD 源码副本 + 独立 `BUILD` 目录构建 symtk 档后，`linux_signal.elf` 的二进制字符串提取**含** `lsx vr0 restored after sigreturn`、**不含** `fpu reg restored after sigreturn`；复用主工作区旧 `build/qemu_la64_symtk`（T105 前）则相反。以字符串提取（Python 正则）为据，不以 `strings` 命令（Git Bash 下静默无输出）为据。
2. **最小复现口径（正向，数值冻结）**：干净 HEAD 副本 + 独立 `BUILD` 目录 + 新 `-mlsx` 夹具，symtk 档 19 开关构建；**快 tick 基线 4 次**（无外加负载）+ **慢 tick 4 次**（QEMU 启动后拉起 14 个 host spinner，按 T110 手法压满宿主 CPU 后撤掉），逐次记录 `[sig]` 每行文本（`seen`/`restored` 与 `FAIL`/`PASS`）、`[rseq]` 结论与 `[A] round` 的 tick 率；若 8 次均无 FAIL，再补 **慢 tick 4 次**（慢 tick 上限 8 次）；仍全绿则判「未复现」，不声称修掉。
3. **定性分类（正向，冻结）**：若复现，用干净副本里**未提交**的调试夹具（只加打印、不删 check）在同等条件下取读回值，按四类之一归档：① 等于图案 A（本次未复现）；② 等于图案 B（handler 的 B 保留 → 恢复路径未生效）；③ 全 0（帧数据未写入或被清零）；④ 其它（部分损坏/混合）。同次记录 `seen in handler` 是否 ok。至少取得 1 次带读回值的完整现场才可下「定性」结论；只能定性到分类与由该值推出的机理，不夸大。
4. **反假绿**：
   - 不得删/改夹具 check、不得把 `restored` 的 `==` 放宽、不得改内核恢复逻辑或构建脚本来压绿；
   - 不得把旧非 LSX 夹具的 `fpu reg` FAIL 算作新夹具的复现（反之亦然），两种文案分别计数；
   - 不得以「重建夹具后全绿」直接宣称根因已修复——如果新夹具全绿而旧夹具/历史 FAIL，需如实写「旧夹具残留解释文案、未解释/需再验 FAIL」并按第 2 条口径继续；
   - 所有运行逐次记录（次数、结果、tick 率），不挑绿的一次写；
   - 不把未提交的调试改动、探针脚本、日志提交或写进主工作区；
   - 不改 `tools/smp_sym_gate.py`（用户 WIP）、不改 `tools/coverage_gate.py` / `tools/coverage_baseline.json`、不 `--update`、不跑全量门禁冒充证据；不碰用户 WIP 与未跟踪 WIP。
5. **文档一致性**：本判据 §4 回填；`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md`（blob 法）、`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）、`docs/README.md`/`docs/README.en.md` 索引同步；`check_encoding_eol()`、`check_doc_index()` 通过。
6. **提交流程**：冻结提交只含 T112 判据文档 + 两个 README 索引；回填提交只含 T112 §4 与各文档（欠账盘点经 blob 法入 index，工作树 WIP 保留）；均逐文件 `git add`，不 `git add .`，不碰用户 WIP，只推 `origin master`；主工作区 `git status --porcelain` 保持 230 行。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实验读数（均在临时干净副本上取得、不提交）：新/旧夹具字符串对比、快 tick 4 次 + 慢 tick 4（–8）次的逐次 `[sig]` 行与 tick 率、带读回值的调试现场（若复现）与四分类归档。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 夹具文案归因（判据 1，成立）

- 干净副本：`git archive HEAD`（冻结提交 `b60587e`）解开后按当前 Makefile 规则在独立 `BUILD` 目录重编 symtk 档（19 个 `SYMTK_DEFS` 开关全 1，`-mlsx -DLX_SIG_LSX=1`）；主工作区旧 `BUILD` 目录的 `linux_signal.elf` 未动。
- 对两个 `linux_signal.elf` 做二进制字符串提取（Python 正则，不用 `strings`）：
  - 干净副本新夹具：**含** `lsx vr0 restored after sigreturn`、**不含** `fpu reg restored after sigreturn`；
  - 主工作区旧夹具：**含** `fpu reg restored after sigreturn`、**不含** `lsx vr0 restored after sigreturn`。
- 归因成立：两种文案来自夹具 ELF 是否随 `EXTRA_CFLAGS` 重编（Makefile 夹具规则不挂 `CFG_STAMP`），只解释文案差异，不解释 FAIL。

### 4.2 最小复现读数（判据 2）

口径：干净副本 + 独立 `BUILD` + 新 `-mlsx` 夹具，QEMU `-machine virt -m 128M -smp 2 -nographic`，QEMU 跑在进程树外；「快 tick 基线 4 次」不外加负载，「慢 tick 4 次」在启动 0.5 s 后拉起 14 个 host spinner、30 s 后撤掉（与 T110 手法相同）；每次读到 `[sig] FAIL: n checks failed` 即停（`sigfail`），或等全部 NEED 令牌齐（`alltokens`），墙钟上限 150 s。

| 次序 | 条件 | 墙钟用时 | 停止原因 | 最后一条 `[A]`（tick/ms） | `[sig]` 第 9 组读数 | `[sig]` 总结 | `[rseq]` |
|---|---|---|---|---|---|---|---|
| fast_0 | 快 tick | 6.9 s | `alltokens` | 4005 / 2002 | seen in handler = 1 ok；restored = 1 ok | PASS | PASS |
| fast_1 | 快 tick | 2.8 s | `sigfail` | 1004 / 502 | seen in handler = 1 ok；restored = 0 FAIL | FAIL: 1 checks failed | PASS |
| fast_2 | 快 tick | 2.9 s | `sigfail` | 1004 / 502 | seen in handler = 1 ok；restored = 0 FAIL | FAIL: 1 checks failed | PASS |
| fast_3 | 快 tick | 3.1 s | `sigfail` | 2003 / 1001 | seen in handler = 1 ok；restored = 0 FAIL | FAIL: 1 checks failed | PASS |
| slow_0 | 慢 tick | 3.5 s | `sigfail` | round=0 tick=3 ms=1（FAIL 在下一轮 `[A]` 前） | seen in handler = 1 ok；restored = 0 FAIL | FAIL: 1 checks failed | PASS |
| slow_1 | 慢 tick | 150.1 s | `timeout`（NEED 令牌未齐） | 92004 / 46002（round=92） | seen in handler = 1 ok；restored = 1 ok | PASS | PASS |
| slow_2 | 慢 tick | 34.8 s | `alltokens` | 4004 / 2002 | seen in handler = 1 ok；restored = 1 ok | PASS | PASS |
| slow_3 | 慢 tick | 35.9 s | `alltokens` | 5006 / 2503 | seen in handler = 1 ok；restored = 1 ok | PASS | PASS |

- 合计 **4 FAIL / 4 PASS**（快 tick 3/4 FAIL，慢 tick 1/4 FAIL + 3 PASS）；判据 2 只要求「有 FAIL 即复现、全绿才判未复现」，故未触发「慢 tick 再补 4 次」的补充条件（慢 tick 上限 8 次未用）。
- 读数说明：
  - `[A]` 的 tick/ms 是客端 tick 与客端毫秒，本档稳态都是 1000 tick / 500 ms ≈ 2000 tick/s（`d_tick=1000 d_ms=500`）；慢 tick 的作用体现在**墙钟**上——slow_2/slow_3 走到 round=4/5 用了 34.8/35.9 s 墙钟（约 10× 变慢），slow_1 150 s 墙钟只推进到 round=92（客端 46 s）。
  - 但 **FAIL 现场都停在很早的墙钟（2.8–4.2 s）**：此时 host spinner 的负载尚未把串口节奏明显拖慢（`slow_0` 连第二轮 `[A]` 都没到），所以这 4 次 FAIL 与「快 tick」没有可区分的读数差；即**本批读数显示该 FAIL 不依赖慢 tick**（T111 §4.2 的快 tick 现场也 FAIL）。
  - `slow_1` 的 150.1 s 是实验驱动脚本（runner）的墙钟上限（不属门禁超时判据），停时 `[sig] PASS` 与 `[rseq] PASS` 都已打印，只是 NEED 列表里其余令牌未在窗口内集齐，属**读数窗口截断**，不当作 `[sig]` 的 PASS 之外的结论。
  - 实验期间宿主上另有无关构建任务占用 CPU（并发负载背景）；fast 组 1 PASS / 3 FAIL 与它无直接对应关系，如实登记。

### 4.3 定性读数（判据 3）

调试仪表只在临时干净副本里以未提交形式存在（不进主工作区、不入库）：夹具加 `restored` check 前的 `after`/`a`/`b`/`in_hdl` 四位模式打印；内核临时加 4 处打印（`lx_sig_build_frame` 导出后、`lx_rt_sigreturn` 读回后、import 后打印恢复帧地址 mod 32 与 1040/1056 两处 16 字节的读回值）。

**(1) 读回值四分类（夹具仪表）**

| 构建 | 运行 | 结果 | 读回 `after` | `a` | `b` | `in_hdl` |
|---|---|---|---|---|---|---|
| 仅夹具仪表 | dbg_0 | restored=0 FAIL | 全 0（16 字节） | `0104070a0d101316191c1f2225282b2e` = A | 16×`5a` = B | A |
| 仅夹具仪表 | dbg_1 | FAIL | 全 0 | A | B | A |
| 仅夹具仪表 | dbg_2 | FAIL | 全 0 | A | B | A |
| 仅夹具仪表 | dbg_3 | restored=1 ok（PASS，150 s 截断） | A（未复现） | A | B | A |
| 夹具＋内核仪表 | dbg2_0 / dbg2_1 / dbg3_0–2 / dbg4_0–3 / dbg5_0 / dbg6_0–2（共 13 次 FAIL） | restored=0 FAIL | 全 0 | A | B | A |

- 归档：**③ 全 0**（不是 A、不是 B、不是部分损坏）；`seen in handler = 1 ok` 同次都 ok（导出到 handler 侧正常）。
- 即：handler 拿到过 A，返回主程序读回的 `$vr0` 是 16 字节全 0，`$f0` 也在内（`$f0` 是 `$vr0` 低 64 位）。

**(2) 内核仪表读数（11 次带偏移字段的 FAIL 现场，dbg3_0–2、dbg4_0–3、dbg5_0、dbg6_0–2 完全一致）**

- 外层 `build sig=10`（save 现场）：`frame`（被打断点的 trap 帧基址）`=…fb760`，**mod 32 = 0**；`vr0` 槽（帧内偏移 528）为 A；`gpr_sp` = 用户栈顶 `…fbf80`；`fsp`（信号帧铺址）为 `…fac70`（dbg3/dbg4/dbg5）或 `…faa70`（dbg2/dbg6，栈深度不同），**mod 32 = 16**。
- `sret-imported`（`rt_sigreturn` 读回后、import 完成后）：恢复的 trap 帧基址 `pctx` 为 `…fa450`（dbg3–dbg5）或 `…fa250`（dbg2/dbg6），**mod 32 = 16**；导入后的帧数据里偏移 528 的 `vr0` 槽确为 A；LASX 槽数据（`x1056` 两 qword = A 的前 16 字节）在**偏移 1056**，而**偏移 1040 两 qword = 0**。
- 对照：`[sig] FAIL` 的下一帧（handler 内嵌套 `kill(SIGUSR2)` 之后的 `era=20009d8` 帧，`build sig=12 fsp=…frame=23fb760 vr0=0,0`）是后续信号，不是本组 FAIL 的原因（FAIL 已在 `era=200054c` → 主程序 `vst $vr0,s_vec_after` 处产生）。

**(3) 机制（由上述读数直接推出）**

- `kernelsrc/port/loongarch/la64/arkrtos_context.S`：`LA_FP_SAVE`/`LA_FP_RESTORE` 的 LASX 段用帧基址算槽位起点：`t0 = (base + 1056) & ~31` → 基址 32 对齐取 1056、基址 mod 32 = 16 取 1040（`xvst`/`xvld` 要求 32 字节对齐）；S 文件注释以「基址的 16 字节相位一致，所以算出来的起点也一样」为前提。
- `LA_FP_RESTORE` 先 `vld $vr0, base, 528` 再 `xvld $xr0, t0, 0`；在 LoongArch 向量扩展里 **`$vr0` 就是 `$xr0` 的低 128 位**，所以 `xvld $xr0` 会把刚恢复的 `$vr0` 再写一遍。
- 信号投递把 trap 帧整帧导出（`arkrtos_port_svc_frame_export`，`LA_FR_WORDS` 字线性拷贝）后拷贝到用户栈信号帧里（`total = 592 + 2080 = 2672`），`rt_sigreturn` 再 `copy_from_user` 读回并 `frame_import` 到**新一次系统调用的 trap 帧**。帧是线性字数组，保存时 LASX 槽在帧数组的 1056 偏移（保存帧基址 32 对齐），恢复时却按新 trap 帧基址的相位取槽。
- 相位为什么必翻 16 字节：`frame_reserve` 的 `need = total + 128 = 2800`，**2800 mod 32 = 16**；`fsp = (base - 2800) & ~15`。`on_user = 0`（内核在静态 trap 栈上）时 `base = usp - 2080`，故 `fsp mod 32 = (base mod 32 + 16)`；handler 里的 `rt_sigreturn` trap 帧基址 = `fsp - 2080`（2080 mod 32 = 0），相位与 `fsp` 相同、与保存帧 `base` 相反。于是 `LA_FP_RESTORE` 从 1040 读到 1040..1055 的 16 字节空隙（从未被 `xvst` 写过，实测为 0），`xvld $xr0` 把 `$xr0` 整个置 0（含 `$vr0`/`$f0`）→ 主程序读回全 0。
- 为什么 handler 里 `seen in handler = 1 ok`：进 handler 时恢复的是**同一个**保存帧（同基址、同相位），`vld`/`xvld` 槽位一致，A 正常可见；只有 `rt_sigreturn` 跨到另一块基址后相位才变。
- 为什么间歇：`on_user = 1`（引导核的 eentry 在用户栈上跑）时 `base = min(usp - 2080, sp_cur)` 取 `sp_cur`，`fsp` 的相位随内核返回链深度可变，恰好与保存帧同相位就能 PASS——与快/慢组里 4 次 PASS 一致。但 **PASS 现场没有加内核仪表**（带仪表的 13 次全 FAIL），所以「PASS = 相位凑巧相同」只是与机制一致的推断、不是本批直接观测；单看读数能确认的是「保存帧 mod 32 = 0、恢复帧 mod 32 = 16、槽数据落在 1056、恢复从 1040 读到 0」。
- 另一处同源观察：dbg3_0 里接收端的后续帧（嵌套 SIGUSR2 的 handler 返回，`pctx` mod 32 = 0 而保存帧 32 对齐槽在 1056）出现 `x1040=A、x1056=0`——同一相位机制在另一个方向上的残留，未影响该组断言，登记即可。

**(4) 结论与后续**

- 定性结论：`[sig] lsx vr0 restored after sigreturn = 0 FAIL` 的根因是 **LASX 槽位起点（1040/1056）依赖 trap 帧基址的 32 字节相位，而信号帧经「导出到用户栈 → 读回到新 trap 帧」后基址相位翻转 16 字节；`LA_FP_RESTORE` 的 `xvld $xr0` 从空隙读入 0 覆盖了 `$vr0` 的低 128 位**。它与慢 tick 无直接因果（快 tick 4 次中 3 次 FAIL，FAIL 发生时 spinner 负载尚未拖慢 tick）；T110 的「慢 tick 下 `[sig]` FAIL」与 T111 的「快 tick `fpu reg` FAIL」指向同一机制：本移植的 LSX/LASX 模型里 `$f0` 就是 `$vr0` 的低 64 位（见 [Linux可执行文件兼容-系统调用ABI](Linux可执行文件兼容-系统调用ABI.md)），`xvld $xr0` 清零同时打到 `$f0`，所以旧非 LSX 夹具的 `fpu reg restored` 同样 FAIL；本批未对旧夹具单独加仪表复验，属与读数一致的推断。
- 本批不改生产代码、不声称修掉。修复方向（留给后续实现批，需单独立项、先冻判据）：① 把 LASX 槽在**帧格式里固定**（例如要求帧基址 32 对齐并在 `eentry`/`stack_init`/`frame_reserve` 侧保证，或让 `LA_FP_SAVE/RESTORE` 使用固定偏移）；② 或把保存时的相位（1 bit）随帧一起存/取，恢复时按保存相位选槽；③ 或 `frame_reserve` 把 `need` 向上取整到 32 的倍数（多让 16 字节），使 `fsp` 相位与保存帧基址一致；若选 ③ 须同步检查 `total`/溢出检查与 `on_user=1` 路径。
- 顺带登记：`example/qemu_loongarch64/Makefile` 的夹具 ELF 规则缺 flag 依赖（沿用 §1.1 副作用登记，本批未动）。

### 4.4 偏离与诚实边界

- 慢 tick 读数里 `slow_1` 为 runner 150 s 墙钟上限截断（不是门禁行为、不是 FAIL），NEED 令牌窗口截断如实记录；`slow_0` FAIL 发生在第二轮 `[A]` 前，慢 tick 负载尚未生效。
- 调试构建的 `dbg5` 只取得第 1 次完整读数（驱动脚本未跑完、无收尾行，其余次数无日志、不计入）；带内核仪表的 FAIL 总数为 13（dbg2 ×2、dbg3 ×3、dbg4 ×4、dbg5 ×1、dbg6 ×3），其中带 mod32/x1040/x1056 字段的 11 次。
- PASS 现场无内核仪表读数（仅夹具仪表确认 `after=A` 一次）；`on_user` 与当前核的归属未直接记录。
- 不声称修掉；不声称真机（仅 QEMU LA64 虚拟板）；不自行跑全量 `ci_gate`/13 档并集；未改用户 WIP（主工作区 `git status --porcelain` 保持 230 行）。

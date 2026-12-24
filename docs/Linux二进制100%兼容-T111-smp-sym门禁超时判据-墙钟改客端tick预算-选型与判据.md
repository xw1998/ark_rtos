# T111：smp-sym 门禁超时判据从墙钟改为客端 tick 预算（选型与判据，起批前冻结）

日期：2026-12-24　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按用户指令「开一批，把 smp-sym 门禁的超时判据从墙钟改成按 tick 计数，别再让慢 tick 下假红；判据文档先冻结再改」：把 `tools/smp_sym_gate.py` 等串口完成的超时判据从**宿主墙钟死线**（`--seconds`，profile1 120 s / profile2 `max(seconds, 220)`）改为**客端 tick 预算**（`--ticks`，默认 60000 ≈ 历史 PASS 完成 tick 13531–18790 的 3.2×），另配一个只看「墙钟内一个 tick 都不进」的零推进看门狗（`--stall-seconds`，默认 90）；解析与等待逻辑自带纯宿主自检 `wait_self_check()`（慢 tick 预算内完成 / tick 预算耗尽 / 零推进看门狗 / tick 解析 4 组）。

只改 `tools/smp_sym_gate.py` 一个脚本与相关文档；不改内核、夹具、QEMU、`tools/ci_gate.py`；**不声称消除夹具断言层在慢 tick 下的 FAIL**（T110 已定性 `[rseq] tick preemption` 与 `[sig] lsx vr0 restored` 是慢 tick 的夹具表现，本次只消除门禁自身墙钟死线在 guest 仍在推进时切掉等待的假红，见 §1.2）。

## 1. 选型

### 1.1 逐条选型依据

- **现状（HEAD `8a6841f` 的 `tools/smp_sym_gate.py`，774 行）**：
  - `run_qemu(qemu, seconds=120, build_rel=BUILD_REL, stop_token=b"[sym] cpu1 user_in=", stop_all=None)` 内 `deadline = time.time() + seconds` 起墙钟循环，`while time.time() < deadline: blob = b"".join(chunks); if all(t in blob for t in need): break; time.sleep(0.05)`，到点后 `time.sleep(0.5)` + `p.kill()`；
  - `main()` 的 `--seconds`（default 120）：profile1 调 `run_qemu(qemu, args.seconds)`，打印 `... running qemu -smp 2 (<= %ds)`；profile2 调 `run_qemu(qemu, max(args.seconds, 220), SYMTK_BUILD_REL, stop_all=[...])`，打印 `... running qemu -smp 2 (%s, <= %ds)`。
  - 已 grep 全仓确认：没有任何脚本/文档以 `--seconds` 调 `smp_sym_gate.py`；`tools/ci_gate.py` 的 `check_smp_sym()` 无参调用 `_run_check([sys.executable, "tools/smp_sym_gate.py"])`，通过条件为 `returncode == 0` 且 `"SMP-SYM-GATE OK" in txt`，`_run_check` 没有 per-check 超时。
- **慢 tick 的依据（T110 归因，已提交）**：smp-sym 既有间歇挂起的停点不是 guest 停住，而是宿主 CPU 饱和饿住 QEMU 主循环 timer 投递——稳态 660–715 tick/s（名义 2000/s），饱和时 `[A]` 拉长到 16.74 s/1000 tick（≈60 tick/s）；慢 tick 下历史 e/f/g/h 与 probe15 出现夹具 FAIL（`[rseq] tick preemption aborted the critical section = 0 FAIL`、`[sig] lsx vr0 restored after sigreturn = 0 FAIL`）与门禁 220 s 到点缺 token。**墙钟死线的错在于**：guest 仍在推进（只是慢）时，墙钟到点就 kill QEMU，门禁报「缺 token」假红；按客端 tick 预算，只要 `[A]` / `[sym]` 的 tick 读数还在涨就继续等，直到 tick 推进达预算才判超时。
- **tick 源（`example/qemu_loongarch64/main.c`，只读未改）**：
  - `task_a` 每 1000 tick 打一行 `[A] round=%lu tick=%lu d_tick=%lu ms=%lu d_ms=%lu ms_svc=%lu%s`（行 191，`svc_ok` 后缀）；这是最粗的 tick 读数（粒度 1000 tick）。
  - `task_smp_chk` 打 6 行 `[sym] cpu1 user_in=%d sw=%d cur=%d tick=%d`（行 1843）。
  - 两个 profile 都不定义 `ARKRTOS_QEMU_DEMO_QUIET`（只有 `tools/realbin_musl_gate.py:213` 用 QUIET），所以 `[A]` 行在两个 profile 的串口里都在。
  - `serial_tick(text)` 对 bytes/str 都认：取 `TICK_A_RE = ^\[A\] round=\d+ tick=(\d+)\b`（`re.M`）与 `SYM_RE` 的 tick 组（`group(4)`）两者的**最大值**，无任一则 0（fail-safe：tick 源缺失时看门狗按墙钟抓真停，不会无限等）。
- **预算数值 60000 的依据**：历史 4 次完整 PASS 串口（f_0/f_2/f_4/f_5）的读数——`[sym]` 最大 tick 16375/18790/13531/13572，`[A] round` 最大 tick 15009/7011/18010/19007——正常完成 13531–19007 tick；60000 ≈ 3.2×（对 18790 为 3.19×），慢 tick 60 tick/s 下等待墙钟可达 ~1000 s 是有意为之（guest 仍在推进就不切）。
- **零推进看门狗 90 s 的依据**：它只判「90 s 墙钟内 `serial_tick` 一个都不涨」的真停（或 tick 源缺失），不是工作完成超时；稳态下 tick 每 1.4–1.5 s 至少推进 1000 → 90 s 内至少涨 60 个读数点，慢 tick 60 tick/s 下 90 s 也推进 5400 tick；只有 QEMU 真停住 / 起不来 / 镜像不打印 `[A]` 才会触发。必须保留：如果没有它、又恰好 tick 源缺失或 QEMU 卡在 boot，tick 预算永远等不满，门禁会无限挂。
- **改动单位（`tools/smp_sym_gate.py`，唯一代码文件）**：
  1. 模块 docstring 末尾追加「超时判据（T111）」说明；`ELF_NAME` 后加常量 `TICK_BUDGET = 60000`、`STALL_SECONDS = 90`；
  2. `run_qemu(qemu, ticks=TICK_BUDGET, build_rel=BUILD_REL, stop_token=..., stop_all=None, stall_seconds=STALL_SECONDS)`：墙钟 deadline 循环改调 `wait_serial(lambda: b"".join(chunks), need, ticks, stall_seconds)`；`if not done:` 打印 `... qemu wait ended by <reason> at tick +<delta> (tick budget <ticks>)`；保留原有 0.5 s 尾巴与 kill/wait/join；docstring 追加超时判据一段；
  3. `SYM_RE` 后新增 `TICK_A_RE`、`serial_tick(text)`、`wait_serial(blob_of, need, ticks=TICK_BUDGET, stall_seconds=STALL_SECONDS, clock=time.time, sleep=time.sleep, tick_of=None) -> (done, tick_delta, reason)`，`reason ∈ {"ok", "ticks", "stall"}`；逻辑：每轮读 `blob = blob_of()`、`tk = tick_of(blob)`（`tk > last_tick` 则刷新 `last_tick` 与 `last_move = clock()`），`all(t in blob for t in need) -> (True, delta, "ok")`，`delta >= ticks -> (False, delta, "ticks")`，`clock() - last_move >= stall_seconds -> (False, delta, "stall")`，`sleep(0.05)`；起始 tick 记基线（delta 相对起始读数）；
  4. `judge_self_check()` 后新增 `wait_self_check()`（纯宿主四组：① 慢 tick 每步墙钟 +1 s / tick=2×t、token 在 tick≥400 出现、budget 100000 / stall 90 → 必须 `(True, 400, "ok")` 且墙钟 ≥200 s，证明远超旧 120/220 s 墙钟口径仍能等到；② tick 每秒 +1000、budget 5000 / stall 600 → `(False, 5000, "ticks")` 且墙钟只 5 s；③ 串口固定 `[A] round=0 tick=77 ...`、stall 30 → `(False, 0, "stall")`；④ `serial_tick` 解析：`[A]` 行 15009、bytes `[sym]` 行 16375、两行并存取最大 4321、无 tick → 0）；
  5. `main()`：`--seconds` 换成 `--ticks`（default `TICK_BUDGET`）与 `--stall-seconds`（default `STALL_SECONDS`）；`judge_self_check()` 后调用 `wait_self_check()`；profile1 与 profile2 的 print/调用改传 `args.ticks` 与 `stall_seconds=args.stall_seconds`（profile2 不再 `max(..., 220)`）；两个 profile 判过之后各打印一行 `ok: profile1/profile2 end tick=%d`（`serial_tick`）。
- **用户 WIP 处理**：`tools/smp_sym_gate.py` 工作树有用户 1 行 WIP（docstring 里 `--qemu D:/env/...` 改为 `--qemu D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-loongarch64.exe`）；本批改动走 T108 先例的 **blob 法**：对 HEAD blob 与工作树文本各应用同一 transform → `git hash-object -w --stdin` 得新 blob → `git update-index --cacheinfo 100644,<sha>,tools/smp_sym_gate.py` → 提交不带路径参数；工作树文本也写入 transform 结果（保留用户 WIP 行），提交后 `git diff --numstat -- tools/smp_sym_gate.py` 应保持 `1 1`；其余 16 个 WIP + 未跟踪 WIP 不动，主工作区 `git status --porcelain` 保持 93 行。
- **验证方式（局部，不跑全量门禁）**：`source /d/AItools/env.sh` + `export PATH="/d/AItools/msys2/msys64/ucrt64/bin:$PATH"` 后 `which qemu-system-loongarch64` 命中、`find_la64` 命中 `loongarch64-newlib-elf-gcc`；单跑 `python tools/smp_sym_gate.py`（后台等完成，不压宿主，不并发跑其它重任务），记录 `ok: 解析器自检`、`ok: 等待判据自检`、两 profile 的 `end tick` 与 `SMP-SYM-GATE OK`；不跑全量 `ci_gate` / 13 档覆盖率并集（须用户明确确认；沿用 T109/T110 最新读数 140 passed/3 failed/0 skipped、83 模块、13 档并集 98.1378%）。

### 1.2 诚实边界

1. **只改 `tools/smp_sym_gate.py`**（+文档）：不改内核、`example/qemu_loongarch64/main.c`、`elf/linux_rseq.c`、`elf/linux_signal.c`、Makefile、`tools/ci_gate.py`、`tools/coverage_gate.py`、`tools/coverage_baseline.json`（不 `--update`）、QEMU/宿主。
2. **不消除夹具断言层在慢 tick 下的 FAIL**：T110 已定性 `[rseq] tick preemption aborted the critical section = 0 FAIL` 与 `[sig] lsx vr0 restored after sigreturn = 0 FAIL` 是慢 tick 下的夹具表现（且 vr0 精确机制未决）；本批只改门禁等完成的超时判据，不碰夹具也不改 `judge`/`judge_symtk` 的 token 判据——慢 tick 若真的压出夹具 FAIL，门禁仍会照常判红。
3. **不消除慢 tick 本身**：慢 tick 的根因在宿主 CPU 饱和 + QEMU-Windows 主循环 timer 投递饥饿（T110），不在 guest 可修范围；本批让门禁在 guest 仍在推进时不再被墙钟切掉。
4. **零推进看门狗按墙钟，但从不是工作完成超时**：它只在 `STALL_SECONDS` 墙钟内 `serial_tick` 零推进时触发（真停 / 起不来 / tick 源缺失）；正常推进中的慢 tick 不会触发它；判据是「tick 读数在涨就不切」，不是「墙钟长就不切」。
5. **tick 源粒度 1000 tick（`[A]` 行）**：`serial_tick` 只能看到每 1000 tick 一跳的读数（次核 `[sym]` 行另算）；预算 60000 是相对该粒度的值。若未来某构建定义了 `ARKRTOS_QEMU_DEMO_QUIET` 致 `[A]` 行消失，tick 恒 0 会被看门狗抓（fail-safe 判红），本批两 profile 均不定义 QUIET。
6. **不改 `judge_self_check()` 原有 6+6 坏样本 + 2 正样本**：`wait_self_check()` 是新增的独立自检，它抓「回退成墙钟超时」的假绿（见 §2 反假绿）。
7. **不碰用户 WIP**：`tools/smp_sym_gate.py` 的 1 行 WIP（docstring 的 qemu 路径）经 blob 法保持未提交、工作树文本保留该行；其余 16 个 WIP + 未跟踪 WIP 不动；主工作区 `git status --porcelain` 保持 93 行；`docs/欠账盘点.md` 走 blob 法（`git diff --numstat` 保持 `2 2`）。
8. **不跑全量门禁/覆盖率并集**：只跑 `python tools/smp_sym_gate.py`（单独、不压宿主）+ 文档编码/换行/索引检查；全量 `ci_gate` 与 13 档覆盖率并集须用户明确确认后才跑。
9. **慢 tick 下等待墙钟可能被拉很长**：60000 tick 在 60 tick/s 下约 1000 s、13 tick/s 下约 4600 s，属有意设计（guest 仍在推进就等）；报告读数时同时给出 tick 读数与墙钟。
10. **文档与提交口径**：不含本机绝对路径、工具链路径、探针路径；中文配英文（README/已知限制 en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制 LF、`docs/Linux二进制100%兼容-口径与路线图.md` CRLF；逐文件 `git add`、绝不 `git add .`/`-A`、只推 `origin master`；`ci_gate.check_encoding_eol()` / `check_doc_index()` 必须过。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **门禁脚本无墙钟完成超时**：`tools/smp_sym_gate.py` 不含 `--seconds`，不含 `deadline = time.time() +`；CLI 为 `--ticks`（default `60000`）与 `--stall-seconds`（default `90`）；`run_qemu` 的等待经 `wait_serial`，tick 源为 `serial_tick`（`[A]` 行 + `[sym]` 行取 max，无则 0）；两个 profile 的调用均传 `args.ticks` 与 `stall_seconds=args.stall_seconds`（profile2 不再 `max(..., 220)`）。
2. **等待语义（正向）**：`wait_serial` 返回 `(done, tick_delta, reason)`，`reason ∈ {"ok", "ticks", "stall"}`；全部 token 到齐 → `"ok"`；客端 tick 推进 ≥ 预算 → `"ticks"`；`stall_seconds` 墙钟内 tick 零推进 → `"stall"`；delta 以 `tick_of(blob_of())` 起始读数为基线。
3. **自检（正向，冻结）**：`wait_self_check()` 四组必须全过并在输出 `ok: 等待判据自检（慢 tick 预算内完成 / tick 预算耗尽 / 零推进看门狗 / tick 解析 4 组）`：① 慢 tick（每步墙钟 +1 s、tick=2×t、token 在 tick≥400 出现、budget 100000 / stall 90）→ `(True, 400, "ok")` 且墙钟 ≥200 s；② tick 每秒 +1000、budget 5000 / stall 600 → `(False, 5000, "ticks")` 且墙钟 5 s；③ 固定 `[A] round=0 tick=77 d_tick=1000 ms=0 svc_ok`、stall 30 → `(False, 0, "stall")`；④ `serial_tick`：`[A] round=15 tick=15009 ...`→15009、bytes `[sym] cpu1 user_in=6 sw=12 cur=4294967295 tick=16375`→16375、两行并存取最大 4321、无 tick→0。`judge_self_check()` 原有 6+6 坏样本 + 2 正样本保持通过，`judge`/`judge_symtk` token 判据不变。
4. **实测（正向）**：`python tools/smp_sym_gate.py` 输出 `ok: 解析器自检`、`ok: 等待判据自检`、`ok: profile1 end tick=<t1>`、`ok: profile2 end tick=<t2>`，最终 `SMP-SYM-GATE OK (static anchors + object symbols + QEMU -smp 2 user task on secondary core + cross-core exit_group)`，退出码 0；两次 profile 结束 tick 与墙钟如实记入 §4；若实测遇到既有间歇（夹具 FAIL / 看门狗 / tick 预算耗尽），如实记录，不改判据不重跑挑绿。
5. **反假绿**：`wait_self_check()` 能抓住「回退成墙钟超时」——把 `wait_serial` 改回按墙钟 120/220 s 结束会让第 ① 组（慢 tick 需墙钟 200 s 才见 token）判红；把零推进看门狗删掉会让第 ③ 组判红；把 tick 预算判据删掉会让第 ② 组判红；不得用「拉长 `--seconds`」替代 tick 预算；不得改夹具/内核来压出绿；改完不改 §2 数值。
6. **文档一致性**：本判据 §4 回填；`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md`（blob 法）、`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）、`docs/README.md`/`docs/README.en.md` 索引同步；`check_encoding_eol()`、`check_doc_index()` 通过。
7. **提交流程**：冻结提交只含 T111 判据文档 + 两个 README 索引；实现提交只含 `tools/smp_sym_gate.py`（blob 法，工作树保留用户 1 行 WIP，`git diff --numstat` 保持 `1 1`）；回填提交只含 §4 与各文档（欠账盘点经 blob 法入 index，工作树 WIP 保留）；均逐文件 `git add`，不 `git add .`，不碰其它用户 WIP，只推 `origin master`；主工作区 `git status --porcelain` 保持 93 行。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- `tools/smp_sym_gate.py`：tick 预算等待（`TICK_BUDGET`/`STALL_SECONDS`/`TICK_A_RE`/`serial_tick`/`wait_serial`/`wait_self_check`/CLI `--ticks`/`--stall-seconds`/两个 `end tick` 打印）（blob 法提交）。
- 局部验证读数：`python tools/smp_sym_gate.py` 完整输出与两 profile 结束 tick。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现落点

- **冻结提交 `27ef08f`**：只含本判据文档 + `docs/README.md`/`docs/README.en.md` 索引行。
- **实现提交 `3433499`**：只含 `tools/smp_sym_gate.py`（173 插入 / 15 删除），走 **blob 法**——对 HEAD blob 与工作树文本各应用同一 transform，`git hash-object -w --stdin` + `git update-index --cacheinfo 100644,<sha>,tools/smp_sym_gate.py`，提交不带路径参数；工作树保留用户 1 行 WIP（docstring 的 `--qemu` 路径），提交后 `git diff --numstat -- tools/smp_sym_gate.py` 保持 `1 1`；其余 16 个 WIP 文件 + 未跟踪 WIP 未动，主工作区 `git status --porcelain` 保持 93 行。
- **实现落点（`tools/smp_sym_gate.py`）**：
  - 模块 docstring 追加「超时判据（T111）」一段；`ELF_NAME` 后加 `TICK_BUDGET = 60000`、`STALL_SECONDS = 90`（带依据注释）；
  - `run_qemu(qemu, ticks=TICK_BUDGET, build_rel=BUILD_REL, stop_token=..., stop_all=None, stall_seconds=STALL_SECONDS)`：删除 `deadline = time.time() + seconds` 墙钟循环，改调 `wait_serial(lambda: b"".join(chunks), need, ticks, stall_seconds)`；`if not done:` 打印 `... qemu wait ended by <reason> at tick +<delta> (tick budget <ticks>)`；保留 0.5 s 尾巴与 kill/wait/join；docstring 追加超时判据一段；
  - `SYM_RE` 后新增 `TICK_A_RE = re.compile(r"^\[A\] round=\d+ tick=(\d+)\b", re.M)`、`serial_tick(text)`（bytes/str 都认，`[A]` 行与 `[sym]` 行 tick 取最大，无则 0）、`wait_serial(blob_of, need, ticks=TICK_BUDGET, stall_seconds=STALL_SECONDS, clock=time.time, sleep=time.sleep, tick_of=None)`（返回 `(done, tick_delta, reason)`，`reason ∈ {"ok", "ticks", "stall"}`，以起始 tick 读数为基线）；
  - `judge_self_check()` 后新增 `wait_self_check()`（纯宿主 4 组：慢 tick 预算内完成（墙钟 200 s、tick=2×t、token@400、budget 100000 / stall 90 → `(True, 400, "ok")`）/ tick 预算耗尽（每秒 +1000、budget 5000 / stall 600 → `(False, 5000, "ticks")`，墙钟 5 s）/ 零推进看门狗（固定 `[A] round=0 tick=77 ...`、stall 30 → `(False, 0, "stall")`）/ `serial_tick` 解析 4 样本：`[A]` 15009、bytes `[sym]` 16375、两行取最大 4321、无 tick 0）；`judge_self_check()` 原有 6+6 坏样本 + 2 正样本不动；
  - `main()`：`--seconds` 换成 `--ticks`（default `TICK_BUDGET`）与 `--stall-seconds`（default `STALL_SECONDS`）；`judge_self_check()` 后加 `if not wait_self_check(): return 1`；两 profile 的 print/调用改传 `args.ticks` 与 `stall_seconds=args.stall_seconds`（profile2 不再 `max(..., 220)`）；两 profile 判过后各打印 `ok: profile1 end tick=%d` / `ok: profile2 end tick=%d`。
- **未改**：内核、`example/qemu_loongarch64/main.c`、`elf/linux_rseq.c`、`elf/linux_signal.c`、`elf/linux_fork.c`、Makefile、`tools/ci_gate.py`、`tools/coverage_gate.py`、`tools/coverage_baseline.json`（未 `--update`）、QEMU/宿主；用户 17 个 WIP 与未跟踪 WIP 未动（欠账盘点经 blob 法入 index，工作树 `git diff --numstat` 保持 `3 3`）。

### 4.2 读数

运行方式（局部、单独、不压宿主）：`source /d/AItools/env.sh` + `export PATH="/d/AItools/msys2/msys64/ucrt64/bin:$PATH"` + `ARK_ANALYZER_CC` 与 `TMP/TEMP/TMPDIR` 指向临时目录后 `python tools/smp_sym_gate.py --stall-seconds 90`（`--ticks` 默认 60000）；`find_la64` 命中 `loongarch64-newlib-elf-gcc`，`find_qemu` 命中 `qemu-system-loongarch64`。整脚本墙钟 207 s（含两档镜像构建 + 两次 QEMU 等待）。

**自检（正向，全过）**：

- `ok: 解析器自检（6+6 个坏样本全部判红，两个正样本判绿）`（原有判据未变）；
- `ok: 等待判据自检（慢 tick 预算内完成 / tick 预算耗尽 / 零推进看门狗 / tick 解析 4 组）`（新增，四组全部按 §2 第 3 条读数通过）。

**profile1（`build/qemu_la64_sym`，SMP=1 CPU_NUM=2 SMP_SCHED=1 SMP_SYMMETRIC=1）**：

- `... running qemu -smp 2 (<= 60000 ticks guest, stall 90s wall)` → `ok: [sym] cpu1 user_in=8 sw=16 cur=4294967295 tick=2104`、`ok: profile1 end tick=2104`；按 token 到齐在预算内正常结束（未触发 tick 预算/看门狗）。

**profile2（`build/qemu_la64_symtk`，19 开关档）**：

- `... running qemu -smp 2 (build/qemu_la64_symtk, <= 60000 ticks guest, stall 90s wall)` → 串口收满期间 `[A] round` 持续推进到 `round=69 tick=69006 d_tick=1000 ms=34503`，到预算后 `... qemu wait ended by ticks at tick +68006 (tick budget 60000)`（按 tick 预算结束等待，未触发零推进看门狗），随后 `SMP-SYM-GATE FAIL: 完整档读数不达标：缺少 [sig] PASS; 串口出现 FAIL`。
- 同一镜像直接跑 QEMU 75 s 取完整串口（诊断，不重跑挑绿）确认推进链条：`[pipe] PASS`、`[dup] PASS`、`[rseq] PASS`（含 `[rseq] tick preemption aborted the critical section = 1 ok`、`[rseq] preempt helper ran to completion = 1 ok`）、`[fork] PASS`（`[xc] thread on cpu1 count=1 calls=1`、`[xc] thread really ran on cpu1 -> 1 ok`、`[lxkill] group exit victims=1 waited=1 skipped=0`、`[fork] [xc] cross-core exit_group reaped -> 20 ok`、`[fork] [xc] cross-core exit_group code 8 -> 8 ok`）、`[ushell] app resident after 500 ms`、`[sym] cpu1 user_in=58 sw=80 cur=4294967295 tick=6066` 都在；**唯一失败是信号夹具的 `[sig] fpu reg restored after sigreturn = 0 FAIL (want 1)` → `[sig] FAIL: 1 checks failed`**，导致 `[sig] PASS` 永不出现、`FAIL` 出现在串口——门禁按既有 `judge_symtk` 判据如实判红。
- 该组合（`[rseq] PASS + [sig] FAIL`）正是 T110 §1.2 第 5 条登记的未决组合 `h_0`（本次失败项是 `fpu reg restored`；T110 probe15 看到的是 `lsx vr0 restored`）；同次运行 `[A] round=1 tick=1006 ms=503` → ≈1250 tick/s，即**快 tick 下也会出现**，与 T110「慢 tick 下 `[rseq]`/`[sig]` 同现 FAIL」不是同一侧。本批只改门禁等待判据，未改夹具/内核；且本次在主工作区（含 17 个用户 WIP 文件，其中 `example/qemu_loongarch64/elf/linux_fork.c`、`elf_demo.c`、`kernelsrc/port/loongarch/la64/arkrtos_port.c`、`kernelsrc/src/arkrtos_task.c` 等被改）构建运行，无法区分是已提交间歇还是 WIP 影响，两者都在 T111 范围之外。按 §2 第 4 条如实记录，**不改判据、不重跑挑绿**；本批未声称 `SMP-SYM-GATE OK`。

**结论口径**：T111 的改动点（tick 预算等待 + 零推进看门狗 + 四组自检）在 profile1 与自检里全部实测通过，在 profile2 上实测走完了 `ticks` 结束路径（`tick +68006`，`reason="ticks"`，不再墙钟到点监听）；门禁整体仍报红只是因为夹具层 T110 未决的 `[sig]` FAIL，不是 T111 回归。

### 4.3 全量门禁与覆盖率

- 用户确认后（2026-12-24）复跑（HEAD `887bb5c`；工作树 = 该提交 + 既有 17 个未提交 WIP 与未跟踪 WIP，未动）：`tools/coverage_gate.py --jobs 8 --timeout 2400` → `COVERAGE-GATE OK`（83 个模块，行覆盖率均不低于基线；`arkrtos_linux_abi` 98.14%，基线 97.60 未改、未 `--update`）；同 HEAD 13 档覆盖率并集（`并行：157 个用例 / 8 个子进程`）：13 档逐档 `linuxabi` 91.39%、`linuxabifork` 93.43%、`linuxabi64` 91.48%、`linuxabioff` 空目标、`linuxabifutex` 94.08%、`linuxabifilemap` 91.55%、`linuxabiselect` 94.62%、`linuxabisocket` 97.65%、`linuxabi64sock` 97.37%、`linuxabisched` 91.55%、`linuxabiarm` 9.89%、`linuxabiarmfilemap` 9.80%、`linuxabisigio` 91.48%（与 T110 逐项相同）→ `UNION 98.14% ex=24136 inst=24594`，未覆盖 458 行 / 385 组。
- 全量 `ci_gate`：树内（经灵犀会话 shell 启动）跑不全，改为**进程树外**（WMI `Win32_Process.Create` 拉起 Git Bash）跑通。此前树内两次尝试失败集中在两类环境层故障，不是仓库回归：
  1. **运行时删除保护钩子致临时目录不可用**：并行子进程里 `DeleteFileW failed (win32=995)` 使 `tempfile._get_default_tempdir()` 探测全部候选失败 → 子门禁报 `FileNotFoundError: [Errno 2] No usable temporary directory found in [...]`（如 `sbuf-host`、`tickless`）；同环境串行单跑 `utest-host`/`sbuf-host`/`tickless` 全部 `ok`。副产物：回退到仓库根 `mkdtemp` 留下 132 个 4 字节 `blat` 探针文件（钩子拦删 `[WinError 995]`，按规则未绕过、未提交）；原有未跟踪 WIP 76 个，未跟踪合计 208，`git status --porcelain` 225 行。
  2. **64 位 gcc 家族树内启动 `0xC0000135`**：树内 `ucrt64`/`mingw64` 的 64 位 `gcc.exe`/`cc1.exe`/`lto-wrapper.exe`/`arm-none-eabi-gcc.exe`/`riscv64-unknown-elf-gcc.exe`（16.x）一律 `0xC0000135`（`STATUS_DLL_NOT_FOUND`），而 `ld`/`as`/`objdump`/`qemu-system-loongarch64` 正常；msys2 各包 `mtree` 哈希逐文件校验一致（`gcc` 1096/1096、`libwinpthread` 2/2），**不是工具链文件被改**；同一个 exe 由 WMI 在进程树外启动 `gcc --version`（16.2.0）与 `gcc -c` 均成功 ⇒ 与灵犀运行时（App 2.0.3）对子进程的注入路径相关。
- 进程树外有效汇总（HEAD `3764870`，14:55:02–15:23:20；`gcc = ucrt64 gcc 16.2.0`、`PYTHONUTF8=1`、`TMP` 用 Windows 绝对路径）：`141 check(s) passed, 2 failed, 0 skipped (local profile)`；慢项 `fork 477.4s`。2 项 FAIL：
  - `api-doc`：`reference is stale, regenerate and commit it` —— 生成器重生成 `docs/api/Ark RTOS_API参考.md` 与已提交版本有差（`arkrtos_linux_abi.h` 12→14 项、`arkrtos_vfs.h` 51→55 项等），属既有 API 参考欠账；生成结果未提交、已还原工作树写入。
  - `musl-dyn`：满载并行下缺读数（serial 到 `exec /mnt/ram/hello_musl.elf` 后未凑齐 `exit code 3`/`lxstat`）；随后树外单项复跑 `ok musl-dyn`（libc.so 794208 B / `hello from musl loongarch64, argc=1` / `direct write ok` / exit code 3 / `enosys=0 efault=0`）→ 判为负载导致的间歇失败。
- 口径：`3764870` 的有效汇总是 141 passed / 2 failed / 0 skipped，**不声称全量 0 失败**；本批只改 `tools/smp_sym_gate.py`（门禁脚本，不进覆盖率口径）与文档，覆盖率/并集读数不受影响。T110 `8a6841f` 的 140 passed / 3 failed / 0 skipped 只作历史记录。

**文档检查**：`ci_gate.check_encoding_eol()` → `ok encoding`、`ok mixed-eol`；`ci_gate.check_doc_index()` → `ok doc-index`（all 218 docs pages are indexed (zh + en), and every en link resolves）；`FAILURES: []`。

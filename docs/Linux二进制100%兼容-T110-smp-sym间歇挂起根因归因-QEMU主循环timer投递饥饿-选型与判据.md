# T110：smp-sym 既有间歇挂起根因归因——QEMU 主循环 timer 投递饥饿（选型与判据，起批前冻结）

日期：2026-12-23　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按用户指令「继续开新批：把 smp-sym 那个既有间歇挂死点查清，看到底是哪一步停住的」：在干净 worktree（detached `d7c6c7c`）的 symtk 档镜像上加**活体仪表**（内核侧每 500 tick 打一次 timer-handler 墙钟计时 `[T110T]`，宿主侧每 2.5 s 采样串口行数 / `[A] round` 速率 / 全机 CPU%，并人为拉起 14 个 host spinner 压满宿主 CPU 做对照），把「间歇挂死」定性为——

**不是 guest 停住，是宿主侧 CPU 饱和把 QEMU 主循环的 timer 投递饿住**：QEMU 在 Windows 上主循环等事件走毫秒级 `g_poll`，稳态 tick 率约 690/s（名义 2000/s，`[A] round` 1.40–1.53 s/1000 tick）；宿主 CPU 一旦被占满，主循环线程被剥到接近 0 CPU，timer 投递崩塌到 32–60 tick/s（guest 时间被拉慢 11–30×）；撤掉负载 2 s 内恢复 700 tick/s。慢 tick 同窗里两条历史 FAIL 1:1 复现（`[rseq] tick preemption aborted the critical section = 0 FAIL`、`[sig] lsx vr0 restored after sigreturn = 0 FAIL`），快 tick 的对照运行两条都 PASS。门禁 220 s 超时缺 token 与夹具 3000 ms 超时，都是这条外因的下游表现。

本批为**纯调查 + 文档归因批**：不改生产代码、测试、门禁脚本与 QEMU/宿主，不声称修掉间歇挂起；只把根因、证据链、未决项与冻结判据写死。

## 1. 选型

### 1.1 逐条选型依据

- **调查载体（只读，不进主工作区）**：`git worktree add --detach` 建干净工作树（HEAD `d7c6c7c`，不含用户 17 个 WIP 改动），在 symtk 档（19 个 `SYMTK_DEFS` 宏）构建 `ark_qemu_la64.elf`，只在该工作树里以**未提交**调试改动（4 文件 +263 行：`example/qemu_loongarch64/main.c`、`kernelsrc/port/loongarch/la64/arkrtos_port.c`、`kernelsrc/src/arkrtos_smp_sched.c`、`kernelsrc/src/arkrtos_task.c`）加仪表：
  - `[T110T] c0 n=500 rd_dt500= hsum500= hmax=`——主核每第 500 次 timer 中断打一行：`rdtime.d`（100 MHz ≈ 10 ns 计数，校准：probe15 串口两次收行间隔 20.18 s 对 `rd_dt500=2038497470` 即 20.38 s）算「500 tick 的墙钟跨度 / 这 500 次 `arkrtos_kernel_tick_handler()` 的墙钟合计与最大单次」；
  - `[T110]`（每 2000 次 timer 中断的任务表/运行核状态）、`[T110W]`（stall 与 timer 重装）、`[T110E]`（异常事件环）、异常表 ANOM 打印——用于确认「停住」时 guest 侧没有卡在 handler 里。
  - 仪表是墙钟读数（`rdtime.d`），包含被宿主挂起的时间，不是 CPU 时间——饱和窗口里 `hsum/hmax` 会跟着变大，读法见 §2 反假绿第 ③ 条。
- **宿主侧采样（probe12–15）**：每 2.5 s 打 `lines`（串口累计行）、`host=`（`psutil.cpu_percent(None)` 全机口径，只作趋势）、`rate=`（由最近两条 `[A] round` 的 round 差换算，每 round 1000 tick）。对照手段：`K=14` 个 `python -c "while True: pass"` spinner 在指定时间窗口拉起、窗口结束 kill。`qemu_tot` 取自 `psutil.Process.cpu_times()` 单线程读数，全程 0.0%、已弃用不作证据。
- **probe14（K=14，load_start=12.5 s，load_dur=16.7 s，总 76 s）——稳态 / 慢 tick / 恢复三段齐全的对照运行**：

  | 阶段 | 宿主 | `[A]` round 间隔 | `[T110T]` 读数 | 串口 |
  |---|---|---|---|---|
  | 负载前（t≤12.5 s） | host 53–68% | 1.40–1.53 s/1000 tick（rate 636–715/s） | — | 每 2.5 s 增 30–160 行 |
  | 负载中（t=12.5–29.2 s） | host 100% | round 8（t=11.9）→ round 9（t=28.6）= **16.74 s/1000 tick**（≈60 tick/s） | n=9000：`rd_dt500=1571769470`（**15.72 s/500 tick ≈ 32 tick/s**）、`hsum500=2219500`（≈22.2 ms / 500 次，均 ≈44 µs，占该窗 0.14%）、`hmax=284060`（≈2.84 ms） | 17 s 只从 1158 增到 1162 行（+4 行） |
  | 负载撤掉（t≥29.2 s） | host 50–58% | 2.03 s 后回到 1.45 s/1000 tick，随后 668–706/s | n=10000：`rd_dt500=71376250`（**0.71 s/500 tick ≈ 700 tick/s**） | 每 2.5 s 增 30–32 行 |
  | 夹具结果（同一镜像） | — | — | — | `[rseq] tick preemption aborted the critical section = 1 ok`、`[rseq] PASS`；`[sig] lsx vr0 restored after sigreturn = 1 ok`、`[sig] PASS` |

  该次运行三段都干净：负载前正常、负载中 tick 崩塌 11× 且 handler 合计仅 22.2 ms（**时间不在 handler 里**）、撤负载 2 s 内恢复、夹具在快 tick 段都过。
- **probe15（K=14，load_start=0.2 s，load_dur=40 s，总 75 s）——慢 tick 与两条夹具 FAIL 同现**：
  - `rate` 全程 38–48/s（host 87–100%）；LOAD OFF 后 host 仍 87–100%（外部负载未消），`rate` 只慢慢涨到 106→178/s（不恢复）。
  - `[T110T]` 窗口（串口时间）：n=500 `rd_dt500=589499860`（5.89 s/500）、n=1000 `rd_dt500=2038497470`（20.38 s/500 ≈ 24.5 tick/s，`hsum500=272719890` ≈ 2.73 s，`hmax=43902110` ≈ 0.439 s）、n=1500 `rd_dt500=1538566820`（15.39 s/500，`hsum500=599385470` ≈ 5.99 s，`hmax=75715790` ≈ 0.757 s）……直到窗口后段回到 0.75–0.92 s/500（543–664 tick/s）。饱和窗口里 `hsum/hmax` 的墙钟读数随宿主挂起而变大，但 handler 代码是定长路径（无自旋、无等待），没有把 20.38 s 吃进来的结构。
  - 夹具结果：`[rseq] tick preemption aborted the critical section = 0 FAIL (want 1)`（t=2.887）、`[sig] lsx vr0 seen in handler = 1 ok` 但 `[sig] lsx vr0 restored after sigreturn = 0 FAIL (want 1)`（t=5.6）→ `[rseq] FAIL: 1 checks failed`、`[sig] FAIL: 1 checks failed`，两者与慢 tick 同步出现。
- **历史日志汇总（本批 probe 之前的 `e_`/`f_`/`g_`/`h_` 串口日志，逐次如实）**：
  - `e_0`/`e_1`：`[sig]` FAIL（restored=0）；`e_3`：PASS；`e_2`：停在 `[A] round=116 tick=116006 d_tick=1000 ms=58003`（**58 s/1000 tick ≈ 17 tick/s**），夹具 3000 ms 超时未报（只 2 行 `finished after`）。
  - `f_0`/`f_2`/`f_4`/`f_5`：PASS；`f_1`：`[rseq] tick preemption aborted the critical section = 0 FAIL`；`f_3`：`[rseq]`/`[sig]`/`[pipe]`/`[dup]` 全部 `finished after 3000 ms, exit code (not reported)`（tick 慢到夹具超时，另见 `[T110E]` 事件环）。
  - `g_0`–`g_5`：6 次全部 `[sig] lsx vr0 restored = 0 FAIL`；其中 `g_0`/`g_1`/`g_2`/`g_4` 同时 `[rseq] tick preemption = 0 FAIL`，`g_3`/`g_5` 只有 `[sig]` FAIL。
  - `h_0`（未带 `[T110T]` 仪表的旧镜像）：`[rseq] PASS` 且 `[sig] lsx vr0 restored = 0 FAIL`——历史里存在「rseq 过、sig 挂」的组合，本批两次带仪表的运行没复现该组合（probe14 两者 PASS、probe15 两者 FAIL），列为未决。
- **QEMU 侧机制（只读源码核对）**：主循环 timer 投递在 Windows 走 `g_poll` 毫秒级超时，稳态 tick ~690/s（名义 2000/s，对应 `[A]` 1.40–1.53 s/1000 tick）；宿主 CPU 饱和时主循环线程几乎拿不到 CPU（前序 probe 实测其 CPU 落到 0–1%），timer 回调链（`loongarch_cpu_update_irq/HARD`、`helper_idle` 真 halt、`helper_csrwr_ticlr` async 清 IS 等）无从被驱动 → guest 看到的是「两次 tick 之间隔了十几到二十秒」。
- **夹具与内核代码核对（只读，未改）**：
  - `example/qemu_loongarch64/elf/linux_rseq.c`：两同优先级线程 6M/20M spin，依赖 10-tick 时间片抢占才会出 `tick preemption aborted the critical section = 1`——慢 tick 下时间片被拉长，该检查落 0 是时间口径的必然，不是内核 rseq 语义回归。
  - 信号帧与上下文路径（`arkrtos_linux_abi.c` 的 `lx_sig_build_frame`/`lx_rt_sigreturn`/`lx_sig_install`、`la_smp_trap_c`、`arkrtos_context.S` 的 `LA_FP_SAVE/RESTORE` 含 32 条 LSX vr 与 LASX 槽区、`sms_sym_switch`/`arkrtos_sched_activate`）：`LX_SIGFRAME_MAX_WORDS 260`、`arkrtos_port_svc_frame_bytes()`=`LA_FR_SIZE` 2080/1040、export/import 按 `LA_FR_WORDS` 整帧拷贝并保留 PRMD 低 2 位、调度只改 `stack_ptr` 不拷帧——**未发现缺角**，排除「帧拷贝丢向量」「调度帧预算不够」「LASX 对齐算错」三类候选。
  - `docs/Linux可执行文件兼容-系统调用ABI.md` §「实测读数（[sig] 行，QEMU LA64）」已记载过「`frame_bytes` 恒返 528 → seen=1 ok / restored=0 FAIL / exit code 1」这种同形态读数（那次是变异快照的假绿反证）；本次是间歇出现且与慢 tick 同现。
- **probe13 的「未恢复」已被证伪**：上一轮 K=14 45 s 的 probe13 在 LOAD OFF 后 44 s tick 率没恢复，本轮 probe14 在负载窗口只有 16.7 s 时 2.03 s 内恢复到 700 tick/s；probe15 显示 LOAD OFF 后 `host` 仍 87–100%（外部 ivl/cc1/svchost 等未消）时 tick 只从 38/s 缓慢升到 178/s——「是否恢复」取决于宿主 CPU 解放与否，不是 guest 慢态残留。
- **结论与落点**：smp-sym 间歇挂起的停点是「宿主没把 QEMU 主循环/vCPU 线程排上 → timer 投递断档 → guest 时间被拉慢 11–30× → 门禁 220 s 超时缺 token / 夹具 3000 ms 超时未报」。根因在宿主 + QEMU-Windows 主循环调度，不在 guest 可修范围；本批落点因此是**调查结论 + 文档归因**，不改代码不改门禁不改 QEMU（`tools/smp_sym_gate.py` 还是用户 WIP 只读文件）。

### 1.2 诚实边界

1. **纯调查 + 文档批**：不改生产代码、测试、构建、门禁脚本、覆盖率基线（97.60 不变、未 `--update`）；交付是本文档 + 索引/限制/路线图/欠账盘点回填。
2. **不修 QEMU / 宿主**：不改 QEMU 源码、不改 Windows 进程优先级或 CPU 亲和、不写宿主动脚本；不声称修掉间歇挂起，只给根因归因与证据链。
3. **不改 `tools/smp_sym_gate.py`**：它是用户 17 个 WIP 之一（只读），不改它的 220 s 超时、判据与解析器；不改 `example/qemu_loongarch64/elf/linux_rseq.c`、`linux_signal.c` 夹具；不改任何用户 WIP 与未跟踪文件（主工作区 `git status --porcelain` 保持 93 行）。
4. **`[sig] lsx vr0 restored=0 FAIL` 不定性为独立缺陷，也不定性为纯夹具问题**：已确认它与慢 tick 同现（probe15 FAIL / probe14 PASS；历史 e_0/e_1/g_* 等 FAIL），但「慢 tick 下一次 sigreturn 为何读回 handler 之前的值」的精确时序机制未定论（已排除 handler 慢、export 大小、调度帧拷贝缺角、LASX 对齐四种候选），列为**未决项**，建议后续单开一批。
5. **`[rseq] PASS + [sig] FAIL` 组合未解释**：历史 `h_0` 一次出现，本批两次带仪表运行未复现；两者是否同根留作未决，不合并、不推定。
6. **仪表不提交**：`[T110T]`/`[T110]`/`[T110W]`/`[T110E]` 调试改动只在干净 worktree 以未提交形式存在，绝不进主工作区、绝不提交；probe 脚本与日志留在临时目录、不入库。
7. **不自行跑全量门禁与覆盖率**：不自行跑全量 `ci_gate` / 13 档覆盖率并集（须用户明确确认）；只跑文档相关的编码/换行/索引检查。
8. **QEMU 只证明到 L2**：全部读数来自 QEMU LA64 虚拟板（Windows 宿主），不声称真机；宿主为 Windows + Git Bash 环境，Linux 宿主上的 QEMU 主循环行为不在本批读数范围。
9. **读数口径**：`[A] round` 每 round 1000 tick（`d_tick=1000`），tick 率由 round 间隔换算；`rdtime.d` 100 MHz ≈ 10 ns 计数（校准：probe15 串口间隔 20.18 s 对 `rd_dt500=2038497470` = 20.38 s），`hsum/hmax` 是墙钟不是 CPU 时间；`host%` 用 `psutil.cpu_percent(None)` 全机口径（偶发 >100% 只作趋势）；`qemu_tot` 单线程读数失真（0.0%）已弃用；spinner 为 14 个 `python -c "while True: pass"`。
10. **不含本机路径**：新增/修改的文档不写本机绝对路径、工具链路径、探针路径；逐文件 `git add`，绝不 `git add .`/`git add -A`，只推 `origin master`；README/欠账盘点/已知限制 LF，`docs/Linux二进制100%兼容-口径与路线图.md` CRLF；中文页与英文页同步；`ci_gate.check_encoding_eol()` 与 `check_doc_index()` 通过。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **稳态口径（正向）**：symtk 档镜像无外加负载时 `[A] round` 间隔 **1.40–1.53 s/1000 tick**（≈660–715 tick/s；名义 2000/s），probe14/probe15 负载前 `rate` 读数 636–715/s。
2. **慢 tick 复现口径（正向，数值冻结）**：14 个 host spinner 压满宿主 CPU 时——① 串口行 17 s 窗口只增 4 行（probe14：1158→1162）；② `[A]` 相邻 round 间隔 **16.74 s/1000 tick**（≈60 tick/s）；③ `[T110T]` `rd_dt500=1571769470`（**15.72 s/500 tick ≈ 32 tick/s**）；④ 同一窗口 timer handler `hsum500=2219500`（≈22.2 ms / 500 次，均 ≈44 µs，占窗口 0.14%）、`hmax=284060`（≈2.84 ms）→ 时间不在 handler 里。
3. **恢复口径（正向）**：撤掉负载（LOAD OFF）后 **2.03 s 内** `[A]` 回到 1.45 s/1000 tick，下一窗 `rd_dt500=71376250`（**≈0.71 s/500 tick ≈ 700 tick/s**）；宿主仍有外部负载（host 87–100%）时 tick 只从 38/s 缓慢升到 178/s，不算「未恢复」的 guest 证据。
4. **夹具同步 FAIL 口径**：慢 tick 下 `[rseq] tick preemption aborted the critical section = 0 FAIL (want 1)` 复现（probe15 t=2.887；历史 f_1、g_0/g_1/g_2/g_4）；`[sig] lsx vr0 seen in handler = 1 ok` 但 `restored after sigreturn = 0 FAIL (want 1)` 复现（probe15 t=5.6；历史 e_0/e_1/g_0..g_5/h_0）；快 tick 的 probe14 两者都 PASS（`= 1 ok` + `[rseq] PASS` + `[sig] PASS`）。
5. **反假绿**：
   - 不得以「拉长超时 / 重跑到绿」掩盖根因，不声称已修掉间歇挂起；
   - 不把 14 个 spinner 写成 QEMU 线程或写错归属（它们是 14 个 host Python 进程，目的是占满宿主 CPU）；
   - 不把 `rdtime` 墙钟读数（`hsum/hmax`）说成 CPU 时间——饱和窗口里它含宿主挂起的时间；
   - 不用 `qemu_tot` 单线程读数（全程 0.0%，失真）作证据；
   - 历史日志逐次如实记录（含 1 次 `[rseq] PASS + [sig] FAIL` 组合与 `e_2`/`f_3` 两次夹具超时未报的挂起），不挑绿的一次写；
   - 不改 `tools/smp_sym_gate.py`（用户 WIP），不改 `tools/coverage_gate.py` / `tools/coverage_baseline.json` / 不 `--update`，不跑全量门禁冒充证据；不碰用户 17 个 WIP 文件与未跟踪 WIP。
6. **文档一致性**：本判据 §4 回填；`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md`（blob 法，`git diff --numstat` 保持 `2 2`）、`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）、`docs/README.md`/`docs/README.en.md` 索引同步；`check_encoding_eol()`、`check_doc_index()` 通过。
7. **提交流程**：冻结提交只含 T110 判据文档 + 两个 README 索引；回填提交只含 T110 §4 与各文档；均逐文件 `git add`，不 `git add .`，不碰用户 WIP，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 调查读数（均在干净 worktree 的调试镜像上取得、不提交）：probe12–15 宿主采样、`[T110T]`/`[T110]`/`[T110W]`/`[T110E]` 仪表读数、历史 e/f/g/h 日志汇总、QEMU 主循环机制核对、信号帧/上下文代码只读核对。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现落点

- **纯调查 + 文档批，主工作区零代码改动**：`git status --porcelain` 保持 93 行（17 个用户 WIP 文件 + 未跟踪 WIP 未动），T110 只新增本文档 + 改 `docs/README.md`/`docs/README.en.md`（冻结提交 `50697d5`）与本节 + `docs/已知限制.md`/`.en.md` + `docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）+ `docs/欠账盘点.md`（blob 法，`git diff --numstat` 保持 `2 2`）（回填提交）。
- **调试仪表不提交**：干净 worktree（`git worktree add --detach`，HEAD `d7c6c7c`）上 4 文件 +263 行未提交改动（`example/qemu_loongarch64/main.c` +34、`kernelsrc/port/loongarch/la64/arkrtos_port.c` +170、`kernelsrc/src/arkrtos_smp_sched.c` +2、`kernelsrc/src/arkrtos_task.c` +57：`[T110T]`/`[T110]`/`[T110W]`/`[T110E]`/ANOM 打印）；调查结束即弃，从未进入主工作区。symtk 档镜像按 19 个 `SYMTK_DEFS` 宏构建（`BUILD=build/qemu_la64_symtk`，ELF 带 `[T110T]` 仪表），QEMU 参数 `-machine virt -m 128M -smp 2 -nographic -display none -monitor tcp:127.0.0.1:5315,server,nowait -kernel ark_qemu_la64.elf`。
- **未改**：生产代码、测试、构建脚本、门禁脚本（含用户 WIP 的 `tools/smp_sym_gate.py`）、`example/qemu_loongarch64/elf/linux_rseq.c` 与 `linux_signal.c` 夹具、`tools/coverage_gate.py` / `tools/coverage_baseline.json`（未 `--update`）、QEMU 源码与宿主环境。

### 4.2 读数

**probe14 三段对照（K=14 spinner，load_start=12.5 s，load_dur=16.7 s，总 76 s，symtk 档带仪表镜像）**：

| 阶段 | host（全机 CPU%） | `[A]` round 间隔（tick 率） | `[T110T]` | 串口行 |
|---|---|---|---|---|
| 负载前 | 53–68% | 1.40–1.53 s/1000 tick（rate 636–715/s） | — | 每 2.5 s 增 30–160 行 |
| 负载中 | 100% | round 8（t=11.9 s）→ round 9（t=28.6 s）= **16.74 s/1000 tick（≈60 tick/s）** | n=9000：`rd_dt500=1571769470`（15.72 s / 500 tick ≈ **32 tick/s**）、`hsum500=2219500`（≈22.2 ms / 500 次，均 ≈44 µs，占该窗 **0.14%**）、`hmax=284060`（≈2.84 ms） | 17 s 只从 1158 增到 1162 行（+4 行） |
| 负载撤掉后 | 50–58% | 2.03 s 后回到 1.45 s/1000 tick，随后 668–706/s | n=10000：`rd_dt500=71376250`（**0.71 s / 500 tick ≈ 700 tick/s**） | 每 2.5 s 增 30–32 行 |
| 夹具结果 | — | — | — | `[rseq] tick preemption aborted the critical section = 1 ok`、`[rseq] PASS`；`[sig] lsx vr0 seen in handler = 1 ok`、`[sig] lsx vr0 restored after sigreturn = 1 ok`、`[sig] PASS` |

**probe15 慢 tick（K=14，load_start=0.2 s，load_dur=40 s，总 75 s）**：`rate` 全程 38–48/s（host 87–100%）；LOAD OFF 后 host 仍 87–100%（外部负载未消），`rate` 只从 48/s 缓升到 106→178/s，未回到稳态。`[T110T]`：n=500 `rd_dt500=589499860`（5.89 s/500）、n=1000 `rd_dt500=2038497470`（**20.38 s/500 ≈ 24.5 tick/s**，`hsum500=272719890` ≈ 2.73 s、`hmax=43902110` ≈ 0.439 s）、n=1500 `rd_dt500=1538566820`（15.39 s/500，`hsum500=599385470` ≈ 5.99 s、`hmax=75715790` ≈ 0.757 s）、n=2000 `537151440`（5.37 s/500）、n=2500 `402833180`（4.03 s/500）、n=3000 `537325090`（5.37 s/500）、n=3500 `92140520`（0.92 s/500）、n=4000 `434990180`（4.35 s/500）、n=4500 `481793590`（4.82 s/500）、n=5000 `77034050`（0.77 s/500）、n=5500 `487871580`（4.88 s/500）、n=6000 `75269940`（0.75 s/500 ≈ 664 tick/s）。饱和窗口 `hsum/hmax` 的墙钟读数会随宿主挂起变大（`rdtime.d` 是墙钟），handler 代码本身是定长路径，无自旋无等待。夹具结果：`[rseq] tick preemption aborted the critical section = 0 FAIL (want 1)`（t=2.887 s）、`[rseq] FAIL: 1 checks failed`（t=3.186 s）；`[sig] lsx vr0 seen in handler = 1 ok` 但 `[sig] lsx vr0 restored after sigreturn = 0 FAIL (want 1)`（t=5.605 s）、`[sig] FAIL: 1 checks failed`（t=5.6 s）。同一镜像、同一夹具，慢 tick 下两条 FAIL 1:1 复现，快 tick 的 probe14 两条都 PASS。

**历史日志逐次汇总（22:04 `e_` / 22:09 `f_` / 22:16 `g_` / 22:31 `h_0`，`h_0` 为无 `[T110T]` 仪表的镜像）**：

| 组 | 次数 | 结果 |
|---|---|---|
| `e_` | 4 | `e_0`/`e_1`：`[sig]` FAIL（restored=0）；`e_3`：PASS；`e_2`：停在 `[A] round=116 tick=116006 d_tick=1000 ms=58003`（**58 s/1000 tick ≈ 17 tick/s**），只 2 条 `finished after`，夹具 3000 ms 超时未报 |
| `f_` | 6 | `f_0`/`f_2`/`f_4`/`f_5`：PASS；`f_1`：`[rseq] tick preemption = 0 FAIL`；`f_3`：`[rseq]`/`[sig]`/`[pipe]`/`[dup]` 全 `finished after 3000 ms, exit code (not reported)`（夹具超时，另有 `[T110E]` 事件环输出） |
| `g_` | 6 | 6/6 `[sig] lsx vr0 restored = 0 FAIL`；`g_0`/`g_1`/`g_2`/`g_4` 同时 `[rseq] tick preemption = 0 FAIL`，`g_3`/`g_5` 只有 `[sig]` FAIL |
| `h_0` | 1 | `[rseq] PASS` 且 `[sig] lsx vr0 restored = 0 FAIL`（未决组合） |

**QEMU 主循环机制（只读源码核对）**：Windows 下主循环事件等待走 `g_poll` 毫秒级超时，timer 投递稳态仅 ~690 tick/s（名义 2000/s，对应 `[A]` 1.40–1.53 s/1000 tick）；宿主 CPU 饱和时主循环线程 CPU 落到近 0，timer 回调链（`loongarch_cpu_update_irq` / `HARD`、`helper_idle` 真 halt、`helper_csrwr_ticlr` async 清 IS 等）不被驱动，guest 看到两次 tick 间隔 15–20 s。

**代码只读核对（未发现缺角）**：信号帧 `LX_SIGFRAME_MAX_WORDS 260`、`arkrtos_port_svc_frame_bytes()` 返回 `LA_FR_SIZE`（LASX 档 2080、LSX 档 1040）、export/import 按 `LA_FR_WORDS` 整帧拷贝并保留 PRMD 低 2 位、`lx_sig_install` 按 ra→sp→a1/a2→era 顺序最后写 era、`lx_finish` 对 `LX_RET_PTR_DONE` 不投信号；`arkrtos_context.S` 的 `LA_FP_SAVE/RESTORE` 含 32 条 LSX vr0..vr31@528+16i 与 LASX 槽区（32 条 xvst/xvld，32 字节对齐）；`la_smp_trap_c`、`sms_sym_switch`、`arkrtos_sched_activate` 只改 `stack_ptr` 不拷帧。候选解释（handler 慢 / export 大小不够 / 调度拷贝缺向量 / LASX 对齐）逐条排除。`docs/Linux可执行文件兼容-系统调用ABI.md` §「实测读数（[sig] 行，QEMU LA64）」已有同形态读数记载（`frame_bytes` 恒返 528 变异 → seen=1 ok / restored=0 FAIL / exit code 1）。

**probe13 的「未恢复」已证伪**：上一轮 K=14 45 s 的 probe13 在 LOAD OFF 后 44 s tick 率未恢复，本轮 probe14 在 16.7 s 负载窗口下 2.03 s 内恢复到 700 tick/s；probe15 说明 LOAD OFF 后 host 仍 87–100% 时 tick 只缓慢回升——是否恢复取决于宿主 CPU 是否解放，不是 guest 慢态残留。

**文档检查**：`ci_gate.check_encoding_eol()` → `ok encoding`（all own sources decode as utf-8）、`ok mixed-eol`（no file mixes CRLF and LF）；`ci_gate.check_doc_index()` → `ok doc-index`（all 217 docs pages are indexed (zh + en), and every en link resolves）；`FAILURES: []`。

**未决项（如实留开放，不合并结论）**：① `[sig] lsx vr0 restored = 0 FAIL` 在慢 tick 下的精确时序机制（已排除 handler 慢、export 大小、调度帧拷贝缺角、LASX 对齐四种候选，但未构造出最小复现）；② 历史 `h_0` 的 `[rseq] PASS + [sig] FAIL` 组合未复现、未解释。建议后续单开一批。

### 4.3 全量门禁与 13 档覆盖率并集（2026-12-24 用户确认后复跑）

- **触发**：用户 2026-12-24 指令「确认，跑一遍全量 ci_gate 和 13 档覆盖率并集，读数回填文档后再推送我」。在主工作区 HEAD `1875d51` 上跑（相对 `d7c6c7c` 只有 docs 改动、无代码差异；`git status --porcelain` 仍 93 行，17 个用户 WIP 未提交、未触碰）。
- **`python tools/coverage_gate.py --jobs 8 --timeout 2400`** → **`COVERAGE-GATE OK  (83 个模块，行覆盖率均不低于基线)`**（83 个 `ok` 行）。`arkrtos_linux_abi` 逐档：linuxabi 91.39% / linuxabifork 93.43% / linuxabi64 91.48% / linuxabi64sock 97.37% / linuxabifutex 94.08% / linuxabifilemap 91.55% / linuxabiselect 94.62% / linuxabisocket 97.65% / linuxabisched 91.55% / linuxabiarm 9.89% / linuxabiarmfilemap 9.80% / linuxabisigio 91.48%，linuxabioff 空目标；基线 97.60 未改、未 `--update`。
- **13 档覆盖率并集**（`arkrtos_linux_abi.c`，与 T107/T108/T109 同一口径 `cov_union.py`）→ **24136/24594 = 98.1378%**，未覆盖 **458** 行（385 组），与 T107/T108/T109 完全持平（T110 不改 `kernelsrc`，预期不变，实测一致）。逐档 `ex/inst`：linuxabi 15212/16645、linuxabifork 17170/18378、linuxabi64 15350/16780、linuxabifutex 16418/17451、linuxabifilemap 15679/17127、linuxabiselect 17817/18830、linuxabisocket 20493/20987、linuxabi64sock 20440/20992、linuxabisched 15532/16965、linuxabiarm 1651/16690、linuxabiarmfilemap 1684/17176、linuxabisigio 15346/16775、linuxabioff 空目标。
- **`python tools/ci_gate.py --jobs 8 --timeout 2400`（local profile）** → **140 passed / 3 failed / 0 skipped**。3 项 FAIL：
  - `api-doc`：`reference is stale, regenerate and commit it`（用户 17 个 WIP 头文件尚未提交，既有预期，不提交、不改判据）。
  - `smp-sym`：`tick=1000 ms=75503 d_ms=500 ms_svc=75503 svc_ok`、`[B] woke, round=152 tick=151006`、`[A] round=152 tick=152006 d_tick=1000 ms=76003` → **75.5 s/1000 tick ≈ 13 tick/s**，正是本批判据 §2 第 2 条的慢 tick 表征，既有间歇（T110 归因对象），不是新回归。
  - `musl-dyn`：串口只到 `hello from musl loongarch64, argc=1` + `direct write ok` + `TASK:5030 task 10 exits (self kill)`（`/lib/libc.so` 870064 B、`[STK] task 14: stack bottom flag overwritten`），缺 `exit code 3` / `enosys=0` / `efault=0` 读数（固定 `--wait 8` 窗口内没跑完）；**同分位单独复跑 `python tools/realbin_musl_gate.py` → 5 passed, 0 failed、`MUSL-DYN-GATE OK (5 checks)`**（interp-window libc.so 870032 B ≤ INTERP_SIZE 1048576 B、17% 余量 / fixture / kernel / entry 0x12017bb0c = INTERP_BASE + 0x7bb0c / exec 五项全 PASS，与 T109 读数一致）。判为并行 `--jobs 8` 负载下的瞬时失败（与 §4.2 慢 tick 机制同源：宿主 CPU 被并行 QEMU 占满，固定墙钟等待窗口内 guest 没推进到 exit code 3），不是 T110 改动的回归（T110 零代码改动）。
- 读数来自 QEMU（L2），不是真机；未改 §2 判据数值；`ci_gate.check_encoding_eol()` 与 `check_doc_index()` 通过。

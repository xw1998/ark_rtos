# T114：线程初始帧 LASX 槽位相位归一化修复（选型与判据，起批前冻结）

日期：2026-12-24　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

承接 T113 §1.1 / §4.4 第 4 条登记的「其它整帧拷贝点同有相位翻转可能」，按用户指令开 **T114**：把 `arkrtos_port_paging_thread_frame`（`CLONE_THREAD` 的初始帧落地，LA64 port 层）整帧线性拷贝的 **LASX 槽位相位归一化**补上——父线程 trap 帧基址与子线程初始帧地址 `va = child_sp - LA_FR_SIZE` 都是 16 字节对齐，但 `child_sp` 只校验 16 字节对齐（`(child_sp & 15ul) != 0ul` 才回 -1），`LA_FR_SIZE = 2080` 是 32 的整数倍，于是 `va` 与父帧基址 mod 32 可同为 0/16、也可相差 16；`LA_FP_RESTORE` 按帧基址相位挑 LASX 槽（字 130/字节 1040 或字 132/字节 1056），线性拷贝会把 32×32 字节的 `$xr` 块整块挪位，子线程第一次被恢复时 `$xr0..$xr31` 读错位（轻则清零、重则 16 字节错位），与 T112/T113 的静默错值同类。修法：`ARKRTOS_USE_LASX == 1` 时按**目标帧基址 `va` 的相位**搭 `s_thr_frame`——前缀字 0..129 线性（含 GPR/ERA/PRMD/FPR/FCSR/LSX）、字 130..259 先清 0、再从源帧 `src[slot_src .. slot_src+127]` 搬 128 字到 `s_thr_frame[slot_dst .. slot_dst+127]`，其中 `slot_src = la_lasx_slot_word(p_exc_ctx)`、`slot_dst = la_lasx_slot_word((const void *)va)`；A0 清零 / SP 写 `child_sp` / TP 写 `child_tls` 三条覆写仍在（字 1..3 属前缀，覆写后不被搬运覆盖）。非 LASX 档保持原线性循环；`LA_FP_SAVE/RESTORE`、`clone_frame`、`ushell_start*`、`stack_init`、`export/import`、帧长/`LA_FR_WORDS`、夹具与 Makefile 一概不动。先冻结本判据推 gitee，再实现、在干净副本重建 symtk 档并用临时夹具（不提交）实测两个 `child_sp` 相位、附反假绿控制组，读数回填后再推送。

## 1. 选型

### 1.1 逐条选型依据

- **风险点核对（只读复核 HEAD `021d021`）**：
  - `kernelsrc/port/loongarch/la64/arkrtos_port.c` 的 `arkrtos_port_paging_thread_frame`（`ARKRTOS_USE_LINUX_FORK == 1` 且 `ARKRTOS_USE_LINUX_THREAD == 1` 内）：入口只要求 `child_sp != 0` 且 `(child_sp & 15ul) == 0ul`，`va = child_sp - LA_FR_SIZE`；随后 `for(i = 0u; i < LA_FR_WORDS; i++) s_thr_frame[i] = src[i];` 线性拷贝父 trap 帧，再覆写 `LA_FR_A0`/`LA_FR_SP`/（可选）`LA_FR_TP`，最后 `arkrtos_port_paging_write_space(space, va, s_thr_frame, LA_FR_WORDS)` 把整块写到子空间 `va`；子任务在 `arkrtos_elf_thread` 里 `p_child->stack_ptr = frame_va = va`，第一次被恢复时 `LA_FP_RESTORE` 以该帧基址选 LASX 槽。
  - `LA_FR_SIZE` 在 LASX 档为 2080（65 × 32，mod 32 = 0），`arkrtos_context.S` 的 `LA_FP_SAVE/RESTORE` 用 `t0 = (base + 1056) & ~31`：基址 mod 32 = 0 → 槽字偏移 132（字节 1056）、字 130..131 是 16 字节空隙；基址 mod 32 = 16 → 槽字偏移 130（字节 1040）、字 258..259 是尾部。`va` mod 32 = `child_sp` mod 32，两种取值（0/16）都合法；父线程 trap 帧基址同样 16 字节对齐（mod 32 ∈ {0, 16}，由内核 trap 入口栈决定），所以父基址与 `va` 相位可能相同也可能相差 16 字节——相差时 `$xr0..$xr31`（1024 字节块）在恢复时整块错位。
  - T113 只修了信号帧路径的 `arkrtos_port_svc_frame_export` / `arkrtos_port_svc_frame_import`，且 §4.4 第 4 条明确「fork/clone/upcall 等其它整帧拷贝点不验不改」；用户本轮点名 `arkrtos_port_paging_thread_frame`。
  - 其它建帧点已核过、本批不改：`arkrtos_port_paging_clone_frame`（同 VA 拷贝，父子帧地址相同、相位恒定）；`arkrtos_port_ushell_start` / `ushell_start_raw` / `arkrtos_port_stack_init`（整帧清零起步，无父帧继承）；`arkrtos_port_svc_frame_export/import`（T113 已归一化）。
- **为什么复用 `la_lasx_slot_word` 而不是另写算式**：
  - 该静态函数（T113 加入，定义在文件后部）就是 `(((base + 1056) & ~31) - base) >> 3`，与 `arkrtos_context.S` 的 `LA_FP_SAVE/RESTORE` 同一套选槽算式，直接复用可避免两份算式漂移；定义在 `arkrtos_port_paging_thread_frame` 之后，需在调用点前加 `#if (ARKRTOS_USE_LASX == 1)` 保护的静态前向声明（只加声明，不改定义）。
- **为什么不改 `LA_FP_RESTORE` / 帧布局 / `child_sp` 对齐要求**：
  - 改 `LA_FP_RESTORE` 或调 `LA_FP_SAVE` 选槽算式会波及所有保存/恢复点（eentry、次核入口、立即切换、resume 任务、信号帧），波及面最大；把 `child_sp` 要求抬到 32 字节对齐会改对用户态 clone(2) 的契约（现有夹具与 musl/glibc 的线程栈只需 16 字节对齐），且不能解决父帧相位可变问题。
  - 只在 thread 帧落地点按目标基址相位组装 staging 缓冲，一次写对；`LA_FP_RESTORE` 读到的就正好是子线程应继承的 32×32 字节块，前缀与空隙也符合 `LA_FP_RESTORE` 的布局（非槽位空隙字 130..131 或尾部字 258..259 清 0，不是残留垃圾）。
- **调用点与契约核对（只读）**：`kernelsrc/include/arkrtos_hal.h` 的 `arkrtos_port_paging_thread_frame` 声明/桩宏；`kernelsrc/src/arkrtos_elf.c` 的 `arkrtos_elf_thread`（先 `bind_task` 再 `p_child->stack_ptr = frame_va`，不会重造本帧）；`tools/lsx_gate.py` 的 `lasx-frame` 检查（帧长 2080 / 槽偏移算式保存与恢复各 1 次，本批不动）；`tools/fork_gate.py` 的 thread 档 `[fork]` 310 条（本批不改夹具，门禁计数不变）。
- **未在本批范围**：`clone_frame`、`ushell_start*`、`stack_init` 不改不验（已确认无继承相位风险）；`LA_FP_SAVE/RESTORE` 的相位选槽算式不动；真机不验；`api-doc` 既有 stale（用户 WIP `arkrtos_port.c` 注释）与 T110 慢 tick `[rseq]` 项仍属独立既有项，本批不判。

### 1.2 诚实边界

1. **只改 LA64 port 的一个函数**：`kernelsrc/port/loongarch/la64/arkrtos_port.c` 的 `arkrtos_port_paging_thread_frame`（`ARKRTOS_USE_LASX == 1` 分支复制段 + 该文件内对 `la_lasx_slot_word` 的前向声明），以及本判据文档、`docs/README.md`/`docs/README.en.md`、`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md`（blob 法，diff 保持 `3 3`）、`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。不改 `arkrtos_context.S`、`la_lasx_slot_word` 定义、`export/import`、`clone_frame`、`ushell_start*`、`stack_init`、`LA_FR_SIZE`/`LA_FR_WORDS`、夹具、`example/qemu_loongarch64/Makefile`、任何门禁脚本与覆盖率基线。
2. **不声称覆盖真机**：只声称 QEMU LoongArch64 虚拟板（`-machine virt -m 128M -smp 2`，L2）实测通过，不声称真机上 xvld/xvst 的 32 字节对齐语义与 `dbar/ibar`。
3. **不声称信号路径以外其它整帧拷贝点全修**：只覆盖 `CLONE_THREAD` 初始帧这一处；`clone_frame`/`ushell_start*`/`stack_init` 只给出「已核过、不改」的复核结论，不另测。
4. **不碰用户 WIP**：16 个 WIP M 文件与 214 个未跟踪 WIP 原样，`tools/smp_sym_gate.py` 保持 `1 1`，`docs/欠账盘点.md` 走 blob 法保持 `3 3`，主工作区 `git status --porcelain` 保持 230 行。
5. **不自行跑全量门禁与覆盖率**：不自行跑全量 `ci_gate` / 13 档覆盖率并集（须用户明确确认）；只跑局部验证（干净副本 symtk 构建、临时夹具 QEMU fast tick 复跑与控制组、`tools/fork_gate.py` 与 `tools/lsx_gate.py` 局部门禁、文档编码/换行/索引检查）。
6. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文（README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制 LF、`docs/Linux二进制100%兼容-口径与路线图.md` CRLF；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`；`ci_gate.check_encoding_eol()` 与 `check_doc_index()` 通过。
7. **不改冻结判据数值**：T113 及其他既有文档的 §2 原文不动；本批只按 §4 回填写读数。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **实现落点（正向）**：`kernelsrc/port/loongarch/la64/arkrtos_port.c` 的 `arkrtos_port_paging_thread_frame` 在 `ARKRTOS_USE_LASX == 1` 时：`s_thr_frame` 字 0..129 从 `src` 线性抄；字 130..259 先清 0；再把 `src[slot_src .. slot_src+127]` 128 字搬到 `s_thr_frame[slot_dst .. slot_dst+127]`，`slot_src = la_lasx_slot_word(p_exc_ctx)`、`slot_dst = la_lasx_slot_word((const void *)va)`（`va = child_sp - LA_FR_SIZE`，两者 ∈ {130, 132}）；随后 `LA_FR_A0` 清零、`LA_FR_SP = child_sp`、`child_tls != 0` 时 `LA_FR_TP = child_tls` 三条覆写照旧；`ARKRTOS_USE_LASX == 1` 为假的 `#else` 分支仍是原 `for(i = 0u; i < LA_FR_WORDS; i++) s_thr_frame[i] = src[i];` 线性循环（非 LASX 档在预处理器层面与改动前逐指令等价）；`la_lasx_slot_word` 定义不变、仅前置 `#if (ARKRTOS_USE_LASX == 1)` 保护的静态前向声明；不改 `LA_FP_SAVE/RESTORE`/`export/import`/`clone_frame`/`ushell_start*`/`stack_init`/`LA_FR_SIZE`/`LA_FR_WORDS`/夹具/Makefile。
2. **QEMU 夹具验证（正向 + 反假绿控制组，数值冻结）**：
   - 夹具只在临时干净副本里改（不提交、不进主工作区）：`example/qemu_loongarch64/elf/linux_fork.c` 副本在 `CLONE_THREAD` 段加一段 `-mlasx` 内联汇编 `$xr0` 继承测试（临时 Makefile 副本给 `linux_fork.elf` 额外加 `-mlasx -DLX_FORK_LASX=1`）：32 字节对齐图案缓冲；父线程在 clone 系统调用紧前用 `xvld $xr0` 装图案；同一 asm 块里 `syscall 0` 之后按 `$a0` 分流——父分支 `xvst $xr0` 存下自己恢复后的值，子分支立即 `xvst $xr0` 存下子线程继承到的值再跳进线程体；线程栈为 32 字节对齐的 16 KiB 静态缓冲；用同一线程体跑两次：`child_sp` mod 32 = 0（栈顶）与 mod 32 = 16（栈顶 − 16）；两次都以 `CLONE_THREAD | CLONE_VM` 等既有旗标起线程、按 `CHILD_CLEARTID` 归队后逐字节比对 32 字节。新夹具恰好多出 4 条 `[fork]` 读数：`lasx xr0 parent intact (sp mod32=0) -> 1 ok`、`lasx xr0 inherited (sp mod32=0) -> 1 ok`、`lasx xr0 parent intact (sp mod32=16) -> 1 ok`、`lasx xr0 inherited (sp mod32=16) -> 1 ok`。
   - 干净副本（冻结提交 `git archive` 源码 + 仅本批 port 文件）+ 独立 `BUILD` 重建 symtk 档（19 个开关同 T113）→ 构建 `rc=0`、改动文件 0 Warning、日志可查到 4 条新文案。
   - **fast tick（无外加负载）连续 6 次**：每次若到达线程 LASX 段（日志出现 4 条新读数），4 条必须全部 `-> 1 ok`；6 次中至少 4 次到达；任一次出现 4 条中任一条 `-> 0 FAIL` 即判修复不成立；未到达/超时（既有独立故障）如实记录原因与日志尾，不补跑挑绿。逐次记录 `[fork]` 总结、`[rseq]`、tick 率。
   - **反假绿控制组（负对照）**：同一干净副本、同一份临时夹具，只把 port 文件换回冻结提交原版（HEAD blob）重建到另一独立 `BUILD`，fast tick 跑至到达线程 LASX 段（首跑未到达时最多补跑 2 次）：首份到达日志必须至少有 1 条 `inherited` 为 `-> 0 FAIL (want 1)`，且 `parent intact` 两条仍 `-> 1 ok`；若控制组 `inherited` 两条都 `ok`，则本夹具未实际打中相位翻转，修复结论不成立、如实回填。
3. **局部门禁（正向）**：干净副本（原夹具、本批 port 文件）上 `tools/fork_gate.py` 通过（十档 QEMU，thread 档 `[fork]` 310 条不变）；`tools/lsx_gate.py` 通过（8 项，含默认/LSX=0/LASX=0 三档构建）；构建日志对改动文件 0 Warning（GCC 0 Warning 要求；如构建输出存在既有其它文件告警，如实记录）。
4. **反假绿**：
   - 不删/改夹具 check、不放宽 `==`、不改夹具文案、不改判据文档 §2 数值；
   - 不改 `arkrtos_context.S` 的保存/恢复算式、不改 `LA_FR_SIZE`/`LA_FR_WORDS`/`frame_reserve` 来绕开相位问题；
   - 不重跑挑绿：6 次 fast + 控制组逐次记录（含任意 FAIL/超时/未到达）；
   - 临时夹具改动、探针脚本、日志不写进主工作区或提交；提交后核对主工作区 `git status --porcelain` 保持 230；
   - 不改 `tools/smp_sym_gate.py`（用户 WIP）、不改 `tools/coverage_gate.py` / `tools/coverage_baseline.json`、不 `--update`、不跑全量 `ci_gate` 冒充证据；不碰用户 WIP 与未跟踪 WIP。
5. **文档一致性**：本判据 §4 回填；`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md`（blob 法）、`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）、`docs/README.md`/`docs/README.en.md` 索引同步；`check_encoding_eol()`、`check_doc_index()` 通过。
6. **提交流程**：冻结提交只含 T114 判据文档 + 两个 README 索引；实现提交含 port 改动与 §4 回填（欠账盘点经 blob 法入 index，工作树 WIP 保留）；均逐文件 `git add`，不 `git add .`，不碰用户 WIP，只推 `origin master`；主工作区 `git status --porcelain` 保持 230 行。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：`kernelsrc/port/loongarch/la64/arkrtos_port.c` 的 `arkrtos_port_paging_thread_frame` LASX 槽位相位归一化 + `la_lasx_slot_word` 前向声明（非 LASX 档保持原线性拷贝）。
- 局部验证读数（临时干净副本，不提交）：symtk 重建日志、临时夹具 fast tick 6 次逐次 4 条新读数 / `[fork]` / `[rseq]` / tick 率、控制组（原版 port.c）`inherited` 至少 1 条 FAIL 的日志、`tools/fork_gate.py` 与 `tools/lsx_gate.py` 结论。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（待读数回填）

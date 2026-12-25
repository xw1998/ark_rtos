# T120：wait4/waitid 阻塞重放时 a0 被返回值覆盖修复 + SMP R5.7 收尾（选型与判据，起批前冻结）

日期：2026-12-26　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

用户指令「1234 全做掉」里的第 4 项：上一批（T119）只提交了自己的 hunk，工作区里还留着
一批 **SMP 对称调度 R5.7** 的未提交改动；本轮把它收尾（验证、清文档本机路径、提交推送），
并在验证 R5.7 的过程中查到一处**与 R5.7 无关、HEAD 既有的真缺陷**：`lx_wait4()` /
`lx_waitid()` 的阻塞重放路径返回 0，`lx_finish()` 把这个 0 写进 trap 帧的 `a0`
（第一参数 pid），重放时 `wait4(0)` 读成 `pid == 0`，而 T115/T116 给 `pid == 0` 赋予
「按调用者生效进程组匹配」语义 → 阻塞的 wait4/waitid 恒回 `-ECHILD`。本批把两处
`return 0` 改成 `return LX_RET_RETRY`（与全仓其余阻塞重放路径同一约定），并同步把
宿主测试里 7 处断言「阻塞 wait4 回 0」改成 `ck_pending`（语义变了，断言跟着改成
「这次调用不写 a0、留给重放」）。

## 1. 选型

### 1.1 逐条事实（只读复核，2026-12-26）

- **R5.7 工作区改动的范围**（15 个 ` M` 文件）：`kernelsrc/include/arkrtos_elf.h`（新增
  `ARKRTOS_ELF_ERR_WINDOW (-11)`）、`kernelsrc/include/arkrtos_task.h`（对称档每核调度锁
  嵌套计数 `arkrtos_sched_lock_nest_cpu[ARKRTOS_CPU_NUM]` 与宏）、`kernelsrc/src/arkrtos_task.c`
  （每核锁计数定义 + `arkrtos_task_kill_internal` 清锁重试环，宿主档保持旧行为）、
  `kernelsrc/src/arkrtos_log.c`（`g_console_pin_cpu[]` 每核）、`kernelsrc/src/arkrtos_elf.c`
  （`elf_copy_to_window`/`elf_zero_window`/`elf_stack_build` 包
  `ARKRTOS_ENTER_CRITICAL/EXIT`，activate 失败返回 `ARKRTOS_ELF_ERR_WINDOW` 且一字节不写）、
  `kernelsrc/port/loongarch/la64/arkrtos_port.c`（R5.7 四条修法中的切换判据分档：
  `DEMAND == 1 && ASID != 1` 时才用缓存短路，其余每次让 `activate()` 读回首尾两对自证）、
  夹具 `example/qemu_loongarch64/{elf/linux_fork.c,elf_demo.c,mod_demo.c}`（计时读数补打实测值、
  tamper 写补 100×100 ms 退让重试）、`tools/{realbin_probe.py,realbin_run.py,smp_sym_gate.py,ushell_iso_gate.py}`
  （路径与 docstring 同步）、`docs/SMP对称调度与TLB-shootdown-设计裁定.md`/`.en.md`（R5.7 节）。
- **R5.7 的裁定已写在设计裁定页**：根因 = App 窗口是每核状态，ELF 装载器在
  `activate(space)` 与 `memcpy` 落笔之间被节拍抢占会把镜像写进别人的帧；四条修法 +
  按需档保留缓存短路的收窄 + 夹具两处缺陷（`ARK_E_BUSY` 重试、计时读数打实测值）均已
  成文。本批只做收尾（冻结/提交/推送），不改 R5.7 的判据与设计。
- **T120 的症状**（symtk 档、`-smp 2`、`tools/smp_sym_gate.py`）：`[fork]` 段所有**阻塞
  wait4** 失败：`blocking wait4 returned child pid -> -10 FAIL (want 20)`、
  `child exit code 7 -> 0 FAIL`、`[fork] FAIL: 18~22 checks failed`；之后卡在
  `[ushell_iso] waiting for callbacks` 空转到 tick 预算耗尽（64009 > 60000）。
- **T120 的根因**：`lx_finish()` 对普通返回值会把 rc 写进 trap 帧的 `LA_FR_A0`；`a0` 正是
  本次调用的第一个参数（pid）。阻塞路径 `return 0` 把 pid 冲成 0；重放后 `lx_wait4` 读到
  `pid == 0`，T115/T116 把它解释成「按调用者生效进程组匹配」——`lx_proc_eff_pgid` 给
  无槽进程回 `pid`，父的生效组号 = 父 pid(10)、子 = 子 pid(20)，不等 → `-ECHILD`（-10）。
  非阻塞 wait4 与「子先退出再 reap」的路径不经过重放，所以正常。
- **对照取证**：用 `git archive HEAD` 的**干净源码副本**（不含任何 WIP）按同一组 19 个
  `SYMTK_DEFS` 构建并跑 90 s，**同样 18 checks failed（同样的 -10/255 签名）** → 属 HEAD
  既有缺陷、不是 WIP 引入；因此不需要对 15 个 WIP 文件做二分。
- **修法**：`lx_wait4()` 与 `lx_waitid()` 的阻塞尾部 `return 0;` → `return LX_RET_RETRY;`
  （`(int32)0x7FFFFE00`；`lx_finish` 见到它直接 return：不写 a0、不投信号）。全仓其余
  阻塞重放路径（socket / pselect6 / nanosleep 等）已用同一约定；futex 族 8 处仍是
  `return 0`，见边界③。
- **为什么改宿主断言**：`kernelsrc/tests/test_linux_abi_host.c` 原有 7 处
  `ck_ret(c, 0, "... wait4 阻塞 ...")` 断言的是**旧语义**（阻塞返回 0 并被写进 a0）。
  语义修对之后这次调用是「挂起、不写 a0」，断言改为 `ck_pending`（同文件里 socket /
  pselect6 / nanosleep 的挂起用例早就是这个写法）。不是删断言、不是放宽：条数不变。

### 1.2 诚实边界

1. **改动范围**：`kernelsrc/src/arkrtos_linux_abi.c`（`lx_wait4`/`lx_waitid` 两处返回值 +
   T120 注释）、`kernelsrc/tests/test_linux_abi_host.c`（7 处断言 `ck_ret`→`ck_pending`）、
   R5.7 的 15 个 WIP 文件（原样收尾，不新增设计改动）、文档（本判据、README 索引 zh/en、
   已知限制 zh/en、路线图 1 行、欠账盘点 blob 法）。不改 `tools/coverage_gate.py`、
   `tools/coverage_baseline.json`、不 `--update`、不改档位集合。
2. **不改冻结判据数值**：T105–T119 及其他既有文档 §2 原文不动；本批只按 §4 回填读数。
3. **同类未修（如实登记）**：`grep arkrtos_port_svc_restart` 后 `return 0` 的阻塞尾部还有 8 处，
   全部在 futex 族（2026-12-26 实测：`lx_futex_wait_requeue_pi` 2 处、`lx_futex_pi` 2 处、
   `lx_futex` 2 处、`lx_futex_waitv` 2 处；首轮登记误写为 nanosleep / clock_nanosleep / ppoll 类，
   已更正），同样会被 `lx_finish` 写进 a0（首参数 uaddr）。本批**未修**，登记为已知限制与欠账
   （四族函数都已有「按登记槽认重放」的兜底，是否构成可见症状未逐一实测）。
4. **只 QEMU，不声称真机**；QEMU 是 L2 证据。
5. **用户 WIP 保护**：未跟踪 214 项历史残留不入提交、不删除；`docs/欠账盘点.md` 走 blob 法；
   逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`。
6. **全量门禁**：本批是「1234 全做掉」的第 4 项，只跑局部检查（宿主相关档、告警门禁、
   `tools/smp_sym_gate.py`）；全量 `ci_gate` / 覆盖率并集按用户许可在四项全部做完后统一跑
   （本批不跑）。
7. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文
   （README en 行同步）；不用 ASCII 示意图；`docs/Linux二进制100%兼容-口径与路线图.md` 保持 CRLF。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **阻塞 wait4/waitid 重放（正向）**：`tools/smp_sym_gate.py`（QEMU LA64、`-smp 2`、symtk 完整档）
   两 profile 全过、打印 `SMP-SYM-GATE OK`、`EXIT=0`；串口含 `[fork] PASS`、`[lxkill] group exit
   victims=1 waited=1 skipped=0`、`[xc]` 三条；零 `FAIL` / `FATAL` / refill 计数为 0。
2. **反假绿**：用 `git archive HEAD` 的干净副本（不应用本批 `return LX_RET_RETRY`）按同一组
   `SYMTK_DEFS` 构建、跑同一夹具，必须复现 `[fork] FAIL: 18~22 checks failed` 与
   `blocking wait4 ... -> -10 FAIL` 签名（已实测，见 §4.2）；修复后同一夹具不得再出现该签名。
3. **宿主不回归（局部）**：`task`/`taskdeadline`/`log`/`log-noring`/`log-off`/`elf`/`elfup0`/
   `elfoff`/`smp` 9 档 0 failed；`linuxabi*` 13 档（含 `linuxabifork`、ARM 两档）0 failed，
   其中 `linuxabifork` 17201 checks、7 处 wait4/waitid 阻塞断言以 `ck_pending` 通过。
4. **告警**：`tools/warn_gate.py` 打印 `WARN-GATE OK`（322 个宿主可编 TU、十二条告警选项零告警）。
5. **文档一致性**：§4 回填；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；
   `docs/Linux二进制100%兼容-口径与路线图.md`（CRLF，1 行）；`docs/README.md`/`docs/README.en.md`
   索引；`check_encoding_eol()`、`check_doc_index()` 通过。
6. **提交流程**：冻结提交只含本判据 + 两个 README 索引 + R5.7 设计裁定 zh/en；
   实现提交只含实现文件（`arkrtos_linux_abi.c`、`test_linux_abi_host.c` + 15 个 WIP 文件）；
   回填提交含 §4 与其余文档；逐文件 `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：`lx_wait4`/`lx_waitid` 阻塞尾部回 `LX_RET_RETRY`；宿主测试 7 处断言改 `ck_pending`；
  R5.7 的 15 个 WIP 文件收尾提交。
- 局部验证读数（临时探针，不提交）：symtk 门禁两 profile、HEAD 干净基线对照、宿主 22 档、
  告警门禁。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；
  `docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现改动

1. **`kernelsrc/src/arkrtos_linux_abi.c`（2 处 + 注释，CRLF 文件）**
   - `lx_wait4()` 阻塞尾部：`return 0;` → `return LX_RET_RETRY;`，注释写明「lx_finish 对普通
     返回值会写 a0（第一参数 pid），写 0 后重放读到 pid==0，而 T115/T116 给 pid==0 赋予按
     生效进程组匹配语义 → 恒回 -ECHILD」。
   - `lx_waitid()` 阻塞尾部：`return 0;` → `return LX_RET_RETRY;`，同一条约定。
2. **`kernelsrc/tests/test_linux_abi_host.c`（7 处断言）**
   - T77 两处 `tracer wait4 阻塞`、`tracer 在 wait4 阻塞`、`任务 2 在 wait4 里阻塞`，
     T98 P1 `tracer wait4 阻塞`，T99 W6 `存活 tracee 阻塞 wait4 睡一觉`，T117
     `waitid(P_PID,2) 活子阻塞`：`ck_ret(c, 0, ...)` → `ck_pending(c, ...)`（挂起、不写 a0），
     条数不变，不删不放宽。
3. **R5.7 收尾（15 个 WIP 文件原样提交，内容已核对）**
   - `arkrtos_port.c`：工作树曾含一处 T114 假回退（删掉了 LASX 槽位块），已用「HEAD 版 +
     只打 R5.7 两个 hunk」重建；现在 `git diff --stat` = 44 insertions / 15 deletions、3 个
     hunk（docstring、`s_pg_app_space = space;`、`la_switch_prepare` 判据分档）；
     `grep -c la_lasx_slot_word` = 6（T114 块在位）。
   - `docs/欠账盘点.md` 工作树是旧数据回退（T118/T119 读数行被换回 T103 旧行），已
     `git checkout --` 恢复 HEAD；本批走 blob 法回填，不带工作树状态。
   - 文档里的本机路径已清洗为「实测（探针日志，不入库）」。

### 4.2 读数

- **symtk 门禁（QEMU LA64、`-smp 2`、19 个 `SYMTK_DEFS`）**：
  - 修复前（WIP 工作树）：`[fork] FAIL: 18~22 checks failed`，卡在 `[ushell_iso]` 空转到
    tick 64009 > 60000。
  - HEAD 干净基线对照（`git archive HEAD` 副本、同组 defs、同夹具）：**同样 18 checks failed、
    同样的 `-10`/`255` 签名** → 缺陷在 HEAD，非 WIP 引入。
  - 修复后：`SMP-SYM-GATE OK`，两 profile 全过；profile1 tick=2031，profile2 end tick=4030；
    `[lxkill] group exit victims=1 waited=1 skipped=0`；`EXIT=0`。
- **宿主 22 档（`run_host.py`，gcc mingw32、`-O0 -Wall -Wextra`）**：
  - `task` 557 checks、`taskdeadline` 609、`log` 86、`log-noring` 73、`log-off` 22、
    `elf` 226、`elfup0` 218、`elfoff` 0 failed、`smp` 66 —— 9 档全 `OK`。
  - `linuxabi` 14558、`linuxabifork` 17201、`linuxabi64` 14788、`linuxabioff` 0 failed、
    `linuxabifutex` 15755、`linuxabifilemap` 15016、`linuxabiselect` 18170、
    `linuxabisocket` 23982、`linuxabi64sock` 23499、`linuxabisched` 14681、
    `linuxabiarm` 14681、`linuxabiarmfilemap` 15139、`linuxabisigio` 14783 —— 13 档 0 failed。
  - 首次跑 `linuxabifork` 时 7 处旧断言按预期报 `ret not written`（正是本批语义变更），
    改 `ck_pending` 后重跑 `LINUX-ABI HOST OK 17201 checks, 0 failed`。
- **告警门禁**：`tools/warn_gate.py` → `WARN-GATE OK (322 个宿主可编 TU … 零告警)`，`EXIT=0`。
- **未修（边界③）**：8 处 `arkrtos_port_svc_restart` 后 `return 0`（futex 族：
  `lx_futex_wait_requeue_pi` / `lx_futex_pi` / `lx_futex` / `lx_futex_waitv` 各 2 处）未修，
  已登记已知限制与欠账（归因更正：首轮误记为 nanosleep / clock_nanosleep / ppoll 类）。

### 4.3 提交、工作区与未达成项

- 三段提交：冻结 `d696e10`（本判据 + README zh/en 索引 + SMP 裁定 §R5.7 zh/en）→ 实现 `8048269`（`arkrtos_linux_abi.c`、`test_linux_abi_host.c` + R5.7 的 15 个 WIP 文件）→ 回填（本次：§4.3、已知限制 zh/en、路线图 1 行、欠账盘点 blob 法）。只推 `origin master`。
- 工作区：实现提交后 `git status --porcelain` 只剩 214 项历史未跟踪残留（不入提交、不删除），`grep -c "^ M"` = 0；`docs/欠账盘点.md` 走 blob 法（提交不带 pathspec），工作树同步为新 blob 的 CRLF 版。
- **未达成项（如实登记）**：
  1. 8 处 `arkrtos_port_svc_restart` 后仍 `return 0`（futex 族：`lx_futex_wait_requeue_pi` 2 处、`lx_futex_pi` 2 处、`lx_futex` 2 处、`lx_futex_waitv` 2 处；首轮登记误写为 nanosleep / clock_nanosleep / ppoll 类，2026-12-26 实测更正）未修，同样会被 `lx_finish` 写进 a0（首参数 uaddr），是否构成可见症状未逐一实测（已登记已知限制与欠账）。
  2. 全量 `ci_gate` 与 `tools/coverage_gate.py` 13 档覆盖率并集**未跑**（待用户明确确认）；覆盖率读数沿用 T118：13 档并集 24252/24647 = 98.3974%、未覆盖 395 行。
  3. 只 QEMU L2 证据，不声称真机。

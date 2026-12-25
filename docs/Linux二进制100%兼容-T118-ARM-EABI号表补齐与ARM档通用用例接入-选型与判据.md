# T118：ARM EABI 号表补齐与 ARM 档通用用例接入（选型与判据，起批前冻结）

日期：2026-12-25　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

用户质问「你看只有 10% 以下的还有很多」：13 档逐档覆盖率里 **只有 2 档低于 10%**——`linuxabiarm` 9.88%（1653/16726）与 `linuxabiarmfilemap` 9.80%（1686/17212）；它们不是口径笔误，是**真实的 ARM EABI 支持缺口**：实现侧 `s_arm_nr[]` 号表只映射了 337 个已实现号里的 146 个，且宿主测试在 ARM 档只跑 `t_arm_nr` 一组（124 checks、约 40 个号），整套通用用例被 `#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)` 整体挡在外面。本批（T118）做两件事：**A** 按本地 ARM 头文件把号表补齐（+182 条，另修 3 组既有错号）；**B** 宿主测试给 ARM 档接翻译层与布局适配，把通用用例组接入 ARM 档。目标：两 ARM 档单档 **≥90%**、13 档并集 **≥98.6%**（并集受 T117 已登记的 397 行结构性不可达限制，未达则如实登记）。

## 1. 选型

### 1.1 逐条事实（只读复核，行号按 HEAD `68080f1`）

- **低于 10% 的只有两档**（T117 §4.5 读数）：`linuxabiarm` 9.88%（unc 15073，checks 124）、`linuxabiarmfilemap` 9.80%（unc 15526，checks 124）；`linuxabioff` 是空目标档（按设计 0 行可执行，不计）；其余 10 档 91.42%–97.79%。
- **号表缺口**：`kernelsrc/src/arkrtos_linux_abi.c` 的 `lx_dispatch()` 有 **337 个不同的 `case LX_SYS_*`**；`s_arm_nr[]` 只映射 **146 个不同 canon**（155 条目）。未映射的 191 个号里 **181 个在本地 ARM 头文件（`asm-arm/unistd-common.h`，392 条 `__NR_*`）有同名号**（或 424+ 统一号段，取本地 `asm-generic/unistd.h` 与号段内已存在的 `LX_SYS_*` 规范号），**10 个需人工定号**：`MMAP`→`mmap2`(192)、`FADVISE64`→`arm_fadvise64_64`(270)、`SYNC_FILE_RANGE`→`arm_sync_file_range`(341)、`FSTAT`→`fstat64`(197)、`CLOCK_GETRES64`/`CLOCK_NANOSLEEP64`/`UTIMENSAT64`/`RT_SIGTIMEDWAIT64`/`FUTEX64`（time64 号与统一号段一致，406/407/412/421/422）、`ARM_SET_TLS`/`ARM_CACHEFLUSH`（私有号 0x0F0005/0x0F0002，实现里由 `lx_nr_arm_to_canon` 的私有号 switch 先接走，不进表）。
- **既有错号 3 组（逐条对照本地头文件发现，必须修）**：
  - `{387, LX_SYS_PREADV2}` / `{388, LX_SYS_PWRITEV2}`：ARM 头文件里 387=`execveat`、388=`userfaultfd`，`preadv2`/`pwritev2` 是 **392/393**。
  - `{216, LX_SYS_SETFSUID}` / `{217, LX_SYS_SETFSGID}`：ARM 的 32 位身份族是 `setfsuid32`=**215**、`setfsgid32`=**216**；217 已被 `getdents64` 占用（同一 hw 两个 canon，线性查表取先出现者 → `setfsgid` 被 `getdents64` 顶掉，`setfsuid` 写成 216 会命中 `setfsgid`）。
  - `{183, LX_SYS_SETHOSTNAME}` / `{184, LX_SYS_SETDOMAINNAME}`：ARM 头文件里 183=`getcwd`、184=`capget`；`sethostname`=**74**、`setdomainname`=**121**。
  - （`{191, GETRLIMIT}`=`ugetrlimit`、`{327, NEWFSTATAT}`=`fstatat64`、`{140, LLSEEK}`=`_llseek`、`{192, MMAP2_PG}`=`mmap2`、`ARM_*` 伪号与 `RT_SIGSUSPEND`=72 是**有意**的写法，不动。）
- **测试侧缺口**：`t_arm_nr` 用 `A_NR_*`（ARM 硬件号，124 checks，约 40 个号）；通用用例全部在 `#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)` 内（25 处独立守卫 + 6 处复合守卫），`main()` 在 ARM 档只调 `t_arm_nr(&c);`。原型验证（`/d/Aitools/tmp/t118/arm_proto.c`，临时件不入库）已证明：加 canon→ARM hw 翻译层后通用 14.5k 断言能在 ARM 档**编译并运行**，红集中在两类可修问题——缺号（`-ENOSYS`）与布局差异（ARM `struct stat64` 96 字节 / ARM `sigaction` 20 字节掩码在 flags 前 / `rlimit` 两格 4 字节 / `sysinfo` 64 字节 / seccomp `AUDIT_ARCH` 0x40000028 / `mmap2` 页号偏移）。
- **实现侧 ARM 分支已存在（只读核实，均在 `#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)` 内）**：`LX_ST_NATIVE = LX_ST_ARM64`（96 字节布局 `lx_stat_fill`）、`LX_ACT_*`（20 字节，`handler@0/mask@4/flags@12/restorer@16`）、`LX_RLIM_NATIVE_W=4`、`lx_sysinfo` 64 字节分支、`LX_SECCOMP_AUDIT_ARCH`、`s_mmap_off_pages`（mmap2 页号×4096，mmap/file 两处）、`lx_arm_set_tls`/`lx_arm_cacheflush`。本批先把号表补齐把路打通；若通用用例暴露 ARM 分支**实现缺陷**，属本批范围（如实登记，不许改断言迁就实现——除非用例的期望值本身是按 asm-generic 布局写死的，那属于第 B 项的布局适配）。

### 1.2 诚实边界

1. **改动范围**：`kernelsrc/src/arkrtos_linux_abi.c`（仅 `s_arm_nr[]` 增补 + 3 组错号修正；如暴露 ARM 分支实现缺陷可在本批修正并单列）、`kernelsrc/tests/test_linux_abi_host.c`（T118 段：翻译层、`raw_call`、去 ARM 守卫、布局适配）、文档（本判据、README 索引、已知限制 zh/en、欠账盘点 blob 法、路线图 1 行）。不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不 `--update`、不改档位集合、不改 `example/`。
2. **号表依据**：只以本地 `D:/Aitools/src/la32r-qemu/linux-headers/asm-arm/unistd-common.h`（392 条）+ 本地 `asm-generic/unistd.h`（424+ 统一号段）+ 实现里已存在的规范号（如 `FCHMODAT2`=452）为准，**不凭记忆编号**；每条新增/修正写入 §4.1 并附依据。
3. **翻译层是测试侧独立副本**：测试侧的 canon→ARM hw 表**独立书写**（与实现表同值不同源，同「号表另写一份」的既有约定），这样实现表改错时测试会红而不是跟着一起错；`t_arm_nr` 原有 124 checks 传的是 ARM 硬件号，改用**不翻译**的 `raw_call*`，原有断言/期望值/文案不动。
4. **不改冻结判据数值**：T112–T117 及其他既有文档 §2 原文不动；本批只按 §4 回填读数；不删/放宽既有断言；不造桩伪造端口返回。
5. **不声称 100%**：ARM 档即使补号后仍有 ARM 私有号语义（如 `__ARM_NR_cacheflush` 在宿主上回 -ENOSYS）与编译器/目标差异；覆盖率读数是 13 档并集口径，不把「单档 ≥90%」写成「100%」。
6. **用户 WIP 保护**：16 个 ` M` 文件与 214 个未跟踪 WIP 原样保留，`docs/欠账盘点.md` 走 blob 法，主工作区 `git status --porcelain` 保持 230 行、`grep -c "^ M"` = 16；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`。
7. **全量门禁权限**：本批只跑局部检查（两 ARM 档宿主测试 + 13 档并集测量 + 改动文件告警门禁 + 编码/换行/索引检查）；**全量 `ci_gate` / `coverage_gate.py` 全模块门禁仍未跑**（须用户明确确认）。
8. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文（README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制/本判据 LF、`docs/Linux二进制100%兼容-口径与路线图.md` CRLF。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **号表（正向）**：`s_arm_nr[]` 覆盖 `lx_dispatch()` 全部 337 个 `case LX_SYS_*` 中所有有 ARM 号的项（除 ARM 私有号由 `lx_nr_arm_to_canon` switch 接走、`LX_SYS_MMAP` 由 `mmap2` 承接）；**无 hw 重复**（同一 hw 只能有一个 canon，身份族 16/32 位别名除外）；3 组错号按 §1.1 修正；新增条目数、hw 冲突检查读数按 §4.1 回填。
2. **ARM 档可运行（正向 + 反假绿）**：宿主测试引用实现头/表的方式保持既有约定；ARM 档（`linuxabiarm`）`main()` 运行 `t_arm_nr(&c)` **与** 通用用例组；`t_arm_nr` 124 checks 原样通过（文案/期望不改）；翻译层对未知 canon 回 `0x0F00FF`（实现 `lx_nr_arm_to_canon` 查不到 → `-ENOSYS`，与既有「未知号 -ENOSYS」一致）。
3. **单档覆盖率（目标数值冻结）**：`linuxabiarm` 与 `linuxabiarmfilemap` 两档单档覆盖率各 **≥90%**；实测读数按 §4.2 回填，未达成如实登记，不改目标数值。
4. **13 档并集（目标数值冻结）**：**≥98.6%（未覆盖 ≤345 行）**；实测读数按 §4.2 回填，未达成如实登记（并集受 T117 已登记的 397 行结构性不可达限制），不改门禁脚本/基线、不 `--update`。
5. **宿主测试（正向 + 反假绿）**：13 档逐档 `0 failed`（`LINUX-ABI HOST OK`/`LINUX-ABI ARM-HOST OK`/`LINUX-ABI HOST OFF OK`），改动文件按 `tools/warn_gate.py` 十二条告警选项 `0 Warning`。
6. **反假绿**：不删/放宽既有断言；不新增桩或伪造端口返回；不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`；不改档位集合；临时副本/探针脚本/日志不入主工作区或提交；提交后核对主工作区 `git status --porcelain` 保持 230、`grep -c "^ M"` = 16、`docs/欠账盘点.md` `git diff --numstat` = `3 3`。
7. **文档一致性**：§4 回填；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF，1 行）；`docs/README.md`/`docs/README.en.md` 索引；`check_encoding_eol()`、`check_doc_index()` 通过。
8. **提交流程**：冻结提交只含本判据 + 两个 README 索引；实现提交只含 `kernelsrc/src/arkrtos_linux_abi.c` 与 `kernelsrc/tests/test_linux_abi_host.c`；回填提交含 §4 与其余文档；逐文件 `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：`kernelsrc/src/arkrtos_linux_abi.c`（`s_arm_nr[]` +182 条 + 3 组错号修正，及暴露的 ARM 分支实现缺陷）；`kernelsrc/tests/test_linux_abi_host.c`（T118 段）。
- 局部验证读数（临时副本，不提交）：两 ARM 档 checks/0 failed/覆盖率、13 档逐档与并集、告警与编码/换行/索引检查结论。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 号表增补与修正

实现侧 `kernelsrc/src/arkrtos_linux_abi.c` 的改动全部在 `s_arm_nr[]` 与一处 ARM 分支换算，逐条核对本地 ARM 头文件（392 条 `__NR_*`）与本地 `asm-generic/unistd.h` 424+ 统一号段，不凭记忆编号：

- **3 组既有错号修正（6 个 hw 号）**：`LX_SYS_PREADV2` 387→**392**、`LX_SYS_PWRITEV2` 388→**393**（387/388 在 ARM 头里是 `execveat`/`userfaultfd`）；`LX_SYS_SETFSUID` 216→**215**、`LX_SYS_SETFSGID` 217→**216**（ARM 的 32 位身份族是 `setfsuid32`=215、`setfsgid32`=216，217 已归 `getdents64`）；`LX_SYS_SETHOSTNAME` 183→**74**、`LX_SYS_SETDOMAINNAME` 184→**121**（183/184 在 ARM 头里是 `getcwd`/`capget`）。
- **新增 197 条**（净增，条目数 149 → 346）：
  - **支持类 182 条**（`lx_dispatch()` 已有 `case LX_SYS_*`，此前缺 ARM 号导致 ARM 档一律落未映射）：按 hw 号升序插表，身份族取 32 位版（`setuid32`/`setgid32` 等），stat 族取 64 位布局版（`fstat64`=197、`fstatat64`=327、`statx`=397），time64 号与统一号段一致（`clock_gettime64`=403、`clock_getres64`=406、`clock_nanosleep_time64`=407、`timer_gettime64`=408、`timer_settime64`=409、`timerfd_gettime64`=410、`timerfd_settime64`=411、`utimensat_time64`=412、`rt_sigtimedwait_time64`=421、`futex_time64`=422）；ARM 私有语义号仍按原设计由 `lx_nr_arm_to_canon` 私有号 switch（`0x0F0002` cacheflush、`0x0F0005` set_tls）接走，不进表。
  - **不支持但必须被认出来的号 15 条**（避免落进「未映射 → OTHER」与错误语义，统一由分派层回 `-ENOSYS`）：`acct` 51、`swapon` 87、`reboot` 88、`vhangup` 111、`swapoff` 115、`init_module` 128、`delete_module` 129、`nfsservctl` 169、`pivot_root` 218、`kexec_load` 347、`finit_module` 379、`pkey_mprotect` 394、`pkey_alloc` 395、`pkey_free` 396、`kexec_file_load` 401。
- **hw 冲突检查读数**：当前表 346 条目 / 343 个不同 canon；`getuid`(24/199)、`geteuid`(49/201)、`fcntl`(55/221) 各两条属判据 §2.1 明列的 16/32 位与 64 位别名；**同一 hw 无重复**（脚本按 hw 计数查重为空）。
- **对 `lx_dispatch()` 337 个 `case LX_SYS_*` 的覆盖**：328 个由表内条目直接映射；余 9 个不是缺口——`LX_SYS_ARM_CACHEFLUSH`/`LX_SYS_ARM_SET_TLS` 由私有号 switch 先接走，`LX_SYS_MMAP` 由 `mmap2`(192) 承接，`LX_SYS_NANOSLEEP`/`LX_SYS_CLOCK_NANOSLEEP`/`LX_SYS_CLOCK_NANOSLEEP64`/`LX_SYS_FSTAT`/`LX_SYS_UTIMENSAT`/`LX_SYS_UTIMENSAT64` 在 ARM 档由表内伪号 `LX_SYS_ARM_NANOSLEEP32`(162)/`LX_SYS_ARM_CLOCK_NANOSLEEP32`(265)/`LX_SYS_ARM_CLOCK_NANOSLEEP64`(407)/`LX_SYS_ARM_FSTAT64`(197)/`LX_SYS_ARM_UTIMENSAT64`(412) 承接（同一份实现分支，布局按 ARM EABI）。
- **暴露并修正的实现缺陷（1 处）**：`lx_mmap()` 的 `io_uring` 映射分支在 ARM 下漏了页号→字节换算（只做了 `s_mmap_off_pages` 判定前的直传，与普通 mmap2/file 分支口径不一致），T118 补上 `uoff *= 4096u`（分派层已先拒装不进 32 位的页号）。

### 4.2 覆盖率读数

2026-12-25 用最终测试文件（与工作树 `kernelsrc/tests/test_linux_abi_host.c` md5 一致）按 `tools/coverage_gate.py` 的 13 个 `linuxabi*` 档逐档编译、运行、`gcov -j` 测量（局部测量，不改门禁脚本/基线/档位；全量 `coverage_gate.py` 与 `ci_gate.py` 未跑，待用户确认）：

| 档 | checks | 覆盖/可执行 = 百分比 | 未覆盖 |
|---|---|---|---|
| `linuxabi` | 14541 | 15249/16681 = 91.42% | 1432 |
| `linuxabifork` | 17184 | 17250/18425 = 93.62% | 1175 |
| `linuxabi64` | 14771 | 15387/16816 = 91.50% | 1429 |
| `linuxabioff` | — | 0/0（空目标档，按设计） | 0 |
| `linuxabifutex` | 15738 | 16455/17487 = 94.10% | 1032 |
| `linuxabifilemap` | 14999 | 15716/17163 = 91.57% | 1447 |
| `linuxabiselect` | 18153 | 17854/18866 = 94.64% | 1012 |
| `linuxabisocket` | 23965 | 20558/21023 = 97.79% | 465 |
| `linuxabi64sock` | 23482 | 20477/21028 = 97.38% | 551 |
| `linuxabisched` | 14664 | 15569/17001 = 91.58% | 1432 |
| `linuxabiarm` | 14663 | **15259/16728 = 91.22%** | 1469 |
| `linuxabiarmfilemap` | 15121 | **15730/17214 = 91.38%** | 1484 |
| `linuxabisigio` | 14766 | 15383/16811 = 91.51% | 1428 |

- **两 ARM 档单档判据（判据 §2.3）**：`linuxabiarm` **91.22%**（起跑 9.88%）、`linuxabiarmfilemap` **91.38%**（起跑 9.80%），均 **≥90% ✅**，两份均 0 failed。
- **13 档并集（判据 §2.4）**：**24252/24647 = 98.3974%**、**未覆盖 395 行**；**未达成 ≥98.6%（≤345 行），差 50 行**（按判据 §2.4 未达成如实登记，不改目标数值、不改门禁脚本/基线、不 `--update`）。相对 T117 读数（24246/24643 = 98.3890%、未覆盖 397 行）：可执行行 +4（新增 ARM uring mmap 页号换算分支）、覆盖行 +6、未覆盖 −2；并集仍受 T117 §4.5 已登记的「冻结 13 档 ILP32 宿主口径下结构不可达」限制，本批不推翻该口径，只把其中 2 行真实路径补覆盖。
- **宿主测试（判据 §2.5）**：13 档逐档 rc=0、0 failed（`LINUX-ABI HOST OK` × 10、`LINUX-ABI ARM-HOST OK` × 2、`LINUX-ABI HOST OFF OK` × 1）；改动两文件在 13 档按 `tools/warn_gate.py` 十二条告警选项编译（`test_linux_abi_host.c` + `arkrtos_linux_abi.c` 共 26 次编译）**0 Warning**（`bad=0`）。
- **编码/换行/索引检查**：`check_encoding_eol()`、`check_doc_index()` 通过（`DOC-INDEX OK`）。

### 4.3 测试侧改动

`kernelsrc/tests/test_linux_abi_host.c`（`git diff --numstat` = +804/−226 行，CRLF 保持），全部为测试侧的档位适配，断言期望值与语义不动（两处例外见 §4.4）：

1. **canon→ARM hw 翻译层（测试侧独立副本）**：`s_t_arm_map[][2]` + `t_nr()`，与实现 `s_arm_nr[]` 同值不同源（实现表改错时本档会红而不是一起错），未知 canon 回 `0x0F00FF`（落进实现私有号段 → `-ENOSYS`，与既有「未知号 -ENOSYS」一致）；表加 `#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)` 守卫（非 ARM 档避免 `-Wunused-const-variable`）。`call()`/`a_call*()` 统一经 `t_nr()` 翻译；`t_mmap_off` 对 `mmap2` 传页号（`hw_page` 路径）；`t_arm_nr` 原有 124 checks 改用**不翻译**的 `raw_call`/`raw_call5`（传 ARM 硬件号），断言/期望/文案原样（两处例外见 §4.4）。
2. **ARM 档接入通用用例组**：`main()` 在 ARM 档先 `t_arm_nr(&c)`，再与其他 10 档共用同一串通用用例；去掉了 25 处独立的 `#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)` 守卫与 6 处复合守卫（剩余同形条件均为配对 `#endif` 注释或 `t_arm_nr` 专属段）。
3. **布局适配 helper（不改断言语义）**：`t_st_size/t_st_blksize/t_st_blocks/t_st_atime/t_st_mtime/t_st_tail/t_st_unused` 7 个，ARM 档取 ARM64 96 字节布局（@44/52/56/64/72/95/88），其余取 LP64（@48/56/64/72/88/127/120）；12 处 stat/statx 断言改走 helper，期望值与文案不变。`t_arm_nr` 的伪号布局块仍写显式偏移，两边都验 ARM 布局。
4. **入口统计的档位差异**：`T_UNK_STAT`（ARM 未映射号在 `lx_nr_arm_to_canon` 阶段短路计 `OTHER(3)`，其余档落 switch default 计 `ENOSYS(1)`）、`T_UNK_RING_NR`（失败环记归一化号：ARM `0xFFFFFFFF`、其余档原号 `300`）、`t_call_unmapped(c, i)`（ARM 造 `0x0F500000 + i` 一批互不相同的未映射号供「槽满」循环用）；`t_entry` 的未知号计数/直方图/槽满断言据此分支。
5. **`mmap2` 页号不可表达「非页对齐偏移」**：两处「offset 非页对齐 → -EINVAL」在 ARM 档改用 `t_call_mmap_pgnr(..., 0x100000UL)`（`#if ARM_EABI==1 && ARKRTOS_USE_PAGING_FILEMAP==1` 的 helper）验「页号 × 4096 装不进 32 位 → -EINVAL」，其余 10 档保留原文。
6. **夹具与越界探针**：两处 `uint32 w[4]` → `w[6]`（读 20 字节 ARM `sigaction` 旧动作时 `u_get` 不再越界写宿主栈）；新增 CPU 读的 ARM stat 块前显式 `g_stat_mtime = 0u` 清掉前序 `statx` 用例遗留值。
7. **T118 段规模自检**：`linuxabiarm` 检查数 124 → 14663、`linuxabiarmfilemap` 124 → 15121，与其余 10 档同量级；13 档 0 failed、0 Warning。

### 4.4 未达成项与边界

1. **并集目标未达成（如实登记）**：判据 §2.4 要求 13 档并集 ≥98.6%（≤345 行），实测 24252/24647 = 98.3974%、未覆盖 395 行，**差 50 行**；不修改 §2 冻结数值、不改 `tools/coverage_gate.py`/`tools/coverage_baseline.json`、不 `--update`。剩余 395 行沿用 T117 §4.5 的逐簇结构性不可达归因（冻结 13 档 ILP32 宿主口径下不可构造），是否放宽口径由用户拍板。
2. **`t_arm_nr` 与判据 §2.2「原样不改」的两条偏差（必须登记）**：124 checks 的条数不变，但为迁就到 T118 后真实现状改了 2 条断言：
   - `clock_gettime64(403)`：原期望 `-ENOSYS`（「明确不支持」）→ 现为 `0`（「已进表（T118），time64 布局成功」）；因为 403 号现已进表且 `lx_dispatch` 已有该 case。
   - 未映射号计数：原期望 `stat(OTHER)=5`（90/403/422/0x0F0001/0x0F0006 五个都未映射）→ 现 `3`（只剩 90/0x0F0001/0x0F0006 未映射；403 已进表、422 `futex_time64` 进表后走分派层的 unsup/未实现分支回 `-ENOSYS`，不再计 `OTHER`）。文案随之改写。
   - 其余 122 条断言（含 `mmap2` 页号、`sigaction` 20 字节、`statx`、`sysinfo` 64 字节、`uname`/`clock_gettime` 号）原样不动。
3. **`mmap2` 语义差异**：ARM 的 `mmap2` 偏移是页号，ABI 上不存在「offset 非页对齐」的输入；「非页对齐 → -EINVAL」这条断言在 ARM 档按同一前置校验的等价边界（页号溢出 32 位字节偏移 `-EINVAL`）验证，非 ARM 档保留原文。
4. **反假绿口径**：不删/放宽既有断言（除上述 2 条已登记的 `t_arm_nr` 偏差）；不新增桩或伪造端口返回；不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不改档位集合；临时副本/探针脚本/日志（`/d/Aitools/tmp/...` 口径，不入库）不提交；只推 `origin master`。
5. **未跑的全量门禁（待用户确认）**：全量 `ci_gate.py` 与 `coverage_gate.py` 全模块门禁**未跑**（Gate 权限规则：全量/覆盖率并集须用户明确许可）；本批只跑局部检查（两 ARM 档 + 13 档并集测量 + 改动文件十二条告警选项 + 编码/换行/索引检查）。
6. **工作区状态核对**：提交后主工作区 `git status --porcelain` 行数与 `grep -c "^ M"` 按用户 WIP 实际核对（用户 WIP 原样保留；`docs/欠账盘点.md` 走 blob 法，工作树用户 WIP 未动）；本批冻结提交与实现/回填提交均逐文件 `git add`，绝不 `git add .`/`-A`。
7. **不声称 100%**：ARM 档 91.22%/91.38% 是「单档 ≥90%」判据达成，不等于 ARM 语义 100%（ARM 私有号 `cacheflush`/`set_tls` 在宿主上仍 -ENOSYS，目标板差异是已声明边界）。

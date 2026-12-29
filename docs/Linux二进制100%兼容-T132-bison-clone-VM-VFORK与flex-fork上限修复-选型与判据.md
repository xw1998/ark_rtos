# T132：bison clone（CLONE_VM|CLONE_VFORK）与 flex fork 上限修复（选型与判据，起批前冻结）

日期：2026-12-28　　起批前冻结，读数出来不改本文判据数值。

## 0. 一句话

用户指令「继续，把 bison 的 clone CLONE_VFORK/CLONE_VM 和 flex 的 fork 上限这两个缺口修掉」。
T131 在 QEMU LA64 动态档实跑暴露 Boot A 两条未达成：`bison -o` 的 m4 子进程起不来
（glibc `posix_spawn` 走 `clone3(435)` 回 `-22`、回退 `clone(220)` flags `0x4111`
（`CLONE_VM|CLONE_VFORK|SIGCHLD`）回 `-22`），以及 `flex -o` 连续两次 fork 时第二次
`clone(220)` 回 `-11`（`-EAGAIN`，`ARKRTOS_PAGING_APPS_MAX=2` 只容父 + 1 子）。
本批把这两处内核缺口补上（`clone`/`clone3` 接受成对的 `CLONE_VM|CLONE_VFORK` 形态并在
子栈顶造帧；`qemu_loongarch64` 板级并发空间上限 2→3），重编动态档镜像重跑 T131 的
flex/bison 两条 `-o` 命令；其余程序、样本与判据不动。

## 1. 选型（缺口事实与根因）

### 1.1 逐条事实（只读复核，2026-12-28）

- **T131 原始读数**（T131 判据 §4.4）：`flex -o` exit 1、`fork failed`，
  `clone(220) ret -11 arg 01200011 00000000 00000000`（`CLONE_CHILD_SETTID|CLONE_CHILD_CLEARTID|SIGCHLD`，
  `child_stack=0`）；`bison -o` exit 1、`m4 subprocess failed: Invalid argument`，
  `clone3(435) ret -22`，随后 `clone(220) ret -22 arg 00004111`（`CLONE_VM(0x100)|CLONE_VFORK(0x4000)|SIGCHLD(17)`，
  `child_stack` 非 0）。
- **flex 根因（本轮只读探针，沿用 T131 动态档镜像、未改实现）**：flex 连续 fork 两次。
  第一次 fork 实际成功（新任务 18、落到空空间 1、`elf_info` 已复制）；父进程随即第二次
  fork 时父（空间 0）与第一个子（空间 1）都占着，`arkrtos_elf_fork()` 挑不到第三个空间，
  返回 `ARKRTOS_ELF_ERR_BUSY` → `lx_fork_errno()` → `-EAGAIN`。不是单次 fork 失败。
  探针帧池读数：基线 `used=224`，`time`+`xxd` fork 后 `used=1452`，flex 工作态约
  976 帧/空间；3 空间约 3152 帧 < 4096 帧池，4 空间约 4128 帧 > 4096，故并发上限取 3。
- **flex 子进程还要 exec m4**：flex 通过 `execvp` 起 m4（环境变量 `M4` 优先，否则默认
  `/usr/bin/m4`）；T131 判据命令没设 `M4`，即使 fork 成功子进程也会 exec 不到 m4。
  T132 判据命令补 `M4=/mnt/ram/m4`。
- **内核现状（代码）**：`lx_clone_core()` 只认 `0xFF | LX_CLONE_FORK_OK`，`CLONE_VM` /
  `CLONE_VFORK` 一律 `-EINVAL` 且要求 `child_stack == 0`；`lx_clone3()` 非线程形态要求
  `stack == 0 && stack_size == 0`；`ARKRTOS_PAGING_APPS_MAX`（板级）为 2、
  `elf_space_capacity() == 2`。
- **可复用件**：`arkrtos_port_paging_thread_frame()`（现包在 `ARKRTOS_USE_LINUX_THREAD==1`
  内，但只依赖 FORK 档）已实现「父 trap 帧为模板、子帧落 `child_stack - 帧长`、A0 = 0、
  其余寄存器继承父、帧所在对已驻留则直接用不另分配」；`arkrtos_elf_fork()` 已有「挑空
  空间 / 释放 / 整份克隆 / 登记任务 / 写台账 / 读数组」；`arkrtos_elf_thread()` 已有
  「只给栈顶、栈底与栈长记 0、bind_task 之后设 stack_ptr」的 TCB 写法。
- **不改**：不改本判据 §2 数值；不删/放宽既有断言；不改发行版二进制；不改板级默认
  窗口（4 MB）与 `genboard.py` 默认；不改门禁脚本、覆盖率脚本与基线、档位集合；不新增
  入库脚本（局部探针/夹具/日志不入库、不提交）；只 QEMU LA64 L2 证据，不声称真机、
  不声称 100%。

### 1.2 诚实边界

1. **vfork 语义边界**：本内核的 `CLONE_VM|CLONE_VFORK` 按「fork 复制地址空间 + 子初始帧
   落在 `child_stack`（`child_stack==0` 时沿用父帧副本）、A0 = 0、其余寄存器继承父」实现；
   **不实现**真正的「exec 前父子共享同一份地址空间写」与「父进程挂起直到子 exec/exit」。
   glibc `posix_spawn` 的 error pipe 让父在子 exec/exit 前阻塞在 `read` 上，该形态在实测
   路径可行；依赖共享写的调用方不在本批支持面。`CLONE_SETTLS` 等其它位仍 `-EINVAL`；
   只给 `CLONE_VM` 或只给 `CLONE_VFORK` 仍 `-EINVAL`（必须成对出现）。
2. **clone3 非线程 VM|VFORK 的 stack 字段**：`stack!=0` 且 `stack_size!=0` → 子栈顶
   `stack + stack_size`（不回绕、16 字节对齐）；`stack!=0` 且 `stack_size==0` → 视
   `stack` 为子栈顶；`stack==0` 且 `stack_size!=0` → `-EINVAL`；两者都 0 → 视同
   `child_stack==0`。非 VM/VFORK 的非线程形态保持原样（`stack`/`stack_size` 必须 0）。
3. **并发空间上限**：`ARKRTOS_PAGING_APPS_MAX` 2→3（父 + 两个子，正好覆盖 flex 两次 fork
   的重叠窗口）；不取 4（帧池放不下）。只改 `config/qemu_loongarch64_defconfig`，用
   `tools/kconfig/genboard.py --board qemu_loongarch64` 重新生成
   `board/qemu_loongarch64/arkrtos_board_config.h`（默认 4 MB 窗口下 ASID 编译断言
   3 × 2 way = 6 ≤ 6 仍成立）。
4. **改动范围**：`kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/src/arkrtos_elf.c`、
   `kernelsrc/include/arkrtos_elf.h`、`kernelsrc/include/arkrtos_hal.h`、
   `kernelsrc/port/loongarch/la64/arkrtos_port.c`、`kernelsrc/include/arkrtos_features.h`
   （注释）、`config/qemu_loongarch64_defconfig`、
   `board/qemu_loongarch64/arkrtos_board_config.h`、`kernelsrc/tests/test_linux_abi_host.c`；
   同步文档：本判据、`docs/README.md`/`docs/README.en.md`、`docs/已知限制.md`/`.en.md`、
   `docs/Linux二进制100%兼容-口径与路线图.md` 1 行、
   `docs/Linux可执行文件兼容-系统调用ABI.md`/`.en.md`（并发进程描述）、
   `docs/MMU进程模型与ELF装载*.md`（如有「本板 APPS_MAX 2」描述）、
   `docs/欠账盘点.md`（blob 法）。
5. **改动与流程纪律**：不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不
   `--update`、不改档位集合；不新建分支；逐文件 `git add`；只推 `origin master`；全量
   `ci_gate` / `coverage_gate.py` 须用户明确许可，本批只跑局部检查。
6. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文
   （README en 行同步）；不用 ASCII 示意图。

## 1.3 勘误（实现与实测后登记；不改 §2 判据数值）

1. **并发空间上限 2→4 而非 3**：flex `-o` 路径上连续 fork 3 次（父 + 3 个 filter 子 = 4 个并发空间，
   探针实测 `pmap elf` 期间 `spaces=4 last=2`），`ARKRTOS_PAGING_APPS_MAX` 实际取 **4**
   （不是 §1.2/§2.1 写的 3），生成头为 `4u`，`pmap space` 输出 `spaces=4`。
2. **4 个空间需开 COW 共享页帧**：§2.1 原写 COW 保持默认关；实测无 COW 的整块复制会让 4 个空间
   超出 4096 帧池，构建时加 `-DARKRTOS_USE_PAGING_COW=1`。并在 fork/exec 挑新空间前回收
   没有活任务绑定的死亡空间帧（`elf_release_dead_spaces()`），避免上一轮子进程退出后留占帧池。
3. **APPS_MAX=4 不与 ASID 档并用**：4 × 2 way = 8 > 6（way 6/7 留给两条 UART 页），
   ASID 档（默认关）打开时既有编译断言直接 `#error` 拒绝。
4. **bison pkgdata 实际 26 个文件**：`m4sugar` 2 个 + `skeletons` 24 个（不是 §2.2 写的 5 个）；
   Boot A 实际上传 31 项、共 5 008 780 B。
5. **flex `-o` 超出 shell `exec` 的 30 s 等待窗口**：串口打出
   `still running after 30000 ms, prompt is back`，随后用 `wait 10 0` 取回
   `task 10 exited (exit code 0)`；判据要求的退出码 0 仍成立。
6. **execve 原地换镜像的活内核栈页延迟清零**：vfork 子任务的 trap 帧与内核 C 栈落在
   `child_stack` 上（可执行区内），`elf_reset_space()` 当场清零会把正在跑的内核栈抹成 0；
   改为跳过当前内核栈活区、其余页延迟到最外层 trap 出口再清
   （`arkrtos_port_paging_exec_clear()` / `arkrtos_port_paging_exec_keep()`，由
   `s_in_trap == 1` 的最外层 trap 守卫）。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **构建与几何自证**：动态档镜像按 T131 同一组构建参数重编（`WIN_VA=0x120000000`、
   `ARKRTOS_QEMU_APP_SIZE=12 MB`、`ARKRTOS_USE_DYNLOAD=1`、`ARKRTOS_LINUX_ABI_SYSSTAT=1`、
   `ARKRTOS_USE_PAGING_FILEMAP=1`、`ARKRTOS_USE_PAGING_DEMAND=1`、
   `ARKRTOS_USE_LINUX_SCHED=1`、`ARKRTOS_USE_LWIP=1`、`ARKRTOS_USE_LINUX_SOCKET=1`、
   `ARKRTOS_USE_LINUX_FORK=1`、`ARKRTOS_USE_LINUX_FUTEX=1`、
   `ARKRTOS_USE_LINUX_SELECT=1`、`ARKRTOS_USE_USHELL_ISO=0`、
   `ARKRTOS_ELF_INTERP_ROOT` 指卷根、`ARKRTOS_ELF_INTERP_BASE = 窗口基址 + 0x00280000`、
   `ARKRTOS_ELF_INTERP_SIZE = 0x80000`；`ARKRTOS_USE_LINUX_THREAD`、COW、SWAP、
   APP_QUOTA 保持默认关）：0 Warning、`EXIT=0`；
   `tools/kconfig/genboard.py --board qemu_loongarch64 --check` 输出 `is up to date`，
   生成头 `ARKRTOS_PAGING_APPS_MAX` 为 `3u`；同参数短 boot 串口含
   `[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`、`[FS] format rc=0`、
   `[FS] vfs_init rc=0`，`pmap space` 输出 `spaces=3`。
2. **Boot A 上传与几何**：上传 `flex`、`bison`、`m4`、`ld-linux-loongarch-lp64d.so.1`
   （到 `/lib64/`）、`libc.so.6`、`libm.so.6`、`simple.l`、`calc.y`、`bpkg/`（5 个数据
   文件：`m4sugar/m4sugar.m4`、`m4sugar/foreach.m4`、`skeletons/yacc.c`、
   `skeletons/c.m4`、`skeletons/c-like.m4`）；`ls /mnt/ram` 含 `flex`、`bison`、`m4`、
   `simple.l`、`calc.y`、`bpkg`、`libc.so.6`、`libm.so.6`、`lib64`，`ls /mnt/ram/lib64`
   含 `ld-linux-loongarch-lp64d.so.1`；全部 `PUT-END` 完成。
3. **Boot A 正向命令（4 条，每条须退出码 0、`[lxstat] enosys=0`、`efault=0`）**：
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/flex --version` → 输出含 `flex 2.6.4`；
   - `exec LD_LIBRARY_PATH=/mnt/ram M4=/mnt/ram/m4 /mnt/ram/flex -o /mnt/ram/lex.c
     /mnt/ram/simple.l` → 退出码 0，随后 `ls /mnt/ram` 含 `lex.c`；
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bison --version` → 输出含
     `bison (GNU Bison) 3.8.2`；
   - `exec LD_LIBRARY_PATH=/mnt/ram BISON_PKGDATADIR=/mnt/ram/bpkg M4=/mnt/ram/m4
     /mnt/ram/bison -o /mnt/ram/calc.c /mnt/ram/calc.y` → 退出码 0，随后 `ls /mnt/ram`
     含 `calc.c`。
   - 诊断（非门禁，读数回填 §4）：两条 `-o` 前后 `pmap space` / `pmap frame` /
     `pmap elf` 与 `lxstat`。
4. **反假绿（2 条）**：去掉 `LD_LIBRARY_PATH` 的 `exec /mnt/ram/flex -o /mnt/ram/lex2.c
   /mnt/ram/simple.l` 与 `exec /mnt/ram/bison -o /mnt/ram/calc2.c /mnt/ram/calc.y` 必须
   `exit code 127`，不得静默成功、不得挂死。
5. **宿主断言（条数只增不减）**：`test_linux_abi_host.c` 三档 `linuxabi` / `linuxabifork` /
   `linuxabifutex` 均 `0 failed`；新增断言至少覆盖：
   - `clone(SIGCHLD|CLONE_VM|CLONE_VFORK = 0x4111, child_stack 非 0 且 16 对齐)` 走新装载
     入口、回子任务号；
   - `child_stack` 未 16 对齐 → `-EINVAL`；
   - `child_stack == 0` 的 VM|VFORK 形态回子任务号（走原 fork 入口）；
   - 仅 `CLONE_VM` 或仅 `CLONE_VFORK` 仍 `-EINVAL`（保留既有断言）；
   - clone3 非线程 VM|VFORK：`stack!=0, stack_size!=0` → 子栈顶 `stack + stack_size`；
     `stack!=0, stack_size==0` → 子栈顶 `stack`；`stack==0, stack_size!=0` → `-EINVAL`；
   - 新装载入口的失败映射沿用 `lx_fork_errno()`。
6. **局部检查**：改动/新增 TU 过 `tools/warn_gate.py` 并输出 `WARN-GATE OK`（0 Warning）；
   `tools/kconfig/genboard.py --board qemu_loongarch64 --check` 通过；
   `tools/stack_guard_gate.py` PASS；`ci_gate.check_encoding_eol()` 与
   `ci_gate.check_doc_index()` 通过；全量 `ci_gate` / `coverage_gate.py` 未跑（须许可）。
7. **提交流程**：冻结提交只含本判据 + 两个 README 索引；实现提交只含实现/测试/配置重新
   生成；回填提交含 §4 + 已知限制 zh/en + 路线图 1 行 + 欠账盘点（blob 法）；逐文件
   `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：`clone`/`clone3` 的 `CLONE_VM|CLONE_VFORK` 形态、`arkrtos_elf_fork_stack` 与
  `arkrtos_port_paging_thread_frame` 开放到 FORK 档、`ARKRTOS_PAGING_APPS_MAX` 2→3
  （genboard 重新生成）、宿主断言。
- 局部验证读数（临时探针，不提交）：动态档镜像构建、Boot A QEMU 读数、反假绿、宿主测试
  与告警门禁、编码/换行/索引检查。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/Linux二进制100%兼容-口径与路线图.md`
  1 行；`docs/Linux可执行文件兼容-系统调用ABI.md`/`.en.md` 等同步；`docs/欠账盘点.md`
  （blob 法）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

（读数后回填）

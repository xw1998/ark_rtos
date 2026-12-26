# T123：扩卷与发行版动态程序第三批（bash / tar / lua5.4 / sqlite3）（选型与判据，起批前冻结）

日期：2026-12-26　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

用户指令「扩卷到能同时放下 bash/tar/lua5.4/sqlite3，然后开 T123 把这批也跑起来」。
T122 把第二批 6 个 Debian 官方 loong64 动态程序跑通，但因 QEMU LA64 板的 littlefs 卷只有
4 MB，`bash`（1.6 MB）、`tar`（540 KB）、`lua5.4`（331 KB）、`sqlite3`（2.38 MB）连同各自
依赖库（合计约 9.2 MiB）放不下，留待后续批次。本批（T123）先按授权**扩卷**：把板级
littlefs 卷从 4 MB 扩到 **12 MB**、内核 RAM 从 8 MB 扩到 **16 MB**（并同步端口低端 PS=22
恒等映射与动态档装载窗口几何），使 4 个程序 + 全部 DT_NEEDED 闭包 + 预置文件能在**单次
启动（Boot A）**内同时放进卷；随后把 4 个程序（Debian 官方 loong64 包原件，不重编译、
不改字节）真跑起来，逐程序核对输出、退出码与 `[lxstat] enosys=0`；实跑暴露的系统调用
缺口按既有流程修复并补宿主断言。

## 1. 选型

### 1.1 逐条事实（只读复核，2026-12-26）

- **上一批读数（T122）**：4 个 boot（A/B/C/D）在 4 MB 卷上把 `sed`/`gzip`/`mawk`/`diff`/
  `grep`/`ls` 跑通，输出与退出码全符合判据，`[lxstat] enosys=0 efault=0`、`handled` 31–69；
  反假绿 5 条均 127。T122 §1.1 如实登记：`bash`/`lua5.4`/`tar`/`sqlite3` 因卷容量留后续批次
  （需扩卷）。
- **本批样本（全部 Debian 官方 loong64 包，原件 sha256 见下表）**：
  - `bash_5.3-4+b2_loong64.deb` 的 `bash`（1 608 840 B）；
  - `tar_1.35+dfsg-7_loong64.deb` 的 `tar`（539 784 B）；
  - `lua5.4_5.4.9-2_loong64.deb` 的 `lua5.4`（330 728 B）；
  - `sqlite3_3.55.0-1_loong64.deb` 的 `sqlite3`（2 381 424 B）；
  - 依赖库（同批 Debian 官方 loong64 包）：`ld-linux-loongarch-lp64d.so.1`（201 280 B）、
    `libc.so.6`（1 853 352 B）、`libm.so.6`（788 344 B）沿用 T119 同一份
    `libc6_2.43-9_loong64.deb`；`libtinfo.so.6`（265 360 B，`libtinfo6_6.6+20260608-2`）、
    `libreadline.so.8`（420 272 B，`libreadline8t64_8.3-5`）、`libz.so.1`（133 408 B，
    `zlib1g_1.3.dfsg+really1.3.2-4`）、`libacl.so.1`（67 296 B，`libacl1_2.4.0-2`）、
    `libselinux.so.1`（264 264 B，`libselinux1_3.12-1`）、`libpcre2-8.so.0`（788 960 B，
    `libpcre2-8-0_10.49-1`）。
- **DT_NEEDED 闭包（逐文件解析）**：
  - `bash`：`libtinfo.so.6` + `libc.so.6`（+ `ld-linux-loongarch-lp64d.so.1`，下同）；
  - `tar`：`libacl.so.1` + `libselinux.so.1` + `libc.so.6`（`libselinux` 再需
    `libpcre2-8.so.0`）；
  - `lua5.4`：`libreadline.so.8` + `libm.so.6` + `libc.so.6`（`libreadline` 再需
    `libtinfo.so.6`）；
  - `sqlite3`：`libm.so.6` + `libz.so.1` + `libreadline.so.8` + `libc.so.6`；
  - `libacl`/`libz`/`libm`/`libpcre2-8`/`libtinfo` 只依赖 `libc.so.6`。
- **样本原件 sha256（冻结；实现时不得换文件）**：

| 文件 | 大小 | sha256 |
|---|---|---|
| `ld-linux-loongarch-lp64d.so.1` | 201 280 | `e8ce26a0eaecb95a05a402193654b0d0252857bc223e050bb2809682bc602b66` |
| `libc.so.6` | 1 853 352 | `69ee41612864715f5049b95b023c4432099d58ce9592f8082da1bbc3ca79e759` |
| `libm.so.6` | 788 344 | `62b896e0f0149d12cdb0513cb6aff93c204ad71f40d772da81f0786380742571` |
| `bash` | 1 608 840 | `50879be134389f370f4e9ade8108a8c7d4b2076bd4a7392f23c09fd06b3cff2e` |
| `tar` | 539 784 | `fdf3db80f7a501b92ed7dbc29cd9a36d0c22ff694ec723c99e8aafcb7490d341` |
| `lua5.4` | 330 728 | `ccc24f7ed02c85fd767bd15430884255c5ce846035587cf337aa088ac728c35d` |
| `sqlite3` | 2 381 424 | `4e3b2509603e5efaee3d7a7cfd4a3f35dcf584815e23ab307ffd19ff248957f7` |
| `libtinfo.so.6` | 265 360 | `5e048fa5b62ecc66624da856880f16d253887b86f63c16cbba63cecbdd2569bb` |
| `libreadline.so.8` | 420 272 | `bdf3febbb6e36c9d530d92cb82934fb1c08653270dae9a7be2cb07325a62f5aa` |
| `libz.so.1` | 133 408 | `1a623de7a0b86365fb5eef5b53945f643512b300c7afb8d680d9690f6e65e1b5` |
| `libacl.so.1` | 67 296 | `7e611edd0838ea927f817c74bc732f3eed8a1341b6f391d51620640b76403af7` |
| `libselinux.so.1` | 264 264 | `898ca3f949353ae65232dda9c9f6df97d1fb0e996f60c31d4be23dc9f480fb77` |
| `libpcre2-8.so.0` | 788 960 | `9ccedd73c1df5f8edead9782830ef1bd7b1c3557ede65fc0efe09f8694434b91` |

  合计 **9 643 312 B**；签名副本各 +32 B，13 个共 **9 643 728 B ≈ 9.20 MiB**。
- **扩卷几何（本批板级改动，按用户授权）**：
  - **卷**：`board/qemu_loongarch64/drvblk.h` 的 `ARKRTOS_QEMU_BLK_SIZE` 4 MB →
    **12 MB（12 582 912 B）**。依据：样本 + 签名 9.20 MiB，卷上预置约 0.25 MB
    （`hello.txt` 与十来个 `.arkvm` blob），littlefs 自身开销后留约 2 MB 余量；14 MB 方案
    在 16 MB RAM 下只剩约 0.87 MB 栈/运行余量，不取。
  - **RAM**：`config/qemu_loongarch64_defconfig` 与
    `config/kconfig/board/Kconfig.qemu_loongarch64` 的 `CHIP_RAM_SIZE` 8 388 608 →
    **16 777 216**（16 MB，2 的幂）；`board/qemu_loongarch64/arkrtos_board_config.h`
    由 `tools/kconfig/genboard.py --board qemu_loongarch64` 重生成，`genboard.py` 内嵌的
    板级说明文字同步（RAM 16 MB、20 MB 以上是空地、T123 扩卷说明），并跑 `--check`。
    T122 构建实测 `__bss_start 0x403000`、`__bss_end 0x9211f0`（其中卷占 4 MB，非卷 bss
    约 1.12 MB）；12 MB 卷 + 16 MB RAM 下 bss 末约 `0x11221f0`，`__ram_end = 0x1400000`
    （20 MB），余量约 2.87 MB（`link.ld.in` 的 ASSERT 兜底）。
  - **端口低端映射**：`kernelsrc/port/loongarch/la64/arkrtos_port.c` 现有两条 PS=22
    内核恒等映射覆盖 `0x00000000~0x00ffffff`（16 MB）；RAM 扩到 16 MB 后内核物理段到
    `0x01400000`（20 MB），需在 `#if ((CHIP_RAM_BASE + CHIP_RAM_SIZE) > 0x01000000u)`
    条件下加第三条：`la_tlb_fill(0x01000000u, 22u, LA_MTLB_INDEX + 15u,
    LA_PTE_KERNEL(0x01000000u), LA_PTE_KERNEL(0x01400000u))`（MTLB 槽位 +15 空闲；
    +0/+1 内核、+2 App 非页级、+3..+10 动态 alias、+11/+14 帧池、+12/+13 按需档 MMIO 页、
    +20..+28 PCIe）；`SMP && PRIV` 快照表条数上限 8，用量由 5 条变 7 条（默认 defconfig
    `ARKRTOS_USE_SMP=n`，该快照不编译，但仍按实改数）；相关注释同步。`s_pg_spans[]`
    第一项（动态 alias 避让跨度）同步扩到 `CHIP_RAM_BASE + CHIP_RAM_SIZE`。
  - **动态档装载窗口（不改默认几何，只在构建参数覆盖）**：`sqlite3` 主程序最高段端
    `0x255c60`（2.34 MB），`ld.so` 最高段端 `0x41268`（261 KB）。T122 的 8 MB 窗口
    （`APP_SIZE=0x800000`、默认 INTERP 1 MB）下主程序只剩 1 MB 且库/堆区仅 4.625 MB，
    对 `sqlite3` 的库闭包（`libc` 1.80 MB + `libm` 0.75 MB + `libreadline` 0.40 MB +
    `libtinfo` 0.25 MB + `libz` 0.13 MB ≈ 3.35 MB）偏紧。本批动态档构建参数定案：
    `WIN_VA=0x120000000`、`-DARKRTOS_QEMU_APP_SIZE=0xC00000u`（12 MB 窗口，6 个 STLB
    way；`ARKRTOS_USE_PAGING_ASID=0` 下合法，按需档每 set 最多驻留 6 条窗口对 ≤ 8）、
    `-DARKRTOS_ELF_INTERP_BASE=(ARKRTOS_ELF_WINDOW_BASE + 0x00280000u)`（2.5 MB，大于
    `sqlite3` 的 2.34 MB）、`-DARKRTOS_ELF_INTERP_SIZE=0x80000u`（512 KB，大于 `ld.so`
    的 261 KB）→ 库/堆区 `[win_base+0x300000, win_base+0xBC0000)` = 8.75 MB。板级头对
    这三个宏都是 `#ifndef` guard，可由 `EXTRA_CFLAGS -D` 覆盖；**板级默认值（4 MB 窗口、
    1 MB INTERP）不改**，既有构建与 `genboard.py` 默认 alias 不动。
  - **帧池不扩**：16 MB（4096 帧）在按需档按 8 KB 对按需分配，`sqlite3` 进程常驻
    约 5.4 MB + 父 shell 很小，池足够；且端口对帧数有 `#error` 上限 4096。
- **夹具文件（宿主生成，放进卷根）**：复用 T122 的 `lines.txt`（20 B，`banana` /
  `apple` / `cherry`）、`lines2.txt`（20 B）、`awk1.awk`（17 B）、`hello.txt.gz`（37 B）；
  新增 `t.sh`（`echo bash-ok` / `echo $((6*7))` / `for i in 1 2 3; do echo item$i; done`）、
  `t7.sh`（`exit 7`）、`t.lua`（`print("lua-ok", 6*7)`）。`hello.txt` 是卷上预置文件
  （17 B），不改。
- **为什么这些程序能暴露新缺口**：`bash` 走信号/进程组/终端探测（`isatty`/`tcgetattr`、
  `getpgrp`/`setpgid`、`sigaction`、`wait4`、`dup2`/`pipe`、`statx`、`getpid`/`getppid`）
  与作业控制初始化；`tar` 走 `statx`/`openat`/`read`/`write`/`fstat`、`xattr` 探测、
  `utimensat`、`mkdir`/`unlink` 等；`lua5.4` 经 `libreadline` 走 `libtinfo` 的
  `ioctl(TIOCGWINSZ)`/`tcgetattr` 与 `libm` 浮点；`sqlite3` 走 `openat`/`fcntl` 锁
  （`F_SETLK`/`F_GETLK`）、`fsync`/`fdatasync`、`ftruncate`、`getrandom`、`clock_gettime`、
  `unlink`、`statfs` 等。逐程序实跑后若 `enosys` 非 0，按 §2 判据修实现（不改判据数值）。

### 1.2 诚实边界

1. **改动范围（按用户授权扩卷/扩 RAM/改板级几何）**：板级存储几何（`drvblk.h` 12 MB +
   注释、`drvblk.c` 注释）、RAM 配置（`config/qemu_loongarch64_defconfig`、
   `config/kconfig/board/Kconfig.qemu_loongarch64`、`tools/kconfig/genboard.py` 文本、
   重生成的 `board/qemu_loongarch64/arkrtos_board_config.h`）、LA64 端口第三条 PS=22 映射
   与注释（`kernelsrc/port/loongarch/la64/arkrtos_port.c`）、`example/qemu_loongarch64/main.c`
   卷容量注释；实跑暴露的 syscall 缺口改 `kernelsrc/src/arkrtos_linux_abi.c` 与
   `kernelsrc/tests/test_linux_abi_host.c`（及暴露的其它实现文件）。文档：本判据、
   `docs/README.md`/`docs/README.en.md` 索引、`docs/已知限制.md`/`.en.md`、
   `docs/Linux二进制100%兼容-口径与路线图.md` 1 行、`docs/欠账盘点.md`（blob 法）。
   不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不 `--update`、
   不改档位集合。
2. **不改冻结判据数值**：T105–T122 及其他既有文档 §2 原文不动；本批只按 §4 回填读数；
   不删/放宽既有断言；不造桩伪造端口返回。
3. **不改发行版二进制**：不 `patchelf`、不改任何字节；`ARKRTOS_USE_EXEC_SIGN=1` 由板级
   无条件打开，样本走 `tools/sign_payload.py sign` 生成的临时签名副本（尾部 +32 B，原件
   未改），签名副本 sha256 在 §4.2 登记。
4. **不改动态档默认几何**：板级默认 4 MB 窗口 / 1 MB INTERP / `genboard.py` 默认 alias
   不动；12 MB 窗口与 2.5 MB / 512 KB 布局只在 T123 动态档构建的 `EXTRA_CFLAGS` 里覆盖。
5. **不改门禁脚本与基线**；本批不新增 `tools/realbin_*` 入库脚本（局部读数用临时探针
   驱动，不入库、不提交）。
6. **只 QEMU，不声称真机**；QEMU 是 L2 证据。
7. **不声称 100%**：本批只证明「4 个 Debian 动态程序跑出正确输出/退出码 + 零 `-ENOSYS`」，
   不等于发行版全量软件兼容；`sqlite3` 只验证建库/插入/查询这一条路径，不覆盖全部
   SQL/扩展功能；`bash` 只验证版本、脚本、循环、退出码，不覆盖交互式作业控制。
8. **用户 WIP 保护**：工作区既有未提交改动与未跟踪残留原样保留，`docs/欠账盘点.md` 走
   blob 法；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`。
9. **全量门禁权限**：本批只跑局部检查（改动文件告警门禁、相关宿主测试、既有 QEMU 端口
   门禁、编码/换行/索引检查）；全量 `ci_gate` / `coverage_gate.py` 全模块门禁仍未跑
   （须用户明确确认）。
10. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文
    （README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制/本判据 LF，
    `docs/Linux二进制100%兼容-口径与路线图.md` CRLF。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **Boot A 几何自证**，动态档镜像（`WIN_VA=0x120000000`、12 MB 窗口、
   `ARKRTOS_ELF_INTERP_BASE = 窗口基址 + 0x00280000`、`ARKRTOS_ELF_INTERP_SIZE = 0x80000`、
   `ARKRTOS_USE_DYNLOAD=1`、`ARKRTOS_LINUX_ABI_SYSSTAT=1`、`ARKRTOS_USE_PAGING_FILEMAP=1`、
   `ARKRTOS_USE_PAGING_DEMAND=1`、`ARKRTOS_USE_LINUX_SCHED=1`、`INTERP_ROOT` 指卷根）：
   串口含 `[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`、`[FS] format rc=0`、
   `[FS] vfs_init rc=0 mount rc=0`；上传后 `ls /mnt/ram` 含 `bash`、`tar`、`lua5.4`、
   `sqlite3`、`libc.so.6`、`libm.so.6`、`libtinfo.so.6`、`libreadline.so.8`、
   `libz.so.1`、`libacl.so.1`、`libselinux.so.1`、`libpcre2-8.so.0`、`lib64`；
   `ls /mnt/ram/lib64` 含 `ld-linux-loongarch-lp64d.so.1`；串口 13 条
   `fs put: ok, <len> bytes in /<name>`。
2. **bash**：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bash --version` → 输出含
   `GNU bash, version 5.3` 与 `loongarch64-unknown-linux-gnu`、退出码 0、`enosys=0`、
   `efault=0`、`handled ≥ 10`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bash /mnt/ram/t.sh`
   → 输出 `bash-ok` / `42` / `item1` / `item2` / `item3`、退出码 0、`enosys=0`、
   `efault=0`、`handled ≥ 10`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bash /mnt/ram/t7.sh`
   → 退出码 7、`enosys=0`、`efault=0`。
3. **tar**：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/tar -cf /mnt/ram/x.tar -C /mnt/ram
   lines.txt` → 退出码 0、`enosys=0`、`efault=0`、`handled ≥ 10`；
   `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/tar -tf /mnt/ram/x.tar` → 输出含 `lines.txt`、
   退出码 0、`enosys=0`、`efault=0`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/tar -xOf
   /mnt/ram/x.tar lines.txt` → 输出 `banana` / `apple` / `cherry`、退出码 0、`enosys=0`、
   `efault=0`。
4. **lua5.4**：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/lua5.4 -v` → 输出含 `Lua 5.4.9`、
   退出码 0、`enosys=0`、`efault=0`、`handled ≥ 10`；`exec LD_LIBRARY_PATH=/mnt/ram
   /mnt/ram/lua5.4 /mnt/ram/t.lua` → 输出含 `lua-ok` 与 `42`、退出码 0、`enosys=0`、
   `efault=0`。
5. **sqlite3**：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sqlite3 /mnt/ram/t.db "create table
   t(a); insert into t values(42); select a from t;"` → 输出 `42`、退出码 0、`enosys=0`、
   `efault=0`、`handled ≥ 10`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sqlite3 /mnt/ram/t.db
   "select a*2 from t;"` → 输出 `84`、退出码 0、`enosys=0`、`efault=0`、`handled ≥ 10`。
6. **反假绿（通用）**：4 个程序各一条去掉 `LD_LIBRARY_PATH` 的 `exec /mnt/ram/<prog> ...`
   必须 `exit code 127`（按实测登记先缺哪个库），不得静默成功、不得挂死；不删/放宽既有
   断言；不新增桩或伪造端口返回；不改 `tools/coverage_gate.py`、
   `tools/coverage_baseline.json`、不改档位集合；临时副本/探针脚本/日志不入主工作区
   或提交。
7. **不回归（局部）**：宿主 `linuxabi`/`linuxabifork`/`linuxabifutex` 档 `0 failed`
   （条数只增不减）；改动文件按 `tools/warn_gate.py` **0 Warning**（`WARN-GATE OK`）；
   `tools/kconfig/genboard.py --board qemu_loongarch64 --check` 通过；既有 QEMU 端口门禁
   （`tools/smp_sym_gate.py` 两 profile）复验第三条 PS=22 映射改动无回归；改动/新增文档
   过 `ci_gate.check_encoding_eol()` 与 `check_doc_index()`。
8. **提交流程**：冻结提交只含本判据 + 两个 README 索引；实现提交只含实现/配置/生成头；
   回填提交含 §4 + 已知限制 zh/en + 路线图 1 行（CRLF）+ 欠账盘点（blob 法）；逐文件
   `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：板级扩卷（12 MB）/扩 RAM（16 MB）/第三条 PS=22 映射/生成头与 `genboard.py`
  文本同步 + 动态档 12 MB 窗口构建参数；实跑暴露的 syscall 缺口修复 + 宿主断言
  （如无缺口则如实登记）。
- 局部验证读数（临时探针，不提交）：动态档镜像构建（0 Warning、几何自证）、单 boot
  QEMU 实跑读数、反假绿读数、宿主测试与告警检查、`genboard --check`、端口门禁。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；
  `docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现改动

（读数后填写）

### 4.2 样本、签名副本与夹具 sha256

（读数后填写）

### 4.3 QEMU 实跑读数（L2，2026-12-26）

（读数后填写）

### 4.4 局部验证读数

（读数后填写）

### 4.5 提交、工作区与未达成项

（读数后填写）

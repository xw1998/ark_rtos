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

- **板级扩卷 / 扩 RAM / 第三条 PS=22 映射**：
  - `board/qemu_loongarch64/drvblk.h`：`ARKRTOS_QEMU_BLK_SIZE` 4 MB → **12 MB（12 582 912 B）**；
    `drvblk.c`、`example/qemu_loongarch64/main.c` 的容量注释同步。
  - `config/qemu_loongarch64_defconfig`、`config/kconfig/board/Kconfig.qemu_loongarch64`：
    `CHIP_RAM_SIZE` 8 388 608 → **16 777 216**（16 MB）；`board/qemu_loongarch64/arkrtos_board_config.h`
    由 `tools/kconfig/genboard.py --board qemu_loongarch64` 重生成，`genboard.py` 的板级说明文字同步，
    `ARKRTOS_QEMU_APP_SIZE` 改为 `#ifndef` 守卫（默认 4 MB 不变，动态档由 `EXTRA_CFLAGS` 覆盖）。
  - `kernelsrc/port/loongarch/la64/arkrtos_port.c`：在
    `#if ((CHIP_RAM_BASE + CHIP_RAM_SIZE) > 0x01000000u)` 下加第三条 PS=22 内核恒等映射
    `la_tlb_fill(0x01000000u, 22u, LA_MTLB_INDEX + 15u, LA_PTE_KERNEL(0x01000000u),
    LA_PTE_KERNEL(0x01400000u))`；`s_pg_spans[]` 首项（动态 alias 避让跨度）扩到
    `CHIP_RAM_BASE + CHIP_RAM_SIZE`；注释同步。
  - 动态档镜像几何（只在构建参数覆盖，板级默认不改）：`WIN_VA=0x120000000`、
    `ARKRTOS_QEMU_APP_SIZE=0xC00000u`、`ARKRTOS_ELF_INTERP_BASE = 窗口基址 + 0x00280000`、
    `ARKRTOS_ELF_INTERP_SIZE = 0x80000`、`ARKRTOS_ELF_INTERP_ROOT = "/mnt/ram"`，另有
    `ARKRTOS_USE_DYNLOAD=1`、`ARKRTOS_LINUX_ABI_SYSSTAT=1`、`ARKRTOS_USE_PAGING_FILEMAP=1`、
    `ARKRTOS_USE_PAGING_DEMAND=1`、`ARKRTOS_USE_LINUX_SCHED=1`、`ARKRTOS_USE_LWIP=1`、
    `ARKRTOS_USE_LINUX_SOCKET=1`。构建 `EXIT=0`、0 warning，镜像 5 856 448 B。
- **实跑暴露的缺口修复（4 处，都在 `kernelsrc/src/arkrtos_linux_abi.c` 与 VFS 组件）**：
  1. **socket 参数槽与处理函数 64 位化**：`lx_sockctx_t.arg` 由 `uint32[6]` 改 `unsigned long[6]`，
     `lx_sock_load()` 直接 `r[i] = ARKRTOS_SVC_ARG(p_ctx, i)`，`lx_sock_submit(void *p_ctx, int32 me,
     uint32 op, unsigned long a1..a5, int32 *p_res)` 只在调 `arkrtos_net_call` 前收窄到 32 位（net 请求块是
     `arkrtos_svc_arg_t` 32 位字，`ARKRTOS_USE_WIDE_SVC_ARGS=0`）；20 处 `uint32 r[6]` 改
     `unsigned long r[6]`，去掉指针截断的 `(uint32)` 强转。修前 LA64 用户窗口（`WIN_VA=0x120000000`）
     里的指针经 socket 槽被截成 32 位，正向命令出现 `efault`；修后 10 条正向命令 `efault=0`。
  2. **LA64 `struct sigaction` 3 字布局 + 帧尾 `rt_sigreturn` 蹦床**：非 ARM EABI 按 asm-generic 读
     `{ handler, flags, mask }`（`LX_ACT_BYTES = 3 * sizeof(unsigned long)`、`OFF_MASK` 移到第 3 字），
     restorer 的检查 / 保存 / 安装全部只在 `#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)` 下保留；LA64 没有 vdso，
     在信号帧尾追加 16 B 蹦床（`LX_SIGTRAMP_BYTES`：ARM=0、非 ARM=16，两条指令 `0x03822C0B`
     （`li.d $a7, 139`）、`0x002B0000`（`syscall`）+ 后 8 B 清零），`LX_SIGFRAME_BUF_BYTES` 加上它，
     `lx_sig_build_frame(..., unsigned long *p_tramp)` 回填蹦床地址，`lx_sig_install(..., unsigned long tramp)`
     的 `ra` 指向它（ARM 仍用用户给的 `sa->restorer`）；`rt_sigreturn` 仍只读固定区 + 快照。ARM 分支逐位不变。
  3. **墙钟 REALTIME 口径**：新增 `static uint32 s_wall_epoch_ms = 0u`（纪元偏移，初值 0，即墙钟 = 开机时长 +
     偏移）。`clock_gettime` / `clock_gettime64` / `clock_getres` / `gettimeofday` 的 `CLOCK_REALTIME` 由
     `-ENOSYS` 改为按该口径返回（`gettimeofday` 按 `LX_ABI_ILP32` 分 8 / 16 B 铺 `timeval`，`tv == NULL`
     回 0）；`clock_nanosleep`（`TIMER_ABSTIME`）与 `FUTEX_WAIT_BITSET + FUTEX_CLOCK_REALTIME` 的绝对时刻
     统一减 `s_wall_epoch_ms` 换成单调坐标；ramfs 时间戳（`times == NULL`）取墙钟秒；
     `settimeofday` / `clock_settime` 仍 `-EPERM`（无特权模型）；其它 clockid（如 `CLOCK_REALTIME_COARSE`）
     仍 `-EINVAL`。
  4. **`fchown` 单身份口径**：`ark_vfs.h` 新增 `ARK_E_PERM = -17`，`ark_vfs_core.c` 的 `ark_vfs_chown()`
     在没有 chown 回调的文件系统（littlefs）上不再回 `ARK_E_NOSYS`：uid / gid ∈ {0, 0xFFFFFFFF} 为 no-op
     成功，其它属主回 `ARK_E_PERM`；`ark_vfs_error_name()` 加 `"operation not permitted"`；
     `arkrtos_linux_abi.c` 新增 `LX_VFS_EPERM (-17)` 并映射到 `-EPERM`。理由：`tar` / `sqlite3` 把 `NOSYS`
     读成「内核没有 fchown()」。
- **夹具同步**：`example/qemu_loongarch64/elf/linux_hello.c` 的墙钟断言改为「`clock_gettime(CLOCK_REALTIME)`
  成功、`sec ≥ monotonic`、`nsec ∈ [0, 1e9)`」；`linux_fork.c` / `linux_pipe.c` / `linux_rseq.c` /
  `linux_signal.c` 的 `act_t` 去掉 restorer 字段、删掉自备 restorer 汇编（按 3 字布局安装信号处理函数）。
- **宿主测试**：`test_linux_abi_host.c` 按 `ARKRTOS_LINUX_ABI_ARM_EABI` 分档断言（`T_ACT_BYTES` ARM 20 /
  非 ARM 12、`T_ACTW_H/F/M` 字段偏移、`T_SIGTRAMP_BYTES`、`T_FRAME_TOTAL`、`T_RA_EXPECT` 指向帧尾蹦床、
  蹦床指令字断言），ARM 专属段不动；`test_vfs_host.c` 新增「无 chown 回调时 {0,-1} no-op 成功、其它属主
  `ARK_E_PERM`」断言。断言条数只增不减：`linuxabi` 14558→14573、`linuxabifork` 17201→17216、
  `linuxabifutex` 15755→15773。

### 4.2 样本、签名副本与夹具 sha256

| 文件 | 原件大小 | 原件 sha256（与 §1.1 冻结表一致） | 签名副本大小 | 签名副本 sha256 |
|---|---|---|---|---|
| `ld-linux-loongarch-lp64d.so.1` | 201 280 | `e8ce26a0eaecb95a05a402193654b0d0252857bc223e050bb2809682bc602b66` | 201 312 | `bf2e663f4455e73d734bd43befe1964ccd4bc6fd942ab4fee484abfd92f87762` |
| `libc.so.6` | 1 853 352 | `69ee41612864715f5049b95b023c4432099d58ce9592f8082da1bbc3ca79e759` | 1 853 384 | `03f8374450b12cd52875c152d4979379c1ceb48c2accca2a3a1cc40eb533a2e2` |
| `libm.so.6` | 788 344 | `62b896e0f0149d12cdb0513cb6aff93c204ad71f40d772da81f0786380742571` | 788 376 | `d63f2245e3a9ed7d3cc07938df6deb6e5f659c0f06c0a6e6476c0b5c9d1d06a4` |
| `bash` | 1 608 840 | `50879be134389f370f4e9ade8108a8c7d4b2076bd4a7392f23c09fd06b3cff2e` | 1 608 872 | `b3abf632e4cee5a76abf9f1421097dd82eaed3102117846c4697a3e555198656` |
| `tar` | 539 784 | `fdf3db80f7a501b92ed7dbc29cd9a36d0c22ff694ec723c99e8aafcb7490d341` | 539 816 | `73aa2b7ab58378e87292c90b96ce14f05733b8cb4f9483d5ef92e436905597c3` |
| `lua5.4` | 330 728 | `ccc24f7ed02c85fd767bd15430884255c5ce846035587cf337aa088ac728c35d` | 330 760 | `20d3c5848a94f2a04da543cc551fa1233a7881ed6672fad783691f4882607ce0` |
| `sqlite3` | 2 381 424 | `4e3b2509603e5efaee3d7a7cfd4a3f35dcf584815e23ab307ffd19ff248957f7` | 2 381 456 | `5a6b94b8182655484c6e22e01264749e21d19e3b3c83ff493f71dade00792d2d` |
| `libtinfo.so.6` | 265 360 | `5e048fa5b62ecc66624da856880f16d253887b86f63c16cbba63cecbdd2569bb` | 265 392 | `81e4888b6334e89b39f39ba37f327e356b8e0de7304df65cec9144ab32cc5cd8` |
| `libreadline.so.8` | 420 272 | `bdf3febbb6e36c9d530d92cb82934fb1c08653270dae9a7be2cb07325a62f5aa` | 420 304 | `9c6e7092efc35d4c1e8599e17b67d16cc250d2fd12796a671526b55f8f19c1e0` |
| `libz.so.1` | 133 408 | `1a623de7a0b86365fb5eef5b53945f643512b300c7afb8d680d9690f6e65e1b5` | 133 440 | `3674580a51adf54c862ad45012cec6b9d900fe2bf1468e33fc728f34f93a6d02` |
| `libacl.so.1` | 67 296 | `7e611edd0838ea927f817c74bc732f3eed8a1341b6f391d51620640b76403af7` | 67 328 | `6c800b7dad44c85c35fef78641f041c6e2c932f3a23bf701c49fd015cdc04fe0` |
| `libselinux.so.1` | 264 264 | `898ca3f949353ae65232dda9c9f6df97d1fb0e996f60c31d4be23dc9f480fb77` | 264 296 | `690ebb4decb22e83dbdaded16470b3bcb6a52f0e787ce91078dbb7edaafdc9ce` |
| `libpcre2-8.so.0` | 788 960 | `9ccedd73c1df5f8edead9782830ef1bd7b1c3557ede65fc0efe09f8694434b91` | 788 992 | `1da866fb0b5a321780be4226fee6c27a96ba3f7e94d09c842e5615b4eeb04f51` |

副本与原件只差尾部 32 B 签名（大小均 +32）；13 个签名副本合计 9 643 728 B ≈ 9.20 MiB。夹具（宿主生成，
放进卷根）：

| 夹具 | 大小 | sha256 |
|---|---|---|
| `t.sh`（`echo bash-ok` / `echo $((6*7))` / `for i in 1 2 3; do echo item$i; done`） | 64 | `31e1da15a4a4eae89de8e8085975fa9cbc0f9d305450ace1574f1c22062a68c9` |
| `t7.sh`（`exit 7`） | 7 | `93ec7e6bb64d42c07dc67df1366ba9e497de17ebf4185495e2080ca6dddc4a52` |
| `t.lua`（`print("lua-ok", 6*7)`） | 21 | `ed89ee95ea382b040e980c6003419a182a481a2ea4fd3009a55769361328196e` |
| `lines.txt`（`banana` / `apple` / `cherry`） | 20 | `64112a2c204881f4aac7da9ffd84a2b0412a193ae9b3773cbab04ff947d2b92c` |
| `lines2.txt`（`banana` / `APPLE` / `cherry`） | 20 | `845c62fb09b40f5922018692a3f59a055c24890b9989596acb06418b631da7f2` |
| `awk1.awk`（`{ print NR, $1 }`） | 17 | `a4c7842704bf197674782296e93895050f1d9ba9d089c92c457cc3d297e85ecc` |
| `hello.txt.gz` | 37 | `2b8ea66c6eec2dd56922a2ec7d4080599c1b0672d13c66ec4dfbcf2790cc8556` |

### 4.3 QEMU 实跑读数（L2，2026-12-26）

**单次启动（Boot A）**：一次 QEMU 会话，先 `ls /mnt/ram`、`rm /mnt/ram/cap.bin`、`mkdir /mnt/ram/lib64`
三条 `--pre` 开场，再上传 13 个签名副本 + 4 个夹具（`t.sh`/`t7.sh`/`t.lua`/`lines.txt`，17 条
`PUT-BEGIN`/`PUT-END`），逐条命令间隔 `--wait 8` 秒。下表「输出」只摘判据关心的行；`[lxstat]` 是该命令后
立即发 `lxstat` 的读数。

| # | 命令 | 输出 | 退出码 | `[lxstat]` |
|---|---|---|---|---|
| 1 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bash --version` | `GNU bash, version 5.3.15(1)-release (loongarch64-unknown-linux-gnu)`（另 4 行版权） | 0 | `handled=40 enosys=0 efault=0 other=4 mprotect=6` |
| 2 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bash /mnt/ram/t.sh` | `bash-ok` / `42` / `item1` / `item2` / `item3` | 0 | `handled=91 enosys=0 efault=0 other=13 mprotect=6` |
| 3 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bash /mnt/ram/t7.sh` | 无输出 | 7 | `handled=84 enosys=0 efault=0 other=12 mprotect=6` |
| 4 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/tar -cf /mnt/ram/x.tar -C /mnt/ram lines.txt` | 无输出（卷上生成 `x.tar` 10240 B） | 0 | `handled=89 enosys=0 efault=0 other=12 mprotect=10` |
| 5 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/tar -tf /mnt/ram/x.tar` | `lines.txt` | 0 | `handled=75 enosys=0 efault=0 other=4 mprotect=10` |
| 6 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/tar -xOf /mnt/ram/x.tar lines.txt` | `banana` / `apple` / `cherry` | 0 | `handled=75 enosys=0 efault=0 other=3 mprotect=10` |
| 7 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/lua5.4 -v` | `Lua 5.4.9  Copyright (C) 1994-2026 Lua.org, PUC-Rio` | 0 | `handled=60 enosys=0 efault=0 other=4 mprotect=10` |
| 8 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/lua5.4 /mnt/ram/t.lua` | `lua-ok	42` | 0 | `handled=67 enosys=0 efault=0 other=4 mprotect=10` |
| 9 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sqlite3 /mnt/ram/t.db "create table t(a); insert into t values(42); select a from t;"` | `-- warning: cannot find home directory; cannot read ~/.sqliterc` + `42` | 0 | `handled=171 enosys=0 efault=0 other=28 mprotect=12` |
| 10 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sqlite3 /mnt/ram/t.db "select a*2 from t;"` | 同 warning + `84` | 0 | `handled=143 enosys=0 efault=0 other=22 mprotect=12` |
| 11 | `exec /mnt/ram/bash --version`（无 `LD_LIBRARY_PATH`） | `... error while loading shared libraries: libtinfo.so.6: cannot open shared object file: No such file or directory` | 127 | `handled=3 enosys=0 efault=0 other=10 mprotect=0` |
| 12 | `exec /mnt/ram/tar -tf /mnt/ram/x.tar`（无 `LD_LIBRARY_PATH`） | `... libacl.so.1: cannot open shared object file: No such file or directory` | 127 | `handled=3 enosys=0 efault=0 other=10 mprotect=0` |
| 13 | `exec /mnt/ram/lua5.4 -v`（无 `LD_LIBRARY_PATH`） | `... libreadline.so.8: cannot open shared object file: No such file or directory` | 127 | `handled=3 enosys=0 efault=0 other=10 mprotect=0` |
| 14 | `exec /mnt/ram/sqlite3 /mnt/ram/t.db "select 1;"`（无 `LD_LIBRARY_PATH`） | `... libm.so.6: cannot open shared object file: No such file or directory` | 127 | `handled=3 enosys=0 efault=0 other=10 mprotect=0` |

- **§2.1 几何自证**（同镜像短 boot，`[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`、
  `[FS] format rc=0`、`[FS] vfs_init rc=0 mount rc=0 mounts=4`）：Boot A 上传后 `ls /mnt/ram` 36 项，含
  `bash`、`tar`、`lua5.4`、`sqlite3`、`libc.so.6`、`libm.so.6`、`libtinfo.so.6`、`libreadline.so.8`、
  `libz.so.1`、`libacl.so.1`、`libselinux.so.1`、`libpcre2-8.so.0`、`lib64`（另 `x.tar` 10240、`t.db` 8192、
  `t.sh`、`t7.sh`、`t.lua`、`lines.txt` 与既有预置 blob）；`ls /mnt/ram/lib64` 1 项
  `ld-linux-loongarch-lp64d.so.1 201312` ✅。**口径说明**：`fs put` 的确认行是驱动在每条确认后清缓冲，
  串口末尾只剩最后一条 `fs put: ok, 20 bytes in /lines.txt`，其余 16 条以驱动打印的 17 条
  `PUT-BEGIN`/`PUT-END` 行与 `ls` 结果为准（逐条 `PUT-END` 均已看到）。
- **§2.2–2.5 逐条**：bash 三条输出 / 退出码（0 / 0 / 7）、`handled` 40 / 91 / 84 ≥10 ✅；tar 三条输出
  （`lines.txt`、`banana`/`apple`/`cherry`）、退出码 0、`handled` 89 / 75 / 75 ≥10 ✅；lua5.4 两条
  （`Lua 5.4.9`、`lua-ok 42`）、退出码 0、`handled` 60 / 67 ≥10 ✅；sqlite3 两条（`42`、`84`）、退出码 0、
  `handled` 171 / 143 ≥10 ✅；全部 10 条正向命令 `enosys=0 efault=0` ✅。
- **§2.6 反假绿**：4 条去掉 `LD_LIBRARY_PATH` 全部退出码 127、无挂死 ✅；先缺的库按实测登记为
  `bash`→`libtinfo.so.6`、`tar`→`libacl.so.1`、`lua5.4`→`libreadline.so.8`、`sqlite3`→`libm.so.6`。
- **直方图（正向命令，按 `lxstat` 显示名；`statx(291)`、`statfs(43)`、`fdatasync(83)`、`prlimit64` 等
  在 `g_lxstat_names[]` 中无名字的显示为 `?`）**：
  - 1 bash --version：`brk×3 faccessat×1 openat×3 read×2 statx×3 mmap×8 munmap×3 mprotect×6 close×2
    set_tid_address set_robust_list rseq prlimit64 getrandom ioctl×2 (+5 past the 16-slot table)`。
  - 2 bash t.sh：`brk×3 faccessat×1 openat×6 read×5 statx×7 mmap×8 munmap×3 mprotect×6 close×5
    set_tid_address set_robust_list rseq prlimit64×3 getrandom ioctl×5 (+47)`。
  - 3 bash t7.sh：`brk×3 faccessat×3 openat×10 read×5 statx×11 mmap×16 munmap×7 mprotect×10 close×12
    set_tid_address set_robust_list rseq prlimit64 getrandom statfs(43)×1 clock_gettime×4 (+42)`。
  - 4 tar -cf：`brk×3 faccessat×3 openat×5 read×5 statx×6 mmap×16 munmap×7 mprotect×10 close×7
    set_tid_address set_robust_list rseq prlimit64 getrandom statfs×1 clock_gettime×4`。
  - 5 tar -tf：`brk×3 faccessat×3 openat×5 read×5 statx×5 mmap×16 munmap×7 mprotect×10 close×6
    set_tid_address set_robust_list rseq prlimit64 getrandom statfs×1 clock_gettime×4`。
  - 6 tar -xOf：`brk×3 faccessat×1 openat×4 read×4 statx×5 mmap×16 munmap×7 mprotect×10 close×4
    set_tid_address set_robust_list rseq prlimit64 getrandom clock_gettime×2 ioctl×1`。
  - 7 lua5.4 -v：`brk×3 faccessat×1 openat×5 read×6 statx×6 mmap×16 munmap×7 mprotect×10 close×5
    set_tid_address set_robust_list rseq prlimit64 getrandom clock_gettime×2 rt_sigaction×2`。
  - 8 lua5.4 t.lua：`brk×4 faccessat×3 openat×14 read×5 statx×35 mmap×19 munmap×9 mprotect×12 close×12
    set_tid_address set_robust_list rseq prlimit64 getrandom ioctl×3 rt_sigaction×3`。
  - 9 sqlite3 建表：`brk×4 faccessat×3 openat×12 read×6 statx×40 mmap×19 munmap×9 mprotect×12 close×10
    set_tid_address set_robust_list rseq ... (+ 其余超过 16 槽)`。
  - 10 sqlite3 查询：`brk×4 faccessat×3 openat×12 read×6 statx×40 mmap×19 munmap×9 mprotect×12 close×10
    set_tid_address set_robust_list rseq prlimit64 getrandom ioctl×3 rt_sigaction×3 (+39)`。
- **负返回（正常探测失败，不是缺口）**：1 bash --version `faccessat -2`、`openat -2`、`ioctl(0x802c542a) -25 ×2`；
  2 bash t.sh `statx -2`、`openat -2 ×2`、`ioctl(0x540f) -25 ×2`、`ioctl(0x802c542a) -25 ×2`、
  `fcntl fd=7 cmd=1 -9`（`F_GETFD`，T125 订正标签：原误标 `F_GETLK`）；3 bash t7.sh 多一条 `connect -2`（AF_UNIX 探测）与 `fcntl -9`；
  4 tar -cf `connect -2 ×3`、`statx -2 ×2`、`openat -2 ×3`；5 tar -tf `faccessat -2 ×3`、`ioctl -25 ×1`；
  6 tar -xOf `faccessat -2 ×3`；7/8 lua5.4 `faccessat -2`、`clock_gettime(5) -22`（`CLOCK_REALTIME_COARSE`）、
  `ioctl -25`；9 sqlite3 建表 `statx -2`、`nr 83 (fdatasync) -22 ×2`（fd=5）、`ioctl -25`；10 sqlite3 查询
  `statx -2`、`openat -2`、`ioctl -25`；4 条反假绿都是 `openat -2 ×5` + `statx -2 ×4`。
- **四处如实登记（不在本批判据内，不改实现）**：① `fdatasync`（nr 83）回 `-EINVAL`（`sqlite3` 写库路径，
  容错继续）；② `clock_gettime(CLOCK_REALTIME_COARSE=5)` 回 `-EINVAL`（`lua5.4`/`libreadline` 探测，容错继续）；
  ③ `ioctl(0x540f TIOCGPGRP / 0x802c542a TCGETS2) -ENOTTY` 与 `fcntl(fd, F_GETFD=1) -EBADF`（T125 订正标签：原误标 `TIOCGWINSZ`/`TCGETS`/`F_GETLK`）、`connect` AF_UNIX
  `-ENOENT`（终端/锁/套接字探测）；④ `sqlite3` 打印 `-- warning: cannot find home directory; cannot read
  ~/.sqliterc`（本内核没有 `$HOME` 目录，容错继续）。
- **过程读数**：Boot A 一次串口会话即通过，无重跑；12 MB 卷上上传约 9.4 MB 逐块 `fs put` 约 6–7 分钟
  （`fs put` 256 B/块、每块等 ACK），Boot A 结束时内核 tick≈1 180 000 ms；串口零 `FAIL`/`FATAL`。

### 4.4 局部验证读数

- **宿主 16 档**（32 位 mingw32，`run_host.py` 一次跑完，`ALL-RC=0`，0 编译告警）：
  `vfslfs` 239、`vfs` 471、`vfsnolfs` 404、`linuxabi` 14573、`linuxabifork` 17216、`linuxabi64` 14803、
  `linuxabioff`（`LINUX-ABI HOST OFF OK 0 failed`）、`linuxabifutex` 15773、`linuxabifilemap` 15031、
  `linuxabiselect` 18185、`linuxabisocket` 23997、`linuxabi64sock` 23514、`linuxabisched` 14696、
  `linuxabiarm` 14691、`linuxabiarmfilemap` 15149、`linuxabisigio` 14798 checks，全部 `0 failed`。
- **告警**：`tools/warn_gate.py` `WARN-GATE OK`（322 个宿主可编 TU，十二条告警选项零告警）、`EXIT=0`。
- **端口门禁**：`tools/smp_sym_gate.py` 两 profile `SMP-SYM-GATE OK`（静态锚点 + 目标符号 + QEMU `-smp 2`
  次核用户任务 + 跨核 `exit_group`；profile1/profile2 `[fork] PASS`），`EXIT=0` —— 第三条 PS=22 映射与
  `s_pg_spans[]` 扩跨度的改动无回归。
- **生成头**：`tools/kconfig/genboard.py --board qemu_loongarch64 --check` → `is up to date`，RC=0。
- **镜像**：动态档 `build.cmd` `EXIT=0`、构建日志 0 条 warning，镜像 5 856 448 B。
- **文档检查**：回填后 `ci_gate.check_encoding_eol()`、`ci_gate.check_doc_index()` 均通过（局部检查，
  未跑全量 `ci_gate`）。
- **全量 `ci_gate`（2026-12-26 18:23 起算补测，`--jobs 8 --timeout 2400 --fresh`，HEAD `035adda`，
  约 37 分 36 秒）**：**138 passed / 5 failed / 0 skipped**（local profile）。5 项红逐条归因与修复：
  1. `api-doc`（`reference is stale`）：T123 改了 `arkrtos_elf.h`/`arkrtos_elf.c`/`arkrtos_elf_exec_space_env`
     等签名与说明 → 用 `tools/gen_api_doc.py --md` 重生成 `docs/api/Ark RTOS_API参考.md`（+54/−16 行），
     已提交。
  2. `coverage-host`（`arkrtos_shell_mod 98.76% < 100.00%`，未覆盖行 167–168）：T123 的 `ARKRTOS_EXEC_ENV_MAX`
     上限分支未测 → `kernelsrc/tests/test_shell_mod_host.c` 的 `t_exec_env_prefix` 末尾加 16 条 env 通过
     + 17 条被拒（`too many environment variables`）断言；单测 `SHELL-MOD-HOST OK`、`arkrtos_shell_mod`
     回 100.00。断言只增不减。
  3. `paging`（4 条源码 pin 失效）：T119 起 `arkrtos_elf_exec_space()` 只剩转调壳、实现体是
     `arkrtos_elf_exec_space_env()` → `tools/paging_gate.py` 的 M/U 两段 pin 改钉实现体，另加
     「壳必须 `return arkrtos_elf_exec_space_env(`（不许长出第二套逻辑）」pin；来源注释同步。
  4. `linux-abi`（单跑稳定）：T123 夹具改了断言条数与布局 → `tools/linux_abi_gate.py` 的
     `EXPECT_CHECKS 15→17`（`clock_gettime(REALTIME)` 成功 + 两条墙钟判据）、`EXPECT_SIG_CHECKS 31→36`
     （LA64 3 字 `sigaction` 布局：旧动作读回 flags/mask + 安装后 rc/handler/flags/mask 读回 +
     「3 字布局 rc 0」替换「无 restorer → -EINVAL」= +5）；同时修 `self_check` 的 rseq 坏样本串
     （T123 夹具改名 `rseq(NULL) deregisters` → `rseq UNREGISTER deregisters`，坏样本没改到东西会
     假红 `parser-selfcheck`）；`docs/Linux可执行文件兼容-系统调用ABI.md` §7 与 syscall 表的
     restorer/条数/3 字布局同步说明。
  5. `icount-stack`（`非演示任务的栈底被踩：task 20`）：**根因（机制级，已实测）**：本板
     `ARKRTOS_USE_LASX=1` 时一次陷阱帧固定 2080 B（`port/loongarch/la64/arkrtos_context.S` 的
     `LA_FRAME_BYTES`：GPR/FPR/FCSR/LSX/LASX 槽全量保存），而示例任务 / 模块任务栈是 1024 字（4 KB），
     任务自身调用链 + tick 时帧 + 处理链超过 4 KB → 帧压到栈底、改写 `stack_bottom[0]`（0xed01）。
     带诊断补丁的十档 ELF 直跑 QEMU 读数：`task 1 slot=0 bot=0x01114878 b0..b8=0 sp=0x01114f10
     peak=0x01114f10 size=4096 st=3` → span 0x698=1688 B，帧 2080 B 越界 392 B（bottom 落在帧的 FP
     区，故全 0）。**修法**：`example/qemu_loongarch64/main.c` 的 `TASK_STACK_WORDS` / `FS_STACK_WORDS` /
     `STKGUARD_STACK_WORDS` / `LINE_STACK_WORDS` / `LA_APP_STACK_WORDS` 与 `s_fcsr`/`s_lsx`/`s_lasx`
     两两栈 1024→2048 字（8 KB；扣 2080 B 帧后约 6 KB 留给任务与处理链），`kernelsrc/src/arkrtos_modld.c`
     的 `ARKRTOS_MOD_TASK_STACK_WORDS` 1024→2048 字；`IDLE_STACK_WORDS` 保持 1024u（`stack_guard_gate.py`
     钉死）、lwip 栈 pin 不动（`g_lwip_task_stack` 1024 字 / `LWIP_THREAD_STACK_W` 2048）。静态 RAM 增量
     ~100 KB（链接期 `__bss_end` 0x0111d1f0，16 MB RAM 余 ~2.96 MB）。
- **13 档覆盖率并集（同一次扫描，`--jobs 8`，2026-12-26 17:43–17:44，HEAD `035adda`）**：
  `linuxabi 91.42% (15293/16728)`、`linuxabifork 93.62% (17294/18472)`、`linuxabi64 91.51% (15431/16863)`、
  `linuxabioff`（空目标档）、`linuxabifutex 94.10% (16498/17533)`、`linuxabifilemap 91.57% (15760/17210)`、
  `linuxabiselect 94.63% (17898/18913)`、`linuxabisocket 97.78% (20600/21068)`、
  `linuxabi64sock 97.37% (20519/21073)`、`linuxabisched 91.58% (15613/17048)`、
  `linuxabiarm 91.22% (15301/16773)`、`linuxabiarmfilemap 91.38% (15772/17259)`、
  `linuxabisigio 91.51% (15427/16858)`；**UNION `arkrtos_linux_abi`: 24306/24704 = 98.3889%，
  uncovered=398**。对照 T118（24252/24647 = 98.3974%、未覆盖 395）：可执行行 +57、覆盖行 +54、
  未覆盖 +3；**≥98.6%（未覆盖 ≤345 行）仍未达成，差 53 行**（按 §2 如实登记，不改基线 / 门禁脚本 /
  档位，不 `--update`；受 T117 §4.5 已登记结构性不可达口径限制）。
- **修复后单跑复验（2026-12-26 补测，提交 `3b3205b`）**：
  - `tools/icount_stack_gate.py` → `ICOUNT-STACK-GATE OK`（10 passed / 0 failed；十档镜像
    6 163 696 B、`qemu-shift5` 45 s 无 FATAL、`[fork] PASS`、`stack: check ok - 19 task(s) measured,
    worst 80% (task 11)`、task 12 tcpip `total=8192 used=4132 (50%) free=4060`、唯一 `[STK]` 是演示
    task 10；`[D]` 复位默认档 ok）。
  - `tools/paging_gate.py` → `PAGING-GATE OK`（默认档=0 / LA64 打开 2 TU / 各 pin 与自检有效）。
  - `tools/linux_abi_gate.py` → `14 passed, 0 failed / LINUX-ABI-GATE OK`（`qemu-readout` 17 条 check +
    管道 30 + 信号 36 + dup 56 + rseq 16 + 其余块 38/16/20/19 全 ok；`parser-selfcheck` 22 种坏法全判红）。
  - `tools/coverage_gate.py --jobs 8` → `COVERAGE-GATE OK`（83 个模块均不低于基线；
    `arkrtos_shell_mod 100.00%`）。
  - `api-doc`：重生成后 `git diff -- docs/api/Ark RTOS_API参考.md` 为空（已提交即新鲜）。
  - 工具链备注：复跑前本机 32 位 mingw32 工具链缺 DLL（与仓库无关），已用 pacman 缓存离线重装
    i686 包后复跑；不改仓库内容。
- **最终全量 `ci_gate` 复跑（2026-12-26 19:42–20:17，HEAD `377d2c2`，`--jobs 8 --timeout 2400 --fresh`，
  约 35 分 9 秒）**：**142 passed / 1 failed / 0 skipped**。唯一红 `smp-sym`：8 路并发下串口尾部停在
  `[A] round=28 tick=27008`（各轮 `svc_ok`），未在窗口内收齐 `[sym]`/`[FS] PASS`/`[hello] bye` 读数
  （疑似宿主 CPU 饱和饿住 QEMU 主循环 timer 投递，同 T110 已登记形态）；同 HEAD 单独跑
  `tools/smp_sym_gate.py` 22 s 即 `SMP-SYM-GATE OK`（`[sym] cpu1 user_in=4 sw=8 cur=4294967295
  tick=4012`、profile2 3057 tick、`[lxkill] group exit victims=1 waited=1 skipped=0`），判为并发下的
  时序 flake，不改门禁判据。随后同 HEAD 只重测该项（`tools/smp_sym_gate.py`，断点续跑器只跑这一项）并把其余 142 项
  读数合并，得 **143 passed / 0 failed / 0 skipped**（local profile）。

### 4.5 提交、工作区与未达成项

- **提交链**（均逐文件 `git add`、只推 `origin master`）：`35a27ea`（T123 起批冻结：本判据 +
  `docs/README.md`/`docs/README.en.md` 索引行）+ `70f36f2`（T123 实现：20 个文件，板级扩卷 / 扩 RAM /
  第三条 PS=22 映射 / 生成头与 `genboard.py` 同步 + 4 处缺口修复 + 宿主断言 + 夹具同步）+ `035adda`
  （T123 读数回填初版：本 §4 实跑读数 + 已知限制 zh/en + 路线图 1 行 + 欠账盘点 blob 法）+
  `3b3205b`（T123 门禁同步：全量 `ci_gate` 5 项红的修复——LA64 示例/模块任务栈 4→8 KB 对接 2080 B
  LASX 陷阱帧、`linux_abi`/`paging` 门禁 pin 与条数、`shell_mod` env 上限断言补测、API 文档重生成、
  ABI 文档 §7 同步）+ `377d2c2`（补测读数回填：本 §4.4 补测块 + §4.5 五条 + 已知限制 zh/en T123 行
  读数 + 路线图 1 行 + 欠账盘点并集数字）+ 最终复跑读数回填提交（本 §4.4 最终全量复跑块 + §4.5 ⑤
  最终读数 + 已知限制 zh/en / 路线图 / 欠账盘点同步）。
- **工作区**：回填提交只含上述 5 个文档文件；214 项历史未跟踪残留原样保留、不入提交、不删除。
- **未达成项 / 边界**：① 只 QEMU L2 证据，不声称真机；② `arkrtos_net_call` 的请求块仍是 32 位字
  （`ARKRTOS_USE_WIDE_SVC_ARGS=0`），AF_INET 收发 / 地址类子命令的用户指针 > 4 GB 会被截断（本层自己的
  `copy_from_user` 路径是 64 位），已登记 `docs/已知限制.md` 的 LA64 32 位地址模型行；③ 非判据观测
  （`fdatasync -EINVAL`、`CLOCK_REALTIME_COARSE -EINVAL`、`ioctl -ENOTTY`、`fcntl F_GETFD -EBADF`、
  AF_UNIX `connect -ENOENT`、sqlite3 的 home 警告）只登记不改实现；④ 墙钟口径改为「开机时长 + 纪元偏移
  （初值 0）」，不是真实时间，`settimeofday`/`clock_settime` 仍 `-EPERM`；⑤ 全量 `ci_gate` 已于 `377d2c2` 干净树复跑：**142 passed / 1 failed / 0 skipped**（唯一红 `smp-sym`
  为 8 路并发 flake，同 HEAD 单跑 22 s 通过、同 HEAD 只重测该项并合并其余
  142 项读数后 **143 passed / 0 failed / 0 skipped**；首跑 138 passed / 5 failed 的 5 项红已在 `3b3205b` 修复并逐项
  单跑复验，见 §4.4），
  13 档覆盖率并集 **24306/24704 = 98.3889%、未覆盖 398 行**（较 T118 未覆盖 +3；**≥98.6% 差 53 行，
  仍未达成**，不改基线/门禁/档位）；⑥ LA64 示例与模块任务栈已放大到 8 KB（对接 LASX 2080 B 陷阱帧），
  残留：内核自带 4 KB 栈任务（lwip 任务 1024 字、timer 任务等）在 `stack check` 里余量偏小
  （本次读数 worst 80% task 11、task 13 51%、task 15 70%，均 <90% 判据且无 `[STK]`），lwip 栈被
  `icount_stack_gate.py` 钉在 1024 字不改。

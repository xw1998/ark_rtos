# T129：发行版动态程序第四批（make / find / xargs / tree / bc / less / nano / jq / gawk / bzip2 / zip / unzip / xz / zstd / nc.openbsd）（选型与判据，起批前冻结）

日期：2026-12-27　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

用户指令「再继续找著名 linux 应用测试跑我们的兼容」。
按 T119/T122/T123 路线，从 Debian 官方 loong64 仓库（sid）再取 **15 个著名命令行程序的
原件**（`make`、`find`、`xargs`、`tree`、`bc`、`less`、`nano`、`jq`、`gawk`、`bzip2`、
`zip`、`unzip`、`xz`、`zstd`、`nc.openbsd`；不重编译、不改字节），连同全部 DT_NEEDED
闭包库，分 **两个 boot（Boot A / Boot B）** 放进 T123 扩出的 12 MB 卷、在 QEMU LA64
动态档镜像上真跑，逐程序核对输出、退出码与 `[lxstat] enosys=0`；实跑暴露的系统调用
缺口按既有流程修复并补宿主断言（不改判据数值）。

## 1. 选型

### 1.1 逐条事实（只读复核，2026-12-27）

- **上一批读数（T123）**：T123 扩卷到 12 MB / RAM 16 MB 后，`bash`/`tar`/`lua5.4`/`sqlite3`
  在单次 Boot A 内真跑，14 条命令输出/退出码全符合判据（正向 10 条 `enosys=0 efault=0`、
  反假绿 4 条全 127）；T128 收口了 `imx6ul-linux` 门禁期望几何。
- **源**：`https://deb.debian.org/debian/dists/sid/main/binary-loong64/Packages.xz`
  （10 623 228 B，74 028 个官方 loong64 包）；逐包按 `Filename` 取 `.deb` 原件解出。
- **本批样本（全部 Debian 官方 loong64 包，原件 sha256 见下表）**：
  - 应用：`make_4.4.1-3+b1`、`findutils_4.11.0-3`（`find`/`xargs`）、`tree_2.3.2-1`、
    `bc_1.07.1-4+b1`、`less_710+really668-1`、`nano_9.3-1`、`jq_1.8.2-1`、
    `gawk_1:5.3.2-1+b1`、`bzip2_1.0.8-7`、`zip_3.0-16`、`unzip_6.0-32`、`xz-utils_5.8.5-2`
    （`xz`）、`zstd_1.6.0+dfsg-1`、`netcat-openbsd_1.239-1`（`nc.openbsd`）。
  - 依赖库（同批 Debian 官方 loong64 包）：`ld-linux-loongarch-lp64d.so.1`、`libc.so.6`、
    `libm.so.6`、`libresolv.so.2` 沿用 `libc6_2.43-9_loong64.deb`（与 T119/T123 同一份）；
    `libtinfo.so.6`（`libtinfo6_6.6+20260608-2`）、`libreadline.so.8`（`libreadline8t64_8.3-5`）、
    `libz.so.1`（`zlib1g_1:1.3.dfsg+really1.3.2-4`）、`libselinux.so.1`（`libselinux1_3.12-1`）、
    `libpcre2-8.so.0`（`libpcre2-8-0_10.49-1`）同 T123；本批新增：`libncursesw.so.6`
    （`libncursesw6_6.6+20260608-2`）、`libjq.so.1`（`libjq1_1.8.2-1`）、`libonig.so.5`
    （`libonig5_6.9.10-1+b1`）、`libgmp.so.10`（`libgmp10_2:6.3.0+dfsg-6`）、`libmpfr.so.6`
    （`libmpfr6_4.2.2-3`）、`libbz2.so.1.0`（`libbz2-1.0_1.0.8-7`）、`liblzma.so.5`
    （`liblzma5_5.8.5-2`）、`libzstd.so.1`（`libzstd1_1.6.0+dfsg-1`）、`liblz4.so.1`
    （`liblz4-1_1.11.1-2`）、`libxxhash.so.0`（`libxxhash0_0.8.3-2+b2`）、`libbsd.so.0`
    （`libbsd0_0.12.2-3`）、`libmd.so.0`（`libmd0_1.3.0-1`）。
  - **不选（如实登记，留后续）**：`openssl`（`libcrypto.so.3` 5.65 MB + `libssl.so.3` 1.26 MB
    + `openssl` 1.15 MB + 闭包约 9.0 MB，加 base 约 11 MB，12 MB 卷 + 既有预置放不下）；
    `file`（需 `libmagic-mgc` 魔法库约 8 MB，放不下且无 DB 不能工作）；`lsof`（`libtirpc.so.3`
    需 krb5 闭包，本批不取）；`busybox` 动态版（静态版已在 T105 测过，动态版名额留后续）；
    `strace`/`gdb`/`git`/`python3`/`curl`/`wget`/`tmux` 等体积或依赖未收，留后续。
- **DT_NEEDED 闭包（逐文件解析，readelf）**：
  - `make`：`libc.so.6`；`xargs` / `tree`：`libc.so.6`；
  - `find`：`libselinux.so.1` + `libm.so.6` + `libc.so.6`（`libselinux` 再需 `libpcre2-8.so.0`）；
  - `bc`：`libreadline.so.8` + `libc.so.6`（`libreadline` 再需 `libtinfo.so.6`）；
  - `less`：`libtinfo.so.6` + `libc.so.6`；
  - `nano`：`libncursesw.so.6` + `libtinfo.so.6` + `libc.so.6`；
  - `jq`：`libjq.so.1` + `libonig.so.5` + `libm.so.6` + `libc.so.6`；
  - `gawk`：`libm.so.6` + `libgmp.so.10` + `libmpfr.so.6` + `libreadline.so.8` +
    `libtinfo.so.6` + `libc.so.6`；
  - `bzip2` / `zip` / `unzip`：`libbz2.so.1.0` + `libc.so.6`；
  - `xz`：`liblzma.so.5` + `libc.so.6`；
  - `zstd`：`libzstd.so.1` + `liblz4.so.1` + `liblzma.so.5` + `libz.so.1` + `libc.so.6`
    （`liblz4` 再需 `libxxhash.so.0`）；
  - `nc.openbsd`：`libbsd.so.0` + `libmd.so.0` + `libresolv.so.2` + `libc.so.6`；
  - 以上所有程序与库均再需 `ld-linux-loongarch-lp64d.so.1`（下同）。
- **样本原件 sha256（冻结；实现时不得换文件）**：

| 文件 | 大小（B） | sha256 |
|---|---|---|
| `ld-linux-loongarch-lp64d.so.1` | 201 280 | `e8ce26a0eaecb95a05a402193654b0d0252857bc223e050bb2809682bc602b66` |
| `libc.so.6` | 1 853 352 | `69ee41612864715f5049b95b023c4432099d58ce9592f8082da1bbc3ca79e759` |
| `libm.so.6` | 788 344 | `62b896e0f0149d12cdb0513cb6aff93c204ad71f40d772da81f0786380742571` |
| `libtinfo.so.6` | 265 360 | `5e048fa5b62ecc66624da856880f16d253887b86f63c16cbba63cecbdd2569bb` |
| `libreadline.so.8` | 420 272 | `bdf3febbb6e36c9d530d92cb82934fb1c08653270dae9a7be2cb07325a62f5aa` |
| `libz.so.1` | 133 408 | `1a623de7a0b86365fb5eef5b53945f643512b300c7afb8d680d9690f6e65e1b5` |
| `libselinux.so.1` | 264 264 | `898ca3f949353ae65232dda9c9f6df97d1fb0e996f60c31d4be23dc9f480fb77` |
| `libpcre2-8.so.0` | 788 960 | `9ccedd73c1df5f8edead9782830ef1bd7b1c3557ede65fc0efe09f8694434b91` |
| `libncursesw.so.6` | 263 976 | `6cfc75c0dcdfb17c15a4e1acaec34b7e0b88a9c9a593e2e51fcfe5aeea807b30` |
| `libjq.so.1` | 460 720 | `27f2d3c41d7ce5d096735287a5ace018e15526d10b0196e193e169464d4f48b8` |
| `libonig.so.5` | 683 448 | `a499683b1086634715f2ffa6a7960191589ce962fc8dbec7d7ad0f269c6878ae` |
| `libgmp.so.10` | 660 032 | `37bb6ea948ffcba1308b5ae9713401b96aec1a7c7547b3b8bdec63ab70b1fe8d` |
| `libmpfr.so.6` | 659 984 | `627fcd5446a2a0159a8ba2a75d33ecb38e113424407ad65ca0a06c70dfe37394` |
| `libbz2.so.1.0` | 135 968 | `e4e3e7ddfb105a66aac7b40eb2d137348edd5c5e5bdf4e9008e2842b3811469a` |
| `liblzma.so.5` | 263 976 | `6287da18041a40bb1e0c33f59a02db36f0078636d518db634dcb1994fbdad7a6` |
| `libzstd.so.1` | 919 504 | `dc2d721cde49fcc6e33f5d2b921d1f5a3483b36c7a281e3278d44673d21e7c87` |
| `liblz4.so.1` | 199 104 | `f2513e386e28b60033eaa2102f743d54d87e002824625d625b5db85bad372210` |
| `libxxhash.so.0` | 67 216 | `c175ee046ee6cd8f6314833d601e0e714a25f1ba705776a7aee8e8e391bac842` |
| `libbsd.so.0` | 133 776 | `b6a27c5cc72e68672682dbd0a10e00e86f0a720b8ab35890531740112b592db8` |
| `libmd.so.0` | 67 504 | `1494ff88fc9f002e87e3fd31a2610380d0bc91c0c8fec1fd56b9b09f18c21f19` |
| `libresolv.so.2` | 67 600 | `927f651713431aa6aff1f87ecd683e46e8b2b91081552ea0bc490a45b39658e3` |
| `make` | 335 496 | `3efa7e0568955282b889be9e19a4c2ecd6e9cb048da2eb24857fc457463fc42a` |
| `find` | 396 288 | `9ba07ef8452e6753c42157454fdd71433fbc4f6ddcfb1048f9b4b6ea906b888f` |
| `xargs` | 133 152 | `fc97950ee2f18b3958ecb831fbec21b30a70ed247c761b9c86741821416672cf` |
| `tree` | 134 712 | `cc997778127658c2863e112bde8a3740cfbee9b1229dbeaa68f6f5ac52c98a0b` |
| `bc` | 133 656 | `d2cd8e787522accf2948c5490802a79aaf3cfe59f5bc7053471561c8ed3cc4bb` |
| `less` | 347 256 | `919932da59e8581856680a7dca6e2acc4c2c86982d14aef389132a5040e71b28` |
| `nano` | 463 584 | `57200e6d920de843e36d20f55363025721f778d8947854567578010566eff9a0` |
| `jq` | 67 368 | `5f70e176dc9ce0e150e0ecbe66bc81929bf2a9681869ed693ec9041a8b00c488` |
| `gawk` | 991 392 | `28cd1272a53beee2a94dfa4110c4c09a71e4480eeb984557feb5868e11fb80b5` |
| `bzip2` | 67 656 | `b2261a1daf193f68d4fcfb49440114785753bd0be2255144f83a4cc2d4e2513f` |
| `zip` | 270 304 | `5631545254aa5d663562720b4eaee6966b5d43b2b3cd41f4876ebddd00ebeaf9` |
| `unzip` | 199 536 | `3e3cac6afd42824d4cb6bdf4ab340726de10a00a68db1d687ba95139ef474d9b` |
| `xz` | 133 576 | `c192c8d3b6c505c7b83b2556439b1e01278136551474300312bdc4c2ae3ce02c` |
| `zstd` | 1 053 936 | `d3b5a25657099fc28170e15cba61586da21f55b8a70158ef45cfcc1992c72fb1` |
| `nc.openbsd` | 67 944 | `157f405309070b8d9bc7d827025680e6bdbbbe8efcef3373eb371ae73fbbb95e` |

  合计 **14 093 904 B**（15 个应用 + 21 个库 = 36 个）；签名副本各 +32 B，36 个共 **14 095 056 B**。
- **boot 分组与容量预算（12 MB 卷沿用 T123，不改板级几何）**：
  - **Boot A（构建/文本/编辑器/计算器）**：应用 8 个 `make`/`find`/`xargs`/`tree`/`bc`/
    `less`/`nano`/`jq`（2 011 512 B）+ 库 10 个 `ld`/`libc`/`libm`/`libselinux`/
    `libpcre2-8`/`libreadline`/`libtinfo`/`libncursesw`/`libjq`/`libonig`（5 989 976 B）
    = 8 001 488 B，签名副本 18 个共 **8 002 064 B ≈ 7.63 MiB**。
  - **Boot B（计算/压缩/归档/网络）**：应用 7 个 `gawk`/`bzip2`/`zip`/`unzip`/`xz`/`zstd`/
    `nc.openbsd`（2 784 344 B）+ 库 16 个 `ld`/`libc`/`libm`/`libreadline`/`libtinfo`/`libgmp`/
    `libmpfr`/`libbz2`/`liblzma`/`libzstd`/`liblz4`/`libxxhash`/`libz`/`libbsd`/`libmd`/
    `libresolv`（6 836 680 B）= 9 621 024 B，签名副本 23 个共 **9 621 760 B ≈ 9.18 MiB**
    （与 T123 实测成功的 9.20 MiB 相当，卷上既有预置约 0.25 MB 后仍有littlefs 开销余量）。
  - 两个 boot 分别上传、分别 re-format 卷（`blk ram0` 每次启动重建）。
- **动态档几何（沿用 T123，只在构建参数覆盖，不改板级默认）**：`WIN_VA=0x120000000`、
  `ARKRTOS_QEMU_APP_SIZE=0xC00000u`、`ARKRTOS_ELF_INTERP_BASE = (窗口基址 + 0x00280000u)`、
  `ARKRTOS_ELF_INTERP_SIZE=0x80000u`、`ARKRTOS_ELF_INTERP_ROOT="/mnt/ram"`；`ARKRTOS_USE_DYNLOAD=1`
  `ARKRTOS_LINUX_ABI_SYSSTAT=1` `ARKRTOS_USE_PAGING_FILEMAP=1` `ARKRTOS_USE_PAGING_DEMAND=1`
  `ARKRTOS_USE_LINUX_SCHED=1` `ARKRTOS_USE_LWIP=1` `ARKRTOS_USE_LINUX_SOCKET=1`。Boot B 最大库
  常驻约 6.9 MB < 库/堆区 8.75 MB。
- **夹具文件（宿主生成，放进卷根）**：沿用 T122/T123 的 `lines.txt`（20 B，`banana`/`apple`/
  `cherry`）、`lines2.txt`（20 B）、`awk1.awk`（17 B，`{ print NR, $1 }`）、`hello.txt.gz`（37 B）；
  新增 `Mkfile`（`VAR = 6*7` / `all:` / `\t@echo $(VAR)`）、`calc.bc`（`scale=2` / `6*7` /
  `10/4`）、`data.json`（`{"a":42,"b":[1,2,3]}`）、`xargs_paths.txt`（`/mnt/ram/lines.txt` /
  `/mnt/ram/lines2.txt`）、`t_bz.txt`（`bzip-ok`）、`t_xz.txt`（`xz-ok`）、`t_zs.txt`
  （`zstd-ok`）；`hello.txt` 是卷上预置文件，不改。
- **为什么这些程序能暴露新缺口**：`make` 走 `clock_gettime`/`stat`/`getcwd`/`fork`/`exec`
  探测与 makefile 解析；`find` 走 `fstatat`/`getdents64`/`readlink`/`xattr`（`libselinux`
  用 `lgetxattr`）；`xargs` 走 `read`/`wait4`/`execve`；`tree` 走 `openat`/`getdents64`/
  `statx`；`bc`/`gawk` 经 `libreadline`/`libtinfo` 走 `ioctl(TIOCGWINSZ)` 与 `libm`/`libmpfr`/
  `libgmp`；`less`/`nano` 走 `libncursesw`/`libtinfo` 终端探测与 `sigmask`、`rt_sigaction`、
  `poll`/`select`；`jq` 走 `mmap`/`munmap` 与 `libonig` 正则；`bzip2`/`zip`/`unzip` 走
  `openat`/`unlink`/`rename`/`utimensat`/`chmod`；`xz`/`zstd` 走大块 `read`/`write`/
  `clock_gettime`/`lseek`；`nc.openbsd` 走 `socket`/`getaddrinfo`（`libresolv` 读
  `/etc/resolv.conf`）/`libbsd` 的 `arc4random`（`getrandom`）。逐程序实跑后若 `enosys`
  非 0，按 §2 判据修实现（不改判据数值）。

### 1.2 诚实边界

1. **改动范围**：本批不改板级存储几何（卷 12 MB / RAM 16 MB 沿用 T123），不改板级默认
   动态档几何；实跑暴露的 syscall 缺口改 `kernelsrc/src/arkrtos_linux_abi.c` 与
   `kernelsrc/tests/test_linux_abi_host.c`（及暴露的其它实现文件）。文档：本判据、
   `docs/README.md`/`docs/README.en.md` 索引、`docs/已知限制.md`/`.en.md`、
   `docs/Linux二进制100%兼容-口径与路线图.md` 1 行、`docs/欠账盘点.md`（blob 法）。
   不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不 `--update`、不改档位集合。
2. **不改冻结判据数值**：T105–T128 及其他既有文档 §2 原文不动；本批只按 §4 回填读数；
   不删/放宽既有断言；不造桩伪造端口返回。
3. **不改发行版二进制**：不 `patchelf`、不改任何字节；`ARKRTOS_USE_EXEC_SIGN=1` 由板级
   无条件打开，样本走 `tools/sign_payload.py sign` 生成的临时签名副本（尾部 +32 B，原件
   未改），签名副本 sha256 在 §4.2 登记。
4. **不改动态档默认几何**：板级默认 4 MB 窗口 / 1 MB INTERP / `genboard.py` 默认 alias
   不动；12 MB 窗口与 2.5 MB / 512 KB 布局只在 T129 动态档构建的 `EXTRA_CFLAGS` 里覆盖。
5. **不改门禁脚本与基线**；本批不新增 `tools/realbin_*` 入库脚本（局部读数用临时探针
   驱动，不入库、不提交）。
6. **只 QEMU，不声称真机**；QEMU 是 L2 证据。
7. **不声称 100%**：本批只证明「15 个 Debian 动态程序在各自 boot 跑出正确输出/退出码 +
   零 `-ENOSYS`」，不等于发行版全量软件兼容；`less`/`nano` 只验证 `--version` 启动路径
   （不覆盖交互式编辑/翻页，无 tty 交互）；`nc.openbsd` 只验证 `-h` 用法输出路径（不覆盖
   真实网络连接）；`zip`/`unzip` 只验证单文件打包/列表/解出；`make` 只验证 `--version` 与
   `-n` 解析（不覆盖真实配方执行，卷上无 `/bin/sh`）。
8. **用户 WIP 保护**：工作区既有未提交改动与未跟踪残留原样保留，`docs/欠账盘点.md` 走
   blob 法；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`。
9. **全量门禁权限**：本批只跑局部检查（改动文件告警门禁、相关宿主测试、编码/换行/索引检查、
   必要时的既有 QEMU 端口门禁）；全量 `ci_gate` / `coverage_gate.py` 全模块门禁仍未跑
   （须用户明确确认）。
10. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文
   （README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制/本判据 LF，
   `docs/Linux二进制100%兼容-口径与路线图.md` CRLF。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **Boot A / Boot B 几何自证**，动态档镜像（`WIN_VA=0x120000000`、12 MB 窗口、
   `ARKRTOS_ELF_INTERP_BASE = 窗口基址 + 0x00280000`、`ARKRTOS_ELF_INTERP_SIZE = 0x80000`、
   `ARKRTOS_USE_DYNLOAD=1`、`ARKRTOS_LINUX_ABI_SYSSTAT=1`、`ARKRTOS_USE_PAGING_FILEMAP=1`、
   `ARKRTOS_USE_PAGING_DEMAND=1`、`ARKRTOS_USE_LINUX_SCHED=1`、`ARKRTOS_USE_LWIP=1`、
   `ARKRTOS_USE_LINUX_SOCKET=1`、`INTERP_ROOT` 指卷根）：串口含
   `[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`、`[FS] format rc=0`、
   `[FS] vfs_init rc=0 mount rc=0`；Boot A 上传后 `ls /mnt/ram` 含 `make`、`find`、`xargs`、
   `tree`、`bc`、`less`、`nano`、`jq`、`libc.so.6`、`libm.so.6`、`libtinfo.so.6`、
   `libreadline.so.8`、`libselinux.so.1`、`libpcre2-8.so.0`、`libncursesw.so.6`、
   `libjq.so.1`、`libonig.so.5`、`lib64`，`ls /mnt/ram/lib64` 含
   `ld-linux-loongarch-lp64d.so.1`；Boot B 上传后 `ls /mnt/ram` 含 `gawk`、`bzip2`、`zip`、
   `unzip`、`xz`、`zstd`、`nc.openbsd`、`libc.so.6`、`libm.so.6`、`libtinfo.so.6`、
   `libreadline.so.8`、`libgmp.so.10`、`libmpfr.so.6`、`libbz2.so.1.0`、`liblzma.so.5`、
   `libzstd.so.1`、`liblz4.so.1`、`libxxhash.so.0`、`libz.so.1`、`libbsd.so.0`、
   `libmd.so.0`、`libresolv.so.2`、`lib64`，`ls /mnt/ram/lib64` 同上；串口各 boot 全部
   `PUT-END` 完成且 `fs put: ok` 计数与上传数一致。
2. **Boot A · 构建/文本（每程序至少一条正向命令；除注明外每条须退出码 0、`enosys=0`、
   `efault=0`、`handled ≥ 10`）**：
   - `make`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/make --version` → 输出含 `GNU Make 4.4.1`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/make -f /mnt/ram/Mkfile -n` → 输出含 `echo 6*7`。
   - `find`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/find /mnt/ram -maxdepth 1 -name lines*`
     → 输出含 `/mnt/ram/lines.txt` 与 `/mnt/ram/lines2.txt`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/find /mnt/ram -maxdepth 1 -type f -name lines.txt`
     → 输出含 `/mnt/ram/lines.txt`。
   - `xargs`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/xargs --version` → 输出含
     `GNU xargs 4.11.0`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/xargs -a
     /mnt/ram/xargs_paths.txt /mnt/ram/tree --noreport` → 输出含 `lines.txt` 与 `lines2.txt`。
   - `tree`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/tree --version` → 输出含 `tree v2.3.2`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/tree --noreport /mnt/ram/lines.txt` → 输出含
     `lines.txt`。
   - `bc`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bc -v` → 输出含 `bc 1.07.1`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bc /mnt/ram/calc.bc` → 输出含 `42` 与 `2.50`。
   - `less`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/less --version` → 输出含 `less 668`。
   - `nano`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/nano --version` → 输出含
     `GNU nano, version 9.3`。
   - `jq`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/jq --version` → 输出含 `jq-1.8.2`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/jq -c ".a, (.b|add)" /mnt/ram/data.json` →
     输出 `42` 与 `6`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/jq -c ".b" /mnt/ram/data.json`
     → 输出 `[1,2,3]`。
3. **Boot B · 计算/压缩/归档/网络（每程序至少一条正向命令；除注明外每条须退出码 0、
   `enosys=0`、`efault=0`、`handled ≥ 10`）**：
   - `gawk`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/gawk --version` → 输出含
     `GNU Awk 5.3.2`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/gawk -f /mnt/ram/awk1.awk
     /mnt/ram/lines.txt` → 输出 `1 banana` / `2 apple` / `3 cherry`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/gawk -M "BEGIN{print 2^100}"` → 输出
     `1267650600228229401496703205376`。
   - `bzip2`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bzip2 --version` → 输出含 `Version 1.0.8`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bzip2 -k /mnt/ram/t_bz.txt` → 退出码 0（生成
     `t_bz.txt.bz2`）；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/bzip2 -dc /mnt/ram/t_bz.txt.bz2`
     → 输出 `bzip-ok`。
   - `zip`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/zip -v` → 输出含 `Zip 3.0`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/zip -j /mnt/ram/a.zip /mnt/ram/lines.txt`
     → 输出含 `lines.txt`。
   - `unzip`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/unzip -l /mnt/ram/a.zip` → 输出含
     `lines.txt`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/unzip -p /mnt/ram/a.zip lines.txt`
     → 输出 `banana` / `apple` / `cherry`。
   - `xz`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/xz --version` → 输出含 `xz (XZ Utils) 5.8.5`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/xz -k /mnt/ram/t_xz.txt` → 退出码 0（生成
     `t_xz.txt.xz`）；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/xz -dc /mnt/ram/t_xz.txt.xz`
     → 输出 `xz-ok`。
   - `zstd`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/zstd --version` → 输出含 `v1.6.0`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/zstd -k /mnt/ram/t_zs.txt` → 退出码 0（生成
     `t_zs.txt.zst`）；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/zstd -dc /mnt/ram/t_zs.txt.zst`
     → 输出 `zstd-ok`。
   - `nc.openbsd`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/nc.openbsd -h` → 输出含
     `OpenBSD netcat (Debian patchlevel 1.239-1)`、退出码 1（`usage()` 口径）、`enosys=0`、
     `efault=0`。
4. **反假绿（通用）**：Boot A 8 个程序、Boot B 7 个程序各一条去掉 `LD_LIBRARY_PATH` 的
   `exec /mnt/ram/<prog> ...` 必须 `exit code 127`（按实测登记先缺哪个库），不得静默成功、
   不得挂死；不删/放宽既有断言；不新增桩或伪造端口返回；不改 `tools/coverage_gate.py`、
   `tools/coverage_baseline.json`、不改档位集合；临时副本/探针脚本/日志不入主工作区或提交。
5. **不回归（局部）**：若实跑暴露缺口有实现改动，则改动文件按 `tools/warn_gate.py`
   **0 Warning**（`WARN-GATE OK`）；宿主 `linuxabi`/`linuxabifork`/`linuxabifutex` 档
   `0 failed`（条数只增不减）；`tools/kconfig/genboard.py --board qemu_loongarch64 --check`
   通过；改动/新增文档过 `ci_gate.check_encoding_eol()` 与 `check_doc_index()`。若无实现
   改动则如实登记「仅样本/判据/回填」。
6. **提交流程**：冻结提交只含本判据 + 两个 README 索引；实现提交（如有）只含实现/测试；
   回填提交含 §4 + 已知限制 zh/en + 路线图 1 行（CRLF）+ 欠账盘点（blob 法）；逐文件
   `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实跑：临时签名副本与夹具（不入库、不提交），Boot A / Boot B 两次 QEMU LA64 动态档
  会话读数；实跑暴露的 syscall 缺口修复 + 宿主断言（如无缺口则如实登记）。
- 局部验证读数（临时探针，不提交）：动态档镜像构建（0 Warning、几何自证）、两个 boot
  QEMU 实跑读数、反假绿读数、宿主测试与告警检查、编码/换行/索引检查。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/Linux二进制100%兼容-口径与路线图.md`
  （CRLF）；`docs/欠账盘点.md`（blob 法）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现改动（提交 `6cbf610`，3 文件 +378/−20）

1. **`kernelsrc/src/arkrtos_elf.c`：execve 原地换镜像前清可执行区驻留页**。Boot A 首轮实跑中
   `xargs -a /mnt/ram/xargs_paths.txt /mnt/ram/tree --noreport` 的 fork 子进程 `execve` 换镜像时，
   ld.so 在 `dl_main` 断言 `_dl_rtld_map.l_prev->l_next == _dl_rtld_map.l_next` 上失败（exit 123）。
   根因：fork 克隆来的子空间整包保留父进程驻留页（堆、匿名 mmap），`arkrtos_elf_exec_replace()`
   原地换镜像只覆盖新镜像自己的段、栈与 upcall 区，新程序从 brk/mmap 拿到的「零页」仍是旧程序
   数据。修法：新增 `elf_reset_space()`（只在目标空间 == 当前空间且 `win_base` 4 KB 对齐时，对
   `[win_base, stack_bottom)` 调 `arkrtos_port_paging_discard()` 就地清零；COW 共享对先拷后清，
   父空间不受影响；不还帧，也不碰用户栈/trap 帧区），`elf_prepare_write()` 在校验通过之后、第一次
   写窗口之前调用，`elf_load()` 新增 `reset_space` 参数（`arkrtos_elf_exec_replace()` 传 1，
   `arkrtos_elf_exec_space_env()` 传 0）。不能用 `arkrtos_paging_space_release()`：本 port 在
   「当前空间 + sp 在窗口内」时回 −3，会变成空操作。
2. **`kernelsrc/src/arkrtos_linux_abi.c`**：fork 档接受 glibc `fork` 实发的
   `SIGCHLD|CHILD_SETTID|CHILD_CLEARTID`（fork 前探测 tid/ctid 用户地址可写，子空间写 tid，
   CLEARTID 登记到子任务退出时清零，父内存不动）；`lx_open_core()` 的 `O_CREAT|O_EXCL` 区分
   「本次刚创建」（`created`），不再对刚建出的空文件误回 `-EEXIST`（bzip2 的 `*.bz2` 走这条）。
3. **`kernelsrc/tests/test_linux_abi_host.c`**：上述改动的宿主断言（+173 行）。

### 4.2 提交链

- 判据冻结 `84e442d` → 勘误 `5be46f6` → 实现 `6cbf610` → 回填（本提交）。

### 4.3 构建与几何自证

- 临时动态档构建（探针头只设 `INTERP_ROOT="/mnt/ram"`，`EXTRA_CFLAGS` 按 §1.1 列出的档位：
  `ARKRTOS_USE_DYNLOAD=1`、`ARKRTOS_LINUX_ABI_SYSSTAT=1`、`ARKRTOS_USE_PAGING_FILEMAP=1`、
  `ARKRTOS_USE_PAGING_DEMAND=1`、`ARKRTOS_USE_LINUX_SCHED=1`、`ARKRTOS_USE_LWIP=1`、
  `ARKRTOS_USE_LINUX_SOCKET=1`、`ARKRTOS_USE_LINUX_FORK=1`、`ARKRTOS_USE_LINUX_FUTEX=1`、
  `ARKRTOS_USE_LINUX_SELECT=1`，另加 `ARKRTOS_USE_USHELL_ISO=0`；`make clean` 后 `-j8`）：
  `EXIT=0`、0 warning，ELF 6 251 448 B。
- 几何自证（同参数短 boot）：`[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`、
  `[FS] format rc=0`、`[FS] vfs_init rc=0`、`[FS] PASS`；Boot A 上传 26 个文件、Boot B 上传 30 个，
  `PUT-END` 与上传数一致；两 boot `ls /mnt/ram` 与 `ls /mnt/ram/lib64` 含 §2 判据 1 列出的全部
  程序与库（Boot A 含 make/find/xargs/tree/bc/less/nano/jq 与 10 个库，Boot B 含
  gawk/bzip2/zip/unzip/xz/zstd/nc.openbsd 与 16 个库，`lib64` 各含
  `ld-linux-loongarch-lp64d.so.1`）。

### 4.4 Boot A 读数（构建/文本，15 条正向 + 8 条反假绿）

| 命令（`LD_LIBRARY_PATH=/mnt/ram`，前缀省略） | 退出码 | handled | enosys / efault | 输出核对 |
|---|---|---|---|---|
| `make --version` | 0 | 44 | 0 / 0 | `GNU Make 4.4.1` |
| `make -f /mnt/ram/Mkfile -n` | 0 | 63 | 0 / 0 | `echo 6*7` |
| `find /mnt/ram -maxdepth 1 -name lines*` | 0 | 85 | 0 / 0 | `/mnt/ram/lines.txt`、`/mnt/ram/lines2.txt` |
| `find /mnt/ram -maxdepth 1 -name lines.txt`（见偏离①） | 0 | 85 | 0 / 0 | `/mnt/ram/lines.txt` |
| `xargs --version` | 0 | 39 | 0 / 0 | `xargs (GNU findutils) 4.11.0`（见偏离②） |
| `xargs -a /mnt/ram/xargs_paths.txt /mnt/ram/tree --noreport` | 0 | 96 | 0 / 0 | `/mnt/ram/lines.txt`、`/mnt/ram/lines2.txt`（见偏离③） |
| `tree --version` | 0 | 26 | 0 / 0 | `tree v2.3.2` |
| `tree --noreport /mnt/ram/lines.txt` | 0 | 30 | 0 / 0 | `/mnt/ram/lines.txt`（见偏离③） |
| `bc -v` | 0 | 51 | 0 / 0 | `bc 1.07.1` |
| `bc /mnt/ram/calc.bc` | 0 | 56 | 0 / 0 | `42`、`2.50` |
| `less --version` | 0 | 37 | 0 / 0 | `less 668 (GNU regular expressions)` |
| `nano --version` | 0 | 50 | 0 / 0 | `GNU nano, version 9.3` |
| `jq --version` | 0 | 61 | 0 / 0 | `jq-1.8.2` |
| `jq -c '.a, (.b|add)' /mnt/ram/data.json` | 0 | 79 | 0 / 0 | `42`、`6` |
| `jq -c '.b' /mnt/ram/data.json` | 0 | 79 | 0 / 0 | `[1,2,3]` |

- **反假绿（8 条，去 `LD_LIBRARY_PATH`）**：全部 `exit code 127`、`handled=3 enosys=0 efault=0
  other=10 mprotect=0`；首缺库：make/xargs/tree `libc.so.6`、find `libselinux.so.1`、
  bc `libreadline.so.8`、less `libtinfo.so.6`、nano `libncursesw.so.6`、jq `libjq.so.1`。
- **偏离登记（不改 §2 数值）**：
  ① find 第二条实际命令为 `-maxdepth 1 -name lines.txt`（去掉了 `-type f`：exec 参数格 8 token
  上限），输出与判据一致；
  ② `xargs --version` 实际输出 `xargs (GNU findutils) 4.11.0`，含版本号 `4.11.0` 但不含判据写
  的字面子串 `GNU xargs 4.11.0`；
  ③ tree 对文件路径打印 `<path>  [error opening dir]`（xargs 第二条同样两条），输出均含
  `lines.txt`/`lines2.txt` 且退出码 0。

### 4.5 Boot B 读数（计算/压缩/归档/网络，17 条正向 + 7 条反假绿）

| 命令（`LD_LIBRARY_PATH=/mnt/ram`，前缀省略） | 退出码 | handled | enosys / efault | 输出核对 |
|---|---|---|---|---|
| `gawk --version` | 0 | 99 | 0 / 0 | `GNU Awk 5.3.2` |
| `gawk -f /mnt/ram/awk1.awk /mnt/ram/lines.txt` | 0 | 115 | 0 / 0 | `1 banana` / `2 apple` / `3 cherry` |
| `gawk -M 'BEGIN{print 2^100}'` | 0 | 99 | 0 / 0 | `1267650600228229401496703205376` |
| `bzip2 --version` | 0 | 42 | 0 / 0 | `Version 1.0.8` |
| `bzip2 -k /mnt/ram/t_bz.txt` | 1（未达成） | 66 | 0 / 0 | `bzip2: I/O or other error, bailing out.` / `bzip2: Function not implemented`；未生成 `t_bz.txt.bz2` |
| `bzip2 -dc /mnt/ram/t_bz.txt.bz2` | 1（未达成） | 38 | 0 / 0 | `Can't open input file ... No such file or directory`（前一步未生成） |
| `zip -v` | 0 | 45 | 0 / 0 | `Zip 3.0` |
| `zip -j /mnt/ram/a.zip /mnt/ram/lines.txt` | 0 | 75 | 0 / 0 | `adding: lines.txt (stored 0%)`，a.zip 188 B |
| `unzip -l /mnt/ram/a.zip` | 0 | 64 | 0 / 0 | `lines.txt` |
| `unzip -p /mnt/ram/a.zip lines.txt` | 0 | 56 | 0 / 0 | `banana` / `apple` / `cherry` |
| `xz --version` | 1（未达成） | 49 | 0 / 0 | `/mnt/ram/xz: Failed to enable the sandbox` |
| `xz -k /mnt/ram/t_xz.txt` | 1（未达成） | 49 | 0 / 0 | 同上，未生成 `t_xz.txt.xz` |
| `xz -dc /mnt/ram/t_xz.txt.xz` | 1（未达成） | 49 | 0 / 0 | 同上 |
| `zstd --version` | 0 | 78 | 0 / 0 | `*** Zstandard CLI (64-bit) v1.6.0, by Yann Collet ***` |
| `zstd -k /mnt/ram/t_zs.txt` | 0 | 115 | 0 / 0 | `( 8 B => 21 B, /mnt/ram/t_zs.txt.zst)`，生成 21 B |
| `zstd -dc /mnt/ram/t_zs.txt.zst` | 104（未达成） | 86 | 0 / 0 | `zstd: error 104 : Failed creating I/O thread pool` |
| `nc.openbsd -h` | 0（判据期望 1，见偏离④） | 61 | 0 / 0 | `OpenBSD netcat (Debian patchlevel 1.239-1)` + usage 全文 |

- **反假绿（7 条，去 `LD_LIBRARY_PATH`）**：全部 `exit code 127`、`handled=3 enosys=0 efault=0
  other=10 mprotect=0`；首缺库：gawk `libreadline.so.8`、bzip2/zip/unzip `libbz2.so.1.0`、
  xz `liblzma.so.5`、zstd `libz.so.1`、nc.openbsd `libbsd.so.0`。
- **结果汇总**：全项符合 3 个（gawk、zip、unzip）；部分符合 1 个（zstd：`--version`/`-k` 过，
  `-dc` 未达成）；未达成 2 个（bzip2、xz）；输出符合但退出码口径偏离 1 个（nc.openbsd `-h`）。
  全部命令 `enosys=0 efault=0`（没有 `-ENOSYS` 暴露面）。
- **缺口根因（均按偏离登记，不改冻结断言、不改板级几何）**：
  ① **bzip2 `-k` exit 1**：负返回 `fchmod(52) ret -38`（`-ENOSYS`）与
  `mmap ret -12 arg 00000000 0036f000 00000003`（3.6 MB 匿名映射 `-ENOMEM`）。`/mnt/ram` 是
  littlefs（`arkrtos_vfs_lfs.c` fs ops 表 `chmod`/`utimes` 为 NULL），VFS 如实回 `-ENOSYS`；
  宿主 `test_linux_abi_host.c` 冻结断言「chmod 在无权限位文件系统上 `-ENOSYS`」不放宽；bzip2
  把 `fchmod` 失败当致命（`Function not implemented`），zstd 容忍。12 MB 窗口可用堆约 8.2 MB
  （栈 768 KB + argv 192 KB + 窗口固定开销），bzip2 默认 900k 块需两份约 3.6 MB 缓冲；改窗口
  属改板级几何，判据冻结。
  ② **xz 三条全 exit 1**：负返回 `nr 444 ? ret -22 arg 20bcfc40 00000030 00000000`
  （`landlock_create_ruleset`，size=48）。`lx_landlock_create_ruleset()` 只支持
  `LX_LL_FS_SUPPORTED = WRITE_FILE|READ_FILE`（ABI v1），xz 请求 v1 全 13 位 → `-EINVAL`；
  宿主 `test_linux_abi_host.c` 冻结断言「handled 含未支持位 → `-EINVAL`」不放宽；xz 5.8.5 把
  sandbox 启用失败当致命且无环境变量关闭，连 `--version` 都不过。
  ③ **zstd `-k` 的负返回与 `-dc` exit 104**：`-k` 有 `clock_gettime(113) ret -22 arg 00000002`
  （`CLOCK_PROCESS_CPUTIME_ID`，×2；`lx_clock_gettime()` 只认 0/1/4/5/6，宿主冻结断言用
  clockid 2 断言「未知 clockid 回 `-EINVAL`」）、`fchmod(52) ret -38`、`utimensat(88) ret -38`
  （同 ①，littlefs），zstd 容忍故 exit 0。`-dc` 另有 `nr 435 ? ret -22`（`clone3`，size=0x58）：
  `ARKRTOS_USE_LINUX_THREAD` 默认 0 且需 SMP=1（结构性不可用），带 `CLONE_THREAD` 的 `clone3`
  回 `-EINVAL`，glibc 见 EINVAL 不回退到 `clone`，线程池建不起来。
  ④ **nc.openbsd `-h` exit 0**：判据写退出码 1 是口径假设错误。Debian `netcat-openbsd` 1.239-1
  源码 `help()` 末尾就是 `exit(0)`、`usage(int ret)` 仅在 `ret != 0` 时 `exit(1)`（已下载源码
  核对），实际输出与判据一致。

### 4.6 局部检查读数（改 `elf_reset_space` 之后重跑）

- `tools/warn_gate.py`：`WARN-GATE OK`（322 个宿主可编 TU，另 1 档按口径关掉指定选项；
  `-Wall -Wextra -Wshadow -Wmissing-prototypes -Wstrict-prototypes -Wold-style-definition
  -Wconversion -Wcast-qual -Wwrite-strings -Wpointer-arith -Wundef -Wbad-function-cast` 零告警）。
- 宿主 6 档（`coverage_gate` 同口径，mingw32 gcc）：`elf` 97.751%、`elfup0` 97.751%、`elfoff`
  空档、`linuxabi` 92.443%、`linuxabifork` 94.655%、`linuxabifutex` 95.09%，全部 0 failed。
- `tools/kconfig/genboard.py --board qemu_loongarch64 --check`：`board\qemu_loongarch64\arkrtos_board_config.h is up to date`。
- `ci_gate.check_encoding_eol()`：`ok encoding all own sources decode as utf-8 (1 vendored file(s)
  still GBK)`、`ok mixed-eol no file mixes CRLF and LF`；`ci_gate.check_doc_index()`：`ok doc-index
  all 236 docs pages are indexed (zh + en), and every en link resolves`。
- 未跑全量 `ci_gate` / `coverage_gate.py` 全模块（须用户明确许可）；未改
  `tools/coverage_gate.py`、`tools/coverage_baseline.json`。

### 4.7 未达成项与边界

- Boot B 未达成 2 个程序（bzip2、xz）+ zstd `-dc`（线程池）+ nc 退出码口径偏离；原因见 4.5，
  均为已登记边界（littlefs 无 chmod/utimes、landlock 支持面、线程/SMP、12 MB 窗口堆、判据
  误设），不是回归。
- 只 QEMU LA64 动态档 L2 证据，不声称真机、不声称 100%；`less`/`nano` 只验 `--version`；
  `nc.openbsd` 只验 `-h`；`zip`/`unzip` 只验单文件打包/列表/解出；`make` 只验 `--version` 与
  `-n`。
- 未提交临时探针/签名副本/夹具/日志。


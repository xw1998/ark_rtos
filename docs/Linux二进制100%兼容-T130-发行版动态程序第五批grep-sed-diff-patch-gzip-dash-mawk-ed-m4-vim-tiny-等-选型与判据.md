# T130：发行版动态程序第五批（grep / sed / diff / patch / gzip / dash / mawk / ed / m4 / vim.tiny / cpio / dc / busybox / strace / lz4 / pigz / units）（选型与判据，起批前冻结）

日期：2026-12-27　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

用户指令「继续找著名 linux 应用测试跑我们的兼容」。
按 T119/T122/T123/T129 路线，从 Debian 官方 loong64 仓库（sid）再取 **17 个著名命令行程序的
原件**（`grep`、`sed`、`diff`、`patch`、`gzip`、`dash`、`mawk`、`ed`、`m4`、`vim.tiny`、
`cpio`、`dc`、`busybox`、`strace`、`lz4`、`pigz`、`units`；不重编译、不改字节），连同全部
DT_NEEDED 闭包库，分 **两个 boot（Boot A / Boot B）** 放进 T123 扩出的 12 MB 卷、在 QEMU LA64
动态档镜像上真跑，逐程序核对输出、退出码与 `[lxstat] enosys=0`；实跑暴露的系统调用缺口按既有
流程修复并补宿主断言（不改判据数值）。

## 1. 选型

### 1.1 逐条事实（只读复核，2026-12-27）

- **上一批读数（T129）**：T129 在 12 MB 卷 / 16 MB RAM / 12 MB 窗口动态档下，Boot A 15 条正向
  命令全 exit 0、8 条反假绿全 127；Boot B gawk/zip/unzip 全过、zstd 2/3、bzip2/xz 未达成、
  `nc.openbsd -h` 退出码偏离；实现提交 `6cbf610`，回填 `67ee03f`。
- **源**：`https://deb.debian.org/debian/dists/sid/main/binary-loong64/Packages.xz`
  （沿用 T129 同批 sid 索引，74 028 个官方 loong64 包）；逐包按 `Filename` 取 `.deb` 原件解出。
- **本批样本（全部 Debian 官方 loong64 包，原件 sha256 见下表）**：
  - 应用：`grep_3.12-1+b1`、`sed_4.9-3`、`diffutils_1:3.12-1+b1`（`diff`）、`patch_2.8.1-1`、
    `gzip_1.14-1`、`dash_0.5.12-13`、`mawk_1.3.4.20260302-2`、`ed_1.22.5-1`、`m4_1.4.21-1`、
    `vim-tiny_2:9.2.1479-2`（`vim.tiny`）、`cpio_2.15+dfsg-3`、`dc_1.07.1-4+b1`、
    `busybox_1:1.38.0-3+b3`、`strace_7.3+ds-1`、`lz4_1.11.1-2`、`pigz_2.8-2`、`units_2.27-1`。
  - 依赖库（同批 Debian 官方 loong64 包）：`ld-linux-loongarch-lp64d.so.1`、`libc.so.6`、
    `libm.so.6`、`libresolv.so.2` 沿用 `libc6_2.43-9_loong64.deb`（与 T119/T123/T129 同一份）；
    `libtinfo.so.6`（`libtinfo6_6.6+20260608-2`）、`libreadline.so.8`（`libreadline8t64_8.3-5`）、
    `libz.so.1`（`zlib1g_1:1.3.dfsg+really1.3.2-4`）、`libselinux.so.1`（`libselinux1_3.12-1`）、
    `libpcre2-8.so.0`（`libpcre2-8-0_10.49-1`）、`libacl.so.1`（`libacl1_2.4.0-2`）同 T123；
    `libncursesw.so.6`（`libncursesw6_6.6+20260608-2`）、`liblz4.so.1`（`liblz4-1_1.11.1-2`）、
    `libxxhash.so.0`（`libxxhash0_0.8.3-2+b2`）同 T129；本批新增：`libzopfli.so.1`
    （`libzopfli1_1.0.3-3+b1`）。
  - **不选（如实登记，留后续）**：`procps`（`ps`/`free` 经 `libproc2.so.1` 再需
    `libsystemd.so.0` 1.45 MB，且运行依赖 `/proc` 文件系统，本批不取）；`file`（需
    `libmagic-mgc` 魔法库约 8 MB，放不下且无 DB 不能工作）；`openssl`（闭包约 9.0 MB，放不下）；
    `lsof`（`libtirpc`/krb5 闭包，未收）；`coreutils`（整包 3.29 MB，单程序可留后续）；
    `strace` 之外的 `gdb`/`git`/`python3`/`curl`/`wget`/`tmux` 等体积或依赖未收，留后续；
    `dos2unix`/`time`/`htop` 等留后续。T129 留后续的 `busybox` 动态版本批已选。
- **DT_NEEDED 闭包（逐文件解析，readelf）**：
  - `grep`：`libpcre2-8.so.0` + `libc.so.6`；
  - `sed`：`libselinux.so.1` + `libacl.so.1` + `libc.so.6`（`libselinux` 再需 `libpcre2-8.so.0`）；
  - `diff` / `patch` / `gzip` / `dash` / `ed` / `m4`：`libc.so.6`；
  - `mawk`：`libm.so.6` + `libc.so.6`；
  - `vim.tiny`：`libtinfo.so.6` + `libselinux.so.1` + `libacl.so.1` + `libm.so.6` + `libc.so.6`
    （`libselinux` 再需 `libpcre2-8.so.0`）；
  - `cpio` / `dc`：`libc.so.6`；
  - `busybox`：`libresolv.so.2` + `libc.so.6`；
  - `strace`：`libc.so.6`；
  - `lz4`：`liblz4.so.1` + `libxxhash.so.0` + `libc.so.6`；
  - `pigz`：`libzopfli.so.1` + `libz.so.1` + `libm.so.6` + `libc.so.6`；
  - `units`：`libreadline.so.8` + `libm.so.6` + `libc.so.6`（`libreadline` 再需 `libtinfo.so.6`）；
  - 以上所有程序与库均再需 `ld-linux-loongarch-lp64d.so.1`（下同）。
- **样本原件 sha256（冻结；实现时不得换文件）**：

| 文件 | 大小（B） | sha256 |
|---|---|---|
| `ld-linux-loongarch-lp64d.so.1` | 201 280 | `e8ce26a0eaecb95a05a402193654b0d0252857bc223e050bb2809682bc602b66` |
| `libc.so.6` | 1 853 352 | `69ee41612864715f5049b95b023c4432099d58ce9592f8082da1bbc3ca79e759` |
| `libm.so.6` | 788 344 | `62b896e0f0149d12cdb0513cb6aff93c204ad71f40d772da81f0786380742571` |
| `libtinfo.so.6` | 265 360 | `5e048fa5b62ecc66624da856880f16d253887b86f63c16cbba63cecbdd2569bb` |
| `libselinux.so.1` | 264 264 | `898ca3f949353ae65232dda9c9f6df97d1fb0e996f60c31d4be23dc9f480fb77` |
| `libpcre2-8.so.0` | 788 960 | `9ccedd73c1df5f8edead9782830ef1bd7b1c3557ede65fc0efe09f8694434b91` |
| `libacl.so.1` | 67 296 | `7e611edd0838ea927f817c74bc732f3eed8a1341b6f391d51620640b76403af7` |
| `libncursesw.so.6` | 263 976 | `6cfc75c0dcdfb17c15a4e1acaec34b7e0b88a9c9a593e2e51fcfe5aeea807b30` |
| `libreadline.so.8` | 420 272 | `bdf3febbb6e36c9d530d92cb82934fb1c08653270dae9a7be2cb07325a62f5aa` |
| `libz.so.1` | 133 408 | `1a623de7a0b86365fb5eef5b53945f643512b300c7afb8d680d9690f6e65e1b5` |
| `libzopfli.so.1` | 67 856 | `3bb38eee864671a8531746a085fd1d28f8423941533b66117f79b2d2850e2faf` |
| `liblz4.so.1` | 199 104 | `f2513e386e28b60033eaa2102f743d54d87e002824625d625b5db85bad372210` |
| `libxxhash.so.0` | 67 216 | `c175ee046ee6cd8f6314833d601e0e714a25f1ba705776a7aee8e8e391bac842` |
| `libresolv.so.2` | 67 600 | `927f651713431aa6aff1f87ecd683e46e8b2b91081552ea0bc490a45b39658e3` |
| `grep` | 264 344 | `16d9c1e865e0752a6db365c1943c3e9eaef3e2a2fc84b747f995db525ec99fb9` |
| `sed` | 199 888 | `219143db7e2f7c8fd7a8642ffe71d47d3428ae612af11bef34c3e53449f4e0f9` |
| `diff` | 199 944 | `144fc9c5dfc2613ec8670e69db00fd1f0c43f2de46f5f551855818d7b5ffc93b` |
| `patch` | 199 944 | `da585d0a93edbc1325a44e8c404884b7765a24a8ff91c8e8b91eedcbfd39b7df` |
| `gzip` | 133 952 | `8e53b74258b3f2f2a74f52efcdbd43c22f72834c6bbecd41c11cbe50ba7ecbc5` |
| `dash` | 199 096 | `def3f8a3839c5c8aa082b584491157482e1839ee21e3c7f5f85e8597cb6cc2c6` |
| `mawk` | 199 096 | `512639fa169862136820848eb730b7d47971c2c518773687f7c2dbc2450276a1` |
| `ed` | 67 840 | `53b9bcb6ffbe73092070a28a6f49d1381b738aa92a67fc1a17ba5de6a62aab45` |
| `m4` | 265 480 | `f00067c063f0fa5efdf0a9158bfd9c5b7db26360c82d3bd6291345be6430bbb3` |
| `vim.tiny` | 2 080 832 | `dad81abb97df92d04d6036d85c254e6309df4b1b6d98d0d2c61d94de765dd253` |
| `cpio` | 203 472 | `d1d1c17a2220401d857ea5ecfcf087b97839c5bda9c5e587d4ade3047f9ac760` |
| `dc` | 67 536 | `b71968be1172c94dffdd24d8b8ffa0a1945413d20fc2c7a47db470cbcc4db6c7` |
| `busybox` | 985 656 | `0b7d4440b1cc96400df6f7384fd9a697e08434bb72967c9e459c513930f20815` |
| `strace` | 1 706 296 | `7607efa85fb896ec86fa9f8c2ce5730191882f4e1e9f7a292a26446f651e2d16` |
| `lz4` | 136 016 | `4f0ac2edd3df73af2d22f3b1efba0c0dacb0b45852d492babd2f6f270eec531c` |
| `pigz` | 133 168 | `210eb0595e1fdfe887bd34222acafbb327618836cacc4dcb0258bf410a99d6ef` |
| `units` | 136 280 | `bce114ea58a89aa98a69389bdf0d07256cd387cfee21fa4eab955658b4eda913` |

  合计 **12 627 128 B**（17 个应用 + 14 个库 = 31 个）；签名副本各 +32 B，31 个共 **12 628 120 B**。
- **boot 分组与容量预算（12 MB 卷沿用 T123，不改板级几何）**：
  - **Boot A（文本/Shell/构建）**：应用 9 个 `grep`/`sed`/`diff`/`patch`/`gzip`/`dash`/
    `mawk`/`m4`/`vim.tiny`（3 742 576 B）+ 库 8 个 `ld`/`libc`/`libm`/`libtinfo`/
    `libselinux`/`libpcre2-8`/`libacl`/`libncursesw`（4 492 832 B）= 8 235 408 B，签名副本
    17 个共 **8 235 952 B ≈ 7.85 MiB**。
  - **Boot B（编辑器/归档/计算/系统/调试/压缩）**：应用 8 个 `ed`/`cpio`/`dc`/`busybox`/
    `strace`/`lz4`/`pigz`/`units`（3 436 264 B）+ 库 10 个 `ld`/`libc`/`libm`/`libtinfo`/
    `libreadline`/`libz`/`libzopfli`/`liblz4`/`libxxhash`/`libresolv`（4 073 792 B）=
    7 510 056 B，签名副本 18 个共 **7 510 632 B ≈ 7.16 MiB**；另加 `units` 定义文件
    `definitions.units`（379 649 B，来自 `units_2.27-1` 的 `/usr/share/units/definitions.units`）
    与夹具后约 7.53 MiB。
  - （勘误：`ed` 的判据要用 `<` 重定向，ushell 的 `exec` 不解析重定向、Boot A 又没有可代转的
    shell，故 `ed` 与 `ed.script` 移到 Boot B，经 `busybox sh -c` 执行；Boot A 去掉 `ed` 与
    `ed.script`，判据数值不变。）
  - 两个 boot 分别上传、分别 re-format 卷（`blk ram0` 每次启动重建）。
- **动态档几何（沿用 T123/T129，只在构建参数覆盖，不改板级默认）**：`WIN_VA=0x120000000`、
  `ARKRTOS_QEMU_APP_SIZE=0xC00000u`、`ARKRTOS_ELF_INTERP_BASE = (窗口基址 + 0x00280000u)`、
  `ARKRTOS_ELF_INTERP_SIZE=0x80000u`、`ARKRTOS_ELF_INTERP_ROOT="/mnt/ram"`；`ARKRTOS_USE_DYNLOAD=1`
  `ARKRTOS_LINUX_ABI_SYSSTAT=1` `ARKRTOS_USE_PAGING_FILEMAP=1` `ARKRTOS_USE_PAGING_DEMAND=1`
  `ARKRTOS_USE_LINUX_SCHED=1` `ARKRTOS_USE_LWIP=1` `ARKRTOS_USE_LINUX_SOCKET=1`。Boot B 最大库
  常驻约 4.1 MB < 库/堆区 8.75 MB。
- **夹具文件（宿主生成，放进卷根）**：沿用 T122/T123/T129 的 `lines.txt`（20 B，`banana`/
  `apple`/`cherry`）、`lines2.txt`（20 B，`banana`/`APPLE`/`cherry`）、`hello.txt.gz`（37 B，
  解压为 `ark la64 vfs ok`）；新增 `pat.diff`（76 B，`lines.txt` 的 `apple`→`apricot` 统一
  补丁）、`m4in.m4`（18 B，`define(`x', `7')x`）、`ed.script`（38 B，`2s/apple/apricot/` +
  `w /mnt/ram/ed.out` + `q`）、`t_gz.txt`（8 B，`gzip-ok`）、`t_lz.txt`（7 B，`lz4-ok`）、
  `t_pg.txt`（8 B，`pigz-ok`）；`cpiolist`（10 B，`lines.txt` + 换行）；`passwd`（30 B，
  `root:x:0:0:root:/root:/bin/sh` + 换行）；`definitions.units`（379 649 B）随 Boot B 上传。
  另：真实 Debian rootfs 必有 `/etc/passwd`，而 `dc` 启动即 `getpwuid(getuid())` 并无条件解引用
  返回值（VFS 根无 `/etc/passwd` 时回 NULL → 访问 0x20 崩溃）；Boot B 上传后先用 ushell
  `cp /mnt/ram/passwd /etc/passwd` 把夹具放进 VFS 根 ramfs 的 `/etc`（只补环境，不改判据数值）。
  再：GNU `ed` 启动即用 glibc `tmpfile()` 建临时缓冲文件（先试 `/tmp` 上的 `O_TMPFILE`，不支持再
  回退 `/tmp/ed-XXXXXX`）；VFS 根基线只有 `/etc`/`/mnt`，没有 `/tmp`，首轮 Boot B 实跑 `ed`
  `openat("/tmp", O_TMPFILE…)` 回 `-EISDIR`、回退建临时文件回 `-ENOENT`，打印
  `No such file or directory` / `Input/output error` 后 exit 1。故 Boot B 起机后在
  `cp /mnt/ram/passwd /etc/passwd` 旁再用 ushell `mkdir /tmp` 建该目录（只补环境，判据数值不变）。
- **为什么这些程序能暴露新缺口**：`grep` 走 `openat`/`read`/`mmap` 与 `libpcre2-8` 正则；
  `sed`/`vim.tiny` 经 `libselinux`/`libacl` 走 `lgetxattr`/`acl` 探测与 `libtinfo` 终端探测；
  `diff`/`patch` 走 `openat`/`read`/`write`/`rename`/`stat` 与文件改写；`gzip`/`lz4`/`pigz`
  走大块 `read`/`write`/`mmap`/`fstat`，`pigz` 还可能走线程/`clone3`；`dash` 走 `fork`/`execve`/
  `pipe2`/`dup2` 与重定向；`mawk` 走 `libm` 浮点与 `getline`；`ed` 走 `<` 重定向与文件写入；
  `m4` 走 `tmpfile`/`mkstemp` 与 `rename`；`cpio` 经 `busybox sh` 管道走 `pipe2` 与 `newc` 归档读写；`dc` 走
  `libc` 数学与 `-e` 表达式；`busybox` 走 applet 分发、`wc`/`sh` 与 `libresolv` 初始化；
  `strace` 走 `-V` 启动路径（实跑 `ptrace` 作为非判据观测项登记）；`units` 走
  `libreadline`/`libtinfo` 初始化与定义文件解析。逐程序实跑后若 `enosys` 非 0，按 §2 判据修
  实现（不改判据数值）。

### 1.2 诚实边界

1. **改动范围**：本批不改板级存储几何（卷 12 MB / RAM 16 MB 沿用 T123），不改板级默认
   动态档几何；实跑暴露的 syscall 缺口改 `kernelsrc/src/arkrtos_linux_abi.c` 与
   `kernelsrc/tests/test_linux_abi_host.c`（及暴露的其它实现文件）。文档：本判据、
   `docs/README.md`/`docs/README.en.md` 索引、`docs/已知限制.md`/`.en.md`、
   `docs/Linux二进制100%兼容-口径与路线图.md` 1 行、`docs/欠账盘点.md`（blob 法）。
   不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不 `--update`、不改档位集合。
2. **不改冻结判据数值**：T105–T129 及其他既有文档 §2 原文不动；本批只按 §4 回填读数；
   不删/放宽既有断言；不造桩伪造端口返回。
3. **不改发行版二进制**：不 `patchelf`、不改任何字节；`ARKRTOS_USE_EXEC_SIGN=1` 由板级
   无条件打开，样本走 `tools/sign_payload.py sign` 生成的临时签名副本（尾部 +32 B，原件
   未改），签名副本 sha256 在 §4.2 登记。
4. **不改动态档默认几何**：板级默认 4 MB 窗口 / 1 MB INTERP / `genboard.py` 默认 alias
   不动；12 MB 窗口与 2.5 MB / 512 KB 布局只在 T130 动态档构建的 `EXTRA_CFLAGS` 里覆盖。
5. **不改门禁脚本与基线**；本批不新增 `tools/realbin_*` 入库脚本（局部读数用临时探针
   驱动，不入库、不提交）。
6. **只 QEMU，不声称真机**；QEMU 是 L2 证据。
7. **不声称 100%**：本批只证明「17 个 Debian 动态程序在各自 boot 跑出正确输出/退出码 +
   零 `-ENOSYS`」，不等于发行版全量软件兼容；`vim.tiny` 只验证 `--version` 启动路径（不覆盖
   交互式编辑，无 tty 交互）；`strace` 正向判据只验证 `-V`（`ptrace` 实跑作为非判据观测项，
   未支持时如实登记，不计入判据）；`ed` 只验证 `<` 脚本重定向与单行替换；`units` 只验证
   定义文件解析与一次换算；`busybox` 只验证 `echo`/`wc`/`sh -c` 三个 applet（不覆盖全套）；
   `cpio` 只验证 `newc` 单文件打包与列出；`patch` 只验证 `-o` 输出到新文件；`pigz`/`lz4`
   只验证单文件压缩/解压。
8. **用户 WIP 保护**：工作区既有未提交改动与未跟踪残留原样保留，`docs/欠账盘点.md` 走
   blob 法；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`。
9. **全量门禁权限**：本批只跑局部检查（改动文件告警门禁、相关宿主测试、编码/换行/索引检查、
   必要时的既有 QEMU 端口门禁）；全量 `ci_gate` / `coverage_gate.py` 全模块门禁仍未跑
   （须用户明确确认）。
10. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文
    （README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制/本判据 LF。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **Boot A / Boot B 几何自证**，动态档镜像（`WIN_VA=0x120000000`、12 MB 窗口、
   `ARKRTOS_ELF_INTERP_BASE = 窗口基址 + 0x00280000`、`ARKRTOS_ELF_INTERP_SIZE = 0x80000`、
   `ARKRTOS_USE_DYNLOAD=1`、`ARKRTOS_LINUX_ABI_SYSSTAT=1`、`ARKRTOS_USE_PAGING_FILEMAP=1`、
   `ARKRTOS_USE_PAGING_DEMAND=1`、`ARKRTOS_USE_LINUX_SCHED=1`、`ARKRTOS_USE_LWIP=1`、
   `ARKRTOS_USE_LINUX_SOCKET=1`、`INTERP_ROOT` 指卷根）：串口含
   `[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`、`[FS] format rc=0`、
   `[FS] vfs_init rc=0 mount rc=0`；Boot A 上传后 `ls /mnt/ram` 含 `grep`、`sed`、`diff`、
   `patch`、`gzip`、`dash`、`mawk`、`m4`、`vim.tiny`、`libc.so.6`、`libm.so.6`、
   `libtinfo.so.6`、`libselinux.so.1`、`libpcre2-8.so.0`、`libacl.so.1`、`libncursesw.so.6`、
   `lib64`，`ls /mnt/ram/lib64` 含 `ld-linux-loongarch-lp64d.so.1`；Boot B 上传后
   `ls /mnt/ram` 含 `ed`、`cpio`、`dc`、`busybox`、`strace`、`lz4`、`pigz`、`units`、
   `libc.so.6`、`libm.so.6`、`libtinfo.so.6`、`libreadline.so.8`、`libz.so.1`、
   `libzopfli.so.1`、`liblz4.so.1`、`libxxhash.so.0`、`libresolv.so.2`、`definitions.units`、
   `ed.script`、`cpiolist`、`passwd`、`lib64`，
   `ls /mnt/ram/lib64` 同上；串口各 boot 全部 `PUT-END` 完成且 `fs put: ok` 计数与上传数一致。
2. **Boot A · 文本/编辑器/Shell（每程序至少一条正向命令；除注明外每条须退出码 0、
   `enosys=0`、`efault=0`、`handled ≥ 10`）**：
   - `grep`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/grep -n apple /mnt/ram/lines.txt` →
     输出 `2:apple`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/grep -E '^(banana|cherry)$'
     /mnt/ram/lines.txt` → 输出 `banana` 与 `cherry`；`exec LD_LIBRARY_PATH=/mnt/ram
     /mnt/ram/grep -c . /mnt/ram/lines.txt` → 输出 `3`。
   - `sed`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sed -n 2p /mnt/ram/lines.txt` →
     输出 `apple`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sed 's/apple/apricot/'
     /mnt/ram/lines.txt` → 输出含 `apricot` 且不含 `apple`。
   - `diff`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/diff /mnt/ram/lines.txt
     /mnt/ram/lines.txt` → 退出码 0、无差异输出；`exec LD_LIBRARY_PATH=/mnt/ram
     /mnt/ram/diff /mnt/ram/lines.txt /mnt/ram/lines2.txt` → 退出码 1、输出含 `< apple` 与
     `> APPLE`、`enosys=0`、`efault=0`。
   - `patch`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/patch -o /mnt/ram/patched.txt
     /mnt/ram/lines.txt /mnt/ram/pat.diff` → 退出码 0、输出含 `patching file`；随后
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/grep apricot /mnt/ram/patched.txt` →
     输出 `apricot`。
   - `gzip`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/gzip -dc /mnt/ram/hello.txt.gz` →
     输出含 `ark la64 vfs ok`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/gzip -k
     /mnt/ram/t_gz.txt` → 退出码 0（生成 `t_gz.txt.gz`）；`exec LD_LIBRARY_PATH=/mnt/ram
     /mnt/ram/gzip -dc /mnt/ram/t_gz.txt.gz` → 输出 `gzip-ok`。
   - `dash`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/dash -c 'echo hi; echo $((6*7))'` →
     输出 `hi` 与 `42`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/dash -c 'exit 3'` →
     退出码 3、`enosys=0`、`efault=0`。
   - `mawk`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/mawk '{print NR, $1}'
     /mnt/ram/lines.txt` → 输出 `1 banana` / `2 apple` / `3 cherry`；`exec
     LD_LIBRARY_PATH=/mnt/ram /mnt/ram/mawk 'BEGIN{print 6*7}'` → 输出 `42`。
   - `m4`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/m4 --version` → 输出含 `m4 (GNU M4)
     1.4.21`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/m4 /mnt/ram/m4in.m4` → 输出 `7`。
   - `vim.tiny`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/vim.tiny --version` → 输出含
     `VIM - Vi IMproved 9.2`。
3. **Boot B · 归档/计算/系统/调试/压缩（每程序至少一条正向命令；除注明外每条须退出码 0、
   `enosys=0`、`efault=0`、`handled ≥ 10`）**：
   - `cpio`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/busybox sh -c 'cd /mnt/ram; /mnt/ram/cpio
     -o -H newc < /mnt/ram/cpiolist > /mnt/ram/x.cpio'` → 退出码 0、输出含 `1 block`；随后
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/busybox sh -c 'cd /mnt/ram; /mnt/ram/cpio -it <
     /mnt/ram/x.cpio'` → 输出含 `lines.txt`。（勘误：`echo lines.txt | cpio` 管道要同时 fork
     两个子进程，板级 `ARKRTOS_PAGING_APPS_MAX=2` 只给 `busybox sh` 之外留 1 个空间，第二个
     fork 回 `-EAGAIN`；改用清单文件 `< /mnt/ram/cpiolist` 重定向，仍只 fork 一个 `cpio`，
     判据数值不变、不改板级几何。）
   - `dc`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/dc -e '6 7 * p'` → 输出 `42`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/dc -e '2 k 10 4 / p'` → 输出 `2.50`。
   - `busybox`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/busybox echo hello-ok` → 输出
     `hello-ok`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/busybox wc -l /mnt/ram/lines.txt`
     → 输出含 `3`；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/busybox sh -c 'echo bb$((1+2))'`
     → 输出 `bb3`。
   - `strace`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/strace -V` → 输出含 `strace -- version
     7.3`（非判据观测项：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/strace -e write
     /mnt/ram/dc -e '1 1 + p'`，读数如实登记 §4，不计入判据）。
   - `lz4`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/lz4 --version` → 输出含 `lz4 v1.11.1`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/lz4 -k /mnt/ram/t_lz.txt` → 退出码 0（生成
     `t_lz.txt.lz4`）；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/lz4 -dc
     /mnt/ram/t_lz.txt.lz4` → 输出 `lz4-ok`。
   - `pigz`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/pigz --version` → 输出含 `pigz 2.8`；
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/pigz -k /mnt/ram/t_pg.txt` → 退出码 0（生成
     `t_pg.txt.gz`）；`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/pigz -dc /mnt/ram/t_pg.txt.gz`
     → 输出 `pigz-ok`。
   - `ed`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/busybox sh -c '/mnt/ram/ed -s
     /mnt/ram/lines.txt < /mnt/ram/ed.script'` → 退出码 0；随后 `exec LD_LIBRARY_PATH=/mnt/ram
     /mnt/ram/grep apricot /mnt/ram/ed.out` → 输出 `apricot`。（勘误：见 §1.1，`ed` 移到
     Boot B 经 `busybox sh` 重定向，判据数值不变。）
   - `units`：`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/units -f /mnt/ram/definitions.units
     -t '1 mile' 'km'` → 输出 `1.609344`。
4. **反假绿（通用）**：Boot A 9 个程序、Boot B 8 个程序各一条去掉 `LD_LIBRARY_PATH` 的
   `exec /mnt/ram/<prog> ...` 必须 `exit code 127`（按实测登记先缺哪个库），不得静默成功、
   不得挂死；不删/放宽既有断言；不新增桩或伪造端口返回；不改 `tools/coverage_gate.py`、
   `tools/coverage_baseline.json`、不改档位集合；临时副本/探针脚本/日志不入主工作区或提交。
5. **不回归（局部）**：若实跑暴露缺口有实现改动，则改动文件按 `tools/warn_gate.py`
   **0 Warning**（`WARN-GATE OK`）；宿主 `linuxabi`/`linuxabifork`/`linuxabifutex` 档
   `0 failed`（条数只增不减）；`tools/kconfig/genboard.py --board qemu_loongarch64 --check`
   通过；改动/新增文档过 `ci_gate.check_encoding_eol()` 与 `check_doc_index()`。若无实现
   改动则如实登记「仅样本/判据/回填」。
6. **提交流程**：冻结提交只含本判据 + 两个 README 索引；实现提交（如有）只含实现/测试；
   回填提交含 §4 + 已知限制 zh/en + 路线图 1 行 + 欠账盘点（blob 法）；逐文件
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

（待读数后填写）

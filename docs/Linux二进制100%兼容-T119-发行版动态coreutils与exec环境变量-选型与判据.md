# T119：发行版动态 coreutils 与 exec 环境变量（选型与判据，起批前冻结）

日期：2026-12-25　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

用户指令「继续拉兼容，我要各种 linux 著名软件都能在 arkrtos 上跑」：上一批（T118）收完
ARM EABI 号表与覆盖率；本轮起把**真实发行版的动态二进制**（Debian 官方 loong64 包，
glibc 2.43 的 `ld.so` + `libc.so.6`）真跑起来。本批（T119）选第一批**只依赖
`libc.so.6` 的 Debian 官方 coreutils 9.12 动态程序**（`cat` / `sort` / `seq`），
并补上它们必需的前置能力：**`exec` 传环境变量**（`LD_LIBRARY_PATH`）。理由是一条
实测事实：Debian 官方包没有 `RPATH`/`RUNPATH`，而本仓 VFS 根是 ramfs（单文件上限
512 B，放不下 1.85 MB 的 `libc.so.6`），唯一卷挂在 `/mnt/ram`，所以 `ld.so` 只能靠
`LD_LIBRARY_PATH` 找到 `libc.so.6`；而 `arkrtos_elf_exec_space` 目前没有 `envp` 参数，
shell 的 `exec` 也传不了环境变量。

## 1. 选型

### 1.1 逐条事实（只读复核，2026-12-25）

- **上一轮已跑通的是「真 ld.so + 真 libc」这条路线**（[真实Linux动态链接-范围与分期](真实Linux动态链接-范围与分期.md) P3/P4，2026-12-06）：龙芯 glibc 2.27 的 `ld.so.1`（153 248 B）+ `libc.so.6`（1 571 208 B）+ 一个带 `-rpath,/mnt/ram` 的 hello 跑完（`exit code 3`、`lxstat enosys=0`）；musl 动态 hello 也跑完（`exit code 3`）。**没跑过的是发行版官方包本身**（Debian 官方 loong64、glibc 2.43、无 RPATH）。
- **本批样本（Debian 官方包，非本仓重编译）**：
  - `coreutils_9.12-0.3_loong64.deb`（`https://ftp.debian.org/debian/pool/main/c/coreutils/`，3 292 620 B，sha256 `1fdce326cc2969c9415ec425083aee4453bc83cdbb71044aa0ca2f577d354718`）。
  - 解出 `usr/bin/cat`（67 952 B）、`sort`（199 320 B）、`seq`（133 448 B）等：`ET_DYN`，`PT_INTERP=/lib64/ld-linux-loongarch-lp64d.so.1`，`DT_NEEDED` 只有 `libc.so.6` 与 `ld-linux-loongarch-lp64d.so.1`（**`ls` 另需 `libselinux.so.1` + `libcap.so.2`，本批不选**）。
  - `libc6_2.43-9_loong64.deb`（Debian 官方 loong64）里的 `ld-linux-loongarch-lp64d.so.1`（201 280 B）与 `libc.so.6`（1 853 352 B）；`libm.so.6` 788 344 B。
- **为什么需要 `LD_LIBRARY_PATH`（实测 + 源码）**：
  - glibc `ld.so` 的库搜索顺序：`DT_RPATH` → `LD_LIBRARY_PATH` → `DT_RUNPATH` → `/etc/ld.so.cache` → 默认目录（`/lib64`、`/usr/lib64`）。Debian 官方 coreutils 没有 `RPATH`/`RUNPATH`。
  - 本仓 VFS 根是 ramfs（`kernelsrc/src/arkrtos_vfs.c`：`/` 用 ramfs），`ARK_RAMFS_FILE_CAP` 默认 **512 B**（单文件上限），放不下 `libc.so.6`；唯一卷（littlefs，4 MB）挂在 `/mnt/ram`；同一卷不能挂第二个挂载点（`arkrtos_vfs_mount_volume` 回 `ARK_E_EXIST`）。
  - `arkrtos_elf_exec_space()` 的签名是 `(path, argc, argv, p_space)`，**没有 `envp`**；`elf_load()` 内部已经支持 `envn/envp`（`execve` 路径 `arkrtos_elf_exec_replace()` 已用），缺的只是「起新任务」这条路的出口与 shell 侧的入口。
- **为什么本批不选 `lua5.4` / `sqlite3`（如实登记）**：`lua5.4`（5.4.9-2，330 728 B）的 `DT_NEEDED` 含 `libreadline.so.8`、`libm.so.6`、`libc.so.6`；`sqlite3`（3.55.0-1，2 381 424 B）含 `libm.so.6`、`libz.so.1`、`libreadline.so.8`。连同 `ld` + `libc` 共需 3.5 MB 以上，而 4 MB 卷里已有约 0.85 MB 预置文件（`cap.bin` 640 KB 与十来个 ELF blob）。本批先用**纯 `libc.so.6` 依赖**的 coreutils 打通「真发行版动态二进制」这条路；`lua5.4`/`sqlite3` 的依赖面与卷容量问题留待下一批（先冻判据再动）。
- **`exec` 环境变量语法（选型）**：`exec` 命令按 `env(1)` 的写法解析**前缀赋值**：`exec KEY=VALUE ... <path> [args...]`（`=` 之前不含 `/` 的项视为环境赋值，第一个非赋值项是程序路径）。赋值串原样作为 `envp` 项（`KEY=VALUE`，正是 `execve` 的 `envp` 格式），不另造 `export` 状态。Linux 侧 `execve` 的 `envp` 早已支持，本批只把它接到「起新任务」的出口与 shell 的入口。

### 1.2 诚实边界

1. **改动范围**：`kernelsrc/include/arkrtos_elf.h`（新增 `arkrtos_elf_exec_space_env` 声明）、`kernelsrc/src/arkrtos_elf.c`（新增带 `envn/envp` 的出口，`arkrtos_elf_exec_space` 改为转调 `envn=0`，既有行为逐字节不变）、`kernelsrc/shell/arkrtos_shell_mod.c`（`exec` 解析 `KEY=VALUE` 前缀并传 `envp`，usage 文案同步）、文档（本判据、README 索引、已知限制 zh/en、路线图 1 行、欠账盘点 blob 法）。如 QEMU 实跑暴露系统调用缺口，按实测直方图补号/补语义并在 §4 单列（每条附宿主断言与 QEMU 读数），**不改既有断言语义**。不改 `example/qemu_loongarch64/Makefile` 的默认档行为（动态档构建仍走 `EXTRA_CFLAGS`）。
2. **不改冻结判据数值**：T105–T118 及其他既有文档 §2 原文不动；本批只按 §4 回填读数；不删/放宽既有断言；不造桩伪造端口返回。
3. **不改发行版二进制**：不 `patchelf`、不改任何字节；样本 sha256 以 §4 回填为准。`ARKRTOS_USE_EXEC_SIGN` 默认 0（不签名）；不引入「签名门」新默认。
4. **不改门禁脚本与基线**：不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不 `--update`、不改档位集合；本批不做 `tools/realbin_*` 门禁新脚本（局部读数用临时探针脚本，不入库、不提交）。
5. **只 QEMU，不声称真机**；QEMU 是 L2 证据。
6. **不声称 100%**：本批只证明「3 个 Debian coreutils 动态程序跑出正确输出/退出码 + 零 `-ENOSYS`」，不等于发行版全量软件兼容。
7. **用户 WIP 保护**：16 个 ` M` 文件与未跟踪 WIP 原样保留，`docs/欠账盘点.md` 走 blob 法（提交不带 pathspec）；主工作区 `git status --porcelain` 保持 230 行、`grep -c "^ M"` = 16；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`。
8. **全量门禁权限**：本批只跑局部检查（改动文件告警门禁、相关宿主测试、编码/换行/索引检查）；**全量 `ci_gate` / `coverage_gate.py` 全模块门禁仍未跑**（须用户明确确认）。
9. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文（README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制/本判据 LF、`docs/Linux二进制100%兼容-口径与路线图.md` CRLF。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **exec 环境变量（正向）**：在动态档镜像（`EXTRA_CFLAGS` 含 `ARKRTOS_USE_DYNLOAD=1`、`WIN_VA` 非零、`ARKRTOS_LINUX_ABI_SYSSTAT=1`、`ARKRTOS_USE_PAGING_FILEMAP=1`、`ARKRTOS_USE_PAGING_DEMAND=1`、`INTERP_ROOT` 指向卷根）上，`exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/cat /mnt/ram/hello.txt` 输出 `ark la64 vfs ok`（17 字节，与 `hello.txt` 内容一致）、退出码 0、`[lxstat]` `enosys=0`。
2. **exec 环境变量（反向 / 反假绿）**：同一镜像、同一二进制，**不给** `LD_LIBRARY_PATH`（`exec /mnt/ram/cat /mnt/ram/hello.txt`）必须明确失败：`ld.so` 打印找不到 `libc.so.6`、进程以 **127** 退出，不得静默成功、不得挂死；`lxstat` 中 `openat`/`newfstatat` 的 `-ENOENT` 计数 > 0。
3. **发行版动态程序（正向，3 个）**：Debian `coreutils` 9.12 的 `cat` / `sort` / `seq` 各自：
   - `cat /mnt/ram/hello.txt` → 输出 `ark la64 vfs ok`，退出码 0；
   - `seq 1 5` → 输出 `1`..`5` 五行，退出码 0；
   - `sort` 读一个多行输入文件 → 输出按字典序排列，退出码 0；
   - 每条 `[lxstat]` **`enosys=0`**、`efault=0`、`overflow=0`；`handled ≥ 10`（证明真跑到 `ld.so` + `libc` 初始化，不是空跑）。
4. **反假绿**：把 `libc.so.6` 从卷里去掉后同一命令必须 `exit code 127`（不是 0、不是挂死）；不删/放宽既有断言；不新增桩或伪造端口返回；不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不改档位集合；临时副本/探针脚本/日志不入主工作区或提交。
5. **不回归（局部）**：`kernelsrc/src/arkrtos_elf.c` 与 `kernelsrc/shell/arkrtos_shell_mod.c` 的改动在 `linuxabi`/`linuxabifork` 档（及 shell 宿主测试，如存在）`0 failed`；改动文件按 `tools/warn_gate.py` 十二条告警选项 **0 Warning**。
6. **文档一致性**：§4 回填；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF，1 行）；`docs/README.md`/`docs/README.en.md` 索引；`check_encoding_eol()`、`check_doc_index()` 通过。
7. **提交流程**：冻结提交只含本判据 + 两个 README 索引；实现提交只含实现文件（`arkrtos_elf.h`、`arkrtos_elf.c`、`arkrtos_shell_mod.c`，及暴露的 syscall 缺口文件）；回填提交含 §4 与其余文档；逐文件 `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：`arkrtos_elf_exec_space_env()` + shell `exec` 的 `KEY=VALUE` 环境前缀；实跑暴露的 syscall 缺口（如有）。
- 局部验证读数（临时探针，不提交）：动态档构建、QEMU 实跑四条判据读数、反假绿读数、宿主测试与告警检查。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现改动

1. **exec 环境变量**（`kernelsrc/include/arkrtos_elf.h`、`kernelsrc/src/arkrtos_elf.c`、`kernelsrc/shell/arkrtos_shell_mod.c`、`kernelsrc/tests/test_shell_mod_host.c`）
   - 新增 `arkrtos_elf_exec_space_env(path, argc, argv, envn, envp, p_space)`：`envn/envp` 交给既有 `elf_load()` 铺到新程序栈（argv 之后、auxv 之前），数量上限 16、单项 < 256 B，校验在动窗口之前完成；`arkrtos_elf_exec_space()` 改为转调 `envn=0, envp=0`，既有行为逐字节不变；关档宏同步补 `arkrtos_elf_exec_space_env`（回 -1）。
   - shell `exec` 按 `env(1)` 写法解析前缀赋值：`=` 之前不含 `/` 且键非空的项算环境变量，原样 `KEY=VALUE` 传给装载器；第一个非赋值项是程序路径，其后参数原样传给程序；超过 16 条、只有赋值没有路径分别报错；usage 文案同步。
   - 宿主 `test_shell_mod_host.c` 新增 `t_exec_env_prefix`（前缀解析、上限、缺路径、旧用法不变）。

2. **`st_ino` / `stx_ino` 路径身份**（`kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`）——超 §1.2.1 预设的「补语义」一项，单列：
   - `st_ino` 由恒 0 改为「规范化绝对路径的 FNV-1a 64 位哈希」（算出 0 改 1；无路径身份的标准流 / memfd 仍 0）；同一路径经 `stat`/`fstat`/`newfstatat`/ARM stat 族/`statx` 得到同一值；`getdents64` 的 `d_ino` 用「目录路径 + 名字」拼出的绝对路径算，与直接 stat 一致；改名后变、硬链接分不出（已知限制边界①同步改写）。
   - `statx` 的 `stx_ino@32` 同口径，`stx_mask` 置 `STATX_INO(0x100)`，`stx_dev_major@136 = 0`、`stx_dev_minor@140 = 1`（与 `st_dev = 1 = makedev(0,1)` 一致）；`io_uring` 的 `STATX` opcode 走同一对 `lx_statx_lookup`/`lx_statx_emit`，同步改签名。
   - 根因（QEMU 实测）：loongarch64 glibc 的 stat/fstat 走 `statx(291)`；`ld.so` 的 `_dl_map_object_from_fd()` 用 fstat 的 dev+ino 与已加载对象的 `l_file_id` 比对判重，两者恒 0 时 `libc.so.6` 与主程序身份相同 → 复用主程序映射、libc 从未加载 → 三个动态程序全部 127。修完后 libc 真加载（cat 的 `lxstat` handled 由 3 变 34、mprotect=4）。
   - 宿主断言按 §1.2.2 不删不放宽：原「stx_ino 如实 0」升级为「= `t_ino_of(path)`」+ 同路径两次一致 + `/b.txt` 不同 + 标准流 0 + `AT_EMPTY_PATH` 取 fd 路径身份 + ARM stat64 `st_ino@32`；ARM 档 `t_st_tail`/`t_st_unused` 的偏移从 88..95（原 st_ino 位）移到 8..15 的未用区。

3. **QEMU 窗口大小开关**（`board/qemu_loongarch64/arkrtos_board_config.h`）
   - `ARKRTOS_QEMU_APP_SIZE` 加 `#ifndef` 守卫，默认仍 4 MB（默认档逐字节不变）；动态档 `EXTRA_CFLAGS` 给 `-DARKRTOS_QEMU_APP_SIZE=0x800000u`（8 MB，4 条 STLB way，port 上限 6 条；`ARKRTOS_ELF_WINDOW_SIZE` 自动跟随）。
   - 原因（QEMU 实测）：4 MB 窗口 = 主镜像区 1 MB + 解释器区 1 MB + 堆区 1.875 MB，glibc 2.43 `libc.so.6` 的常驻段 1.75 MB 占掉几乎全部堆区，glibc malloc 申请 1 MB 匿名 mmap 返回 `-ENOMEM`（`cat: memory exhausted`，exit 1，`lxstat` fail ring 5 条 `mmap ret -12 len 0x100000 prot 3`）。动态档 `WIN_VA = 0x120000000` 使低端 `ARKRTOS_QEMU_APP_UART = 0x024021E0` 不与窗口 VA 重叠，8 MB 可安全使用；帧池 4096 帧 / 16 MB 不变，按需缺页只落触达页。

4. **动态档补开 `ARKRTOS_USE_LINUX_SCHED=1`**（只加在 `EXTRA_CFLAGS`，默认档仍 0）
   - 原因：`sort` 调 `sched_getscheduler(120)` 与 `sched_getaffinity(123)`，开关关闭时落默认分支 `-ENOSYS`（`sort` 的 `lxstat` `enosys=3`，违反 §2.3）；开档后走 U-28 既有实现（`sched_getaffinity` 只认 CPU0），`enosys` 归 0。`ARKRTOS_USE_SCHED_DEADLINE` 保持 0。

5. **签名门（如实登记，与 §1.2.3「默认 0」的预设不同）**
   - `board/qemu_loongarch64/arkrtos_board_config.h` 无条件 `ARKRTOS_USE_EXEC_SIGN=1`，QEMU 板级无法在不动板级文件的前提下关掉它；实跑用的 5 个二进制是原件经 `tools/sign_payload.py sign` 在临时目录生成的副本（尾部追加 32 B HMAC-SHA256，幂等、不改原件）。未改板级 `EXEC_SIGN` 默认值。

### 4.2 样本与签名副本 sha256

| 文件 | 原件大小 | 原件 sha256 | 签名副本大小 | 签名副本 sha256 |
|---|---|---|---|---|
| `ld-linux-loongarch-lp64d.so.1`（libc6 2.43-9 loong64） | 201 280 | `e8ce26a0eaecb95a05a402193654b0d0252857bc223e050bb2809682bc602b66` | 201 312 | `bf2e663f4455e73d734bd43befe1964ccd4bc6fd942ab4fee484abfd92f87762` |
| `libc.so.6`（同上） | 1 853 352 | `69ee41612864715f5049b95b023c4432099d58ce9592f8082da1bbc3ca79e759` | 1 853 384 | `03f8374450b12cd52875c152d4979379c1ceb48c2accca2a3a1cc40eb533a2e2` |
| `cat`（coreutils 9.12-0.3 loong64） | 67 952 | `047adebf81eba822d572e1715b852208ee34e5d79b98a9ecd02d3084c6055662` | 67 984 | `77a6b55cf75eca85bab7441a0c65906fe265eb723b869201a3ed58f95da9a24d` |
| `sort`（同上） | 199 320 | `424e6bcfae3c5f48765d626b8faa0be960484fdffbf6db7d05a3d289e7a28308` | 199 352 | `f00af75e97786b9ea19a8f6e41bd41c5b129eb0da642bbecf4caf1bae5757945` |
| `seq`（同上） | 133 448 | `f8b700291f53d6d1af7b65058827da2aba3599a6d841ed6683062d076bee7854` | 133 480 | `4a7843a912e52671e8b5c544c27dd06f5c1ef6107b0f04fb242668002018eedf` |

副本与原件只差尾部 32 B 签名（大小均 +32）；`lines.txt` 20 B（`apple`/`banana`/`cherry` 三行）；`hello.txt` 17 B（`ark la64 vfs ok`，卷上预置，未改）。

### 4.3 QEMU 实跑读数（L2，2026-12-26）

镜像：动态档 `EXTRA_CFLAGS` = `-DARKRTOS_USE_DYNLOAD=1 -DARKRTOS_LINUX_ABI_SYSSTAT=1 -DARKRTOS_USE_PAGING_FILEMAP=1 -DARKRTOS_USE_PAGING_DEMAND=1 -DARKRTOS_QEMU_APP_SIZE=0x800000u -DARKRTOS_USE_LINUX_SCHED=1 -include interp_root_probe.h`（`ARKRTOS_ELF_INTERP_ROOT = "/mnt/ram"`），`WIN_VA = 0x120000000`，0 warning，镜像 4 914 720 B。卷上布局：`/mnt/ram/lib64/ld-linux-loongarch-lp64d.so.1`、`/mnt/ram/libc.so.6`、`/mnt/ram/{cat,sort,seq}`、`/mnt/ram/lines.txt`（`hello.txt` 预置）。

| # | 命令 | 输出 | 退出码 | `[lxstat]` |
|---|---|---|---|---|
| 1 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/cat /mnt/ram/hello.txt` | `ark la64 vfs ok` | 0 | `handled=34 enosys=0 efault=0 other=1 mprotect=4` |
| 2 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/seq 1 5` | `1`..`5` 五行 | 0 | `handled=26 enosys=0 efault=0 other=1 mprotect=4` |
| 3 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sort /mnt/ram/lines.txt` | `apple`/`banana`/`cherry` | 0 | `handled=97 enosys=0 efault=0 other=5 mprotect=4` |
| 4 | `exec /mnt/ram/cat /mnt/ram/hello.txt`（无 `LD_LIBRARY_PATH`） | `ld.so`: `error while loading shared libraries: libc.so.6: cannot open shared object file: No such file or directory` | 127 | `handled=3 enosys=0 efault=0 other=10 mprotect=0` |
| 5 | `exec LD_LIBRARY_PATH=/mnt/nolib /mnt/ram/cat /mnt/ram/hello.txt` | 同 #4 | 127 | `handled=3 enosys=0 efault=0 other=12 mprotect=0` |
| 6 | `rm /mnt/ram/libc.so.6` 后再跑 #1 | 同 #4 | 127 | `handled=4 enosys=0 efault=0 other=11 mprotect=0` |

- **§2.3 逐条**：3 条正向均退出码 0、`enosys=0`、`efault=0`、`overflow=0`（`overflow` 只在非 0 时打印，未打印即 0）、`handled` = 34 / 26 / 97 均 ≥10 ✅。
- **直方图（正向）**：
  - cat：`brk×3 faccessat×1 openat×2 read×3 statx(291)×3 mmap×6 munmap×1 mprotect×4 close×4 set_tid_address set_robust_list rseq prlimit64 getrandom mremap(223)×1 write×1`（另 1 条在 16 槽表外）。
  - seq：`brk×3 faccessat×1 openat×1 read×1 statx(291)×1 mmap×5 munmap×1 mprotect×4 close×3 set_tid_address set_robust_list rseq prlimit64 getrandom write exit_group`。
  - sort：`brk×3 faccessat×2 openat×5 read×3 statx(291)×5 mmap×5 munmap×1 mprotect×4 close×4 set_tid_address set_robust_list rseq prlimit64×4 getrandom rt_sigaction×44 rt_sigprocmask×4`（另 14 条在 16 槽表外）。
- **负返回**：cat 仅 `faccessat -2`；seq 仅 `faccessat -2`；sort 5 条：`faccessat -2`、`openat -2 ×3`、`ioctl -25`（ENOTTY）。均为正常探测失败，不是缺口。
- **§2.2 的 `-ENOENT` 计数**：实测 `-ENOENT` 落在 `openat` 与 `statx(291)` 上（loongarch64 glibc 用 `statx` 代替 `newfstatat`，全程没有 `newfstatat` 调用）；#4 共 10 条负返回（`openat×5`、`statx×4`、`faccessat×1`），fail ring 最后 8 条为 `openat ret -2` 与 `statx(291) ret -2` 交替；#5 共 12 条（`openat×6`、`statx×5`、`faccessat×1`）；#6 共 11 条。按实测登记，不改 §2 判据数值。
- **`lxstat` 显示名**：直方图对 `statx(291)` 与 `mremap(223)` 显示 `?`（`g_lxstat_names[]` 无这两条的名字）；只是显示名缺失，计数与分类正常。
- **过程读数（如实登记，均为同驱动在修正前的实测）**：`st_ino`/`stx_ino` 恒 0 时三个程序全部 127（libc 未加载）；只修 `stx_ino`/`stx_dev` 后 cat 报 `cat: memory exhausted` exit 1（fail ring 5 条 `mmap ret -12 len 0x100000 prot 3`，4 MB 窗口）；8 MB 窗口但未开 `LINUX_SCHED` 时 sort 的 `lxstat` 为 `enosys=3`（`nr 120 sched_getscheduler ret -38`、`nr 123 sched_getaffinity ret -38` ×2）。

### 4.4 局部验证读数

- 宿主（32 位 mingw32 gcc，`ARKRTOS_HOST_CC`）：`linuxabi` 14558、`linuxabifork` 17201、`linuxabifutex` 15755、`linuxabiarm` 14681、`linuxabiarmfilemap` 15139 checks，均 0 failed；`shellmod` 156 checks，0 failed。
- 告警门禁 `tools/warn_gate.py`：322 个宿主可编 TU，`WARN-GATE OK`，0 告警。
- 动态档镜像重建：`EXIT=0`、0 warning；QEMU 驱动退出 0（日志 476 行）。

### 4.5 提交、工作区与未达成项

- 三段提交：冻结 `0bad545`（本判据 + README zh/en 索引）→ 实现 `c4da461`（7 个实现/测试文件：`kernelsrc/include/arkrtos_elf.h`、`kernelsrc/src/arkrtos_elf.c`、`kernelsrc/shell/arkrtos_shell_mod.c`、`kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`、`kernelsrc/tests/test_shell_mod_host.c`、`board/qemu_loongarch64/arkrtos_board_config.h`）→ 回填（本次：§4、已知限制 zh/en、路线图 1 行、欠账盘点 blob 法）。只推 `origin master`。
- 工作区 WIP（§1.2.7）：提交实现后 `git status --porcelain` 230 行、`grep -c "^ M"` = 16（用户 WIP 14 个 + 两个共享文件里未提交的既有 WIP hunk）。其中 `kernelsrc/src/arkrtos_elf.c` 与 `kernelsrc/include/arkrtos_elf.h` 在起批前已有用户的 SMP 对称调度 R5.7 未提交改动（窗口 activate 与落笔临界区、`ARKRTOS_ELF_ERR_WINDOW`）；实现提交只以 `git apply --cached` 暂存本批自己的 hunk（`arkrtos_elf_exec_space_env` 声明/实现/转调），那批 WIP 原样留在工作区、未入提交。
- **未达成项（如实登记）**：
  1. 只 3 个 Debian coreutils 动态程序（cat / sort / seq），只 QEMU L2 证据；不等于发行版全量软件兼容（§1.2.6）。`lua5.4` / `sqlite3` 需更多动态库与卷容量，留待下一批（先冻判据）。
  2. 全量 `ci_gate` 与 `tools/coverage_gate.py` 13 档覆盖率并集**未跑**（§1.2.8，待用户明确确认）；覆盖率读数沿用 T118：13 档并集 24252/24647 = 98.3974%、未覆盖 395 行。本批新增宿主断言（linuxabi 14558 vs T118 14541）未重新测覆盖率。
  3. 样本按板级 `EXEC_SIGN=1` 走签名副本（§4.1 第 5 条）；原件未改。
  4. `st_ino` 是路径身份而非磁盘 inode（改名会变、硬链接分不出），已知限制边界①已同步。
  5. `sched_getaffinity` 只认 CPU0（U-28 既有边界）。


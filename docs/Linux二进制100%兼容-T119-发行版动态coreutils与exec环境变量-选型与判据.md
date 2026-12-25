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

（待回填）

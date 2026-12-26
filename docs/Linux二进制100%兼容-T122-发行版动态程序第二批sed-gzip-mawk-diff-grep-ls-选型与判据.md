# T122：发行版动态程序第二批（sed / gzip / mawk / diff / grep / ls）（选型与判据，起批前冻结）

日期：2026-12-26　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

用户长期指令「继续拉兼容，我要各种 linux 著名软件都能在 arkrtos 上跑」。T119 已把
Debian 官方 loong64 动态二进制这条路打通（`ld.so` + `libc.so.6` + coreutils 9.12 的
`cat` / `sort` / `seq`，共 3 个程序）。本批（T122）按同一条路线把**第二批 6 个发行版
动态程序**真跑起来：`sed`、`gzip`、`mawk`、`diff`、`grep`、`ls`（均为 Debian 官方
loong64 包原件，不重编译、不改字节），把它们的动态依赖库（`libm`、`libselinux`、
`libacl`、`libpcre2-8`、`libcap`）一并铺进卷，逐程序核对输出、退出码与
`[lxstat] enosys=0`；实跑暴露的系统调用缺口按既有流程修复并补宿主断言。

## 1. 选型

### 1.1 逐条事实（只读复核，2026-12-26）

- **上一批读数（T119）**：QEMU LA64 动态档镜像（`ARKRTOS_USE_DYNLOAD=1`、8 MB 窗口、
  `LD_LIBRARY_PATH` 指卷根）上，Debian coreutils 9.12 的 `cat` / `sort` / `seq` 输出
  正确、退出码 0、`enosys=0`；去掉 `LD_LIBRARY_PATH` 或去掉 `libc.so.6` 均 127。
- **本批样本（全部 Debian 官方 loong64 包，原件 sha256 见下表）**：
  - `coreutils_9.12-0.3_loong64.deb` 的 `ls`（199 424 B）；
  - `sed_4.9-3_loong64.deb` 的 `sed`（199 888 B）；
  - `gzip_1.14-1_loong64.deb` 的 `gzip`（133 952 B）；
  - `mawk_1.3.4.20260302-2_loong64.deb` 的 `mawk`（199 096 B）；
  - `diffutils_3.12-1+b1_loong64.deb` 的 `diff`（199 944 B）；
  - `grep_3.12-1+b1_loong64.deb` 的 `grep`（264 344 B）；
  - 依赖库（同批 Debian 官方 loong64 包）：`libm.so.6`（788 344 B，来自 T119 同一份
    `libc6_2.43-9_loong64.deb`）、`libselinux.so.1`（264 264 B，`libselinux1_3.12-1`）、
    `libacl.so.1`（67 296 B，`libacl1_2.4.0-2`）、`libcap.so.2`（67 640 B，
    `libcap2_2.78-1+b3`）、`libpcre2-8.so.0`（788 960 B，`libpcre2-8-0_10.49-1`）。
  - `ld-linux-loongarch-lp64d.so.1`（201 280 B）与 `libc.so.6`（1 853 352 B）沿用 T119
    同一份 `libc6_2.43-9_loong64.deb`。
- **DT_NEEDED 闭包（逐文件解析）**：
  - `gzip`、`diff`：只依赖 `libc.so.6` + `ld-linux-loongarch-lp64d.so.1`；
  - `mawk`：另需 `libm.so.6`；
  - `sed`：另需 `libselinux.so.1` + `libacl.so.1`（`libselinux` 再需 `libpcre2-8.so.0`）；
  - `grep`：另需 `libpcre2-8.so.0`；
  - `ls`：另需 `libselinux.so.1` + `libcap.so.2`（`libselinux` 再需 `libpcre2-8.so.0`）。
- **为什么分 4 个 boot（卷容量实测口径）**：QEMU 板 littlefs 卷是 4 MB（`drvblk.c`
  存储数组 4 MB）；T119 全量实跑时 `ls /mnt/ram` 显示卷上已有约 0.25 MB 预置文件
  （`hello.txt` 与十来个 ELF blob），删掉 `cap.bin`（640 KB）后，基础件
  `ld.so` + `libc.so.6`（2.05 MB）加预置文件后只剩约 1.87 MB。6 个程序连同依赖库合计
  约 2.9 MB，单 boot 放不下，因此按闭包拆成 4 个独立 boot（每个 boot 各自上传、互不
  依赖，卷在每次启动时重新格式化）：
  - Boot A：`gzip` + `diff` + `mawk` + `libm.so.6`（约 1.32 MB）；
  - Boot B：`sed` + `libselinux.so.1` + `libacl.so.1` + `libpcre2-8.so.0`（约 1.32 MB）；
  - Boot C：`grep` + `libpcre2-8.so.0`（约 1.05 MB）；
  - Boot D：`ls` + `libselinux.so.1` + `libcap.so.2` + `libpcre2-8.so.0`（约 1.32 MB）。
- **为什么不选更大的软件（如实登记）**：`lua5.4` 需要 `libreadline.so.8` + `libtinfo.so.6`
  + `libm.so.6` + `liblua5.4.so.0`（合计约 1.35 MB 库 + 331 KB 程序），`bash` 1.6 MB，
  `tar` 540 KB + `libselinux` + `libacl`，`sqlite3` 2.38 MB，在 4 MB 卷里与基础件
  同时放不下；留待后续批次（可考虑先扩卷或换更大的存储几何）。
- **样本原件 sha256（冻结；实现时不得换文件）**：

| 文件 | 大小 | sha256 |
|---|---|---|
| `ld-linux-loongarch-lp64d.so.1` | 201 280 | `e8ce26a0eaecb95a05a402193654b0d0252857bc223e050bb2809682bc602b66` |
| `libc.so.6` | 1 853 352 | `69ee41612864715f5049b95b023c4432099d58ce9592f8082da1bbc3ca79e759` |
| `libm.so.6` | 788 344 | `62b896e0f0149d12cdb0513cb6aff93c204ad71f40d772da81f0786380742571` |
| `sed` | 199 888 | `219143db7e2f7c8fd7a8642ffe71d47d3428ae612af11bef34c3e53449f4e0f9` |
| `gzip` | 133 952 | `8e53b74258b3f2f2a74f52efcdbd43c22f72834c6bbecd41c11cbe50ba7ecbc5` |
| `mawk` | 199 096 | `512639fa169862136820848eb730b7d47971c2c518773687f7c2dbc2450276a1` |
| `diff` | 199 944 | `144fc9c5dfc2613ec8670e69db00fd1f0c43f2de46f5f551855818d7b5ffc93b` |
| `grep` | 264 344 | `16d9c1e865e0752a6db365c1943c3e9eaef3e2a2fc84b747f995db525ec99fb9` |
| `ls` | 199 424 | `49d4d6fd19544b4059246f5bb1b949384322320b4991853db429d359dcc147d5` |
| `libselinux.so.1` | 264 264 | `898ca3f949353ae65232dda9c9f6df97d1fb0e996f60c31d4be23dc9f480fb77` |
| `libacl.so.1` | 67 296 | `7e611edd0838ea927f817c74bc732f3eed8a1341b6f391d51620640b76403af7` |
| `libcap.so.2` | 67 640 | `60138cb3763b9d8ebbbfc6d6c4da3c129e797e3e6f0e074775c9510fa90b4301` |
| `libpcre2-8.so.0` | 788 960 | `9ccedd73c1df5f8edead9782830ef1bd7b1c3557ede65fc0efe09f8694434b91` |

- **夹具文件（宿主生成，放进卷根）**：`lines.txt`（20 B，`banana` / `apple` / `cherry`
  三行，与 T119 同一份内容）、`lines2.txt`（20 B，`banana` / `APPLE` / `cherry`）、
  `awk1.awk`（17 B，`{ print NR, $1 }`）、`hello.txt.gz`（37 B，`hello.txt` 17 字节
  含结尾 NUL 的 gzip 流，mtime=0、压缩级 9）。`hello.txt` 是卷上预置文件（17 字节：
  `ark la64 vfs ok\n` + NUL），不改。
- **为什么这些程序能暴露新缺口**：`sed` 经 `libselinux` 走 `libpcre2-8` 与 xattr/cap
  探测（本仓 xattr 号表回 `-EOPNOTSUPP`、capget/capset 已有实现）；`ls` 走 `statx`、
  `getdents64`、`ioctl(TIOCGWINSZ)`、`getpwuid`、`lgetxattr` 等；`grep` 走 `libpcre2-8`
  与 `statx`/`read`/`fcntl`；`mawk` 经 `libm` 走浮点数学；`diff`/`gzip` 走常规文件
  读写与 `fstat`。逐程序实跑后若 `enosys` 非 0，按 §2 判据修实现（不改判据数值）。

### 1.2 诚实边界

1. **改动范围**：如实跑暴露系统调用缺口，改 `kernelsrc/src/arkrtos_linux_abi.c` 与
   `kernelsrc/tests/test_linux_abi_host.c`（及暴露的其它实现文件）；无缺口时如实登记
   「本批不改生产代码」。文档：本判据、`docs/README.md`/`docs/README.en.md` 索引、
   `docs/已知限制.md`/`.en.md`、`docs/Linux二进制100%兼容-口径与路线图.md` 1 行、
   `docs/欠账盘点.md`（blob 法）。不改 `tools/coverage_gate.py`、
   `tools/coverage_baseline.json`、不 `--update`、不改档位集合。
2. **不改冻结判据数值**：T105–T121 及其他既有文档 §2 原文不动；本批只按 §4 回填读数；
   不删/放宽既有断言；不造桩伪造端口返回。
3. **不改发行版二进制**：不 `patchelf`、不改任何字节；`ARKRTOS_USE_EXEC_SIGN=1` 由板级
   无条件打开，样本走 `tools/sign_payload.py sign` 生成的临时签名副本（尾部 +32 B，原件
   未改），签名副本 sha256 在 §4.2 登记。
4. **不改板级存储几何**：不扩 littlefs 卷、不改 `drvblk.c`；只按 §1.1 的 4 个 boot 分别上传。
5. **不改门禁脚本与基线**；本批不新增 `tools/realbin_*` 入库脚本（局部读数用临时探针
   驱动，不入库、不提交）。
6. **只 QEMU，不声称真机**；QEMU 是 L2 证据。
7. **不声称 100%**：本批只证明「6 个 Debian 动态程序跑出正确输出/退出码 + 零 `-ENOSYS`」，
   不等于发行版全量软件兼容（`lua5.4`/`bash`/`tar`/`sqlite3` 等仍留后续批次）。
8. **用户 WIP 保护**：工作区既有未提交改动与未跟踪残留原样保留，`docs/欠账盘点.md` 走
   blob 法；逐文件 `git add`，绝不 `git add .`/`-A`，只推 `origin master`。
9. **全量门禁权限**：本批只跑局部检查（改动文件告警门禁、相关宿主测试、编码/换行/索引
   检查）；全量 `ci_gate` / `coverage_gate.py` 全模块门禁仍未跑（须用户明确确认）。
10. **不含本机路径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文
    （README en 行同步）；不用 ASCII 示意图；README/欠账盘点/已知限制/本判据 LF，
    `docs/Linux二进制100%兼容-口径与路线图.md` CRLF。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **Boot A（gzip / diff / mawk / libm）**，动态档镜像（同 T119：`ARKRTOS_USE_DYNLOAD=1`、
   8 MB 窗口、`ARKRTOS_LINUX_ABI_SYSSTAT=1`、`ARKRTOS_USE_PAGING_FILEMAP=1`、
   `ARKRTOS_USE_PAGING_DEMAND=1`、`ARKRTOS_USE_LINUX_SCHED=1`、`INTERP_ROOT` 指卷根，
   卷根铺 `ld.so`（`/lib64/`）、`libc.so.6`、`libm.so.6` 与样本）：
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/gzip -dc /mnt/ram/hello.txt.gz` → 输出
     `ark la64 vfs ok`（17 字节与 `hello.txt` 一致）、退出码 0、`[lxstat] enosys=0`、
     `efault=0`、`handled ≥ 10`；
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/mawk -f /mnt/ram/awk1.awk /mnt/ram/lines.txt`
     → 三行 `1 banana` / `2 apple` / `3 cherry`、退出码 0、`enosys=0`、`efault=0`、
     `handled ≥ 10`；
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/diff /mnt/ram/lines.txt /mnt/ram/lines2.txt`
     → 输出 `2c2` / `< apple` / `---` / `> APPLE`、退出码 1（diff 有差异的约定退出码，
     不是失败）、`enosys=0`、`efault=0`、`handled ≥ 10`；
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/diff /mnt/ram/lines.txt /mnt/ram/lines.txt`
     → 无输出、退出码 0、`enosys=0`、`efault=0`。
2. **Boot B（sed + libselinux + libacl + libpcre2-8）**：
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sed -n 2p /mnt/ram/lines.txt` → `apple`、
     退出码 0、`enosys=0`、`efault=0`、`handled ≥ 10`；
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sed s/banana/BANANA/ /mnt/ram/lines.txt`
     → `BANANA` / `apple` / `cherry`、退出码 0、`enosys=0`、`efault=0`、`handled ≥ 10`；
   - 反假绿（同 boot 最后一步）：`rm /mnt/ram/libc.so.6` 后重跑
     `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sed -n 2p /mnt/ram/lines.txt` → `ld.so`
     打印找不到 `libc.so.6`、退出码 127（不是 0、不是挂死）。
3. **Boot C（grep + libpcre2-8）**：
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/grep -n apple /mnt/ram/lines.txt` →
     `2:apple`、退出码 0、`enosys=0`、`efault=0`、`handled ≥ 10`；
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/grep -c a /mnt/ram/lines.txt` → `2`、
     退出码 0、`enosys=0`、`efault=0`、`handled ≥ 10`；
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/grep zzz /mnt/ram/lines.txt` → 无输出、
     退出码 1、`enosys=0`、`efault=0`、`handled ≥ 10`。
4. **Boot D（ls + libselinux + libcap + libpcre2-8）**：
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/ls /mnt/ram/hello.txt` →
     `/mnt/ram/hello.txt`、退出码 0、`enosys=0`、`efault=0`、`handled ≥ 10`；
   - `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/ls /mnt/ram` → 退出码 0，输出包含
     `hello.txt`、`libc.so.6`、`ls`、`lines.txt`，且无 `cannot access` 之类的错误行，
     `enosys=0`、`efault=0`、`handled ≥ 10`。
5. **反假绿（通用）**：每个 boot 的第一条正向命令去掉 `LD_LIBRARY_PATH`
   （`exec /mnt/ram/<prog> ...`）必须 `exit code 127`，不得静默成功、不得挂死；
   不删/放宽既有断言；不新增桩或伪造端口返回；不改 `tools/coverage_gate.py`、
   `tools/coverage_baseline.json`、不改档位集合；临时副本/探针脚本/日志不入主工作区
   或提交。
6. **不回归（局部）**：若改 `kernelsrc/src/arkrtos_linux_abi.c` 或 `test_linux_abi_host.c`，
   宿主 `linuxabi`/`linuxabifork`/`linuxabifutex` 档 `0 failed`（条数只增不减）；改动文件
   按 `tools/warn_gate.py` 十二条告警选项 **0 Warning**（`WARN-GATE OK`）。
7. **文档一致性**：§4 回填；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；
   `docs/Linux二进制100%兼容-口径与路线图.md`（CRLF，1 行）；`docs/README.md`/
   `docs/README.en.md` 索引；`check_encoding_eol()`、`check_doc_index()` 通过。
8. **提交流程**：冻结提交只含本判据 + 两个 README 索引；实现提交只含实现/测试文件
   （无生产改动时在 §4.3 如实登记）；回填提交含 §4 与其余文档；逐文件 `git add`，
   只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：实跑暴露的 syscall 缺口修复 + 宿主断言（如无缺口则如实登记）。
- 局部验证读数（临时探针，不提交）：动态档镜像构建、4 个 boot 的 QEMU 实跑读数、
  反假绿读数、宿主测试与告警检查。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（blob 法）；
  `docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

### 4.1 实现改动

- **本批不改生产代码与测试**：4 个 boot 的全部正向命令 `[lxstat]` 均 `enosys=0`、`efault=0`，实跑未暴露新的
  syscall 缺口；`kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` 与 `tools/` 下
  任何入库脚本均未改动（§2.6 为条件项，未触发；局部回归仍照跑，读数见 §4.4）。
- **镜像**：按 T119 同一组 `EXTRA_CFLAGS` 重建 QEMU LA64 动态档镜像（`ARKRTOS_ELF_INTERP_ROOT = "/mnt/ram"`、
  `WIN_VA = 0x120000000`、`ARKRTOS_USE_DYNLOAD=1`、`ARKRTOS_LINUX_ABI_SYSSTAT=1`、`ARKRTOS_USE_PAGING_FILEMAP=1`、
  `ARKRTOS_USE_PAGING_DEMAND=1`、`ARKRTOS_QEMU_APP_SIZE=0x800000u`、`ARKRTOS_USE_LINUX_SCHED=1`），构建日志
  `EXIT=0`、0 warning，镜像 4 914 720 B。
- **过程（临时目录，不入库）**：宿主上传用 `tools/realbin_run.py` 的临时副本（只在临时目录加了 `send_raw`
  15 s 超时与 `PRE:`/`PUT-BEGIN:`/`PUT-END:`/`CMD:` 进度行，便于观察 4 MB 卷上逐块 `fs put` 的进度；仓库内
  `tools/realbin_run.py` 未改）。4 个 boot 每次启动重新格式化卷，各自只上传自己的闭包（见 §1.1）；每个 boot
  都以 `ls /mnt/ram`、`rm /mnt/ram/cap.bin`、`mkdir /mnt/ram/lib64` 三条 `--pre` 开场。

### 4.2 样本、签名副本与夹具 sha256

| 文件 | 原件大小 | 原件 sha256（与 §1.1 冻结表一致） | 签名副本大小 | 签名副本 sha256 |
|---|---|---|---|---|
| `ld-linux-loongarch-lp64d.so.1` | 201 280 | `e8ce26a0eaecb95a05a402193654b0d0252857bc223e050bb2809682bc602b66` | 201 312 | `bf2e663f4455e73d734bd43befe1964ccd4bc6fd942ab4fee484abfd92f87762` |
| `libc.so.6` | 1 853 352 | `69ee41612864715f5049b95b023c4432099d58ce9592f8082da1bbc3ca79e759` | 1 853 384 | `03f8374450b12cd52875c152d4979379c1ceb48c2accca2a3a1cc40eb533a2e2` |
| `libm.so.6` | 788 344 | `62b896e0f0149d12cdb0513cb6aff93c204ad71f40d772da81f0786380742571` | 788 376 | `d63f2245e3a9ed7d3cc07938df6deb6e5f659c0f06c0a6e6476c0b5c9d1d06a4` |
| `sed` | 199 888 | `219143db7e2f7c8fd7a8642ffe71d47d3428ae612af11bef34c3e53449f4e0f9` | 199 920 | `bf42570a8f3748768340786e18b82f49d23c76e94f860496417f31cf471940e6` |
| `gzip` | 133 952 | `8e53b74258b3f2f2a74f52efcdbd43c22f72834c6bbecd41c11cbe50ba7ecbc5` | 133 984 | `f1017d1999f05ea196ea50b279d705853cff93e77240060c20b4a221bdf943ed` |
| `mawk` | 199 096 | `512639fa169862136820848eb730b7d47971c2c518773687f7c2dbc2450276a1` | 199 128 | `067240fa11343fec11aa3e88e30dc281c5cb5414212d131a496ffa0488f64ff7` |
| `diff` | 199 944 | `144fc9c5dfc2613ec8670e69db00fd1f0c43f2de46f5f551855818d7b5ffc93b` | 199 976 | `7502b473df20d8d725ad9f5b869016c1213c1fd0c1f2cd2614415292aafb5d56` |
| `grep` | 264 344 | `16d9c1e865e0752a6db365c1943c3e9eaef3e2a2fc84b747f995db525ec99fb9` | 264 376 | `482b355e0de13b9dbba6ddfb2b771ad17ecbf97980b51019afa44f39a28648e3` |
| `ls` | 199 424 | `49d4d6fd19544b4059246f5bb1b949384322320b4991853db429d359dcc147d5` | 199 456 | `3b97a6fa07dedb2058131bf0f2165f6fe248091cd687f8d2dd7fd78454aed655` |
| `libselinux.so.1` | 264 264 | `898ca3f949353ae65232dda9c9f6df97d1fb0e996f60c31d4be23dc9f480fb77` | 264 296 | `690ebb4decb22e83dbdaded16470b3bcb6a52f0e787ce91078dbb7edaafdc9ce` |
| `libacl.so.1` | 67 296 | `7e611edd0838ea927f817c74bc732f3eed8a1341b6f391d51620640b76403af7` | 67 328 | `6c800b7dad44c85c35fef78641f041c6e2c932f3a23bf701c49fd015cdc04fe0` |
| `libcap.so.2` | 67 640 | `60138cb3763b9d8ebbbfc6d6c4da3c129e797e3e6f0e074775c9510fa90b4301` | 67 672 | `04fe7a686bc90ffb6ae3c327612893853bbd5f88daf4acbfaec91014516ddaf8` |
| `libpcre2-8.so.0` | 788 960 | `9ccedd73c1df5f8edead9782830ef1bd7b1c3557ede65fc0efe09f8694434b91` | 788 992 | `1da866fb0b5a321780be4226fee6c27a96ba3f7e94d09c842e5615b4eeb04f51` |

副本与原件只差尾部 32 B 签名（大小均 +32）。夹具（宿主生成，放进卷根）：

| 夹具 | 大小 | sha256 |
|---|---|---|
| `lines.txt`（`banana`/`apple`/`cherry`） | 20 | `64112a2c204881f4aac7da9ffd84a2b0412a193ae9b3773cbab04ff947d2b92c` |
| `lines2.txt`（`banana`/`APPLE`/`cherry`） | 20 | `845c62fb09b40f5922018692a3f59a055c24890b9989596acb06418b631da7f2` |
| `awk1.awk`（`{ print NR, $1 }`） | 17 | `a4c7842704bf197674782296e93895050f1d9ba9d089c92c457cc3d297e85ecc` |
| `hello.txt.gz` | 37 | `2b8ea66c6eec2dd56922a2ec7d4080599c1b0672d13c66ec4dfbcf2790cc8556` |
| `hello.txt`（卷上预置，未改） | 17 | `c045930cb41c95b02754dcee03b4816855998987e6fa60a64677d87998d9f676` |

### 4.3 QEMU 实跑读数（L2，2026-12-26）

4 个 boot（A/B/C/D）各自一次启动、一次串口会话，逐条命令间隔 `--wait 8` 秒。下表「输出」只摘判据关心的行；
`[lxstat]` 是该命令后立即发 `lxstat` 的读数。

| # | 命令 | 输出 | 退出码 | `[lxstat]` |
|---|---|---|---|---|
| A1 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/gzip -dc /mnt/ram/hello.txt.gz` | `ark la64 vfs ok` | 0 | `handled=31 enosys=0 efault=0 other=1 mprotect=4` |
| A2 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/mawk -f /mnt/ram/awk1.awk /mnt/ram/lines.txt` | `1 banana` / `2 apple` / `3 cherry` | 0 | `handled=49 enosys=0 efault=0 other=5 mprotect=6` |
| A3 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/diff /mnt/ram/lines.txt /mnt/ram/lines2.txt` | `2c2` / `< apple` / `---` / `> APPLE` | 1 | `handled=53 enosys=0 efault=0 other=15 mprotect=4` |
| A4 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/diff /mnt/ram/lines.txt /mnt/ram/lines.txt` | 无输出 | 0 | `handled=44 enosys=0 efault=0 other=14 mprotect=4` |
| A5 | `exec /mnt/ram/gzip -dc /mnt/ram/hello.txt.gz`（无 `LD_LIBRARY_PATH`） | `error while loading shared libraries: libc.so.6: cannot open shared object file: No such file or directory` | 127 | `handled=3 enosys=0 efault=0 other=10 mprotect=0` |
| B1 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sed -n 2p /mnt/ram/lines.txt` | `apple` | 0 | `handled=67 enosys=0 efault=0 other=4 mprotect=10` |
| B2 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/sed s/banana/BANANA/ /mnt/ram/lines.txt` | `BANANA` / `apple` / `cherry` | 0 | `handled=67 enosys=0 efault=0 other=4 mprotect=10` |
| B3 | `exec /mnt/ram/sed -n 2p /mnt/ram/lines.txt`（无 `LD_LIBRARY_PATH`） | `error while loading shared libraries: libacl.so.1: cannot open shared object file: No such file or directory` | 127 | `handled=3 enosys=0 efault=0 other=10 mprotect=0` |
| B4 | `rm /mnt/ram/libc.so.6` 后再跑 B1 | `error while loading shared libraries: libc.so.6: cannot open shared object file: No such file or directory` | 127 | `handled=24 enosys=0 efault=0 other=11 mprotect=2` |
| C1 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/grep -n apple /mnt/ram/lines.txt` | `2:apple` | 0 | `handled=58 enosys=0 efault=0 other=16 mprotect=6` |
| C2 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/grep -c a /mnt/ram/lines.txt` | `2` | 0 | `handled=58 enosys=0 efault=0 other=16 mprotect=6` |
| C3 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/grep zzz /mnt/ram/lines.txt` | 无输出 | 1 | `handled=56 enosys=0 efault=0 other=15 mprotect=6` |
| C4 | `exec /mnt/ram/grep -n apple /mnt/ram/lines.txt`（无 `LD_LIBRARY_PATH`） | `error while loading shared libraries: libpcre2-8.so.0: cannot open shared object file: No such file or directory` | 127 | `handled=3 enosys=0 efault=0 other=10 mprotect=0` |
| D1 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/ls /mnt/ram/hello.txt` | `/mnt/ram/hello.txt` | 0 | `handled=65 enosys=0 efault=0 other=11 mprotect=10` |
| D2 | `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/ls /mnt/ram` | 24 行（含 `hello.txt`、`libc.so.6`、`ls`、`lines.txt`、`libselinux.so.1`、`libcap.so.2`、`libpcre2-8.so.0`、`lib64`，其余为卷上预置 blob），无 `cannot access` 之类错误行 | 0 | `handled=69 enosys=0 efault=0 other=11 mprotect=10` |
| D3 | `exec /mnt/ram/ls /mnt/ram/hello.txt`（无 `LD_LIBRARY_PATH`） | `error while loading shared libraries: libselinux.so.1: cannot open shared object file: No such file or directory` | 127 | `handled=3 enosys=0 efault=0 other=10 mprotect=0` |

- **§2.1–2.5 逐条**：Boot A 4 条正向（A1–A4）输出、退出码（0/0/1/0）、`enosys=0`、`efault=0`、`handled` = 31 / 49 /
  53 / 44 均 ≥10 ✅；Boot B B1/B2 输出 `apple` 与 `BANANA`/`apple`/`cherry`、退出码 0、`handled` 67 ≥10 ✅，B4
  `rm libc.so.6` 后 127 ✅；Boot C C1 `2:apple`、C2 `2`、C3 无输出且退出码 1、`handled` 58 / 58 / 56 ≥10 ✅；
  Boot D D1 `/mnt/ram/hello.txt`、D2 退出码 0 且列名齐全、无错误行、`handled` 65 / 69 ≥10 ✅；通用反假绿 5 条
  （A5/B3/C4/D3 各去掉 `LD_LIBRARY_PATH`，B4 删 `libc.so.6`）全部 127、无挂死 ✅。
- **实测口径说明（B3）**：`ARKRTOS_ELF_INTERP_ROOT = "/mnt/ram"` 时 `ld.so` 仍能从卷根找到 `libc.so.6`，所以
  `sed` 无 `LD_LIBRARY_PATH` 时先报缺的是 `libacl.so.1`（不是 `libc.so.6`）；`ls` 同理先报缺 `libselinux.so.1`，
  `grep` 先报缺 `libpcre2-8.so.0`，只有 `gzip`（只依赖 libc）报缺 `libc.so.6`。判据只要求「退出码 127」，按实测登记。
- **直方图（正向命令，按 `lxstat` 显示名；`statx(291)`、`mincore(232)`、`prctl(167)`、`sigaltstack(132)`、
  `statfs(43)` 在 `g_lxstat_names[]` 中无名字，显示为 `?`）**：
  - A1 gzip：`brk×3 faccessat×1 openat×3 read×3 statx(291)×2 mmap×5 munmap×1 mprotect×4 close×3 set_tid_address
    set_robust_list rseq prlimit64 getrandom write exit_group`。
  - A2 mawk：`brk×3 faccessat×1 openat×4 read×6 statx×4 mmap×9 munmap×4 mprotect×6 close×6 set_tid_address
    set_robust_list rseq prlimit64 getrandom clock_gettime×1 ioctl×3`。
  - A3 diff（有差异）：`brk×3 faccessat×1 openat×4 read×5 statx×4 mmap×5 munmap×1 mprotect×4 close×4
    set_tid_address set_robust_list rseq prlimit64 getrandom mincore(232)×23 sigaltstack(132)×1`。
  - A4 diff（同文件）：`brk×3 faccessat×1 openat×3 read×1 statx×2 mmap×5 munmap×1 mprotect×4 close×3
    set_tid_address set_robust_list rseq prlimit64 getrandom mincore×23 sigaltstack×1`。
  - B1/B2 sed：`brk×3 faccessat×3 openat×5 read×6 statx×6 mmap×16 munmap×7 mprotect×10 close×6 set_tid_address
    set_robust_list rseq prlimit64 getrandom statfs(43)×1 ioctl×1`。
  - C1/C2 grep：`brk×3 faccessat×1 openat×4 read×4 statx×6 mmap×8 munmap×3 mprotect×6 close×5 set_tid_address
    set_robust_list rseq prlimit64 getrandom mincore×23 sigaltstack×1`；C3 grep（无匹配）少 1 条 `statx`（×5）。
  - D1 ls（单文件）：`brk×3 faccessat×3 openat×4 read×4 statx×7 mmap×16 munmap×7 mprotect×10 close×6
    set_tid_address set_robust_list rseq prlimit64 getrandom prctl(167)×6 statfs×1`；D2（目录）多 1 条 `openat`
    与 1 条 `close`（各 ×5 / ×7）。
- **负返回（正常探测失败，不是缺口）**：A1 `faccessat -2 ×1`；A2 `faccessat -2`、`clock_gettime -38`（见下）、
  `ioctl -25 ×3`；A3/A4 `mincore -12 ×7 / ×8`（缓冲区探测超出映射窗口）与 `ioctl -25`；B1/B2 `faccessat -2 ×3`、
  `ioctl -25 ×1`；C1/C2 `mincore -12 ×6`、`statx -2 ×1`、`ioctl -25 ×1`；C3 `mincore -12 ×7`、`statx -2 ×1`；
  D1/D2 `prctl -22 ×4`（见下）、`faccessat -2 ×2`、`ioctl -25 ×2`；5 条反假绿（A5/B3/B4/C4/D3）都是
  `openat -2 ×4` + `statx -2 ×4`（B4 另有 `openat -2` 的前缀失败）。
- **两处如实登记（不在本批判据内，不改实现）**：① mawk 的 `clock_gettime(CLOCK_REALTIME=0)` 回 `-38`（`-ENOSYS`），
  是既有约定（`lx_clock_gettime()`：本机无墙钟，不拿开机时长冒充墙钟），mawk 容错后输出正确；② `ls` 经 libcap 调
  `prctl(PR_CAPBSET_READ=23, cap)` 探测 capability bounding set，本层 `lx_prctl()` 只认 comm/dumpable/no_new_privs
  等少数 option，未知 option 按 Linux 同义回 `-EINVAL`（`-22`），`ls` 正常继续。
- **过程读数**：4 个 boot 各一次串口会话即通过，无重跑；单次上传 4 MB 卷上约 3.0–3.4 MB 逐块 `fs put`（256 B/块、
  每块等 ACK）约 5–6 分钟，Boot A 结束时内核 tick≈370 000 ms。串口零 `FAIL`/`FATAL`。

### 4.4 局部验证读数

- 宿主局部档（32 位 mingw32，仅 `linuxabi`/`linuxabifork`/`linuxabifutex` 三档，未跑覆盖率门禁）：
  `CASE linuxabi rc=0 checks=LINUX-ABI HOST OK 14558 checks, 0 failed nfail=0`、
  `CASE linuxabifork rc=0 checks=LINUX-ABI HOST OK 17201 checks, 0 failed nfail=0`、
  `CASE linuxabifutex rc=0 checks=LINUX-ABI HOST OK 15755 checks, 0 failed nfail=0`（本批未改源码与断言，读数与 T121 一致）。
- 告警：`tools/warn_gate.py` `WARN-GATE OK`（322 个宿主可编 TU，十二条告警选项零告警）、`EXIT=0`。
- 文档检查：回填后 `check_encoding_eol()`、`check_doc_index()` 均通过（局部检查，未跑全量 `ci_gate`）。

### 4.5 提交、工作区与未达成项

- **提交链**（均逐文件 `git add`、只推 `origin master`）：`b751be7`（T122 起批冻结：本判据 + `docs/README.md`/
  `docs/README.en.md` 索引行）+ 回填提交（本 §4 + 已知限制 zh/en + 路线图 1 行 + 欠账盘点 blob 法）。**无独立实现提交**
  （本批未改生产代码与测试，如实登记）。
- **工作区**：回填提交只含上述 5 个文档文件；214 项历史未跟踪残留原样保留、不入提交、不删除。
- **未达成项 / 边界**：① 只 QEMU L2 证据，不声称真机；② 4 MB 卷容量限制使本批分 4 个 boot、只覆盖 6 个程序，
  `bash`、`lua5.4`、`tar`、`sqlite3` 等更大样本仍未跑（留待后续批次，需扩卷或换更大存储几何）；③ 本批实跑观测到
  `prctl(PR_CAPBSET_READ)` 回 `-EINVAL`、`clock_gettime(CLOCK_REALTIME)` 回 `-ENOSYS` 两处，均不在本批判据内、
  不影响样本输出，如实登记不改实现；④ 未跑全量 `ci_gate` 与 13 档覆盖率并集（待用户许可；并集沿用 T118：
  24252/24647 = 98.3974%、未覆盖 395 行）。

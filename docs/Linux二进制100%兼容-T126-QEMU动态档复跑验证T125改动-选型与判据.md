# T126：用 QEMU LA64 动态档复跑 bash / tar / lua5.4 / sqlite3——验证 T125 两处改动在真动态程序上生效（选型与判据，起批前冻结）

日期：2026-12-27　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按用户指令「继续，用 T123 的 QEMU LA64 动态档复跑 bash/tar/lua5.4/sqlite3，确认目录 fd fsync 与 coarse clockid 在真动态程序上生效」，本批在 HEAD（T125 已合入，`61861eb`）的只读副本上重建 QEMU LA64 动态档镜像，复用 T123 的 13 个签名副本与 4 个夹具、按 T123 Boot A 同一命令序列复跑；用串口 `lxstat` 的负返回环与 `other` 计数观测 T125 两处改动在真动态程序上的生效：`lua5.4` 不再出现 `clock_gettime(CLOCK_REALTIME_COARSE=5)` 的 `-EINVAL`、`sqlite3` 写库不再出现 `fdatasync`(nr 83) 对目录 fd 的 `-EINVAL`，并用「仅回退 T125 两处实现」的对照镜像复跑同一命令序列证明差异来自这两处改动。本批不改生产代码与测试（除非实跑暴露偏差，按流程另行处理）。

## 1. 选型

### 1.1 逐条事实

- **T125 已合入 HEAD 的两处实现改动**（`2a6ee9b`，`kernelsrc/src/arkrtos_linux_abi.c`）：
  1. `lx_clock_gettime`/`lx_clock_getres` 白名单加入 `LX_CLOCK_REALTIME_COARSE(5)`/`LX_CLOCK_MONOTONIC_COARSE(6)`，`5` 与 `0` 一样加 `s_wall_epoch_ms`，`6` 与 `1` 一样只取单调毫秒；`lx_clock_nanosleep` 白名单未放行 5/6（仍 `-EINVAL`）。
  2. `lx_fd_is_file` → `lx_fd_is_syncable`，接受 `LX_FD_FILE || LX_FD_DIR`（唯一调用点 `lx_fsync`，即 fsync(82)/fdatasync(83) 共用实现）；管道/socket/控制台仍 `-EINVAL`，坏 fd 仍 `-EBADF`。
- **T123 Boot A 的对照读数**（同一套 13 个签名副本 + 4 个夹具、同一命令序列，只读复核；T123 §4.3）：
  - `lua5.4 -v`：`lxstat: handled=60 enosys=0 efault=0 other=4 mprotect=10`；负返回环 `fail: last 4 of 4 negative returns` 含 `nr 113 clock_gettime ret -22 arg 00000005` ×2（另 `faccessat -2`、`ioctl -25 arg 00000001 802c542a`）；直方图 `nr 113 clock_gettime x2`。
  - `lua5.4 t.lua`：`handled=67 ... other=4`；负返回环 `last 4 of 4` 同样含 `nr 113 clock_gettime ret -22 arg 00000005` ×2 与 `faccessat -2`、`ioctl -25`；直方图 `nr 113 clock_gettime x2`。
  - `sqlite3` 建表/插值/查询命令：`handled=171 ... other=28`；负返回环 `fail: last 8 of 28` 含 `nr 83 ? ret -22 arg 00000005 00000000 00000000` ×2，另 `nr 291 ? ret -2` ×5、`nr 29 ioctl ret -25 arg 00000001 802c542a` ×1（题头与位置为环中实见）。
  - `sqlite3` 查询（`select a*2`）命令：`handled=143 ... other=22`；负返回环 `last 8 of 22` 含 `nr 291 ? ret -2` ×5、`nr 56 openat ret -2` ×1、`nr 29 ioctl ret -25` ×1，**不含 nr 83**（环只保留最后 8 条，更早的 14 条不在输出中，故查询命令的 `other` 是否因 T125 减少不作硬断言，只要求环中不出现 `nr 83 ... ret -22 arg 00000005` 且 `other ≤ 22`）。
  - `bash` 三条（`--version`/`t.sh`/`t7.sh`）与 `tar` 三条（`-cf`/`-tf`/`-xOf`）正向输出与退出码见 T123 §4.3 表；`bash --version` 的 `other=4`、`bash t.sh` 的 `other=13` 中无 `arg 00000005` 的 `-22`（与 T125 无直接关系，本批只要求不回归）。
- **观测通道**（T123 既有，未改内核）：串口 `lxstat` 输出三部分——计数行 `lxstat: handled=H enosys=0 efault=0 other=N mprotect=M`（`other` = 负返回（错误码 < 0）总条数）、按 syscall 号的前 16 槽直方图、负返回环 `fail: last K of N negative returns (oldest first)`。环容量 8（`K = min(N, 8)`），只保留最近 8 条负返回，且**成功返回的调用不进入负返回环**。因此：
  - 对 `lua5.4`（`other=4 ≤ 8`，环含全部负返回）：T125 后两条 `clock_gettime` 若由 `-22` 转成功，`other` 应精确由 4 降为 2，环应只剩 `faccessat -2` 与 `ioctl -25`，直方图 `nr 113 clock_gettime x2` 仍在（调用仍发生）。这是强判据。
  - 对 `sqlite3` 建表（`other=28`，环只留最后 8 条）：T125 后环中 2 条 `nr 83 ? ret -22 arg 00000005` 应消失，`other` 应严格小于 28（至少 2 条由失败转成功；若更早的负返回里还有 `clock_gettime(5)` 则更少）；环中仍应有 `nr 291 ? ret -2` 与 `nr 29 ioctl ret -25`，证明环在工作。
  - **诚实边界**：`lxstat` 看不到成功调用的返回值，「`fdatasync` 回 0」与「`clock_gettime(5)` 回 0」不是由串口直接读出的，而是由「不再计入负返回 + `other` 精确/严格减少 + 调用直方图仍在」推断，与 T125 宿主断言 `t_t125`（直接断言目录 fd `fsync`/`fdatasync` 回 0、`clock_gettime(5)` 与 `0` 同读数）互为证据；不声称串口直接观测到 0。
- **对照镜像（反假绿 / 归因）**：同一 HEAD 副本上**只回退 T125 两处实现**（`lx_clock_gettime`/`lx_clock_getres` 白名单去掉 5/6；`lx_fd_is_syncable` 只认 `LX_FD_FILE`），其余与 HEAD 相同，重建动态档镜像，跑与 Boot A 完全相同的命令序列；预期 `lua5.4 -v`/`t.lua` 的 `other=4` 与 `nr 113 clock_gettime ret -22 arg 00000005` ×2、`sqlite3` 建表的 `other=28` 与 `nr 83 ? ret -22 arg 00000005` ×2 全部重现。对照镜像只留在临时目录，不入库、不提交。
- **构建口径（与 T123 §4.4 相同）**：主仓 HEAD 只读副本（`git archive HEAD` 解出，不改主仓）；动态档 `make -f example/qemu_loongarch64/Makefile WIN_VA=0x120000000 EXTRA_CFLAGS="-DARKRTOS_USE_DYNLOAD=1 -DARKRTOS_LINUX_ABI_SYSSTAT=1 -DARKRTOS_USE_PAGING_FILEMAP=1 -DARKRTOS_USE_PAGING_DEMAND=1 -DARKRTOS_USE_LINUX_SCHED=1 -DARKRTOS_USE_LWIP=1 -DARKRTOS_USE_LINUX_SOCKET=1 -include <interp_root_probe.h>"`（探针头重写 `ARKRTOS_ELF_INTERP_ROOT "/mnt/ram"`、`ARKRTOS_QEMU_APP_SIZE 0xC00000u`、`ARKRTOS_ELF_INTERP_BASE (ARKRTOS_ELF_WINDOW_BASE + 0x00280000u)`、`ARKRTOS_ELF_INTERP_SIZE 0x80000u`——与 T123 同内容的临时头文件，新文件名放临时目录）。
- **样本与夹具**：直接只读复用 T123 的 13 个签名副本与 4 个夹具（`t.sh`/`t7.sh`/`t.lua`/`lines.txt`），上传前逐文件核 sha256 与 T123 §4.2 表一致；不改字节、不重新生成。
- **驱动参数**：`--boot 15 --quiet --wait 10`；`--pre` 3 条（`ls /mnt/ram`、`rm /mnt/ram/cap.bin`、`mkdir /mnt/ram/lib64`）；`--put` 17 条（`ld-linux-loongarch-lp64d.so.1` → `/lib64/...`，其余 12 个 → `/`，4 个夹具 → `/`）；随后 14 条 `exec` 命令各跟一条 `lxstat`（共 28 条 `--cmd`），末尾 `ls /mnt/ram` 与 `ls /mnt/ram/lib64`。两次 boot（HEAD 镜像、对照镜像）串行跑，避免并发干扰。

### 1.2 诚实边界

1. **改动范围**：本批**不改生产代码与测试**（`kernelsrc/`、`example/`、`tools/` 零改动）；若实跑暴露与 §2 判据不符的偏差，如实登记并停下报告，另按流程处理（不改本判据数值）。仓库改动只有文档：本判据、`docs/README.md`/`docs/README.en.md` 索引、`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md` §八、`docs/Linux二进制100%兼容-口径与路线图.md` 1 行、T125 文档 §4.6 回指一行。
2. **不造假**：读数照实（缺项写缺项，达不到写达不到）；不修改 T123 资产；不删任何文件（副本、日志、临时脚本全保留，新文件一律新命名，不覆盖 T123 日志）；不 `git add .`/`-A`，逐文件 `git add`；只推 `origin master`；214 项历史未跟踪残留原样保留。
3. **只 QEMU L2**：不声称真机；对照镜像仅是本次临时验证件，不入库、不提交；结论只覆盖本次样本版本（T123 §4.2 的 sha256）与本次构建。
4. **观测限制**：`lxstat` 负返回环容量 8、只记负返回；`sqlite3`/`bash`/`tar` 的调用总数（`handled`）与直方图只列前 16 槽；`other` 减少的归因靠对照镜像重现「旧负返回」来闭合（对照是归因证据，不是本批新实现）。§2 判据 5 对查询命令只设「环中无 nr 83 -22、`other ≤ 22`」，不设精确值（环只保留最后 8 条，更早条目不可见）。
5. **不改冻结判据数值**：T105–T125 判据 §2 原文不动；T125 文档只在 §4.6 加一行 T126 回指，不改其 §2。
6. **文档口径**：新增/修改文档不写本机绝对路径、工具链路径、探针路径；中文配英文（README zh+en 同步）；不用 ASCII 示意图；编码/换行按各文件既有约定；`ci_gate.check_encoding_eol()` 与 `check_doc_index()` 通过。
7. **全量门禁权限**：本批只做 QEMU 动态档复跑与文档回填，不跑全量 `ci_gate`（未获本轮许可）；不跑宿主 13 档/并集（T125 已回填，本批不改代码）。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **构建（正向）**：HEAD 只读副本的动态档镜像构建 `EXIT=0`、构建日志 0 条 warning（镜像大小登记）；串口几何自证含 `[FS] blk ram0 found=1 init=1 size=12582912`（Boot A 或同镜像短 boot）。
2. **样本一致（正向）**：上传 13 个签名副本与 4 个夹具前逐文件核 sha256 与 T123 §4.2 表一致；Boot A 末尾 `ls /mnt/ram` 项数 ≥ T123 的 36 且含 `bash`/`tar`/`lua5.4`/`sqlite3` 与 9 个依赖库、`lib64`；`ls /mnt/ram/lib64` 1 项 `ld-linux-loongarch-lp64d.so.1 201312`。
3. **正向输出与反假绿（同 T123 不回归）**：10 条正向命令输出与退出码同 T123 §4.3 表（bash 三条 0/0/7、tar 三条 0/0/0、lua5.4 两条 0/0、sqlite3 两条 0/0，逐条关键文本一致）、全部 `[lxstat] enosys=0 efault=0`、`handled ≥ 10`；4 条去 `LD_LIBRARY_PATH` 反假绿全部退出码 127，首缺库依次同 T123（`libtinfo.so.6`/`libacl.so.1`/`libreadline.so.8`/`libm.so.6`）。
4. **生效观测 A —— coarse clockid（lua5.4，强判据）**：`lua5.4 -v` 与 `lua5.4 t.lua` 两条命令后的 `[lxstat]`：`other` 精确为 2（T123 为 4）；负返回环为 `last 2 of 2`，其中**没有** `ret -22 arg 00000005`，仍保留 `faccessat ret -2` 与 `ioctl ret -25 arg ... 802c542a`；直方图仍含 `nr 113 clock_gettime x2`（调用仍发生、不再失败）；`handled` 与 `enosys=0 efault=0` 同 T123（60 / 67）。
5. **生效观测 B —— 目录 fd fsync/fdatasync（sqlite3）**：`sqlite3` 建表命令后的 `[lxstat]`：负返回环中**没有** `nr 83 ? ret -22 arg 00000005`；`other` 严格小于 28（至少 2 条转成功）；环中仍含 `nr 291 ? ret -2` 与 `nr 29 ioctl ret -25 arg 00000001 802c542a`；`handled`/`enosys=0 efault=0` 同 T123（171）。`sqlite3` 查询命令后的 `[lxstat]`：环中没有 `nr 83 ? ret -22 arg 00000005`，`other ≤ 22`，`handled=143`、`enosys=0 efault=0`。
6. **对照镜像（反假绿 / 归因）**：只回退 T125 两处实现的对照镜像跑同一 Boot A 命令序列，应重现 T123 形态——`lua5.4 -v` 与 `lua5.4 t.lua` 的 `[lxstat]` `other=4`、环含 `nr 113 clock_gettime ret -22 arg 00000005` ×2；`sqlite3` 建表 `other=28`、环含 `nr 83 ? ret -22 arg 00000005` ×2；10 条正向命令的输出与退出码仍同 T123（对照镜像本身构建成功、样本加载成功）。
7. **不变面（正向）**：仓库生产代码与测试零改动（`kernelsrc/`、`example/`、`tools/` 相对 HEAD 无 diff；仅文档与 README 索引行改动）；不改 `tools/`、不改门禁/基线/档位；工作区 214 项历史未跟踪残留原样保留、不入提交。
8. **文档一致性**：本判据 §4 回填；`docs/已知限制.md`/`.en.md` 新增 T126 行并更新 T125 行「未跑 QEMU」边界（注明已由 T126 复跑）；`docs/欠账盘点.md` §八 `arkrtos_linux_abi` 行同步；`docs/Linux二进制100%兼容-口径与路线图.md` 1 行；T125 文档 §4.6 回指一行；`docs/README.md`/`docs/README.en.md` 索引同步（zh+en）；`check_encoding_eol()`、`check_doc_index()` 通过；文档不出现本机绝对路径/工具链路径/探针路径。
9. **提交流程**：冻结提交只含本判据 + 两个 README 索引；回填提交含 §4 与其余文档；均逐文件 `git add`，不 `git add .`/`-A`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 读数（临时目录，不提交）：HEAD 只读副本动态档构建（`EXIT`、warning 条数、镜像大小）、样本 sha256 核对表、Boot A 逐命令读数表（输出/退出码/`[lxstat]` 计数与直方图/负返回环）、HEAD 镜像与对照镜像的负返回环前后对照表、文档检查结论。
- 回填：本判据 §4（构建、样本核对、Boot A 读数、生效观测 A/B 前后对照、对照 boot 读数、不变面与提交链）；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md`（§八）；`docs/Linux二进制100%兼容-口径与路线图.md` 1 行；T125 文档 §4.6 回指一行。

## 4. 验证读数（2026-12-27 回填，不改 §2 判据数值）

### 4.1 构建（§2.1，HEAD 只读副本与对照副本）

- **HEAD 只读副本**（`git archive HEAD`，HEAD = 冻结提交 `39e77b4`）：`make -f example/qemu_loongarch64/Makefile -j8 WIN_VA=0x120000000` + §1.1 的 7 个 `-D` 与探针头 `-include`（探针头放临时目录、新文件名），`EXIT=0`、构建日志 `warning:` **0 条**、镜像 `ark_qemu_la64.elf` **5 812 456 B**。
- **对照副本**（同 HEAD，仅回退 T125 两处实现：`lx_clock_gettime`/`lx_clock_getres` 白名单去掉 5/6、`lx_fd_is_syncable` 只认 `LX_FD_FILE`，`kernelsrc/src/arkrtos_linux_abi.c` 三处，diff 核实过）：同一构建命令，`EXIT=0`、0 warning、镜像 **5 811 824 B**（比 HEAD 小 632 B）。
- **几何自证**（两镜像各自短 boot）：均含 `[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`、`[FS] format rc=0`、`[FS] vfs_init rc=0`、`[FS] PASS` ✅。

### 4.2 样本核对（§2.2）

- 上传前对 13 个签名副本 + 4 个夹具（`t.sh`/`t7.sh`/`t.lua`/`lines.txt`）逐文件核 sha256，17/17 与 T123 §4.2 表一致（`sha256sum -c` 全部 OK）✅。
- HEAD 镜像 Boot A 末尾 `ls /mnt/ram` **36 entries**（含 `bash`、`tar`、`lua5.4`、`sqlite3`、9 个依赖库 `libc.so.6`/`libm.so.6`/`libtinfo.so.6`/`libreadline.so.8`/`libz.so.1`/`libacl.so.1`/`libselinux.so.1`/`libpcre2-8.so.0`/`lib64`（<dir>），另 `x.tar` 10240、`t.db` 8192 与 4 个夹具）；`ls /mnt/ram/lib64` **1 entry** `ld-linux-loongarch-lp64d.so.1 201312` ✅。

### 4.3 HEAD 镜像 Boot A 读数（§2.3–§2.5）

单次 QEMU 会话，命令行与 `--boot 15 --quiet --wait 10`、3 条 `--pre`、17 条 `--put`、14 条 exec + 14 条 `lxstat` + 末尾 2 条 `ls` 均与 T123 Boot A 相同；驱动 `DRIVER-EXIT=0`、`rc=0`，一次通过无重跑。

| # | 命令（`exec LD_LIBRARY_PATH=/mnt/ram …`） | 输出 | 退出码 | `[lxstat]`（handled / other / mprotect） |
|---|---|---|---|---|
| 1 | `bash --version` | `GNU bash, version 5.3.15(1)-release (loongarch64-unknown-linux-gnu)` | 0 | 40 / 4 / 6 |
| 2 | `bash /mnt/ram/t.sh` | `bash-ok` / `42` / `item1` / `item2` / `item3` | 0 | 91 / 13 / 6 |
| 3 | `bash /mnt/ram/t7.sh` | 无输出 | 7 | 84 / 12 / 6 |
| 4 | `tar -cf /mnt/ram/x.tar -C /mnt/ram lines.txt` | 无输出（生成 `x.tar` 10240 B） | 0 | 89 / 12 / 10 |
| 5 | `tar -tf /mnt/ram/x.tar` | `lines.txt` | 0 | 75 / 4 / 10 |
| 6 | `tar -xOf /mnt/ram/x.tar lines.txt` | `banana` / `apple` / `cherry` | 0 | 75 / 3 / 10 |
| 7 | `lua5.4 -v` | `Lua 5.4.9  Copyright (C) 1994-2026 Lua.org, PUC-Rio` | 0 | **62** / **2** / 10 |
| 8 | `lua5.4 /mnt/ram/t.lua` | `lua-ok\t42` | 0 | **69** / **2** / 10 |
| 9 | `sqlite3 /mnt/ram/t.db "create table t(a); insert into t values(42); select a from t;"` | `-- warning: cannot find home directory; cannot read ~/.sqliterc` + `42` | 0 | **174** / **25** / 12 |
| 10 | `sqlite3 /mnt/ram/t.db "select a*2 from t;"` | 同 warning + `84` | 0 | **144** / **21** / 12 |
| 11 | 无 `LD_LIBRARY_PATH` → `bash --version` | `libtinfo.so.6: cannot open shared object file` | 127 | 3 / 10 / 0 |
| 12 | 无 `LD_LIBRARY_PATH` → `tar -tf` | `libacl.so.1: cannot open shared object file` | 127 | 3 / 10 / 0 |
| 13 | 无 `LD_LIBRARY_PATH` → `lua5.4 -v` | `libreadline.so.8: cannot open shared object file` | 127 | 3 / 10 / 0 |
| 14 | 无 `LD_LIBRARY_PATH` → `sqlite3 … select 1;` | `libm.so.6: cannot open shared object file` | 127 | 3 / 10 / 0 |

- **§2.3 正向输出与反假绿**：10 条正向命令输出与退出码逐条与 T123 §4.3 表一致（含 0/0/7、`lines.txt`、`banana`/`apple`/`cherry`、`Lua 5.4.9`、`lua-ok 42`、`42`/`84`）；10 条正向命令 `[lxstat]` 全部 `enosys=0 efault=0`；4 条去 `LD_LIBRARY_PATH` 全部 127 且首缺库依次 `libtinfo.so.6`/`libacl.so.1`/`libreadline.so.8`/`libm.so.6`，与 T123 相同 ✅。
- **§2.4 生效观测 A（coarse clockid）**：`lua5.4 -v` 与 `lua5.4 t.lua` 的 `other` 均为 **2**（T123 为 4）；负返回环分别为 `last 2 of 2`：`nr 48 faccessat ret -2` 与 `nr 29 ioctl ret -25 arg 00000001 802c542a`，**环中无 `nr 113 clock_gettime ret -22 arg 00000005`**；直方图仍含 `113:clock_gettime x2` ✅（调用仍发生、不再失败）。
- **§2.5 生效观测 B（目录 fd fsync/fdatasync）**：`sqlite3` 建表命令 `other=25`（< 28），负返回环 `last 8 of 25` 为 7 条 `nr 291 ? ret -2 arg ffffff9c …` + 末条 `nr 29 ioctl ret -25 arg 00000001 802c542a 20bf9c98`，**环中无 `nr 83 ? ret -22 arg 00000005`**；直方图与 T123 原始日志逐项相同（`brk×4 faccessat×3 openat×14 read×5 statx×35 mmap×19 munmap×9 mprotect×12 close×12 set_tid_address set_robust_list rseq prlimit64 getrandom ioctl×3 rt_sigaction×3 (+75)`）。`sqlite3` 查询命令 `other=21`（≤ 22），环 `last 8 of 21` 为 6 条 `nr 291 ? ret -2` + 1 条 `nr 56 openat ret -2` + 末条 `nr 29 ioctl ret -25`，**环中无 `nr 83`**；两条 `enosys=0 efault=0` ✅。
- **说明**：`lxstat` 只记负返回，见 §1.2 第 4 条；「`fdatasync` 回 0」「`clock_gettime(5)` 回 0」是由「不再计入负返回 + `other` 减少 + 调用直方图仍在」推断，与 T125 的 `t_t125` 宿主断言互为证据。

### 4.4 生效观测前后对照（T123 原始日志 vs HEAD 镜像本次 Boot A）


| 观测点 | T123 原始日志（2026-12-26，无 T125 改动） | 本次 HEAD（`39e77b4`，T125 已合入） |
|---|---|---|
| `lua5.4 -v` handled / other | 60 / 4 | 62 / 2 |
| `lua5.4 -v` 负返回环 | `last 4 of 4`，含 `nr 113 clock_gettime ret -22 arg 00000005` ×2、`faccessat -2`、`ioctl -25` | `last 2 of 2`，只剩 `faccessat -2`、`ioctl -25`，无 nr 113 -22 |
| `lua5.4 t.lua` handled / other | 67 / 4 | 69 / 2 |
| `lua5.4 t.lua` 负返回环 | 同上（含 nr 113 -22 ×2） | `last 2 of 2`，无 nr 113 -22 |
| lua 直方图 `clock_gettime` | `x2`（两次均 -EINVAL） | `x2`（两次均成功） |
| `sqlite3` 建表 handled / other | 171 / 28 | 174 / 25 |
| `sqlite3` 建表 负返回环（8 槽） | 含 `nr 83 ? ret -22 arg 00000005` ×2、`nr 291 ? ret -2` ×5、`nr 29 ioctl -25` ×1 | 无 nr 83 -22；7 条 `nr 291 ? ret -2` + 1 条 `nr 29 ioctl -25` |
| `sqlite3` 查询 handled / other | 143 / 22 | 144 / 21 |
| 其余 6 条正向命令 handled | 40 / 91 / 84 / 89 / 75 / 75 | 40 / 91 / 84 / 89 / 75 / 75（逐条相同） |
| 4 条反假绿 handled / other | 3 / 10 ×4 | 3 / 10 ×4 |

- **总数不变量**：`handled + other`（+ `enosys`/`efault` 均为 0）两条命令组与 T123 完全相同——`lua5.4 -v` 64、`t.lua` 71、`sqlite3` 建表 199、查询 165；`other` 下降量 2 / 2 / 3 / 1 即由 `-EINVAL` 转成功的调用数（lua 2 条 `clock_gettime(5)`；sqlite3 建表 2 条在环内 + 1 条在环外、查询 1 条在环外，均为 `fdatasync(83)`）。
- **直方图口径**：T123 §4.3 文字摘要把 `sqlite3` 建表的直方图写成「openat×12 statx×40」（与同节 #10 查询的直方图串了）；T123 **原始日志**的建表直方图是 `openat×14 statx×35 … (+75)`，与本次 HEAD 逐项一致。此处以原始日志为准登记，不改 T123 §2 判据数值。


### 4.5 对照镜像 Boot A 读数（§2.6，反假绿归因）

对照镜像（只回退 T125 两处实现）跑与 Boot A 完全相同的命令序列，`DRIVER-EXIT=0`、`rc=0`，一次通过。

| # | 命令 | 输出 / 退出码 | 对照 `[lxstat]`（handled / other / mprotect） | 与 T123 原始日志 |
|---|---|---|---|---|
| 1 | `bash --version` | 同 T123 / 0 | 40 / 4 / 6 | 一致 |
| 2 | `bash t.sh` | 同 T123 / 0 | 91 / 13 / 6 | 一致 |
| 3 | `bash t7.sh` | 无输出 / 7 | 84 / 12 / 6 | 一致 |
| 4 | `tar -cf` | 同 T123 / 0 | 89 / 12 / 10 | 一致 |
| 5 | `tar -tf` | `lines.txt` / 0 | 75 / 4 / 10 | 一致 |
| 6 | `tar -xOf` | `banana`/`apple`/`cherry` / 0 | 75 / 3 / 10 | 一致 |
| 7 | `lua5.4 -v` | `Lua 5.4.9` / 0 | **60 / 4** / 10 | 一致 |
| 8 | `lua5.4 t.lua` | `lua-ok 42` / 0 | **67 / 4** / 10 | 一致 |
| 9 | `sqlite3` 建表 | warning + `42` / 0 | **171 / 28** / 12 | 一致 |
| 10 | `sqlite3` 查询 | warning + `84` / 0 | **143 / 22** / 12 | 一致 |
| 11–14 | 无 `LD_LIBRARY_PATH` ×4 | 均 127，首缺库依次 `libtinfo.so.6`/`libacl.so.1`/`libreadline.so.8`/`libm.so.6` | 3 / 10 / 0 | 一致 |

- **重现 T123 形态**：`lua5.4 -v` 负返回环 `last 4 of 4` 含 `nr 113 clock_gettime ret -22 arg 00000005` ×2（另 `faccessat -2`、`ioctl -25`），`lua5.4 t.lua` 同；`sqlite3` 建表 `other=28`、环 `last 8 of 28` 含 `nr 83 ? ret -22 arg 00000005` ×2（另 `nr 291 ? ret -2` ×5、`nr 29 ioctl -25` ×1）；`sqlite3` 查询 `other=22`、环无 `nr 83`。对照镜像 14 条 `[lxstat]` 计数与直方图与 T123 原始日志**逐项完全相同（含 `handled`）**，10 条正向命令输出/退出码、4 条反假绿 127 均同 T123 ✅。
- **对照镜像 Boot A 末尾** `ls /mnt/ram` 36 entries、`ls /mnt/ram/lib64` 1 项（同 §4.2）✅。
- **归因结论**：同一 HEAD 代码、同一构建口径、同一命令行、同一样本，仅把 T125 两处实现回退，`clock_gettime(5)` 的 2×2 条与目录 fd `fdatasync(83)` 的 3+1 条 `-EINVAL` 就原样重现；HEAD 与对照镜像的全部差异只在 `lua5.4` 两条与 `sqlite3` 两条的 `handled`/`other`（`handled` 同量上升、`other` 同量下降，总数不变），其余 10 条命令 14 项读数逐项相同 → HEAD 的差异来自 T125 两处改动，不是环境或样本漂移。对照镜像只在临时目录保留，不入库、不提交。

### 4.6 偏离登记（§2 判据 4、5 文字里的 `handled` 口径）

- §2 判据 4、5 写「`handled` 与 `enosys=0 efault=0` 同 T123（60 / 67）」「`handled`/`enosys=0 efault=0` 同 T123（171）」「`handled=143`」。实跑 HEAD 为 **62 / 69 / 174 / 144**，不是 60 / 67 / 171 / 143。
- **口径原因**：`lxstat` 的 `handled` 是 `LX_STAT_HANDLED`，只在 `lx_finish` 里 rc ≥ 0（成功返回）时自增；`other` 计负返回（rc < 0）条数；`enosys`/`efault` 单独计数（本次全 0）。总调用数 = `handled + other + enosys + efault`。所以 T125 把「原本 `-EINVAL`」的调用改成功，必然使 `other` 下降、`handled` 同量上升，**总数不变**。T123 文档 §4.3 的「handled」列因此是「成功返回数」而非「总调用数」，§2 判据 4、5 的括注把它当成了总数沿用（判据原文不改数值，在此登记）。
- **核对**：`handled + other` 与 T123 完全相同——`lua5.4 -v` 64、`t.lua` 71、`sqlite3` 建表 199、查询 165；对照镜像（§4.5）的 `handled` 逐条等于 T123（60 / 67 / 171 / 143）也证明 `handled` 是成功返回数。判据 4、5 的核心（`other` 精确 2 / < 28 / ≤ 22，环中无 `clock_gettime(5) -22` 与 `nr 83 -22`，直方图 `clock_gettime x2` 仍在，`enosys=0 efault=0`）**全部达成**；其余 6 条正向命令与 4 条反假绿的 `handled`/`other` 与 T123 逐条相同。

### 4.7 不变面与文档检查（§2.7、§2.8）

- 生产代码与测试零改动：`kernelsrc/`、`example/`、`tools/` 相对 `39e77b4` 无 diff；本次仓库改动仅文档（本判据 §4、`docs/已知限制.md`/`.en.md`、`docs/欠账盘点.md` §八、`docs/Linux二进制100%兼容-口径与路线图.md` 1 行、T125 文档 §4.6 回指一行）；`docs/README.md`/`docs/README.en.md` 索引行在冻结提交已加，核对无缺行。
- 工作区 214 项历史未跟踪残留原样保留、未入提交；临时目录（只读副本、对照副本、日志、脚本）全保留，新文件一律新命名，未覆盖 T123 日志。
- 文档检查：`ci_gate.check_encoding_eol()` 与 `ci_gate.check_doc_index()` 通过（见 §4.8 提交链）。
- 未跑全量 `ci_gate`（未获本轮许可）；未改 `tools/`、门禁、基线、档位。

### 4.8 提交链（§2.9）

- 冻结 `39e77b4`（本判据 + `docs/README.md`/`docs/README.en.md` 索引行）→ 回填（本判据 §4 + `docs/已知限制.md`/`.en.md` 新增 T126 行并更新 T125 行边界 + `docs/欠账盘点.md` §八 `arkrtos_linux_abi` 行 + `docs/Linux二进制100%兼容-口径与路线图.md` 1 行 + T125 文档 §4.6 回指一行）→ `push origin master`；均逐文件 `git add`，未 `git add .`/`-A`。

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

## 4. 验证读数（待回填）

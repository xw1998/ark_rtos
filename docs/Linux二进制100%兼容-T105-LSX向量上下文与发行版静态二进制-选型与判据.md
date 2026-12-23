# T105：LSX 向量上下文板级启用与发行版静态二进制 busybox 跑出读数（选型与判据，起批前冻结）

日期：2026-12-22　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按用户指令「先开新批做 LSX 向量上下文支持，把 busybox 这类发行版静态二进制跑到出读数」：把 1477bdb 已实现的 LSX 向量寄存器上下文（`ARKRTOS_USE_LSX`：trap 帧 528→1040、EUEN.SXE、故意不置 ASXE）在 **qemu_loongarch64 板级默认启用**（Kconfig + defconfig + genboard guard 头），同步更新 `tools/lsx_gate.py` 为「默认开 / `-DARKRTOS_USE_LSX=0` 关档」的双向判据，并在启用后的镜像上用 **Debian 官方 loong64 `busybox-static` 1.38.0-3+b2**（直接解包件，不本地重编译）实跑出输出、退出码与 `lxstat` 读数；先冻结本判据推 gitee，再实现与回填。

## 1. 选型

### 1.1 逐条选型依据

- **前史（已落地、只差板级开关）**：LSX 向量上下文在提交 `1477bdb`（2026-11-21「LSX 向量寄存器按任务保存（EUEN.SXE + 帧 528->1040）」）已经实现——`kernelsrc/include/arkrtos_config.h` 提供 `ARKRTOS_USE_LSX`（裸默认 0、依赖 `ARKRTOS_USE_FPU=1` 的 `#error`）；`kernelsrc/port/loongarch/la64/arkrtos_context.S` 在开档时 `LA_FRAME_BYTES 1040`、`$vr0..$vr31` 存/取于 `528 + 16*i`（各 32 条）、EUEN 只置 SXE（bit1）不置 ASXE（bit2）；`arkrtos_port.c` 的 `LA_FR_SIZE`/`LA_FR_WORDS` 已跟随；`example/qemu_loongarch64/main.c` 在开档时编入 `[lsx]` 自检（两任务各 512 B 图案跨切换 50 轮）；`tools/lsx_gate.py` 有 6 项判据（开关默认 / 帧布局 / EUEN / 默认档 / 开档 / 解析器自检）。
- **缺口在板级**：`config/kconfig/board/Kconfig.qemu_loongarch64` 没有 `ARKRTOS_USE_LSX` 符号，`config/qemu_loongarch64_defconfig` 没有 `ARKRTOS_USE_LSX=y`，生成的 `board/qemu_loongarch64/arkrtos_board_config.h` 不定义该宏，所以 qemu_loongarch64 默认镜像 `ARKRTOS_USE_LSX` 仍是 0（不置 EUEN.SXE）。
- **上一轮实测根因（动机读数）**：直接下载 Debian 官方 loong64 包 `https://ftp.debian.org/debian/pool/main/b/busybox/busybox-static_1.38.0-3%2Bb2_loong64.deb`（sha256 `285fc665f17e38cd081beb354a31d0b8a2b5f331bd7a956bfe9957c8a43e794f`）解出的 `usr/bin/busybox`（2,111,216 B，sha256 `836b8232432a83c01790920c485ec28f40f2418be1fba80a5518f23b2f2d81f9`，静态 ET_EXEC，entry `0x1200dcd20`，PT_LOAD 在 `0x120000000` / `0x120208f20`）经 `tools/sign_payload.py` 签名（2,111,248 B，sha256 `a66abe2d473bad5f24db6d347eeb8ff6392e21eb2ec1893262618cc1a62503d4`）并 `fs put` 上传到 `/mnt/ram/busybox` 后：在 `WIN_VA=0x120000000`、未开 LSX 的镜像上能装载进入 PLV3，但在 `0x120005958` 落 `app fault ecode=16(other) badv=0x0 era=0x120005958 plv=3`（完整地址 `0x120005958`）；objdump 该处是 `vld $vr0,$r12,32`（LSX 128 位向量 load）——根因就是 EUEN.SXE 未置。对照样本：上一轮本地 musl 静态编译的 Lua 5.4.6 与 SQLite 3.45.1 不含向量指令、都已跑出输出/退出码/`lxstat` 读数，说明缺的正是 LSX 这一块。
- **本批选型一：板级默认启用 LSX，保持可裁剪**。
  - `Kconfig.qemu_loongarch64` 能力层在 `ARKRTOS_USE_FPU` 之后新增 `ARKRTOS_USE_LSX`（bool，default n，help 写清帧 1040、EUEN.SXE、不置 ASXE、板级默认开启、可用 `-DARKRTOS_USE_LSX=0` 压回）；
  - `config/qemu_loongarch64_defconfig` 增加 `ARKRTOS_USE_LSX=y`；
  - `tools/kconfig/genboard.py` 以 **guard** 模式渲染该宏（`#ifndef ARKRTOS_USE_LSX` / `#define ARKRTOS_USE_LSX 1` / `#endif`），再用生成器重出 `board/qemu_loongarch64/arkrtos_board_config.h`（不手改生成头，`board-config-generated` 检查保持通过）。guard 而不是 override 的理由：命令行 `EXTRA_CFLAGS="-DARKRTOS_USE_LSX=0"` 仍能无告警地压回 0（同一套构建趟里实测：`-include` 头与 `-D` 两种先后顺序最终值均为 0、无 warning），可裁剪性不丢；override 的 `#undef` 会把 `-D` 静默吃掉。
  - `kernelsrc/include/arkrtos_config.h` 的裸默认 0 与 `#error` 依赖检查原样保留（其它板/裸适配仍默认关、零变化）。
- **本批选型二：`tools/lsx_gate.py` 改成正反双向对照**。默认档已是 LSX 开，原 D 项「默认档不许有 `[lsx]`」不再成立，不能保留；改为：
  - A `switch-default`：`arkrtos_config.h` 默认仍 0 + FPU 依赖 `#error` 仍在（其它板可裁剪）、**新增 board-enable**：defconfig 有 `ARKRTOS_USE_LSX=y`、Kconfig 有该符号、生成头是 guard 形式且值 1；
  - B `frame-size`、C `euen`：原样保留（帧 1040、32 条 `528 + 16*i` 存/取、置 SXE 不置 ASXE）；
  - D `default-build`：默认档（无 EXTRA_CFLAGS）重建 + QEMU 实跑，必须出现两条 `[lsx] pre bad=0`、一条 `[lsx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS`，且 `[fcsr]` PASS 仍在（正向读数、且新功能不搞坏邻居）；
  - E `off-build`：`EXTRA_CFLAGS="-DARKRTOS_USE_LSX=0"` 重建 + QEMU 实跑，日志 `[lsx]` 必须 0 条、`[fcsr]` PASS 仍在（反向对照：证明 `[lsx]` 行确实来自开关而不是夹具无条件编入）；
  - F `parser-selfcheck`：解析器自检随两个新 judge 同步（好日志判绿、删 PASS/改 rounds/改 bad/删 pre 等坏日志判红）。
- **本批选型三：信号夹具默认按 LSX 档编译**。`example/qemu_loongarch64/Makefile` 的 `LXSIG_EXTRA` 原按 `EXTRA_CFLAGS` 含 `ARKRTOS_USE_LSX=1` 才加 `-mlsx -DLX_SIG_LSX=1`；默认档 LSX 开后改为「只有 `EXTRA_CFLAGS` 含 `ARKRTOS_USE_LSX=0` 时不加，否则默认加」，让默认档的信号帧快照也验 `$vr0` 向量区（`tools/linux_abi_gate.py` 的 `EXPECT_SIG_CHECKS = 31` 条数不变：默认档最后两条换成 vr0 的两条，原注释同步更新；不改该门禁的任何断言数值与逻辑）。
- **本批选型四：发行版静态二进制用 Debian 官方包直接解包件**。沿用上一轮已确认的参数 `WIN_VA=0x120000000`、`EXTRA_CFLAGS="-DARKRTOS_LINUX_ABI_SYSSTAT=1"`（`lxstat` 命令所需，本批不动 `ARKRTOS_LINUX_ABI_SYSSTAT` 的板级默认 0），`tools/sign_payload.py sign --key-header build/qemu_loongarch64/arkrtos_sign_key_local.h` 签名，`tools/realbin_run.py --put`（笔记：`--put` 的 guest 路径是卷内路径 `/busybox`，执行时是 `/mnt/ram/busybox`）。实测命令：`busybox echo ark-lsx-ok`、`busybox`（无参用法横幅）、`busybox cat /mnt/ram/hello.txt`、`lxstat`。不使用本地 musl 重编译的 busybox 冒充发行版二进制（那只能算上一轮对照样本）。

### 1.2 诚实边界

1. **只改 qemu_loongarch64 板级默认**：`arkrtos_config.h` 裸默认 0 不动，其它 LoongArch 板（LoongArch32 等）未在本批启用，需各自在 defconfig 开。
2. **不碰用户 WIP 与既有实现**：17 个 M 文件与未跟踪 WIP 文件全部不动（含 `arkrtos_port.c`、`arkrtos_elf.c`、`realbin_run.py` 等）；`arkrtos_context.S`、`start.S` 的 LSX 实现（1477bdb）原样复用、不改；本批代码改动只在 `config/kconfig/board/Kconfig.qemu_loongarch64`、`config/qemu_loongarch64_defconfig`、`tools/kconfig/genboard.py`、`board/qemu_loongarch64/arkrtos_board_config.h`（生成器重出）、`example/qemu_loongarch64/Makefile`（仅 `LXSIG_EXTRA` 条件）、`tools/lsx_gate.py`（D/E/A/F 判据改造 + board-enable）、`tools/linux_abi_gate.py`（仅注释同步，不改断言与逻辑）。
3. **不碰覆盖率与全量门禁**：不改 `tools/coverage_gate.py`、`tools/coverage_baseline.json`、不 `--update`；不自行跑全量门禁 / `ci_gate` / 13 档并集（须用户明确确认）；只跑局部：`tools/lsx_gate.py`、默认档示例实跑、必要时 `tools/linux_abi_gate.py` 局部验证。
4. **不改以前冻结文档的判据原文**：T104 及以前文档 §2 数值原样保留；本批只冻结 T105。
5. **不声称 LASX 支持**：EUEN.ASXE（bit2）仍故意不置、`$xr0..$xr31` 不保存，用到 LASX 的代码落显式故障（`Ecode=13 INE`），不是静默算错。
6. **Linux ABI 用户态文件系统仍只读**（本批不改）：`busybox` 的只读 applet（`echo`、无参用法、`cat` 只读文件）是目标读数；需要创建/写文件的 applet 仍按既有 `-EROFS`/`-ENOENT` 语义，不在本批承诺内。
7. **`lxstat` 的 `enosys` 不冻结为 0**：上一轮 Lua/SQLite 读到 `enosys=0`，busybox 自己探测了一个未实现号回 `-ENOSYS`（失败环第 1 条，`ret -38` 属正常探测），本批如实回填逐条计数与失败环，只冻结 `efault=0` 与 `handled>0`，不作「enosys=0」的虚假承诺。
8. **不含本机路径**：新增/修改的文档不写本机绝对路径、工具链路径、探针路径；`docs/欠账盘点.md` 含用户 WIP，修改走 blob 法（对 HEAD blob 与工作区副本做同样编辑），保持 `git diff --numstat -- docs/欠账盘点.md` 为 `2 2`，逐文件 `git add`，绝不 `git add .`。
9. **文档格式**：README/欠账盘点/已知限制 LF，`docs/Linux二进制100%兼容-口径与路线图.md` CRLF；中文页与英文页同步；`check_encoding_eol()` 与 `check_doc_index()` 直接调用通过。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **板级默认开（正向）**：`config/kconfig/board/Kconfig.qemu_loongarch64` 有 `config ARKRTOS_USE_LSX`、`config/qemu_loongarch64_defconfig` 有 `ARKRTOS_USE_LSX=y`、`board/qemu_loongarch64/arkrtos_board_config.h` 由 `tools/kconfig/genboard.py --board qemu_loongarch64` 重出且含 guard 形式的 `ARKRTOS_USE_LSX 1`、`genboard.py --board qemu_loongarch64 --check` 通过；默认档（无 EXTRA_CFLAGS）构建 **0 Warning** 且 QEMU 实跑出现两条 `[lsx] pre bad=0`、一条 `[lsx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS`，`[fcsr]` PASS 仍在。
2. **可裁剪（反向）**：`arkrtos_config.h` 裸默认仍为 `0` 且「LSX=1 需要 FPU=1」的 `#error` 保留；`EXTRA_CFLAGS="-DARKRTOS_USE_LSX=0"` 重建 **0 Warning** 且 QEMU 日志 `[lsx]` 条数 **0**、`[fcsr]` PASS 仍在。
3. **门禁 `tools/lsx_gate.py` 全过（7 项）**：A `switch-default`（含 board-enable）、B `frame-size`、C `euen`、D `default-build`（默认档须有 `[lsx]` 两条 pre + PASS 行 + `[fcsr]` PASS）、E `off-build`（`-DARKRTOS_USE_LSX=0` 须 0 条 `[lsx]` + `[fcsr]` PASS）、F `parser-selfcheck`（好日志判绿、坏日志按 4 种坏法判红）；退出码 0。
4. **发行版静态二进制正控（数值冻结）**：Debian `busybox-static_1.38.0-3+b2_loong64.deb`（sha256 `285fc665…a43e794f`）解出 `usr/bin/busybox`（2,111,216 B，sha256 `836b8232…2d81f9`）签名（2,111,248 B，sha256 `a66abe2d…62503d4`）并上传 `/busybox`（执行路径 `/mnt/ram/busybox`）；在 `WIN_VA=0x120000000 EXTRA_CFLAGS="-DARKRTOS_LINUX_ABI_SYSSTAT=1"`、板级默认 LSX 开的镜像上：
   - `exec /mnt/ram/busybox echo ark-lsx-ok`：stdout 含 `ark-lsx-ok`，且出现 `[ELF] /mnt/ram/busybox: finished after <N> ms (space 0, exit code 0)`；
   - `exec /mnt/ram/busybox`：stdout 含 `BusyBox v1.38.0 (Debian 1:1.38.0-3+b2) multi-call binary.`，且 `finished ... exit code 0`；
   - `exec /mnt/ram/busybox cat /mnt/ram/hello.txt`：stdout 含 `ark la64 vfs ok`，且 `finished ... exit code 0`；
   - 全程日志 `app fault` 条数 **0**（不得再现 `0x120005958` 的 `ecode=16`）；`lxstat` 输出 `efault=0`、`mprotect=1`、`handled >= 20`，逐条计数与失败环原样回填 §4。
5. **反假绿**：
   - **关 LSX 对照**：同一签名的 busybox 在 `-DARKRTOS_USE_LSX=0`（其余 Linux ABI / 窗口参数相同）的镜像上执行 `exec /mnt/ram/busybox echo ark-lsx-ok` 必须仍落 **显式故障**（`app fault` 非 0 条，`era=0x120005958`、`ecode=16` 的旧读数），不许被「默认开」掩盖；即跑通确实来自 SXE 打开与帧保存。
   - 读数必须来自 Debian 官方包直接解出件（sha256 冻结），不得用本地 musl 重编译件冒充发行版二进制；
   - LASX 仍不置 ASXE（C 项验 bit2 不置）、不保存，必须显式故障；不得为了「跑通」把 ASXE 打开或把显式故障改成静默；
   - `lsx_gate.py` 的 A/B/C/E/F 不得放水：默认 0 的 `#error` 检查、帧 1040 与 `528 + 16*i` 各 32 条、置 SXE 不置 ASXE、关档 0 条 `[lsx]`、解析器坏日志判红必须逐项保留；D 项默认档 PASS 行与 `[fcsr]` PASS 不得放宽成「有 `[lsx]` 字样即可」；
   - 不得改 `tools/coverage_gate.py` / `tools/coverage_baseline.json` / `--update`，不得跑全量 `ci_gate` 冒充局部验证。
6. **文档一致性**：T105 §4 回填；`docs/欠账盘点.md` §八（blob 法，diff 保持 `2 2`）；`docs/Linux二进制100%兼容-口径与路线图.md`（CRLF）；`docs/已知限制.md`/`.en.md`（LF）；`docs/QEMU模拟器移植与验证.md`/`.en.md` §5.31 同步「板级默认开 + 关档方式」；`docs/功能开关.md`/`.en.md` LSX 条同步；`docs/真实Linux二进制-需求清单与差距.md`/`.en.md` §5.7 同步；`docs/README.md` 与 `docs/README.en.md` 索引各加 T105 行；编码/换行校验通过。
7. **提交流程**：冻结提交只含 T105 判据文档 + 两个 README 索引，逐文件 `git add` 后 `git commit` + `git push origin master`；实现提交只含本批代码/门禁文件；回填提交只含 T105 §4 与各文档；均逐文件 add、不 `git add .`、不碰用户 WIP。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 实现：`Kconfig.qemu_loongarch64`、`config/qemu_loongarch64_defconfig`、`tools/kconfig/genboard.py`、`board/qemu_loongarch64/arkrtos_board_config.h`（生成器重出）、`example/qemu_loongarch64/Makefile`（`LXSIG_EXTRA` 条件）、`tools/lsx_gate.py`、`tools/linux_abi_gate.py`（仅注释）。
- 读数：`tools/lsx_gate.py` 7 项全过；默认档 QEMU 实跑 `[lsx]` 与 `[fcsr]` 读数；`-DARKRTOS_USE_LSX=0` 关档 0 条 `[lsx]` 读数；Debian busybox-static 实跑输出/退出码/`lxstat`（含关 LSX 对照的显式故障读数）。
- 回填：本判据 §4；`docs/欠账盘点.md` §八（blob 法）；路线图（CRLF）；`docs/已知限制.md`/`.en.md`；`docs/QEMU模拟器移植与验证.md`/`.en.md` 5.31；`docs/功能开关.md`/`.en.md`；`docs/真实Linux二进制-需求清单与差距.md`/`.en.md` 5.7；如加证据行则同步 `tools/evidence_levels.tsv` 与 `docs/验证载体分级.md` 中英。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

- 冻结提交 `501b3e2`（T105 判据文档 + README 中英索引）；实现提交 `823a18c`（Kconfig/defconfig/genboard/生成头/Makefile/lsx_gate/linux_abi_gate 注释，7 文件 +147/-51）。
- 板级默认开：`config/kconfig/board/Kconfig.qemu_loongarch64` 新增 `config ARKRTOS_USE_LSX`（bool，default n），`config/qemu_loongarch64_defconfig` 增加 `ARKRTOS_USE_LSX=y`，`tools/kconfig/genboard.py` 以 guard 模式生成 `board/qemu_loongarch64/arkrtos_board_config.h`（`#ifndef ARKRTOS_USE_LSX` / `#define ARKRTOS_USE_LSX 1` / `#endif`）；`python tools/kconfig/genboard.py --board qemu_loongarch64 --check` 输出 `is up to date`。`arkrtos_config.h` 裸默认仍 0、FPU 依赖 `#error` 保留。
- 构建（两档都 0 Warning）：
  - 默认档（`WIN_VA=0x120000000 EXTRA_CFLAGS="-DARKRTOS_LINUX_ABI_SYSSTAT=1"`，无显式 LSX 宏）：`make -f example/qemu_loongarch64/Makefile -j8` RC=0，`grep -ci warning` = 0；
  - 关档（同参数再加 `-DARKRTOS_USE_LSX=0`）：RC=0，`grep -ci warning` = 0。
- `tools/lsx_gate.py`（7 项）：`7 passed, 0 failed` / `LSX-GATE OK`——`switch-default` / `board-enable` / `frame-size` / `euen` / `parser-selfcheck` / `default-build` / `off-build`。默认档 QEMU 读数：两条 `[lsx] pre bad=0`（`out0=2779054080 pat0=2779054080 out16=3048542224 pat16=3048542224` 与 `out0=1515847680 pat0=1515847680 out16=1246367760 pat16=1246367760`）、`[lsx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (vr0..vr31 per task across switches)`，`[fcsr]` PASS 仍在；关档 `-DARKRTOS_USE_LSX=0` 日志 `[lsx]` 0 条、`[fcsr]` PASS 仍在。
- 发行版静态二进制正控（Debian `busybox-static_1.38.0-3+b2_loong64.deb` 直接解出件签名 2,111,248 B，`fs put: ok, 2111248 bytes in /busybox`；镜像 = 默认档 + `WIN_VA=0x120000000` + `EXTRA_CFLAGS="-DARKRTOS_LINUX_ABI_SYSSTAT=1"`）：
  - `exec /mnt/ram/busybox echo ark-lsx-ok`：stdout `ark-lsx-ok`，`[ELF] /mnt/ram/busybox: finished after 0 ms (space 1, exit code 0)`；
  - `exec /mnt/ram/busybox`：stdout 首行 `BusyBox v1.38.0 (Debian 1:1.38.0-3+b2) multi-call binary.` + 完整 usage 与 applet 列表，`finished after 0 ms (space 1, exit code 0)`；
  - `exec /mnt/ram/busybox cat /mnt/ram/hello.txt`：stdout `ark la64 vfs ok`，`finished after 0 ms (space 1, exit code 0)`；
  - 全程 `app fault` 0 条。
  - 注：本次读数里 `finished` 行的 `space` 字段为 `1`（预验证另一次启动读到 `space 0`）；该字段是 ELF 装载时取得的空闲分页空间槽号，随启动时序而变，不是 LSX 语义；`exit code 0` 与 stdout 与 §2 一致，§2 冻结原文不改，此处如实记录实际读数。
  - `lxstat`：
    ```
    lxstat: handled=20 enosys=1 efault=0 other=2 mprotect=1
      nr 214 brk                x5
      nr  96 set_tid_address    x1
      nr  99 set_robust_list    x1
      nr 293 rseq               x1
      nr 261 prlimit64          x1
      nr 278 getrandom          x1
      nr  78 ?                x1
      nr 226 mprotect           x1
      nr 167 ?                x1
      nr 174 getuid             x1
      nr  56 openat             x1
      nr  71 ?                x1
      nr 222 mmap               x1
      nr  63 read               x2
      nr  64 write              x1
      nr 215 munmap             x1
      (+2 calls on numbers past the 16-slot table)
    fail: last 3 of 3 negative returns (oldest first)
      nr 4294967295 ?                ret -38 arg 20200100 00000018 00000000
      nr  78 ?                ret -2 arg ffffff9c 201c2080 203faee0
      nr  71 ?                ret -9 arg 00000001 00000003 00000000
    ```
- 关 LSX 负对照（同一签名 busybox，`-DARKRTOS_USE_LSX=0 -DARKRTOS_LINUX_ABI_SYSSTAT=1` + `WIN_VA=0x120000000` 镜像）：`exec /mnt/ram/busybox echo ark-lsx-ok` 未打印 `ark-lsx-ok`、无 `finished`/exit code，持续落显式故障 `[LA64U] app fault ecode=16(other) badv=0x00000000 era=0x20005958 plv=3`，伴随 `full era=0x00000001_0x20005958`（即 `0x120005958`）；日志计 `app fault` 1588 条（窗口截断）。
- 局部校验：`ci_gate.check_encoding_eol()` → `ok encoding` / `ok mixed-eol`；`check_doc_index()` → `ok doc-index all 212 docs pages are indexed (zh + en)`。
- 未跑：全量 `ci_gate` 与 13 档覆盖率并集（按 §1.2 等用户明确确认）；未改 `coverage_gate.py` / `coverage_baseline.json`。

---

## 5. 后续订正（T107，不改 §2 判据数值）

- 本文 §4 把 `lxstat enosys=1` 读作「busybox 自带探测」并记成 `nr 4294967295`，属误读：真实未实现号是 99 `set_robust_list`（musl 启动无条件调用，`ARKRTOS_USE_LINUX_FUTEX` 关档时落 dispatch default 回 `-ENOSYS`），旧失败环写死占位符 `0xFFFFFFFF` 把号抹掉了。T107 把 `set_robust_list`/`get_robust_list` 移出 FUTEX 档、失败环改记真实号后，同一份签名 busybox 复跑 `lxstat handled=15 enosys=0 efault=0 other=1 mprotect=1`（见 [T107](Linux二进制100%兼容-T107-LASX向量上下文与lxstat-enosys修复-选型与判据.md) §4 与 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.38）。
- 本文 §4 把 LASX（`$xr0..$xr31`）列为「不保存、`EUEN.ASXE=0`、用到落 `Ecode=13 INE`」的边界，T107 起已按任务保存（开关 `ARKRTOS_USE_LASX`，`qemu_loongarch64` 板级默认 1，帧 1040 -> 2080，`EUEN.ASXE` 置位），关 LASX 档时仍保持原边界。
- §2 判据数值与本文其余读数原样保留。

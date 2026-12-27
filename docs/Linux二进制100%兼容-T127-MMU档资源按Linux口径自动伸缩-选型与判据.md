# T127：MMU 档资源按 Linux 口径随窗口自动伸缩（取消写死的栈 / 参数区 / 分区 / 堆顶 / rlimit 读数）（选型与判据，起批前冻结）

日期：2026-12-27　　起批前冻结，读数出来不改本文判据。

## 0. 一句话

按用户指令「我注意到mmu档在一些资源上没放开比如一些栈大小和运行的程序大小等，这个你可以按照linux的程度进行自动变化不要写死」，把 MMU 档（`ARKRTOS_USE_ELF=1` 的 QEMU LA64 板，尤其 `ARKRTOS_USE_DYNLOAD=1` 动态档）里写死的用户资源改为跟着板级窗口几何（`ARKRTOS_ELF_WINDOW_SIZE`）与实测镜像大小走：用户栈默认 `窗口/16`（对齐 4 KB，夹在 32 KB..8 MB，对齐 Linux `_STK_LIM`）、argv 区默认 `栈/4`（对齐 4 KB，夹在 16 KB..2 MB）、动态档主程序/解释器分区由「主程序 1 MB / 解释器 1 MB」死分区改为「解释器起点 = max(实测主程序末尾 8 KB 对齐, 板级 `INTERP_BASE`)、上界 = 可执行区顶」、堆顶由「窗口减 128 KB」改为布局推导的可执行区顶、动态档堆基点由「`INTERP_BASE+INTERP_SIZE`」改为装载器实测镜像末尾 8 KB 对齐（未装载过时回退旧值）；`RLIMIT_STACK`/`RLIMIT_DATA`/`sysinfo` 自动反映同一套值。板级几何（窗口大小、帧池、空间数）仍是编译期事实，不改；不改门禁脚本/档位/基线。

## 1. 选型

### 1.1 逐条事实（当前 HEAD 的写死点）

- **宏默认值写死在 `kernelsrc/src/arkrtos_elf.c`（只在单个翻译单元可见）**：
  - 第 61–65 行：`ARKRTOS_ELF_STACK_SIZE` 缺省 `(32u * 1024u)`、`ARKRTOS_ELF_ARGV_SIZE` 缺省 `(16u * 1024u)`；板级头不定义这两项，所以 QEMU LA64 默认档（4 MB 窗口）实际就是 32 KB 栈 + 16 KB 参数区；12 MB 动态档（`APP_SIZE=0xC00000`）也还是 32 KB + 16 KB。
  - 第 77–87 行：`ARKRTOS_ELF_UPCALL_SIZE` 缺省 `(8u * 1024u)`、`ARKRTOS_ELF_UPCALL_STACK` 缺省 `(4u * 1024u)`，并有「4 KB 整数倍且桩栈小于整块」的 `#error` 护栏。
  - 第 91–97 行：`ARKRTOS_ELF_MAX_ARGS`/(`MAX_ARG_LEN`)/(`MAX_ENVS`)/(`MAX_ENV_LEN`)/(`MAX_PHNUM`) = 16/256/16/256/16（接口级上限，本批不动，见 §1.2）。
  - 第 143–147 行：`#if (ARKRTOS_USE_DYNLOAD == 1)` 要求 `ARKRTOS_ELF_INTERP_BASE`、`ARKRTOS_ELF_INTERP_SIZE` 已定义，缺一个 `#error`（`tools/dynlink_gate.py` 的 `elf-guards` 钉着这两条护栏，本批保留）。
- **窗口切分实现在 `kernelsrc/src/arkrtos_elf.c` `elf_window_layout()`（第 1984–2008 行）**：`win_top = win_base + WINDOW_SIZE`；`argv_start = (win_top - ARGV_SIZE) & ~0xF`；`stack_bottom = argv_start - STACK_SIZE`；`upcall_base = (stack_bottom - UPCALL_SIZE) & ~0xFFF`（`UPCALL_SIZE==0` 时等于 `stack_bottom`）；四段任一为空或倒挂返回 `ARKRTOS_ELF_ERR_LAYOUT`。`elf_load()`（第 2570–2708 行）先调它，把 `st.stack_bottom`、`st.exec_top = upcall_base`、`st.win_top`、`st.argv_start` 交给静态/动态两个装载分支与 `elf_load_finish()`；`p_info->stack_size = argv_start - stack_bottom`。
- **动态档死分区在 `kernelsrc/src/arkrtos_elf.c` `elf_load_dynamic()`（第 2300–2392 行）**：第 2303–2304 行 `interp_lo = ARKRTOS_ELF_INTERP_BASE`、`interp_hi = interp_lo + ARKRTOS_ELF_INTERP_SIZE`；第 2333 行主程序区间判据 `elf_check_range(&st->img, st->win_base, interp_lo)` 把主程序压死在 `INTERP_BASE` 之下；`elf_load_interp()` 要求 ET_EXEC 解释器的 `p_interp->lo == interp_lo`、ET_DYN 解释器装到 `interp_lo`；板级头默认 `INTERP_BASE = WINDOW_BASE + 0x00100000`、`INTERP_SIZE = 1 MiB`（`tools/kconfig/genboard.py` 第 290–291 行 `guard` 别名，`board/qemu_loongarch64/arkrtos_board_config.h` 第 240–244 行）。于是主程序实际可用区间写死为 1 MB，解释器固定 1 MB 起；T123/T126 为了跑 1.85 MB 的 `libc.so.6`/`sqlite3` 等真动态程序，只能在临时探针头里手工把 `INTERP_BASE` 改到 `WINDOW_BASE + 0x00280000`、`INTERP_SIZE` 改到 `0x80000`。
- **静态档区间判据已用 `st->exec_top`（第 2418 行）**，但 `exec_top` 本身由上面写死的 32 KB/16 KB 推出。
- **Linux ABI 层写死的堆与 rlimit（`kernelsrc/src/arkrtos_linux_abi.c`）**：
  - `lx_heap_base()`（第 5842–5860 行）：`ARKRTOS_USE_DYNLOAD == 1` 分支写死 `return ARKRTOS_ELF_INTERP_BASE + ARKRTOS_ELF_INTERP_SIZE;`；非动态档用 `窗口基址 + 窗口/2` 或 `lx_image_end()`（读用户窗口里 ELF 头求 `max(p_vaddr+p_memsz)`，8 KB 对齐；`#if DYNLOAD != 1` 才编，第 5722–5840 行）。动态档 4 MB 窗口下堆基点=2 MB 处、12 MB 探针下=2.5 MB+512 KB=3 MB 处，与实测镜像末尾无关。
  - `lx_heap_end()`（第 5865–5872 行）：两档统一写死 `窗口基址 + 窗口 - 128 KB`（§注释称窗口顶的栈与参数区「默认 32K+16K」再让 128 KB）。
  - `lx_brk`/`lx_mmap`/`lx_mremap`/`lx_msync` 等（第 24557、25213、34012、40505、42283、52186 行等）全部以 `lx_heap_base()/lx_heap_end()` 为界；`MAP_FIXED` 判 `want >= base` 与 `len <= limit - want`。
  - `lx_rlimit_get()`（第 20744–20790 行）：`RLIMIT_STACK = ARKRTOS_ELF_STACK_SIZE`（本翻译层在第 20708–20710 行另有一份 `32u*1024u` 兜底，因为 `ARKRTOS_ELF_STACK_SIZE` 原本只在 `arkrtos_elf.c` 里定义、对 linux_abi.c 不可见）；`RLIMIT_DATA = lx_heap_end() - lx_heap_base()`；`RLIMIT_AS = ARKRTOS_ELF_WINDOW_SIZE`。
  - `lx_sysinfo()`（第 21011 行起）：`totalram = 窗口大小`、`used = s_heap_cur - lx_heap_base()`（自动跟着堆基点走）。
- **板级几何**（`board/qemu_loongarch64/arkrtos_board_config.h` 第 128–130、234–244 行）：`APP_BASE=0x02000000`、`APP_SIZE` 默认 4 MB（可 `-D` 覆盖）、`ELF_WINDOW_BASE/SIZE` alias 到 `APP_BASE/APP_SIZE`、`INTERP_BASE = WINDOW_BASE + 1 MB`、`INTERP_SIZE = 1 MiB`；第 205–217 行 §六 注释把「主程序 1 MB / 解释器 1 MiB / 堆·库 1.875 MB / 栈 / argv 区」当固定分区写死。该文件由 `tools/kconfig/genboard.py` 生成（不能手改），注释文本来自 `genboard.py` 第 263–278 行。`ARKRTOS_PAGING_APPS_MAX=2`、`ARKRTOS_QEMU_FRAME_COUNT=4096`、`CHIP_RAM_SIZE=16 MB`、卷 12 MB 是板级几何，本批不动。
- **宿主测试里写死的旧几何**：`kernelsrc/tests/test_linux_abi_host.c` 第 4817 行断言 `STACK.rlim_cur == 32u*1024u`；第 5753、5881、6244 行用 `U_SIZE - 128*1024` 当堆顶；`test_elf_host.c`（第 511–537 行）自带一份独立布局 helper（按显式 `-D` 的 32 KB/16 KB/8 KB 另算一份）。`tools/coverage_gate.py` 的 `elf`/`elfup0` 档显式 `-DARKRTOS_ELF_STACK_SIZE=32768u -DARKRTOS_ELF_ARGV_SIZE=16384u -DARKRTOS_ELF_UPCALL_SIZE=8192u/0u`；`linuxabi` 系列 13 档全部用 `qemu_loongarch64` 板级配置（4 MB 窗口）且不传 `STACK_SIZE`/`ARGV_SIZE`/`UPCALL_*` 宏。
- **相关门禁对宏的既有约束**：`tools/dynlink_gate.py` 第 352–384 行检查板级头有 `INTERP_BASE`/`INTERP_SIZE`、`elf.c` 有 `#error` 护栏、板级解释器区间在窗口内且 `ib > wb`；第 618–622 行要求夹具 `ld.so`（ET_EXEC）vaddr==`INTERP_BASE`；第 833 行期望串口 `interp_base=0x02100000`。`tools/realbin_musl_gate.py` 从板级头正则解析 `INTERP_SIZE` 并比 `libc.so` 大小，第 336 行要求入口 = `INTERP_BASE + e_entry`（主程序 `hello_musl.elf` 很小，仍在 1 MB 之下）。这些门禁的板级默认档（4 MB 窗口、主程序 < 1 MB）下几何不变，本批不改门禁。

### 1.2 方案（改动面与口径）

1. **自适应默认值集中到共享头 `kernelsrc/include/arkrtos_elf.h`**（在 `#if (ARKRTOS_USE_ELF == 1)` 块内、`#include "arkrtos_types.h"` 之后），让 `arkrtos_elf.c`、`arkrtos_linux_abi.c`、宿主测试拿到同一宏值：
   - `ARKRTOS_ELF_STACK_SIZE` 缺省 = `clamp((WINDOW_SIZE / 16) & ~4095, 32 KB, 8 MB)`（Linux 口径：栈上限 `_STK_LIM = 8 MB`、默认栈随地址空间伸缩；4 MB 窗口 → **262144**（256 KB）、12 MB 窗口 → **786432**（768 KB）、1 MB 窗口 → **65536**（64 KB）、512 KB 窗口 → 夹到 32 KB、256 MB 窗口 → 夹到 8 MB）。
   - `ARKRTOS_ELF_ARGV_SIZE` 缺省 = `clamp((STACK_SIZE / 4) & ~4095, 16 KB, 2 MB)`（Linux `ARG_MAX = 栈/4` 口径；4 MB → **65536**、12 MB → **196608**、1 MB → **16384**、32 KB 栈 → 夹到 16 KB、8 MB 栈 → 2 MB）。
   - `ARKRTOS_ELF_UPCALL_SIZE`（8 KB）/`ARKRTOS_ELF_UPCALL_STACK`（4 KB）与 4 KB 倍数 `#error` 护栏从 `arkrtos_elf.c` 原样搬进头文件（内核向窗口借的桩区，不是用户资源，保持固定；文档写边界）。
   - 原有 `#ifndef` 覆盖口保留：板级或 `-D` 显式给值仍优先（`coverage_gate` 的 `elf`/`elfup0` 档 32768/16384 由此不变）。
   - 新增布局宏作为**单一来源**（同一头文件，由窗口几何与上述默认值推出）：
     - `ARKRTOS_ELF_WIN_TOP = (unsigned long)WINDOW_BASE + (unsigned long)WINDOW_SIZE`
     - `ARKRTOS_ELF_ARGV_START = (WIN_TOP - ARGV_SIZE) & ~0xFUL`
     - `ARKRTOS_ELF_STACK_BOTTOM = ARGV_START - STACK_SIZE`
     - `ARKRTOS_ELF_EXEC_TOP = UPCALL_SIZE==0 ? STACK_BOTTOM : ((STACK_BOTTOM - UPCALL_SIZE) & ~0xFFFUL)`
   - `elf_window_layout()` 改为用这些宏推导并保留原有「四段非空/不倒挂」判据；`test_elf_host.c` 仍保留它自己另算一份的 helper（测试哲学：两边一起错测不出来）。
2. **动态档分区自动（`arkrtos_elf.c` `elf_load_dynamic`）**：
   - 先 `elf_measure_image()` 量主程序 → `interp_lo = max(align_up(img.hi, 8 KB), ARKRTOS_ELF_INTERP_BASE)`（8 KB 对齐与 LA64 映射对粒度、`lx_image_end` 同口径）；`interp_hi = st->exec_top`（不再用 `interp_lo + INTERP_SIZE`）。
   - 写镜像前先判 `interp_lo < st->exec_top`，否则 `ARKRTOS_ELF_ERR_LAYOUT`；主程序区间判据改为 `elf_check_range(&st->img, st->win_base, st->exec_top)`（解释器可与主程序不重叠地落在 `[interp_lo, exec_top)`）。
   - `elf_load_interp()` 的 ET_EXEC 解释器仍要求 `p_interp->lo == interp_lo`：主程序把 `interp_lo` 顶到高于板级 `INTERP_BASE` 时 ET_EXEC 解释器会得到 `ERR_INTERP`（诚实边界：发行版 ld.so 是 ET_DYN，ET_EXEC 解释器夹具只在主程序 ≤ 1 MB 时成立）；ET_DYN 解释器照常装到 `interp_lo`。
   - 小主程序（`img.hi ≤ 1 MB`，含 dynlink/musl 门禁夹具）时 `interp_lo` 仍等于 `ARKRTOS_ELF_INTERP_BASE`，几何与现状一致；`INTERP_BASE`/`INTERP_SIZE` 保留为板级宏与 `#error` 护栏（`dynlink_gate` 依赖），`INTERP_SIZE` 的语义改为「兼容下限说明」，不再限制装载上限（文档与板级头注释写明）。
3. **动态档堆基点自动（`arkrtos_elf.c` + `arkrtos_linux_abi.c`）**：
   - `arkrtos_elf.c` 在每次成功装载后记录 `s_elf_image_end = align_up(max(静态: img.hi; 动态: max(img.hi, interp.hi)), 8 KB)`，新增导出 `unsigned long arkrtos_elf_image_end(void)`（`arkrtos_elf.h` 声明；`USE_ELF==0` 档宏折成 `0ul`），未装载过返回 0。
   - `lx_heap_base()` 的 `DYNLOAD == 1` 分支改为：取 `arkrtos_elf_image_end()`，若 `v != 0 && v < lx_heap_end()` 则返回 `v`，否则回退旧值 `INTERP_BASE + INTERP_SIZE`（未装载过 / 宿主桩场景）。非动态档仍走 `lx_image_end()`/窗口中点，`limit` 从 `窗口-128 KB` 改为 `ARKRTOS_ELF_EXEC_TOP`。
4. **堆顶自动（`arkrtos_linux_abi.c` `lx_heap_end`）**：两档统一返回 `ARKRTOS_ELF_EXEC_TOP`（4 MB 窗口 = `WINDOW_BASE + 0x3AE000`；12 MB 窗口 = `WINDOW_BASE + 0xB0E000`），不再写死「窗口减 128 KB」；`lx_brk`/`lx_mmap`/`lx_mprotect`/`lx_sysinfo`/`RLIMIT_DATA` 随之一致。
5. **rlimit 读数自动**：`lx_rlimit_get` 的 `RLIMIT_STACK` 用共享头延展出的 `ARKRTOS_ELF_STACK_SIZE`（4 MB 窗口报 262144、12 MB 报 786432）；`RLIMIT_DATA = lx_heap_end() - lx_heap_base()` 自动；`RLIMIT_AS = WINDOW_SIZE` 不变；`linux_abi.c` 第 20708–20710 行的本地 `#ifndef` 兜底保留（`USE_ELF==0` 的构建里仍得到 32 KB）。
6. **板级头注释同步**：`tools/kconfig/genboard.py` 第 263–278 行的 §六 分区说明改为 T127 口径（主程序/解释器/堆库/栈/argv 随窗口与镜像自动切分、`INTERP_BASE` 是解释器最低落点兜底、`INTERP_SIZE` 不再限上限），运行 `genboard.py --board qemu_loongarch64` 重新生成板级头（宏值一字不变，仅注释行变化），`genboard.py --check` 通过。
7. **宿主测试同步（断言只增不减）**：
   - `kernelsrc/tests/test_linux_abi_host.c`：第 4817 行 `32u*1024u` 改为按窗口几何另算一份的预期（`U_SIZE/16` 并验等于 262144）；第 5753/5881/6244 行的 `U_SIZE - 128*1024` 改为独立算式推出的 `EXEC_TOP`（`U_BASE + U_SIZE - U_SIZE/16 - U_SIZE/64 - 8 KB` = `U_BASE + 0x3AE000`）；新增 T127 断言段：`RLIMIT_STACK == 262144`、`RLIMIT_DATA == (EXEC_TOP - 堆基点)` = `0x1AE000`、`brk(EXEC_TOP)` 接受且 `brk(EXEC_TOP+0x1000)` 不动、`mmap` 恰好在 `EXEC_TOP` 收边、`EXEC_TOP` 数值 = `U_BASE + 0x3AE000`、`sysinfo` 总量仍 = 窗口大小且 `freeram` 随堆基点、`ARKRTOS_ELF_ARGV_SIZE == U_SIZE/64`。
   - `test_elf_host.c` 预期零改动（显式 `-D` 下宏值不变，其独立 helper 与实现宏同值）；复核 `elf`/`elfup0`/`elfoff` 仍 0 failed、0 Warning。
8. **不纳入本批（在 §1.3 登记为边界）**：`ARKRTOS_ELF_MAX_ARGS/MAX_ARG_LEN/MAX_ENVS/MAX_ENV_LEN`（16/256，与 shell 接口约束同档）、`ARKRTOS_MOD_AREA_SIZE` 64 KB、`ARKRTOS_PAGING_APPS_MAX 2`、帧池 4096 帧、窗口默认 4 MB、内核自带 4 KB 栈任务、`ARKRTOS_POSIX_STACK_WORDS`。本批放开的是「在给定窗口内如何切分用户资源」，不是板级几何本身。

### 1.3 诚实边界

1. **板级几何仍编译期**：窗口大小（`APP_SIZE`）、帧池帧数、可执行空间数、卷/RAM 大小是板级事实，本批不改；用户若要更大窗口仍靠板级配置/`-DARKRTOS_QEMU_APP_SIZE`。自适应只对「窗口内部切分」做。
2. **自适应是编译期公式，不是运行期 realloc**：`STACK_SIZE`/`ARGV_SIZE`/`EXEC_TOP` 在给定板级窗口后编译期确定；只有 `interp_lo`（随主程序实测大小）与动态堆基点（随镜像末尾实测）是装载期确定。
3. **ET_EXEC 解释器的边界**：主程序末尾顶过板级 `INTERP_BASE`（4 MB 默认窗口下 1 MB）时，ET_EXEC 解释器（dynlink 夹具 `ld.so`）因 `p_interp->lo != interp_lo` 返回 `ERR_INTERP`；真发行版 ld.so 与 musl `libc.so` 是 ET_DYN，不受此限。
4. **ET_DYN 主程序仍需最低 vaddr = 0（按窗口基址装载）**：`elf_load_dynamic` 原有判据不变，不改链接口径。
5. **堆顶 = 可执行区顶（扣掉 upcall/栈/argv）**：比旧 `窗口-128 KB` 小；4 MB 窗口堆顶由 `0x3E0000` 微降到 `0x3AE000`（可用堆/库区间从 1.875 MB 变为 1.671875 MB，仍在 glibc libc.so.6 1.52 MB 之上）；12 MB 探针窗口堆顶 `0xB0E000`。`RLIMIT_DATA` 报的是 `堆顶-堆基点`，不是整窗。
6. **upcall 区不自动伸缩**：8 KB 桩区/4 KB 桩栈是内核借用的隔离桩区，不是用户资源，保持固定（`UPCALL_SIZE=0` 回退档仍可用）。
7. **不纳入项**：§1.2 第 8 条列出的接口上限与板级几何本批不动；`MAX_ARGS/MAX_ENVS` 仍 16、单串仍 256 字节（真 Linux 按字节预算），留待后续批。
8. **观测与验证载体**：只 QEMU LA64 L2（动态档 Boot A 复跑）与宿主 L1（受影响档），不声称真机；不跑全量 `ci_gate`/覆盖率并集（未获本轮许可）。
9. **不造假/纪律**：读数照实；不修改 T123 的 13 个签名副本与 4 个夹具（新增 T127 专用夹具用新文件名）；不覆盖 T123/T126 旧日志；不删任何文件；逐文件 `git add`（禁 `git add .`/`-A`）；只推 `origin master`；214 项历史未跟踪残留原样保留；文档不写本机绝对路径/工具链路径/探针路径；中文文档配英文 README 索引行；不用 ASCII 示意图；编码/换行按各文件既有约定；`ci_gate.check_encoding_eol()` 与 `check_doc_index()` 通过。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **自适应默认值（数值冻结）**：共享头里的宏在下列窗口尺寸下展开为——4 MB（`0x400000`）：`STACK=262144`、`ARGV=65536`、`UPCALL=8192`、`WIN_TOP=基址+0x400000`、`ARGV_START=基址+0x3F0000`、`STACK_BOTTOM=基址+0x3B0000`、`EXEC_TOP=基址+0x3AE000`；12 MB（`0xC00000`）：`STACK=786432`、`ARGV=196608`、`EXEC_TOP=基址+0xB0E000`；1 MB（`0x100000`）：`STACK=65536`、`ARGV=16384`、`EXEC_TOP=基址+0xEA000`；极值：`STACK` 夹在 `[32768, 8388608]`、`ARGV` 夹在 `[16384, 2097152]`（512 KB 窗口 → `STACK=32768`、`ARGV=16384`；256 MB 窗口 → `STACK=8388608`、`ARGV=2097152`）。用预处理器展开逐项核对并登记展开读数。
2. **单一来源与护栏（静态核对）**：`arkrtos_elf.c` 的 `elf_window_layout()` 与 `arkrtos_linux_abi.c` 的 `lx_heap_end()` 均引用共享布局宏（`grep` 自证，无重复手写 `128u*1024u` / 32 KB 默认值残留于实现路径）；`elf.c` 仍保留 `INTERP_BASE`/`INTERP_SIZE` 的 `#error` 护栏（`dynlink_gate` 的 `elf-guards` 静态检查通过）；`genboard.py --check` 通过（板级头与生成器同步、宏值与 HEAD 逐字节相同、仅注释不同）。
3. **宿主档（局部，L1）**：`coverage_gate.py` 的 `elf`、`elfup0`、`elfoff` 三档 0 failed、断言条数不少于 HEAD、0 Warning；`linuxabi` 系列 13 档逐档 0 failed（含新增 T127 断言：4 MB 窗口下 `RLIMIT_STACK=262144`、`RLIMIT_DATA=0x1AE000`、`EXEC_TOP=U_BASE+0x3AE000`、`brk(EXEC_TOP)` 收边、`mmap` 恰好在 `EXEC_TOP` 收边、`ARGV=65536`），各档断言条数只增不减；改动文件 0 Warning（`-Wall` 编译日志）。
4. **不动面（反假绿）**：`test_elf_host.c` 的独立布局 helper 与预期零改动下 3 档仍通过（证明显式 `-D` 覆盖仍优先、布局公式未漂移）；`dynlink_gate` 静态部分（默认关、Kconfig、elf 护栏、板级四宏区间）通过；不把它当动态档上板的替代证据。
5. **QEMU LA64 动态档构建（正向）**：HEAD 只读副本（冻结判据后的提交）用 `make -f example/qemu_loongarch64/Makefile WIN_VA=0x120000000 EXTRA_CFLAGS="-DARKRTOS_USE_DYNLOAD=1 -DARKRTOS_LINUX_ABI_SYSSTAT=1 -DARKRTOS_USE_PAGING_FILEMAP=1 -DARKRTOS_USE_PAGING_DEMAND=1 -DARKRTOS_USE_LINUX_SCHED=1 -DARKRTOS_USE_LWIP=1 -DARKRTOS_USE_LINUX_SOCKET=1 -include <t127_probe.h>"`，其中临时探针头**只**设 `ARKRTOS_ELF_INTERP_ROOT "/mnt/ram"` 与 `#undef/#define ARKRTOS_QEMU_APP_SIZE 0xC00000u`，**不再覆盖 `ARKRTOS_ELF_INTERP_BASE`/`ARKRTOS_ELF_INTERP_SIZE`**（去掉 T123/T126 的手工分区）；构建 `EXIT=0`、0 warning；同一副本的静态默认档几何短 boot 含 `[FS] blk ram0 found=1 init=1 size=12582912`。
6. **QEMU 动态档复跑不回归（Boot A，同 T126 命令行）**：复用 T123 13 个签名副本 + 4 个夹具（逐文件 sha256 与 T123 §4.2 一致）+ 新增夹具 `t127.sh`（内容为打印 `stack=$(ulimit -s)`、`as=$(ulimit -v)`、`data=$(ulimit -d)`），与 T126 相同的 3 条 `--pre`、17 条 `--put`（另加 `t127.sh` → `/`）、14 条 exec 各跟 `lxstat`、末尾 2 条 `ls`，再追加 1 条 `exec LD_LIBRARY_PATH=/mnt/ram bash /mnt/ram/t127.sh` + `lxstat`：14 条既有命令输出/退出码/`[lxstat]` 与 T126 §4.3 不回归（`lua5.4` 两条 `other=2` 且环无 `nr 113 -22`、`sqlite3` 建表 `other=25` 且环无 `nr 83 -22`、查询 `other=21`、4 条去 `LD_LIBRARY_PATH` 仍 127 且首缺库同 T123），`enosys=0 efault=0` 全部保持。
7. **自适应生效观测（强判据，新增夹具）**：同一次 boot 里 `bash /mnt/ram/t127.sh` 输出含 `stack=768`（12 MB 窗口 `786432/1024`）、`as=12288`（12 MB 窗口 `12582912/1024`）、`data=9440`（`bash` 样本：主程序 hi `0x193d68` → `interp_lo=0x120194000`，ld.so hi `0x41268` → 镜像末尾 `0x1201D6000`，堆顶 `0x120B0E000`，差 `0x938000` = 9666560 B = 9440 KB），退出码 0，`enosys=0 efault=0`；这同时证明共享头宏在 `arkrtos_elf.c` 与 `arkrtos_linux_abi.c` 展开为同一值（栈 768 KB），且动态堆基点/堆顶随实测镜像与布局自动走。
8. **大主程序自动顶上去（反假绿 / 正向）**：`sqlite3`（主程序 hi `0x255c60` ≈ 2.34 MB > 旧 1 MB 死分区）在**无任何 `INTERP_BASE`/`INTERP_SIZE` 覆盖**的构建下正常载入并输出 `42`/`84`、退出码 0（判据 6 已含），即主程序越过旧 1 MB 线、解释器自动落到主程序之后的 8 KB 对齐地址且加载成功；若仍按旧死分区则该样本必 `-ENOEXEC`/`ERR_LAYOUT`，故这一条同时是「去手工分区」的反假绿。
9. **文档与提交**：本判据 §4 回填；`docs/已知限制.md`/`.en.md` 新增 T127 行；`docs/欠账盘点.md` §八 `arkrtos_linux_abi` 行与 `docs/Linux二进制100%兼容-口径与路线图.md` 同步一行；`docs/README.md`/`docs/README.en.md` 索引行（zh+en）；`check_encoding_eol()`、`check_doc_index()` 通过；冻结提交只含本判据 + 两个 README 索引行；回填提交含 §4 与其余文档；均逐文件 `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- 代码改动：`kernelsrc/include/arkrtos_elf.h`（自适应默认值 + 布局宏 + `arkrtos_elf_image_end` 声明）、`kernelsrc/src/arkrtos_elf.c`（布局宏接入、动态档 `interp_lo`/`interp_hi`/主程序判据、镜像末尾记账与导出、移除重复默认宏）、`kernelsrc/src/arkrtos_linux_abi.c`（`lx_heap_base` 动态档取实测值并兜底、`lx_heap_end = EXEC_TOP`、非动态档 `limit` 同步、rlimit 注释/读数）、`kernelsrc/tests/test_linux_abi_host.c`（几何预期与 T127 断言）、`tools/kconfig/genboard.py` + 重新生成的 `board/qemu_loongarch64/arkrtos_board_config.h`（仅 §六 注释）。
- 读数（临时目录，不提交）：宏展开数值表（4 MB/12 MB/1 MB/极值）、受影响宿主档运行结果与断言条数、构建日志（warning 条数、镜像大小）、Boot A 逐命令读数表、`t127.sh` 输出、文档检查结论。
- 回填：本判据 §4（宏值、宿主档、QEMU 构建与 Boot A、`t127.sh` 观测、大主程序自证、提交链）；`docs/已知限制.md`/`.en.md`；`docs/欠账盘点.md` §八；`docs/Linux二进制100%兼容-口径与路线图.md` 1 行。

## 4. 验证读数（回填）

提交链：判据冻结 `e1692af`（本判据 §2 + `docs/README.md`/`docs/README.en.md` 索引行，已推）→ 实现 `ed8198f`（6 files changed 242 insertions 94 deletions，已推）→ 本回填提交（§4 + 已知限制/欠账盘点/路线图，`04b5c9e`）→ API 文档重生成（`docs/api/Ark RTOS_API参考.md` 同步新增的 `arkrtos_elf_image_end` 声明，生成器当前输出）。以下读数均来自冻结判据之后的 `ed8198f` 只读副本与临时目录产物（不提交）。

### 4.1 宏展开数值（判据 1，预处理器实际展开）

临时探针只包含共享头并逐项打印 `STACK/ARGV/UPCALL/WIN_TOP/ARGV_START/STACK_BOTTOM/EXEC_TOP`，5 档结果（地址均相对窗口基址）：

| 窗口 | `STACK` | `ARGV` | `UPCALL` | `ARGV_START` | `STACK_BOTTOM` | `EXEC_TOP` |
| --- | --- | --- | --- | --- | --- | --- |
| 4 MB（`0x400000`） | 262144 | 65536 | 8192 | `+0x3F0000` | `+0x3B0000` | `+0x3AE000` |
| 12 MB（`0xC00000`） | 786432 | 196608 | 8192 | `+0xBD0000` | `+0xB10000` | `+0xB0E000` |
| 1 MB（`0x100000`） | 65536 | 16384 | 8192 | `+0xFC000` | `+0xEC000` | `+0xEA000` |
| 512 KB（夹到下限） | 32768 | 16384 | 8192 | `+0x7C000` | `+0x74000` | `+0x72000`（466944） |
| 256 MB（夹到上限） | 8388608 | 2097152 | 8192 | `+0xFE00000` | `+0xF600000` | `+0xF5FE000`（257941504） |

注：512 KB 档 `ARGV_START = 0x80000-0x4000 = 0x7C000`、`STACK_BOTTOM = 0x7C000-0x8000 = 0x74000`、`EXEC_TOP = 0x74000-0x2000 = 0x72000`（466944）。5 档展开值与 §2 判据 1 冻结数值及展开算式逐项一致；`STACK` 夹在 `[32768, 8388608]`、`ARGV` 夹在 `[16384, 2097152]` 已由 512 KB / 256 MB 两档实测验证。

### 4.2 单一来源、护栏与生成器（判据 2）

- `elf_window_layout()` 使用 `ARKRTOS_ELF_WIN_TOP/ARGV_START/STACK_BOTTOM/EXEC_TOP` 四个共享布局宏；`lx_heap_end()` 直接返回 `ARKRTOS_ELF_EXEC_TOP`；`lx_heap_base()` 动态档读 `arkrtos_elf_image_end()`（有效且 `< EXEC_TOP` 时用，否则回退 `INTERP_BASE+INTERP_SIZE`）。
- 实现路径无 32 KB/16 KB 默认值残留；两处显式保留的兜底只在被裁掉的分支里可见：`arkrtos_linux_abi.c` 的 `#ifdef ... #else` 下 `128u*1024u`（`ARKRTOS_USE_ELF=0` 的堆顶兜底）与 `32u*1024u`（ELF 未编入时 `RLIMIT_STACK` 兜底）。`arkrtos_elf.c` 保留 `INTERP_BASE`/`INTERP_SIZE` 两条 `#error` 护栏。
- `genboard.py --board qemu_loongarch64 --check` → `is up to date`（rc=0）；板级头仅 §六 注释变化，宏值逐字节不变。
- `dynlink_gate` 静态 4 项全部 PASS：`default-off`（`ARKRTOS_USE_DYNLOAD 0`）、`kconfig-wired`（Kconfig 项存在、depends on `USE_ELF`、默认关）、`elf-guards`（`INTERP_BASE`/`INTERP_SIZE` `#error` 在）、`board-layout`（解释器区间 `0x2100000..0x2200000` 与窗口 `0x2000000..0x2400000` 不重叠）。

### 4.3 宿主档读数（判据 3、4）

- 三档 `elf`/`elfup0`/`elfoff`：`ELF-HOST OK 226 checks, 0 failed`、`ELF-HOST OK 218 checks, 0 failed`、`ELF-HOST OFF OK 0 failed`；实现阶段 `test_elf_host.c` 零改动（其独立布局 helper 与 `-D` 显式覆盖仍优先）。全量门禁复跑后为覆盖新导出 `arkrtos_elf_image_end()` 在两档各补 2 条断言（见 §4.7），补后 `ELF-HOST OK 228 checks, 0 failed` / `ELF-HOST OK 220 checks, 0 failed`，`-Wall -Wextra` 零告警。
- 13 档 `linuxabi*` 全部 `0 failed`：`linuxabi` 14621、`linuxabifork` 17264、`linuxabi64` 14851、`linuxabioff` 0（空档）、`linuxabifutex` 15821、`linuxabifilemap` 15079、`linuxabiselect` 18233、`linuxabisocket` 24045、`linuxabi64sock` 23562、`linuxabisched` 14744、`linuxabiarm` 14739、`linuxabiarmfilemap` 15197、`linuxabisigio` 14846（均 checks，`0 failed`）。
- 全部 16 档以 `-std=gnu11 -O0 -Wall -Wextra` 逐档编译运行：**0 warning、0 failed**。新增 T127 断言含 `RLIMIT_STACK=262144`、`RLIMIT_DATA=0x1AE000`（4 MB 窗口）、`EXEC_TOP=U_BASE+0x3AE000`、`brk`/`mmap` 收边、`ARGV=65536`。
- 测试适配（写死旧几何的两处按新布局改为相对 `U_EXEC_TOP`，语义不变）：`t_t6` 的 mremap 跨窗起止改到 `U_EXEC_TOP-0x1000` 并跨窗尾；`t_t82_body` 判据 8f 的 MAP_FIXED 钉页改到 `U_EXEC_TOP-0x1000`、堆外判据改到 `U_EXEC_TOP`。改动前这两条按旧堆顶 `base+0x1E0000` 写死，T127 后首跑 `FAIL mremap ... got -22 want -14` 与 `T82 判据8f ... got -22 want 0x23df000`，改断言后 16 档全过。

### 4.4 QEMU LA64 动态档构建与静态默认档短 boot（判据 5）

- 只读副本（`ed8198f` archive）动态档构建：`EXIT=0`、**0 warning**、镜像 `5 814 384 B`；临时探针头只含 `ARKRTOS_ELF_INTERP_ROOT "/mnt/ram"`、`#undef/#define ARKRTOS_QEMU_APP_SIZE 0xC00000u`，**无** `INTERP_BASE`/`INTERP_SIZE` 覆盖。
- 同一副本静态默认档（不定义 `USE_DYNLOAD`，仅带同一探针头）构建：`EXIT=0`、0 warning、镜像 `5 636 672 B`；短 boot 抓取 16 848 B 串口，含 `[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`。

### 4.5 QEMU 动态档 Boot A（判据 6、8）

Boot A 全量命令序列（3 `--pre` + 18 `--put` + 15 exec/lxstat + 2 `ls`）`DRIVER-EXIT=0`。14 条既有命令输出/退出码与 T126/T123 逐项一致：`bash --version`（`GNU bash, version 5.3.15(1)-release (loongarch64-unknown-linux-gnu)`）、`t.sh`（`bash-ok | item1 | item2 | item3`）、`t7.sh` exit 7、`tar -cf/-tf/-xOf`（`lines.txt`、`banana/apple/cherry`）、`lua5.4 -v`、`t.lua`（`lua-ok 42`）、`sqlite3` 建表输出 `42` / 查询输出 `84` 全部 exit 0；4 条去 `LD_LIBRARY_PATH` 反假绿全部 exit 127 且首缺库同 T123（`libtinfo.so.6`/`libacl.so.1`/`libreadline.so.8`/`libm.so.6`）。**判据 8**：`sqlite3` 主程序 hi `0x255c60` ≈ 2.34 MB（> 旧 1 MB 死分区）在无 `INTERP_BASE`/`INTERP_SIZE` 覆盖的构建下正常输出 `42`/`84`、exit 0，即主程序越过旧线、解释器自动落到其后的 8 KB 对齐地址并加载成功。

`lxstat` 对照（含判据 6 要求的 `lua5.4`/`sqlite3` 观测）：
- 4 条反假绿 `lxstat`（#11–#14）与 T126 完全一致：`handled=3 enosys=0 efault=0 other=10 mprotect=0`，直方图 `brk×1 faccessat×1 openat×5 nr291×4 writev×1 exit_group×1`，负返回环 8 条 `nr 56 openat -2` / `nr 291 -2` 交替。
- 10 条正向命令 `enosys=0 efault=0` 全保持；`lua5.4` 两条 `other=2`（环无 `nr 113 -22`）、`sqlite3` 建表 `other=25`（环无 `nr 83 -22`）、查询 `other=21`，负返回环 syscall 序列与 T126 相同（仅栈上实参地址随栈/参数区几何变化，如 `20bf...`→`20bc...`）。
- **偏离登记（判据 6 的 `handled` 计数）**：10 条正向命令 `handled` 各比 T126 `+1`（41/92/85/90/76/76/63/70/175/145 对 40/91/84/89/75/75/62/69/174/144），差异逐项定位为**恰好 1 次 `munmap`**（`munmap×4` 对 `×3`、`×8` 对 `×7`、`×10` 对 `×9`），其余全部直方图项、`mprotect`、`other`、负返回环逐项相同。几何事实：动态档堆基点由旧 `INTERP_BASE+INTERP_SIZE`（`+0x300000`，64 KB 对齐）变为实测镜像末尾（`bash` 为 `+0x1D6000`，8 KB 对齐）；匿名 `mmap` 游标从堆基点起顺序分配，glibc ld.so 装载 `p_align=0x10000` 的共享库需 64 KB 对齐，首段映射因此多做一次对齐裁剪 `munmap`；所有 10 条正程序都恰好 +1、4 条反假绿为 0 差异，与该机制一致。此差异不影响输出/退出码/错误语义，按偏离如实登记。
- 判据 7 的 `t127.sh`：原始夹具在冻结判据里写作 `exec LD_LIBRARY_PATH=/mnt/ram bash /mnt/ram/t127.sh`，guest shell 把裸 `bash` 当相对文件名，报 `bash: cannot read file (rc=-2)`、无 `finished` 行（判据原命令行缺绝对路径 `/mnt/ram/bash`）。改为与其余 14 条一致的绝对路径重跑后，原夹具 `$(ulimit -s)` 命令替换会让 bash `fork`，guest 未实现 `clone` 返回 `-ENOSYS`（`fork: Function not implemented`、exit 254、`enosys=1`）；因为判据要的是 rlimit 读数而不是 fork，新增纯内建夹具 `t127b.sh`（`ulimit -s/-v/-d > 文件` 重定向不 fork + `read` + `echo`，保留原三个标签），最小 boot 实跑两次均：

```
stack=768
as=12288
data=9440
[ELF] /mnt/ram/bash: finished after 0 ms (space 1, exit code 0)
lxstat: handled=168 enosys=0 efault=0 other=16 mprotect=6
```

  与判据 7 冻结值 `stack=768`（12 MB 窗口 `786432/1024`）、`as=12288`（`12582912/1024`）、`data=9440`（`bash` 主程序 hi `0x193d68` → `interp_lo=0x120194000`，ld.so hi `0x41268` → 镜像末尾 `0x1201D6000`，堆顶 `0x120B0E000`，差 `0x938000` = 9666560 B = 9440 KB）、退出码 0、`enosys=0 efault=0` 逐项一致；`[ELF]` 行另示 `bash` 装载 `sp 0x0000000120BD0000`（12 MB 窗口 `ARGV_START` = `+0xBD0000`），间接证明栈/参数区几何按新公式展开。最小 boot 的串口 `ls` 显示 `bash`、`libc.so.6`、`libtinfo.so.6`、`lib64/ld-linux-loongarch-lp64d.so.1`、`t127b.sh`，与同镜像其它内嵌夹具一致。

### 4.6 残留边界与结论

- 板级几何（窗口 4 MB 默认、帧池、空间数）仍编译期；自适应只作用于窗口内切分与装载期实测（`interp_lo`、堆基点）。`ET_EXEC` 解释器在主程序 hi > `INTERP_BASE` 时仍返回 `ERR_INTERP`（真发行版 ld.so 与 musl libc 为 `ET_DYN`）；`MAX_ARGS/MAX_ENVS` 等接口上限本批不动。
- 实现阶段未跑全量 `ci_gate`/覆盖率并集（未获许可）；先跑受影响宿主档 + QEMU 动态档 Boot A/最小 boot + 静态默认档短 boot + `dynlink_gate` 静态 4 项 + `genboard --check`，全部通过（偏离均在上文登记）。用户许可全量后复跑读数与覆盖率补测见 §4.7。

### 4.7 全量门禁复跑与覆盖率补测（2026-12-27，用户「全量跑一下」许可后）

- 口径：HEAD `04b5c9e` + 本项测试断言改动前的工作树；进程树外由 WMI `Win32_Process.Create` 拉起 Git Bash（树内 64 位 gcc `0xC0000135` 为既有环境限制，不属回归），`source /d/Aitools/env.sh`，`PATH` 前置便携 Git `mingw64/bin` 与 `ucrt64/bin`，`PYTHONUTF8=1`，`TMP/TEMP/TMPDIR=D:\Aitools\tmp\gate_tmp`，直接调 `python`（不套 `env -u` 以免丢 `TMP`）。`tools/ci_gate.py` 全部 140 项检查经可断点续跑的包装脚本（每项独立 spawn 子进程、共用 `build/` 的检查走同一条互斥泳道、逐项结果落盘）以 `--jobs 8 --timeout 2400` 跑完，墙钟约 22.4 min。
- 首轮读数：**138 passed / 2 failed / 0 skipped（local profile）**：
  - `coverage-host` FAIL：`arkrtos_elf` 并集 97.57%（562/576）< 基线 97.91%。逐行定位：T127 新增的导出函数 `arkrtos_elf_image_end()` 的两行（`3365` 函数头 / `3367` `return s_elf_image_end;`）在 `elf`/`elfup0` 两档无人调用（动态档路径宿主不编入，`linux_abi.c` 的动态档堆基点调用落不到），未覆盖行 12→14、分母 572→576；其余 12 行与 T104 终态清单逐行一致。基线不降、不改判据：在 `kernelsrc/tests/test_elf_host.c` 补 2 条断言（`test_initial_reads`：还没成功装载过时 `image_end == 0`；`test_load_and_stack`：静态档 `image_end` = 主程序 PT_LOAD 末尾 `(win_base + 0x1000 + 24 + 0x1FFF) & ~0x1FFF`，即 8 KB 向上对齐）。
  - `imx6ul-linux` FAIL：`QEMU-A7-LINUX-GATE FAIL (reading)`（串口输出行交错断行，如 `0\n[W] clobber round=8`），与 T127 前的 2026-12-20 全量门禁（140 passed / 3 failed 中的同名项）同一现象；T127 只改 `qemu_loongarch64` 板级头与 `arkrtos_elf`/`arkrtos_linux_abi` 的 MMU 动态/ELF 档，不涉及该板；补测后单独复跑（61.0 s）仍复现同形态，**（T128 订正，2026-12-27）该归因有误**：复现后确认不是串口断行（完整串口 395 行 `[LX]`/`[SIG]` 逐行完整、21 条 `check-* ok`），而是 T127 自适应几何（4 MB 窗口 → 栈 262144 / argv 65536 → `sp=0x403F0000`）后 `tools/qemu_a7_linux_gate.py` 的 `sp_expected` 仍按旧写死 16 KB argv 算 `0x403FC000`，且 `ci_gate` 只留最后 320 字符把 `serial reading: [LX] sp != 期望` 问题列表截掉才被误读；已由 T128 改门禁脚本独立重算期望几何修正（判据不放宽、未改生产代码、单跑两次 PASS），详见 [T128 判据](Linux二进制100%兼容-T128-A7-LX门禁期望几何跟上T127自适应-选型与判据.md) §4。对该项当时不改判据、不声称通过的处理不变。
- 补测后复跑两非通过项：`coverage-host` → **PASS**（213.2 s）；`linuxabi` 并集 99.49%（基线 97.60%）不变；`imx6ul-linux` 仍 FAIL（同上；归因已由 T128 订正并修正，见上）。
- 覆盖率补测读数（`elf`/`elfup0` 两档，`-Wall -Wextra` 零告警）：`ELF-HOST OK 228 checks, 0 failed`、`ELF-HOST OK 220 checks, 0 failed`；`arkrtos_elf` 并集 **97.9167%（564/576）≥ 基线 97.91%**，未覆盖行回到既有 12 行（593/656/992/997/1048/1071/1398/1601/1626/1979/2620/3475），T127 新增可执行行 0 行未覆盖。
- 其余 138 项全绿，含 `api-doc`（本轮已由生成器重生成并提交，stale 已消）、`warn-clean`（191.6 s）、`fork`（374.7 s）、`ldrv`（116.3 s）、`linux-abi-host`（60.4 s）、`linux-abi`、`la64-build`、`elf`、`arkvm`（93.0 s）、`crypto`、`net-virtio`、`dynlink`、`realbin`、`musl-dyn`（141.5 s）、`icount-stack`（93.7 s）、`cpp`、`la32-mcu`、`mps2-m4`、`imx6ul-kernel`（184.7 s）、`bus-line`、`doc-index`、`format`、`encoding` 等。
- 汇总（含补测）：**139 passed / 1 failed（仅 `imx6ul-linux`；该项归因已由 T128 订正为 T127 自适应几何后门禁期望未同步，并已修正）/ 0 skipped**。


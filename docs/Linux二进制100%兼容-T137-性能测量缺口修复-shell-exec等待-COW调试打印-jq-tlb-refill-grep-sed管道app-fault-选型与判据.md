# T137：T136 性能微基准暴露的 4 类硬缺口修复（S1–S4：shell exec 等待计时、COW 逐页打印开关、jq tlb refill、grep/sed 管道 app fault）（选型与判据，起批前冻结）

日期：2026-12-31　　起批前冻结，读数出来不改本文判据数值。

## 0. 一句话

用户指令「另开修复批，S1–S4 一起做，先冻结判据再改实现」。本批修 T136 §4.8 登记的 4 处硬缺口
（S1 shell `exec` 等待循环首拍退出致 `finished after N ms` 恒 0；S2 `arkrtos_port.c` 的 `[LA64U] pg cow`
逐页/逐 fork 调试打印无开关；S3 Boot Q `jq` 动态装载后 `tlb refill` → `FATAL` → `halted`；S4 Boot P
`grep`/`sed` 管道 `app fault`、`busybox cat | busybox sha256sum` 摘要错、`gzip -l` 挂死）。不改 T136 §2
冻结的构建参数、夹具、基准命令与正确性期望数值，不改 T135/T136 已验收的判据口径；修完后按 T136 §2
原命令、原期望、原计时口径重测并回填 §4。

## 1. 选型（事实、预算与边界）

### 1.1 逐条事实（只读复核，2026-12-31）

- **S1：shell `exec` 等待循环不计时，只数轮询次数。**
  - 源码：`kernelsrc/shell/arkrtos_shell_mod.c` 的 `shell_exec_file()`：`arkrtos_elf_exec_space_env()`
    返回后立刻 `while (arkrtos_elf_running_in(space) != 0) { ... arkrtos_task_wait_internal(20);
    waited += 20; }`，`finished after %u ms` 打印的就是 `waited`。
  - T136 Boot P 证据：`exec ... /mnt/ram/busybox sh /mnt/ram/chk_p.sh` 发出后，装载出的 busybox 任务
    （task 10）在当时抢占 shell 任务**跑完整个脚本**（约 397 s，其间还有 fork 出的子任务），任务退出
    （`TASK: ... task 18/10 exits (self kill)`）之后 shell 才恢复执行，紧接着打印
    `[ELF] /mnt/ram/busybox: ... task 10, space 0` 与 `finished after 0 ms (space 0, exit code 0)`。
    shell 恢复时 `arkrtos_elf_running_in(space)` 首拍即回 0，循环体一次未进，`waited` 仍为 0；实耗近
    400 s，读数 0 ms。另一类命令（`c_p.sh`）里循环进了，但 `waited` 也只是 `20 ms × 轮询次数`，
    调度延误时同样少计。
  - 结论：`finished after N ms` 直接读 `waited`，不是真实经过时间；`still running after 30000 ms` 的
    30 s 也只是累计步长而非时钟。内核已有毫秒口径时钟 `arkrtos_kernel_get_time()`
    （`arkrtos_kernel_tick / (1000 / ARKRTOS_TICK_PERIOD_US)`，LA64 QEMU 档 2 kHz 节拍）。
- **S2：COW 打印无编译开关。**
  - 源码：`kernelsrc/port/loongarch/la64/arkrtos_port.c` 中两处无条件打印：
    `[LA64U] pg cow copy idx=<n> ref=<n>`（COW 写复制成功路径，一次 fork 后写全部 65 536 对页时约
    65 536 行）与 `[LA64U] pg cow fork shared=<n> stack=<n> copied=<n> frames=<n>`（fork 收口处）。
  - 门禁依赖：`tools/fork_gate.py` COW 档对这两类行有逐行正则断言（`pg cow fork shared=` 一行形态、
    `pg cow copy idx=<n> ref=2` 至少一行、不许出现 `ref=1`）。关掉打印时该档必须仍在自身编译参数里
    打开开关，断言文本与数量不变。
- **S3：Boot Q `jq` 装载后 TLB refill 致命停机（T136 第 1/4/5 轮三次同一现场）。**
  - 串口：`[LA64U] tlb refill badv=0x21d940b8 era=0x204c0748 plv=3` →
    `[LA64U] KERNEL refill (plv0) badv=0x21d940b8 era=0x00252080 -> fatal` →
    `[Ark RTOS] FATAL: estat=800 ecode=0x00000000 era=1202d8120 badv=1206db100 badi=2a0001af crmd=8` →
    `[Ark RTOS] halted.`，此后壳层无响应。
- **S4：Boot P 管道场景 `app fault`、摘要错、`gzip -l` 挂死。**
  - `grep` 管道：`[LA64U] app fault ecode=7(PPI:privilege) badv=0x00000000 era=0x202eeb90 plv=3`
    （full era=`0x1_202eeb90`）→ `Segmentation fault`，管道摘要为空 sha；
  - `sed` 管道：`[LA64U] app fault ecode=8(ADEM:misalign) badv=0x1a87c208 era=0x202a20d4 plv=3`
    （full badv=`0x2c8180dc_1a87c208`）→ `Segmentation fault`；
  - `busybox cat d.txt | busybox sha256sum` 摘要 `5b3dbea410c0403b9b0c0582ed2140524de724dc94c0fe28e2b102413df4d563`
    ≠ 期望 `4b9693b041dd9c1d90ea6445241e716a3a2f6efe416f6f518d873ceadaa8fa74`；
  - `gzip -1 -c $P/d.txt > $P/o_gz` 永不返回（T136 798 s `wait_timeout`）。
- **T136 冻结口径（本批评测沿用，不改一字节）**：动态档构建参数（`WIN_VA=0x120000000`、`EXTRA_CFLAGS`
  同 T136 §2.1 列表）与 T132 探针头（`ARKRTOS_ELF_INTERP_ROOT "/mnt/ram"`、
  `ARKRTOS_QEMU_APP_SIZE 0x20000000u`、`ARKRTOS_ELF_INTERP_BASE = 窗口基址 + 0x00280000`、
  `ARKRTOS_ELF_INTERP_SIZE 0x80000u`、栈 768 KB、argv 192 KB）；Boot P/Q 两组 ls 文件与脚本
  （`chk_p.sh`/`c_p.sh`/`b_*.sh`、`chk_q.sh`/`c_q.sh`/`b_jq.sh`）；夹具 `d.txt`（sha256
  `4b9693b0…a8fa74`）与 `d.json`（sha256 `37954261…1a388`）；7 条基准命令与正确性期望（T136 §2.3 表）。

### 1.2 选型结论与诚实边界

1. **范围**：只修 S1–S4 这 4 处根因及其直接必要的内核改动（shell 等待计时、COW 打印开关、LA64 分页
   refill / fork-COW 语义、管道与动态装载交互），不新增 syscall、不改 T136 §2 数值、不改板级几何。
   修完后**按 T136 原判据重测**（§2.6），不另立性能判据。
2. **诚实边界**：
   - 证据仍只到 QEMU TCG 模拟的 LA64（L2），不是真机；QEMU 默认（无 `-icount`）按宿主实时节拍推进，
     读数受宿主负载影响；guest 计时粒度受 500 µs 节拍限制（`finished after N ms` 是毫秒整数）；
   - 上传 `fs put` 256 B/块，Boot P/Q 各需 15–19 分钟量级，本批 QEMU 轮数以「每 boot 尽可能一次跑完
     全部检查」为原则；
   - 全量 `ci_gate`/`coverage_gate.py` 须用户明确许可，本批**不跑**；只跑受影响局部检查并登记 §4；
   - 不新建分支、逐文件 `git add`（禁 `git add -A`/`git add .`）、只推 `origin master`、不删任何文件
     （含临时件，须另行许可）；临时脚本/日志不入库；文档不暴露本机路径。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **构建与几何自证（沿用 T136 §2.1 同组参数）**：动态档镜像按 T136 原 `EXTRA_CFLAGS` 列表（不增不减）
   与同一探针头重编：0 Warning、`EXIT=0`；`tools/kconfig/genboard.py --board qemu_loongarch64 --check`
   输出 `is up to date`；`build/qemu_loongarch64/ldconsts.h` 的 `CHIP_RAM_SIZE` = 25165824；`readelf` 读
   镜像 `__ram_end = 0x01c00000` 且 `__bss_end + 0x10000 <= 0x01c00000`；同参数短 boot 串口含
   `[FS] PASS`。
2. **S1（shell exec 等待计时）**：
   - 代码事实：`kernelsrc/shell/arkrtos_shell_mod.c` 的 `finished after N ms` 与
     `still running after 30000 ms` 的时长由 `arkrtos_kernel_get_time()` 时钟差值得出（不再是轮询步长
     累加）；30 s 上限同样按该时钟判定；
   - 实测（Boot P，动态档镜像）：以下三条命令逐条打印 `finished after N ms` 且 `N > 0`：
     `E /mnt/ram/busybox cat /mnt/ram/d.txt`（B0 正确性命令，`E ` = `exec LD_LIBRARY_PATH=/mnt/ram `）、
     `E /mnt/ram/busybox sh /mnt/ram/b_grep.sh 1`、`E /mnt/ram/busybox sh /mnt/ram/b_sed.sh 1`；
     每条同时满足 `N <= wall` 且 `wall - N <= max(50 ms, 0.2 × wall)`（wall = 宿主发命令到
     `finished after` 行的毫秒数）；
   - 首拍已结束场景必须回收时间：`E /mnt/ram/busybox sh /mnt/ram/chk_p.sh` 若出现 `[ELF] ...` 行排在
     `TASK: ... exits` 之后（循环首拍时任务已结束），仍须打印 `N > 0` 且满足上式容差；
   - 反假绿：三条命令的 `N` 不全相等且不全为 0（`b_grep.sh 1` 的 N 大于 `busybox cat d.txt` 的 N）；
     `still running after 30000 ms`（若出现）从发命令到该行的宿主 wall ≥ 30 000 ms。
3. **S2（COW 调试打印编译开关）**：
   - `arkrtos_port.c` 两处 `[LA64U] pg cow` 打印改由编译期开关控制（默认关，未定义时为 0）；T136 冻结
     参数构建（未定义该开关）0 Warning/`EXIT=0`，且 Boot P/Q 串口全文 `[LA64U] pg cow` 行数 = 0；
   - 反假绿：开关打开时（`tools/fork_gate.py` COW 档在自身编译参数里显式开）两类行仍需按原格式输出，
     `tools/fork_gate.py` 的 4 类 COW 日志断言文本/数量不变、不删断言；`fork_gate.py --no-build` 静态检查
     档（默认档开关为 0 的相关检查）与 COW 档编译不退化（本轮实跑档位在 §4 登记，未跑档如实登记）。
4. **S3（Boot Q `jq` tlb refill）**：
   - Boot Q 正确性命令 `E /mnt/ram/jq -c '[.[] | select(.a > 5000) | .v] | {n: length, s: add}' /mnt/ram/d.json`
     输出含 `{"n":15076,"s":754061196}`，exit code 0；
   - 同一 boot 串口无 `tlb refill`、无 `KERNEL refill`、无 `[Ark RTOS] FATAL`、无 `[Ark RTOS] halted.`；
   - 负向：`exec /mnt/ram/jq --version` → exit 127 且输出含 `cannot open shared object file`；
   - 该 boot 末尾 `lxstat` 行 `enosys=0 efault=0`。
5. **S4（Boot P 管道/fault/摘要/gzip）**：
   - `E /mnt/ram/busybox sh /mnt/ram/c_p.sh` 输出逐条命中 T136 §2.3：B0 `cat | sha256sum` =
     `4b9693b041dd9c1d90ea6445241e716a3a2f6efe416f6f518d873ceadaa8fa74`；B1 4 590 行 / 327 678 B /
     sha256 `da70a425483e05502529a14faffabbbe944f3765725681d881d246afc95bf350`；B2 58 421 行 /
     4 077 392 B / sha256 `ce4908f8e286cf31821a877414a86da1d67400bbb7711a2c19298d9c6c5c70a3`；
     B3 `gzip -dc o_gz` 输出 sha256 = `4b9693b0…a8fa74`；B4 `tar -cf -` 5 775 360 B / sha256
     `8988469b49e29766c468224b09ea5cc6e59aa38e26fda653c77a3dcc736fa015`，`tar -cf /dev/null` rc=0；
     B6 mawk 输出 `292555987 11642`；`gzip -l o_gz` 在 30 s 内返回、不挂死；
   - 同一 boot 串口无 `app fault`、无 `Segmentation fault`；
   - 负向：`exec /mnt/ram/grep --version` → exit 127 且含 `cannot open shared object file`；
     `E /mnt/ram/grep -c 'NO-SUCH-PATTERN-xyz' /mnt/ram/d.txt` → exit 1 且输出 `0`；
   - 该 boot 末尾 `lxstat` 行 `enosys=0 efault=0`。
6. **T136 §2.4 口径复测**：Boot P 与 Boot Q 各跑 1 次，7 条基准（B0–B6）至少有 R=1 读数且
   `finished after N ms` 的 `N > 0`、exit code 0；能跑满 T136 §2.4 的 R=1→10→100 阶梯与两次读数的
   按原口径记录（主读数取小），不能跑满的档如实登记、不改口径；不要求给出新材料表才达标。
7. **流程与局部检查**：`check_encoding_eol()`、`check_doc_index(dry_run=True)` 通过；文档回填 §4 并
   同步 `docs/README.md`/`docs/README.en.md` 索引与 `docs/欠账盘点.md`、路线图、`docs/已知限制.md`/
   `docs/已知限制.en.md`；全量 `ci_gate`/`coverage_gate.py` 未获本批许可，不跑。

## 3. 交付物

1. 本文件（冻结判据 + 读数回填 §4，读数出来不改 §2 数值）；
2. 内核实现：`kernelsrc/shell/arkrtos_shell_mod.c`（S1 时钟计时）、
   `kernelsrc/port/loongarch/la64/arkrtos_port.c`（S2 编译开关）、S3/S4 根因修复（涉及文件在 §4 逐条登记）；
   `tools/fork_gate.py` 对应的 COW 档编译开关（不删断言）；
3. `docs/README.md` 与 `docs/README.en.md` 索引行；
4. 回填时同步 `docs/欠账盘点.md`、`docs/Linux二进制100%兼容-口径与路线图.md` 末尾逐批一行、
   `docs/已知限制.md` / `docs/已知限制.en.md`；
5. 实现附记（§4）：S1–S4 根因与修复点、动态档镜像大小与自证、Boot P/Q 上传字节数与耗时、S1 三条
   计时读数与 wall 对照、S2 打印行数（关/开）、S3/S4 正确性与负向读数、T136 复测读数、偏离登记。

## 4. 实现附记（读数回填，不改 §2 判据数值）

### 4.0 一句话结论

实现提交 `7f93e94`（8 文件 +320/−72，父 `66fe9a2` 判据冻结）；在按 T136 §2.1 原参数重编的最终镜像（5 160 760 B）上重跑 fork_gate、短 boot、Boot Q、Boot P。**S2/S3/S4 达标，S1 部分达标**——按 §2 全项计本批「**部分达标**」：S1 的 `finished after N ms` 已改由 `arkrtos_kernel_get_time()` 时钟差得出，三条命令加首拍场景 `N = 1126/1099/1715/1207` 全部 `> 0` 且 `N <= wall`，但 guest 毫秒钟在 LA64 陷入期间不进节拍、远慢于宿主 wall（7.8×–92.7×），§2.2 的 wall 容差与 `b_grep` N > `cat` N 反假绿不过（D1–D3）。其余三条：

- **S2 达标**：默认档（未定义 `ARKRTOS_LA64_COW_TRACE`）Boot P 59 917 行 / Boot Q 905 行串口 `[LA64U] pg cow` 均 0 行；`fork_gate.py` COW 档显式开档后两类日志照原格式输出、断言不变（70 passed / 1 failed，唯一 FAIL 为 `off-zero-symbols` 环境假红，D8 另证）。
- **S3 达标**：Boot Q `jq` 输出 `{"n":15076,"s":754061196}` exit 0，串口无 `tlb refill`/`KERNEL refill`/`FATAL`/`halted.`，负向 `jq --version` exit 127，`lxstat enosys=0 efault=0`。根因两层：帧池 8192→16384 帧（64 MiB）之后，后 24 MiB（40–64 MiB）仍无 PS=22 恒等映射——补 +25/+26/+27 三条后探针 0x04000000…0x07FFFFFC 全可读（补全前 `pmap rd 0x06800000` → `KERNEL refill` → `halted.`）。
- **S4 达标**：Boot P 正确性 7/7 命中、串口无 `app fault`/`Segmentation fault`、负向 2 条 pass、`lxstat handled=222599 enosys=0 efault=0`；`gzip -l` 约 36 ms guest 钟出表、`gzip -dc` 解压 sha 回到 `d.txt`；`o_gz` 压缩 sha `2377584b…34bb` 登记（字节数 1 034 942 与 amd64 同，sha 因 gzip 头含 mtime 不同，T136 §2.3 已预期）。

### 4.1 根因与修复点（实现提交 `7f93e94`，8 文件）

1. **S1（shell exec/wait 计时）**——`kernelsrc/shell/arkrtos_shell_mod.c`
   - `shell_exec_file()`：进入等待前取 `uint32 t0 = arkrtos_kernel_get_time()`；循环条件改 `(uint32)(arkrtos_kernel_get_time() - t0) >= SHELL_EXEC_WAIT_MS`（30 000 ms）；删 `waited += SHELL_EXEC_POLL_MS`；循环后 `waited = (uint32)(arkrtos_kernel_get_time() - t0)`，`finished after %u ms` 直接用该值。首拍已结束时循环体不进，但 t0 差值仍把整个执行时间回收回来。
   - `cmd_wait()`：`waited` 同样由 `t0` 时钟差得出（删 `waited += SHELL_EXEC_POLL_MS`）。
2. **S2（COW 调试打印编译开关）**——`kernelsrc/port/loongarch/la64/arkrtos_port.c`、`tools/fork_gate.py`
   - 顶部 `#ifndef ARKRTOS_LA64_COW_TRACE` / `#define ARKRTOS_LA64_COW_TRACE 0`；`la_pg_cow_break()` 的 `[LA64U] pg cow copy idx=… ref=…`、`arkrtos_port_paging_space_clone()` 的 `[LA64U] pg cow fork shared=… stack=… copied=… frames=…` 两处打印包 `#if (ARKRTOS_LA64_COW_TRACE == 1)`，关档 `(void)` 掉变量；文本、格式、数量断言一字未改。
   - `tools/fork_gate.py` 新增 `COW_FLAGS = FORK_FLAGS + ["-DARKRTOS_USE_PAGING_COW=1", "-DARKRTOS_LA64_COW_TRACE=1"]`（COW 档在自身编译参数里显式开），不删断言。
3. **S3（Boot Q `jq` tlb refill）**——`kernelsrc/port/loongarch/la64/arkrtos_port.c`、`config/kconfig/board/Kconfig.qemu_loongarch64`、`config/qemu_loongarch64_defconfig`、`board/qemu_loongarch64/arkrtos_board_config.h`、`tools/kconfig/genboard.py`
   - 帧池容量：`ARKRTOS_QEMU_FRAME_COUNT` 8192→16384（32→64 MiB；板级头由 `genboard.py` 重新生成，值 `16384u`，Kconfig help 改「1~8 条 PS=22 / 槽位」）。
   - 映射补全：`la_mmu_fill_static()` 原 5 条 PS=22（MTLB +11/+14/+17/+18/+19，每条 8 MiB，覆盖 0–40 MiB）之后，按容量门槛新增 +25（`FRAME_COUNT > 10240u`，`FRAME_BASE + 0x2800000`）、+26（`> 12288u`，`+0x3000000`）、+27（`> 14336u`，`+0x3800000`）三条，覆盖 40–64 MiB；`LA_PG_SNAP_MAX` 16→24（默认档 4 + 2 + 8 = 14 条，再开 NET_VIRTIO 加 5 条 PCIe = 19 条，16 不够）；编译期 `#error` 文本改 `eight PS=22 entries`；MTLB 槽位注释列 `+11/+14/+17/+18/+19/+25/+26/+27`。
   - 探针实证（同参数诊断镜像）：补全前 5 158 744 B，`pmap rd 0x04000000` / `0x06000000` 可读，`pmap rd 0x06800000 2` → `[LA64U] KERNEL refill (plv0) badv=0x06800000 era=0x00269918 -> fatal` → `[Ark RTOS] FATAL: estat=800 ecode=0x00000000 …` → `halted.`；补全后 5 160 760 B，0x04000000 / 0x06000000 / 0x06800000 / 0x07000000 / 0x07800000 / 0x07C00000 / 0x07FFFFFC 全读 `0x00000000`、无 refill。0x06800000 正是旧第五条映射（基址 0x04000000 + 40 MiB）的尽头。
4. **S4（管道 / app fault / 摘要错 / gzip -l 挂死）**——`kernelsrc/src/arkrtos_linux_abi.c`（261 行改动）
   - 堆/brk/mmap 游标 per-proc：`lx_proc_t` 新增 `heap_cur/brk_cur/mmap_barrier`，删全局三变量改宏，`lx_proc_fork_child()` 继承（父子各有游标，管道下子进程写不再与父进程互踩）；
   - 管道写端非满即唤醒：`lx_pipe_write_ex()` 写后 `if(done > d0) { lx_pipe_wake(pi, 0u); }`，删末尾无条件 wake；
   - `lx_sendfile64()` 管道目的端：入口 `lx_pipe_resume(me, out_pi, 1u)` 重放、`space == 0` 时 readers==0 → SIGPIPE / `-EPIPE`、非阻塞 → `-EAGAIN`、挂起信号 → `-EINTR`、否则 `lx_pipe_sleep(...)` 返回 retry；`off += done;`；`lx_pipe_forget(me)`（`out_kind == LX_FD_PIPE_W`）——治 `gzip -l` 管道满时丢失唤醒而永久挂起；
   - `lx_proc_fork_child()` 的 fd 跳过列表加 `LX_FD_CONSOLE`（子不继承控制台槽）、管道计数改显式 if/else if；
   - stat/statx 的 rdev/ino：`LX_RDEV_NULL_MAJOR/MINOR = 1/3`、`LX_RDEV_CONSOLE_MAJOR/MINOR = 5/1`、`LX_RDEV_ENC`；`lx_stat_fill/emit(…, rdev)`；`lx_stat_path_buf` 的 `/dev/null` 用 `lx_ino_of(path)` + rdev(1,3)；`lx_stat_fd` 标准流用 `lx_std_slot` + rdev(5,1)，补 `LX_FD_NULL` 分支；`lx_statx_lookup` 加 `p_rdev_major/p_rdev_minor`、`lx_statx_emit` 写 @128/@132；`lx_statx()` 与 uring statx 调用点同步——治 grep/sed 在管道下按 rdev 判断 `/dev/null` 出错、`busybox cat | sha256sum` 摘要错。
5. 其余两个文件（`config/kconfig/board/Kconfig.qemu_loongarch64`、`tools/kconfig/genboard.py`）为 S3 的 help/注释模板同步；`board/qemu_loongarch64/arkrtos_board_config.h` 由 genboard 重新生成（仅注释与 `FRAME_COUNT 16384u` 变化）。

### 4.2 构建与几何自证（§2.1）

按 T136 §2.1 原 `EXTRA_CFLAGS` 列表与 T132 探针头、在最终源码 `7f93e94` 上重建动态档镜像：

- 构建：`EXIT=0`、`warning:` 0 行、`error:` 0 行；
- 镜像：`build/qemu_loongarch64/ark_qemu_la64.elf` **5 160 760 B**，sha256 `871d8b125759427f4b6f382bff1929dee214d0b8b3ec9cacbe34052247a55bda`；
- `tools/kconfig/genboard.py --board qemu_loongarch64 --check` → `is up to date`；`ldconsts.h` `CHIP_RAM_SIZE 0x01800000 /* 25165824 */`；
- `readelf`/`nm`：`__bss_end = 0x01a6d970`、`__ram_end = 0x01c00000`，`__bss_end + 0x10000 = 0x01a7d970 <= 0x01c00000`（余 0x182690 = 1 582 736 B）；
- 同参数短 boot 419 行，含 `[FS] PASS` 1 次，无 `tlb refill`/`KERNEL refill`/`FATAL`/`halted.`。

§2.1 全项通过。

### 4.3 S1 读数与判定（Boot P，最终镜像）

`E ` = `exec LD_LIBRARY_PATH=/mnt/ram `；wall 为宿主发命令到 `finished after` 行的毫秒数；容差 = `max(50 ms, 0.2 × wall)`。

| 命令 | exit | N（guest ms） | wall（ms） | wall − N | 容差（ms） | 容差内 |
|---|---:|---:|---:|---:|---:|---|
| `E /mnt/ram/busybox cat /mnt/ram/d.txt` | 0 | 1126 | 104410.7 | 103284.7 | 20882.1 | 否（D1） |
| `E /mnt/ram/busybox sh /mnt/ram/b_grep.sh 1` | 0 | 1099 | 18382.9 | 17283.9 | 3676.6 | 否（D2） |
| `E /mnt/ram/busybox sh /mnt/ram/b_sed.sh 1` | 0 | 1715 | 30355.8 | 28640.8 | 6071.2 | 否（D2） |
| `E /mnt/ram/busybox sh /mnt/ram/chk_p.sh`（首拍已结束场景） | 0 | 1207 | 27867.8 | 26660.8 | 5573.6 | 否（D2） |

- 通过的部分：四条都打出 `finished after N ms`（exit 0）；`N > 0` 且 `N <= wall`；`N` 不全相等（1126/1099/1715/1207）且不为 0；`chk_p.sh` 的 `[ELF] …` 行排在 `TASK: … exits` 之后、仍回收 N=1207 ms（对照 T136 的 0 ms）；全串口 `still running after 30000 ms` 0 次（30 s 上限改由同一时钟判定，本轮无命令触到上限）。
- 不通过的部分：四条 wall − N 均超容差约 4.7–4.9 倍（D1/D2）；反假绿 `b_grep.sh 1` 的 N（1099）不大于 `busybox cat d.txt` 的 N（1126）（D3）。补全前 4 轮（run2–run5）形态一致：N > 0、全超容差、grep N < cat N。
- 机制：`arkrtos_kernel_get_time()` 是节拍换算的毫秒钟（`ARKRTOS_TICK_PERIOD_US = 500` → 2 kHz，1 ms 粒度），不是宿主墙钟。LA64 异常入口硬件清 `CRMD.IE`，`arkrtos_port_enable_irq()` 在 `s_in_trap != 0` 时直接返回（`ERA/PRMD` 只有一份，陷入里开中断会嵌套、外层处理程序的栈帧回不去），所以陷入处理期间（尤其 syscall 里逐字节写串口的 console 输出）节拍中断不来、guest 钟停走。本轮 wall/N：cat 92.7×（4.19 MB 逐字节打串口，几乎全在陷入里）、b_grep 16.7×、b_sed 17.7×、chk_p 23.1×、R=1 基准 16.0×–25.7×（§4.7）。
- 口径：不改 §2 数值、不改 T136 的 20 ms 粒度 + 宿主 wall 交叉校验口径，不把读数改写成达标；要达标须让 guest 毫秒钟在陷入期间仍前进（改 LA64 节拍记账或引入独立计时源），超出本批「只修四处缺口、不改 T136 §2」的冻结范围，登记为欠账。

### 4.4 S2 证据

- 关档（T136 冻结参数，未定义 `ARKRTOS_LA64_COW_TRACE`）：Boot P 串口 59 917 行 / 4 327 205 B，`[LA64U] pg cow` 0 行；Boot Q 串口 905 行 / 41 196 B，0 行。
- 开档（`fork_gate.py` 全量跑，含各档构建）：71 项检查 **70 passed / 1 failed**（EXIT=1），唯一 FAIL 为 `off-zero-symbols`（D8 环境假红，见下）。十档 qemu-readout 全 PASS：`fork` 79、`fork+cow` 84、`+shm` 92、`+futex` 179、`+filemap` 199、`+mprotect` 210、`+select` 226、`+socket` 274、`+thread` 310、`+appq` 322 条 check 全 ok；`default-off*` 9、`kconfig-wired*` 9、`features-guard*` 9、`compile-on` 10、`build` 10、`parser-selfcheck` 10、`off-zero-port`、`board-switch`、`restore-default` 全 PASS。
- COW 两类日志照原格式输出（`pg cow` 总行 / `fork shared=` / `copy idx=… ref=2` / `copy idx=… ref=1`）：`fork+cow` 237/7/230/0；`+shm` 305/9/296/0；`+futex` 543/16/527/0；`+filemap` 543/16/527/0；`+mprotect` 577/17/560/0；`+select` 577/17/560/0；`+socket` 577/17/560/0；`+thread` 689/20/669/0；`+appq` 762/22/740/0；`fork`（无 COW 档）0 行。断言文本与数量未改。
- D8：`off-zero-symbols` 调的外部 RV32 gcc 自身起不来（`rc=0xC0000135`，连 `--version` 同样失败，与本次改动无关）。替代自证用 LA64 交叉 gcc 单编 `kernelsrc/src/arkrtos_linux_abi.c`：关档 `compile_rc=0`，11 个受开关保护的符号（`lx_clone`、`lx_wait4`、`s_child`、`lx_sock_submit`、`s_sockctx`、`lx_socket`、`lx_thread_group_exit`、`lx_clone_thread`、`lx_thread_bind_hook`、`lx_thread_clear_tid`、`lx_appq_log`）定义数 0/11；FORK 档 4/11（`lx_clone`/`lx_wait4`/`s_child`/`lx_thread_clear_tid` 各 1）；全开 11/11。

### 4.5 S3 读数（Boot Q，最终镜像）

- 上传 15 项 7 801 799 B / 908.3 s，boot 全程 1001.6 s。
- 夹具自检 `chk_q.sh` exit 0 wall 16 984.4 ms（pass=True）；`d.json` sha256 `37954261…1a388` 命中（exit 0 wall 10 323.6 ms）；`chmod 744` exit 1 wall 7 286.7 ms（Q 盘内无 d.txt，预期）。
- 正确性 `c_q.sh` exit 0 wall 21 146.4 ms，串口输出含 `{"n":15076,"s":754061196}` 与 `C_END`，该次 `finished after 1603 ms`。
- 串口 905 行 / 41 196 B：`tlb refill`、`KERNEL refill`、`[Ark RTOS] FATAL`、`[Ark RTOS] halted.`、`pg cow`、`app fault`、`Segmentation fault`、`still running`、`PANIC`、`ecode=` 各 0 次。
- 负向 `exec /mnt/ram/jq --version`：exit 127 wall 206.0 ms，输出含 `libjq.so.1: cannot open shared object file`（pass）。
- `lxstat`：`B5_R1` `handled=589 enosys=0 efault=0 other=5 mprotect=16`；`__final__` `handled=584 enosys=0 efault=0 other=5 mprotect=16`。

§2.4 各条达标。

### 4.6 S4 读数（Boot P，最终镜像）

- 上传 23 项 12 122 902 B / 1 268.5 s，boot 全程 2 331.4 s（D5：T136 冻结清单 10 548 466 B 漏列 `d.json` 1 572 850 B 与脚本 1 586 B）。
- 夹具自检 `chk_p.sh` exit 0 wall 27 867.8 ms（pass=True，`d.txt` sha `4b9693b0…a8fa74` 命中）；`chmod 744` exit 0 wall 8 593.5 ms；`d.json` sha 命中（exit 0 wall 12 319.9 ms）。
- 正确性 `c_p.sh` exit 0 wall 659 564.3 ms（`finished after 77600 ms`），逐条：
  - B0 `busybox cat d.txt | busybox sha256sum` = `4b9693b041dd9c1d90ea6445241e716a3a2f6efe416f6f518d873ceadaa8fa74` ✓
  - B1 grep = `da70a425483e05502529a14faffabbbe944f3765725681d881d246afc95bf350` ✓（D9：冻结 `c_p.sh` 只打 sha 与 `C_Bn` 标记，4 590 行 / 327 678 B 未在输出单列）
  - B2 sed = `ce4908f8e286cf31821a877414a86da1d67400bbb7711a2c19298d9c6c5c70a3` ✓（D9：58 421 行 / 4 077 392 B 未单列）
  - B3 `sha256sum o_gz` = `2377584b372d3c90b8c731df85d83b3c357b2a0d0d30cc3c1b4ebb99835234bb`；`gzip -l o_gz` 行 `1034942 4194234 75.3% /mnt/ram/o_gz`；`gzip -dc o_gz` sha = `4b9693b0…a8fa74` ✓。压缩字节数 1 034 942 与 amd64 相同；压缩 sha 与 amd64 `190d9593…` 不同因 gzip 头含 mtime（T136 §2.3 已写明压缩 sha 只登记比对）。
  - B4 tar 5 775 360 B（D9）/ sha256 `8988469b49e29766c468224b09ea5cc6e59aa38e26fda653c77a3dcc736fa015` ✓；`tar -cf /dev/null` `tar_rc=0` ✓（D6：期望含文件 mode 字段，驱动在 CORR 前已 `chmod 744`；默认 0644 下 sha 会不同）。
  - B6 mawk = `292555987 11642` ✓；`C_END` ✓。
  - `gzip -l`：串口 guest 时间戳 `553.874 → 553.910`（约 36 ms guest 钟）出表并继续，CORR 全程 exit 0 不超时（D10：未单独切宿主 wall 分段，以 guest 时间戳 + CORR 不超时佐证「30 s 内返回、不挂死」）。
- 串口 59 917 行 / 4 327 205 B：`app fault`、`Segmentation fault`、`pg cow`、`tlb refill`、`KERNEL refill`、`[Ark RTOS] FATAL`、`[Ark RTOS] halted.`、`still running`、`PANIC`、`ecode=` 各 0 次。
- 负向：`exec /mnt/ram/grep --version` exit 127 wall 777.0 ms，输出含 `libpcre2-8.so.0: cannot open shared object file`；`E /mnt/ram/grep -c 'NO-SUCH-PATTERN-xyz' /mnt/ram/d.txt` exit 1 wall 19 121.8 ms，输出 `0`；均 pass。
- `lxstat` 7 次全 `enosys=0 efault=0`：`B0_R1` 234 / other 4 / mprotect 12；`B1_R1` 257/16/12；`B2_R1` 2160/6/16；`B3_R1` 227/3/10；`B4_R1` 139/6/16；`B6_R1` 130/6/12；`__final__` `handled=222599 other=60 mprotect=102`。

§2.5 各条达标（D7：CORR 驱动内等待上限 600→1500 s，为驱动参数、非判据；本轮 CORR 659.6 s 完成）。

### 4.7 T136 §2.4 复测（R=1，最终镜像）

| 基准 | 应用 | exit | N（guest ms） | wall（ms） | wall / N |
|---|---|---:|---:|---:|---:|
| B0 | busybox cat | 0 | 1133 | 29163.0 | 25.7× |
| B1 | grep | 0 | 1124 | 17936.0 | 16.0× |
| B2 | sed | 0 | 1768 | 30287.3 | 17.1× |
| B3 | gzip | 0 | 1194 | 26328.1 | 22.1× |
| B4 | tar | 0 | 1089 | 19424.5 | 17.8× |
| B5 | jq（Boot Q） | 0 | 1727 | 21386.1 | 12.4× |
| B6 | mawk | 0 | 1153 | 28977.4 | 25.1× |

七条全部 exit 0 且 `finished after N ms` 的 `N > 0`，§2.6 达标。D4：只跑 R=1（Boot P 与 Boot Q 各 1 次），未跑 R=10/100、未做两次取小，不产出 guest/原生倍数表（§2.6 允许如实登记、不改口径）。

### 4.8 偏离登记

| 编号 | 涉及 | 内容 | 性质 |
|---|---|---|---|
| D1 | §2.2 | `busybox cat d.txt`：N=1126，wall 104 410.7 ms，wall − N=103 284.7 > 容差 20 882.1 ms（92.7×） | 未达标 |
| D2 | §2.2 | `b_grep.sh 1` 1099/18 382.9（16.7×，容差 3676.6）、`b_sed.sh 1` 1715/30 355.8（17.7×，容差 6071.2）、`chk_p.sh` 1207/27 867.8（23.1×，容差 5573.6） | 未达标 |
| D3 | §2.2 反假绿 | `b_grep.sh 1` 的 N=1099 不大于 `cat` 的 N=1126（补全前 run2–run5 同形） | 未达标 |
| D4 | §2.6 | 只跑 R=1；未跑 R=10/100、两次取小；不产出倍数表 | 如实登记 |
| D5 | §1.1/§2.2 清单 | T136 冻结 Boot P 上传清单 10 548 466 B，实为 12 122 902 B（多 `d.json` 1 572 850 B + 脚本 1 586 B）；命令/夹具未变 | 清单勘误 |
| D6 | §2.5 B4 | tar 摘要含文件 mode：`chmod 744` 后 `8988469b…`（驱动 CORR 前已 chmod）；默认 0644 下不同 | 复核口径登记 |
| D7 | §2.5 | CORR 驱动 max_wait 600→1500 s（驱动参数、非判据）；本轮 659.6 s 完成 | 驱动参数登记 |
| D8 | §2.3 反假绿 | `off-zero-symbols` 环境假红：RV32 gcc `rc=0xC0000135`；LA64 替代关档 0/11、FORK 档 4/11、全开 11/11 | 环境假红，另证 |
| D9 | §2.5 B1/B2/B4 | 冻结 `c_p.sh` 只打 sha：B1 4 590 行/327 678 B、B2 58 421 行/4 077 392 B、B4 5 775 360 B 未单列 | 输出口径登记 |
| D10 | §2.5 `gzip -l` | 未切宿主 wall 分段；以 guest 时间戳 553.874→553.910（约 36 ms）出表 + CORR exit 0 不超时佐证 | 计时口径登记 |

### 4.9 §2 通过条件逐条判定

| 判据 | 结果 | 依据 |
|---|---|---|
| §2.1 构建与几何 | 通过 | §4.2（5 160 760 B、0 Warning、`EXIT=0`、genboard up to date、`CHIP_RAM_SIZE 25165824`、余 1 582 736 B、短 boot `[FS] PASS`） |
| §2.2 S1 | 不通过（部分达标） | 代码事实通过；N>0、N≤wall、首拍回收通过；`still running` 0 次；wall 容差 D1/D2 与反假绿 D3 不过 |
| §2.3 S2 | 通过 | §4.4；D8 为环境假红另证 |
| §2.4 S3 | 通过 | §4.5 |
| §2.5 S4 | 通过 | §4.6；D5–D7、D9、D10 为口径/驱动登记，不影响命中 |
| §2.6 复测 | 通过（R=1 档） | §4.7；D4 |
| §2.7 流程与局部检查 | 通过 | §4.10 |

**本批结论：S2/S3/S4 达标，S1 部分达标；按 §2 全项计「部分达标」。** S1 剩余项是 guest 时钟在 LA64 陷入期间停计的计时源问题，留待另批裁定，不把读数改写成达标。

### 4.10 流程、局部检查与提交链

- 提交链：判据冻结 `66fe9a2` → 实现 `7f93e94`（8 文件 +320/−72）→ 本回填提交（同步 5 个文档）。
- 局部检查：`check_encoding_eol()` ok；`check_doc_index(dry_run=True)` ok。
- 全部逐文件 `git add`（无 `git add -A`/`git add .`）、未新建分支、只推 `origin master`；未删除任何文件（含临时件）。
- 全量 `ci_gate`/`coverage_gate.py` 本批未获许可，未跑。
- T136 判据数值、夹具、命令与 §1–§3 原文未动；证据（两 boot 串口/结果 JSON、fork_gate 日志、构建日志、探针日志、短 boot 日志）留档于临时目录（不入库）。
- 边界：仅 QEMU TCG 模拟的 LA64（L2），不是真机；QEMU 默认按宿主实时推进，读数受宿主负载影响；guest 计时粒度 1 ms、shell 轮询步长 20 ms。

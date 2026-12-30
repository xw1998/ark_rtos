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

（待实现与实跑后回填。）

# T138：修 S1 计时源欠账——LA64 自由运行 64 位 rdtime 换算毫秒钟，让 guest 毫秒钟在陷入期间也能前进（选型与判据，起批前冻结）

日期：2026-12-31　　起批前冻结，读数出来不改本文判据数值。

## 0. 一句话

用户指令「另开一批，修 S1 的计时源欠账：让 guest 毫秒钟在 LA64 陷入期间也能前进，还是先冻结判据再改实现」。
本批修 T137 §4.3/§4.8 登记并留待另批的 S1 残留：`arkrtos_kernel_get_time()` 由系统节拍换算，
而 LA64 陷入期间节拍中断进不来、guest 毫秒钟停走（T137 实测 wall/N 7.8–92.7×）。做法是在 LA64
端口用自由运行 64 位 `rdtime` 换算毫秒钟，挂在新编译期特性开关 `ARKRTOS_USE_RDTIME_MS` 下
（默认关；QEMU LoongArch64 动态档 defconfig 打开）。不改 T136/T137 冻结的构建参数、夹具、命令、
期望与几何；修完按本文 §2 重测 S1 四条命令，并复测正确性、负向、`lxstat`、Boot Q 与 R=1 基准。

## 1. 选型（事实、预算与边界）

### 1.1 逐条事实（只读复核，2026-12-31）

- **根因（T137 §4.3 已定位）**：`kernelsrc/src/arkrtos_task.c` 的 `arkrtos_kernel_get_time()`
  实现是 `arkrtos_kernel_tick / (1000 / ARKRTOS_TICK_PERIOD_US)`（LA64 QEMU 档
  `ARKRTOS_TICK_PERIOD_US = 500`，2 kHz 节拍）。LA64 异常入口硬件清 `CRMD.IE`，而
  `arkrtos_port_enable_irq()` 在 `s_in_trap != 0` 时直接返回（`ERA/PRMD` 只有一份，陷入里开中断
  会嵌套），因此陷入处理期间（尤其是 syscall 里逐字节写串口的 console 输出）节拍不来、
  `arkrtos_kernel_tick` 不涨、guest 毫秒钟停走。T137 读数：四条 S1 命令 N=1126/1099/1715/1207 ms，
  宿主 wall=104 410.7/18 382.9/30 355.8/27 867.8 ms，wall/N 7.8–92.7×。
- **LA64 有自由运行 64 位计数 `rdtime.d`**：读 CSR 0x40（TID），频率为板级常量
  `ARKRTOS_PORT_RDTIME_HZ = 100000000u`（100 MHz，QEMU virt 实测标定）。它由硬件/模拟器独立推进，
  **不依赖中断**，关 `CRMD.IE` 或在陷入处理里照样前进。`kernelsrc/port/loongarch/la64/arkrtos_port.c`
  已有 `static uint32 la_rdtime(void)`（`rdtime.d %0, $zero` 后只取 C 变量低 32 位），用于
  `delay_us`、定时器计数、`ARKRTOS_USE_TICKLESS` 与 `ARKRTOS_USE_RTSTAT`。两条实测注意：
  本工具链 binutils 不认 `rdcntvl.w` 助记符，只能写 `rdtime.d`；QEMU 上 `csrrd rd, 0x40`
  读回来不动，必须 `rdtime.d`。
- **必须用 64 位差值**：现有 `la_rdtime()` 只取低 32 位，@100 MHz 每 2^32 / 10^8 ≈ 42.95 s 回绕；
  毫秒换算要读完整 64 位并做 64 位减法（`rdtime.d` @100 MHz 约 5849 年才回绕）。返回值仍是
  `uint32` 毫秒（每 49.7 天回绕，与旧 tick 毫秒钟契约一致）。
- **特性开关机制（可裁默认关）**：`config/kconfig/Kconfig.features` 新增 `ARKRTOS_USE_RDTIME_MS`
  （`bool`、`default n`）；`kernelsrc/include/arkrtos_features.h` 新增 `#ifndef` 默认 0 与依赖
  `#error`（仅 LA64 实现）；`config/qemu_loongarch64_defconfig` 置 `=y`；`tools/kconfig/genboard.py`
  的三、平台常量段加 `("guard", "ARKRTOS_USE_RDTIME_MS", "bool")` 并重新生成
  `board/qemu_loongarch64/arkrtos_board_config.h`。`guard` 模式写
  `#ifndef ARKRTOS_USE_RDTIME_MS / #define ... 1 / #endif`，命令行 `-DARKRTOS_USE_RDTIME_MS=0`
  仍优先于板级头；`genconfig.py` 重新生成的 `kernelsrc/include/arkrtos_autoconf.h` 对未在
  `config/arkrtos_defconfig` 列出的它给 `#ifndef ... 0`。`arkrtos_config.h` 先包含板级头、再经
  features.h 包含 autoconf，三处都是 `#ifndef` 守卫，命令行 `-D` 最先生效。
- **`ARKRTOS_USE_RDTIME_MS=1` 的接法**：`kernelsrc/include/arkrtos_hal.h` 定时器层加
  `uint32 arkrtos_port_get_time_ms(void);` 声明（只在开关 1 时可见）；`arkrtos_kernel_get_time()`
  在开关 1 时返回 `arkrtos_port_get_time_ms()`，开关 0 时保持原 tick 公式不变。
  `arkrtos_kernel_get_tick()` 不变（仍返回节拍计数，`/proc/uptime` 等读它）。端口实现只在
  `kernelsrc/port/loongarch/la64/arkrtos_port.c`：`rdtime` 64 位差值 ÷
  `ARKRTOS_PORT_RDTIME_HZ / 1000u`（= 100 000 计数/ms，编译期断言能整除），epoch 基准在
  `arkrtos_port_irq_init()` 里（主核、开中断前）抓一次，此后由 0 起算；基准未抓前返回 0
  （与旧 tick 钟在调度启动前的读数一致）。不读节拍、不等中断。
- **取时钟后的语义变化**：`arkrtos_kernel_get_time()` 的调用面有 shell `exec`/`wait` 等待计时
  （T137 改的 `SHELL_EXEC_WAIT_MS = 30000u`）、Linux ABI 的 `clock_gettime`/超时截止、日志时间戳、
  文件 mtime、ELF done_ms 等。换成真实毫秒钟后：① 30 s 上限变成真实 30 s——T137 中 wall 超过
  30 s 的命令（`cat d.txt` 104.4 s、`c_p.sh` 659 s；`b_sed.sh 1` 30.36 s 与 `chk_p.sh` 27.87 s
  在临界）会命中 `still running after 30000 ms, prompt is back (see 'task')` 并回提示符，随后按
  T136 §2.4 的既有口径由驱动发 `wait <task> 0` 等退出并取 `task <id> exited (exit code C)`，
  该分支的 wall 记到 `still running` 行为止（判据见 §2.4）；② 超时/睡眠截止时刻按真实毫秒到期
  （修正方向，不改其代码）；③ 旧 tick 公式的宿主测试（`kernelsrc/tests/test_task_host.c` 断言
  `arkrtos_kernel_get_time() == 0x200`）在默认开关 0 下完全不受影响；自带 `arkrtos_kernel_get_time`
  桩的宿主测试也不受影响。
- **T137 §2.2 反假绿子句的勘误（不追改 T137 原文）**：T137 §2.2 写的是「`b_grep.sh 1` 的 N 大于
  `busybox cat d.txt` 的 N」，但 T137 §4.3 自己的 wall 表是 cat wall 104 410.7 ms ≫ grep wall
  18 382.9 ms；旧钟下 cat N=1126 < grep N=1099 与 wall 排序相反。T138 不修改 T137 冻结原文，
  改用与 wall 一致的判据：`b_grep.sh 1` 走 finished 分支且 N 与 wall 在容差内（约 18 s 量级，
  旧钟只有 1099 ms），`cat d.txt` 必须命中 30 s 窗口且窗口行 wall 在 30 000–36 000 ms（旧钟
  下 0 次命中），从而 wall 排序 cat（104 s）> grep（18 s）得到尊重。
- **基准 R=1 的 wall 与 30 s 窗口**：T137 §4.7 七条 R=1 wall 为 B0 29 163.0、B1 17 936.0、
  B2 30 287.3、B3 26 328.1、B4 19 424.5、B5 21 386.1、B6 28 977.4 ms。B0/B2/B6 与 30 s 临界，
  换真钟后可能落 finished 分支也可能命中 30 s 窗口分支，两分支都接受（§2.6）。
- **预算**：沿用 T136 冻结参数、夹具与探针头，不新增 `EXTRA_CFLAGS`；Boot P 与 Boot Q 各一次
  （上传与运行耗时量级同 T137：P 约 40 分钟、Q 约 17 分钟）；全量 `ci_gate`/`coverage_gate.py`
  未获本批许可，不跑；只跑局部检查并登记 §4。

### 1.2 选型结论与诚实边界

1. **选定**：LA64 端口 `arkrtos_port_get_time_ms()` 用 64 位 `rdtime.d` 差值换算毫秒钟（1 ms 粒度），
   挂在 `ARKRTOS_USE_RDTIME_MS`（默认 0、QEMU LA64 动态档 defconfig y、`-D=0` 可关）下；
   `arkrtos_kernel_get_time()` 按开关切换，`hal.h` 加声明；非 LA64 开档 `#error`。理由：`rdtime`
   是 LA64 唯一的自由运行高分辨率计数，已有实测标定与同源使用；不依赖中断，因此陷入与关中断
   期间照走；改动面只在 1 个端口文件 + 1 个内核函数 + 开关/生成器。
2. **未选**：
   - 改 LA64 节拍记账/陷入期间补拍：仍依赖中断嵌套，且 `ERA/PRMD` 单份、`s_in_trap` 拦截开中断
     的现状是为避免嵌套改错栈帧；改动风险远大于读自由运行计数，且不能覆盖整段关中断时间。
   - 直接 `rdtime / 100000` 作绝对毫秒：QEMU 的 `rdtime` 含宿主机运行时长，guest
     `CLOCK_MONOTONIC` 会显示成宿主 uptime 而不是 guest 启动时长；取首调用基准（或 irq_init
     基准）后由 0 起更贴近旧语义。
   - 给所有端口加 HAL 新函数：当前只有 LA64 可兑现，其它 arch 无实现会让默认关档也增链接面；
     保持 `#if (ARKRTOS_USE_RDTIME_MS == 1)` 下声明/实现，默认关零符号。
3. **诚实边界**：
   - 证据只到 QEMU TCG 模拟的 LA64（L2），不是真机；QEMU 默认（无 `-icount`）按宿主实时推进，
     wall 读数受宿主负载影响；
   - 返回 `uint32` 毫秒，49.7 天回绕与旧 tick 钟口径一致；64 位差值只在单次调用内做，跨调用
     比较按无符号毫秒差；
   - 基准 epoch 在 `arkrtos_port_irq_init()` 抓取，因此「开机到 irq_init」这段时间不计入
     `arkrtos_kernel_get_time()`（偏移恒定为 0）；这与旧 tick 钟在调度启动前为 0 一致；
   - LA64 QEMU 档 `ARKRTOS_USE_SMP=n`，基准抓取与读取均按单核；若以后在 SMP 下开此开关，需要
     复核首核/次核与 epoch 的可见性（本批不声称 SMP 证据）；
   - `arkrtos_kernel_get_tick()` 仍按节拍，依赖它的 `/proc/uptime` 等口径不变；本批只改
     `arkrtos_kernel_get_time()` 这一计时源；
   - 只做 R=1 基准观测（同 T137 D4），不跑 R=10/100 阶梯、两次取小与原生对比，不产出倍数表。

## 2. 判据（正向 + 反假绿，数值冻结）

1. **构建、生成与几何自证（沿用 T136 §2.1 同组参数，不增不减）**：
   - `tools/kconfig/genboard.py --board qemu_loongarch64 --check` 输出 `is up to date`；
     `tools/kconfig/genconfig.py --defconfig config/arkrtos_defconfig --out
     kernelsrc/include/arkrtos_autoconf.h --check` 输出 `is up to date`；
   - 生成的板级头含 `ARKRTOS_USE_RDTIME_MS` 的 guard 形态（`#ifndef` 后 `#define
     ARKRTOS_USE_RDTIME_MS 1`，再 `#endif`），`kernelsrc/include/arkrtos_autoconf.h` 含
     `#ifndef ARKRTOS_USE_RDTIME_MS` / `#define ARKRTOS_USE_RDTIME_MS 0`；
   - 动态档镜像按 T136 原 `EXTRA_CFLAGS` 列表（不新增 `-D`）与同一探针头重编：0 Warning、
     `EXIT=0`；`build/qemu_loongarch64/ldconsts.h` 的 `CHIP_RAM_SIZE` = 25165824；`readelf` 读
     镜像 `__ram_end = 0x01c00000` 且 `__bss_end + 0x10000 <= 0x01c00000`；
   - 同参数短 boot 串口含 `[FS] PASS`，且无 `tlb refill`/`KERNEL refill`/`[Ark RTOS] FATAL`/
     `[Ark RTOS] halted.`。
2. **时钟源实现事实与开关契约（代码层）**：
   - `kernelsrc/include/arkrtos_features.h` 有 `#ifndef ARKRTOS_USE_RDTIME_MS` 默认 `0`，并在
     `ARKRTOS_USE_RDTIME_MS == 1` 且核心非 `ARKRTOS_CPU_CORE_LA64` 时 `#error`；
     `config/kconfig/Kconfig.features` 有 `config ARKRTOS_USE_RDTIME_MS`（`default n` 与说明）；
     `config/qemu_loongarch64_defconfig` 含 `ARKRTOS_USE_RDTIME_MS=y`；
   - `arkrtos_kernel_get_time()` 在 `ARKRTOS_USE_RDTIME_MS == 1` 时返回
     `arkrtos_port_get_time_ms()`，否则保持原 `arkrtos_kernel_tick / (1000 /
     ARKRTOS_TICK_PERIOD_US)`；`arkrtos_kernel_get_tick()` 不变；
   - LA64 端口实现 `arkrtos_port_get_time_ms()`：读 64 位 `rdtime.d`（`la_rdtime64`），以
     `arkrtos_port_irq_init()` 抓取的 epoch 做 64 位差值，除以 `ARKRTOS_PORT_RDTIME_HZ / 1000u`
     （100 000）后返回 `uint32` 毫秒；编译期断言 `ARKRTOS_PORT_RDTIME_HZ % 1000 == 0`；不读
     `arkrtos_kernel_tick`、不依赖中断或节拍；基准未抓前返回 0；
   - `kernelsrc/include/arkrtos_hal.h` 在开关 1 时声明 `uint32 arkrtos_port_get_time_ms(void)`；
     开源文件、`hal.h` 等不受改动的默认关档编译语义逐位不变。
3. **关档反假绿（默认关 / `-D` 覆盖）**：
   - 用 T136 §2.1 同组参数再加 `-DARKRTOS_USE_RDTIME_MS=0` 重建：0 Warning、`EXIT=0`（证明
     板级头 guard 不吞命令行覆盖）；
   - `nm` 读关档 ELF：`arkrtos_port_get_time_ms` 定义数 = 0（未编入端口函数）；on-tier 最终
     ELF：`arkrtos_port_get_time_ms` 定义数 = 1；
   - 关档镜像同参数短 boot 串口含 `[FS] PASS`，无 `tlb refill`/`KERNEL refill`/`FATAL`/`halted.`。
4. **S1 实测（Boot P，最终 on-tier 镜像；`E ` = `exec LD_LIBRARY_PATH=/mnt/ram `）**：
   逐条跑以下四条命令，每条必须落入下列两个分支之一且满足其条件：
   - **finished 分支**：打印 `[ELF] ...: finished after N ms (space 0, exit code 0)`，`N > 0`；
     令 wall = 宿主从发命令到 `finished after` 行的毫秒数，须 `N <= wall` 且
     `wall - N <= max(50 ms, 0.2 × wall)`；
   - **30 s 窗口分支**：打印 `[ELF] ...: still running after 30000 ms, prompt is back (see 'task')`，
     该行宿主 wall 须 `30000 <= wall <= 30000 + max(50, 0.2 × 30000)` = 36 000 ms；随后驱动按
     `[ELF] ... task <id>, space 0` 行抓任务号发 `wait <id> 0`，须打印
     `task <id> exited (exit code 0)`。
   命令与固定预期：
   - `E /mnt/ram/busybox cat /mnt/ram/d.txt`（T137 wall 104 410.7 ms）：**必须走 30 s 窗口分支**
     （窗口行 wall ∈ [30000, 36000] ms，随后 `wait` 退出码 0）——这证明 30 s 上限在陷入主导的
     长命令上也是真实 30 s（旧钟 T137 下 `still running` 0 次，读数 1126 ms）；
   - `E /mnt/ram/busybox sh /mnt/ram/b_grep.sh 1`（T137 wall 18 382.9 ms）：**必须走 finished
     分支**且 N 在 wall 容差内（由此 N ≥ 0.8 × wall，约 14.7 s 以上，远大于旧钟的 1099 ms）——
     这证明陷入期间的计入是真实毫秒；
   - `E /mnt/ram/busybox sh /mnt/ram/b_sed.sh 1`（T137 wall 30 355.8 ms）与
     `E /mnt/ram/busybox sh /mnt/ram/chk_p.sh`（T137 wall 27 867.8 ms）：按实际落入的分支
     满足对应条件（两者都在 30 s 临界）；
   - 反假绿补充：四条命令最终退出码均为 0；若有多条走 finished 分支，其 N 不全相等且不全为 0；
     `b_grep.sh 1` 的 N 满足 above 容差（与旧钟 1099 ms 形成数量级差）；`cat d.txt` 的 30 s 窗口
     行 wall 不得为 0 或数百秒；T137 §2.2 的 `b_grep` N > `cat` N 反向子句不在本批评定
     （勘误见 §1.1，T138 以壁钟一致与 30 s 窗口代替）。
5. **正确性、负向与 `lxstat` 回归（Boot P + Boot Q）**：
   - Boot P 正确性 `E /mnt/ram/busybox sh /mnt/ram/c_p.sh`：最终退出码 0（预期走 30 s 窗口分支
     后由 `wait <task> 0` 收口，因其 wall 约 659 s），输出逐条命中 T136 §2.3 期望：B0
     `cat | sha256sum` = `4b9693b041dd9c1d90ea6445241e716a3a2f6efe416f6f518d873ceadaa8fa74`；B1
     grep sha256 = `da70a425483e05502529a14faffabbbe944f3765725681d881d246afc95bf350`；B2 sed
     sha256 = `ce4908f8e286cf31821a877414a86da1d67400bbb7711a2c19298d9c6c5c70a3`；B3
     `gzip -dc o_gz` sha256 = `4b9693b0…a8fa74` 且 `gzip -l o_gz` 在 30 s 内返回并出表
     `1034942 4194234 75.3%`；B4 tar sha256 =
     `8988469b49e29766c468224b09ea5cc6e59aa38e26fda653c77a3dcc736fa015` 且 `tar_rc=0`；B6
     mawk = `292555987 11642`；`C_END` 出现；串口无 `app fault`、无 `Segmentation fault`、无
     `tlb refill`、无 `KERNEL refill`、无 `[Ark RTOS] FATAL`、无 `[Ark RTOS] halted.`；
   - Boot P 负向：`exec /mnt/ram/grep --version` → exit 127 且输出含
     `cannot open shared object file`；`E /mnt/ram/grep -c 'NO-SUCH-PATTERN-xyz' /mnt/ram/d.txt`
     → exit 1 且输出 `0`；
   - Boot P 末尾 `lxstat` 行 `enosys=0 efault=0`；
   - Boot Q 正确性 `E /mnt/ram/busybox sh /mnt/ram/c_q.sh`：最终退出码 0，输出含
     `{"n":15076,"s":754061196}` 与 `C_END`，串口无 `tlb refill`/`KERNEL refill`/`FATAL`/
     `halted.`；负向 `exec /mnt/ram/jq --version` → exit 127 且输出含
     `cannot open shared object file`；Boot Q 末尾 `lxstat` 行 `enosys=0 efault=0`。
6. **T136 §2.4 基准 R=1 观测（Boot P 的 B0/B1/B2/B3/B4/B6 + Boot Q 的 B5）**：
   - 七条基准各跑 R=1 各 1 次，全部最终退出码 0；每条按 §2.4 的 finished 分支（N > 0 且与 wall
     容差内）或 30 s 窗口分支（窗口行 wall ∈ [30000, 36000] ms 且 `wait` 退出码 0）记录；
   - 不要求跑 R=10→100 阶梯、两次取小或给出 guest/原生倍数表（同 T137 D4，如实登记）；B5 在
     Boot Q 上预期 finished（T137 wall 21 386.1 ms），作为跨 boot 的第二个真实毫秒观测。
7. **流程与局部检查**：`check_encoding_eol()`、`check_doc_index(dry_run=True)` 通过；实现后
   回填 §4 并同步 `docs/README.md`/`docs/README.en.md` 索引与 `docs/欠账盘点.md`、路线图、
   `docs/已知限制.md`/`docs/已知限制.en.md`；全量 `ci_gate`/`coverage_gate.py` 未获本批许可，不跑；
   逐文件 `git add`（禁 `git add -A`/`git add .`）、不新建分支、只推 `origin master`、不删任何文件
   （含临时件）。

## 3. 交付物

1. 本文件（冻结判据 + 读数回填 §4，读数出来不改 §2 数值）；
2. 内核实现：`kernelsrc/include/arkrtos_features.h`（开关默认 0 + 非 LA64 `#error`）、
   `kernelsrc/include/arkrtos_hal.h`（开关 1 声明）、`kernelsrc/src/arkrtos_task.c`
   （`arkrtos_kernel_get_time()` 按开关切换）、`kernelsrc/port/loongarch/la64/arkrtos_port.c`
   （64 位 `rdtime` 毫秒实现与 epoch 抓取）、`config/kconfig/Kconfig.features`（新配置项）、
   `config/qemu_loongarch64_defconfig`（`=y`）、`tools/kconfig/genboard.py`（guard 条目与说明）、
   重新生成的 `board/qemu_loongarch64/arkrtos_board_config.h` 与
   `kernelsrc/include/arkrtos_autoconf.h`；
3. `docs/README.md` 与 `docs/README.en.md` 索引行；
4. 回填时同步 `docs/欠账盘点.md`、`docs/Linux二进制100%兼容-口径与路线图.md` 末尾逐批一行、
   `docs/已知限制.md` / `docs/已知限制.en.md`；
5. 实现附记（§4）：根因与修复点、开关契约与生成文件自证、动态档镜像大小与几何、S1 四条命令
   读数与 wall 对照（含 30 s 窗口分支）、关档构建与 `nm` 零符号、Boot P/Q 正确性/负向/`lxstat`、
   基准 R=1 观测、偏离登记与 §2 逐条判定。

## 4. 实现附记（读数回填，不改 §2 判据数值）

（待实现后回填。）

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

### 4.0 一句话结论

实现提交 `7a1dabc`（9 文件 +122 行，判据冻结父 `4b7bf5c`）；在按 T136 §2.1 原参数重编的最终 on-tier 镜像（5 161 496 B，sha256 `8a6b5594a56bee950394af7dc3787ce0e4b5a6aa8f8c5cb61c6fa57b4c25d00d`）上重跑关档/开档构建、短 boot、Boot P、Boot Q。**核心目标（S1 计时源）达成，但按 §2 全项计本批「部分达标」**：`arkrtos_kernel_get_time()` 改由 64 位 `rdtime.d` 换算后，S1 四条命令、七条基准与正确性 `c_p.sh`/`c_q.sh` 的 guest `finished after N ms` 与宿主 wall 差全部落在 6.3–25.2 ms（容差 `max(50 ms, 0.2 × wall)` 之内，约 0.5%–5.0%）；T137 旧钟同项差 12.4×–92.7×。**未达标项 D1**：§2.4 要求 `cat d.txt` 必须走 30 s 窗口分支，本轮实际走 finished 分支（N=68 012 ms、wall 68 027.0 ms、exit 0，落在 finished 容差内）；`c_p.sh` 也未按 §2.5 括号预期走窗口+wait，而是 `finished after 582 302 ms`、exit 0、输出全命中（D2）。原因：30 s 上限在 `shell_exec_file()` 循环里只在 shell 任务被调度时检查，本轮 `cat`/`c_p` 整个长命令期间 shell 未进入判定，ELF 结束后才打 `finished after`；本轮只换时钟源、未改 shell 等待/调度逻辑。串口全扫 `still running after 30000` 0 次。

- **§2.1 达标**：genboard/genconfig `--check` 均 `is up to date`；板级头 guard `#ifndef`→`#define ARKRTOS_USE_RDTIME_MS 1`→`#endif`、autoconf 为 `0`；on-tier 重编 0 Warning / `EXIT=0`；几何 `CHIP_RAM_SIZE=25165824`、`__ram_end=0x01c00000`、`__bss_end+0x10000=0x01a7d970 <= 0x01c00000`；短 boot 449 行含 `[FS] PASS` 1 次、禁词 0。
- **§2.3 关档反假绿达标**：同参数加 `-DARKRTOS_USE_RDTIME_MS=0` 重编 0 Warning / `EXIT=0`（5 160 768 B，sha256 `edec9040…86b9a`）；`nm` 关档 `arkrtos_port_get_time_ms` 定义数 0、on-tier 1；关档短 boot 419 行含 `[FS] PASS` 1 次、禁词 0。
- **§2.5 达标**：Boot P `c_p.sh` exit 0、T136 §2.3 全部期望命中（B0/B1/B2/B3/B4/B6、`tar_rc=0`、`C_END`），负向 2 条 pass，末尾 `lxstat` `enosys=0 efault=0`；Boot Q `c_q.sh` exit 0 输出 `{"n":15076,"s":754061196}` 与 `C_END`，负向 `jq --version` exit 127 pass，末尾 `lxstat` `enosys=0 efault=0`；两个 boot 串口 `app fault`/`Segmentation fault`/`tlb refill`/`KERNEL refill`/`FATAL`/`halted.` 各 0 次。
- **§2.6 达标**：七条基准 R=1 全 exit 0 且全走 finished 分支、N 在 wall 容差内（wall/N 1.000–1.002×），B5 在 Boot Q 上 finished（N=15 591 ms）。
- **副作用观察（非 §2 判据项，D6）**：示例程序 `example/qemu_loongarch64/main.c` 的 `task_a` SVC 自检把「节拍换算的本地 ms」与「经 SVC 的 `arkrtos_get_time_ms()`」直接比对；T138 后后者走 rdtime 而前者仍按节拍，串口每轮打 `SVC_MISMATCH`（Boot P 180 轮、Boot Q 10 轮）。该自检的比对口径需随新时钟口径另行修正，不属本批范围。

### 4.1 根因与修复点（实现提交 `7a1dabc`，9 文件 +122 行）

1. **计时源切换**——`kernelsrc/src/arkrtos_task.c`：`arkrtos_kernel_get_time()` 在 `ARKRTOS_USE_RDTIME_MS == 1` 时返回 `arkrtos_port_get_time_ms()`，否则保持原 `arkrtos_kernel_tick / (1000 / ARKRTOS_TICK_PERIOD_US)`；`arkrtos_kernel_get_tick()` 不变。
2. **LA64 端口实现**——`kernelsrc/port/loongarch/la64/arkrtos_port.c`：新增 `static unsigned long long la_rdtime64(void)`（`rdtime.d %0, $zero`）；`arkrtos_port_get_time_ms()` 用 `(now - s_rdtime_epoch) / (unsigned long long)(ARKRTOS_PORT_RDTIME_HZ / 1000u)`（=100 000 计数/ms）返回 `uint32` 毫秒，编译期 `#if ((ARKRTOS_PORT_RDTIME_HZ % 1000u) != 0u) #error`；`s_rdtime_epoch` 在 `arkrtos_port_irq_init()` 开头（写 EENTRY 前）抓取一次，`s_rdtime_epoch_valid` 为 0 时返回 0；不读 `arkrtos_kernel_tick`、不依赖中断。
3. **开关与依赖**——`kernelsrc/include/arkrtos_features.h` 新增 `#ifndef ARKRTOS_USE_RDTIME_MS` 默认 `0`，并在 `ARKRTOS_USE_RDTIME_MS == 1` 且 `ARKRTOS_ARCH_CORE != ARKRTOS_CPU_CORE_LA64` 时 `#error`；`config/kconfig/Kconfig.features` 新增 `config ARKRTOS_USE_RDTIME_MS`（`bool`、`default n`、help）；`config/qemu_loongarch64_defconfig` 追加 `ARKRTOS_USE_RDTIME_MS=y`；`kernelsrc/include/arkrtos_hal.h` 在 `#if (ARKRTOS_USE_RDTIME_MS == 1)` 下声明 `uint32 arkrtos_port_get_time_ms(void)`。
4. **生成器与生成头**——`tools/kconfig/genboard.py` 三、平台常量段新增 `("guard", "ARKRTOS_USE_RDTIME_MS", "bool")` 与说明；重新生成 `board/qemu_loongarch64/arkrtos_board_config.h`（第 100–102 行 `#ifndef ARKRTOS_USE_RDTIME_MS` / `#define ARKRTOS_USE_RDTIME_MS 1` / `#endif`）与 `kernelsrc/include/arkrtos_autoconf.h`（第 508–510 行 `#ifndef ARKRTOS_USE_RDTIME_MS` / `#define ARKRTOS_USE_RDTIME_MS 0` / `#endif`）。

### 4.2 构建、生成与几何自证（§2.1）

- 生成检查：`genboard.py --board qemu_loongarch64 --check` → `genboard: board\qemu_loongarch64\arkrtos_board_config.h is up to date`（rc 0）；`genconfig.py --defconfig config/arkrtos_defconfig --out kernelsrc/include/arkrtos_autoconf.h --check` → `kconfig: kernelsrc/include/arkrtos_autoconf.h is up to date`（rc 0）。
- 板级头 guard 与 autoconf 形态见 §4.1；命令行 `-DARKRTOS_USE_RDTIME_MS=0` 能覆盖板级头（§4.3 实测）。
- on-tier 构建（T136 原 `EXTRA_CFLAGS` 列表不增不减 + 同探针头，先 `make clean`）：`EXIT=0`、`warning:` 0 行；镜像 `build/qemu_loongarch64/ark_qemu_la64.elf` = `on_tier.elf`，**5 161 496 B**，sha256 `8a6b5594a56bee950394af7dc3787ce0e4b5a6aa8f8c5cb61c6fa57b4c25d00d`。
- 几何：`build/qemu_loongarch64/ldconsts.h` `#define CHIP_RAM_SIZE 0x01800000 /* 25165824 */`；`nm`/`readelf`：`__bss_end = 0x01a6d970`、`__bss_start = 0x00403000`、`__ram_end = 0x01c00000`；`__bss_end + 0x10000 = 0x01a7d970 <= 0x01c00000`（余 0x182690 = 1 582 736 B）。
- 同参数短 boot：449 行 / 18 779 B，含 `[FS] PASS` 1 次；`tlb refill`/`KERNEL refill`/`[Ark RTOS] FATAL`/`[Ark RTOS] halted.` 各 0 次。

§2.1 全项通过。

### 4.3 关档反假绿（§2.3）

- 关档构建（同参数追加 `-DARKRTOS_USE_RDTIME_MS=0`，先 `make clean`）：`EXIT=0`、`warning:` 0 行；`off_tier.elf` **5 160 768 B**，sha256 `edec90405325896a45f11db99d8dc408796f4a1257aa41646f93428a26486b9a`。
- `nm`：关档 `arkrtos_port_get_time_ms` 定义数 **0**；on-tier 定义数 **1**（`0000000000283fd8 T arkrtos_port_get_time_ms`）。
- 关档短 boot：419 行 / 17 304 B，含 `[FS] PASS` 1 次；`tlb refill`/`KERNEL refill`/`FATAL`/`halted.` 各 0 次。

§2.3 全项通过。

### 4.4 S1 读数与判定（§2.4，Boot P，最终 on-tier 镜像）

`E ` = `exec LD_LIBRARY_PATH=/mnt/ram `；`wall` 为宿主发命令到 `finished after` 行的毫秒数（窗口分支为到 `still running after 30000 ms` 行）；容差 = `max(50 ms, 0.2 × wall)`。

| 命令 | 固定预期 | 实际分支 | exit | N（guest ms） | wall（ms） | 窗口行 wall | wall − N | 容差（ms） | 判定 |
|---|---|---|---:|---:|---:|---:|---:|---:|---|
| `E /mnt/ram/busybox cat /mnt/ram/d.txt` | 必须 30 s 窗口分支 | finished | 0 | 68012 | 68027.0 | — | 15.0 | 13605.4 | **分支不符（D1）**；数值落在 finished 容差内 |
| `E /mnt/ram/busybox sh /mnt/ram/b_grep.sh 1` | 必须 finished 且容差内 | finished | 0 | 12373 | 12397.5 | — | 24.5 | 2479.5 | 通过（N≥0.8×wall=9918，为旧钟 1099 的 11.3×；D3） |
| `E /mnt/ram/busybox sh /mnt/ram/b_sed.sh 1` | 任一分支符合条件 | finished | 0 | 20921 | 20944.7 | — | 23.7 | 4188.9 | 通过 |
| `E /mnt/ram/busybox sh /mnt/ram/chk_p.sh` | 任一分支符合条件 | finished | 0 | 20045 | 20069.4 | — | 24.4 | 4013.9 | 通过 |

- 四条全部 exit 0；四条 N 互不相等且全不为 0（68012/12373/20921/20045）；`b_grep.sh 1` 的 N=12 373 ms 与 wall 容差内、远大于旧钟 1 099 ms（T137 §4.3）。全串口 `still running after 30000 ms` 0 次，故 `cat d.txt` 的「窗口行 wall 不得为 0 或数百秒」子句无从判定——直接原因是 `cat` 未走窗口分支（D1）。
- 机制（读数 + 代码路径）：`shell_exec_file()` 的 30 s 判定 `if ((uint32)(arkrtos_kernel_get_time() - t0) >= 30000)` 位于 `while (arkrtos_elf_running_in(space) != 0)` 循环内，循环体每轮 `arkrtos_task_wait_internal(20)` 后才有机会复查；本轮 `cat`/`c_p` 两个长命令执行期间 shell 任务未进入该判定，ELF 结束后直接以 `finished after N ms` 返回。换 rdtime 只让 `get_time()` 变真（N≈wall），没有改 shell 任务的唤醒/调度与等待逻辑，因此「30 s 回提示符」在本轮未出现。该行为与 §2.4 的固定预期不符，如实登记 D1，不改 §2。

### 4.5 正确性、负向与 `lxstat`（§2.5，Boot P + Boot Q）

**Boot P**（上传 23 项 12 122 902 B / 1 703.4 s，boot 全程 2 589.6 s）：

- 夹具自检 `chk_p.sh` pass=True exit 0 wall 19 254.8 ms；`chmod 744` exit 0 wall 5 707.0 ms；`d.json` sha 命中（pass=True exit 0 wall 8 620.2 ms）。
- 正确性 `c_p.sh`：`finished after 582 302 ms`、exit 0、wall 582 316.8 ms（wall − N = 14.8 ms），未出现 §2.5 括号预期的 30 s 窗口+`wait`（D2）；逐条命中：
  - B0 `busybox cat d.txt | busybox sha256sum` = `4b9693b041dd9c1d90ea6445241e716a3a2f6efe416f6f518d873ceadaa8fa74` ✓
  - B1 grep sha = `da70a425483e05502529a14faffabbbe944f3765725681d881d246afc95bf350` ✓
  - B2 sed sha = `ce4908f8e286cf31821a877414a86da1d67400bbb7711a2c19298d9c6c5c70a3` ✓
  - B3 `sha256sum o_gz` = `670c4e5b27217df0ed0c1d179ad48349e23e50cefbb3bd9a9bd2e2ea37a56406`（压缩 mtime 进头，字节数仍 1 034 942；T137 已登记压缩 sha 仅登记比对）；`gzip -l o_gz` 表 `1034942 4194234 75.3%` 命中（空白规整后匹配），且 guest 时间戳 `[ 2303.171]` → `[ 2308.645]` 夹住其返回（≤5 474 ms < 30 s）；`gzip -dc o_gz` sha = `4b9693b0…a8fa74` ✓
  - B4 tar sha = `8988469b49e29766c468224b09ea5cc6e59aa38e26fda653c77a3dcc736fa015` ✓；`tar_rc=0` ✓
  - B6 mawk = `292555987 11642` ✓；`C_END` ✓
- 串口 59 932 行 / 4 329 644 B：`app fault`、`Segmentation fault`、`tlb refill`、`KERNEL refill`、`[Ark RTOS] FATAL`、`[Ark RTOS] halted.`、`still running` 各 0 次。
- 负向：`exec /mnt/ram/grep --version` exit 127 wall 604.5 ms（输出含 `cannot open shared object file`）pass；`E /mnt/ram/grep -c 'NO-SUCH-PATTERN-xyz' /mnt/ram/d.txt` exit 1 wall 13 168.3 ms（输出 `0`）pass。
- `lxstat`（`handled / other / mprotect`，全项 `enosys=0 efault=0`）：`B0_R1` 234/4/12、`B1_R1` 257/16/12、`B2_R1` 2160/6/16、`B3_R1` 227/3/10、`B4_R1` 139/6/16、`B6_R1` 130/6/12、`__final__` 222 506/60/102。

**Boot Q**（上传 15 项 7 801 799 B / 1 184.0 s，boot 全程 1 254.4 s）：

- 夹具自检 `chk_q.sh` pass=True exit 0 wall 12 140.8 ms；`chmod 744` exit 1 wall 4 853.8 ms（Q 盘无 d.txt，预期）；`d.json` sha 命中（pass=True exit 0 wall 7 313.1 ms）。
- 正确性 `c_q.sh`：finished exit 0 wall 15 256.8 ms，`finished after 15 238 ms`（wall − N = 18.8 ms），输出含 `{"n":15076,"s":754061196}` 与 `C_END` ✓。
- 串口 900 行 / 41 190 B：禁词（含 `still running`）各 0 次。
- 负向 `exec /mnt/ram/jq --version`：exit 127 wall 189.4 ms，pass（输出含 `cannot open shared object file`）。
- `lxstat`：`B5_R1` 588/5/16、`__final__` 584/5/16（全项 `enosys=0 efault=0`）。

§2.5 硬性各条达标；D2 为括号预期未命中的登记。

### 4.6 T136 §2.4 基准 R=1 观测（§2.6）

| 基准 | 应用 | exit | 分支 | N（guest ms） | wall（ms） | wall − N | 容差（ms） | wall / N |
|---|---|---:|---|---:|---:|---:|---:|---:|
| B0 | busybox cat | 0 | finished | 19806 | 19831.2 | 25.2 | 3966.2 | 1.001× |
| B1 | grep | 0 | finished | 12261 | 12276.7 | 15.7 | 2455.3 | 1.001× |
| B2 | sed | 0 | finished | 20976 | 20992.6 | 16.6 | 4198.5 | 1.001× |
| B3 | gzip | 0 | finished | 18202 | 18219.8 | 17.8 | 3644.0 | 1.001× |
| B4 | tar | 0 | finished | 13696 | 13702.3 | 6.3 | 2740.5 | 1.000× |
| B5 | jq（Boot Q） | 0 | finished | 15591 | 15615.7 | 24.7 | 3123.1 | 1.002× |
| B6 | mawk | 0 | finished | 19546 | 19568.4 | 22.4 | 3913.7 | 1.001× |

七条全部 exit 0、全部 `finished after N ms` 且 N 在 wall 容差内（对照 T137 §4.7 wall/N 12.4×–25.7×，旧钟 N 为 1 089–1 768 ms）。§2.6 达标；D4：只跑 R=1，未跑 R=10/100 阶梯、两次取小，不产出 guest/原生倍数表（如实登记、不改口径）。

### 4.7 流程与提交链（§2.7）

- 判据冻结提交 `4b7bf5c`（3 文件 +211：本文 + README 中英行），实现提交 `7a1dabc`（9 文件 +122），回填提交为本提交；逐文件 `git add`（未用 `git add -A`/`git add .`）、未新建分支、只推 `origin master`；未删除任何文件（含临时件；构建产物在项目内 `build/`，运行证据在仓库外临时工作目录，均不入库）。
- 说明：本文提到的 `off_tier.elf`/`on_tier.elf`、`build_t138.log`、`bootP_results.json`/`bootQ_results.json` 等为本次运行留下的证据文件（仓库外临时工作目录与 `build/qemu_loongarch64/`），不作为仓库交付物。
- 局部检查：`check_encoding_eol()` 与 `check_doc_index(dry_run=True)` 通过（回填后重跑；全量 `ci_gate`/`coverage_gate.py` 未获本批许可，不跑）。

### 4.8 偏离登记

| 编号 | 涉及 | 内容 | 性质 |
|---|---|---|---|
| D1 | §2.4 | `busybox cat d.txt` 必须走 30 s 窗口分支，实际走 finished（N=68 012 ms、wall 68 027.0 ms、exit 0，数值在容差内）；全串口 `still running after 30000 ms` 0 次 | **未达标**（分支不符；时钟本身 N≈wall 成立） |
| D2 | §2.5 | `c_p.sh` 未按括号预期走 30 s 窗口+`wait`，实际 `finished after 582 302 ms`、exit 0、wall 582 316.8 ms、输出全命中 | 偏离登记（硬性项达标） |
| D3 | §2.4 | `b_grep.sh 1` 的 N=12 373 ms，容差主判通过（N≥0.8×wall=9 918 ms、旧钟 1 099 ms 的 11.3×）；括号里「约 14.7 s 以上」按字面未达，因本轮 wall 为 12 397.5 ms（T137 为 18 382.9 ms，宿主/QEMU 波动） | 口径登记（不判失败） |
| D4 | §2.6 | 只跑 R=1；未跑 R=10/100、两次取小；不产出倍数表 | 如实登记 |
| D5 | §2.4/§2.5 | 30 s 提示符窗口未触发的原因：`shell_exec_file()` 的 30 s 判定只在 shell 任务被调度时执行；本轮长命令执行期间 shell 未进入判定，结束后直接打 `finished after`；本批只换时钟源、未改 shell 等待/调度 | 遗留欠账（不影响计时正确性证据） |
| D6 | 副作用观察 | 示例 `task_a` 的 SVC 自检比较节拍本地 ms 与 SVC `arkrtos_get_time_ms()`，新口径下每轮打 `SVC_MISMATCH`（Boot P 180 轮 / Boot Q 10 轮；T137 为 `svc_ok`），需后续按新口径修正该自检或改读节拍 | 副作用登记（非 §2 禁词/判据项） |

### 4.9 §2 逐条判定

1. §2.1 构建、生成与几何自证：**达标**。
2. §2.2 实现事实与开关契约：**达标**（实现提交 `7a1dabc`，§4.1）。
3. §2.3 关档反假绿：**达标**（§4.3）。
4. §2.4 S1 实测：**部分达标**——四条 exit 0、全部在容差内、N 互异且非 0、`b_grep` 达标；`cat` 未走必须的 30 s 窗口分支（D1），D3 为字面估计口径。
5. §2.5 正确性/负向/`lxstat`：**达标**（D2 仅括号预期未命中）。
6. §2.6 基准 R=1 观测：**达标**（D4 如实登记）。
7. §2.7 流程与局部检查：**达标**（回填后重跑局部检查，全量门禁未跑）。

**总评：部分达标**（核心计时源目标达成；D1 的 30 s 窗口分支未命中使本批不能记全达标）。

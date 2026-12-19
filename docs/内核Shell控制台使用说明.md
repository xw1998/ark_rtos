# 内核 Shell 控制台使用说明（ark-shell 移植）

**[简体中文](内核Shell控制台使用说明.md) | English([内核Shell控制台使用说明.en.md](内核Shell控制台使用说明.en.md))**

> 源码：[`kernelsrc/shell/`](../kernelsrc/shell/)（上游 [ark-shell](https://gitee.com/xw19981010/ark-shell.git) 原样引入 + 一个 Ark RTOS 平台适配层）。
> 配置：`config/arkrtos_partition.h` 第四节「内核 Shell 控制台」。

## 1. 它解决什么问题

内核提供一个跑在**特权态**的控制台任务，用来在运行期直接观察和控制系统：

- 看内核/分区/任务表/故障记录的实时状态（不必连调试器）；
- **逐槽**启动、停止 App 与驱动——「像电脑程序一样要点一下才启动」以及「随时关掉」这两类需求都在这里落地；
- 需要时**顺手把镜像从串口装进去**（`install` 命令）。

「开机自启与否」**不是运行期开关**：它在打包时就写进镜像头的 `flags` 字段
（`tools/pack_app.py --autostart / --no-autostart`），开机扫描时由内核读取，
`app list` / `drv list` 的 `auto` 列就是它。Shell 只负责运行期的 start / stop。

## 2. 配置项（`config/arkrtos_partition.h`）

| 宏 | 默认 | 说明 |
|----|------|------|
| `SHELL_ENABLE` | 1 | 0 = 不编译控制台任务（省下 ~4KB 内核 RAM + 任务槽）。**取值来自 Kconfig `ARKRTOS_USE_SHELL`**（`arkrtos_features.h` 接成别名）；`0` 档实测省 33184 B Flash / 14620 B RAM |
| `SHELL_DEV_NAME` | `"ttyS0"` | 控制台串口设备名（板级注册名） |
| `SHELL_DEV_ARG` | 115200 | 打开设备时的参数（波特率） |
| `SHELL_TASK_PRIORITY` | 14 | 控制台优先级，取最低，交互不抢业务 CPU |
| `SHELL_TASK_STACK_SIZE` | 3072 | 控制台任务栈（字节，含 ark-shell 行编辑缓冲） |
| `SHELL_TASK_PERIOD_MS` | 2 | 每轮轮询间隔 |
| `SHELL_INSTALL_TIMEOUT_MS` | 120000 | `install` 窗口等待镜像头的上限 |

> **串口归属**：`SHELL_ENABLE = 1` 时内核**不再注册常驻安装任务**，读权归控制台，
> 避免两个读者把同一个 UART FIFO 的字节流随机分掉。安装改由 `install` 命令
> 触发一次性窗口（复用同一个设备句柄）。`SHELL_ENABLE = 0` 时回到常驻安装任务。

## 2.1 开机横幅

控制台起来时先打印一段 ASCII 艺术字，再给出提示符：

```
 ______     ______      _    ___  ____
/ ___\ \   / / ___|_ __| |_ / _ \/ ___|
\___ \\ \ / / |   | '__| __| | | \___ \
 ___) |\ V /| |___| |  | |_| |_| |___) |
|____/  \_/  \____|_|   \__|\___/|____/

Ark RTOS kernel shell - type 'help' for commands.

ark@arkrtos:~$ 
```

- 文案在 `kernelsrc/shell/ark_shell/ark_shell_config.h` 的 `ARK_SHELL_WELCOME`。**不放在
  `arkrtos_shell.c`**：`ark_shell_init()` 先打印欢迎语、再画提示符，内核任务在 init 之后打印的
  任何文字都会落到提示符**下面**，看起来像「横幅卡在命令行里」。把 `ARK_SHELL_WELCOME_ART`
  置 0 就回到通用文案（`Ark Shell v1.0` + `Type 'help' for commands.`）。
- 横幅**只在启动时出现一次**；每条命令执行完只重画 `ark@arkrtos:~$ ` 提示符。等设备就绪请等提示符或
  等静默，不要等横幅。

### 2.2 Shell 功能裁切开关

Shell 的交互类功能是可裁切的：总开关在 Kconfig（`config/kconfig/Kconfig.features` 的 Shell 菜单，
均 `depends on ARKRTOS_USE_SHELL`），`ark_shell_config.h` 的 `ARK_SHELL_ENABLE_*` 用 `#ifndef`
回退到生成的 Kconfig 符号，因此也可以在编译行用 `-DARK_SHELL_ENABLE_*` 直接覆盖。

| Kconfig 符号（`config/arkrtos_defconfig` 默认） | `ark_shell_config.h` 宏 | 默认 | 关闭后的效果 |
|---|---|---|---|
| `ARKRTOS_SHELL_HISTORY`（`y`） | `ARK_SHELL_ENABLE_HISTORY` | 1 | 历史缓冲（8 条 × 128 B，约 1 KB RAM）与该字段从结构体里消失；`history` 命令不注册；↑/↓ 与 Ctrl+P/N 不再翻历史，Ctrl+R 随之强制关闭 |
| `ARKRTOS_SHELL_HISTORY_SEARCH`（`y`，依赖 HISTORY） | `ARK_SHELL_ENABLE_HISTORY_SEARCH` | 1 | Ctrl+R 增量搜索与保存行不编译；`ARK_SHELL_ENABLE_HISTORY=0` 时无条件为 0 |
| `ARKRTOS_SHELL_AUTOCOMPLETE`（`y`） | `ARK_SHELL_ENABLE_AUTOCOMPLETE` | 1 | Tab 补全（命令/路径候选与按列排布）整段编译掉 |
| `ARKRTOS_SHELL_COLOR`（`y`） | `ARK_SHELL_ENABLE_COLOR` | 1 | 提示符/错误/信息四组 ANSI 颜色宏变空串，不输出任何颜色转义 |

关闭任何一项是真正编出（不是运行期跳过）：结构体成员、命令表条目和分支代码都随 `#if` 消失。
`tools/kconfig/genconfig.py` 重新生成 `kernelsrc/include/arkrtos_autoconf.h` 后生效；校验办法见
`docs/Kconfig配置系统.md`。

## 3. 命令一览

| 命令 | 用法 | 说明 |
|------|------|------|
| `help` | `help` | 列出全部命令（含下面这些） |
| `info` | `info` | 内核版本时间、分区表（ABI/硬件签名/各段地址与大小）、任务占用、时基 |
| `app` | `app [list \| start <slot> \| stop <slot> \| uninstall <slot>]` | App 槽位表：type / 状态 / auto / 任务号 / 崩溃计数 / 基址 / 大小 / RAM 窗口 / 入口；启停或卸载单个槽 |
| `drv` | `drv [list \| start <slot> \| stop <slot> \| uninstall <slot>]` | 驱动槽位表，语义同 `app` |
| `task` | `task [<id> [x]]` | 不带参数：内核任务表（优先级 / 状态 / 周期 / 等待时间 / 栈峰值 / 入口）。行首任务号**从 1 开始**（0 = 没有任务），与 `app` / `drv` 列表的 `task` 列同一套编号。带 id：只打印那一个挂起任务的现场——`sp` / 状态 / **原样 56 个帧字**；再加第三个参数多打 `blocks=` 与 `last_reason=`（4 = 观察到 HANDOFF）。帧字故意不过滤：带不带 FPU 扩展帧决定哪个字是 PC，猜哪个字是 PC 就会把回溯变成错答案 |
| `sched` | `sched` | 调度器自检：就绪集（256 位两级位图 + 每优先级链）与任务表**逐条**比对。一致时回 `sched: consistent (bitmap/links == task table)` 与 `ready=<就绪数> top=<最高优先级任务>`；不一致时逐条打印 `#idx prio= status= on_ready= next= prev=`，便于直接定位哪个任务漏挂链 |
| `fault` | `fault` | 故障环形记录：类型 + 任务号 + 时刻（含 `INSTALLFAIL`） |
| `install` | `install` | 打开一次性安装窗口，等待一个 `.svcapp` 镜像（主控先敲命令，再发文件） |
| `log` | `log [0..4]` | 不带参数读当前运行日志级别，带参数改（0=off…4=debug）。日志环的历史内容用 `dmesg` 看 |
| `pool` | `pool` | 镜像池空闲：`free` / `largest`，以及池内固定槽位类型占用 |
| `trace` | `trace [start \| stop \| reset \| dump \| mark <n>]` | 内核事件 trace 的开关、复位、导出与打标记 |
| `cfg` | `cfg [show \| load \| clear]` | 设备端布局配置：查看当前生效值 / 从配置区重新加载 / 清空配置区并回到编译期默认 |
| `syncinfo` | `syncinfo` | 同步对象体检：sem / mtx / cond 三张表（count / owner / creator / waiters）+ 每个 sem 的 `posts takes queued last_waiter qbefore woke reason`，末尾三行 `ghost` / `dup` / `appwait hit`。判定口径见 §8 |
| `stack` | `stack [check \| raw]` | 任务栈用量水印：每个任务的栈总量 / 已用 / 占比，超 75% 打 warn、超 90% 打 danger。`check` 在表后追加一行判词并用返回码表达结果；`raw` 把水印 fill 与最低 PSP 两路拆开打，加栈底采样，用于分辨是哪一路顶到边界。详见《任务栈用量（`stack`）》 |
| `crash` | `crash` | 跨复位崩溃日记：UNINIT 区地址与大小、`boots` / `seq`、每槽故障数 / 最近原因 / 禁用原因 / 禁用时刻 |
| `guard` | `guard` | 每任务心跳合同：是否声明、周期、报到间隔、裁决位 |
| `audit` | `audit` | 内核结构自审 |
| `sec` | `sec [all \| pass \| fail \| find \| skip]` | 安全基线自检（12 项只读）：编译期门禁、槽位 RAM 窗口、结构不变式、镜像头、开机复核 CRC（SKIP）、镜像签名、硬件安全态、看门狗、崩溃台账、控制台认证、Flash 保护（SKIP）、实时性读数。四档结论 `PASS` / `FAIL` / `FIND` / `SKIP`，返回码 = FAIL 条数。见 [安全基线自检](安全基线自检.md) |
| `blk` | `blk [list \| probe \| rd \| wr \| erase \| test]` | 块设备（NOR / 内部 Flash）：枚举、探测、读写、擦除、自测 |
| `fs` | `fs [mount \| unmount \| format \| info \| ls \| wr \| rd \| put \| rm \| test \| err]` | littlefs 卷：挂载 / 卸载 / 格式化 / 容量 / 列目录 / 写 / 读 / 收文件 / 删 / 自测 / 错误名。挂载点形如 `mounted nor0 at 0x0, 4194304 bytes` |
| `mini` | `mini [list \| run <path> \| stop [n] \| count [n] \| limit [bytes] \| forget <path> \| autostart [list \| add <path> \| del <path> \| now]]` | 小程序（放在文件系统里、`run` 时 load 进内存执行的第三种用户态应用）：列实例 / 跑一个路径 / 停一个 / 查改并发上限 / 清某路径的崩溃计数 / 维护开机自启清单 `/mini.autostart` |
| `pwd` | `pwd` | 打印当前工作目录（`/` 显示为 `~`） |
| `cd` | `cd [dir]` | 切换工作目录：绝对路径、相对路径、`.` / `..` / `~`；目标不存在或不是目录时报错，且**不改变**当前目录 |
| `ls` | `ls [-l] [-a] [path]` | 列目录（按当前目录解析）。`-l` 附加类型字符与大小；`-a` 追加 `.` 与 `..`。**无 owner / 时间戳字段**（VFS 不提供，不编造） |
| `cat` | `cat <path>` | 打印一个文件 |
| `rm` | `rm <path>` | 删除一个文件 |
| `mount` | `mount [<target> \| <dev> <off> <size> <target>]` | 列出挂载点，或不带参数时查看 / 建立一个卷 |
| `umount` | `umount <target>` | 卸载一个挂载点 |
| `df` | `df` | 列出挂载点与卷用量；未知容量打 `-`，不编造 |
| `ps` | `ps` | 内核任务与已安装镜像的概览（**无 TTY / CPU 时间字段**：内核不记这笔账） |
| `free` | `free` | 内存概览：内核 RAM 窗口与镜像池（内核无堆，`used` / `free` 打 `n/a`） |
| `uname` | `uname [-a]` | 系统与构建信息（架构 / 版本 / 构建时间） |
| `history` | `history [-c]` | 打印历史命令（含编号）；`-c` 清空历史（含编号/游标/搜索保存行） |
| `which` | `which <command>` | 解析别名到真实命令 |
| `man` | `man <command>` | 等价 `help <command>`，打印某命令的用法 |
| `dmesg` | `dmesg [-c]` | 打印内核日志环（最旧→最新）；`-c` 打印后清空 |
| 内置 | `version` / `clear` / `echo` / `reboot` | `reboot` 走平台钩子，直接写 `AIRCR.SYSRESETREQ` 复位整机 |

### 3.1 Linux 习惯速查

提示符是完整的 bash 形态 `ark@arkrtos:<cwd>$`，`cwd` 为 `/` 时显示 `~`：

```
ark@arkrtos:~$ pwd
/
ark@arkrtos:~$ cd /dev
ark@arkrtos:/dev$ ls
BLED  led0  led1  led2  ttyS0
ark@arkrtos:/dev$ cd ..
ark@arkrtos:~$ 
```

- **相对路径**：`ls` / `cat` / `rm` / `cd` 的路径都按当前目录解析；`.` / `..` / `~` / `~/x` 与绝对路径都支持，规范化后越根报错（**不折回根**）。
- **退出码**：`$?` 打印上一条命令的返回码（Linux 口径：0 = 成功，非 0 = 失败；未知命令为 127）。
- **单项帮助**：`cmd -h` 或 `cmd --help` 打印该命令用法，等价 `help <cmd>` / `man <cmd>`。
- **别名**：`ll`→`ls -l`、`la`→`ls -a`、`dir`→`ls`、`cls`→`clear`、`halt`/`poweroff`→`reboot`；`which <别名>` 显示真实命令。
- **错误文案**：`<name>: command not found`、`<cmd>: too many arguments`、`<path>: No such file or directory` 等按 Linux 措辞。

## 3.2 行编辑与终端约定

回显只由行编辑器负责，输入的字节不会被别处再回显一次。由此定下两条规则，
改动 `ark_shell_line_editor.c` / `ark_shell.c` 的输入路径时按这两条验：

| 动作 | 发往终端的字节 | 判定 |
|------|----------------|------|
| 行尾追加一个字符 | 只发这个字符本身 | 光标本来就停在插入位，不需要任何光标移动 |
| 行中间插入一个字符 | `ESC[K` → 新字符 + 尾部 → `ESC[nD` 回退 n=光标右侧字符数 | 先清行尾再重画，最后把光标停在新字符之后 |
| 退格 / Delete / Ctrl+U / Ctrl+K / Ctrl+W | 各自的清屏 + 重画 | 光标先左移到被删处，再重画 |

**在行尾追加时不能发 `ESC[D`。** 光标本来就在插入位，左移一格会落到上一个
已经打出来的字符上，紧接着的 `ESC[K` 把它抹掉——表现为「打一个字，前一个字
消失」，屏幕上永远只剩最后一个字符，而缓冲区其实是完整的（命令照样执行正确）。
这就是 MobaXterm / PuTTY 等真实终端上看到「显示不全」的根因，与终端无关。

**回车：CR 执行，紧随其后的 LF 被吞掉。** 有的终端一次回车发 `CR LF`，有的只发
`CR`，也有只发 `LF` 的。三种都要能用，且一次回车只能执行一遍：只发 `CR` 或只发
`LF` 时正常执行；`CRLF` 时 `CR` 执行、`LF` 被识别为同一次回车而丢弃。否则第二次
执行的是一个空行，屏幕上会多出一个提示符，历史里也会多一条空记录。

自测方法（PC 模拟器即可）：把回显字节抓下来按 VT100 渲染，输入 `ls` 后屏幕上应当
是 `ark> ls`，而不是 `ark> s`；输入 `echo hi` 后回车，提示符只应出现一次。

**交互按键**：↑/↓（`ESC A`/`ESC B`）与 Ctrl+P/Ctrl+N 在历史里上下翻；Ctrl+R 进入按子串的增量历史搜索
（匹配到的行先填在行编辑器里，回车执行）；Tab 补全命令与路径，多个候选按列排布；←/→、Home/End、
Ctrl+A/Ctrl+E、Ctrl+U/Ctrl+K、Ctrl+W、Delete、Ctrl+D 按 Linux 终端习惯工作。每个按键都受 §2.2 的
裁切开关约束。

### 3.3 命令实现在哪个文件

命令按族拆在 `kernelsrc/shell/`。`arkrtos_shell.c` 只留控制台本体、跨族小工具与
**唯一的**命令注册点，其余各文件自负一族：

| 文件 | 命令 |
|---|---|
| `arkrtos_shell.c` | 控制台任务、`register_kernel_commands()`、`sh_out` / `parse_u32` 等跨族小工具 |
| `arkrtos_shell_image.c` | `info` / `app` / `drv` / `install` |
| `arkrtos_shell_diag.c` | `task` / `stack` / `sched` / `audit` / `guard` / `crash` / `fault` / `log` / `syncinfo` / `rt` / `sec` / `utest` |
| `arkrtos_shell_cfg.c` | `pool` / `cfg` |
| `arkrtos_shell_fs.c` | `blk` / `fs` / `pwd` / `cd` / `df` / `mount` / `umount` / `ls` / `cat` / `rm` / `mkdir` / `rmdir` / `mv` / `cp` / `touch` / `stat` / `chmod` / `chown` |
| `arkrtos_shell_mod.c` | `exec` / `wait` / `ld` / `lkup` / `modules` / `unld` |
| `arkrtos_shell_pmap.c` | `pmap` |
| `arkrtos_shell_misc.c` | `history` / `uname` / `free` / `ps` / `which` / `man` / `dmesg` / `hwsafe` |
| `arkrtos_shell_ushell.c` | App 侧命令注册表与 SVC 0x1A 跳板（不注册具体命令） |
| `arkrtos_shell_internal.h` | 上述文件之间**唯一**允许共享的内部头；只许 `arkrtos_shell*.c` 包含 |

新增一条命令的落点 = 找到它的族文件，实现函数，然后**只在** `arkrtos_shell.c` 的
`register_kernel_commands()` 里注册一次。命令表容量是固定数组，注册点集中在一处，
溢出是静默写越界——所以宁可让 `need` 预算报错，也不要各文件各注册一份。

## 4. 典型操作

### 4.1 控制一个 App（不自启 + 随时退出）

```
ark@arkrtos:~$ app list
id  type  state     auto  task  crash  base        size    ram         entry
 0   app   RUNNING   yes   4     0      0x08060000  131072  0x20014000  0x08060001
ark@arkrtos:~$ app stop 0
app: stopped (image kept in flash)
ark@arkrtos:~$ app list
id  type  state     auto  task  crash  base        size    ram         entry
 0   app   RAW       yes   0     0      0x08060000  131072  0x20014000  0x08060001
ark@arkrtos:~$ app start 0
app: started
```

列的含义：`ram` 是该槽位的 RAM 窗口基址，`entry` 的 bit0 是 Thumb 位。

`stop` 把任务从调度里摘掉、`task` 归零，镜像**仍留在 Flash**，可以反复 start / stop。
状态退回哪个值取决于槽里是什么：

- 安装的镜像 → `LOADED`（下次压实仍可被当作可搬移镜像）；
- 裸烧的开发镜像 → `RAW`（不可搬移、不参与回收，见 §5）。

### 4.2 开机自启（系统服务类）

```bash
# 打包时带上自启位（默认就是带的，显式写更清楚）
python tools/pack_app.py \
       --project example/stm32f427/app_sdk/APP_DEMO/MDK-ARM/app_demo.uvprojx \
       --type app --name APP_DEMO --out build/APP_DEMO/APP_DEMO.svcapp --autostart
# 若希望它“要喊一声才启动”：
python tools/pack_app.py --project <app.uvprojx> --type app --out xxx.svcapp --no-autostart
```

`--info` 可以直接看清单里的自启状态：

```
$ python tools/pack_app.py --info app_demo.svcapp
flags : 0x00000001（开机自启）
```

### 4.3 串口安装（控制台窗口）

1. 串口终端连 `ttyS0`（115200，本板 PA9/PA10），回车看到 `ark@arkrtos:~$ `；
2. 敲 `install`，控制台提示 `install: send the file now`；
3. 主控把 `.svcapp` 原样发出去（`tools/send_image.py` 等）；
4. 控制台打印 `install: ok, slot 0`；失败或超时会打印提示并在 `fault` 里留一条 `INSTALLFAIL`。

> 窗口期间控制台不处理输入（读权已交给安装器），串口是半双工，属正常现象。

### 4.4 设备端布局配置（`cfg`）

```
ark@arkrtos:~$ cfg show
... 当前生效的策略、槽位表、运行期参数 ...
ark@arkrtos:~$ cfg load        # 进入接收状态，等上位机把 512 字节记录发下来
ark@arkrtos:~$ cfg clear       # 擦掉配置区，回到编译期默认
```

能改什么、格式是什么、上位机怎么写这份配置，见
[配置区与安装策略.md](配置区与安装策略.md)。这里只强调两点：

- `cfg load` 是**接收并写入**：它打印就绪行后等 4×128 字节，校验通过才写进 CONFIG
  扇区。手动敲它只会等到超时（`timed out waiting for the record`）——写入由
  `tools/arkrtos_cfg.py write` 或图形界面驱动，协议约定见《配置区与安装策略.md》§6.3；
- `mode` / 槽位表 / 回收力度这类策略字段**默认在重启后才完全生效**（池扫描与镜像
  启动在启动早期已按当时的布局做完），写完请按提示重启；
- 配置区被擦除或全部无效时静默回退到编译期默认布局，不影响启动；
- 校验不过（CRC / 硬件签名 / 模式 / 槽位重叠等）时会保留原有配置并报错，不是带病生效。

### 4.5 镜像池空闲（`pool`）

```
ark@arkrtos:~$ pool
pool: free 641592 B (largest run 510504 B), tasks 5/48
```

`free` 是 Flash 上为 `0xFF` 的字节数，含每个镜像槽位没被写到的尾巴；
`largest` 才是“现在能装下的最大镜像”。判断能不能装下要同时看这两个。

### 4.6 小程序：从文件系统里跑，不占槽位（`mini`）

小程序不安装、不占分区/槽位，就是卷里的一个 `.svcapp` 文件，`run` 时被 load 进内存执行，
退出后代码块与 RAM 块立刻还回池子。完整模型见 [小程序设计.md](小程序设计.md)。

```
ark@arkrtos:~$ mini autostart add /mini_demo.app     # 登记开机自启（写清单 /mini.autostart）
will start at boot
ark@arkrtos:~$ mini autostart                        # 查清单：列出的同时报“卷里找不到”与“已禁用”
[1] /mini_demo.app  1308 bytes
1 listed, 0 missing in the volume, 0 disabled
ark@arkrtos:~$ mini run /mini_demo.app               # 立即跑一个
ark@arkrtos:~$ mini list                             # 在跑 / 在册实例
ark@arkrtos:~$ mini autostart del /mini_demo.app     # 取消自启（删到空时清单文件也删掉）
will not start at boot
```

几条口径：

- **自启清单是账本，不是开关**：`add` 只写清单；启动时逐条尝试，**被崩溃禁用的项不会被启动**，
  日志报 `rc=-19`（`ARKRTOS_MINI_ERR_DISABLED`），不会假装启动成功。
- **并发数可配置**：`mini count [n]` 查/改运行期上限（只能收紧，不超过编译期 `ARKRTOS_MINI_MAX`）；
  装不下时如实报 `NOSPACE`，不会挤掉在跑的实例。
- **连续崩溃会被禁用**：与槽位应用同一套计数，日记在 UNINIT 区跨复位存活；`mini forget <path>` 清。
- **`crash` 会把小程序记账区一起渲染**（路径列在崩溃日记里只存哈希，显示时用自启清单回填；
  对不上就显 `#<hash>`，不会猜一个像样的路径）。

## 5. 与其它路径的关系

| 路径 | 说明 |
|------|------|
| 固定地址烧录裸镜像 | 开发期旁路，**保留**；裸镜像没有镜像头，自启与否退回 `APP_AUTO_START` / `DRIVER_AUTO_START` 全局开关 |
| MDK 下断点调试 | **保留**；调试挂停时整机冻结，此时控制台不响应是正常的 |
| `.svcapp` 串口安装 | 本文 4.3；逐槽自启标志随镜像走 |
| `.svcapp` 烧录器写入 | 见 `docs/Ark RTOS应用安装与调试指南.md` 路径 C |

## 6. 已知边界

1. **PC2 复用**：内核 `"led2"`（蓝灯）与用户态驱动 `BLED_DRV` 注册的 `"BLED"` 是同一个物理灯，
   两者同时跑会互相覆盖显示，演示时只启用其中一个。
2. `reboot` 是整机复位（`AIRCR.SYSRESETREQ`），不是软重启任务。
3. 历史命令缓冲已从上游的 32 条降为 8 条（`ark_shell_config.h`），为内核 RAM 让路；不需要历史可按 §2.2 用 Kconfig 关掉 `ARKRTOS_SHELL_HISTORY`，连 1 KB 缓冲一起省掉。
4. 未知字符/多字节输入按字节透传，中文输入不会被正确回显。

## 日志格式（dmesg 风格）

内核日志每行形如：

```
[    1.234] <6>VFS:347 namespace up: / (ramfs) with /tmp /etc /home /mnt /media, /dev (devfs)
```

- `[  秒.毫秒]`：自启动以来的时刻；
- `<n>`：syslog 优先级（`<3>` err、`<4>` warn、`<6>` info、`<7>` debug）；
- `标签:行号 消息`：`标签` 是模块名，`行号` 是**产生该日志的源码行**，便于直接定位。

运行期级别仍用 `log [0..4]` 调；**历史日志**用 `dmesg` 打印（日志环，默认开、容量可调），`dmesg -c` 打印后清空。

## 日志输出的时延约束（SVC 0x19）

日志发送走的是 SVC 异常处理内部，因此必须**很快返回**：一旦返回过慢，PendSV 无法完成切换，所有任务（含 shell）都会被饿死。

- 每个字节最多重试 `ARKRTOS_LOG_TX_SPIN_LIMIT`（当前 64）次；仍写不进板级发送 FIFO 就**丢弃该字节**继续下一个。
- 取值理由：单字节最坏 ~64 次重试（约数微秒量级），整行日志的处理器占用被限制在亚毫秒级；`200000` 这种量级会让一行日志在 handler 模式里停留数秒，是必须避免的。
- 症状对照：若发现"串口长时间无响应 + CPU 占用报 100% + 停在 `arkrtos_log.c` 的发送循环"，先查这里的预算是否被放大。

## 卸载的语义与空间回收的粒度

`app uninstall <slot>` / `drv uninstall <slot>` 做两件事：把镜像在 Flash 上**作废**，然后**尽力**回收它占的空间。

**作废写在 `type` 字段上（清成 0），不是 `state`。** `state` 只能表达安装/搬移的提交点：安装时先写 UNCOMMITTED（=1），提交时改写为 VALID（=0），两步都是「1→0」的合法编程。镜像一旦提交，`state` 已经是 0，再想写回 1 需要把 0 置 1，而 Flash 编程只能把 1 清成 0——硬件会静默保持 0，卸载于是变成空操作，镜像在下次上电又会被扫回来（这就是「卸载后掉电复活」的成因）。`type = 0` 不是已知镜像类型，`check_header()` 会拒收、上电扫描会丢弃；`magic` 故意保留，好让回收沿用「本区间有带头内容」的判断。

**回收的粒度是池的物理单元（F427 上是 128K）。** 池内某个单元里只要还有一个活镜像，整个单元就擦不掉；而落点已经在池底的镜像不可能再往下搬，所以只要「单元里还有别人」，空间就一直被钉住。命令会如实区分这两种结果：

```
drv: uninstalled (image invalidated, its sector was erased)                        # 单元已空，扇区真的擦掉了
drv: uninstalled (image invalidated; space returns once its sector is free)        # 只是作废，空间还钉着
```

实测（`build/BLED_DRV` + `build/BLED_APP` 两个镜像，池内共 4 个镜像挤在 0 号单元）：停掉并卸载前三个时都只作废、`pool free` 不动；卸载最后一个时该单元再无活槽位，扇区被擦除，`pool free` 由 776244 B 回到 786432 B（该单元整片 0xFF）。

`pool` 给出的 `free` 是「Flash 上为 0xFF 的字节数」，因此包含每个镜像槽位里没被写到的尾巴（1KB 对齐扣掉实际长度的那部分）。它是**物理空闲**，不等于「下一次安装能拿到多少」；判断能不能装下要同时看 `largest`。

## 文件系统（`fs`）

卷建在**板载 NOR**（W25Q128，16 MB）上：卷从偏移 0 开始，大小由 `ARKRTOS_FS_SIZE` 给
（F427 当前 4 MB）。挂载成功会打印一行：

```
fs: mounted nor0 at 0x0, 4194304 bytes
```

**挂载不跨复位保留。** 复位后卷是未挂载状态，要重新 `fs mount`；
App 侧不要自己调严格挂载，走 SVC 0x1C 的子命令 6（幂等"确保挂载"），
原因见《同步原语与令牌守恒.md》§6。

`fs` 的 11 个子命令与 SVC 0x1C 的对应关系：

| shell | SVC 0x1C 子命令 | 语义 |
|-------|-----------------|------|
| `fs wr` / `fs rd` | 1 / 2 | 创建（截断）并写入 / 读到调用方缓冲 |
| `fs rm` | 3 | 删除 |
| `fs info` | 4 / 5 | 单文件状态 / 卷容量 |
| `fs mount` | 6 | **幂等**"确保默认卷已挂载"：已挂载就直接答 0，不再往下调 `arkrtos_fs_mount()` |
| `fs unmount` | 7 | 卸载 |
| （无对应 shell 动词） | 8 | 按偏移读一片：path, buf, len, off —— App / 上位机用，shell 不暴露 |
| （无对应 shell 动词） | 9 | 改名：old, new —— 同样只对 App / 上位机开放 |
| `fs ls` | 10 | 列目录名到调用方缓冲（dir, buf, size, count out） |

`fs format` / `fs put` / `fs test` / `fs err` 不对应上面任何一个子命令：
format 走 `arkrtos_fs_format()`（卷级格式化，完成后自动挂载，**卷上所有文件都会丢**）；
put 是从控制台收一个文件进来；test 是内置自测序列；err 打印错误码的中文名。

`fs ls` 的缓冲格式是**`\n` 分隔、结尾一个 NUL**（不是 NUL 分隔的名字数组）。
解析方按 `\n` 切；装不下的整项不计入返回的 count。

典型闭环：把镜像传进卷，再让内核从卷里就地安装——

```bash
py -3 tools/fs_put.py build/APP_DEMO/APP_DEMO.svcapp --port COM3 --path /APP_DEMO.svcapp
# 串口：
app stop 4
app uninstall 4        # LOADED 态会回 "raw images are not managed here"，先 stop
app install /APP_DEMO.svcapp
app start 4
```

## 崩溃日记（`crash`）

跨复位的崩溃账本，落在共享 RAM 尾部的 UNINIT 区（掉电才清零，复位不丢）。
字段含义、判定规则与"不做什么"见《崩溃恢复与镜像版本把关.md》；这里只记怎么读输出：

```
journal: 0x2000BE00 +512 bytes (uninitialized RAM: kept across reset, cleared by power-on)
boots=35 seq=100

slot type  faults last        hold      held_at
 1   app    3      fault       fault     12840
```

- `boots >= 2` 说明上一回的内容真的活过了一次复位；
- `faults` 是**连续**故障数，重新安装镜像时清零；
- `hold` 非空 = 该槽已被禁用，`app start <slot>` 走的是人工放行路径，不会自动再跑起来。

配套命令：`guard` 看心跳合同、`audit` 看结构自审、`fault` 看本次上电的故障环形记录。

## 同步对象体检（`syncinfo`）

```
sem  used  count  owner  creator  waiters
 0   1     3      -1     1         t4
  sem 0: posts=12 takes=9 queued=1 last_waiter=t4 qbefore=2 woke=t4 reason=4
sync diagnostics: ghost=0 dup=940
sync ghost  : n=0 idx=-1 tid=t0
sync appwait: hit=480
```

判定口径（详细推导见《同步原语与令牌守恒.md》）：

| 看什么 | 健康 | 不健康 |
|--------|------|--------|
| `ghost` | `0` | 任何非 0：有唤醒没带 `ARKRTOS_WAKE_HANDOFF` 却被当成成功，属令牌守恒被破坏 |
| `dup` | 轮询模型下是**正常量**（每次轮询都会撞一次"已登记"） | 只有配合 `ghost` 非 0 才有意义 |
| `count` 与 `waiters` | 令牌要么在 `count`，要么在某个就绪任务手里 | 两者同时非空且对不上，就是漂移 |
| `reason` | 4 = HANDOFF，派发方明确认领了本任务 | 把 `reason == 0` 当成功判据会漏报失败 |
| `appwait hit` | 用户态登记次数，即"走了轮询路径"的次数 | 恒 0 说明 App 侧一次都没走到轮询，先查是不是没在等待 |

同源的另两个计数器在 `log` 里：`tx_drop` 才是控制台真实丢失字节数，
`fifo_full_retries` 是被拒**尝试**数，不等于丢失；
`bad_header` / `bytes_lost` 非 0 说明 FIFO 缓冲头被写穿，那条路上输出是被静默丢掉的。


## 任务栈用量（`stack`）

水印开关是 `ARKRTOS_USE_STACK_USAGE`（默认 1）。任务创建时把栈从下标 1 到 `words-1` 全部写成图案 `0xCDCDCDCD`；扫描时从下标 1 往上数连续未被改动的图案字得到 free，`used = total - free`。

`stack`（不带参数）与 `stack check` 打同一张表：

```
id  total    used     free     pct    entry
 1   1024     304      720      29%    0x0800A1C1
 4   49152    30668    18484    62%    0x08013E5D
stack: 2 task(s), worst 62% (task 4), 0 unmeasured, 0 at/over 90%, 0 not live, 0 shared  (accounting on)
```

- `used` 取**水印填充**与**最低 PSP** 两路里较大的那个：水印是真实峰值不会低估，PSP 只在任务切换时采样、会低估，所以单独看 PSP 小不代表栈用得浅（具体两路怎么对账见下面的 `raw`）；
- 循环里对每个任务就地判定：`pct >= 90%` 打 `^ task N is at X% - raise its stack size`，`>= 75%` 打 `^ task N is at X% - watch it`；
- `stack check` 追加一行判词并**决定返回码**：`stack: check ok - ...`（0）或 `stack: check FAILED - ...`（1）。有条件测不到（`unmeasured != 0`）也判失败——测不到不能当通过；
- 量不到读数时先分清**该不该量**，再判缺陷（三种情形分开，`stack` 表里用 `dead` / `thr` 标出）：
  - `dead`（槽位 `status == INVALID`，任务已结束）：帧可能已还回帧池、也可能被下一个任务接着用，扫出来的是别人内存里的字节，一行数字都不打，只计入 `not live`。内核侧 `arkrtos_task_stack_info_raw()` 对这种槽位直接回 `NOSTATE`；
  - `thr`（活着但 `stack_size == 0`）：`clone(2)` 的契约是「栈由调用者自己 mmap，内核只知道栈顶」，线程用的就是所属进程的栈，进程那一行已经量过，只计入 `shared`；
  - 只有「活着、有自己的栈、却扫不出读数」才进 `unmeasured` 判失败（填充图案没生效）。

> 这条分类不是纸面洁癖：QEMU LA64 十档镜像里 rseq 进程自杀后，它的 32 KB 槽位帧已还回帧池，旧口径把 0x00000000 当成「已用 100%」并对健康镜像判红，`icount-stack` 门禁因此间歇失败（2026-11-28）。

`stack raw` 把两路读数拆开打，并多打一行栈底采样：

```
id  total    used     fill     psp      pct_f  pct_p  entry
 4   49152    30668    30668    9732      62%    19%   0x08013E5D
      bottom 0x2400EA28  [1/8]=0xCDCDCDCD [4/8]=0xCDCDCDCD [7/8]=0xCDCDCDCD
```

| 列 | 含义 | 边界 |
|----|------|------|
| `fill` | 水印扫描出的峰值，不会低估 | 任务真的用过那么深就一定看得出来 |
| `psp` | 任务切换时采样的最低 SP | 只是下界 |
| `bottom ...` | 栈底第 1/8、4/8、7/8 处的**真实内存值** | 全是 `0xCDCDCDCD` = 那里从没被写过；出现别的值 = 那个位置被写过，此时 `pct_f` 通常已经很高 |

这条采样存在的意义是「扫描说用过」与「内存里到底写着什么」必须能对照，否则分不清是栈真用过，还是扫描走错了地址。

三种非数字出口，**都不等于用量 0**：

| 输出 | 含义 |
|------|------|
| `n/a (no stack)` / 普通表整行 `n/a` | 这个任务没有登记的栈范围，测不了 |
| `used` 列正常但 `pct` 列是 `unmeas`、`free` 列是 `0?` | 读出 `used == 0`。0 字节不可能，说明填充图案没生效（开关在位、功能没生效的唯一可检测形态） |
| `stack: accounting is compiled out (ARKRTOS_USE_STACK_USAGE=0) - no numbers to show` | 整块统计被编掉了。命令仍在（帮助里还看得见），但不给编造的数字 |

### 一次真实案例：栈被真的打到底

板上执行 `cd /mnt/nor/va && make`（arkmake 调 arkc 反复跑 `cc --pack`）时 shell 任务栈被打穿：40 KB 测得 40 132 B(97.9%)、56 KB 测得 56 548 B(98%)、72 KB 测得 73 728 B(100%)——**加栈没用，用量跟着栈一起涨**。
硬件写 watchpoint 打在栈底下一个字，命中后 `reg psp = 0x2400E9E8`，比栈底 `0x2400EA28` 还低 64 字节；栈底 dump 出的是 arkc 词法数据（double 常量与 `ct` / `s3` 片段），确认是真溢出而不是水印误判。

根因不在 RTOS：`arkc/src/preproc.c` 的 `process()` 是递归的（宏 rescan，深度上限 64），每层原来都带一个 `char temp[16384]`，4 层就是 64 KB 栈。修法是把这块缓冲从栈搬到池里——按 `process()` **调用槽位**缓存（绝不能按宏深度共享，否则嵌套 rescan 会互相覆写，实测会把 `XSTR(MULTI(1,2))` 展开成 `1 + 1 + 1`），同时把「宏展开超长」从静默截断改为硬报错。

修完在同一块板上实测：boot 2 300 B、`cc -E main.c` 11 236 B、`cc -c main.c` 17 884 B、`make` 30 668 B；栈因此定在 48 KB（62.4%，余 37.6%）。

教训：`stack` 报 100% 时先别怀疑水印逻辑——填充图案从下标 1 被写掉，只有当 SP 真的踩到栈底才会发生。这类缺陷属于「不跑起来看不见」，闸门必须真跑并读数值。

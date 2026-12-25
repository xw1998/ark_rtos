# Ark RTOS 文档目录

## 先读哪一份

| 我想…… | 看这份 |
|---|---|
| 把 App/驱动调试起来、装到板子上、处理崩溃 | **[Ark RTOS应用安装与调试指南.md](Ark RTOS应用安装与调试指南.md)**（操作手册，先读这份） |
| Read the same page in English | [Ark RTOS应用安装与调试指南.en.md](Ark RTOS应用安装与调试指南.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 用英文读这份文档索引（按主题找页） | [README.en.md](README.en.md)（同一组 59 个主题的英文索引；描述是浓缩版，中文页 normative，不新增主张与读数） |
| 搞懂安装策略、设备端配置区、槽位与 RAM 窗口 | [配置区与安装策略.md](配置区与安装策略.md)（配置记录格式 + 两种安装策略） |
| 用英文读同一份配置区与安装策略 | [配置区与安装策略.en.md](配置区与安装策略.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 把为 Linux/Windows 写的 C 程序搬到 Ark RTOS 上跑 | [POSIX与Windows兼容层说明.md](POSIX与Windows兼容层说明.md)（能力表 + 不支持项及原因） |
| 用英文读同一份 POSIX/Windows 兼容层说明 | [POSIX与Windows兼容层说明.en.md](POSIX与Windows兼容层说明.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想知道 App 调内核时那两层编号（服务号 / 子命令号）怎么定、怎么加一个新子命令 | [SVC服务号与子命令表.md](SVC服务号与子命令表.md)（19 个服务号、133 个子命令号（含网络 17，按两个 abi 头文件里的 `SUB_` 宏实测）、ABI 规矩、新加一处要动哪三处） |
| Read the SVC service/subcommand table in English | [SVC服务号与子命令表.en.md](SVC服务号与子命令表.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 内核函数返回的那个负数是什么意思、能不能改成别的值 | [返回码与错误码约定.md](返回码与错误码约定.md)（11 个模块 62 个 `ARKRTOS_*_ERR_*`、值逐处保持历史原样、三个哨兵、三条不得统一的既有契约） |
| 用英文读同一份返回码约定 | [返回码与错误码约定.en.md](返回码与错误码约定.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 在 App 里写 Linux 风格的 socket / select 程序 | [socket与select兼容层.md](socket与select兼容层.md)（名字与边界、SVC 0x1E 契约、阻塞在 App 侧兑现、SOCKET_DEMO、限制） |
| Read the socket/select compatibility page in English | [socket与select兼容层.en.md](socket与select兼容层.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想知道网络协议栈怎么接进来、现在能验证到什么 | [lwIP协议栈接入.md](lwIP协议栈接入.md)（lwIP 2.1.3 端口层、回环网卡、socket 底座、未接真实以太网的边界） |
| Read the lwIP integration page in English | [lwIP协议栈接入.en.md](lwIP协议栈接入.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想知道**第二个 TCP/IP 栈**怎么接进来、宿主演了什么、还差哪些板级证据 | [ark_tcp协议栈接入.md](ark_tcp协议栈接入.md)（vendored 148 文件 + 三件内核自有、四个 Kconfig 符号缺省关、单上下文泵浦与 `linkoutput` 所有权、`append` 拷 0 字节与隐式声明两个真坑、宿主 47 条断言与 `OFF IS OFF`、QEMU/真板/两栈互斥欠账，附 ark_vm 0.1.0/0.2.2 漂移禁令） |
| Read the ark_tcp integration page in English | [ark_tcp协议栈接入.en.md](ark_tcp协议栈接入.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 搞懂 MPU 怎么隔离 App、越权会怎样 | [内存保护与App越权验证.md](内存保护与App越权验证.md)（逐任务 region 配置 + APP_BAD 越权验证） |
| 用英文读同一份内存保护说明 | [内存保护与App越权验证.en.md](内存保护与App越权验证.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 带 MMU 的平台上想**像 Linux 那样直接执行可执行文件**（`exec /mnt/ram/hello a b` 或直接敲路径） | [MMU进程模型与ELF装载.md](MMU进程模型与ELF装载.md)（ELF64/ELF32 两遍法装载、`sp→argc` 入口约定、与 PLV3 探针抢同一页的取舍、**M1 只到「文件即程序」不是「进程」**、软定时器栈装不下陷阱帧的完整根因、RV32 无 MMU 档的 PMP 窗口装载（§9）、M2 欠账表） |
| 用英文读同一份 MMU/ELF 装载说明 | [MMU进程模型与ELF装载.en.md](MMU进程模型与ELF装载.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想在 MMU 档上**跑 Linux 的静态可执行文件**（只发 Linux 系统调用号） | [Linux可执行文件兼容-系统调用ABI.md](Linux可执行文件兼容-系统调用ABI.md)（asm-generic 号表逐条等于 Linux、61 个号在表里且 60 个有 QEMU 实跑读数，两个 ABI 的分界判据，fork/信号/写时复制/共享页/futex 十一档/文件映射写回/`select`/socket/线程/fd 旗标（`fcntl`）/记录锁（`fcntl` 5/6/7，U-27）/调度策略（`sched_*` 十二个号与内核 deadline 类，U-28）/异步 I/O 与 `SIGIO`（`F_SETOWN`/`F_GETOWN`/`O_ASYNC`，U-29）/socket 的 `dup`（U-30）/`siginfo` 与 `SA_SIGINFO` 三参派发（U-31）/非组长线程 `execve` 明确 `-EINVAL`（U-32）/可重启序列（`rseq`）与 `getcpu` 各有一档开关（含 U-33 的 tick 抢占中止点夹具，线程档 20 条），管道默认阻塞（U-26，另有 `O_NONBLOCK` 档），**明确不支持**（`sigqueue` 的实时排队；`siginfo` 与 `SA_SIGINFO` 已有，U-31）、fd 表与窗口堆的降级实现、QEMU 读数与门禁 14 项 + fork 门禁 71 项） |
| 用英文读同一份 Linux 系统调用 ABI 说明 | [Linux可执行文件兼容-系统调用ABI.en.md](Linux可执行文件兼容-系统调用ABI.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想**把 Linux 写法的驱动源码**原样搬进 Ark 跑（`platform_driver`+`probe`+`gpio_chip`+`readl`+`of_*`） | [Linux驱动源码级移植-shim.md](Linux驱动源码级移植-shim.md)（**源码级**、不收 `.ko`；14 个自研薄头 + 静态 arena + devres + 静态 C 表设备树 + platform 总线 + gpiolib-lite + `request_irq` 接到内核中断核心；首个驱动 i.MX6UL `gpio-mxc` 5 路 160 线；i.MX6UL 无 DR_SET 的实证纠错、QEMU 不回灌 PSR 的实测边界、`heap_used=440 peak=480 devres=10` 账本；开关 `ARKRTOS_USE_LINUX_DRV` 默认 0（关档零符号）；门禁 `ldrv` 227 条宿主断言 + QEMU 逐行对账 + 自检） |
| Read the Linux-driver-source-port page in English | [Linux驱动源码级移植-shim.en.md](Linux驱动源码级移植-shim.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想跑**动态链接**的 ELF（`PT_INTERP` + `ld.so`） | [动态链接与PT_INTERP.md](动态链接与PT_INTERP.md)（开关 `ARKRTOS_USE_DYNLOAD` 缺省关、内核按 Linux 约定装载解释器并铺 9 项 auxv、自研 `ld-ark.so` 只做四种重定位（RELATIVE / `R_LARCH_64` / JUMP_SLOT / TLS TPREL64）、夹具为何不是编 `.so`（ld 2.31.1 不支持 `-shared`）、QEMU 读数 2×`PASS`+`exit 105` 与坏夹具 `exit 127`、门禁 13 项、关档 `+2392 B` 与 8 条不支持项） |
| Read the dynamic-linking page in English | [动态链接与PT_INTERP.en.md](动态链接与PT_INTERP.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想知道**真实发行版的二进制**要什么、我们还差哪几道 | [真实Linux二进制-需求清单与差距.md](真实Linux二进制-需求清单与差距.md)（探针 `tools/elf/realbin_probe.py` 的两份真样本实测读数、六道门槛表、四档目标与代价、为什么不做「自研 ld.so 配 glibc」、按号直方图 `lxstat` 的 QEMU 读数与它的合成触发边界、门禁 7 项；结论是**现在跑不起来**，本轮交付的是清单与仪器） |
| Read the stock-binary gap page in English | [真实Linux二进制-需求清单与差距.en.md](真实Linux二进制-需求清单与差距.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想把**真发行版 / musl 的动态二进制**跑起来（`PT_INTERP` → glibc 的 `ld.so`） | [真实Linux动态链接-范围与分期.md](真实Linux动态链接-范围与分期.md)（2026-12-06 打开 11-29 的边界；路线是内核装**真** `ld.so`、不是自研 ld.so 去配 glibc；真样本 `ld.so.1` 153 248 B、1×IRELATIVE + 8×JUMP_SLOT 的事实；P1 装进去 / P2 按实测直方图补 syscall 面 / P3 真 glibc 动态 hello 跑完 / P4 musl 待外部工具链，每期判据与假绿防护） |
| 想知道**望获OS 是怎么宣称完全兼容 Linux 的**、我们该不该照抄 | [望获OS兼容Linux的实现路径剖析.md](望获OS兼容Linux的实现路径剖析.md)（按它公开材料拆成「内核装真 ld.so + 号表补齐 + 用户态 musl/glibc 适配」三条路径，逐条对上本仓现状：哪条已走通、哪条成本最高、哪条是它自己也没做的，结论是**照抄不了、但号表这条必须走**） |
| 想知道「100% 兼容 Linux 程序」这一目标到底怎么量、现在到哪一步 | [Linux二进制100%兼容-口径与路线图.md](Linux二进制100%兼容-口径与路线图.md)（四条判据（号表覆盖率 / 行覆盖率 / 真二进制跑通 / 未实现号必须 -ENOSYS）、今日读数 98/327 = 29.97%、229 条欠账的 11 桶分桶与 T2–T5 排期、明确不承诺的 15 类号及理由、仪器清单） |
| 想知道遗言 / 无缝衔接 / 实时性在三类硬件上各到了哪一步 | [跨架构机制矩阵.md](跨架构机制矩阵.md)（每格三档：真机/QEMU 读数、编译面、编译期拒绝；M4 真机读数、RV32/LA64 QEMU 台账、非 ARM 无缝衔接自 2026-11-20 起有 QEMU 读数（RV32 5/5、LA64 3/3 次 swap: PASS），只剩 LA32 / RV64GC 是 #error） |
| Read the cross-architecture matrix in English | [跨架构机制矩阵.en.md](跨架构机制矩阵.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想分清**一条读数到底是编得过、跑在 QEMU 上、还是真机**（"QEMU 算上板，不是真机"） | [验证载体分级.md](验证载体分级.md)（L0/L1/L2/L3 四档定义、台账 `tools/evidence_levels.tsv` 是唯一来源、QEMU 升不成 L3 的三条实证、每档升到真机最少要做什么、门禁 `evidence-levels`） |
| Read the verification-carrier page in English | [验证载体分级.en.md](验证载体分级.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想**像 VxWorks 那样把可下载模块装进已跑着的系统**（`ld /mnt/ram/modhello.o a b`、`lkup`、`modules`、`unld`） | [MMU平台可下载模块-VxWorks式.md](MMU平台可下载模块-VxWorks式.md)（`ET_REL` 现场链接、内核符号导出表、支持的重定位类型、PLV0 取舍、**与 ELF 是并列的两种模型不是替代**、装载器要 4 KB 栈这个真 bug） |
| Read the same page in English | [MMU平台可下载模块-VxWorks式.en.md](MMU平台可下载模块-VxWorks式.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想让**同一份应用二进制跨架构跑**（`.arkvm` 虚拟化应用，RV32I 解释器） | [ark_vm虚拟化应用接入.md](ark_vm虚拟化应用接入.md)（第五种应用形态；Kconfig `ARKRTOS_USE_ARKVM` 默认 n、`vm run/list/kill/stat/info` 五条命令、port 六回调映射、arena/栈/镜像/优先级预算、QEMU rv32 实跑 `hello, ark_vm` + `[VM] exit 0` 与三条负对照、**逻辑沙箱不是硬件沙箱**、关闭档零变化的核对口径、未测项；§12 记 0.1.0/M5 的同步三件套（`tools/sync_arkvm.py` + `VENDOR.md` + 生成头）、`vm info` 版本自报、LA64 与 RV32 双目标的门禁读数与口径订正） |
| Read the ark_vm integration page in English | [ark_vm虚拟化应用接入.en.md](ark_vm虚拟化应用接入.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想把**程序以密文存在文件系统里、只在内存里解密执行**（保护算法资产，`.svcm` 与 `.arkvm` 通吃） | [程序加密存储与内存解密.md](程序加密存储与内存解密.md)（威胁模型与上限、信封逐字节表、六条开关、两条装载接线与错误码映射、流式原地解密与短读契约、`tools/arkcrypt.py` 与 C 层跨语言对拍、宿主 73 checks / Python 12 checks / QEMU LA64 `seal hello rc=0 inner=9608 env=9656` 与篡改件停在 verify、关档零符号） |
| 用英文读同一份程序加密说明 | [程序加密存储与内存解密.en.md](程序加密存储与内存解密.en.md)（condensed English edition；中文页 normative） |
| 搞懂文件路径怎么解析、挂载点怎么设、`/dev` 与 `/mnt` 从哪来 | [VFS路径命名空间.md](VFS路径命名空间.md)（挂载点、路径解析、根目录约定、设备与持久卷的位置） |
| 用英文读同一份 VFS 命名空间说明 | [VFS路径命名空间.en.md](VFS路径命名空间.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 查调度策略、这一轮调度器改了什么、还剩什么 | [调度器说明.md](调度器说明.md)（位图+链的 O(1) 就绪集、三种调度触发点、实测代价账与未做项） |
| 用英文读同一份调度器设计 | [调度器说明.en.md](调度器说明.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 看调度器在真机上长什么样（图） | 根目录 [`README.md`](../README.md) §调度表现（4.97 s trace 实测图，图存 `docs/img/`） |
| 读英文项目说明 | 根目录 [`readme_en.md`](../readme_en.md)（与中文 [`readme.md`](../readme.md) 对应，同一份内容） |
| 用串口控制台看状态、启停 App、改配置 | [内核Shell控制台使用说明.md](内核Shell控制台使用说明.md) |
| 用英文读同一份 Shell 控制台说明 | [内核Shell控制台使用说明.en.md](内核Shell控制台使用说明.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 搞清 Shell / 日志为什么长这样、和 Linux 差在哪 | [Shell与日志Linux化.md](Shell与日志Linux化.md)（命令风格、日志分级与出口、dmesg 环） |
| Read the Shell-and-logging page in English | [Shell与日志Linux化.en.md](Shell与日志Linux化.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 不想敲命令行，要图形界面 | `python tools/arkrtos_host_gui.py`（连接 / 控制台 / 安装 / 布局配置四个页签） |
| 用脚本 / 自动化流程驱动这块板子 | [`../skills/arkrtos/SKILL.md`](../skills/arkrtos/SKILL.md) 与《Ark RTOS应用安装与调试指南.md》§11 |
| 想在线把配置记录写进设备（不拆板、不用烧录器） | [配置区与安装策略.md](配置区与安装策略.md) §6.3（`tools/arkrtos_cfg.py`）与 §6.5（真机验收结论） |
| 想把板子上跑的过程录成 trace 并画成网页 | [`../skills/arkrtos/SKILL.md`](../skills/arkrtos/SKILL.md) §4.1（武装 / 采集 / 切段 / 渲染） |
| 搞懂同步原语怎么写、令牌为什么不会丢、`syncinfo` 怎么读 | [同步原语与令牌守恒.md](同步原语与令牌守恒.md)（三条契约 + 返回值/唤醒原因 + 排障口径） |
| 用英文读同一份同步原语说明 | [同步原语与令牌守恒.en.md](同步原语与令牌守恒.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 在板上用 arkc（shell 的 `cc`）编程序并**直接跑**（不安装、不占槽位、固定 RAM 窗口） | [arkc板上直跑-M1实机记录.md](arkc板上直跑-M1实机记录.md)（入口契约=向量表 + `--vector-table`、`app run`、四个错误码、优先级为什么在控制台之下、反假绿四条）与 [arkc编译产物上板运行-实施计划.md](arkc编译产物上板运行-实施计划.md) |
| Read the same page in English | [arkc编译产物上板运行-实施计划.en.md](arkc编译产物上板运行-实施计划.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| Read the same page in English | [arkc板上直跑-M1实机记录.en.md](arkc板上直跑-M1实机记录.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 让板上编出来的程序**装到池里任意空块**去跑（可重定位，`.svcm` 走 `mini run`） | [arkc板上直跑-M2可重定位镜像.md](arkc板上直跑-M2可重定位镜像.md)（四遍差分口径、五个静默错答案的坑、宿主对拍与反假绿五条、`cc --pack` 常量、体积账、**未做完的两条判据如实记账**） |
| Read the same page in English | [arkc板上直跑-M2可重定位镜像.en.md](arkc板上直跑-M2可重定位镜像.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 让板上编译出来的产物**掉电后还在**、复位后还能跑（外部 QSPI NOR + littlefs） | [arkc板上直跑-M3b-QSPI持久化.md](arkc板上直跑-M3b-QSPI持久化.md)（AF 权威表来源与逐脚映射、/WP /HOLD 单线坑、为什么读也走位敲、「新建文件被判 I/O 错误」这条只在 littlefs 上现形的内核缺陷、`fs put` 上传通道、24.8 s / 33.7 s 的速度账、跨复位自启尚未达成） |
| Read the same page in English | [arkc板上直跑-M3b-QSPI持久化.en.md](arkc板上直跑-M3b-QSPI持久化.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 板上一声「跑不起来」到底看哪个错误码、编进去多少、怎么一条命令复跑 M1/M2 | [arkc产物上板-错误码表与回归账本.md](arkc产物上板-错误码表与回归账本.md)（三条装载路径的错误码表 + 两处编号重叠、五类典型失败落点、六行尺寸账本、`tools/final_app.py` 四条用例与它自己踩过的四个坑） |
| Read the same page in English | [arkc产物上板-错误码表与回归账本.en.md](arkc产物上板-错误码表与回归账本.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 板上一份工程描述把几份 `.c` 打成一个能跑的镜像（`make`） | [ark make-板上构建工具.md](ark make-板上构建工具.md)（为什么不是 GNU make、五个键、四遍打包的三条硬约束、失败阶段怎么翻成错误码、关掉时零体积、这一轮抓到的两个真缺陷） |
| Read the same page in English | [ark make-板上构建工具.en.md](ark make-板上构建工具.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 从 NOR 上的工程目录 `make` 出一个**标准 C** 的 hello world（`<stdio.h>` + `printf` + `int main`），再 `mini run` 跑起来 | [arkc板上直跑-M4-hello演示.md](arkc板上直跑-M4-hello演示.md)（SDK 两源三头、`cd /mnt/nor/hello && make && mini run` 实录、`printf` 的 `__asm` 取参桩怎么绕开"没有 va_list"、七条硬限制、两条回归用例与 printf 宿主门禁） |
| Read the same page in English | [arkc板上直跑-M4-hello演示.en.md](arkc板上直跑-M4-hello演示.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 编辑器屏幕上的排版不对（`:q` 显示成 `::q`、光标狂闪、行被撕开） | [arkvim编辑器显示约定.md](arkvim编辑器显示约定.md)（五条显示约定的判据、host 三道门禁、板上 rawcap 取证的读法、改这个组件只能走上游） |
| Read the arkvim display-convention page in English | [arkvim编辑器显示约定.en.md](arkvim编辑器显示约定.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 加一个"放在文件系统里、想跑就跑"的小程序（不安装、不占槽位） | [小程序设计.md](小程序设计.md)（两块内存模型 + 装载六步 + 体积上限 + 多实例/崩溃禁用/开机自启清单 + 已知限制） |
| 用英文读同一份小程序设计 | [小程序设计.en.md](小程序设计.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 让两个小程序交接控制权、不停机换版本 | [无缝升级例程.md](无缝升级例程.md)（状态记录 + 请求记录两个文件、三条硬规则、SEAMLESS_V1/V2 实测） |
| Read the seamless-upgrade walkthrough in English | [无缝升级例程.en.md](无缝升级例程.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 让正在跑的任务原地换成另一个镜像（小程序两块 RAM / App 两块 Flash 槽，不加第三级缓冲） | [无缝升级-双缓冲热切换.md](无缝升级-双缓冲热切换.md)（异常栈帧改写四步、arm/take 两段式 API、三条拒绝边界、`mini swap` / `app swap`，以及 F427 上板实测：数据段"不重置"必须重新表述） |
| Read the same page in English | [无缝升级-双缓冲热切换.en.md](无缝升级-双缓冲热切换.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 一个镜像反复崩溃会怎样、装镜像前内核怎么把关 | [崩溃恢复与镜像版本把关.md](崩溃恢复与镜像版本把关.md)（跨复位崩溃日记 + 版本三态判定 + 明确不做签名/回滚） |
| 用英文读同一份崩溃恢复与版本把关说明 | [崩溃恢复与镜像版本把关.en.md](崩溃恢复与镜像版本把关.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| App 崩溃了，它控制过的硬件（电机/继电器）怎么被带离危险态 | [App崩溃硬件安全与遗言机制.md](App崩溃硬件安全与遗言机制.md)（遗言通道 A/B、两阶段中和、计划内交接 handover、`hwsafe` 命令） |
| Read the same page in English | [App崩溃硬件安全与遗言机制.en.md](App崩溃硬件安全与遗言机制.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 决定编什么功能、把上限改大改小 | [Kconfig配置系统.md](Kconfig配置系统.md)（符号名=宏名、依赖约束、零行为变化迁移） |
| Read the same page in English | [Kconfig配置系统.en.md](Kconfig配置系统.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 改一个上限 / 开一个功能 / 挪一段地址，到底该动哪个头 | [配置头导航.md](配置头导航.md)（七个配置头的职责边界、包含顺序、五条规则、四条门禁怎么盯住） |
| Read the configuration-header map in English | [配置头导航.en.md](配置头导航.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 6244 行的 shell 单文件该怎么拆、拆完怎么验 | [Shell命令拆分方案.md](Shell命令拆分方案.md)（只读盘点：命令族行段、跨族共享符号清单、三条硬约束、五步迁移、不做的理由） |
| Read the same page in English | [Shell命令拆分方案.en.md](Shell命令拆分方案.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 查有哪些编译期开关、关掉后调用方看到什么 | [功能开关.md](功能开关.md)（三层开关、逐项"关掉后"语义、真能关的验证方法） |
| 用英文读同一份开关清单 | [功能开关.en.md](功能开关.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想用 C++ 写应用，但要知道能用到哪一步 | [C++支持.md](C++支持.md)（三类边界、运行期符号表与失败语义、静态 arena 堆、各 port 构造器契约、asm 标签与 armcc/IAR 限制、明确取舍、QEMU 十行读数） |
| Read the C++ support page in English | [C++支持.en.md](C++支持.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 用字节流缓冲或定界消息缓冲传数据 | [流缓冲与消息缓冲.md](流缓冲与消息缓冲.md)（两种语义不可混用、返回码为什么避开 -4、开档体积实测） |
| Read the stream/message buffer page in English | [流缓冲与消息缓冲.en.md](流缓冲与消息缓冲.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 要在固定块上分配（零碎片、O(1)、不依赖堆） | [固定块内存池.md](固定块内存池.md)（存储区由调用者提供、拒绝口径、SVC 0x20 子命令） |
| Read the fixed-block pool in English | [固定块内存池.en.md](固定块内存池.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想让空闲时别每 500 µs 被叫醒一次（省电） | [低功耗与tickless.md](低功耗与tickless.md)（按最近事件夹住睡眠、相位结算为什么不会越睡越慢、上限与边界、验证档位） |
| Read the tickless-idle design in English | [低功耗与tickless.en.md](低功耗与tickless.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 要看实时性到底多少、最坏延迟多大 | [实时性与最坏延迟.md](实时性与最坏延迟.md)（DWT 周期计数器、四项读数口径、上板实测、三条边界、调试器清 TRCENA 的坑） |
| 用英文读同一份实时性说明 | [实时性与最坏延迟.en.md](实时性与最坏延迟.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想知道这套构建的安全基线还在不在（12 项只读自检） | [安全基线自检.md](安全基线自检.md)（PASS/FAIL/FINDING/SKIP 四档、12 条检查逐条判据、F427 逐字读数、三条边界与开关体积） |
| Read the security baseline self-check in English | [安全基线自检.en.md](安全基线自检.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 要过安全认证：资产、威胁模型、标准差距、缺口清单 | [安全认证准备.md](安全认证准备.md)（11 类资产与五条信任边界、STRIDE、62443-4-2/303 645/PSA/等保2.0/61508 差距表、17 条缺口寄存器、12 个本地用例、P0–P3 路线） |
| Read the same page in English | [安全认证准备.en.md](安全认证准备.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 要看 App 的 shell 回调怎么回内核执行（隔离执行的设计） | [SEC-G08-隔离执行-设计.md](SEC-G08-隔离执行-设计.md)（**M-08-1..5 已全部落地**：窗口切分、upcall 核心接口、LA64 桩字节与 `SVC 0x23` 分派、跳板改调 `call()` + 三值放行 + 参数搬家、文档与 SDK 边界收口；特权级分离 + 分页档上 App 自定义命令恢复可用且回调真跑在 PLV3（QEMU `plv=3` 读数）。含缺陷现状、三候选机制对比、upcall 窗口布局与 24 字节桩、九步流程、失败语义、判据、反假绿变异、回退方式） |
| 说清板子上有什么硬件、驱动按 compatible 找设备 | [设备树.md](设备树.md)（DTS 子集、dtc_lite、arkrtos_dt API、`dt` 命令；运行时读镜像里的 dtb、`fdt load` 换树、overlay 的 `target=<&label>` 与删除语义） |
| Read the device tree page in English | [设备树.en.md](设备树.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想发一个版本，要说清「这版能当正式版吗」 | [发行版与版本策略.md](发行版与版本策略.md)（版本号规则与三处一致、发布物清单与变更控制、ABI 三编号与升版判据、预览版/正式版/1.0 判据、发版六步、明确不做的四条） |
| Read the release and version-policy page in English | [发行版与版本策略.en.md](发行版与版本策略.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 查某一版到底改了什么、哪些还没验证 | [Release-0.0.3-preview.1.md](Release-0.0.3-preview.1.md)（构建与配置变更、能力与真机证据、体积账本、复现命令、兼容注意、未验证项清单） |
| Read the same page in English | [Release-0.0.3-preview.1.en.md](Release-0.0.3-preview.1.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 查 API 签名与参数 | [api/Ark RTOS_API参考.md](api/Ark RTOS_API参考.md) |
| 想知道它和 Linux 比还差什么、哪些是欠账哪些是定位差 | [与Linux差距盘点.md](与Linux差距盘点.md) |
| Read the same Linux gap inventory in English | [与Linux差距盘点.en.md](与Linux差距盘点.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想知道它和 FreeRTOS / RT-Thread / Zephyr 比还缺什么 | [与成熟RTOS对比.md](与成熟RTOS对比.md)（逐维度矩阵 + 缺口分档 + 明确不做的） |
| Read the same page in English | [与成熟RTOS对比.en.md](与成熟RTOS对比.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 让设备之间互相发现、发事件、远程调用、传数据（软总线） | [软总线接入.md](软总线接入.md)（ark_softbus 同步副本、三钩子端口、MCU 档与 RAM 实测、`bus` 命令与上板自检） |
| Read the softbus integration page in English | [软总线接入.en.md](软总线接入.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 不用 Keil，想用 GNU Make + arm-none-eabi-gcc 编 F427 例程 | [GCC构建指南.md](GCC构建指南.md)（工程位置、工具链、make 用法、与 Keil 的对应、GCC 侧三个坑、验证状态） |
| Read the same page in English | [GCC构建指南.en.md](GCC构建指南.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 在板上跑单元测试、加自己的用例 | [单元测试框架.md](单元测试框架.md)（用例自动注册、断言宏、`utest` 命令、宿主自测门禁、用例清单） |
| Read the same page in English | [单元测试框架.en.md](单元测试框架.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 换芯片前想知道内核耦合了哪些硬件 | [硬件耦合审计.md](硬件耦合审计.md)（耦合点清单与处置、移植要动的范围） |
| Read the hardware-coupling audit in English | [硬件耦合审计.en.md](硬件耦合审计.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想让门禁在 Gitee 上自动跑、并看清哪些项没跑 | [远程CI与门禁裁剪.md](远程CI与门禁裁剪.md)（`ci_gate --remote` 远程档、裁掉的 17 项及其工具链、skip 不等于 pass、未验证部分写死） |
| Read the remote-CI page in English | [远程CI与门禁裁剪.en.md](远程CI与门禁裁剪.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想让空白/制表符/行尾这类"风格问题"被机器判而不是靠人 | [格式基线.md](格式基线.md)（只判四条纯字节规则：无制表符、无行尾空白、文件以换行结尾、无 BOM；豁免 vendored 树；`
\r\n` 让 `__LINE__` 偏移 1143 的实证） |
| Read the format-baseline page in English | [格式基线.en.md](格式基线.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 手上没有板子，想在 PC 上真跑一遍 port 层（trap 入口/上下文切换/SVC 通路/定时器） | [QEMU模拟器移植与验证.md](QEMU模拟器移植与验证.md)（QEMU 9.2.3 环境与依赖 DLL 补丁、RV32 单 M 模式 port、LA64 单核 port、**LA32 的 MCU 档已在本机自建的 `qemu-system-loongarch32`（`ls3a5k32`）上实跑（构建步骤 §6.1.4、读数与门禁 §6.1.5；此前只有 Linux 载体包，见 §6.1.1 的历史记录）**、**SMP 可仿真但内核侧一步未做（§9）**、trap 帧与取号、无 libgcc/libc 约束、**PRMD 位序坑**、串口实录、已知限制、monitor telnet 调试手法、**三目标功能矩阵与逐开关实录（audit / crash_log / mdk_trace / seccheck / softbus / image_sign / hw_safe / kernel_guard）**） |
| Read the same page in English | [QEMU模拟器移植与验证.en.md](QEMU模拟器移植与验证.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 想知道为什么只做双核并行、不做对称调度与 TLB shootdown | [SMP对称调度与TLB-shootdown-设计裁定.md](SMP对称调度与TLB-shootdown-设计裁定.md)（三台阶与本内核现状四条边界、对称调度五条代价、`invtlb` op 在本 QEMU 上的行为表、三条前置全不成立、重开条件 R1–R5 与最小第一步） |
| Read the SMP ruling in English | [SMP对称调度与TLB-shootdown-设计裁定.en.md](SMP对称调度与TLB-shootdown-设计裁定.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 用英文读同一份限制清单（哪些是取舍、哪些是欠账） | [已知限制.en.md](已知限制.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |
| 手上有了真板，想知道卡在真机的项一条条怎么验、判据是什么 | [真机验收清单.md](真机验收清单.md)（19 项规程：SMP/TLB shootdown、每进程地址空间、非 ARM swap、控制台与软定时器两处 32 位栈、RDP/WRP、OTP 一次性语义、产线身份、跨复位回滚、物理注入、Flash 掉电窗口、软总线物理线、以太网 PHY、串口时序与 NVIC、gdb、板端覆盖率、armcc5/IAR 的 C++、四项范围裁定、顺路升档；每项给前置/步骤/判据/失败判词/回写四处，本身不含新读数） |
| Read the on-silicon acceptance checklist in English | [真机验收清单.en.md](真机验收清单.en.md)（condensed English edition；中文页 normative，不新增主张与读数） |

## 目录结构

```
docs/
├── README.md                              # 本文件（文档索引 + API 文档生成说明）
├── README.en.md                           # 【English】本索引的英文版（同一组 59 个主题；描述浓缩，页面集合由 doc-index 门禁逐名核对）
├── Ark RTOS应用安装与调试指南.md             # 【操作手册】开发调试/串口安装/启动流程/故障处理/排错
├── Ark RTOS应用安装与调试指南.en.md         # 【English】Ark RTOS应用安装与调试指南页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 配置区与安装策略.md                      # 【设计说明】分区/池粒度/槽位与 RAM 窗口/配置记录格式/安装策略
├── 配置区与安装策略.en.md                   # 【English】配置区页的浓缩英文版（中文页 normative；不新增主张与读数）
├── POSIX与Windows兼容层说明.md              # 【设计说明】兼容层能力与边界、启动门闩、堆、真机自测
├── POSIX与Windows兼容层说明.en.md           # 【English】兼容层页的浓缩英文版（中文页 normative；不新增主张与读数）
├── SVC服务号与子命令表.md                   # 【协议】服务号（SVC 立即数）+ 子命令号（p[0]）两层的唯一真源、ABI 规矩、加新子命令的三处改动
├── SVC服务号与子命令表.en.md                # 【English】浓缩英文版：19 个服务号总表与子命令数、FILE_SYS 两段路径语义、APP_MGR 从 2 起、四条 ABI 约定、新加子命令三处、小程序 SDK 副本为何不 include；中文页 normative
├── 返回码与错误码约定.md                    # 【协议】11 个模块的 ARKRTOS_*_ERR_* 具名码、值逐处不变、哨兵与不得统一的既有契约
├── 返回码与错误码约定.en.md                 # 【English】浓缩英文版：五条约定、26 个模块 397 处码值账、六个哨兵、八条不得统一、littlefs 两处裸 return -1；中文页 normative

├── socket与select兼容层.md                  # 【设计说明】App 侧 socket/select：头文件与边界、SVC 0x1E wire 契约、阻塞/超时在 App 侧兑现、SOCKET_DEMO、fd 空间重叠等限制
├── socket与select兼容层.en.md               # 【English】浓缩英文版：七个头文件与 Linux 布局、四条边界（只 AF_INET / 无 DNS / 只有 select / 4 个 socket）、内核只登记用户态轮询且按完整参数块匹配、SVC 0x1E 的 8 字参数块与 17 子命令与 -200..-215、未编协议栈时 socket 明着失败、三条限制、SOCKET_DEMO 覆盖项、上板 pass=36 fail=0 与首次上板三处读反导致静默错答案的取证；中文页 normative
├── 调度器说明.md                            # 【设计说明】调度模型、O(1) 就绪集/延时链/时间片、三种触发点、实测与未做项
├── 调度器说明.en.md                         # 【English】调度器页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 同步原语与令牌守恒.md                    # 【设计说明】为何用户态等待只登记+轮询、派发方 peek(only_kernel)、三条契约、四个失败根因
├── 同步原语与令牌守恒.en.md                   # 【English】同步原语页的浓缩英文版（中文页 normative；不新增主张与读数）
├── Shell与日志Linux化.md                    # 【设计说明】Shell 命令风格与日志分级/出口/dmesg 环的 Linux 化取舍
├── Shell与日志Linux化.en.md                 # 【English】浓缩英文版：bash 形态提示符与路径规范化、13 条 Linux 风格命令与 5 个别名、诚实口径（没有的字段打 - 或 n/a）、dmesg 行格式与日志环 4096 B、/dev 改名表与根命名空间、F401 环尺寸覆盖到 512 与链接余量；中文页 normative
├── 内存保护与App越权验证.md                  # 【设计说明】逐任务 MPU region 配置 + APP_BAD 越权验证
├── 内存保护与App越权验证.en.md               # 【English】内存保护页的浓缩英文版（中文页 normative；不新增主张与读数）
├── MMU进程模型与ELF装载.md                  # 【实机记录+设计说明】ELF 装载：页表后端 ELF64（LA64）与无 MMU 档 ELF32（RV32/PMP）；开关/窗口/互斥、两遍法、`sp→argc`、QEMU 实跑读数、`KERNEL refill` 根因、M2 欠账 U-1..U-13
├── MMU进程模型与ELF装载.en.md               # 【English】MMU/ELF 装载页的浓缩英文版（中文页 normative；不新增主张与读数）
├── Linux可执行文件兼容-系统调用ABI.md       # 【实机记录+设计说明】Linux 系统调用 ABI：asm-generic 号表逐条等于 Linux、两个 ABI 的分界、明确不支持项、降级实现、QEMU 读数与门禁
├── Linux可执行文件兼容-系统调用ABI.en.md    # 【English】Linux 系统调用 ABI 页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 动态链接与PT_INTERP.md                  # 【实机记录+设计说明】Linux 动态链接：内核 PT_INTERP 装载 + 自研 ld.so、四种重定位、坏夹具反假绿、QEMU 读数、门禁 13 项、8 条不支持
├── 动态链接与PT_INTERP.en.md               # 【English】动态链接页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 真实Linux二进制-需求清单与差距.md        # 【实测清单】真实发行版 LA64 二进制要什么：探针两份真样本读数、六道门槛、四档目标、为何不自研 ld.so 配 glibc、lxstat 直方图与边界
├── 真实Linux二进制-需求清单与差距.en.md     # 【English】真实二进制差距页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 望获OS兼容Linux的实现路径剖析.md        # 【剖析】别人怎么宣称完全兼容 Linux：三条路径逐条对上本仓现状，结论是照抄不了但号表这条必须走
├── Linux二进制100%兼容-口径与路线图.md     # 【口径+路线】100% 兼容的可测定义（四条判据）、号表覆盖率 98/327、229 条欠账 11 桶分桶与 T2–T5 排期、明确不承诺项
├── Linux二进制100%兼容-T27-pidfd-选型与判据.md     # 【选型+判据】pidfd 族真语义（pidfd_open/send_signal/getfd + waitid P_PIDFD）的选型理由、C1–C12 判据、反假绿 5 条、诚实边界 10 条、交付物与门禁
├── Linux二进制100%兼容-T28-perf-选型与判据.md     # 【选型+判据】perf_event_open(241) 软件事件受限真实现的选型理由、C1–C13 判据、反假绿 5 条、诚实边界 5 条、交付物与门禁
├── Linux二进制100%兼容-T29-landlock-选型与判据.md     # 【选型+判据】landlock 三号(444/445/446) 受限真实现的选型理由（30 表态号逐类归因，唯非特权自沙箱可做）、C1–C14 判据、反假绿 6 条、诚实边界 8 条、交付物与门禁
├── Linux二进制100%兼容-T30-表态号口径复核.md     # 【复核】27 条表态号对 Linux v6.6 源码逐条核 errno 与判序：25 条一致、umount2/swapon 补 flags 前置 EINVAL、ptrace 口径订正（不是 Linux 同义答复）、诚实边界（本层不解析路径时能力门优先）
├── Linux二进制100%兼容-T31-socketpair控制消息与fanotify判序-选型与判据.md     # 【选型+判据】socketpair 端点上的 sendmsg/recvmsg 与控制消息（SCM_RIGHTS/SCM_CREDENTIALS 受限真实现：发时钉引用、MSG_CTRUNC/MSG_CMSG_CLOEXEC 条件、只认自身凭证）、fanotify 两号判序订正（-ENOSYS→-EPERM/-EINVAL）：选型理由、正向 11 条与反假绿 6 条判据、诚实边界 6 条、交付物与门禁
├── Linux二进制100%兼容-T32-临时信号掩码与recvmmsg超时-选型与判据.md     # 【选型+判据】三处借 -ENOSYS 逃避的真语义：pselect6/pselect6_time64 第 6 参 sigset_argpack 临时信号掩码（NULL 忽略 size、size!=8 回 -EINVAL、各返回路径复原）、epoll_pwait/epoll_pwait2 的 sigmask+sigsetsize（先于 epfd 检查）、recvmmsg/recvmmsg_time64 非零 timeout（按 __sys_recvmmsg/do_recvmmsg：不打断第一条阻塞、收到报文后判剩余、剩余写回、写回失败 -EFAULT、MSG_WAITFORONE、零值超时指针第一条即到期）：选型理由、正向 15 条与反假绿 7 条判据、诚实边界 12 条、交付物与门禁
├── Linux二进制100%兼容-T33-socketpair的splice与SCM消费边界-选型与判据.md     # 【选型+判据】socketpair(SOCK_STREAM) 端点的 splice(76) 受限真实现（按 af_unix.c unix_stream_splice_read/unix_stream_read_generic：state.msg==NULL 时 SCM_RIGHTS 记录 detach 后丢弃、引用归还、遇到带 fd 报文尾停，off_in 非零 -ESPIPE、坏指针 -EFAULT、非阻塞三来源、EOF/EPIPE/EINTR/挂起重放）：选型理由、正向 14 条与反假绿 7 条判据、诚实边界 11 条、交付物与门禁
├── Linux二进制100%兼容-T34-socketpair凭证面-选型与判据.md     # 【选型+判据】socketpair 凭证面受限真实现（按 af_unix.c maybe_add_creds/unix_passcred_enabled、net/core/scm.c __scm_recv_common、net/core/sock.c sock_setsockopt/sock_getsockopt：SO_PASSCRED(16)/SO_PEERCRED(17) 判序、按端点置位、任一端置位自动补 {当前任务,0,0} 凭证、显式优先、cmsg 先凭证后 SCM_RIGHTS 且只在接收端 PASSCRED 置位时交付、control 不足/为 NULL 置 MSG_CTRUNC、PEEK 不消费）：选型理由、正向 16 条与反假绿 11 条判据、诚实边界 11 条、交付物与门禁
├── Linux二进制100%兼容-T35-memfd封印与fallocate-选型与判据.md     # 【选型+判据】memfd 封印（F_ADD_SEALS/F_GET_SEALS：按 mm/memfd.c 判序、无 ALLOW_SEALING 初始 SEAL_SEAL、F_SEAL_EXEC 隐式并位、dup 共享）与 memfd 的 fallocate（仅 KEEP_SIZE|PUNCH_HOLE 白名单、按字节打洞、容量 4096B -ENOSPC、封印先于容量，splice/sendfile 目标执法）：选型理由、正向 18 条与反假绿 11 条判据、诚实边界 14 条、交付物与门禁
├── Linux二进制100%兼容-T36-inotify事件源-选型与判据.md     # 【选型+判据】inotify 事件源受限真实现（按 fs/notify/inotify/inotify_user.c：ABI 层成功点钩子发 IN_OPEN/IN_ACCESS/CLOSE_WRITE·NOWRITE/CREATE·ISDIR/DELETE·DELETE_SELF·IGNORED/MOVED_FROM·TO·MOVE_SELF/ATTRIB/MODIFY；struct inotify_event 16B 头+4 对齐名整条出队、8 条队列满标 IN_Q_OVERFLOW(wd=-1)；add_watch ALL_INOTIFY_BITS 判序含 ONLYDIR/DONT_FOLLOW/EXCL_UNLINK/MASK_CREATE/MASK_ADD/ONESHOT/未知位 EINVAL；epoll/poll/select 读就绪=队列非空；边界：显式 rm_watch 不补 IGNORED、无 open(O_CREAT)、rename 不带 ISDIR）：选型理由、正向 19 条与反假绿 15 条判据、诚实边界 15 条、交付物与门禁
├── Linux二进制100%兼容-T37-epoll边沿与ONESHOT-选型与判据.md     # 【选型+判据】epoll 边沿触发/ONESHOT/HUP·ERR·RDHUP 真语义（EPOLLET 观察式边沿 et_last 去重、EPOLLONESHOT 触发后 disarm 需 MOD/ADD 重置、HUP/ERR 不受关注位约束恒报、RDHUP 仅关注位门控且仅 SOCK_STREAM socketpair、shutdown(SHUT_WR) 只报 RDHUP 不报 HUP；探针与 wait 统一判定）：选型理由、正向 14 条与反假绿 12 条判据、诚实边界 12 条、交付物与门禁
├── Linux二进制100%兼容-T38-打开文件描述共享-选型与判据.md     # 【选型+判据】打开文件描述（OFD）共享受限真实现：新增 `s_ofd[64]` 引用计数表并把 fd 槽的 off/fl/owner 移入 OFD；dup/dup2/dup3/F_DUPFD/F_DUPFD_CLOEXEC/fork 继承/pidfd_getfd/SCM_RIGHTS 快照共享同一 OFD（偏移、F_SETFL、F_SETOWN 互见），close 最后引用才回收；FD_CLOEXEC 仍按 fd 独立，flock/kcmp 身份号语义保留，socket sflags 镜像与不跨 fork 继承旧边界不变：选型理由、正向 15 条与反假绿 12 条判据、诚实边界 10 条、交付物与门禁
├── Linux二进制100%兼容-T39-OFD记录锁-选型与判据.md     # 【选型+判据】fcntl OFD 记录锁受限真实现（F_OFD_GETLK(36)/F_OFD_SETLK(37)/F_OFD_SETLKW(38) 复用 s_rslk[8] 表并按锁身份区分：新增 is_ofd + owner（POSIX=进程槽+1，OFD=OFD 号），同 OFD 不冲突、不同 OFD 冲突、POSIX 与 OFD 同进程也互相冲突；l_pid 输入必须为 0 否则 -EINVAL、冲突回填创建者任务号；OFD 锁在 OFD 引用归零（最后一份 fd 关闭）才释放，进程槽重置只清 POSIX 锁；F_SETLEASE/GETLEASE 仍 -EINVAL、无死锁检测）：选型理由、正向 14 条与反假绿 12 条判据、诚实边界 11 条、交付物与门禁
├── Linux二进制100%兼容-T40-fcntl异步通知扩展-选型与判据.md     # 【选型+判据】fcntl 异步通知扩展受限真实现（F_SETOWN_EX(15)/F_GETOWN_EX(16)/F_SETSIG(10)/F_GETSIG(11)，ARKRTOS_USE_LINUX_SIGIO=1 档：s_ofd[] 新增 owner_type 与 sigio_signo 两格，struct f_owner_ex 8 字节 = type@0 + pid@4；F_OWNER_TID/PID 按任务号存储并可回读、F_OWNER_PGRP 无进程组 -EINVAL + 计数、pid 不校验存活、pid=0 清主人；F_SETSIG 只收 0..31（LX_NSIG=32，0=默认 SIGIO(29)），>31/负数 -EINVAL；管道变可读的 SIGIO 投递改用 OFD 信号号并同步 si_code=POLL_IN/si_band/si_fd；dup/fork/SCM 共享 OFD 两格；控制台本体 SET/GET 边界、reset 清表；关档仍 -EINVAL；不改既有 F_SETOWN/F_GETOWN 语义）
├── Linux二进制100%兼容-T41-fcntl文件租约-选型与判据.md     # 【选型+判据】fcntl 文件租约受限真实现（F_SETLEASE(1024)/F_GETLEASE(1025)：新增 s_lease[8] 表（used/type/owner 任务号/path，一路径至多一条），arg 白名单 RDLCK/WRLCK/UNLCK，普通文件以外 -EINVAL 且 GETLEASE 回 F_UNLCK(2)；设/改租约校验打开冲突（WRLCK 撞任意其他打开、RDLCK 撞写打开）、同任务同类型幂等、升级过冲突检查；open/truncate/ftruncate 与租约冲突时立即打破并投递 SIGIO(29) si_code=SI_KERNEL(128)（不阻塞等待）；close/reset 清租约；不改既有记录锁/flock/seal/T40 语义）
├── Linux二进制100%兼容-T42-fcntl管道容量与写寿命提示-选型与判据.md     # 【选型+判据】fcntl 管道容量与写寿命提示受限真实现（F_GETPIPE_SZ(1032)/F_SETPIPE_SZ(1031)：只认管道 fd（回 256=LX_PIPE_BUF；非管道 -EBADF），arg 按 32 位截断，>256 -EPERM，不真正扩缩容；F_GET_RW_HINT(1035)/F_SET_RW_HINT(1036)：arg 为 u64 指针（小端 8 字节），值 0..5 否则 -EINVAL，坏指针 -EFAULT，按 inode 身份存——普通文件/目录路径表 s_fhint[8]（满 -ENOSPC）、管道两端共享、控制台一格、其余对象按 OFD；F_GET_FILE_RW_HINT(1037)/F_SET_FILE_RW_HINT(1038) 与 Linux ≥5.18 一致如实 -EINVAL，F_NOTIFY(1026) 无 dnotify -EINVAL；reset 清表）
├── Linux二进制100%兼容-T43-openat2路径解析约束-选型与判据.md     # 【选型+判据】openat2 路径解析约束真实现（RESOLVE_BENEATH(0x08) 要求相对路径、绝对路径先 -EXDEV 后校验 dirfd，.. 越基准 -EXDEV；RESOLVE_IN_ROOT(0x10) 绝对路径按 dirfd/cwd 为根解释、.. 在根处钳住、先校验 dirfd；RESOLVE_NO_XDEV(0x01) 借 arkrtos_vfs_mount_count/info 比较起点与结果最深挂载点，不同 -EXDEV；RESOLVE_CACHED(0x20) 接受为提示位；BENEATH|IN_ROOT 同开与未知位 -EINVAL；不改其他 syscall 路径解析，旧 T2b NO_XDEV 断言升级）
├── Linux二进制100%兼容-T44-POSIX-AIO-RESFD-eventfd通知-选型与判据.md     # 【选型+判据】POSIX AIO IOCB_FLAG_RESFD 真实现（提交期按 Linux v6.6 判序：aio_reserved2→-EINVAL、aio_fildes 存在性→-EBADF、aio_resfd 必须是 eventfd（坏 fd -EBADF / 非 eventfd -EINVAL）、opcode 白名单（POLL/NOOP(6)/4/其余 -EINVAL），失败从 io_submit 返回（短提交）不压事件不通知；被接受 iocb 在事件入环后对 eventfd 计数饱和 +1（与 EFD_SEMAPHORE 无关）；aio_flags 未知位订正为忽略；T9 坏 fd/POLL/NOOP 断言随之订正，事件模型其余仍记 event.res）
├── Linux二进制100%兼容-T45-POSIX-AIO-提交期校验与访问模式-选型与判据.md     # 【选型+判据】POSIX AIO 提交期字段校验与访问模式对齐（宽度/size_t 溢出最前检查 ILP32 buf>4G/nb>2G、LP64 nb>LLONG_MAX → -EINVAL，先于 fildes/resfd/opcode；访问模式按 OFD fl 提交期判 EBADF；目录读 -EINVAL、写 -EBADF；iovec 提交期导入：nb>1024 先判、坏表 -EFAULT、总长按 ABI 上界、不验 iov_base；off<0 与 off+total 溢出 -EINVAL；FSYNC/FDSYNC 字段 buf/off/nb/rw_flags(offset 12) 非零 -EINVAL 且仅 FILE/MEMFD/DIR 允许；运行期 buf=0 → -EFAULT、无别名控制台 -ESPIPE、长度按 0x7FFFF000 钳制；T9/T44 断言订正）：选型理由、正向 10 条与反假绿 12 条判据、诚实边界 10 条、交付物与门禁
├── Linux二进制100%兼容-T46-信号处理旗标-SA-NODEFER与SA-RESETHAND-选型与判据.md     # 【选型+判据】信号处理旗标 SA_NODEFER/SA_RESETHAND 真实现（进入 handler 时按 SA_NODEFER 不自动屏蔽本信号、sa_mask 照旧；SA_RESETHAND 在寄存器写成功后把 handler 重置为 SIG_DFL 且 flags 位保留；交付失败不重置、pending 放回；SA_RESTART 仍不实现）：选型理由、正向 10 条与反假绿 12 条判据、诚实边界 10 条、交付物与门禁
├── Linux二进制100%兼容-T47-POSIX-AIO-管道-eventfd-socketpair-选型与判据.md     # 【选型+判据】POSIX AIO 对非寻址对象的受限真实现（管道/eventfd/socketpair 的 PREAD/PWRITE/PREADV/PWRITEV 复用既有对象原语：空/EOF/EAGAIN 先于 EFAULT、读端关闭 EPIPE+SIGPIPE 先于 buf 判、eventfd 无 write_iter 提交期 -EINVAL、eventfd 向量读总长≥8 取 8 字节按 iovec 散布、DGRAM/SEQPACKET 整条读后散布、阻塞 fd 按非阻塞尝试 -EAGAIN）：选型理由、正向 12 条与反假绿 12 条判据、诚实边界 10 条、交付物与门禁
├── Linux二进制100%兼容-T48-POSIX-AIO-timerfd-signalfd与非寻址对象提交期判序-选型与判据.md     # 【选型+判据】POSIX AIO 补齐 timerfd/signalfd 受限真实现（PREAD/PREADV：长度检查先于到期或 pending、空先于 buf、先清计数/先出队再拷贝（EFAULT 已消费）、按 iovec 顺序散布只写 8/128 字节、多余不碰、offset 忽略）+ 其余非寻址对象（inotify/epoll/pidfd/memfd_secret/io_uring/bpf/perf/landlock）提交期 -EINVAL、inotify 写 -EBADF（按 WSL 6.18 实测；bpf/perf 权限未实测如实标注）+ timerfd/signalfd 读与 inotify 写(2) 语义对齐：选型理由、正向 12 条与反假绿 12 条判据、旧断言订正 4 处、诚实边界 10 条、交付物与门禁
├── Linux二进制100%兼容-T49-POSIX-AIO-IOCB-CMD-POLL-选型与判据.md     # 【选型+判据】POSIX AIO `IOCB_CMD_POLL`(5) 受限真实现（提交期判序沿用 T44/T45：reserved2 → 宽度 → fildes → resfd → opcode 白名单加 POLL → precheck 判 nbytes/offset/rw_flags 非零 -EINVAL、不做访问模式检查、对象能力表放行 FILE/MEMFD/DIR/CONSOLE/PIPE_R/PIPE_W/SOCKPAIR/MQ/PIDFD/INOTIFY + SELECT 档 EVENTFD/TIMERFD/SIGNALFD/EPOLL + SOCKET 档 SOCKET，URING/SECMEM/BPF/PERF/LANDLOCK 提交期 -EINVAL；就绪掩码子集 POLLIN/POLLOUT/POLLERR/POLLHUP/POLLNVAL，按 `raw & (mask|ERR|HUP|NVAL)` 过滤，管道读端无数据且写者全关只报 HUP 不置 IN；未就绪请求记入上下文 pending 表（每上下文 8 槽，在飞=环+pending≤8 否则短提交），`io_getevents` 先扫 pending 再取环且仍不阻塞；`io_cancel` 按 obj 匹配取消 pending 回 0 + res=-ECANCELED(125)（Linux 实测为 EINPROGRESS，如实登记差异）；RESFD 在扫描出事件时通知）：选型理由、WSL 6.18 实测表、正向 11 条与反假绿 12 条判据、旧断言订正 2 处、诚实边界 10 条、交付物与门禁
├── Linux二进制100%兼容-T50-POSIX-AIO-io_getevents阻塞与超时等待-选型与判据.md     # 【选型+判据】POSIX AIO `io_getevents`/`io_pgetevents`/`io_pgetevents_time64` 阻塞与超时等待（timeout 指针先读、坏指针 -EFAULT 先于 ctx/参数；按 WSL 6.18 实测：NULL 或负 ns 视为无限等待、`{0,0}` 非阻塞、nsec>=1e9 归一化、毫秒向上取整、`>0x7FFFFFFF` ms 截断、`nr<0` 保留 -EINVAL 不复制怪癖；入口判序 timeout 拷贝 → ctx → min/nr → nr==0 → pending 扫描 → 取环；events 指针只在有事件拷贝时校验（旧 T9 断言订正为 0）；`got < min_nr` 时首次记 deadline、临界区登记 per-task 等待槽（`s_aio_wait`，含 inf/ci/cookie/deadline/got）睡 100 ms 时间片返回 `LX_RET_RETRY`，重放沿用首次 deadline 与 got、事件到达即早醒、到期返回已取条数、信号打断无事件 -EINTR / 有事件先返回已取、端口不能重放 -EAGAIN（已取>0 返回已取）；io_getevents(4)=native timespec、io_pgetevents/64=16 字节 `__kernel_timespec`；io_destroy/reset 清等待槽；不改 T49 res 掩码口径）：选型理由、WSL 6.18 实测表、正向 14 条与反假绿 12 条判据、旧断言订正 1 处、诚实边界 10 条、交付物与门禁
├── Linux二进制100%兼容-T51-POSIX-AIO-io_pgetevents-usig临时信号掩码-选型与判据.md     # 【选型+判据】POSIX AIO `io_pgetevents`(292)/`io_pgetevents_time64`(416) 第 6 参 `usig` 临时信号掩码真实现（`struct __aio_sigset` 按指针宽度：ILP32 8 字节 `{u32 sigmask,u32 sigsetsize}`、LP64 16 字节 `{u64,u64}`；首次判序 timeout 读 → usig 结构体拷贝 -EFAULT → sigmask 非 NULL 时 sigsetsize!=8 -EINVAL 与 sigset 拷贝 -EFAULT → ctx → min/nr，`sigmask=NULL` 不检查 sigsetsize；参数校验后 `lx_ss_arm` 替换（非 OR）当前掩码并丢弃 KILL/STOP 位；等待期被 usig 遮住的 pending 不打断、被 usig 解屏蔽的 pending 立即 -EINTR；所有返回路径（含错误/非阻塞/到期/-EINTR/-EAGAIN）恢复原掩码，仅重放保持 armed；重放不重读 usig；订正 T50 口径：got==0 且有未屏蔽 pending 时 -EINTR 优先于非阻塞/到期/min0 nr0，got>0 返回已取；io_getevents(4) 不解析第 6 参；T50 判据 12 的 usig=0x1234 订正为 0）：选型理由、WSL 6.18 实测表、正向 12 条与反假绿 12 条判据、旧断言订正 2 处、诚实边界 10 条、交付物与门禁
├── Linux二进制100%兼容-T52-io_uring_register-注册文件表缓冲区eventfd-选型与判据.md     # 【选型+判据】io_uring_register 8 个 opcode 真实现（固定文件表 16 槽/注册缓冲区 4 个/eventfd 通知/probe；SQE flags 校验 + IOSQE_FIXED_FILE + READ_FIXED/WRITE_FIXED 绝对地址语义）：选型理由、WSL 6.18 实测表、正向 9 条与反假绿 3 条判据、诚实边界 8 条、交付物与门禁
├── Linux二进制100%兼容-T53-io_uring_setup参数与enter判序-flags-CQSIZE-EXT_ARG-NO_SQARRAY-ENABLE_RINGS-选型与判据.md     # 【选型+判据】io_uring_setup 参数/标志与 io_uring_enter 判序（120B params 先拷/resv 校验/flags 已知与支持位拆分/TASKRUN_FLAG 需 COOP/DEFER_TASKRUN 需 SINGLE_ISSUER/CQSIZE 取整与上限/CLAMP/R_DISABLED/NO_SQARRAY/回显 flags）+ enter（to_submit/min_complete 不设上限、0x20/0x40/0x80 接受、REGISTERED_RING -EBADF、R_DISABLED -EBADFD、GETEVENTS 真等待：直接 sigset/EXT_ARG 24B+timespec 超时+临时信号掩码、per-task 等待槽+LX_RET_RETRY、无重放端口 -EAGAIN）+ register ENABLE_RINGS(12) + NO_SQARRAY 直接索引：选型理由、WSL 6.18 实测表、正向 13 条与反假绿 5 条判据、旧断言订正、诚实边界 8 条、交付物与门禁
├── Linux二进制100%兼容-T54-io_uring同步opcode-OPENAT-STATX-FALLOCATE-FADVISE-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：FALLOCATE(17)/OPENAT(18)/STATX(21)/FADVISE(24) 按 WSL 6.18 实测字段布局与判序（fixed/buf_index 校验、statx 路径先于 buffer、fallocate 长度取 addr/mode 取 len、fadvise addr 非零取长度否则回退 len），复用既有核心，边界 8 条、判据 13 条
├── Linux二进制100%兼容-T55-io_uring同步opcode-OPENAT2-MADVISE-RENAMEAT-UNLINKAT-MKDIRAT-SYMLINKAT-LINKAT-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：OPENAT2(28)/MADVISE(25)/RENAMEAT(35)/UNLINKAT(36)/MKDIRAT(37)/SYMLINKAT(38)/LINKAT(39) 按 WSL 6.18 实测字段布局与判序（fixed/buf_index 校验与先判序、openat2 how 先于路径、madvise 忽略 fd 接受 fixed、rename_flags 仅 0、unlink_flags 未知位 EINVAL、symlinkat/linkat 已存在 EEXIST 否则 EROFS），复用既有核心，边界 8 条、判据 15 条
├── Linux二进制100%兼容-T56-io_uring同步opcode-FSETXATTR-SETXATTR-FGETXATTR-GETXATTR-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：FSETXATTR(41)/SETXATTR(42)/FGETXATTR(43)/GETXATTR(44) 按 WSL 6.18 实测字段布局与判序（path 版先判 fixed -EBADF；GET flags 非 0 先于一切 -EINVAL；fd 版 prep 先于 fd 解析；buf_index/file_index/path 版 fd 忽略；复用 T4 进程内 xattr 表 lx_xattr_set/lx_xattr_get；空名/CREATE|REPLACE 保持 T4 口径、不落盘、名≤31 值≤64），边界 8 条、判据 15 条
├── Linux二进制100%兼容-T57-io_uring同步opcode-SYNC_FILE_RANGE-SHUTDOWN-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：SYNC_FILE_RANGE(8)/SHUTDOWN(34) 按 WSL 6.18 实测字段布局与判序（sync_file_range 用 off/len/sync_range_flags、addr/ioprio/buf_index/splice_fd_in 非 0 -EINVAL、prep 先于 fd、fd 先于 flags、非普通文件 -ESPIPE；shutdown 用 fd/len(how)、off/addr 等非 0 -EINVAL、fd→种类(-ENOTSOCK)→how(-EINVAL)、socketpair 本地点位 + net SUB_SHUTDOWN 同 syscall），边界 9 条、判据 15 条
├── Linux二进制100%兼容-T58-io_uring同步opcode-SPLICE-TEE-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：SPLICE(30)/TEE(33) 按 WSL 6.18 实测字段布局与判序（SPLICE：fd=out、splice_fd_in=in、off@8=off_out、addr@16=off_in（数值，-1=NULL）、splice_flags@28 合法集 0xF|0x80000000(FD_IN_FIXED)、ioprio 非 0 -EINVAL 先于 prep、prep 先于 fd、fd 先于 len、管道端非 NULL 偏移 -ESPIPE、file/memfd 负偏移 -EINVAL、file→memfd -EINVAL、pipe→file 沿用 T8 -EROFS、socketpair→pipe 沿用 T33/T23 真搬、固定表 in/out 槽位 -EBADF；TEE：off/addr 必须为 0（非 -1）、flags 低位 0x1/0x4/0x8/0xF 接受忽略、同一管道 -EINVAL、非管道 -EINVAL、len=0 0；两 opcode 均同步内联、遇阻塞一律 -EAGAIN、源 EOF 0、无读者 -EPIPE+SIGPIPE；lx_splice/lx_tee 拆快照非阻塞核心复用），边界 12 条、判据 18 条
├── Linux二进制100%兼容-T59-io_uring同步opcode-FILES_UPDATE-FIXED_FD_INSTALL-FTRUNCATE-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：FILES_UPDATE(20)/FIXED_FD_INSTALL(54)/FTRUNCATE(55) 按 WSL 6.18 实测字段布局与判序（FILES_UPDATE：off@8=offset 低 32 位、addr@16=用户 fd 数组、len@24=条数、rw_flags/splice_fd_in 必须 0、addr3 忽略、FIXED -EINVAL、未注册表 -ENXIO、偏移路径 u32 溢出 -EOVERFLOW 先于表/addr 越界 -EINVAL 先于 addr=0 -EFAULT、部分失败沿用 T52 清坏槽及后续；INDEX_ALLOC(低32=0xFFFFFFFF) 取最低空闲槽安装并写回槽号、满表 -ENFILE、addr=0 -EFAULT；FIXED_FD_INSTALL：fd=固定槽须带 FIXED_FILE，其余字段必须 0，无 FIXED -EBADF（prep 字段先于 FIXED、FIXED 先于 flags），install_fd_flags@28 仅 bit0 NO_CLOEXEC，默认 FD_CLOEXEC=1，成功回新 fd 共享 OFD、固定槽保留；FTRUNCATE：off@8=新长度 u64，其余字段必须 0，prep 先于 fd、fd 解析先于 off 符号，负 off -EINVAL，io_uring 层目录 -EINVAL（syscall 版保持 -EISDIR），长度 >0xFFFFFFFF 本层 -EINVAL，memfd 清零增长/seals 先于容量，常规文件可写才截断；lx_fd_install_snap 移出 SOCKET 守卫无条件编译），边界 11 条、判据 20 条，probe keep 集订正为 31 位
├── Linux二进制100%兼容-T60-io_uring同步opcode-EPOLL_CTL-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：EPOLL_CTL(29) 按 WSL 6.18 实测字段布局与判序（fd@4=epfd、len@24=op ADD/DEL/MOD、off@8=目标 fd 低 32 位截断 int32、addr@16=用户 12 字节 packed epoll_event；ioprio/buf_index/splice_fd_in(file_index) 非 0 -EINVAL 先于一切；非 DEL 先拷事件 addr=0/1 -EFAULT 先于 epfd/目标/op；坏 epfd -EBADF、非 epoll -EINVAL、坏目标 -EBADF、target==epfd -EINVAL、非法 op -EINVAL；ADD 重复 -EEXIST、MOD/DEL 未 watch -ENOENT；MOD/DEL 带 EPOLLEXCLUSIVE -EINVAL、ADD 接受；FIXED 位忽略按普通 fd；rw_flags/addr3 忽略；复用 T37 epoll 对象与 lx_ep_apply 核心），边界 11 条、判据 20 条，probe keep 集订正为 32 位
├── Linux二进制100%兼容-T61-io_uring同步opcode-SOCKET-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：SOCKET(45) 仅 SOCKET 档按 WSL 6.18 实测字段布局与判序（fd@4=domain、off@8 低 32 位=type 高位截断、len@24=protocol、file_index@44=1-based 固定槽、0 普通 fd；ioprio/rw_flags/addr/buf_index 非 0 -EINVAL 先于一切；fi!=0 且 SOCK_CLOEXEC -EINVAL 先于 type/domain/表；type 掩标志后 >=SOCK_MAX -EINVAL 先于 domain；domain 非 AF_INET -EAFNOSUPPORT；type 非 STREAM/DGRAM -ESOCKTNOSUPPORT；proto 非 0 -EPROTONOSUPPORT；fi=0xFFFFFFFF -ENFILE、无表 -ENXIO、fi>ff_n -EINVAL；fi=0 回普通 fd 带 CLOEXEC/NONBLOCK，fi!=0 装固定槽回 0 可覆盖；addr3 忽略、FIXED 位忽略、personality 不检查；net pending 走 LX_RET_RETRY 不写 CQE 不推进当前 SQE；固定槽 socket 沿用既有对象层引用边界），边界 11 条、判据 20 条，probe keep 集订正为 33 位
├── Linux二进制100%兼容-T62-io_uring同步opcode-SEND-RECV-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：SEND(26)/RECV(27) 仅 SOCKET 档按 WSL 6.18 实测字段布局与判序（fd@4=fd、addr@16=buf、len@24=len、rw_flags@28=msg_flags；SEND 忽略 off/file_index，RECV prep 要求 off@8==0 且 file_index@44==0 否则先于 fd 回 -EINVAL；ioprio/buf_index/addr3 忽略；判序 pick_file 坏 fd -EBADF → 非 socket 种类 -ENOTSOCK（含 len=0）→ len==0 回 0 → socketpair 收发（PEEK/TRUNC/DONTWAIT/NOSIGNAL，DGRAM 报文边界，SCM 记录/消费同步）或 net SUB_SEND/SUB_RECV（len>0xFFFF -EMSGSIZE、只认 DONTWAIT/非阻塞判 EAGAIN、阻塞 LX_RET_RETRY 由 enter 交 SVC 重放）；SEND addr=0 len>0 -EFAULT、RECV 空队列先 EAGAIN 再拷（有数据 addr=0 -EFAULT）；FIXED 走固定槽（lx_sp_read_f/write_f），无表/越界 -EBADF；net flags 不转发、fd<=2 无 fd 表项差异如实登记），边界 12 条、判据 20 条，probe keep 集订正为 35 位
├── Linux二进制100%兼容-T63-io_uring同步opcode-SENDMSG-RECVMSG-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：SENDMSG(9)/RECVMSG(10) 仅 SOCKET 档按 WSL 6.18 实测字段布局与判序（fd@4=fd、addr@16=msghdr*、len@24 只校验高半位(>=0x80000000 -EINVAL)后忽略、rw_flags@28=msg_flags；prep off@8!=0 -EINVAL 先于 msghdr 拷贝；msghdr 拷贝 addr=0 -EFAULT 先于 fd；pick_file 坏 fd -EBADF；偏移 44 splice_fd_in 非 0 在 fd 之后 -EINVAL；非 socket 种类 -ENOTSOCK；ioprio/buf_index/addr3 忽略；socketpair 复用 lx_sp_sendmsg_f/recvmsg_f（iovec≤16、SCM_RIGHTS/凭证、PEEK/DONTWAIT/DGRAM 报文边界、name 发送 -EISCONN / 接收 T31 口径 sockaddr_un len=2）、net 复用 sendmsg/recvmsg 核心（control 非空 -EOPNOTSUPP、SUB_SEND/SUB_SENDTO/SUB_RECV/SUB_RECVFROM、EAGAIN+replay/LX_RET_RETRY）；FIXED 走固定槽快照，无表/越界 -EBADF；len>=0x80000000 -EINVAL、iovlen>16 -EINVAL 等本层边界如实登记），边界 12 条、判据 20 条，probe keep 集订正为 37 位
├── Linux二进制100%兼容-T64-io_uring同步opcode-ACCEPT-CONNECT-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：ACCEPT(13)/CONNECT(16) 仅 SOCKET 档按 WSL 6.18 实测字段布局与判序（ACCEPT：fd@4=监听 fd、addr@16=sockaddr*、off@8=addrlen 指针、accept_flags@28 仅 SOCK_NONBLOCK|SOCK_CLOEXEC，len/buf_index/accept_flags 非法位 -EINVAL 先于 fd；ioprio/addr3/file_index 在 prep 忽略；判序 prep → fd(-EBADF) → 种类(-ENOTSOCK) → 地址/addrlen(-EFAULT) → 接受；addr==0 成功且不写回 addrlen，addr!=0 校验 16 字节地址与 addrlen 指针后一律写 16；新 fd 按 flags 填 NONBLOCK/CLOEXEC；file_index@44 1-based 固定槽安装，0xFFFFFFFF 恒 -ENFILE、无表 -ENXIO、越界 -EINVAL；空队列 net EWOULDBLOCK 映射 CQE -EAGAIN。CONNECT：fd@4=fd、addr@16=sockaddr*、off@8=addrlen 数值、len/buf_index/ioprio/rw_flags/file_index 必须 0 先于一切，addr3 忽略；判序 prep → 地址指针拷贝(-EFAULT) → fd(-EBADF) → 种类(-ENOTSOCK) → addrlen 8..128(-EINVAL) → family(-EAFNOSUPPORT) → SUB_CONNECT；EINPROGRESS 非阻塞原样/阻塞 LX_SOCK_POLL_MS 重放；FIXED 走固定槽并拒绝 file_index；net pending 走 LX_RET_RETRY 不写 CQE 不推进当前 SQE），边界 12 条、判据 20 条，probe keep 集订正为 39 位
├── Linux二进制100%兼容-T65-io_uring同步opcode-SEND_ZC-SENDMSG_ZC-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：SEND_ZC(47)/SENDMSG_ZC(48) 仅 SOCKET 档按 WSL 6.18 实测补齐，每条 SQE 两条 CQE（主 CQE flags=0x2 F_MORE + 通知 CQE flags=0x8 F_NOTIF，同 user_data，REPORT_USAGE 通知 res=0x80000000）；SEND_ZC：fd@4、addr@16=buf、len@24、rw_flags@28 忽略校验、ioprio@2 合法掩码 0xD（POLL_FIRST/FIXED_BUF/REPORT_USAGE）非法位 -EINVAL+通知先于 fd，off/buf_index/file_index 忽略，addr3/personality 非 0 → 单条 -EINVAL flags=0 无通知；判序 prep → fd(-EBADF) → 种类(pipe -ENOTSOCK、socketpair -EOPNOTSUPP) → 缓冲区(-EFAULT，len==0 成功 0) → net SUB_SEND（len>0xFFFF 本层 -EMSGSIZE，pending 走 LX_RET_RETRY，DONTWAIT/非阻塞 -EAGAIN）。SENDMSG_ZC：addr@16=msghdr*、len@24 完全忽略，off/file_index/非法 ioprio 位 -EINVAL+通知先于 fd，buf_index/rw_flags 忽略，addr3/personality 单条 -EINVAL，判序 prep → lx_msg_read(-EFAULT 先于 fd) → fd(-EBADF) → 种类(-ENOTSOCK/-EOPNOTSUPP) → net SUB_SEND。本层不是硬件零拷贝（内核缓冲拷贝发送、通知立即写出），边界 12 条、判据 20 条，probe keep 集订正为 41 位
├── Linux二进制100%兼容-T66-io_uring同步opcode-POLL_ADD-POLL_REMOVE-选型与判据.md     # 【选型+判据】io_uring 异步族核心：POLL_ADD(6)/POLL_REMOVE(7) 仅 SELECT 档按 WSL 6.18 实测补齐（POLL_ADD：fd@4、poll32_events@28 低 16 位 poll 掩码、len@24 仅 0/1(MULTI)、off/addr/buf_index 非 0 与 personality/ioprio 非法与 len>1 皆 -EINVAL 先于 fd、file_index/addr3 忽略；就绪用 ppoll 同口径 lx_poll_revents，未就绪登记固定 16 槽 pending 表，每次 enter 与 GETEVENTS 重放扫描写出 CQE，HUP/ERR 恒报；MULTI 首次报告带 F_MORE(0x2) 并置闩锁不重复报，扫描见非就绪或读消费钩子清闩锁复报；POLL_REMOVE：addr=目标 ud、len=flags(2 UPDATE_EVENTS/4 UPDATE_USER_DATA，纯 MULTI 位或 >0x7 -EINVAL)、off=新 ud、poll_events=新掩码，命中 pending 删条目回主 CQE 0 + 追加原 ud -ECANCELED(125)，更新则改事件/ud 回 0，查不到 -ENOENT；SELECT 档 41→43 位（无 SELECT 仍 40 位），其余 op6/op7 非 SELECT 档单条 -EINVAL），边界 12 条、判据 20 条
├── Linux二进制100%兼容-T67-io_uring异步族核心-TIMEOUT-TIMEOUT_REMOVE-选型与判据.md     # 【选型+判据】io_uring 异步族核心：TIMEOUT(11)/TIMEOUT_REMOVE(12) 八档按 WSL 6.18 实测补齐（TIMEOUT：addr@16=__kernel_timespec* 16B、len@24 必须恰好 1（len=0/2/3 -EINVAL）、timeout_flags 在 rw_flags@28 不是 off（off/fd 忽略）、buf_index/file_index/personality/ioprio/addr3 任一非 0 -EINVAL；判序 prep -EINVAL → addr -EFAULT → 负 timespec -EINVAL；tv_nsec>=1e9 归一化；合法 flags 掩码 0x6D（ABS=1/BOOTTIME=4/REALTIME=8/ETIME_SUCCESS=0x20/MULTISHOT=0x40），UPDATE=0x2/LINK_TIMEOUT_UPDATE=0x10/>=0x80 与 MULTISHOT|ABS -EINVAL；相对 deadline=now+ms、ABS 取低 32 位 wrap 安全比较，时间源 arkrtos_kernel_get_time() 毫秒 tick，惰性扫描（enter 普通路径+GETEVENTS 重放路径），阻塞等待片按最早 deadline 收紧；到期写单条 CQE res=-ETIME(-62) flags=0，ETIME_SUCCESS 接受但 res 仍 -62；MULTISHOT 写 flags=0x2(F_MORE) 并按 interval 复报、每次扫描至多 1 条防 0ms 死循环；固定 16 槽 tmo 表满 -ENOMEM；TIMEOUT_REMOVE：addr=目标 ud、len 必须 0、rw_flags 必须 0、FIXED_FILE -EINVAL（IO_LINK 接受）、命中 pending 回主 CQE 0 + 追加原 ud -ECANCELED(125) 并删条目、查不到 -ENOENT；八档全编入：非 SELECT 40→42 位、SELECT 43→45 位），边界 12 条、判据 20 条
├── Linux二进制100%兼容-T68-io_uring异步族核心-ASYNC_CANCEL-选型与判据.md     # 【选型+判据】io_uring 异步族核心：ASYNC_CANCEL(14) 八档按 WSL 6.18 实测补齐（addr@16 目标 ud、fd@4 目标 fd、cancel_flags 在 rw_flags@28 合法掩码 0x3F：ALL=1/FD=2/ANY=4/FD_FIXED=8/USERDATA=0x10/OP=0x20，FD&ANY 与 OP&ANY -EINVAL；off/splice_fd_in/ioprio/personality 非 0 -EINVAL，buf_index/addr3 忽略，len 仅 OP 位用（低 8 位 opcode）；默认按 ud 匹配、FD 按解析后打开文件描述身份匹配 poll 条目（含固定槽）、OP 比对 opcode（TIMEOUT=11/POLL_ADD=6）、ANY 匹配全部；FD 坏 fd/未注册固定槽 -EBADF 先于匹配；单条命中主 CQE 0 + 追加目标 -ECANCELED(125)，无命中 -ENOENT；ALL/ANY 取消全部并回命中条数（0 回 0）、每条追加 -125（扫描序 poll 先 timeout 后）；取消后条目清除不再出 CQE；八档全编入：都无 33→34、仅 SELECT 36→37、仅 SOCKET 42→43、SELECT+SOCKET 45→46 位），边界 12 条、判据 15 条
├── Linux二进制100%兼容-T69-io_uring同步opcode扩展-BIND-LISTEN-选型与判据.md     # 【选型+判据】io_uring 同步 opcode 扩展：BIND(56)/LISTEN(57) 仅 SOCKET 档按 WSL 6.18 实测补齐（BIND：fd@4=socket、addr@16=sockaddr*、off@8=addrlen 数值（范围 [16,128] 之外 -EINVAL）、len@24 必须 0、addr3@48 忽略、rw_flags/ioprio/buf_index/file_index/splice_fd_in/personality 非 0 -EINVAL；判序 prep -EINVAL → addr==0 -EFAULT → pick_file -EBADF → 种类 -ENOTSOCK → addrlen 范围 -EINVAL → family AF_INET -EAFNOSUPPORT → SUB_BIND；AF_UNSPEC 按本层 lx_bind 回 -EAFNOSUPPORT 记为差异；LISTEN：len@24=backlog（沿用 lx_listen 截断 >0x7FFFFFFF→0、>255→255）、off@8/addr@16 必须 0、字段闸门同 BIND、判序 prep -EINVAL → pick_file -EBADF → -ENOTSOCK → 非 STREAM -EOPNOTSUPP → SUB_LISTEN；FIXED_FILE 经 lx_uring_pick_file 解析固定文件表，IO_LINK 接受忽略，未知 SQE flag 0x80 -EINVAL；仅 SOCKET 档编入：都无 34、仅 SELECT 37、仅 SOCKET 43→45、SELECT+SOCKET 46→48 位），边界 12 条、判据 15 条
├── Linux二进制100%兼容-T70-io_uring跨环消息与设备命令-MSG_RING-URING_CMD-选型与判据.md     # 【选型+判据】io_uring 跨环消息与设备命令：MSG_RING(40)/URING_CMD(46) 八档全编入按 WSL 6.18 实测补齐（MSG_RING：fd@4=目标环 fd、off@8=目标 CQE user_data（u64）、len@24=目标 CQE res（int32 截断）、user_data@32=源 CQE user_data、rw_flags@28=msg_flags（合法 0；2 SEND_FD 本层 -EOPNOTSUPP、其余 -EINVAL）；自环先目标 CQE 后主 CQE；跨环直接写目标环 CQ + notify；非环 fd -EBADFD、坏 fd -EBADF、目标 CQ 满 overflow 计数丢弃、目标未 mmap -EFAULT；判序 ioprio/personality -EINVAL → pick_file -EBADF → msg_flags → addr/buf_index/file_index -EINVAL；URING_CMD：ioprio/personality -EINVAL → pick_file -EBADF → 所有文件种类 -EOPNOTSUPP（WSL socket 差异记边界）；FIXED_FILE 走 lx_uring_pick_file，IO_LINK 接受忽略，未知 SQE flag -EINVAL；probe 位数 都无 34→36、仅 SELECT 37→39、仅 SOCKET 45→47、SELECT+SOCKET 48→50），边界 13 条、判据 15 条
├── Linux二进制100%兼容-T71-io_uring-6.18新opcode-PIPE-READV_FIXED-WRITEV_FIXED-选型与判据.md     # 【选型+判据】io_uring 6.18 新 opcode：PIPE(62)/READV_FIXED(60)/WRITEV_FIXED(61) 八档全编入按 WSL 6.18 实测补齐（READV_FIXED/WRITEV_FIXED 复用注册缓冲表 bv[] 按 iovec 逐段校验并真实读写 memfd/只读文件，iov_len==0→-EFAULT、越界→-EFAULT、nr>1024→-EINVAL、nr==0→0、ioprio→-EINVAL、判序 ioprio→uvec→fd→buf_index，FIXED_FILE 走 pick_file；PIPE 真实建管道、普通 fd 或 1-based file_index 固定槽（写回 0-based 槽号、覆盖允许、ALLOC 取空槽、越界/坏指针回滚、无表 -ENXIO、表满/ALLOC -ENFILE、fixed+O_CLOEXEC -EINVAL、O_NOTIFICATION_PIPE→LX_ENOPKG(65)、O_DIRECT 接受）、prep 闸门 fd/off/addr3/ioprio 非 0→-EINVAL；probe 位数 都无 36→39、仅 SELECT 39→42、仅 SOCKET 47→50、SELECT+SOCKET 50→53），边界 13 条、判据 15 条
├── Linux二进制100%兼容-T72-io_uring异步epoll_wait-EPOLL_WAIT-选型与判据.md     # 【选型+判据】io_uring 异步 epoll_wait：EPOLL_WAIT(59)（仅 SELECT 档编入）按 WSL 6.18 实测补齐（复用 T37 epoll 对象 s_ep[]，抽 lx_ep_send_events 与 syscall epoll_wait 共用；就绪立即 CQE res=count，无就绪登记每环 16 槽 pending 表 epw[] 返回 EXEC_PENDING，每次 io_uring_enter/GETEVENTS 重放扫描写出 CQE；判序 prep 闸门→pick_file→非 epoll -EINVAL→maxev 校验 0/负/INT_MAX/178956971 超上界 -EINVAL→写出/登记；addr 不前置拒绝、写时 -EFAULT；ONESHOT/ET 复用 T37；FIXED_FILE 走 pick_file、IO_LINK 放行；ASYNC_CANCEL 扫 poll→epw→timeout 追加 -ECANCELED；非 SELECT 档 -EINVAL；probe 位数 都无 39 不变、仅 SELECT 42→43、仅 SOCKET 50 不变、SELECT+SOCKET 53→54），边界 13 条、判据 15 条
├── Linux二进制100%兼容-T73-io_uring异步族核心-FUTEX_WAIT-FUTEX_WAKE-FUTEX_WAITV-选型与判据.md     # 【选型+判据】io_uring 异步族核心：FUTEX_WAIT(51)/FUTEX_WAKE(52)/FUTEX_WAITV(53)（八档全编入）按 WSL 6.18 实测补齐（复用 lx_futex_key/lx_futex_wake_key 键与唤醒原语；WAIT 读 word 不等 -EAGAIN、相等登记每环 16 槽 pending 表 fut[]（满 -ENOMEM）；WAKE 同步计数唤醒 syscall+io_uring 等待者返回实际唤醒数；WAITV 提交时逐项校验 128 元素 struct futex_waitv、全匹配登记全局 4 槽元素池、被唤醒 CQE res=被唤醒元素下标；futex2 flags 0x8F/U32/NUMA(WAIT 拒/Wake 忽略)/MPOL 接受；fd 当 flags 不解析文件；ASYNC_CANCEL 扫 poll→epw→timeout→fut 追加 -ECANCELED；probe 位数四档全 +3：39→42 / 43→46 / 50→53 / 54→57），边界 15 条、判据 15 条
├── Linux二进制100%兼容-T74-io_uring剩余opcode-LINK_TIMEOUT-PROVIDE_BUFFERS-REMOVE_BUFFERS-READ_MULTISHOT-WAITID-RECV_ZC-选型与判据.md     # 【选型+判据】io_uring 剩余 6 个 opcode：LINK_TIMEOUT(15)/PROVIDE_BUFFERS(31)/REMOVE_BUFFERS(32)/READ_MULTISHOT(49)/WAITID(50)/RECV_ZC(58)（八档全编入）按 WSL 6.18 实测补齐（LINK_TIMEOUT：addr@16 timespec、len=1、rw_flags 掩码 0x6D、off==0、fd 忽略、链挂起 head 到期先 LT -62 后 head -125；PROVIDE/REMOVE：每环 8 组×16 缓冲定长表 pbg[]、len==0 -EINVAL、nbufs/off 边界 -E2BIG/-EINVAL/-EOVERFLOW/-EFAULT、REMOVE 返回 min；RECV+BUFFER_SELECT(0x20) 不截断、flags F_BUFFER|(bid<<16)、PEEK 不 pop；READ_MULTISHOT 仅 PIPE_R/SOCKPAIR、每轮最多 8 次、F_MORE|F_BUFFER、空管挂起、耗尽 -ENOBUFS 清条目；WAITID FORK 档镜像 lx_waitid、options 掩码/P_ALL/P_PID/P_PIDFD/P_PGID -ECHILD、写 128B siginfo、退出钩子唤醒；RECV_ZC 无 zcrx 恒 -EINVAL、BUFFER_SELECT -EOPNOTSUPP；ASYNC_CANCEL 扫 poll→epw→timeout→fut→mshot→wid 不扫 linkto；probe 位数四档全 +6：42→48 / 46→52 / 53→59 / 57→63），边界 15 条、判据 15 条
├── Linux二进制100%兼容-T75-fanotify受限真实现-选型与判据.md     # 【选型+判据】fanotify 受限真实现：fanotify_init(300) 8 步判序建组 fd（FAN_FID/DIR_FID/NAME/TARGET_FID；ADMIN 0x21FC -EPERM、无 report 位 -EPERM、未知位 -EINVAL、MNT 组合 -EINVAL、event_f_flags 掩码 0x1C9C03、FAN_REPORT_MNT -ENOSYS）、fanotify_mark(301) 判序与每组件 4 槽 mark 表（flags 0x7FF、mask 0x48079FF、FLUSH、IGNORED_MASK/IGNORE 真忽略、EVICTABLE 已有 -EEXIST、MOUNT/FILESYSTEM -EPERM）、事件 metadata 24B + FID 28B / DFID_NAME / TARGET_FID / rename OLD+NEW DFID_NAME、同 info 同 pid 合并、8 槽队列与溢出合成、小缓冲读 -EINVAL 不消费、阻塞/非阻塞/poll/AIO、open/close/read/memfd 写/truncate/attr/mkdir/unlink/rename 钩子（八档全编入，静态 RAM ≈4.5KB），边界 15 条、判据 15 条
├── Linux二进制100%兼容-T76-userfaultfd受限真实现-选型与判据.md     # 【选型+判据】userfaultfd(282) 受限真实现（八档全编入）：userfaultfd flags 判序（未知位 -EINVAL、缺 UFFD_USER_MODE_ONLY -EPERM、池 2 槽 -ENFILE）、fd 行为（F_GETFL 仅 NONBLOCK、lseek 恒 0、write -EBADF、read count<32 -EINVAL、非阻塞 -EAGAIN、阻塞挂起重放、poll API 前 POLLERR/API 后 0）、UFFDIO_API（0xC018AA3F：api 0xAA、features 掩码 0x1FFFF、EVENT_FORK -EPERM、写回 features 0x1FFFF/ioctls 0x8000000000000003、二次 -EINVAL）、每 fd 4 槽注册表（MISSING/WP、MINOR -EINVAL、范围 ≤16 页、已映射堆窗口校验、ioctls 0x1c/0x5c）、UFFDIO_COPY/ZEROPAGE 真实内存搬运与清零（-EEXIST/-ENOENT/-EFAULT/-EINVAL、copy/zeropage 写 -errno）、UFFDIO_WRITEPROTECT 写保护位图、UNREGISTER/WAKE、CONTINUE 不可成功、MOVE/POISON -EOPNOTSUPP；无缺页上呼通路（无事件）、无共享映射等边界 15 条、判据 15 条
├── Linux二进制100%兼容-T77-ptrace控制面受限真实现-选型与判据.md     # 【选型+判据】ptrace(117) 控制面受限真实现（仅 FORK 档编入，其余七档保留 -ENOSYS）：TRACEME/ATTACH/SEIZE/INTERRUPT/CONT/SYSCALL/DETACH/KILL/SETOPTIONS 状态机，停点在下一次 syscall 入口或信号投递返回点生效，wait4 以 (sig<<8)|0x7f 上报停点（options 放宽 WUNTRACED/__WALL/__WCLONE）；SETOPTIONS 已知掩码 0x3000FF、未知位 -EINVAL、未实现位 -EOPNOTSUPP、TRACESYSGOOD 生效；未知请求 -EIO、未跟踪目标 -ESRCH、非法信号 -EIO；PEEK*/POKE*/GET|SETREGS/FPREGS/单步等无跨空间原语/硬件单步如实 -EOPNOTSUPP；restart 不可用回 -ENOSYS 不假停；边界 15 条、判据 15 条
├── Linux二进制100%兼容-T78-特权表态号判序对齐-选型与判据.md     # 【选型+判据】§3.2 剩余 -ENOSYS/-EPERM 表态号判序对齐：mount(40)/umount2(39)/chroot(51) 做成能力门之前的真实判序（字符串/数据拷贝 → 路径解析与存在性 → flags/目录/权限校验 → -EPERM，不造挂载/卸载/chroot 效果），其余 21 行表态号逐条按 WSL 6.18 实测与 Linux 6.12/7.3 源码复核保持原表态（pivot_root/acct/module/reboot 等首判即 EPERM；nfsservctl/arch_specific_syscall/pkey_* 为 sys_ni_syscall 同义 -ENOSYS；shm*/ptrace 为档位性缺失）；T30 旧 mount 断言订正；边界 15 条、判据 15 条
├── Linux二进制100%兼容-T79-覆盖率并集补全与结构不可达清单-选型与判据.md     # 【选型+判据】覆盖率并集 97.68%→97.967519%（20389/20812）：仅补宿主用例不改生产逻辑，13 档补全 59 行（含 SCM_RIGHTS 溢出），剩余 423 行结构性不可达逐条单列（函数/行号/代码/证据），八档/三门禁/覆盖率/全量复跑
├── Linux二进制100%兼容-T80-事件族语义欠账补全-epoll事件位-kcmp-epoll-TFD-inotify-ISDIR-选型与判据.md     # 【选型+判据】事件族语义欠账补全：epoll_ctl 事件位语义（EPOLLEXCLUSIVE 订正 0x10000000、EPOLLWAKEUP 0x20000000、OK_BITS/嵌套 epoll 拒绝、ADD/MOD 存 ERR|HUP、exclusive watch MOD 拒、DEL 忽略事件位）、kcmp KCMP_EPOLL_TFD(7) 真实现（12B slot、判序、ofd 身份 0/1）、inotify IN_ISDIR 补全（目录 self 事件带 ISDIR、rename 目录父事件带 ISDIR、MOVE_SELF/DELETE_SELF/IGNORED 不带）；边界 6 条、判据 8 条
├── Linux二进制100%兼容-T82-memfd可映射与封印交互-选型与判据.md     # 【选型+判据】memfd 可映射与封印交互（FILEMAP 档）：MAP_PRIVATE 快照、MAP_SHARED 与 read/write/ftruncate/fallocate/sendfile/splice 双向一致、msync/munmap 写回、共享映射时 F_SEAL_WRITE -EBUSY（F_SEAL_FUTURE_WRITE 不受限）、maprefs 生命周期；边界 10 条、判据 12 条
├── Linux二进制100%兼容-T83-io_uring读写接入非寻址对象-选型与判据.md     # 【选型+判据】io_uring READ/WRITE/READV/WRITEV 接入 pipe/socketpair(STREAM/DGRAM/SEQPACKET)/eventfd/timerfd/signalfd：字节流一次性读+散布、报文 PEEK+散布+整条消费、定长 8/128 字节散布、报文拼接/字节流逐段续写、SCM 同步、阻塞 LX_RET_RETRY 重放与向量写 skip 进度；READV_FIXED/WRITEV_FIXED 保持 T71 冻结；边界 10 条、判据 14 条
├── Linux二进制100%兼容-T84-命名AF_UNIX-socket-bind路径-listen-accept-connect-选型与判据.md     # 【选型+判据】命名 AF_UNIX socket（WSL 6.18 探针）：socket(AF_UNIX) STREAM/DGRAM/SEQPACKET/RAW 判序、bind 路径/抽象名/alen=2 自动抽象名与 EADDRINUSE、listen 未 bind -EINVAL/DGRAM·RAW -ENOTSUP、connect/accept4 连接转 SOCKPAIR 打通既有读写/SCM/poll/AIO/io_uring 语义、DGRAM 按名路由与来源地址、getsockname/getpeername 截断与真实长度回写、unlinkat 解绑、dup/close/容量语义；内存平坦命名空间不落盘不查 VFS（边界 11 条）、判据 14 条
├── Linux二进制100%兼容-T85-process_vm_readv-writev跨进程-选型与判据.md     # 【选型+判据】process_vm_readv/writev 跨进程（仅 FORK 档编入）：判序 flags→iov 数范围→任一方 0 早退返回 0→pid；目标任务存活/进程槽绑定/dumpable=-EINVAL/ESRCH/EPERM 逐条对齐 WSL 6.18 探针，跨空间在临界区内切目标地址空间 + copy_*_user_task 分块搬运并恢复原空间，非 FORK 档保持 pid!=self -ESRCH；宿主以每空间独立后备窗口模拟分页，边界 8 条、判据 9 条
├── Linux二进制100%兼容-T86-fork继承与AF_UNIX-VFS冲突及futex-WAKE_OP-选型与判据.md     # 【选型+判据】fork 继承对象类 fd（eventfd/timerfd/signalfd/epoll/memfd/pidfd/mq/uring/landlock/AF_UNIX）与 SOCKET/SOCKPAIR 按引用计数共享、最后一份关闭才回收（lx_sock_refs 跨全部进程槽扫描、退出收尸仅全局最后引用发 CLOSE）；命名 AF_UNIX bind 查 VFS 冲突（已存在 -EADDRINUSE、父目录缺失 -ENOENT、父路径非目录 -ENOTDIR）、connect 未命中查 VFS（存在 -ECONNREFUSED、不存在 -ENOENT）；futex WAKE_OP(5) 对 uaddr2 读改写（SET/ADD/OR/ANDN/XOR、OPARG_SHIFT）并按 cmp 结果双键唤醒；边界 7 条、判据 8 条
├── Linux二进制100%兼容-T87-AF_UNIX-named-socket-VFS节点与Shell可裁切-选型与判据.md     # 【选型+判据】AF_UNIX pathname bind 落 ark_vfs 命名 socket 节点（S_IFSOCK/open NXIO/unlink·umount 清理、ARK_VFS_MAX_SOCKS=8、可裁切）+ Linux ABI 接线与 63 字符路径上限；Shell 历史/历史搜索/Tab 补全/颜色四开关 Kconfig+`-D` 可裁切（主仓与独立 arkshell 仓）与 `history -c`；边界 8 条、判据 7 条
├── Linux二进制100%兼容-T88-§3.2剩余语义欠账收口-选型与判据.md     # 【选型+判据】T88 收口 §3.2 剩余语义欠账：F_SETOWN/GETOWN 与 F_SETOWN_EX/GETOWN_EX（存在性校验/PGRP/{type,0} 回显）、目录 lseek/lseek64 游标、wait4/waitid WCONTINUED/WSTOPPED/WEXITED 与 ptrace 停点上报、futex_waitv 无效键 -EFAULT、memfd_create MFD_NOEXEC_SEAL/MFD_EXEC、memfd_secret mmap MAP_FIXED（DEMAND）、process_mrelease 二次 -ESRCH、fanotify_init REPORT_MNT、shmat SHM_REMAP 受限实现与 SHM_EXEC -EACCES、seccomp RET_USER_NOTIF 无监听器 -ENOSYS、bpf PROG_TEST_RUN repeat；边界 9 条、判据 9 条
├── Linux二进制100%兼容-T89-§3.2剩余语义欠账收口II-选型与判据.md     # 【选型+判据】T89 收口 §3.2 剩余语义欠账 II：seccomp NEW_LISTENER/WAIT_KILLABLE 与 USER_NOTIF 监听器 fd 全链路（RECV/SEND/ID_VALID/SET_FLAGS/ADDFD）、SIGIO F_OWNER_PGRP 跨进程扇出、bpf PROG_TEST_RUN duration 真实计时、进程组/会话模型（setpgid/getpgid/getsid/setsid/kill/kill(-pgid)/waitid P_PGID/io_uring WAITID P_PGID/fork 继承）；边界 6 条、判据 7 条
├── Linux二进制100%兼容-T90-目录游标64位-socket凭证-SA_RESTART-ptrace子集-作业控制-选型与判据.md     # 【选型+判据】T90 收口 §3.2 剩余语义欠账 III：目录游标 64 位（lseek/lseek64 与 getdents64 不再截断）、SO_PASSPIDFD/SO_PEERPIDFD/SO_PEERSEC/SO_PEERGROUPS 套接字凭证、SA_RESTART 信号打断重启判定与睡眠类黑名单、ptrace 7 项子集（GETSIGMASK/SETSIGMASK/GETSIGINFO/SETSIGINFO/GETEVENTMSG/SECCOMP_GET_FILTER/SECCOMP_GET_METADATA）、作业控制（SIGSTOP/SIGCONT/SIGKILL 与 WUNTRACED/WCONTINUED/CLD_STOPPED/CLD_CONTINUED）；边界 7 条、判据 7 条
├── Linux二进制100%兼容-T91-§3.2剩余语义欠账收口IV-选型与判据.md     # 【选型+判据】T91 收口 §3.2 剩余语义欠账 IV：ptrace 内存/信号信息子集（PEEK/POKE TEXT·DATA 与 PEEKSIGINFO SHARED 队列，FORK 档，unsup 17→12）、perf 事件组（group_fd/PERF_FORMAT_GROUP 整组读，全档）、租约 unlink/rename 接 break（含 ARM 参数格入口，全档）、syslog(READ) 空环阻塞与 SIG 打断 -EINTR（全档）、inotify 显式 rm_watch 补 IN_IGNORED（全档）；边界 7 条、判据 8 条
├── Linux二进制100%兼容-T92-§3.2剩余语义欠账收口V-选型与判据.md     # 【选型+判据】T92 收口 §3.2 剩余语义欠账 V：perf 读格式补全（PERF_FORMAT_ID/LOST、单/组读布局、短读 -ENOSPC）与事件组启停/复位传播（全档）、作业控制停止信号 SIGTSTP/SIGTTIN/SIGTTOU 与 SIGCONT 清除未决停止位（FORK 档）、kill(-1) 广播（FORK 档）、socketpair 常用 SOL_SOCKET 选项读写/钳位/截断（全档）；边界 6 条、判据 7 条
├── Linux二进制100%兼容-T93-§3.2剩余语义欠账收口VI-选型与判据.md     # 【选型+判据】T93 收口 §3.2 剩余语义欠账 VI 并修复 imx6ul-linux 既有 FAIL：imx6ul-linux `exec 行数 0 != 1` 根因为 `ARKRTOS_USE_LOG=0` 时 console 无调度 pin（`arkrtos_log.c` 加 pin，不改判据）、socketpair SO_RCVLOWAT 低水位阻塞读与 SO_SNDTIMEO/SO_RCVTIMEO 超时（全档）、STREAM socketpair 容量随写入端 SO_SNDBUF 真实变化（全档）、io_uring WAITID 接作业停止/继续事件（FORK 档）、SO_LINGER close 不延迟实测收敛；边界 6 条、判据 9 条
├── Linux二进制100%兼容-T94-§3.2剩余语义欠账收口VII-选型与判据.md     # 【选型+判据】T94 收口 §3.2 剩余语义欠账 VII：未绑定/未连接/监听命名 AF_UNIX fd 完整 SOL_SOCKET 选项面（选项并存 OFD 使 dup/fork 共享、SO_ACCEPTCONN 随 listen 变化、connect 迁移到 socketpair 端点并同步 STREAM 容量、accept 不继承监听端选项）；AF_UNIX 本地路径非法 level 订正为 -EOPNOTSUPP（AF_INET 不动）；setsid 进程组长 -EPERM；边界 7 条、判据 9 条
├── Linux二进制100%兼容-T95-§3.2剩余语义欠账收口VIII-选型与判据.md     # 【选型+判据】T95 收口 §3.2 剩余语义欠账 VIII：未连接/监听命名 AF_UNIX fd 的 SO_PEERCRED/SO_PEERGROUPS/SO_PEERPIDFD 按未连接（{0,-1,-1} 与 -ENODATA）与监听 STREAM（listen_pid/长度 0/pidfd）两态实现（SO_PEERSEC 仍 -ENOPROTOOPT）；io_uring WAITID 在 FORK 档接 ptrace 停点 CLD_TRAPPED（WSTOPPED 命中、WNOWAIT 保留、与 waitid/wait4 共用 reported、不回收 s_child）；DGRAM/SEQPACKET SO_RCVLOWAT 不按低水位阻塞以测试对照固化；边界 7 条、判据 7 条
├── Linux二进制100%兼容-T96-§3.2剩余语义欠账收口IX-选型与判据.md     # 【选型+判据】T96 收口 §3.2 剩余语义欠账 IX：SO_PASSPIDFD 投递 SCM_PIDFD（发送时门控、顺序 cred→rights→pidfd、MSG_PEEK 每次新建 pidfd、MSG_CMSG_CLOEXEC、MSG_CTRUNC 截断不分配 fd）；SO_PEEK_OFF 窥视偏移与每次 peek 推进、非 PEEK 成功读按返回字节（STREAM）/出队报文长度（DGRAM/SEQPACKET）递减；边界 7 条、判据 7 条
├── Linux二进制100%兼容-T97-§3.2剩余语义欠账收口X-选型与判据.md     # 【选型+判据】T97 收口 §3.2 剩余语义欠账 X：AF_UNIX 本地层 SO_PEERSEC 默认标签（socketpair/已连接命名端点返回 "kernel" 7 字节含 NUL，未连接/已绑定/监听/accept 后监听端命名 fd 返回 "unlabeled" 10 字节，DGRAM 一律 -ENOPROTOOPT，cap 不足 -ERANGE 且写回需要长度，setsockopt optlen<4 EINVAL / optval 空或坏 EFAULT / 有效 ENOPROTOOPT）；ptrace PTRACE_GET_SYSCALL_INFO（ENTRY 含 nr/args[6]/arch 完整长度 80、其它停点 NONE 长度 24、恒返回完整长度并按 min(size, 完整长度) 复制、size==0 不碰缓冲，EXIT 不可达列边界）；边界 8 条、判据 8 条
├── Linux二进制100%兼容-T98-§3.2剩余语义欠账收口XI-选型与判据.md     # 【选型+判据】T98 收口 §3.2 剩余语义欠账 XI 并关闭 15 项剩余清单：AF_INET SO_PEERSEC（未连接/仅绑定/监听中 TCP 回 "unlabeled" 10 字节；已连接/已 accept TCP 与全部 UDP 回 -ENOPROTOOPT 且不改 lenp/缓冲；非阻塞连接进行中按未连接；setsockopt optlen<4 EINVAL / 空或坏指针 EFAULT / 有效值 ENOPROTOOPT）；ptrace PTRACE_SYSCALL 系统调用返回停点与 GET_SYSCALL_INFO EXIT（op=2、rval 符号扩展 64 位、is_error@32、完整长度 33、min(size,33) 复制、size==0 不碰缓冲、exit_group 无返回停）；其余 13 项结构性边界逐项给证据；边界 9 条、判据 4 条
├── Linux二进制100%兼容-T99-§3.2剩余语义欠账收口XII-选型与判据.md     # 【选型+判据】T99 收口 §3.2 剩余语义欠账 XII（T98 剩余 13 项再核）：seccomp 对 Ark 自有 SVC 入口生效（arkrtos_linux_abi_try 的 0xFFFFFFFF 分支读 ARKRTOS_SVC_NUM 过 lx_sec_guard，seccomp_data.nr=自有 SVC 号、args 由 ARKRTOS_SVC_ARG 读帧，ERRNO 写 -errno 返回 1、放行返回 0 交回 Ark 号表，STRICT 下自有 SVC 被 SIGSYS 杀，无过滤器零变化）；ptrace 非父 tracer 的 wait4/waitid 停点上报（s_pt[] 预扫描tracer==me/stopped/!reported 且存活的 tracee，wait4 status=(stop_sig<<8)|0x7f 不受 WNOHANG 限制、copy_to_user 失败 EFAULT 不改 reported，waitid WSTOPPED 报 CLD_TRAPPED/WNOWAIT 保留/非 WNOWAIT 置 reported，存活 tracee 补判使 wait4/waitid 不误 -ECHILD；非父退出事件与 io_uring WAITID 仍不报）；其余 11 项结构性边界逐项给冻结判据/WIP 证据；边界 8 条、判据 4 条
├── Linux二进制100%兼容-T100-§3.2剩余语义欠账收口XIII-选型与判据.md     # 【选型+判据】T100 承接 T99 §1.2 的 8 条边界再核，落地面 2 项可诚实落地的软件侧能力并关闭对应边界：ptrace 非父 tracer 的 tracee 退出事件经 wait4/waitid 上报（独立待报退出表 s_pt_exit[]，仅在 tracee status==INVALID 且 tracer 有效存活且非 fork 记账父时登记、不双报；wait4 按 exit_by_signal 编码 status、copy 失败 EFAULT 不消费、成功才清项、code_set==0 清项回 -EIO；waitid WEXITED 报 CLD_KILLED/CLD_EXITED、WNOWAIT 保留、非 WNOWAIT 消费）；io_uring WAITID 非父 tracee 停点/退出事件上报（probe 扫 s_pt 停点与 s_pt_exit 退出项、job_kind=3/4、存活 tracee 补判不误 -ECHILD、两个调用方新增 job_kind==4 清项分支）；其余结构性边界逐项给冻结判据/WIP 证据（wait4 pid<=0 简化语义、无 reparent-to-tracer、槽位代次失效）；边界 9 条、判据 4 条
├── Linux二进制100%兼容-T101-§3.2剩余语义欠账收口XIV-选型与判据.md     # 【选型+判据】T101 承接 T99/T100 §1.2 的剩余边界再核，落地唯一可诚实落地的软件侧项：seccomp_data.instruction_pointer 由硬编码 0 改为读 trap 帧真实用户 PC（arkrtos_port_svc_user_reg(p_svc_ctx, LX_UREG_ERA)，ILP32 高字零扩展为 0、LP64 高字取 >>32，端口返回 0 时如实填 0，Linux 号与 Ark 自有 SVC 两入口共用 lx_sec_guard）；其余边界逐项给冻结判据/WIP/结构性证据维持已声明边界（自有 SVC nr 口径、不惰性分配进程槽、wait4 pid<=0、tracee 存活判定、11 项结构性边界、T100 8 条设计边界）；边界 5 条、判据 3 条
├── Linux二进制100%兼容-T102-§3.2剩余语义欠账收口XV-选型与判据.md     # 【选型+判据】T102 承接 T101 §1.2 的剩余边界再核，落地唯一可诚实落地的软件侧项：ptrace PTRACE_GET_SYSCALL_INFO 的 instruction_pointer@8/stack_pointer@16 由恒 0 改为读 tracee trap 帧真实用户 PC/SP（arkrtos_port_svc_user_reg(LX_UREG_ERA/LX_UREG_SP)，ILP32 高字零扩展、LP64 取 >>32，端口返回 0 时如实填 0，ENTRY/EXIT/NONE 三种停点均填头部，回滚/清理清零旧值）；其余边界逐项给冻结判据/WIP/结构性证据维持已声明边界（wait4 pid<=0、s_lx_unsup 判序、shmat 依赖 LA64 用户 WIP、ptrace 11 项结构性边界、其它结构性边界）；边界 6 条、判据 3 条
├── Linux二进制100%兼容-T103-R类330行宿主补测-选型与判据.md     # 【选型+判据】T103 按用户指令把 §八 R 类 330 行（149 函数组，宿主可达但 13 档并集未命中的错误/次路径）补成宿主测试：只改 test_linux_abi_host.c 新增 t103_* 与 t_t103，不改生产代码/门禁/既有断言，按特性宏分档守卫；目标并集未覆盖 528→≤198（≥99.1877%）；边界 6 条、判据 5 条；§4 已回填（39 个 t103_* 测试 + 助手 t103_call6，五档 0 Warning/0 failed；13 档并集 **98.1211%**（23918/24376，未覆盖 458 行 = R 263 + Q/D/W 195，R 类 330 行命中 67/330、剩余 263 行证明见 §4.4；§2 的 ≤198 / ≥99.1877% 目标未达成，§2 数值未改、基线 97.60 不变、未 `--update`）；`coverage_gate` OK（83 模块，98.12%，基线 97.60）；全量 `ci_gate` 139 passed / 4 failed / 0 skipped（`api-doc` 既有预期；`warn-clean` 8 条告警已修后单独复跑 OK；`fdt` 单独复跑 OK；`smp-sym` 第二次单独复跑 OK 属既有间歇挂起））
├── Linux二进制100%兼容-T104-宿主不可构造终态收口-选型与判据.md     # 【选型+判据】T104 按用户指令把「宿主不可构造」作为终态、按现读数收口 T103 §2 目标：纯文档批，不改生产代码/测试/门禁/基线（97.60 不变、未 --update）；13 档并集终态 98.1211%（23918/24376，未覆盖 458 行 = R 263 + Q 141 + D 41 + W 13，R 330 命中 67），三模块终态 arkrtos_elf 97.91%（12 行）/ arkrtos_smp_sched 98.72%（5 行）/ arkrtos_vfs_lfs 99.02%（2 行）；T103 §2 历史判据原样保留、T104 §2 明确收口，欠账盘点 §八 标「终态：宿主不可构造」，后续持续判据「新增生产可执行行 0 行未覆盖」；反假绿 4 条、判据 5 条
├── Linux二进制100%兼容-T105-LSX向量上下文与发行版静态二进制-选型与判据.md     # 【选型+判据】T105 按用户指令把 1477bdb 已实现的 LSX 向量寄存器上下文（帧 528->1040、EUEN.SXE、不置 ASXE）在 qemu_loongarch64 板级默认启用（Kconfig ARKRTOS_USE_LSX + defconfig =y + genboard guard 头，`-DARKRTOS_USE_LSX=0` 仍可无告警压回、arkrtos_config.h 裸默认 0 与 FPU 依赖 #error 保留）；lsx_gate 判据改为「默认开 / 关档双向对照」7 项（新增 board-enable、D 默认档须有 [lsx] pre×2+PASS+[fcsr] PASS、E 关档须 0 条 [lsx]、F 解析器自检同步），信号夹具默认带 -mlsx 验 vr0；用 Debian 官方 loong64 busybox-static 1.38.0-3+b2 解包件签名上传实跑出 echo / 无参用法 / cat 只读文件输出与退出码 0、app fault 0 条、lxstat efault=0，关 LSX 对照仍落 0x120005958 显式故障；边界 9 条、判据 7 条
├── Linux二进制100%兼容-T106-用户态文件系统写能力-选型与判据.md     # 【选型+判据】T106 按用户指令把 Linux 系统调用 ABI 的用户态文件系统从只读做到可写：新增无状态 `ark_vfs_write_at` / `arkrtos_vfs_write_at` 门面与 littlefs 桥 `write_at` 回调（走既有 `arkrtos_fs_write_at`，不截断、随机偏移写）和 `arkrtos_vfs_app_writable`；Linux ABI 侧开放 `O_WRONLY`/`O_RDWR`/`O_CREAT`/`O_TRUNC`/`O_APPEND`/`O_EXCL` 写打开、`write`/`writev`/`pwrite64`/`pwritev`/`pwritev2`、`SEEK_END` 实时长度、`access(W_OK)`、`fallocate`，只读挂载仍 `EROFS`、只读 fd 仍 `EBADF`；五档宿主测试 0 Warning/0 failed，QEMU 上用同一份 Debian 官方 loong64 busybox-static 实跑出 mkdir/touch/echo 重定向/cat/ls -l/追加/cp/mv/rm/rmdir 等写 applet 输出与退出码 0、app fault 0 条；边界 10 条、判据 7 条
├── Linux二进制100%兼容-T107-LASX向量上下文与lxstat-enosys修复-选型与判据.md     # 【选型+判据】T107 按用户指令修复 LASX（$xr0..$xr31）不保存与 lxstat enosys=1：LASX 向量上下文入帧（帧长 LSX 档 1040→2080、槽区 1040..2079 32×32 字节、xvst/xvld 32 字节对齐算式、EUEN.ASXE 置位、新开关 ARKRTOS_USE_LASX 裸默认 0 且依赖 LSX、qemu_loongarch64 板级 defconfig =y + genboard guard、任务栈 512→1024 字），lsx_gate 扩成 LSX+LASX 双向 + 三档构建（默认 / LSX=0 / LASX=0）8 项与解析器自检，QEMU 默认档出 [lasx] pre×2 与跨切换 PASS；lxstat enosys=1 根因为号 99 set_robust_list 在 futex 关档时落 default（旧失败环写死 0xFFFFFFFF 抹掉号），set/get_robust_list 移出 FUTEX 档无条件编译、退出/reset 清槽、失败环改记真实号，QEMU busybox 复跑 enosys=0；边界 10 条、判据 8 条
├── Linux二进制100%兼容-T108-posix-rw-INE与smp-sym门禁pid写死修复-选型与判据.md     # 【选型+判据】T108 按用户指令「先不管那 6 项 WIP 门禁，继续开新批：把 posix-rw、smp-sym 那类 INE 停机查清到底是 WIP 没做完还是真有回归」：干净 HEAD worktree 逐提交 + 开关对照定因——posix-rw 的 ecode=13 INE 是 T107 板级默认开 ARKRTOS_USE_LASX 后陷阱帧 2080 字节 > POSIX 线程栈 512 字（2048 字节）的真实回归（T107 §1.2 漏了 POSIX 线程栈），修 `example/qemu_loongarch64/Makefile` 的 ARKRTOS_POSIX_STACK_WORDS 与 `posix_rw.c` 的 RWDEMO_STACK_BYTES 到 1024 字；smp-sym 是门禁把 `[xc] cross-core exit_group reaped -> 16 ok` 的子任务号写死（T105/T107 演示任务注册使号 16→18→20），夹具自身 check(got==want) 已过，改 `tools/smp_sym_gate.py` 用正则接受正整数子任务号 + 停机词前缀 + 解析器自检加 2 个坏样本（blob 法不带用户 WIP）；不改内核默认 POSIX 栈/覆盖率/全量门禁；边界 9 条、判据 6 条
├── Linux二进制100%兼容-T109-arkvm-crypto-net-virtio-icount-stack四项门禁根因归因与修复-选型与判据.md     # 【选型+判据】T109 按用户指令「继续开新批：把那 4 项失败门禁（arkvm/crypto/net-virtio/icount-stack）的根因查清，看到底是 WIP 没做完还是真有回归」：干净 T104 worktree 四项全绿、干净 HEAD worktree 四项全红、HEAD + `-DARKRTOS_USE_LASX=0` 对照 arkvm/icount-stack/net-virtio 复绿 → 四项全是 T107（`a57a6a6`）板级默认开 ARKRTOS_USE_LASX 后陷阱帧 1040→2080 字节的已提交栈预算回归（不是 WIP），漏了三处：VM 宿主任务 ARKRTOS_ARKVM_STACK_BYTES 3072 B（task 16，arkvm 与 crypto 同因 `[STK] task 16` → `[VM] all 1 instances busy`）、socket 服务任务 ARKRTOS_NET_TASK_STACK_WORDS 1024 字（task 17 arkrtos_net_task `[STK]` → icount-stack 缺 `[fork] PASS`）、net_demo 的 NET_DEMO_STACK 512u（task 16 `[STK]` → net-virtio 三判据挂）；修法按翻倍口径 3072→6144 / 1024→2048 字 / 512→1024 字，经 Kconfig default + config/arkrtos_defconfig + genconfig.py 重生成 autoconf + 两处 fallback 宏 + net_demo.c（7 文件，均非用户 WIP）；干净 worktree 预演四项全绿；不改 T107 板级默认 LASX、不改门禁脚本与源码 pin、不改覆盖率/不跑全量门禁；边界 10 条、判据 6 条
├── Linux二进制100%兼容-T110-smp-sym间歇挂起根因归因-QEMU主循环timer投递饥饿-选型与判据.md     # 【选型+判据】T110 按用户指令「继续开新批：把 smp-sym 那个既有间歇挂死点查清，看到底是哪一步停住的」：在干净 worktree（detached d7c6c7c）的 symtk 档镜像上加活体仪表（内核侧每 500 tick 打一次 timer-handler 墙钟计时 `[T110T]`，宿主侧每 2.5 s 采样串口行数/`[A] round` 速率/全机 CPU%，并拉起 14 个 host spinner 占满宿主 CPU 做对照）把既有间歇挂起定性为「不是 guest 停住，是宿主侧 CPU 饱和把 QEMU 主循环的 timer 投递饿住」：稳态 tick 660–715/s（名义 2000/s，Windows 下主循环 `g_poll` 毫秒级超时）；宿主 CPU 饱和时 `[A]` round 间隔 16.74 s/1000 tick（≈60 tick/s）、`[T110T] rd_dt500=1571769470`（15.72 s/500 tick ≈ 32 tick/s）、17 s 串口只增 4 行、同窗 handler 合计 hsum500=2219500（≈22.2 ms，均 ≈44 µs，0.14%）→ 时间不在 handler 里；撤负载 2.03 s 内恢复 1.45 s/1000 tick（`rd_dt500=71376250` ≈ 700 tick/s）；慢 tick 下两条历史 FAIL 1:1 复现（`[rseq] tick preemption aborted the critical section = 0 FAIL`、`[sig] lsx vr0 restored after sigreturn = 0 FAIL`），快 tick 的 probe14 两条都 PASS；历史 e/f/g/h 日志逐次汇总（含 h_0 的 `[rseq] PASS + [sig] FAIL` 组合、e_2 58 s/1000 tick、f_3 夹具 3000 ms 超时未报）；纯调查+文档归因批，不改生产代码/门禁/QEMU/宿主，不改用户 WIP 的 tools/smp_sym_gate.py，不声称修掉，vr0 慢 tick 精确机制与 h_0 组合列未决；边界 10 条、判据 7 条
├── Linux二进制100%兼容-T111-smp-sym门禁超时判据-墙钟改客端tick预算-选型与判据.md     # 【选型+判据】T111 按用户指令「开一批，把 smp-sym 门禁的超时判据从墙钟改成按 tick 计数，别再让慢 tick 下假红；判据文档先冻结再改」：`tools/smp_sym_gate.py` 等串口的完成超时从墙钟死线（`--seconds` 120/220 s）改为客端 tick 预算（`--ticks` 默认 60000 ≈ 历史 PASS 完成 tick 13531–18790 的 3.2×）＋零推进看门狗（`--stall-seconds` 90，只判墙钟内 tick 零推进）；新增 `TICK_A_RE`/`serial_tick`/`wait_serial`/`wait_self_check()`（慢 tick 预算内完成 / tick 预算耗尽 / 零推进看门狗 / tick 解析 4 组纯宿主自检）；blob 法提交保留用户 1 行 WIP；不声称消除夹具断言层慢 tick FAIL（T110 未决）；边界 10 条、判据 7 条
├── Linux二进制100%兼容-T112-信号帧向量FPU恢复FAIL最小复现与定性-选型与判据.md     # 【选型+判据】T112 承接 T110 §1.2 第 4 条未决项与 T111 §4.2 快 tick 实测（`[sig] fpu reg restored after sigreturn = 0 FAIL` / 慢 tick 的 `lsx vr0 restored`），按用户指令「专做 T110 留下的 `[sig] fpu/lsx reg restored` 最小复现与定性」：在干净 HEAD 源码副本 + 独立构建目录先重建 `-mlsx` 新夹具（把「T105 前旧非 LSX 夹具残留（Makefile 夹具规则缺 flag 依赖）」与「内核恢复路径真错」分开，文案 `fpu reg` vs `lsx vr0` 归因），再按「快 tick 4 次 + 慢 tick（14 host spinner，T110 手法）4 次、必要时慢 tick 补到 8 次」抓 `restored=0` 现场，用未提交的调试夹具打印读回值四分类（B 保留 / 全 0 / 部分损坏 / 未复现），并登记 Makefile 夹具依赖副作用（只登记不实现）；纯调查 + 文档批，不改生产代码/夹具/Makefile/门禁/QEMU/宿主，不声称修掉；边界 9 条、判据 6 条
├── Linux二进制100%兼容-T113-信号帧LASX槽位相位归一化修复-选型与判据.md     # 【选型+判据】T113 承接 T112 §4.3 的定性（LASX 槽位 32 字节相位在信号帧跨帧拷贝中翻转：保存帧基址 mod 32 = 0 → 槽偏移 1056，`rt_sigreturn` 恢复帧基址 mod 32 = 16 → `LA_FP_RESTORE` 取偏移 1040 读到空隙全 0，`xvld $xr0` 清零 `$vr0`）：在 LA64 port 层 `arkrtos_port_svc_frame_export`/`arkrtos_port_svc_frame_import` 做 LASX 槽位相位归一化（快照规范位字 132..259 = 字节 1056..2079，字 130..131 恒 0；导出按源帧基址相位取块，导入按目标帧基址相位写回并把非槽位清 0），不改 `LA_FP_SAVE/RESTORE`、`frame_reserve`、帧长/`LA_FR_WORDS`、夹具与 Makefile，`on_user=0/1` 两条路径同时覆盖；干净副本独立 `BUILD` 重建 symtk 档：fast tick 6 次 + slow tick 2 次全部 `[sig] lsx vr0 restored after sigreturn = 1 ok`，`tools/lsx_gate.py` 通过，改动文件 0 Warning；非 LASX 档保持线性拷贝；信号路径外的整帧拷贝点（fork/clone/upcall）不验不改；不声称真机；不跑全量 `ci_gate`/13 档并集
├── Linux二进制100%兼容-T114-线程初始帧LASX槽位相位归一化修复-选型与判据.md     # 【选型+判据】T114 按用户指令把 `arkrtos_port_paging_thread_frame`（CLONE_THREAD 初始帧落地）整帧拷贝的 LASX 槽位相位归一化补上：父 trap 帧基址与 `va = child_sp - LA_FR_SIZE` 都 16 字节对齐但 `child_sp` 只要求 16 对齐、`LA_FR_SIZE` 2080 是 32 的倍数 → 两者 mod 32 可相差 16，`LA_FP_RESTORE` 按帧基址相位选槽（字 130/1040 或字 132/1056），线性拷贝会让子线程 `$xr0..$xr31` 整块错位；`ARKRTOS_USE_LASX == 1` 时按目标帧 `va` 相位搭 `s_thr_frame`（前缀字 0..129 线性、字 130..259 先清 0、`src[slot_src..slot_src+127]` 搬到 `s_thr_frame[slot_dst..slot_dst+127]`，`slot = la_lasx_slot_word(...)`，并加该静态函数前向声明），A0/SP/TP 覆写照旧，非 LASX 档原线性循环；不改 `LA_FP_SAVE/RESTORE`、`export/import`、`clone_frame`、`ushell_start*`、`stack_init`、帧长/`LA_FR_WORDS`、夹具与 Makefile；干净副本独立 `BUILD` 重建 symtk 档 + 临时夹具（不提交，`-mlasx` `$xr0` 继承测试，`child_sp` 两种 mod 32 相位）：fast tick 6 次中到达者 4 条新读数全 `-> 1 ok`，控制组（原版 port）`inherited` 至少 1 条 FAIL；`tools/fork_gate.py`、`tools/lsx_gate.py` 通过；改动文件 0 Warning；只验 L2 QEMU、不声称真机；不跑全量 `ci_gate`/13 档并集
├── Linux二进制100%兼容-T115-夹具配置戳依赖-rseq注销与wait4负pid-选型与判据.md     # 【选型+判据】T115 按用户指令开小批一，三件事合一批：(A) `example/qemu_loongarch64/Makefile` 的 `$(LXSIG_ELF)` 规则补 `$(CFG_STAMP)` 依赖（`LXSIG_EXTRA` 随 `EXTRA_CFLAGS` 的 `ARKRTOS_USE_LSX=0` 变，换档后旧夹具 ELF 被原样复用，T112 起连续登记未修），同批复核发现 `$(LXRSEQ_ELF)` 同型缺口（`LXRSEQ_DEFS` 随 `ARK_THREAD_ON` 变）一并补；不改 `CFG_STAMP` 算法与编译命令行；(B) `lx_rseq()` 放行 `RSEQ_FLAG_UNREGISTER`（`flags == 1`）：`flags == 1 && area == 0` 走既有注销分支（清登记返 0、幂等），`flags == 1 && area != 0` 仍 `-EINVAL`（保持夹具 625 行与宿主 10201 行冻结断言，偏差写进已知限制与系统调用 ABI 文档），其余 flags 位仍 `-EINVAL`；(C) `lx_wait4()` 补 `pid < -1` 按 `pgid = -pid` 匹配（无符号减法、`INT32_MIN` 安全）：`s_child[]` 循环与 `lx_pt_tracee_stop/exit/alive` 三处调用都传 `(match_pgid, want_pgid)`，与 `lx_waitid` 的 P_PGID 同口径；`pid == -1`/`0`/`> 0` 行为不变（`pid == 0` 保持 any，不改 Linux 同进程组语义，登记为边界，保 T99 W3 冻结用例）；不改 QEMU 夹具与门禁脚本；判据：Makefile 两档 `EXTRA_CFLAGS` 切换后目标 ELF `sha256` 必须变（HEAD 原版对照不变）、新增宿主 `t115_*` 断言（rseq 注销面 + wait4 负 pid 的 s_child 与 tracee 停/活/退三路径）在 `linuxabi`/`linuxabifork` 档 0 failed、0 Warning；边界 7 条、判据 6 条
├── Linux二进制100%兼容-T116-rseq注册注销契约与wait4同进程组-选型与判据.md     # 【选型+判据】T116 按用户指令「继续，看下现在还剩下哪些欠账，决定开 T116」，把 T115 §1.2 第 2、3 条偏差契约收回成 Linux 真语义：(A) `lx_rseq()` 对齐 Linux 6.6——每槽多记 `len`/`sig`，`RSEQ_FLAG_UNREGISTER` 要求已注册且指针/长度/签名全匹配（签名不符 `-EPERM`），成功时写回 `cpu_id_start=0`、`cpu_id=0xFFFFFFFF`、`node_id=0`、`mm_cid=0`（写失败 `-EFAULT` 不清登记）后清登记，已注册再注册 `-EBUSY`/`-EINVAL`/`-EPERM`，`rseq(NULL,32,0,0)` 未注册回 0、已注册 `-EINVAL`；(B) `lx_wait4(pid==0)` 按调用者生效 pgid 匹配；(C) `lx_proc_fork_child` 父无槽时也让子继承父 pid 作生效 pgid/sid；夹具 `linux_rseq.c` 624–628 行两条 check 同步但条数不变（16/20 pin 不动），T99/T100 非父 tracer 的 `wait4(0)` 改为 `wait4(-1)`（期望值不变），新增 `t116_*` 断言；判据：`linuxabi`/`linuxabifork` 0 failed、0 Warning，夹具交叉编译 0 Warning；边界 9 条、判据 6 条
├── Linux二进制100%兼容-T117-13档并集覆盖率收口-选型与判据.md     # 【选型+判据】T117 按用户指令「还有好多没支持全有的连 10% 都没有……全部拉到 98.6% 以上再和我说」：只改宿主测试 `kernelsrc/tests/test_linux_abi_host.c`（新增 T117 段 `t117_pin`/`t117_ofd_pool`/`t117_exit_hook`/`t117_waitid`/`t117_misc`/`t117_more`/`t117_more2` 与 `t_t117` 注册，0 生产代码改动、不改门禁脚本/基线/档位），沿真实调用路径补测 OFD 池满与 pipe2/socketpair 第二端回滚、父无进程槽退出钩子、waitid 未知 options 与活子跳过、wait4 经 `s_child` 上报被跟踪子停点、ptrace TRACEME 代次 / SECCOMP_GET_FILTER、BPF ARRAY EXIST、setsockopt 未知选项、sigaltstack 未铺栈等；13 档并集实测 24246/24643 = 98.3890%、未覆盖 397 行（起跑口径 24185/24643、未覆盖 458 行，新覆盖 61 行），**未达成 ≥98.6%（≤345 行），差 52 行**；剩余 397 行逐簇核实为冻结口径下结构性不可达（`lx_msq_wait2` 11、timeval 19、tspec W64 6、THREAD 段 4、memfd/file mmap 11、aio 写分支 12、sp_read/write 尾段 14、槽位失效守卫 ~189 等，206 个函数），是否放宽口径由用户拍板；与 T104「458 行终态」关系如实登记（T104 的不可构造判定被本批推翻 61 行，T104 §2 原文不改）；判据：13 档 0 failed、0 Warning；边界 9 条、判据 6 条
├── Linux二进制100%兼容-T118-ARM-EABI号表补齐与ARM档通用用例接入-选型与判据.md     # 【选型+判据】T118 按用户质问「你看只有 10% 以下的还有很多」：13 档里 <10% 的只有 `linuxabiarm` 9.88% 与 `linuxabiarmfilemap` 9.80%，根因是真实的 ARM EABI 缺口（实现 `s_arm_nr[]` 只映射 337 个已实现号里的 146 个、另有 3 组错号，宿主测试在 ARM 档只跑 `t_arm_nr` 124 checks、通用用例被 `#if ARM_EABI != 1` 整体挡掉）；本批 A 按本地 `asm-arm/unistd-common.h`（392 条）与 424+ 统一号段补齐号表（+182 条，修 `preadv2`/`pwritev2` 387/388→392/393、`setfsuid`/`setfsgid` 216/217→215/216、`sethostname`/`setdomainname` 183/184→74/121），B 在宿主测试给 ARM 档接 canon→ARM hw 翻译层（测试侧独立副本）、`t_arm_nr` 改用不翻译的 `raw_call`、去掉 ARM 守卫把通用用例组接入 ARM 档并按 ARM EABI 布局适配（stat64 96 字节 / sigaction 20 字节掩码在前 / rlimit 两格 4 字节 / sysinfo 64 字节 / seccomp `AUDIT_ARCH` 0x40000028 / `mmap2` 页号）；判据：两 ARM 档单档 ≥90%、13 档并集 ≥98.6%、13 档 0 failed、0 Warning；边界 8 条、判据 8 条
├── Linux二进制100%兼容-T119-发行版动态coreutils与exec环境变量-选型与判据.md     # 【选型+判据】T119 按用户指令「继续拉兼容，我要各种 linux 著名软件都能在 arkrtos 上跑」：把真实发行版动态二进制（Debian 官方 loong64 包，glibc 2.43 `ld.so` + `libc.so.6`）跑起来；第一批选只依赖 `libc.so.6` 的 coreutils 9.12 动态程序 `cat`/`sort`/`seq`（`ls` 另需 libselinux/libcap、`lua5.4`/`sqlite3` 需 readline/libm/libz，卷容量装不下，留待下一批）；前置能力是 `exec` 传环境变量（`LD_LIBRARY_PATH`）：Debian 官方包无 RPATH/RUNPATH，VFS 根 ramfs 单文件 512 B 放不下 libc，唯一卷挂 `/mnt/ram` 且不能二次挂载，所以 `ld.so` 只能靠 `LD_LIBRARY_PATH` 找到 libc；新增 `arkrtos_elf_exec_space_env(path, argc, argv, envn, envp, p_space)`（原 `arkrtos_elf_exec_space` 转调 `envn=0`，既有行为不变），shell `exec` 按 env(1) 写法解析前缀赋值 `KEY=VALUE ... <path> [args...]`。判据：正向 `exec LD_LIBRARY_PATH=/mnt/ram /mnt/ram/cat /mnt/ram/hello.txt` 输出 `ark la64 vfs ok` / 退出码 0 / `lxstat enosys=0`，3 程序（cat/sort/seq）正向读数 + `enosys=0 efault=0 overflow=0 handled≥10`；反向：不给 `LD_LIBRARY_PATH` 须 ld.so 报找不到 libc.so.6 + exit 127，去掉 libc.so.6 须 exit 127（反假绿）；局部回归 0 failed + 0 Warning；边界 9 条、判据 7 条
├── Linux二进制100%兼容-T120-wait4阻塞重放a0被返回值覆盖修复-选型与判据.md     # 【选型+判据】T120 按用户指令「1234 全做掉」第 4 项：收尾工作区留着的 SMP 对称调度 R5.7（15 个 ` M` 文件，设计裁定已写入 `docs/SMP对称调度与TLB-shootdown-设计裁定.md` R5.7 节；port.c 工作树曾含 T114 假回退已按 HEAD+两个 R5.7 hunk 重建，欠账盘点旧数据回退已恢复 HEAD）；验证中查出 HEAD 既有真缺陷：`lx_wait4`/`lx_waitid` 阻塞重放路径 `return 0`，`lx_finish` 把 0 写进 trap 帧 `a0`（第一参数 pid），重放读成 `pid == 0` 而 T115/T116 给 pid==0 赋予按生效进程组匹配语义 → 阻塞 wait4/waitid 恒回 `-ECHILD`（symtk `[fork]` 18~22 条 FAIL，HEAD 干净副本对照同样复现，非 WIP 引入）；修法：两处改 `return LX_RET_RETRY`（不写 a0、不投信号），宿主测试 7 处旧断言 `ck_ret(0)` 改 `ck_pending`（条数不变）。判据：`tools/smp_sym_gate.py` 两 profile `SMP-SYM-GATE OK` + `[fork] PASS` + `[lxkill] victims=1 waited=1 skipped=0` + 0 FAIL/FATAL；HEAD 干净基线须复现旧 FAIL 签名（反假绿）；宿主 22 档 0 failed（含 `linuxabifork` 17201 checks）、`WARN-GATE OK`（322 TU）；边界 7 条（含约 8 处其他 restart 后 `return 0` 未修）、判据 6 条
├── 真实Linux动态链接-范围与分期.md         # 【设计说明+分期】真发行版/musl 动态：2026-12-06 打开边界、路线是内核装真 ld.so、P1 装载 / P2 syscall 面 / P3 glibc hello / P4 musl，含判据与假绿防护
├── 跨架构机制矩阵.md                        # 【矩阵+证据】遗言 / 无缝衔接 / 实时性 × M3/M7、M4、RV32、LA64、LA32：每格标读数 / 编译面 / 编译期拒绝；非 ARM swap 的帧改写（RV32 mepc / LA64 ERA）已有 QEMU 读数，LA32 / RV64GC 仍 #error；含 cyccnt 不可用
├── 跨架构机制矩阵.en.md                     # 【English】跨架构矩阵页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 验证载体分级.md                          # 【口径+台账】L0/L1/L2/L3 四档、tools/evidence_levels.tsv 唯一来源、QEMU 升不成 L3 的三条实证、升级到真机的最小动作、门禁 evidence-levels
├── 验证载体分级.en.md                       # 【English】验证载体分级页的浓缩英文版（中文页 normative；不新增主张与读数）
├── MMU平台可下载模块-VxWorks式.md          # 【实机记录+设计说明】VxWorks 式可重定位模块：ET_REL 现场链接、导出表白名单、SOP 重定位、ld/lkup/modules/unld、PLV0 取舍、与 ELF 的 2x2 并存、QEMU 实测读数、三个真 bug
├── MMU平台可下载模块-VxWorks式.en.md        # 【English】MMU平台可下载模块-VxWorks式页的浓缩英文版（中文页 normative；不新增主张与读数）
├── VFS路径命名空间.md                       # 【设计说明】VFS 挂载点、路径解析、根目录约定、/dev 与 /mnt
├── VFS路径命名空间.en.md                    # 【English】VFS 页的浓缩英文版（中文页 normative；不新增主张与读数）
├── lwIP协议栈接入.md                        # 【设计说明】lwIP 2.1.3 端口层、回环网卡、socket 底座、未接真实以太网的边界
├── lwIP协议栈接入.en.md                     # 【English】浓缩英文版：为什么先做回环（板级无 PHY 物证）、目录与 192 文件未改动、33+2 个 .c 与开关只来自 Kconfig、端口层三条口径（超时换算 / 失败不装成功 / 只用 _internal）、多线程回环不需 netif_poll_all 的纠错、内核区 128K 到 256K 与池 768 到 640 KB 连带重装、已验证与未验证分档、2 槽 2 KB 栈与五个内存参数；中文页 normative
├── 小程序设计.md                           # 【设计说明】文件系统里的第三种用户态应用：两块(代码/ RAM)内存模型、装载六步、体积上限、多实例/跨复位崩溃禁用/开机自启清单、与 ELF 的对照
├── 小程序设计.en.md                         # 【English】小程序页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 崩溃恢复与镜像版本把关.md                 # 【设计说明】B 项崩溃终局与跨复位计数、C 项版本三态判定；明确不做签名与回滚
├── 崩溃恢复与镜像版本把关.en.md             # 【English】崩溃恢复页的浓缩英文版（中文页 normative；不新增主张与读数）
├── App崩溃硬件安全与遗言机制.md              # 【设计说明】App 崩溃后的硬件安全态（遗言）机制：通道 A/B、两阶段中和、计划内交接、`hwsafe`
├── App崩溃硬件安全与遗言机制.en.md          # 【English】App崩溃硬件安全与遗言机制页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 无缝升级例程.md                          # 【例程说明】SEAMLESS_V1/V2 两个小程序交接控制权、两个记录文件与三条硬规则、实测数据
├── 无缝升级例程.en.md                       # 【English】浓缩英文版：为什么是小程序加外部 NOR、两个记录文件字段表、交接时序、装载分块让出与交接空洞实测、两处上板修掉的缺陷、未做项；中文页 normative

├── 无缝升级-双缓冲热切换.md                  # 【设计说明】A/B 双缓冲热切换：异常栈帧改写四步、arm/take、三条拒绝边界、数据段不重置、默认关与 +48 B
├── 无缝升级-双缓冲热切换.en.md              # 【English】无缝升级-双缓冲热切换页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 单元测试框架.md                          # 【设计说明】板端 utest：用例自动注册、断言宏、`utest` 命令、宿主自测门禁与用例清单
├── 单元测试框架.en.md                       # 【English】单元测试框架页的浓缩英文版（中文页 normative；不新增主张与读数）
├── arkc板上直跑-M3b-QSPI持久化.md       # 【实机记录】QSPI NOR 持久化：引脚/AF 取证、位敲数据面取舍、noent 内核缺陷、全链路实录、速度账与欠账
├── arkc板上直跑-M3b-QSPI持久化.en.md        # 【English】arkc板上直跑-M3b-QSPI持久化页的浓缩英文版（中文页 normative；不新增主张与读数）
├── arkc板上直跑-M4-hello演示.md      # 【实机记录】标准 C 的 printf/main 小程序：SDK 与工程分目录放 NOR、`make` + `mini run`、printf 取参桩、七条硬限制、回归与宿主门禁
├── arkc板上直跑-M4-hello演示.en.md          # 【English】arkc板上直跑-M4-hello演示页的浓缩英文版（中文页 normative；不新增主张与读数）
├── arkvim编辑器显示约定.md            # 【约定】屏幕布局、五条显示约定与判据、已知限制、host 门禁与板上取证、vendored 同步流程
├── arkvim编辑器显示约定.en.md               # 【English】arkvim 编辑器显示约定的浓缩英文版（中文页 normative；不新增主张与读数）
├── stm32h743-external-memory.md             # 【实机记录】H743 外置 SDRAM/FMC：FMCEN 总闸门、32 MB 读写验证、编译器池与 ramfs 落 SDRAM
├── stm32h743-external-memory.en.md          # 【English】stm32h743-external-memory页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 功能开关.md                              # 【设计说明】三层开关、逐项"关掉后"语义、依赖约束、真能关的验证方法
├── 功能开关.en.md                           # 【English】功能开关页的浓缩英文版（中文页 normative；不新增主张与读数）
├── C++支持.md                               # 【设计说明+证据】三类边界、运行期符号表与失败语义、静态 arena 堆、各 port 构造器契约、asm 标签与 armcc/IAR 限制、明确取舍、QEMU 十行读数、宿主 89/18 checks、cpp_gate 八条判据
├── C++支持.en.md                            # 【English】浓缩英文版：同上，中文页 normative；不新增主张与读数
├── 流缓冲与消息缓冲.md                      # 【用法+证据】sbuf/mbuf 两种语义、返回码、配置与 H743/F427 开档体积
├── 流缓冲与消息缓冲.en.md                   # 【English】浓缩英文版：两种语义不可混用、返回码为何避开 -4、环形区与先挂表后睡、宿主 15 组 169 条断言与 F427/H743 体积账、上板三个用例与真 ISR 探针、SVC 0x1F 33 条；中文页 normative
├── 固定块内存池.md                          # 【用法+证据】固定块池、SVC 0x20、拒绝口径与默认档链接实测
├── 固定块内存池.en.md                       # 【English】浓缩英文版：为何不用堆、调用者提供存储区、接口与 SVC 0x20 子命令、拒绝口径、宿主 47 条与板端 9/9 与 MPOOL_DEMO 33 条证据；中文页 normative

├── 低功耗与tickless.md                      # 【设计说明+证据】睡眠长度怎么算、相位结算防丢拍、补齐走节拍体、边界与验收口径
├── 低功耗与tickless.en.md                   # 【English】浓缩英文版：睡眠长度怎么算、相位结算防丢拍、补齐走节拍体、F427 板端四个读数与体积账、功耗未测；中文页 normative

├── 实时性与最坏延迟.md                      # 【设计说明+证据】DWT 周期计数器、tick.isr/wake.lo/wake.hi/crit.max 四项口径、上板读数、三条边界、TRCENA 坑
├── 实时性与最坏延迟.en.md                    # 【English】实时性页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 安全基线自检.md                          # 【设计说明+证据】`sec` 12 项只读自检：四档结论、逐条判据、F427 逐字读数、开关与体积
├── 安全基线自检.en.md                       # 【English】浓缩英文版：四档结论与 FINDING/SKIP 为何必须分开、12 条检查逐条判据、iso 三值（0 无后端 / 1 窗口 / 2 页表）与不用 MPU 当唯一判据的理由、F427 上板逐字读数与 76 us 交叉核对、只读与 static 报告结构、三条边界、开关零变化与 +2056/+668 B 体积账、复现三条命令；中文页 normative
├── 安全认证准备.md                          # 【设计说明】资产与信任边界、STRIDE 威胁模型、五个标准差距表、17 条缺口寄存器、本地用例矩阵、P0–P3 路线
├── 安全认证准备.en.md                       # 【English】安全认证准备页的浓缩英文版（中文页 normative；不新增主张与读数）
├── SEC-G08-隔离执行-设计.md                 # 【设计·已实施】App shell 回调隔离执行：M-08-1..5 已全部落地（回调真跑在 PLV3）；机制对比、upcall 窗口与桩、九步流程、失败语义、判据、反假绿变异、回退方式
├── Kconfig配置系统.md                       # 【设计说明】Kconfig 菜单、纯 Python 工具链、符号=宏名、注入点、依赖关系、数量限制迁移
├── Kconfig配置系统.en.md                    # 【English】Kconfig配置系统页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 配置头导航.md                            # 【导航】七个配置头各管什么、包含顺序（顺序本身是契约）、五条规则、门禁与典型症状落点
├── 配置头导航.en.md                         # 【English】浓缩英文版：改什么动哪个头、包含顺序、七个头的边界、五条规则、五道门禁、三种改法命令；中文页 normative

├── Shell命令拆分方案.md                     # 【方案·未实施】shell 单文件 6244 行的只读盘点、目标文件划分、共享符号清单、迁移顺序与判据
├── Shell命令拆分方案.en.md                  # 【English】Shell命令拆分方案页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 设备树.md                                # 【设计说明】DTS 子集与 dtc_lite、arkrtos_dt 查询 API、生成与校验、`dt` 命令、验证状态
├── 设备树.en.md                             # 【English】浓缩英文版：DTS 子集与拒绝未知指令、查询 API 只返回 enabled、生成与 --check、F427 dt 命令 20 节点原文、验证分档；中文页 normative
├── 内核Shell控制台使用说明.md               # 【操作手册】console 命令（info/app/drv/task/sched/fault/install/log/pool/trace/cfg）
├── 内核Shell控制台使用说明.en.md              # 【English】Shell 控制台页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 已知限制.md                              # 【设计说明】唯一一页限制清单：执行模型/应用形态/系统服务/可靠性安全/工具链，逐条标注取舍或欠账
├── 已知限制.en.md                           # 【English】浓缩英文版：五张限制表（执行模型/应用形态/系统服务/可靠性安全/工具链），逐条标取舍或欠账并给证据；中文页 normative
├── 真机验收清单.md                          # 【规程】19 项卡真机/产线的验收规程：前置/步骤/判据/失败判词/回写四处；本身不含新读数
├── 真机验收清单.en.md                       # 【English】真机验收清单页的浓缩英文版（中文页 normative；不新增主张与读数）

├── 欠账盘点.md                              # 【清单】功能/工程能力/易读性/文档四类欠账，每条带核对命令与判据、优先级与维护规则
├── 格式基线.md                              # 【设计说明】`.editorconfig` + `tools/format_gate.py`：四条纯字节规则（无制表符/无行尾空白/文件以换行结尾/无 BOM）、vendored 豁免表、喂毒自检、`\r\r\n` 致 `__LINE__` 偏移 1143 的取证
├── 格式基线.en.md                           # 【English】浓缩英文版：为什么只判四条纯字节规则（本机无 clang-format、GBK 与 UTF-8 并存）、F1-F4 判据、积极豁免的 vendored 树、喂毒自检是门禁一半、1143 行多余 CR 让 __LINE__ 偏移 4779 对 3636 的取证与 58 字节镜像差、.gitattributes 两个 -text 例外、加新规则的顺序、四条不许读成什么；中文页 normative
├── 远程CI与门禁裁剪.md                      # 【设计说明】Gitee Go 远程档：为什么裁 17 项（缺 Keil/交叉编译器）、skip 不等于 pass、NOT VERIFIED 清单、工作流本身与 runner 读数均未验证的口径
├── 远程CI与门禁裁剪.en.md                   # 【English】浓缩英文版：17 项要开发机工具链所以远程档裁掉、三种糊弄法为何都不接受、skip 不是 pass 的三条口径、30/0/17 读数与 NOT VERIFIED 清单、哪些真跑哪些靠本机替代取证、工作流与 runner 读数均未验证、之后还剩三步；中文页 normative
├── 与Linux差距盘点.md                      # 【设计说明】与 Linux 逐维度差距表 + 欠账排序 + 明确不做的取舍
├── 与Linux差距盘点.en.md                    # 【English】浓缩英文版：三类口径（取舍/欠账/生态）、九维度差距表、欠账排序与不做的清单；中文页 normative

├── 与成熟RTOS对比.md                       # 【设计说明】对 FreeRTOS/RT-Thread/Zephyr 的逐维度矩阵 + 缺口分档
├── 与成熟RTOS对比.en.md                     # 【English】与成熟RTOS对比页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 硬件耦合审计.md                          # 【设计说明】内核硬件耦合点清单与处置、移植要动的范围
├── 硬件耦合审计.en.md                       # 【English】浓缩英文版：达标/待修/结构性解耦三档结论、八方向依赖矩阵、内核里 HAL 令牌扫描命中表、三条待修（guard 反向 include、死宏 168 MHz 对实测 96 MHz、F401 借用 F427 HAL 目录）、四层耦合原则（capability/feature/contract/layout）、ark_vfs 切分形态与 12 个 include 分区头的文件里唯一例外；中文页 normative
├── 软总线接入.md                            # 【设计说明】ark_softbus 组件同步副本、板级三钩子、MCU 档位与 RAM 实测、`bus` 命令与上板自检
├── 软总线接入.en.md                         # 【English】软总线接入页的浓缩英文版（中文页 normative；不新增主张与读数）
├── GCC构建指南.md                           # 【操作手册】GNU Make + arm-none-eabi-gcc 的 F427 例程：工具链、用法、与 Keil 的对应、GCC 侧三个坑、验证状态
├── GCC构建指南.en.md                        # 【English】GCC构建指南页的浓缩英文版（中文页 normative；不新增主张与读数）
├── QEMU模拟器移植与验证.md                  # 【实机记录】QEMU 上的 port 层验证：环境与依赖 DLL 坑、RV32 单 M 模式 port（trap 帧/a7/CLINT）、LA64 单核端口（256 B 帧/就地切换/PRMD 位序/TCFG-RDTIME 标定）、LA32 MCU 档目标（128 B 帧；本机自建 Windows 载体已实跑，见 §6.1.4/§6.1.5）、SMP 结论（§9）、构建与链接约束、串口实录、已知限制、monitor telnet 调试
├── QEMU模拟器移植与验证.en.md               # 【English】QEMU模拟器移植与验证页的浓缩英文版（中文页 normative；不新增主张与读数）
├── SMP对称调度与TLB-shootdown-设计裁定.md   # 【设计说明】为什么不做对称调度与 TLB shootdown：三台阶与现状四条边界、五条代价、invtlb op 表、三条前置与核对命令、R1–R5 重开条件、最小第一步、代价量级
├── SMP对称调度与TLB-shootdown-设计裁定.en.md # 【English】SMP 裁定页的浓缩英文版（中文页 normative；不新增主张与读数）
├── 发行版与版本策略.md                       # 【设计说明】版本号规则与三处一致、发布物清单、ABI 升版判据、预览版/正式版/1.0 判据、发版六步、明确不做的
├── 发行版与版本策略.en.md                   # 【English】浓缩英文版：发布=一个 tag + 一份发布说明、三段版本号何时动、-preview 只在 tag 上、四处一致与 release_check 六项、发布物清单、三个 ABI 编号、预览/正式/1.0 五条判据、发版六步顺序、四条不做；中文页 normative
├── Release-0.0.3-preview.1.md               # 【发布说明】0.0.3 预览版：变更、体积账本、复现命令、兼容注意、未验证项
├── Release-0.0.3-preview.1.en.md            # 【English】Release-0.0.3-preview.1页的浓缩英文版（中文页 normative；不新增主张与读数）
├── img/                                   # 【实测图】根 README §调度表现 引用（必须入库，勿被忽略规则吞掉）
│   ├── sched-overview.png                 # 整体调度时间线 + 切换间隔（4.97 s 窗口）
│   ├── sched-switch-detail.png            # 单次切换细节 + App 任务被调度进来跑 72.7 µs
│   └── sched-stats.png                    # 间隔/PendSV 分布 + 优化 A/B（插桩关口径）
└── api/
    ├── Ark RTOS_API参考.md                 # 内置生成器输出的 Markdown API 参考（已生成）
    └── html/                            # Doxygen 输出的 HTML（需本机安装 Doxygen）
```

下面几节介绍 API 文档的生成方式。

## 生成方式

```bash
# 默认：检测到 Doxygen 就生成 HTML，否则生成 Markdown
python tools/gen_api_doc.py

# 强制生成 Markdown（无需 Doxygen）
python tools/gen_api_doc.py --md

# 两者都要
python tools/gen_api_doc.py --both
```

## 为什么需要脚本而不是直接跑 Doxygen

内核源码（`kernelsrc/`）中的注释存在 **GBK 与 UTF-8 混用**（历史文件为 GBK，
新增模块为 UTF-8），而 `*.md` 文档为 UTF-8。Doxygen 的 `INPUT_ENCODING` 是全局
设置，直接扫描源码会让其中一部分中文注释变成乱码。

`tools/gen_api_doc.py` 的做法是：

1. 逐行尝试 UTF-8 → GBK 解码，把源码复制成一份 UTF-8 临时树（系统临时目录，不改动仓库）；
2. 基于根目录 `Doxyfile` 生成临时配置（输入指向 UTF-8 树、编码设为 UTF-8）；
3. 调用 Doxygen，或在内置 Markdown 生成器中解析注释并输出 API 参考。

## 安装 Doxygen（可选）

- Windows：`choco install doxygen.install` 或从 <https://www.doxygen.nl/download.html> 下载安装包
- 安装后确保 `doxygen` 在 PATH 中，重新运行 `python tools/gen_api_doc.py` 即可

## 注释规范

新增接口请沿用现有 Doxygen 风格，至少包含：

```c
/**
* @brief 一句话说明接口用途
* @param x 参数说明
* @return 返回值说明
* @note 注意事项（可选）
*/
```

公开 API（`kernelsrc/include/arkrtos.h`）建议同时使用 `@defgroup` 归类，
以便生成的 HTML 按模块组织。

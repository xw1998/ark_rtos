# SMP 对称调度与 TLB shootdown：设计裁定

> 状态：**2026-11-23 裁定「不实现」；2026-12-07 用户裁定打开 R5，对称调度已按 BKL 路线落地**（见 §R5）。
> 本页前半仍回答「当初为什么不做的、什么条件下才该重开」，后半（§R5）是本轮的实施记录与实测读数。
> 本页不改变任何代码行为，代码行为以 §R5 引用的门禁与源码为准。
> 载体级别：**纯文字裁定**，输入只有两类——既有 QEMU 实跑读数（引用页码）与只读源码核验（核对命令在本页给出）。
> 本页不产生新读数，也不改变任何代码行为。

## 0. 三句话结论

1. 内核现在停在 **AMP（非对称多处理）**：每个次核都有自己的运行队列、时间片与切换路径，
   但只有 CPU0 是「内核核」——次核不发 SVC、不调内核 API、不推进全局 tick。
2. **TLB shootdown 不实现。** 它要服务的前提是「用户态任务在两个核上并发访问同一虚拟地址」，
   这个前提在本内核里不存在。前提不存在时实现它，写出来的只会是一个「发了 IPI 就假定已失效」的函数，
   而那种函数在真机上比没有更危险。
3. ~~**对称调度同样不做。** 它要改的是「内核核」这个架构前提本身（每核独立内核栈 / 中断路径 /
   SVC 分派 / 共享就绪结构），改动量与可验证性都不成比例。重开条件写在 §5.3，逐条可机械核对。~~
   **2026-12-07 已推翻**：用户以 `ask_user_question` 明确选择「立 R5 级对称调度」。
   实现的不是「把每一处临界区改成细粒度锁」，而是 **BKL（大内核锁）**：在**内核入口**放一把
   跨核自旋锁，让「两个核同时在内核里」退化成「任何时刻只有一个核在内核里」，内核几千行单核
   逻辑一行不改。这是 Linux 2.0→2.6 的路，不是 VxWorks 的路；伸缩性有代价，正确性可以直接
   从「同一时刻只有一个核在内核」推出来 —— 对航空级交付，这条推理链比吞吐更重要。详见 §R5。

## 1. 三个台阶，本内核站在第一级

| 台阶 | 含义 | 本内核 |
|---|---|---|
| **AMP 策略分核** | 每核各有运行队列与切换路径；任务由 CPU0 显式迁出/要回；次核不进入内核 | **是**（④ 2026-11-19 手工迁移、⑤ 2026-11-23 自动均衡） |
| **对称调度** | 任一核都能从同一结构取任务并运行任意任务，调度决策不绑定某个核 | 否 |
| **完整 SMP** | 对称调度 + 内核可被任一核进入（SVC / 异常 / 锁）+ 跨核一致性协议（含 TLB） | 否 |

现状的四条边界不是「临时状态」，是写进头文件的设计约束：

- **次核不许发 SVC、不许调内核 API**：`la_smp_trap_c` 遇 SYS 一律致命停机，不静默放行。
  这不是保守，是因为次核没有内核栈、没有全局锁保护、也没有被内核异常路径覆盖。
- **只接受 READY 任务迁移**：RUNNING 要先把帧让出来，WAIT/DELAY 的等待语义挂在全局结构上，搬走就是错的。
  拒绝码 -3；⑤ 又加了 -6（正在 CPU0 上跑的任务不迁，否则两核共用一份栈帧）。
- **次核节拍不推进全局 tick**：每核 TCFG/TVAL 是独立的，`arkrtos_kernel_tick` 只由 CPU0 推进。
- **迁移是「请求 + 每拍轮询」**：`task_to` / `task_back` 只登记，真正生效由次核在切换点收走，延迟上限 1 拍。

⑤ 的自动均衡是在这一层之上加策略（往哪边挪、什么时候挪回去），**没有改动这四条中的任何一条**。

## 2. 直接做对称调度要付什么

按依赖顺序拆，每一条单独都不小：

1. **全局时钟同步。** 现在每核一个 timer，全局 tick 只有 CPU0 推进；对称调度的第一步就得让「时间」在核间
   有一致定义（选一个主时钟源 + 漂移处理，或者每核计本地 tick、只在需要时用全局号）。
2. **次核进内核。** 需要：每核独立内核栈、每核中断入口的完整保存/恢复、SVC 分派表在次核上下文里可用、
   以及内核临界区在「同时有两个核在里面」时仍然成立。当前 `eentry` 已经按 `CSR.TID` 分流，
   但次核那一路只做到「进 trap → 认号 → 不认识的直接致命」，没有内核调用面。
3. **调度结构。** 现在是「全局单就绪链 + 每核队列影子 + `owned_by_other()` 跳过」，这是为 AMP 设计的。
   对称调度要求每核从共享结构独立取任务，`ready_rebuild` / `sched_check` / 线性优选三处都得改写。
4. **锁与内存序。** 现在每核一把自旋锁保护自己的队列，临界区只有几条数组操作。
   对称调度会把内核算术放进多核并发路径，跨核内存序从「只有迁移交接点需关心」变成「处处需关心」。
5. **验证成本。** 本机最强载体是 QEMU（LA64 `-smp 2`，MTTCG）。它能证明「两个核都在跑、都收到了 IPI、
   队列状态对得上」，但**不能证明**真机上的竞态与 TLB 一致性协议行为。这一步的结论只能靠真板。

一句总账：这五条里任何一条的验证量，都不小于 ④+⑤ 两轮的总和。

## 3. TLB shootdown：这个 QEMU 上能怎么做

U-7b 的取证（[QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.28 / §5.29）结论是硬的：

| `invtlb` op | 本 QEMU 上的行为 |
|---|---|
| 0 / 1 / 2 / 6 | 整表清空，随后内核 refill 直接 `KERNEL ... fatal` |
| 4 / 5 | 空操作（不报错、也不失效） |
| 7 | 非法指令 |
| 3 | 按 VA 失效，**不看 ASID** |

也就是说：**这个载体上没有「按 ASID 定向失效」这条指令**。就算前置齐了，shootdown 也只能做成
「唤醒目标核，让它自己按 VA 失效」，而不是广播式刷表。这一点决定了实现形态的上限，也决定了它的成本。

## 4. 三条前置，一条都没到位

1. `arkrtos_port_send_ipi()` **明确拒绝核 0**。源码原句：
   「核 0 是引导核：本移植没有给主核装 IPI 处理路径（它一进异常就落到 `la_trap_c` 的通用链路），
   所以拒绝自投，明确报 -1」。⇒ 次核无法让主核失效条目。
2. 次核入口 `arkrtos_smp_secondary_entry` **从不打开分页**（不写 `CRMD.PG`、不建 TLB），保持复位态直通。
   ⇒ 次核自己根本没有 TLB 条目可以「陈旧」。
3. **不存在「用户态任务在两个核上并发访问同一 VA」这个前提**。次核的 trap 分派对 SYS 一律致命停机；
   `arkrtos_smp_sched_task_to()` 虽然不拒绝 PLV3 任务，但全仓只有演示调用者。

核对命令（三条都能机械跑）：

```bash
grep -n "send_ipi" -A 12 kernelsrc/port/loongarch/la64/arkrtos_port.c
awk '/arkrtos_smp_secondary_entry/,/arkrtos_smp_secondary_main/' \
    kernelsrc/port/loongarch/la64/arkrtos_context.S
grep -rn "arkrtos_smp_sched_task_to" kernelsrc/ example/
```

判据 = 第一条不再返回 -1；第二条出现写 `CRMD.PG` 的语句；第三条出现非演示调用者。

## 5. 裁定

### 5.1 保持 AMP，并把它说清楚

对外只允许这样描述：「SMP 支持 = 双核并行 + 显式/自动任务迁移，次核为纯计算核」。
**不允许**写成「对称多核」「负载均衡 SMP」「完整 SMP 支持」——那会让人以为任一核都能进内核。

### 5.2 TLB shootdown 不实现，也不做看起来能用的替代

明确拒绝以下三种「假实现」：

- 发一个 IPI，然后**假定**目标核已经失效（没有任何回执判定）；
- 在 `invtlb` op 4/5 上包装一层，声称「按 ASID 失效」（本载体上是空操作）；
- 用整表清空代替定向失效，然后宣称「一致性已保证」（会把自己内核的 refill 打成 fatal）。

现有做法（`space_release` 保留「切 ASID → 按 VA 撤 → 切回 → 补铺」）就是在没有 shootdown 时的
正确形状：**每个核只改自己看得到的映射，跨核共享只发生在迁移交接点。**

### 5.3 重开条件（全部满足才重开，缺一条都不算）

| # | 条件 | 判据 |
|---|---|---|
| R1 | 主核有 IPI 处理路径 | **已满足（2026-11-23，QEMU LA64 `-smp 2` 实测）**：`arkrtos_port_send_ipi(0)` 返回 0；`la_trap_c()` 的 INT 分支里有一条 `ESTAT.IS` 的 IPI 分支进 `arkrtos_smp_ipi_handler()`；`arkrtos_port_irq_init()` 打开本核 `CORE_EN` 与 `ECFG.LIE[12]`。读数 `[smp] ping ipi0=2 self=1 back1=1 result=ok`，门禁 `tools/smp_gate.py` pin R1。见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §9.10 |
| R2 | 次核开分页 | **已满足（2026-11-23，QEMU LA64 `-smp 2` 实测）**：`la_mmu_init()` 拆成三段，静态条目改成快照重放（5 条）；`arkrtos_port_paging_enable_secondary()` 在次核上自己写 `ASID`/`STLBPS`、逐条重放、把 `TLBRENTRY` 换成 `tlb_refill_entry_secondary`（每核一份 8 KB 栈）、最后 DA→PG；打开后用内核 `.bss` 地址自查恒等映射，不符返回 -3。读数 `[smp] pg cpu1 on=1 rc=0 look=1 result=ok`，门禁 `tools/smp_gate.py` pin R2。见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §9.11 |
| R3 | 存在真实的跨核共享 VA 调用者 | **已满足（2026-11-23，QEMU LA64 `-smp 2` 实测）**：走的是真实的 `arkrtos_smp_sched_task_to` 迁移路径（不是自制模拟），任务栈与信箱都落在 `0x02100000` 的窗口 VA 上，两核经同一段 VA 读写同一块物理帧。次核侧三件：切到用户任务前自己装该空间的窗口（`arkrtos_port_paging_install_space_window`，先撤旧条目再铺，装完按**索引**读回首末两对条目自证，返回码 -1/-2/-3/-4/-5 分档）；恢复前按帧自己的返回地址定 `PRMD.PPLV`（`la_frame_priv_auto` 取「该不该是用户任务」与「ERA 在不在 App 窗口 VA」的交集，三条恢复路径共用）；任务绑定时在目标空间里重造初始帧（`relocate_frame` 按帧池物理地址直写，不走窗口）。读数 `[shva] win inst=1 rc=0 space=0` / `[shva] ack=1 core1=1 data=0x00001235 loops=46896894` / `[shva] back rc=0 owned=0` / `[shva] result=ok`；门禁 `tools/smp_gate.py` pin R3。见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §9.12 |
| R4 | 有回执判定手段 | **已满足（2026-11-23，QEMU LA64 `-smp 2` 实测）**：`arkrtos_smp_tlb_shootdown()` 给每个在线核写请求槽（`space/va/pages` 先落地，`seq` 最后发布），发 IPI 后**等目标核把 `ack` 写成同一个 `seq`** —— 回执是目标核写的计数，不是发起核自旋的次数。目标核在 `arkrtos_smp_ipi_handler()` 尾部调用 `arkrtos_smp_sd_target_poll()`：本核窗口正是请求空间时执行「撤旧 → 按账本重铺 → 按索引读回自证」，否则记 `sd_skip` 但**照旧回执**；失败也回执并记负的 `last_rc`。超时是迭代上限且如实返回 -2。读数 `[sd] win=0 pos rc=0 dack=1 dinval=1 dskip=0 dtimeout=0 dipi1=1 seq1=1 ack1=1 rc1=0`，负控制 `[sd] neg rc=-2 dack=0`（目标核看了不回执），恢复 `[sd] rec rc=0 dack=1 dinval=1`，`[sd] result=ok`；默认档零足迹（与 R3 基线逐位相同）。门禁 `tools/smp_gate.py` pin R4。**限制**：证明的是协议与回执，不是「旧条目确实消失」（QEMU 上 `tlbsrch`/MTLB `tlbrd` 不可用），也不是完整 shootdown（每核一条槽、整窗重铺、无批量/无精细页范围）。见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §9.13 |
| R5 | 有真机载体 | 竞态与一致性协议行为不能只在 QEMU 上判死 |

R1–R4 都可以在本机推进（前三项是代码，第四项要设计一个可读的失效回执）。**R5 只能靠真板**，
所以在没有板子的阶段，shootdown 最多做到「QEMU 上能演示」，不能宣布「已支持」。

### 5.4 若重开，最小第一步

顺序是死的，不能跳：

1. ~~先做 R1（主核 IPI 路径）——它是唯一一个「不改分页、不改调度」的独立增量，可以先单独交付并压测；~~
   **已完成（2026-11-23）**：四处改动、主机/模拟器读数与门禁口径见 §5.3 的 R1 行与
   [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §9.10。下一步是 R2（次核开分页）。
2. ~~再做 R2（次核开分页）——此时次核才有可失效的条目；~~
   **已完成（2026-11-23）**：快照口径、每核重填栈、-3 自证与两处判据错误的实测过程见
   §5.3 的 R2 行与 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §9.11。下一步是 R3（跨核共享 VA 调用者），**已完成（2026-11-23）**：见 §5.3 的 R3 行与
[QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §9.12；shootdown 现在只差 R4 的失效回执与
R5 的真机载体。
3. ~~最后才谈失效协议：目标核收到 IPI → 在安全点按 VA 失效 → 回写一个可读计数 → 发起核等到计数变化。
   等待必须有上限且失败要**如实报错**，不允许「超时即认为成功」。~~
   **已完成（2026-11-23，R4）**：协议、失败码分档、负控制与实测读数见 §5.3 的 R4 行与
   [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §9.13。shootdown 现在只剩 **R5（真机载体）**，
   而 R5 只能靠真板 —— 所以在拿到板子之前，shootdown 仍然只能「QEMU 上演示」，不能宣布「已支持」。

### 5.5 代价估算（量级，不给假精度）

| 改动点 | 量级 | 依据 |
|---|---|---|
| 主核 IPI 路径（R1） | 一条 trap 分支 + 一个处理函数 + 门禁 | 次核侧同类路径已有，可对照 |
| 次核开分页（R2） | 次核启动序列 + 自己的映射安装 + 读数 | 主核分页已完整（U-3/U-5/U-7/U-16），可复用 |
| 失效协议（R3/R4） | 新模块 + 调用点插入 + 真机验证 | 无本机先例，风险最高 |
| 完整对称调度 | 重写时钟 / 就绪结构 / 锁 / 中断面 | 见 §2 五条 |

## R5. 对称调度实施记录（2026-12-07）

### R5.1 形状：一把大内核锁 + 共用全局就绪集

| 要素 | 实现 |
|---|---|
| 开关 | `ARKRTOS_USE_SMP_SYMMETRIC`，**默认 0**（`arkrtos_features.h`）；开档前置由 `arkrtos_config.h` 的 5 条 `#error` 卡死：`SMP` / `SMP_SCHED` / `SPINLOCK` / `CPU_NUM >= 2` / `PRIV` 必须同时开 |
| 内核锁 | `kernelsrc/src/arkrtos_smp_symmetric.c`：`ARKRTOS_SPINLOCK_DEFINE(s_bkl)`；`arkrtos_smp_bkl_enter()` 先 trylock、失败转 test-and-test-and-set 自旋（`arkrtos_port_spin_hint()`）；嵌套深度按持有者计，`s_contended/s_spin_rounds/s_spin_max/s_max_depth` 是读点 |
| 进入点 | 主核 `la_trap_c()` 入口 `bkl_enter()`、出口 `bkl_leave()`；次核 `la_smp_trap_c()` 入口同样拿锁，出口统一汇到 `la_smp_trap_out:`；就地切换路径 `la_switch_inline` 单独记账（只恢复任务自己的深度） |
| 每次切换的深度语义 | `switch_out` 存 `release_all()-1`；trap 路径 `switch_in` 恢复 `stored+1`（入口那层加回去）；就地切换 `switch_in_task` 恢复 `stored` |
| 次核选任务 | `sms_sym_switch()`：不再用每核小队列，直接调全局 `arkrtos_sched_is_switching()`（内部 `arkrtos_sym_pick()` 跳过「正在别的核上跑」的任务、按亲和性/特权边界过滤）与 `arkrtos_sched_activate()` —— 与 CPU0 同一份实现，这是「对称」的实际含义 |
| SVC | 次核 `la_smp_trap_c()` 的 SYS 分支不再判致命，与主核一样进 `SVC_Server((void *)frame)`；PLV3 线程在次核发的 SVC 因此能落地 |
| 亲和性 | `sched_setaffinity`（122/123）扩到次核位；当前任务被移出允许集时置延后一拍的自迁移标记（`arkrtos_smp_sym_take_migrate`），下一次节拍回全局就绪集；掩码随槽位复用复位、由 `fork`/`clone` 继承、`execve` 保留（见 §R5.5） |
| 关档 | `arkrtos_smp_symmetric.c` 是空翻译单元，头文件不声明任何符号，默认镜像逐位不变、`nm` 零符号 |

### R5.2 门禁

`tools/smp_sym_gate.py`，`tools/ci_gate.py` 里注册为 `smp-sym` 一项：

1. **解析器自检**：6 个坏样本必须判红、正样本判绿（防止锚点判据本身写错）；
2. **静态锚点**：port（两处入口拿锁、两处出口放锁、主核出口补回入口层、就地切换独立记账、
   次核 SYS 进同一份 `SVC_Server` 共 2 处、统一出口标签）、task（换下放锁 2 处、门闩 2 处、
   跳过别核任务、亲和性过滤）、sched（任务号→下标换算、半配置拒绝切、读数自增、
   `sym_stat` 接口、自迁移标记、次核上线登记）、symmetric（运行登记编码、深度表尺寸、
   特权任务拒绝次核位）、config 的 5 条前置、features 默认 0、elf 的跨核锁三处；
3. **对象符号**：开档导出 9 个符号、关档 0 个；
4. **端到端 QEMU** `-smp 2`：等到 `[sym] cpu1 user_in=`，判 `user_in>=1 && sw>=1 && tick>=1`，
   且必须有 `[FS] PASS`、`[hello] bye`，且串口里不得出现 `KERNEL refill` / `FATAL`。

### R5.3 本轮修掉的真实竞态：半配置任务被另一颗核选走

- **症状**：端到端门禁约 1/4 概率判红。串口样本（判红）：
  `[PLAN] cpu=1 next=14 space=0 ...` → `[WIN] zero-frame cpu=1 win=0 rc=0` →
  `KERNEL refill (plv0) badv=0xfffffe48` → `FATAL estat=d0800 ecode=0x0000000d era=0`。
  干净样本同一条是 `space=1`。另一形态：`[hello] entry sp=` 之后 INE 在入口 `0x02000000`。
  还有一形态：约 0.33 s 后整机静默、`exec` 全返回 `-7`（`ARKRTOS_ELF_ERR_BUSY`）。
- **根因**：`elf_start_task()` 在**任务上下文**里完成「注册 → 降权 → 写窗口 → 绑空间」，
  而 `arkrtos_task_register()` 内部立即把任务挂进全局就绪集；`ARKRTOS_ENTER_CRITICAL()`
  只关本核中断，挡不住另一颗核的 tick。那几微秒里任务「已可选、未绑定」，次核按
  `space_of()==0` 装 space 0 的窗口，从帧里读出全零 ⇒ ertn 跳 0 ⇒ INE 停机。
  另：`s_pg_task_space[]` 在槽位复用时不清零，`space_of()` 还可能返回上一个实例的陈旧空间号。
- **修法（两层，缺一层都不完整）**：
  1. **源头加锁**：`elf_start_task()` 在关中断之后拿跨核内核锁
     （`ARKRTOS_SMP_KERNEL_LOCK/UNLOCK`，开档 = BKL，关档 = `(void)0`），
     「注册→降权→绑空间→落台账」对另一颗核整段不可见；失败路径也先放锁再开中断。
  2. **消费侧守门**：任务控制块新增 `uint8 paging_bound`（只在 `ARKRTOS_USE_PAGING` 与 `ARKRTOS_USE_SMP` 同时开时存在，单核档 TCB 逐字节不变），
     `arkrtos_paging_bind_task()` 成功置 1、回滚置 0、`arkrtos_task_register()` 槽位复用复位 0；
     `sms_plan_prepare()` 改为返回 `1=可切 / 0=拒绝`，判据是「`paging_bound==0` 且栈落在
     App 窗口 VA 里」——这种任务的地址空间是猜的，这一拍就不换人（调用方原样返回当前帧）。
- **验证**：修复前 10 次连跑 3 次判红；修复后 22 次连跑 22/22 PASS（`tools/smp_sym_gate.py`
  + 独立循环脚本，判据同上）。门禁锚点里钉了「消费侧守门」与「装载段跨核锁」两条，
  任何一条被删都会判红。

### R5.4 仍然剩下什么

- **真机双核**：QEMU（MTTCG）能证「两核都在跑、任务真的在次核上以 PLV3 执行 SVC」，
  不能证真板上的 cache/TLB 一致性与 bus 级可见性顺序 —— 这是 [真机验收清单](真机验收清单.md) R-22。
- **BKL 的伸缩性**：一把锁意味着同一时刻只有一个核在内核里，I/O 密集负载下第二条核的
  收益主要来自「用户态执行并行」。这是有意的取舍（见 §0 结论 3），不是缺陷；要改进
  需要逐对象细粒度锁 + 逐路径论证，属于新的预注册工作。
- **次核的饥饿公平**：`arkrtos_sym_pick()` 是「扫描就绪集 + 跳过别核任务」，不保证两核
  取到不同任务之外的更强公平性；同优先级任务的跨核轮转只有节拍轮转这一层。

### R5.5 亲和性表的三个边角：槽位复用复位、父子继承、下一拍生效（2026-12-07）

**症状。** `linux_rseq` 的 tick 抢占夹具（两线程都 `pin_self(1)`，即都钉 CPU0）间歇判红：
`[rseq] tick preemption aborted the critical section = 0 FAIL (want 1)`，同镜像复跑又绿。

**根因（两层，第二层是第一层的放大器）。**

1. `s_affinity[]` 是按**任务下标**索引的静态数组，`arkrtos_task_register()` 复用一个
   `INVALID` 槽位时没有复位它 —— 新任务继承的是「上一个占这个坑的任务」的掩码。兄弟线程
   恰好拿到「只准 CPU1」的旧掩码，被 `arkrtos_sym_pick()` 钉在次核上跑完自己那 2000 万次
   忙等；主线程在本核一个人转，节拍永远切不到同优先级的别人，rseq 临界区没有被打断。
2. 即便复位，`clone`/`fork` 也没有把父任务的掩码复制给孩子（Linux 语义：`fork`/`clone`
   复制、`execve` 保留）。夹具先 `clone` 再各自 `pin_self`，孩子从出生到自己的
   `setaffinity` 之间有一段「掩码 = 全部核」，同样可能先被次核取走。

**修法。**

- `arkrtos_task_register()` 填 TCB 时调 `arkrtos_smp_sym_affinity_reset()`：槽位复用一律
  回到「全部核」，与既有的 `exit_code` / `app_owner` / `paging_bound` 同一条纪律；
- 装载器三个注册点（`elf_start_task` / `elf_fork` / `elf_thread`）在**临界区 + 跨核锁**
  段内调 `arkrtos_smp_sym_affinity_inherit()`：`fork`/`clone` 复制父的，新 App 继承当前
  任务（装载器）的，`execve` 不换任务因而天然保留；
- 继承时若孩子此刻正跑在不被允许的核上，顺手打自迁移标记，与 `sched_setaffinity` 走同一条
  「下一拍回全局就绪集」的路（`s_affinity[idx] == 0` 表示「全部核」，不需要迁移）。

**验证。** 宿主 `SMP-SYMMETRIC-HOST OK (90 checks)`（新增「复位 / 继承 / 非法下标不改状态 /
继承时已在被禁核上则打迁移标记」断言）；QEMU `-smp 2` 连跑 3 次，
`[rseq] tick preemption aborted the critical section = 1 ok` 稳定出现，全串口 0 FAIL。

**为什么修内核而不是改夹具。** 夹具断的是「同优先级两线程同核忙等，时间片一到必互切」，
这是 Linux 上 rseq 抢占中止的标准场景；它先前靠「两线程各自再 `pin_self` 一次」绕过缺陷，
而 `setaffinity` 的语义本来就包含「槽位不继承旧掩码」与「孩子继承父」，这两条在 Linux 上
是被测过的行为。改夹具只会把内核的语义缺口留在原地，并且下一个夹具还会再踩一次。

### R5.6 次核异常上下文的可重入：trap 栈嵌套（2026-12-07）

**症状。** fork 段约 2/3 的概率停机，签名固定：`ecode=0x04`（PME）、
`[LA64U] KERNEL refill (plv0) badv=0xffffffff era=0xfffffffc -> fatal`——恢复出来的入口是垃圾。

**根因。** 次核异常入口 `la_smp_trap_entry` 每次进来都无条件把 `$sp` 重置到本核静态 trap 栈顶；
而 SVC 处理里的 `arkrtos_paging_user_copy()` 就在这块栈上执行，它写 COW 页触发 PME ⇒
**同一次异常里再进一次异常**，内层 C 帧把外层处理程序的帧整块覆盖，外层恢复后寄存器全被改写。

**契约：trap 栈必须可重入。** 入口先留住原 `$sp`，按「它是否落在本核 trap 栈区间
`[base, top)`」判定：在区间内就是嵌套，C 栈接在 `$sp + LA_FRAME_BYTES` 往下用；否则照旧用栈顶。
`$s2` 承载「本次异常的 C 栈」，后面 `arkrtos_smp_sched_prepare` 复用同一块，不再重复设栈顶。
判据只看地址区间、不读 `s_in_trap`——任务自有栈不可能落进这块静态数组，不依赖计数器时序。
调度器侧 `sms_sym_switch()` **拒收**落在 `arkrtos_smp_trap_stacks` 区间内的帧
（`arkrtos_smp_trap_stack_base/_end()` 两个访问器划界），记 `s_nested_skips[cpu]`、
`s_cur[cpu]` 回退 idle、原样返回帧——这是永久防御，不是断言。

**验证。** 修前 6 次运行 4 次 FATAL（签名逐字一致）；修后 14 次连跑（run90–95 + run100–107）
**0 FATAL**，`[fork] PASS` 与 `exit code 0` 全在。

**为什么修在 port。** 主核 `eentry` 在被打断的那条栈上就地开帧，嵌套天然安全；只有次核用静态
trap 栈。改动完全落在 LA64 port + 既有「每核一块 trap 栈」的契约内，其他架构用各自异常栈，
不受影响；不新增开关，默认档逐位不变。

### R5.7 App 窗口是**每核**状态：activate 与落笔必须是一个不可分的动作（2026-12-08）

**症状。** `smp-sym` 在 `-smp 2` 下约 1/8～1/39 概率判红（R5.3 修掉那两个之后仍有）。
串口形态固定：用户 App 的入口 `0x02000000` 取指读到 0，
`FATAL estat=d0000 ecode=0x0000000d era=2000000 badv=2000000`，随后 `halted.`。
次核侧一切都「正确」：`install_space_window` 返回 0、首末两对自证通过、
按物理地址直读该页是 0 —— 也就是镜像第一块 4 KB **从来没写进它该去的帧**。

**取证。** 只带 `-DARK_PG_TRACE=1` 编译，在三个位置插探针：写入侧
（`elf_copy_to_window()` 每块 `memcpy` 前）、消费侧（`smp_sched_prepare()` 装窗后、
`la_switch_prepare()`）、`activate()` 每个出口。关键读数（临时探针日志，不入库）：

```
[PGTA] activate cpu=0 space=1 ... rc=0 path=inst      ← 装空间 1 成功
[PGTA] activate cpu=0 space=0 ... rc=0 path=inst      ← 同一颗核上插进来一条装空间 0
PGT3  copy space=1 exp=4400 got=4000 ps=12 spc=0      ← 落笔时窗口已经是空间 0
```

**根因。** App 窗口（`s_pg_app_space` + 那 256 条 PS=12 条目）是**每核一份的本核状态**。
调度器切到 App 时按目标任务重装它；切回**内核任务**时 `la_target_of_current()` 给出
`space=NONE`，于是**不重装**（内核任务本来就没有地址空间）。ELF 装载器跑的正是
内核任务上下文 —— 它在「`activate(space)` 返回 0」与「`memcpy` 落笔」之间只要进过
一次节拍抢占，窗口就会停在被换进来那个 App 的空间上，回来以后同一段 VA 指的是
**别人的帧**：镜像写进去了，但写错了地方，一声不响。次核之后看到的是一页全零。
原代码注释写着「memcpy 这段没有阻塞调用，中途不会被切走」—— 这句只在
「内核任务不可抢占」时成立，而本内核的节拍抢占对内核任务同样生效。

**修法（四条，前两条是根因修复，后两条是同一族不一致的围墙）。**

1. **落笔段原子化**：`elf_copy_to_window()` / `elf_zero_window()` / `elf_stack_build()`
   把「`arkrtos_paging_space_activate(space)` + 写窗口」整段包进 `ARKRTOS_ENTER_CRITICAL()`
   （只关**本核**中断就够：窗口是本核 TLB 状态，别的核有自己的一份）。
   装配失败**一个字节都不写**，返回新错误码 `ARKRTOS_ELF_ERR_WINDOW`(-11) ——
   写进当前这个窗口等于把镜像静默送进别人的帧，比报错坏得多。
2. **切换判据改成「硬件自证」**：`la_switch_prepare()` 原来拿
   `space == s_pg_app_space` 当短路条件，缓存说装过就跳过重装。现在只要目标空间不是
   `NONE` 就调 `arkrtos_port_paging_activate()`，由它的命中捷径（缓存相符 **且** 首末两对
   读回校验）决定要不要重铺。缓存与硬件一旦分叉，代价是一次重铺，而不是「把任务放进
   一个入口不存在的窗口」。
3. **`install_space_window()` 同步本核缓存**：它原先刻意不写 `s_pg_app_space`
   （注释理由是「次核有自己的视图」），结果是**次核硬件装了 A、缓存还写着 B**，
   正好给第 2 条的缓存短路制造假阳性。现在装完并自证通过就写本核的
   `s_pg_app_space`（它是 `s_pg_cpu_space[arkrtos_port_cpu_id()]`，改的永远只是调用核那份）。
4. **窗口是「每核资源」这件事写进注释**：三个落笔点、`activate()`、
   `install_space_window()`、`la_switch_prepare()` 都写清「这是本核状态」，
   避免下一次有人再把「装窗口」当成全局动作。

**验证。** 复现夹具把 `elf_start_task()` 入口人工插了一段忙等（只 `ARK_PG_TRACE` 档存在，
已删除）把复现率从 ~1/39 提到 ~1/8：修复前 16 轮 2 次命中，修复后 45 轮 0 命中；
生产档（无探针）连跑 `tools/smp_sym_gate.py` 见 §R5.2 的读数。

**第 2 条的收窄（同日二次收口）：按需档必须保留缓存短路。**
上面第 2 条「只要不是 `NONE` 就调 `activate()`」在**页级窗口档**（`DEMAND=0`，也就是
本节现场那一档）是对的，但原样搬到**按需档**（`ARKRTOS_USE_PAGING_DEMAND=1`）就是
纯亏：那一档的 `activate()` 全部动作只是「丢掉本核窗口里的全部翻译 + 记账」，
下一次访问再在 refill 里逐对装回来。于是「缓存相符还叫一次」= **每次内核入口/出口
都白付一次缺页**（用户任务 ertn 回来第一条取指就 refill）。实测代价（symtk 完整档、
QEMU `-smp 2`、同一台机器、同一份源码，只差这一处）：带总是-activate 时整个演示档
156 s 还没跑完（`[lxkill]` 在 156 s、`[fork] PASS` 根本没出现，门禁超时判红），
改成按需档缓存短路后 **12.6 s 跑完 9/9 停机读数、零 `FAIL`**。
按需档的真相本来就是 `s_pg_app_space`（`activate()` / `install_space_window()` /
`space_release()` 三处都同步它），所以短路不会把任务放进错窗口。现在 `la_switch_prepare()`
的判据是：`DEMAND=1` 时缓存相符就跳过；`DEMAND=0` 时每次都让 `activate()` 读回首尾两对自证。

**夹具的两处真实缺陷（同轮修掉）。** 上面性能回归把演示档拖慢 13 倍时，串口里冒出三条
`FAIL`，逐条查下来都是夹具/契约问题，不是内核语义问题：

- `[ELF] tamper check FAIL (cannot write /mnt/ram/hello_tampered)`：`arkrtos_fs` 一个卷
  同时只允许一个写流，[MOD] 演示任务正在写时本任务拿到 `ARK_E_BUSY`(-15)。它旁边的所有
  写口本来就有 100×100 ms 退让重试（`arkrtos_vfs.h` 明写这条契约），只有 tamper 那一处漏了。
  已补成同一套重试，并把失败行的 rc 打出来（不再只写「cannot write」）。
- `[fork] blocking pipe read waited >= 40 ms -> 0 FAIL` / `socket round trips ... -> 0 FAIL`：
  两条都是计时读数，判红时原来只打 0/1。现在补打实测值：`parent reached the read after N ms`
  与 `socket section took N ms`。修掉性能回归后同一份镜像的读数是 `waited 60 ms` /
  `parent reached the read after 0 ms` / `socket section took 115 ms` —— 都与判据差一个数量级。

## 6. 本页与既有记录的关系

- `docs/QEMU模拟器移植与验证.md` §9.6.10（SMP 三类失败签名与收口）、§9.6.11（次核 EUEN 修复）、
  §9.9（⑤ 自动均衡的读数与取舍）、§5.28 / §5.29（U-7 ASID 与 `invtlb` 语义取证）。
- `docs/欠账盘点.md` 的 `SMP 多核`、`每空间 ASID / TLB 切换（U-7）`、`每进程地址空间（MMU 档）` 三行。
- 本页只做裁定，不替代上述任一页的读数；读数以原页为准。

## 7. 边界与未验证

- `invtlb` op 的语义是**本 QEMU 载体**的行为；真机手册上的定向失效是否存在，本机无从验证。
  因此 §3 的结论只在「以 QEMU 为验证载体」的范围内成立。
- 「次核不进入内核」是当前实现的**有意**约束，不是遗漏；改它属于架构级改动，需先有新预注册。
- 本页没有新增实验，也就没有新增「已验证」条目。第 5 节的裁定是**取舍**，不是性能结论。
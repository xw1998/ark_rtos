# ark_tcp 协议栈接入（第二个 TCP/IP 栈）

**[简体中文](ark_tcp协议栈接入.md) | English([ark_tcp协议栈接入.en.md](ark_tcp协议栈接入.en.md))**

本文记录把 [ark_tcp](https://gitee.com/xw19981010/ark_tcp) 这个自研 TCP/IP
协议栈以 **vendored 组件**方式接进 Ark RTOS：它和已有的 lwIP 接入层是**并列的
两套**，由各自的开关选择，缺省都关。

一句话：**内核里已经有一整套能自己泵帧的 TCP/IP 栈**，从 ARP/ICMP 到 UDP/TCP
都在仓内，不再受 lwIP 版本与配置裁剪的约束；代价是这份代码要跟着本仓一起维护
（升级靠 `tools/sync_ark_tcp.py` 对齐源仓库）。

## 1. 与 lwIP 接入的关系

| | lwIP（`ARKRTOS_USE_LWIP`） | ark_tcp（`ARKRTOS_USE_ARK_TCP`） |
|---|---|---|
| 来源 | 上游 lwIP + 本仓 netif 适配 | 自研栈，vendored 整个 `src/` |
| 网卡 | `arkrtos_net_dev.h` 契约 | **同一条契约**（复用同一个驱动） |
| 接入层 | `kernelsrc/components/lwip/port/lwip_netif_link.c` | `kernelsrc/components/ark_tcp/arkrtcp_glue.c` |
| 缺省 | 关 | 关 |
| 现状 | QEMU virtio 抓包档已过 | 宿主全栈自检 + **QEMU virtio 抓包档已过**（真板未接） |

两者在**接了真网卡时不要同时打开**：同一块板上两个 net 任务各自抽同一张
网卡的 rx 环，帧会被一方抢走（症状是两边都「偶尔丢包」）。这条互斥已经
钉死在 `kernelsrc/include/arkrtos_features.h` 里唯一的 `#error`：
`ARKRTOS_USE_NET_VIRTIO && ARKRTOS_USE_LWIP && ARKRTOS_USE_ARK_TCP` 同时
为 1 直接编译失败。没有网卡时两套栈各自只走回环，不算冲突——宿主门禁要
的就是两个档分别跑，不挡。

网卡驱动 `board/qemu_loongarch64/drvnet.c` 本身**一行没改**：它只认
`arkrtos_net_dev.h` 四条契约，跟哪个栈消费无关。为了让 ark_tcp 也能挂上
同一张卡，改的是「依赖」这一侧：`ARKRTOS_USE_NET_VIRTIO` 的 Kconfig 依赖
从「只认 lwIP」放宽成「lwIP **或** ark_tcp」，`features.h` 里「网卡开着就
强抬 lwIP」的默认也改成「选了 ark_tcp 就不再强抬」（否则会多挂一条 lwIP
服务任务、链接期缺 `arkrtos_lwip_start`）。

## 2. 怎么开

`config/kconfig/Kconfig.features` 末尾新增 `menu "ark_tcp protocol stack (vendored from ark_tcp)"`：

| 符号 | 默认 | 含义 |
|---|---|---|
| `ARKRTOS_USE_ARK_TCP` | **n** | 总开关。关掉时三个接入 TU 全是空对象（门禁用 `nm` 验） |
| `ARKRTOS_ARK_TCP_SHELL` | y | 注册 `net` 命令（`net stat` / `net up`），只受总开关约束 |
| `ARKRTOS_ARK_TCP_TICK_MS` | 1 | 泵浦任务周期（1..50 ms），决定 `arktcp_tmr()` 的推进细度 |
| `ARKRTOS_ARK_TCP_PRIO` | 8 | 泵浦任务优先级（与 lwIP netif 任务同档） |

改完 Kconfig 后重生成自动配置头（否则 `config-generated` 门禁红）：

```bash
python tools/kconfig/genconfig.py --defconfig config/arkrtos_defconfig \
       --out kernelsrc/include/arkrtos_autoconf.h
```

`kernelsrc/include/arkrtos_features.h` 里另有缺省值（`#ifndef ARKRTOS_USE_ARK_TCP → 0`），
所以没跑 genconfig 的老工程不会编译失败。

## 3. 组件落点

| 文件 | 职责 | 谁维护 |
|---|---|---|
| `kernelsrc/components/ark_tcp/include/`（68 头） | 协议栈公开头 | **源仓库**，只由同步脚本覆盖 |
| `kernelsrc/components/ark_tcp/src/`（75 .c） | 协议栈实现（api/app/core/crypto/net/transport） | 同上 |
| `kernelsrc/components/ark_tcp/port/arktcp_port_arkrtos.c` | 端口层（tick / 临界区 / 延时 / 随机种子） | 同上（在 ark_tcp 仓的 `port/arkrtos/`） |
| `kernelsrc/components/ark_tcp/{LICENSE,VENDOR.md}` | 许可与来源（源 commit） | 同步脚本写 |
| `kernelsrc/components/ark_tcp/arkrtos_arktcp.h` | 内核侧公开头 | **本仓**，同步脚本豁免 |
| `kernelsrc/components/ark_tcp/arkrtcp_glue.c` | 网卡契约 ↔ 协议栈的泵浦层（宿主可编） | 本仓 |
| `kernelsrc/components/ark_tcp/arkrtos_arktcp.c` | 内核胶水：建泵浦任务 + `net` 命令 | 本仓 |
| `tools/sync_ark_tcp.py` | 复制式同步（`--apply` / `--check` / `--src`） | 本仓 |
| `kernelsrc/tests/test_arktcp_host.c` | 宿主全栈自检（假网卡 + 真协议栈） | 本仓 |
| `tools/arktcp_gate.py` | 上面那份自检的门禁壳 + `OFF IS OFF` | 本仓 |

**为什么是复制而不是 submodule**：版本漂移在 submodule 里表现为"核心明明改了、
板上跑的还是上一版"。复制进来的文件跟着本仓提交，`VENDOR.md` 记录源 commit，
`tools/sync_ark_tcp.py --check` 是唯一的漂移判据。

同步脚本的两个细节（都踩过）：

* `KERNEL_OWNED = {"arkrtos_arktcp.h", "arkrtcp_glue.c", "arkrtos_arktcp.c"}`
  —— 这三个文件**不在源仓库里**，若不豁免，`--apply` 会按"源里已删除"把它们
  `os.remove` 掉。这一步真的发生过，重建过一次。
* `EXCLUDE_DIRS` 排除 `test/tests/docs/examples/tools/build/testsupport/__pycache__/.git`，
  `EXCLUDE_NAMES` 排除 `Makefile` —— 只带走能被内核编译的那部分。

## 4. 泵浦语义

单上下文模型：协议栈所有调用串行发生，泵浦集中在一条任务里。

```
arkrtcp_net_task()            (周期 = ARKRTOS_ARK_TCP_TICK_MS)
  └─ arkrtos_arktcp_poll()
       ├─ 循环 ≤ ARKRTOS_ARK_TCP_POLL_BUDGET(16) 次
       │    arkrtos_net_dev_rx(buf, &len)
       │      └─ arktcp_pbuf_alloc_ram(len) → arktcp_pbuf_copy_to(p,0,buf,len)
       │           └─ arktcp_netif_input(netif, p)      /* 进栈 */
       └─ arktcp_poll()                                   /* 协议栈自己的周期活 */
          arktcp_tmr()                                   /* ARP/重传/时间轮 */
```

出方向反过来：协议栈要发帧时调 netif 的 `linkoutput` →
`arkrtcp_link_output()` 把 pbuf 链拍平成连续缓冲 → `arkrtos_net_dev_tx()`。

**linkoutput 的所有权**（搞反就是 UAF 或泄漏）：

* 返回 `ARKTCP_ERR_OK` → 驱动已消费该帧，本层负责 `free`；
* 返回 `ARKTCP_ERR_MEM / WOULDBLOCK / IF` → **不得释放**，由协议栈的
  tx 队列（`ARKTCP_CFG_TX_QUEUE_LEN`）暂存重试。

`port/arktcp_port_arkrtos.c` 只依赖三样内核能力：`arkrtos_kernel_get_tick()`、
`arkrtos_sched_lock/unlock()`、`arkrtos_task_delay()`；`now_ms = tick * 500 / 1000`
（`ARKRTOS_TICK_PERIOD_US` 默认 500）。

## 5. 踩过的坑

### 5.1 `arktcp_pbuf_alloc_ram()` 之后 `append()` 静默拷 0 字节

`arktcp_pbuf_alloc_ram(len)` 已经把 `tot_len/len/size` 全设成 `len`，此时
`arktcp_pbuf_append(p, src, len)` 的剩余空间 `space == 0`，函数**拷贝 0 字节并
返回成功**——缓冲里是残渣，包数统计却完全正常。

现象：ARP/ICMP/UDP/TCP 一帧都不回，`stats` 里 `rx_frames` 涨、
`proto_rx` 涨、`proto_tx` 不动。

正确写法：**收帧用 `arktcp_pbuf_copy_to(p, 0, buf, len)`**，发送侧用
`arktcp_pbuf_totlen()` + `arktcp_pbuf_copy_partial()`。

源仓库 `test/test_netif_extra.c` 的 pcap 用例也踩在这上面（只看包数不看内容，
所以一直没暴露）；已在 ark_tcp 仓改为 `copy_to()` 并断言拷贝字节数
（`test: 修 5 处宿主测试的 GCC 14+ 硬错误与 pbuf 误用`）。
`test/test_ppp.c` 看着像同一处，实际是 `alloc_ram` 之后自己
`memcpy(p->payload, …)` 再手工设 `len`，写法是对的，**没有**改。

### 5.2 `arktcp_http.c` 缺 `#include "arktcp_dns.h"`

`ht_redirect` 调用 `arktcp_dns_gethostbyname()` 但头文件里没有声明。GCC 14+
把隐式函数声明当**错误**，整个组件编不过。已在源仓库修复并推送
（`fix(http): 补 arktcp_dns.h，修 GCC 14+ 隐式声明硬错误`），随后重新同步。

### 5.3 验收：`format` 门禁的 F3（文件末尾无换行）

第一次全量门禁 140 passed / 1 failed，唯一红的是 `format`，报
`kernelsrc/components/ark_tcp/{include/arktcp/arktcp_6lowpan.h,src/net/arktcp_6lowpan.c}`
是 F3（`no-eof-newline`）。同步脚本只归一 EOL（`\r\n` → `\n`），不补末尾换行，
所以源仓库缺换行就直接带进内核。

修法在**源仓库**（`style: 两个 6lowpan 文件补文件末尾换行（格式基线 F3）`，
`2d1085e`），再 `--apply` 重同步、`--check` 一致，`VENDOR.md` 源 commit 跟着走。
不在内核副本上单独补 `\n`——那样 `--check` 会一直漂移。

### 5.4 IP 头校验和的判据

"对含 cksum 字段的整个 20 字节头求和 == 0"才对；读 cksum 字段本身等于 0 是
错的（合法报文的 cksum 字段几乎不会恰好为 0）。写测试时踩过一次。

## 6. 宿主门禁读数

`tools/arktcp_gate.py`（ci_gate 里的 `arktcp-host` / `arktcp-sync` 两项）用
**假网卡 + 真协议栈**跑 47 条断言：

| 用例 | 钉住什么 |
|---|---|
| `test_init` | 网卡 init 失败 → `-1` 且 `init_ok=0`；成功后幂等 |
| `test_arp` | ARP request → reply，op/sender mac/ip/target 全对，且只回一帧 |
| `test_icmp` | echo request → reply，type/id/seq/payload、IP 头校验和、ICMP 校验和 |
| `test_udp` | bind 5555 + 收包回调回 "pong"，源/目的端口与负载对上 |
| `test_tcp` | listen 80 + 注入 SYN → SYN\|ACK，`ack = seq + 1`（TCP 校验和真的生效） |
| `test_drop` | 非 IP 以太类型不回；发给别人的 ICMP echo 不回 echo reply |

外加 `OFF IS OFF`：`-DARKRTOS_USE_ARK_TCP=0` 时 `arkrtcp_glue.c` 与
`arkrtos_arktcp.c` 编出来必须是空对象（`nm` 里没有 `arktcp_*` /
`arkrtos_arktcp_*` 定义）。

另有一份**源仓库自己的**宿主套件（`test/*.c` 共 139 个 `.c` 一起编，含
fuzz/soak/PPP/6LoWPAN/DNS 等），不走本仓门禁，只用来验协议栈内部：
GCC 16 下 46506 checks / 0 failures。它不进内核构建路径（`test/` 不随同步
复制），所以这里只当旁证，不当板级证据。

**这条门禁不证明的事**：真网卡与真时序、板级 Makefile 是否把这两个 TU 编进
镜像、两个协议栈同板共存、以及下面第 8 节的每一项。

### 6.1 QEMU 板级档（`tools/arktcp_qemu_gate.py`）

上面宿主那一层之外，`tools/arktcp_qemu_gate.py`（ci_gate 里的 `arktcp-qemu`
一项）在 QEMU loongarch64 virt 上接**真 virtio-net** 跑一遍，判据落在
`filter-dump` 抓的 pcap 上，共 10 项：

- A 默认关 / Kconfig 依赖 / features 守卫 / Makefile 分支 四条静态断言；
- B `clean` + 带 `-DARKRTOS_USE_ARK_TCP=1 -DARKRTOS_USE_NET_VIRTIO=1
  -DARKRTOS_ARKTCP_DEMO=1` 全量重编；
- C QEMU 串口读数：`netif up: virtio-net ip 10.0.2.15/24 gw 10.0.2.2`、
  `mac 52:54:00:12:34:56`、`ping: 3/3 ok`、`stats tx=4 rx=4 last_len=32`、
  `demo: done`；
- D pcap 逐帧核对：ARP request(op1)+ARP reply(op2) + 3×(echo request
  type8 + echo reply type0)，MAC / ICMP id=16722 / seq / 32 字节负载全对；
- E 反假绿：`-net none` 档必须只报 `no net device (init rc=1)`；外加十种
  坏日志/坏 pcap 的变异自检，证明判据不是「只会判绿」。

演示（`example/qemu_loongarch64/arktcp_demo.c`）**自己** `arkrtos_arktcp_init()`
并在自己的循环里泵帧（ark_tcp 是单上下文模型），不调 `arkrtos_arktcp_start()`
（那是「命令到才上线」的板子用的，与演示同时存在会让两条任务各泵一次这张卡）。
栈用 8 KB：ARP / IPv6 解析的局部缓冲都在栈上，4 KB 不够。

## 7. Shell

`net` 命令（`ARKRTOS_ARK_TCP_SHELL=1` 且 `SHELL_ENABLE=1`）：

```
net            → 状态（init / tx / rx / poll 轮数 / 协议栈 rx/tx）
net stat       → 同上
net up         → 打印当前地址与链路状态
```

## 8. 已知欠账

| 欠账 | 症状 | 下一步 |
|---|---|---|
| ~~QEMU 板级档未跑~~（**2026-12-11 已解决**） | ~~只有宿主读数，没有抓包证据~~ | 已写 `tools/arktcp_qemu_gate.py`（10 项：静态断言 + clean 重编 + 串口读数 + pcap 逐帧 + `-net none` 反假绿 + 变异自检）并接入 ci_gate 的 `arktcp-qemu`（互斥泳道），见 6.1 |
| ~~两个栈同板互斥未做~~（**2026-12-11 已解决**） | ~~同开时两个任务抢同一张网卡的 rx~~ | `arkrtos_features.h` 里唯一的 `#error`：有网卡时两栈同开直接编译失败（无网卡不挡，宿主门禁要两档分别跑） |
| **真板未接** | 无 L3 读数 | 需要一块真网卡板 |
| ~~`drvnet.c` 守卫未改~~（**2026-12-11 改法订正**） | ~~见上~~ | 实际**没改 `drvnet.c`**：它只认 `arkrtos_net_dev.h` 契约。改的是依赖侧——`Kconfig.net` 的 `ARKRTOS_USE_NET_VIRTIO` 依赖放宽为 `LWIP \|\| ARK_TCP`，`features.h` 里「网卡强抬 lwIP」改成「选了 ark_tcp 不再强抬」 |
| ~~ark_vm 源仓库落后一版~~（**2026-12-11 订正：误判**） | 当时看到本地 `ark_vm` 停在 0.1.0 就判定「0.2.2 的 commit 已不存在」。真实原因是本地仓库没 `git fetch`：远端 `origin/master` 早已到 0.4.0（`ee7bba4`），0.2.2（`6356d39`）一直在，且其 `dist/arkvm_amalgam.{h,c}` 与内核 vendored 副本归一化后**字节相同** | 已按正常路径 `sync_arkvm.py --apply` 把内核升到 0.4.0（见 `kernelsrc/components/arkvm/VENDOR.md`），不需要反向重建 |
| ~~ark_tcp 源仓库 `make test` 在本机跑不起来~~（**2026-12-11 解决**） | 表象是 cc1 的临时 `.s` 落在 `C:\Windows`；真实原因是跑法：`PATH` 里没有 `mingw32/bin`（`cc1.exe` 依赖同目录 DLL，起不来时 gcc 静默 rc=1，报错却指向临时文件），`TMP` 也不是可写的 MSYS 路径 | MSYS2 bash + `PATH` 前置 `mingw32/bin:usr/bin` + `TMP/TEMP/TMPDIR` 指到 `/d/AItools/tmp`，`make -j8` 实测 **46506 checks / 0 fail**；跑法已写进 ark_tcp 仓的 README |

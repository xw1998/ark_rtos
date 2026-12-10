# `tools/imx6ul_probe`：i.MX6ULL 载体自检

**这不是 Ark 的 port，也不是驱动。** 它回答的问题是：*这台机器上的 QEMU 能不能起
Cortex-A7，并且让 i.MX6UL 的串口真的吐出字。* 判据只有三条串口文本，没有别的。

## 为什么需要它

i.MX6ULL 这条验证线换的是**架构**（ARM32，Cortex-A7，带 MMU），与既有的
LoongArch64 / RISC-V 两条线在指令集、异常模型、UART 寄存器布局、启动约定上都不同。
任何 port 工作的第一道闸门都是「载体能不能起、串口能不能看」。把它做成一个 3 文件、
不依赖任何库的裸机程序，就能在五分钟内把「工具链错 / 机器名错 / 栈没设 / UART 基址错」
这四类问题从 port 的问题里摘出去。

## 判据

| 行 | 含义 |
|---|---|
| `hello from mcimx6ul-evk cortex-a7` | `-M mcimx6ul-evk` 起来了，CPU 是 A7 |
| `probe: uart1=0x02020000 sp=0x9ff00000` | UART1 基址与栈顶按 i.MX6UL 手册设的值生效了 |
| `1611469364` | `0x600D1234` 的十进制，证明 `putu_` 的取模/倒序没写错 |

末行 `IMX6UL-PROBE OK` 才是门禁要看的判词。

## 用法

```bash
bash tools/imx6ul_probe/probe.sh          # 编→跑→判，构建目录跑完即删
bash tools/imx6ul_probe/probe.sh --keep   # 保留构建目录（看反汇编时用）
```

环境变量覆盖：`ARM_GCC`（默认 `D:/AItools/msys2/msys64/ucrt64/bin/arm-none-eabi-gcc.exe`）、
`QEMU_ARM`（默认 `D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe`，缺则回退 qemu32）、
`TIMEOUT_SEC`（默认 8 秒）。

退出码：`0` PASS / `1` FAIL / `2` 环境缺件（SKIP，会打印缺什么）。

## 三个必须知道的坑

1. **QEMU 起 A7 时 SP = 0。** C 函数一 `push` 就写 `0xFFFFFFF8` → Data Abort
   （`ESR 0x9600007f`、`DFSR 0x808`），而 `0x0` 处异常向量全零，最后落到
   `IFAR 0x18000` 死循环。所以 `start.S` 第一件事是 `ldr sp, =0x9FF00000`
   （RAM 顶 `0xA0000000` 往下留 1 MiB）。
2. **不要轮询 `USR1`/`USR2` 的发送状态位。** QEMU 的 imx 串口模型不置位，
   轮询等于死等。写 `UTXD` 之后给一段空循环即可。
3. **`-kernel` 传相对路径。** QEMU 的窄字符 API 处理不了含中文的绝对路径
   （本仓路径是 `D:\工作\git_project\ark rtos`），脚本里先 `cd` 到构建目录再传文件名。

## 不做什么

- 不开 MMU、不配时钟树、不做中断：这些属于 port（`kernelsrc/port/arm/cortex-a7`）的事。
- 不打印除三行判据之外的东西，避免「日志里有字」被读成「功能通了」。
- 不覆盖 `-M mcimx6ul-evk` 之外任何 ARM 机型；换机型就要换 UART 基址，不是同一件事。

读数与结论见 `docs/QEMU模拟器移植与验证.md` §14。

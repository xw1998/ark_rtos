# Ark RTOS

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Release](https://img.shields.io/badge/release-0.0.3--preview.1-orange.svg)](https://gitee.com/xw19981010/ark-rtos/tags)
[![Gitee](https://img.shields.io/badge/gitee-ark__rtos-red.svg)](https://gitee.com/xw19981010/ark-rtos)

**[简体中文](readme.md) | English**

Ark RTOS is a **multi-ISA** secure real-time operating system (RTOS): ARM Cortex-M3/M4/M7,
RISC-V RV32 and LoongArch64 share one kernel (LoongArch32 is supported at the **MCU tier**: only
MCU-class LA32 silicon exists, and the carrier is a self-built `qemu-system-loongarch32` that
actually runs - see the table below and [docs/已知限制.en.md](docs/已知限制.en.md)). The service entry is SVC on ARM and `ecall`
(service number in `a7`) on RISC-V / LoongArch, with a single service-number table (`0x10..0x22`,
see [docs/SVC服务号与子命令表.md](docs/SVC服务号与子命令表.md)). Memory protection follows what the
hardware offers - MPU on Cortex-M, PMP + U mode on RV32, MMU page tables + PLV3 on LoongArch64 -
with a partitioned scheduler and a unified device driver framework on top.

**Two threads run through every architecture:**

- **Installable, removable images**: applications and drivers ship as the same kind of `.svcapp`
  image into one on-chip pool (`--type` tells them apart at install time) and are upgraded
  independently, without rebuilding the kernel.
- **Last will (hardware safe state)**: when an app that drives hardware crashes, the **kernel** - not
  the dead app - runs the driver-registered neutralise callback or the will the app left behind, and
  brings the motor / relay back to a safe state. It is not tied to an instruction set: it only needs
  two kernel facilities (the kernel reaps the task, and it keeps a device ownership ledger), so it
  ships with `ARKRTOS_HW_SAFE` on every target. On QEMU it self-tests on the full-feature RV32 and
  LoongArch64 builds (`hwsafe_death_neutralizes`, `sec: hwsafe.deadman`); on Cortex-M it is verified
  on STM32F427 hardware (`hwsafe` reports `neutralized=6 last_owner=12`, the LED visibly goes off);
  LA32's MCU tier runs on the self-built QEMU (tick/storage/Shell readings; that self-check was not run); the QEMU Cortex-M4 minimal target switches it off explicitly because
  that target exists to bring up the boot chain first (see
  [docs/App崩溃硬件安全与遗言机制.md](docs/App崩溃硬件安全与遗言机制.md)).

**Goal in progress: run Linux executables directly on MMU-capable targets.** Four states, do not
read them as one - **what already runs** is a statically linked native ELF executable: LoongArch64
through the page-table + PLV3 window, RV32 through PMP + U mode; the loader maps `PT_LOAD` segments
and lays out `sp -> argc/argv` per the Linux entry convention, and `exec` has been run repeatedly on
QEMU ([docs/MMU进程模型与ELF装载.md](docs/MMU进程模型与ELF装载.md)). **What already speaks Linux
numbers** is the syscall ABI (`ARKRTOS_USE_LINUX_ABI`, default off): the table follows asm-generic numbering and the gate checks 42 core
numbers one-for-one against the Linux UAPI, covering `openat`/`close`/`read`/`write`/
`pread64`/`pipe2`/`dup`/`dup3`/`fcntl`/`getpid`/`getuid`/`geteuid`/`getcpu`/`uname`/`set_tid_address`/`clock_gettime`/`brk`/
`mmap`/`munmap`/`mprotect`/`execve`/`exit`/`exit_group`/`kill`/`tkill`/`tgkill`/`rt_sigaction`/
`rt_sigprocmask`/`rt_sigreturn`/the 12 scheduling numbers/`rseq`); five fixtures run end to end on
QEMU LA64: hello 14 checks and `exit code 7`, non-blocking plus blocking pipes 30 checks and
`exit code 55`, signals 31 checks and `exit code 138`, `dup`/`dup3`/`fcntl` 56 checks and
`exit code 56`, `rseq` 16 checks and `exit code 57`
([docs/Linux可执行文件兼容-系统调用ABI.md](docs/Linux可执行文件兼容-系统调用ABI.md)). **What
already runs dynamic executables, but only in the "interpreter supplied by this repo" tier**
(`ARKRTOS_USE_DYNLOAD`, default off, depends on `ARKRTOS_USE_ELF`; the board must set
`ARKRTOS_ELF_INTERP_BASE/SIZE`): the kernel loads the `PT_INTERP` interpreter per the Linux
convention, lays out `auxv` and swaps the entry point to it; the interpreter is this repo's own
`ldso.c`, which `mmap`s the libraries, builds thread blocks from each object's `PT_TLS`, applies
RELATIVE / `R_LARCH_64` / JUMP_SLOT / `R_LARCH_TLS_TPREL64` relocations and jumps back to the main
program. On QEMU LA64 that produced two `[dyn] PASS … TLS all applied` runs and two `exit code 105`;
a bad fixture (JUMP_SLOT naming a symbol that does not exist) yields
`[ldso] FAIL: unresolved PLT symbol` and `exit code 127`
([docs/动态链接与PT_INTERP.md](docs/动态链接与PT_INTERP.md)). `fork`/`clone` now has ten tiers
(`ARKRTOS_USE_LINUX_FORK`, default off): copy-on-write, `MAP_SHARED` anonymous pages, futex
(including PI and robust), file-mapping write-back, page-level `mprotect`, `select`, sockets,
`CLONE_THREAD` threads and a process quota are stacked tier by tier; the last tier prints 322
`[fork]` checks, and LOCK 32 plus `[sched]` 63, `[sio]` 38 and `[rseq]` 16 (20 with threads) run in
every tier. Cross-task signals and a per-process fd table landed with the fork tiers, and
`MAP_FIXED` (real `mmap` semantics) exists in the demand-paging tier. **What still does not run**
is a binary taken from a Linux distribution: glibc's `ld-linux-loongarch-lp64d.so.1` is not in this
repo, and it needs a broad slice of futex/rseq/file-mapping syscalls; FIFO and Unix domain sockets,
`shmget`/`shm_open` and PID namespaces are unsupported, `mmap` is only a one-shot snapshot plus
whole-file write-back (no concurrent writes to shared file pages), and an SMP `exit_group` kill is
unverified - those are *unsupported*, not merely untested. That gap is tracked as an acceptance item
in [docs/欠账盘点.md](docs/欠账盘点.md); this README never claims "Linux programs are supported".

**It makes exactly one promise: an MCU can install, upgrade and uninstall applications and drivers
the way a phone does.**
No hard-coded addresses, no kernel rebuild, no full-chip reflash. Applications and drivers are
packaged as `.svcapp` images, written into a single on-chip image pool over the serial port, claimed
at boot, accounted for when they crash, and reclaimed from when they are removed.

## How it differs from a general-purpose RTOS

A general-purpose RTOS (FreeRTOS / RT-Thread / Zephyr) compiles applications into the firmware:
changing one application means editing code, rebuilding, reflashing and resetting the whole device.
Ark RTOS splits the firmware into three images - **kernel / driver / application** - that can each be
upgraded on their own, which opens up a capability line nobody else has:

| Aspect | General-purpose RTOS | Ark RTOS |
|---|---|---|
| Changing an application | Edit code, rebuild firmware, reflash the device | Send a `.svcapp` over serial or from the GUI; claimed automatically at boot |
| Address coupling | Hard-coded in one linker script at build time | Addresses are defined once in `config/arkrtos_partition.h` and derived everywhere else; loader/app projects are **forbidden** to include the partition header |
| Driver deployment | Compiled with the kernel | Compiled as a standalone firmware for its own ROM partition, flashed and upgraded independently; apps only know the device name, never the address |
| Privilege model | All code has the same privilege (MPU usually off) | Tasks run unprivileged and trap into the kernel through SVC; the MPU isolates each task and hardware stops out-of-bounds access on the spot |
| An application stuck in a fault loop | Watchdog resets the whole device | A crash journal survives resets; three consecutive crashes disable **that slot only**, everything else keeps running |
| **An application controlling hardware crashes** | The hardware stays at its last setting; a watchdog can only reset the whole device | The **kernel** runs a safety callback the driver registered, or a **last will** the app declared while alive, while reaping the task - driving the motor / relay back to a safe state; the "planned handover" of a seamless upgrade only unregisters the entry and never twitches the hardware |
| Uninstalling | Not a concept | Invalidate the image, erase the physical unit once it is free, `pool free` goes back from 776244 B to 786432 B |
| Replacing a version while running | Stop and restart | Two mini apps hand the control loop over; the iteration counter stays continuous; the gap **at the instant of handover** over four runs: **27 / 31 / 224 / 407 ms** (worst 407 ms, criterion < 1000 ms). The separate **loading stall** while the new image is read into RAM is already cut to **45 / 64 / 72 ms** (from 242 / 381 ms) |
| Porting existing C code | Rewrite against the RTOS API | A POSIX / Windows compatibility layer: edit the include list and it builds for the board |

> This table compares one storyline only: dynamic installation plus crash containment. Ecosystem,
> protocol stacks and functional certification are different axes, and this project does not claim to
> be better there.

## It does not lose control when it crashes: reliability

"It installs and it runs" is only the pass mark. The hard part is that **the system still holds when
an app crashes**. Ark RTOS splits this into five layers, each stopping a different failure, and each
reporting its own "nothing happened" honestly:

| Layer | Failure it stops | Evidence |
|---|---|---|
| Per-task MPU isolation | An app touching another's memory - refused by hardware on the spot | `pass=78 fail=0` on F427 |
| Watchdog heartbeat contract (`guard`) | A task that stops feeding the watchdog (device-wide) | `guard` reports `starves=0` |
| Reset-surviving crash journal + disable after 3 | One image crashing repeatedly - **only that slot** is disabled, everything else keeps running | After a power loss the kernel still tells valid / invalidated / raw images apart |
| **Hardware safe state (the "last will")** | **The owning task is gone but the motor / relay it controlled is still stuck at its last command** | `hwsafe`: after an app crashes on a violation, `neutralized=6 last_owner=12`, and the LED visibly goes off |
| Planned handover | A seamless upgrade **must not** drive hardware to the safe state (the taker will reopen the same device at once) | Handover only unregisters the entry and is counted separately as `handover`, never in `neutralized` |

**That last layer is unique to Ark RTOS**: on Linux a dead process leaves the hardware at its last
setting; a general-purpose RTOS can only reset the whole device, which stops **every** application
including the healthy ones. Here the **kernel** does it while reaping the task - the crashed app can
no longer run a single instruction, so the "neutralisation" can only come from a driver callback in
resident firmware, or from the will the app declared while it was still alive.
See [Hardware safe state](docs/App崩溃硬件安全与遗言机制.md).

## Measured numbers at a glance

Every number below comes from something the device actually returned, or from the kernel's own
export - none is an estimate. The measurement conditions and how to reproduce them are documented
per item.

| Metric | Measured value | Source |
|---|---|---|
| One PendSV round trip (instrumentation off) | 710.5 -> **430.9 cycles** after the ready set became a 256-bit two-level bitmap plus per-priority lists (-39%) | [Scheduler notes](docs/调度器说明.md) |
| PendSV share of CPU (instrumentation off) | 0.768% -> **0.448%** | [Scheduler notes](docs/调度器说明.md) |
| Switch intervals over a 4.97 s window | All 5153 switches fall on the 10 us and 2000 us bands, with no outlier | This file, "Scheduler behaviour" |
| Idle share of CPU time | `idle` **99.48%** | This file, "Scheduler behaviour" |
| MPU violation protection | `pass=78 fail=0` (an app deliberately violating its region is stopped) | [Memory protection](docs/内存保护与App越权验证.md) |
| Unprivileged FPU use | APP_DEMO section 8, seven checks pass: values written to S16-S19 read back correctly across a task switch | [Install & debug guide](docs/Ark RTOS应用安装与调试指南.md) |
| Concurrent VFS ports | Two writers plus one read-only reader on the same path; the reader only ever sees complete payloads, `pass=128 fail=0` | [VFS namespaces](docs/VFS路径命名空间.md) |
| File POSIX | `FS_DEMO` board self-test passes end to end (`open/read/write/stat/dirent` routed into the VFS) | [POSIX layer](docs/POSIX与Windows兼容层说明.md) |
| socket / select | F427 with `SOCKET_DEMO`, `pass=36 fail=0` (TCP echo, UDP, IPv6 rejection) | [socket layer](docs/socket与select兼容层.md) |
| Upgrade while running | Two numbers, not one: the **loading stall** (image read into RAM) is cut to **45 / 64 / 72 ms** (from 242 / 381 ms); the gap **at the instant of handover** is **27 / 31 / 224 / 407 ms** (neither is downtime). The iteration counter stays continuous (`it=994 -> resumed at it=994`) and the controlled variable never resets | [Seamless upgrade](docs/无缝升级例程.md) |
| 32-bit tick wraparound | Injected so that `arkrtos_kernel_tick` wraps; the two `APP_ALIVE` lines around it are exactly 5.000 s apart | [Scheduler notes](docs/调度器说明.md) section 2.3 |
| Device tree | On the F427 board the `dt` command prints 20 nodes (model / compatible / reg / enabled flag) exactly as written in `dts/stm32f427.dts` | [Device tree](docs/设备树.md) |
| Two boards, one source | F427 and F401 both build from the same kernel sources (F401 `Code=46526`) | This file, "Verification status" |
| On-board unit tests | `utest run` on F427 -> **9 matched / 9 passed / 0 failed**, 73 assertions; the `utest-host` gate checks the framework's bookkeeping | [Unit test framework](docs/单元测试框架.md) |
| Real-time measurements (96 MHz, 2 kHz tick) | Tick ISR body 4.3 / 6.3 / 71.6 us; low-priority wake 45.4 / 45.8 / 229.9 us; preemption wake 41.4 / 52.6 / 80.5 us; worst critical section 3.1 us; tick jitter +-22 us (**observed maxima, not a formal WCET**) | [Real-time and worst-case latency](docs/实时性与最坏延迟.md) |
| Hardware safe state on app crash (the "last will") | On F427, after an app crashes on a deliberate violation the kernel runs its will while reaping the task: `hwsafe` reports `neutralized=6 last_owner=12` and the LED visibly goes off | [Hardware safe state](docs/App崩溃硬件安全与遗言机制.md) |
| Cross-device soft bus | Two nodes in one F427 firmware, `bus selftest` **all 10 stages PASS** (`checks 56, failed 0`), `bus info` reports `ark_softbus 18c6ccf` | [Soft bus](docs/软总线接入.md) |

## Highlights

- **SVC / `ecall` privilege separation**: on ARM a user task enters the kernel through SVC, on RISC-V /
  LoongArch through `ecall` (service number in `a7`); there is exactly one door, and a user task can
  never touch kernel code directly
- **Memory protection per hardware**: per-task ROM/RAM isolation through the Cortex-M MPU; PMP + U mode
  on RV32; MMU page tables + PLV3 (per-space ASID) on LoongArch64 - an out-of-bounds access is stopped by
  the hardware on the spot
- **Priority plus time-slice scheduling**: multi-priority preemption and round-robin within a priority
- **Event primitives**: lightweight event synchronisation with timeout waits
- **Semaphores and mutexes**: counting semaphores plus mutexes with priority inheritance against
  priority inversion
- **Device driver framework**: one I/O interface (`open/close/read/write/ctrl`) for built-in drivers
- **Standalone driver firmware**: a driver can be compiled as a fully independent firmware, flashed to
  its own ROM partition, decoupled from the kernel and upgradable on its own; an app reaches it by
  device name alone, without knowing its implementation or address
- **FIFO buffers**: ring buffers for kernel-to-driver data transfer
- **Stack overflow detection**: PSP out-of-bounds detection per task
- **Task stack usage analysis**: stack painting plus low-water-mark sampling to measure each task's
  peak usage and size stacks from evidence
- **Spinlocks and scheduler lock**: kernel/driver-side spinlocks (atomic CAS and interrupt-masked
  variants, SMP-ready) and a user-mode scheduler lock for lightweight critical sections
- **CPU load accounting**: continuous idle-ratio statistics
- **FPU support**: Cortex-M4F/M7 floating-point registers (S16-S31) saved and restored on demand
- **One image pool, two installation strategies**: apps and drivers share a single pool and are packed
  at 1 KB granularity. The device can run in either "fixed slots" (placements and RAM windows come
  from the configuration, which suits handing the board to a customer for further development) or
  "automatic placement" (find the largest free run in the pool, reclaim space on uninstall)
- **On-device persistent configuration region**: installation strategy, slot table and runtime
  parameters live in their own configuration sector and are written online from the host
  (`tools/arkrtos_cfg.py` or the GUI) without recompiling. Strategy fields take effect after a reset -
  the write command is `cfg load`, which *receives* the record rather than re-reading it
- **Thread service**: apps and drivers create threads inside their own firmware and RAM window
  (SVC 0x1B); both the entry point and the whole stack must land in the caller's own window or the
  call is refused
- **POSIX / Windows compatibility layer**: `pthread`, `semaphore`, `mqueue`, `unistd` alongside
  `CreateThread`, `Sleep`, `strcpy_s` and friends are directly usable, so porting an existing C
  program starts with the include list
- **Dual SDK architecture**: separate application SDK and driver SDK, both able to build standalone
  partition firmware
- **File system and VFS**: littlefs on a NOR block device, with the ark_vfs path namespace above the
  `arkrtos_fs` facade; file POSIX calls (`open`, `read`, `write`, `stat`, `dirent`) go straight into the VFS
- **Mini apps**: a third kind of user-mode application that lives in the file system - not installed,
  no slot taken, loaded from the volume into RAM and executed, returning both memory blocks (code and
  RAM) to the kernel on exit. Multiple instances, crash-based disabling and boot autostart included
- **Upgrade while running**: two mini apps can hand a control loop over (one state record plus one
  request record, governed by three hard rules) - the old version releases, the new one takes over,
  with no downtime and no reset of the controlled variable
- **Hardware safe state on app crash (the "last will")**: when an app controlling hardware (a motor,
  a relay, ...) crashes, the **kernel** - not the dead app - runs either a safety callback the driver
  registered or a will the app declared, driving the device back to a safe state; the "planned
  handover" path of a seamless upgrade only unregisters the entry and does not twitch the hardware.
  Off by default
- **Cross-device soft bus**: events, remote calls and a data plane (a synced copy of
  `ark_softbus`), wired up through three board hooks plus the `bus` shell command, trimmed by an MCU
  profile. Off by default
- **Virtualised apps (ark_vm)**: a fifth user-space form -- a `.arkvm` image (RV32I code) runs on an
  interpreter inside the kernel, so one binary moves across architectures without a rebuild;
  `vm run/list/kill/stat/info`. Kconfig `ARKRTOS_USE_ARKVM` defaults to n: with the switch off neither
  source file is compiled, so neither the command nor any `arkvm_*` symbol exists.
  Upstream `ark_vm` is synced by version (now 0.1.0, the M5 hot path; `vm info` self-reports the
  source commit). It is a **logical sandbox, not a hardware one** -- see
  [the integration page](docs/ark_vm虚拟化应用接入.en.md). Off by default
- **Kernel decoupled from silicon**: an RT-Thread-style layering where the kernel has zero chip
  dependencies, so a port touches only `board/`

## Examples

Every project under `example/stm32f427/` builds with `UV4 -r`, flashes with `-f`, and runs its own
board self-test:

| Project | Kind | What it demonstrates |
|---|---|---|
| `kernel/ARKRTOS_TEST` | Kernel | The kernel itself (the one running on the board) |
| `app_sdk/APP_DEMO` | App | Eight sections of full self-tests: tasks / events / semaphores / mutexes / message queues / soft timers / heap and pthread / FPU |
| `app_sdk/POSIX_DEMO` | App | A C program written for Linux or Windows, compiled as-is |
| `app_sdk/FS_DEMO` | App | File POSIX calls routed into VFS / littlefs |
| `app_sdk/SOCKET_DEMO` | App | POSIX socket / select on the lwIP loopback netif |
| `app_sdk/HELLO_APP` / `HELLO_MINI` | App / mini app | The smallest standard C program: `#include <stdio.h>` + `printf("Hello, World!\n")` + `return 0`; the same source builds either way |
| `app_sdk/MINI_DEMO` | Mini app | Loaded from the file system into RAM, both memory blocks returned on exit |
| `app_sdk/SEAMLESS_V1` / `SEAMLESS_V2` | Mini apps | Handing a control loop over while running (seamless upgrade), see [Seamless upgrade](docs/无缝升级例程.md) |
| `app_sdk/BLED_APP` + `driver_sdk/BLED_DRV` | App + standalone driver | End-to-end example where three firmwares share no addresses, see `BLUE_LED_E2E_README.md` |
| `app_sdk/APP_BAD` | App | A deliberately broken image: crash accounting and the three-strikes rule |
| `app_sdk/APP_BADBEAT` | App | A deliberately heartbeat-violating image: promises a beat every 1 s but stays silent for 3 s per round, until `held=heartbeat` |
| `app_sdk/SBUF_DEMO` | App | Stream/message buffers through the unprivileged channel: 33 checks, all pass (SVC 0x1F) |
| `driver_sdk/DRV_DEMO` | Driver | Driver skeleton on the same install channel as an app: `--type driver` -> `.svcapp` -> `install` |
| `example/stm32f401/kernel/ARKRTOS_TEST` | Kernel | What a chip change costs (only `board/` and the board partition header) |

## Supported CPU architectures

| Architecture | FPU | MPU | Port status |
|---|---|---|---|
| Cortex-M3 | - | Yes | Implemented |
| Cortex-M4 | Yes | Yes | Implemented (recommended) |
| Cortex-M7 | Yes | Yes | Implemented (reuses the M4 port conventions) |
| RISC-V (RV32) | Per core | PMP | Implemented (`rv32imac`, runs on QEMU `virt`): M-mode kernel + U-mode PMP isolation |
| LoongArch64 | Per core | TLB / static entries | Implemented (runs on QEMU `virt`): PLV0 kernel + PLV3 user mode |
| LoongArch32 | Per core | TLB / address windows | **MCU tier** (PLV0, no paging, no user mode; LA32 ships as MCU silicon only): runs on the locally built `qemu-system-loongarch32` (machine `ls3a5k32`), see docs/QEMU模拟器移植与验证.md section 6.1) |

> **No board at hand?** The RV32 and LA64 ports run the full feature set on QEMU (commands and
> measured readings: docs/QEMU模拟器移植与验证.md). The virtualised app also has readings on both targets
> (`vm info` reports `ark_vm 0.1.0 (2f3b41a) guest-abi=1`, see [the integration page](docs/ark_vm虚拟化应用接入.en.md) section 12).
> The ARM family is on a simulator too: `mps2-an386`
> (Cortex-M4) produces readings for tick, task switching, SVC time and semaphore hand-off (verdict
> `arm_cortex_m4_runs_on_qemu`, section 12 of that document), but that is the **minimal tier** --
> FPU / MPU / privilege levels and FS / SHELL / LOG / SMP are all explicitly off, so it is **not** a
> verification of the MPU, and it is not comparable to the RV32/LA64 full builds. Cortex-M3 is not
> verified: its context switch exists only in Keil assembly and no armclang is involved on that path here.
>
> **LA32 is supported at the MCU tier** (ruling 2026-12-02): only MCU-class LA32 silicon exists (none
> with an MMU), so LA32 runs PLV0 with no paging and no privilege separation. Upstream ships no
> Windows LA32 emulator, so this machine built one with MSYS2 + mingw64 (`qemu-system-loongarch32`,
> source gitee `loongson-edu/la32r-QEMU`, machine `ls3a5k32`), and tick / wakeup / storage stack /
> Shell all have run readings; build steps and readings are in sections 6.1.4 / 6.1.5 of that
> document. What is still missing is a **real LA32 board** (timing conclusions hold only inside the emulator).
>
> **SMP** on LA64 (all measured on QEMU `-smp 2`): secondary bring-up, IPI path, per-core scheduling
> (AMP - one global scheduler, tasks migrated explicitly by `arkrtos_smp_sched_task_to()`), AMP load
> balancing, the main-core IPI receive path (R1), secondary paging (R2), cross-core shared VA (R3)
> and cross-core TLB invalidation with acknowledgement (R4).
> R3 means a secondary installs the task's space window into its own TLB before switching to it
> (proved by an indexed read-back), sets the restore privilege from the frame's own return address,
> and both cores read/write the same physical frame through the same window VA (reading
> `[shva] win inst=1 rc=0 space=0` / `ack=1 core1=1 data=0x00001235` / `result=ok`).
> R4 publishes a request by `seq` and waits for **the target core to write `ack` equal to that
> `seq`** (a counter written by the target, not an initiator spin count); the target, inside the IPI,
> does "drop old -> rebuild from the ledger -> indexed read-back proof" and records skips and
> failures honestly. Readings `[sd] pos rc=0 dack=1 dinval=1` / negative control
> `[sd] neg rc=-2 dack=0` (target saw it and refused to ack) / `[sd] result=ok`; default build zero
> footprint, byte-identical to the R3 baseline. The defect really fixed this round: the secondary
> trap entry used to enter C **on the interrupted task's stack**, which may live in the very window VA
> being invalidated, so the first store died with a refill and the ack never came; following the Linux
> convention the **trap entry now always switches to this core's Trap stack** (which also grew from
> 4 KB to 8 KB).
> R1-R4 are only four of the five prerequisites for TLB shootdown; **R5 (silicon) is not done**, so
> **shootdown still counts only as "demonstrated on QEMU" and must not be announced as supported**:
> method-wise it wakes the target to drop by VA and rebuild from the ledger, one request slot per
> core, one contiguous range per request, no batching, no fine-grained page range, and races and
> coherence have not been verified on real hardware. It also proves "the request was processed and
> acknowledged", **not "the stale entry really disappeared"** (`tlbsrch` and MTLB `tlbrd` are
> unusable on QEMU, see section 9.12.4). A task on a secondary still may not call kernel APIs (SVC
> there is a fatal stop), so none of this is symmetric multiprocessing. See
> docs/QEMU模拟器移植与验证.en.md sections 9.10-9.13.

### The architecture abstraction layer

Between the kernel and an instruction set there is exactly one contract, and it is confined to two
headers: `kernelsrc/include/arkrtos_arch.h` (architecture description and derived capabilities) and
`arkrtos_hal.h` (port interface declarations).

1. **Two-level architecture description**: `ARKRTOS_ARCH_FAMILY_xxx` (family) plus `ARKRTOS_CPU_CORE_xxx`
   (core), selected by `ARKRTOS_ARCH_CORE` or the older `ARKRTOS_CPU_ARCH`. Capability defaults such as
   FPU, MPU, privilege levels and SVC-number width are derived from the core automatically.
2. **Opaque system-call context**: the kernel's `SVC_Server(void *)` touches the call number,
   arguments and return value only through `ARKRTOS_SVC_NUM`, `ARKRTOS_SVC_ARG` and `ARKRTOS_SVC_RET`.
   The stack frame layout belongs to the port layer - Cortex-M uses the hardware-stacked frame,
   RISC-V and LoongArch use their own trap frames.
3. **Three context-switch entry points**: `arkrtos_port_stack_init()` (prepare a stack frame),
   `arkrtos_port_switch_task()` (trigger a switch) and `arkrtos_port_enter_idle()` (start the first context).
4. **One description of memory protection**: `arkrtos_arch_mpu_t` (`region_base` / `region_attr`, two
   groups of registers) carries a task's isolation context. Cortex-M maps it to `RBAR/RASR`, RISC-V to
   `pmpaddr/pmpcfg`, LoongArch to TLB or address windows. The kernel never sees the mechanism.
5. **Stateful critical sections**: `arkrtos_port_enter_critical()` / `exit_critical()` save and restore
   the interrupt state and nest correctly, covering architectures that must preserve `mstatus.MIE`
   (RISC-V) or `CRMD.IE` (LoongArch).
6. **One naming for clocks**: `arkrtos_port_get_timer_counter()` / `get_timer_reload()` hide the
   difference between SysTick, `mtime` and a constant-rate timer.

Adding an architecture means implementing those interfaces under
`kernelsrc/port/<family>/<core>/` with **no change to kernel sources**. The full procedure and the
acceptance checklist are in the [port layer notes](kernelsrc/port/README.md).

## Repository layout

```
ARKRTOS/
├── kernelsrc/                      # kernel sources (zero chip dependencies)
│   ├── include/                    # kernel headers
│   │   ├── arkrtos.h                 # application API
│   │   ├── arkrtos_arch.h            # architecture layer (family/core/capabilities/MPU context)
│   │   ├── arkrtos_config.h          # central configuration (overridable per board)
│   │   ├── arkrtos_port.h            # hardware abstraction interface (declarations only)
│   │   ├── arkrtos_types.h           # base types
│   │   └── ...                     # other internal kernel headers
│   ├── src/                        # kernel sources (plain C, no hardware access)
│   │   ├── arkrtos_init.c            # startup and initialisation
│   │   ├── arkrtos_task.c            # scheduling + SVC dispatch
│   │   ├── arkrtos_event.c           # events
│   │   ├── arkrtos_fifo.c            # FIFO ring buffers
│   │   ├── arkrtos_dev.c             # device driver framework
│   │   └── arkrtos_cfg.c             # task configuration loading
│   ├── app/                        # application template
│   ├── sdk/                        # SDK packages
│   │   ├── app_sdk/                # application SDK
│   │   ├── driver_sdk/             # driver SDK
│   │   └── posix/                  # POSIX / Windows compatibility layer (see its README)
│   ├── shell/                      # kernel console (ark-shell plus a Ark RTOS platform layer)
│   └── components/                 # optional components
│
├── board/                          # board port layer (chip dependent)
│   └── stm32f427/                  # STM32F427 example port
│       ├── arkrtos_board.c           # port interfaces + interrupt entry points + on-board devices
│       ├── arkrtos_board_config.h    # board configuration overrides (clock, memory addresses)
│       ├── drvuart.c/h             # UART driver (HAL based)
│       └── drvled.c/h              # LED driver (HAL based)
│
├── kernelsrc/port/                 # CPU port layer: port/<family>/<core>/
│   ├── README.md                   # port layer notes and a guide to adding an architecture
│   ├── arm/cortex-m3/              # Cortex-M3 (no FPU)
│   └── arm/cortex-m4/              # Cortex-M4
│       ├── arkrtos_context.S         # PendSV context switch assembly (FPU registers included)
│       └── arkrtos_port.c            # SVC context / stack frame / critical section / timer / MPU
│
├── tools/                          # host tools (gen_scatter / pack_app / arkrtos_layout / gen_api_doc)
├── docs/                           # documentation, index in docs/README.md
└── example/                        # example projects
    └── stm32f427/                  # MDK projects
```

**Decoupling rules:**

- `kernelsrc/` is the pure kernel: no chip headers, no direct register access
- `board/` is chip dependent; porting to a new chip means creating `board/<chip>/`
- `arkrtos_port.h` and `arkrtos_hal.h` are the only coupling points between kernel and hardware, and they
  contain declarations only
- `arkrtos_arch.h` describes architectures and derives capabilities; a new architecture only implements
  interfaces under `port/<family>/<core>/`, leaving the kernel untouched

## System architecture

```
┌──────────────────────────────────────────────────────────────────────┐
│                  User layer (Unprivileged)                            │
│  ┌──────────────┐  ┌──────────────┐  ┌──────────────┐               │
│  │  App Task1   │  │  App Task2   │  │  App TaskN   │               │
│  │  (arkrtos.h)   │  │  (arkrtos.h)   │  │  (arkrtos.h)   │               │
│  └──────┬───────┘  └──────┬───────┘  └──────┬───────┘               │
│         │  SVC 0x10~0x1E  │                 │                        │
├─────────┼─────────────────┼─────────────────┼────────────────────────┤
│         └─────────────────┼─────────────────┘                        │
│           Kernel kernelsrc/ (zero chip dependencies)                  │
│  ┌──────────────┐  ┌──────────────┐  ┌──────────────┐               │
│  │  Scheduler   │  │   Events     │  │   Devices    │               │
│  └──────────────┘  └──────────────┘  └──────────────┘               │
│  ┌──────────────┐  ┌──────────────┐                                  │
│  │  FIFO        │  │  Config load │                                  │
│  └──────────────┘  └──────────────┘                                  │
├──────────────────────────────────────────────────────────────────────┤
│        arkrtos_port.h (hardware abstraction, declarations only)         │
├──────────────────────────────────────────────────────────────────────┤
│        board/<chip>/ (board port layer)                                │
│   arkrtos_board.c / arkrtos_mpu.c / drivers / interrupt entry points      │
└──────────────────────────────────────────────────────────────────────┘
```

## Application API

Including `arkrtos.h` makes every operating-system call available; each call traps into kernel mode
through an SVC instruction.

### Timeout semantics (one rule for every blocking call)

The waiting calls of events, semaphores, mutexes and message queues share a single `timeout_ms`
convention, the same one FreeRTOS, RT-Thread and Zephyr use:

| Value | Meaning |
|---|---|
| `timeout_ms == 0` | Do not wait: try once and return a timeout immediately if the condition is not met |
| `timeout_ms > 0` | Wait at most `timeout_ms` milliseconds |
| `timeout_ms < 0` | Wait forever, until the condition is met |

```c
arkrtos_mutex_lock(mtx, -1);   /* wait forever (preferred: the intent is visible) */
arkrtos_mutex_lock(mtx, 0);    /* try once, return a timeout if not available */
```

> Early versions treated 0 as "wait forever", which is the opposite of mainstream RTOS practice and
> was inconsistent between the three families of calls in the same header. The convention above is now
> uniform, and every call site in the repository spells out `-1` explicitly.

### Task management

| API | Description |
|---|---|
| `arkrtos_task_wait(ms)` | Sleep for the given number of milliseconds (scheduling) |
| `arkrtos_task_wait_period()` | Wait for the end of the current period |
| `arkrtos_task_delay(us)` | Microsecond busy-wait |
| `arkrtos_task_kill()` | Terminate the current task |

### Device operations

| API | Description |
|---|---|
| `arkrtos_dev_open(name, param)` | Open a device, returning a handle |
| `arkrtos_dev_close(handle)` | Close a device and release the handle |
| `arkrtos_dev_read(handle, buf, len)` | Read from a device |
| `arkrtos_dev_write(handle, buf, len)` | Write to a device |
| `arkrtos_dev_ctrl(handle, code, value)` | Device control command |

### Events and system information

| API | Description |
|---|---|
| `arkrtos_event_create(name)` | Create a named event |
| `arkrtos_event_wait(handle, timeout)` | Wait for an event (with timeout) |
| `arkrtos_event_set(handle)` | Signal an event |
| `arkrtos_get_time_ms()` | System uptime in milliseconds |
| `arkrtos_get_cpu_usage()` | CPU idle ratio |

### Semaphores and mutexes

| API | Description |
|---|---|
| `arkrtos_sem_create(name, init)` | Create a counting semaphore |
| `arkrtos_sem_wait(handle, timeout)` | Wait on a semaphore |
| `arkrtos_sem_post(handle)` | Post a semaphore |
| `arkrtos_sem_delete(handle)` | Delete a semaphore |
| `arkrtos_mutex_create(name)` | Create a mutex |
| `arkrtos_mutex_lock(handle, timeout)` | Lock (priority inheritance supported) |
| `arkrtos_mutex_unlock(handle)` | Unlock (owner only) |
| `arkrtos_mutex_delete(handle)` | Delete a mutex |

### Message queues (SVC 0x16)

| API | Description |
|---|---|
| `arkrtos_mq_create(name)` | Create a queue (depth `ARKRTOS_MQ_DEPTH`, message up to `ARKRTOS_MQ_MSG_WORDS` words) |
| `arkrtos_mq_send(h, buf, len_words, timeout)` | Send a message of `len_words` words (1..`ARKRTOS_MQ_MSG_WORDS`; copy semantics, blocks with timeout when full) |
| `arkrtos_mq_recv(h, buf, len_words, timeout)` | Receive a message into a caller buffer of `len_words` words (blocks with timeout when empty) |
| `arkrtos_mq_delete(h)` | Delete a queue |

**Messages are variable length**: the caller states `len_words`, the kernel copies exactly that many
words, zero-fills the rest of the slot and records the real length inside the slot. `len_words` must
not exceed the receiver buffer capacity - **the caller buffer is a hard boundary**.

Return values: `arkrtos_mq_send` returns 0 on success and a negative value on timeout or error;
`arkrtos_mq_recv` returns the **number of words actually received** (>0), or a negative value on timeout
or error.

### Soft timers (SVC 0x17)

| API | Description |
|---|---|
| `arkrtos_timer_create(name)` | Create a timer |
| `arkrtos_timer_start(h, period_ms, mode, cb, arg)` | Start it; mode selects one-shot or periodic |
| `arkrtos_timer_stop(h)` | Stop it |
| `arkrtos_timer_delete(h)` | Delete it |

Expiry callbacks always run in the context of the kernel's timer service task (priority
`ARKRTOS_TIMER_TASK_PRI`). The tick interrupt only counts down and wakes the service task, so user
callbacks never execute in an interrupt and SVC privilege separation stays intact.

### Task diagnostics and fault recovery (SVC 0x11 / 0x12 extensions)

| API | Description |
|---|---|
| `arkrtos_task_status_get(task_id)` | Query task state (READY/WAIT/RUNNING/INVALID) |
| `arkrtos_task_recover_req(task_id)` | Request task recovery (two-phase: rebuild the stack frame, then reschedule) |
| `arkrtos_fault_record_count()` | Number of fault records |
| `arkrtos_fault_record_read(index, out3)` | Read record `index` (type / task id / tick) |

HardFaults and stack overflows automatically write into a fault ring buffer (capacity
`ARKRTOS_FAULT_RECORD_NUM`, oldest overwritten when full). With `ARKRTOS_USE_FAULT_RECOVER` enabled, a
faulting task is rebuilt and resumes instead of losing its slot forever.

### Thread service (SVC 0x1B)

Apps and drivers create threads **inside their own RAM window**. A thread needs a TCB and a scheduler
slot, which only the kernel owns, so this is the only way to create one:

| API | Description |
|---|---|
| `arkrtos_thread_create(entry, stack, stack_size, priority, period_ms)` | Create a thread, returning a task id (>0); `period_ms=0` is event driven, >0 is periodic |
| `arkrtos_thread_self()` | The current task id (>0) |
| `arkrtos_thread_exit()` | End the current thread, never returning |

Creation performs two boundary checks and refuses rather than silently accepting:

1. **The entry point must lie inside the caller's own firmware window**;
2. **The whole stack must lie inside the caller's own RAM window** (the kernel never allocates a stack
   for someone else and never lets one cross windows).

`priority` ranges over 1..254; `255` is the scheduler's "no candidate" sentinel and is explicitly
rejected.

If you would rather not call this directly, `kernelsrc/sdk/posix/` provides a POSIX / Windows
compatibility layer so `pthread_create` or `CreateThread` style code works; see
[POSIX与Windows兼容层说明.md](docs/POSIX与Windows兼容层说明.md).

### Interrupt-safe API (called directly from privileged context, no SVC)

| API | Description |
|---|---|
| `arkrtos_sem_post_from_isr(h)` | Post a semaphore from an ISR (wakes a task, does not switch) |
| `arkrtos_event_set_from_isr(h)` | Signal an event from an ISR |
| `arkrtos_mq_send_from_isr(h, buf, len)` | Send a message from an ISR (returns -1 when full) |

## Driver development

Ark RTOS delivers drivers in three forms. **The headline feature is that a driver travels the exact
same install channel as an app**: a driver is just a `.svcapp` with `type = driver`, installed with
the same command into the same image pool, and the kernel routes it to a driver slot by the type in
the image header.

| Form | How it is built | Deployment | Where it fits |
|---|---|---|---|
| Built-in driver | Compiled with the kernel | Same firmware as the kernel | Fixed on-board peripherals |
| **Pool-installed driver** | **Built on its own + `pack_app.py --type driver`** | **Serial `install` into the unified image pool, same `.svcapp` envelope as an app** | **Drivers shipped with an app, installed/uninstalled/upgraded** |
| **Standalone driver** | **Built as its own .bin/.hex** | **Flashed into a dedicated ROM partition** | **Drivers that are hot-swapped or upgraded independently** |

```bash
# The only difference from packing an app is --type driver (type = 2 in the image)
python tools/pack_app.py --project example/stm32f427/driver_sdk/DRV_DEMO/MDK-ARM/drv_demo.uvprojx \
    --type driver --name DRV_DEMO --out build/DRV_DEMO/DRV_DEMO.svcapp
# On the board type install to open the receive window (install <slot> in fixed mode),
# then send the file as-is. Check with drv list: a type=drv slot record must appear.
```

### Standalone drivers (external driver)

A standalone driver is a firmware with **its own startup code, its own scatter file and its own link
step**, flashed into ROM/RAM partitions outside the kernel. The kernel registers the partition entry
as a task and schedules it; the driver runs unprivileged and registers its device with the kernel
through SVC `0x14`. Once registered, **any app - built-in or standalone - can open it by device name**
without knowing the implementation or the address.

```
┌─────────────────────┐   ┌─────────────────────┐   ┌─────────────────────┐
│   Kernel firmware   │   │  Standalone driver  │   │  Standalone app     │
│   (ROM partition 0) │   │   BLED (part. 1)    │   │   (ROM partition 2) │
│                     │   │                     │   │                     │
│ Scheduler/devices   │   │  DrvMain()          │   │  main()             │
│         ▲           │   │   ├ register "BLED" │   │   ├ open("BLED")    │
│         │ SVC 0x14  │?──┼───┘ (arkrtos_drv_     │   │   └ write(...)      │
│         │ register  │   │      register)      │   │         │           │
│         │           │   │                     │   │         │ SVC 0x10  │
│         └───────────┼───┼─────────────────────┼───┼─────────┘ device IO │
│      the kernel dispatches by function pointer; no firmware knows any address │
└─────────────────────┘   └─────────────────────┘   └─────────────────────┘
```

A driver developer includes `arkrtos_driver_sdk.h`, implements the `arkrtos_dev_drv_t` interface and
registers it in `DrvMain()`:

```c
#include "arkrtos_driver_sdk.h"

/* 1. implement the five standard device entry points */
static arkrtos_dev_drv_t bled_drv = {
    bled_drv_open,
    bled_drv_close,
    bled_drv_read,
    bled_drv_write,
    bled_drv_ctrl
};

/* 2. standalone firmware entry: registering the name is all an app needs */
void DrvMain(void)
{
    arkrtos_drv_register("BLED", &bled_drv, 0);   /* SVC 0x14 registers with the kernel */

    while(1)
    {
        arkrtos_task_wait(1000);   /* stay resident for background work, or just return */
    }
}
```

The application side does not care whether the driver is built in or standalone; it uses the name:

```c
int32 h = arkrtos_dev_open("BLED", 0);   /* the kernel looks it up and routes to the driver */
int32 on = 1;
arkrtos_dev_write(h, &on, 1);            /* light the blue LED */
```

> **Notes for standalone drivers**
> 1. The startup assembly must go through the C library entry `__main` so that `.data` is copied and
>    `.bss` is cleared. Otherwise the `bled_drv` function-pointer table holds random values and the
>    first call after registration HardFaults.
> 2. The ROM/RAM partitions of driver, application and kernel firmware must not overlap (each one's
>    scatter file states them).
> 3. Under MPU isolation a standalone driver that touches peripheral registers directly needs the
>    kernel to grant that peripheral region.
>
> A complete runnable example is `example/stm32f427/driver_sdk/BLED_DRV/` (driver) with
> `example/stm32f427/app_sdk/BLED_APP/` (application); the end-to-end write-up is
> `example/stm32f427/BLUE_LED_E2E_README.md`.

## Kernel configuration

All configuration lives in `arkrtos_config.h`, and chip-dependent values can be overridden by the board
configuration file.

| Parameter | Default | Description |
|---|---|---|
| `ARKRTOS_CPU_ARCH` | Derived from the arch header (`ARKRTOS_ARCH_CORTEX_M4` on this board) | CPU architecture selection |
| `ARKRTOS_USE_FPU` | Derived, 1 on this board | Floating-point unit |
| `ARKRTOS_USE_MPU` | Derived, 1 on this board | MPU protection. On Cortex-M4 it defaults to `ARKRTOS_ARCH_HAS_MPU` and is never explicitly disabled anywhere in the tree; mechanism and board verification in [docs/内存保护与App越权验证.md](docs/内存保护与App越权验证.md) |
| `ARKRTOS_USE_PRIV` | Requires `ARKRTOS_USE_MPU`, 1 here | Privilege separation. With `ARKRTOS_USE_MPU == 1` it becomes 1 automatically: app tasks are unprivileged (`CONTROL.nPRIV = 1`), kernel tasks stay privileged |
| `ARKRTOS_TASK_MAX_NUM` | 32 | Total task table capacity (static TCB array). The default is **derived from the partition** (`ARKRTOS_TASK_NEED_MIN + 8`) in **section 9 of `config/arkrtos_partition.h`**, next to the partition strategy - see "Task capacity layering" |
| `ARKRTOS_TASK_TABLE_RAM_MAX` | 12288 | RAM budget for the TCB array in bytes, **fixed at 12 KB and not derived**; a guard assertion compares `sizeof(arkrtos_task_table)` and fails the build when exceeded |
| `ARKRTOS_TICK_PERIOD_US` | 500 | Tick period in microseconds |
| `ARKRTOS_EVENT_NUM` | 10 | Number of event objects |
| `ARKRTOS_MAX_EVENT_WAITERS` | 4 | Waiters per event |
| `ARKRTOS_SEM_NUM` / `ARKRTOS_MTX_NUM` | 8 / 8 | Semaphore / mutex objects |
| `ARKRTOS_MAX_SYNC_WAITERS` | 4 | Waiters per semaphore or mutex |
| `ARKRTOS_DEV_MAX_NUM` | 8 | Maximum number of devices |
| `ARKRTOS_USE_SPINLOCK` | 1 | Spinlocks (arkrtos_spin.h) |
| `ARKRTOS_USE_SCHED_LOCK` | 1 | User-mode scheduler lock (SVC 0x11 sub-commands 7-9) |
| `ARKRTOS_USE_STACK_USAGE` | 1 | Task stack peak-usage statistics |
| `ARKRTOS_STACK_FILL_PATTERN` | 0xcdcdcdcd | Stack painting pattern for watermarks |
| `ARKRTOS_USE_CPU_LOAD` | 1 | CPU load accounting |
| `ARKRTOS_USE_STACK_CHECK` | 1 | Stack overflow detection |
| `ARKRTOS_SHARE_MEM_ADDR` / `ARKRTOS_SHARE_MEM_SIZE` | - | **Removed**: shared memory is placed by `SHARE_RAM_BASE` / `SHARE_RAM_SIZE` in `config/arkrtos_partition.h` |
| `ARKRTOS_SYSTEM_CLOCK_HZ` | - | **Removed**: the kernel reads CMSIS `SystemCoreClock` (valid after the board's clock init); there is no compile-time frequency macro |
| `ARKRTOS_USE_MQ` / `ARKRTOS_MQ_NUM` | 1 / 8 | Message queues, on/off and count |
| `ARKRTOS_MQ_DEPTH` / `ARKRTOS_MQ_MSG_WORDS` | 8 / 4 | Queue depth and maximum message length in words |
| `ARKRTOS_USE_TIMER` / `ARKRTOS_TIMER_NUM` | 1 / 8 | Soft timers, on/off and count |
| `ARKRTOS_TIMER_TASK_PRI` | 200 | Timer service task priority |
| `ARKRTOS_TIMER_TASK_STACK_WORDS` | 96 | Timer service task stack in words |
| `ARKRTOS_USE_FAULT_RECOVER` | 1 | Automatic task fault recovery |
| `ARKRTOS_FAULT_RECORD_NUM` | 8 | Fault ring buffer capacity |
| `ARKRTOS_USE_STACK_CHECK` / `ARKRTOS_STACK_END_FLAG` | 1 / 0xed01 | Stack overflow detection and its guard word |

Every configuration macro is wrapped in `#ifndef`, and the board configuration is loaded before
`arkrtos_config.h`, so **overriding at board level is the only entry point** and `kernelsrc/` never needs
editing.

### Partition and image strategy switches (`config/arkrtos_partition.h`)

Addresses and partition layout are defined exactly once in `config/arkrtos_partition.h`; everything else
is derived. Scatter files are generated by `tools/gen_scatter.py` and are build products - **do not
edit them by hand**. The switches that change runtime behaviour:

| Macro | Default in `config/` | Description |
|---|---|---|
| `APP_AUTO_START` / `DRIVER_AUTO_START` | 1 | **Only affects the raw-image path** (an image flashed straight from Keil has no image header and therefore no autostart flag of its own). For `.svcapp` images autostart comes from the header `flags` field and can be overridden per slot in the on-device configuration region |
| `APP_ALLOW_RAW_IMAGE` | 0 | Whether raw images (firmware flashed into the pool without a header) are claimed. The compile-time default is 0 and the F427 board sets it to 1; **the `RAW_ALLOW` bit of the on-device configuration `flags` must also be set at runtime** - both must hold |
| `APP_CRASH_RESTART_MAX` | 3 | Consecutive crash-restart limit for apps and drivers; reaching it disables the image. 0 means unlimited |
| `INSTALLER_ENABLE` | 1 | The in-kernel installer module (uses ttyS0); set to 0 when installing over serial is not wanted |
| `SHELL_ENABLE` | 1 | The kernel shell console (ark-shell, uses `SHELL_DEV_NAME`); when 1 the resident installer task is not registered and installation is driven by the one-shot `install` command |
| `INSTALLER_FIXED_SLOT` | -1 | Target slot for the resident installer in fixed-slot mode (configuration slot index). `-1` means unspecified, and the resident task then rejects every frame. Setting it to N stops any image running in that slot at boot, erases the whole slot, and then accepts exactly one frame - reboot to install again |
| Image header `flags` | 0x1 | Per-slot autostart bit, written at packaging time by `tools/pack_app.py --autostart / --no-autostart`; visible at runtime in the `auto` column of `app list` / `drv list` |
| `SLOT_MAX` / `ARKRTOS_CFG_SLOT_MAX` | 16 / 8 | Slot record limits (shared-table array / on-device configuration capacity). Both must be <= `ARKRTOS_SLOT_ARRAY_MAX` (16, in `arkrtos_share.h`); a compile-time assertion catches violations |
| `ARKRTOS_DEV_SLOT_MAX` / `ARKRTOS_DEV_RAM_WINDOW` | 4 / 16 KB | Development slot entries and the RAM window of each. The window index is "start unit number modulo entry count", the same formula as `dev_ram_base` in `tools/gen_scatter.py` |
| `ARKRTOS_RECLAIM_MODE` | `ARKRTOS_RECLAIM_GLOBAL` | Reclaim effort on uninstall in automatic-placement mode: compact globally, or only touch sectors that contain invalidated bytes |
| `DRIVER_TASK_STACK_SIZE` / `APP_TASK_STACK_SIZE` | 1K / 4K | Driver and app task stacks, cut from the top of **their own slot's RAM block** |

> Note: loader and app projects are **forbidden** to `#include "arkrtos_partition.h"`; the layout is
> obtained at runtime through SVC 0x18.

### Task capacity layering

The task table is a static TCB array whose capacity is fixed at build time. So that scenarios with
many user drivers and many user apps can be scaled up directly, capacity is layered into
**kernel / driver / application**, all in section 9 of `config/arkrtos_partition.h` (the same file as
the flash/RAM layout, so one cannot be changed without noticing the other):

| Macro | Default | Description |
|---|---|---|
| `ARKRTOS_TASK_MAX_NUM` | Derived (32 on this board) | Total capacity = `ARKRTOS_TASK_NEED_MIN + 8` (8 slots of dynamic headroom), tracks `SLOT_MAX` automatically |
| `ARKRTOS_TASK_MAX_KERNEL` | 8 | Reserve for kernel-owned and example static tasks |
| `ARKRTOS_TASK_PER_DRIVER` | 1 | Tasks consumed by each driver image |
| `ARKRTOS_TASK_PER_APP` | 1 | Tasks consumed by each app image |
| `ARKRTOS_TASK_NEED_MIN` | Derived | `kernel + slots x tasks per slot`, the minimum the partition strategy requires |
| `ARKRTOS_TASK_TABLE_RAM_MAX` | 12288 | RAM budget for the static TCB array in bytes; measured `sizeof(arkrtos_task_t)` is 76 bytes (MPU off) / 156 bytes (MPU on) |

The compile-time assertion `arkrtos_task_capacity_check` rejects a configuration whose capacity cannot
hold the current slot strategy, and `arkrtos_task_table_ram_check` in `arkrtos_cfg.c` checks the RAM
budget afterwards.

`arkrtos_config.h` no longer carries defaults for those two macros; it includes
`arkrtos_partition.h` instead. The board configuration still wins, because the definitions in the
partition header are wrapped in `#ifndef` and the board configuration is loaded first.

### Partitions, slots and the ABI version

Flash layout (F427, 1 MB): `BOOT(0)` -> `KERNEL(128 KB)` -> `CONFIG(128 KB, one physical sector)` ->
`IMAGE_POOL(768 KB, 6 x 128 KB units)`.

| Item | Value | Description |
|---|---|---|
| Kernel region | `KERNEL_SIZE` = 128 KB @ `0x08000000` | **Adjustable to the build result** (give the kernel more when it grows); the change is this one macro |
| Configuration region | `CONFIG_SIZE` = 128 KB @ `0x08020000` | On-device persistent configuration: installation strategy, slot table, runtime parameters, written online from the host |
| Image pool | `IMAGE_POOL_SIZE` = 768 KB @ `0x08040000`, 6 x 128 KB units | Apps and drivers **share one pool**, allocated at 1 KB granularity inside a unit |
| Slot records | `SLOT_MAX` = 16 (`ARKRTOS_CFG_SLOT_MAX` = 8) | How many images can be recorded, <= `ARKRTOS_SLOT_ARRAY_MAX` (16) |
| Development slots | `ARKRTOS_DEV_SLOT_MAX` = 4, window `ARKRTOS_DEV_RAM_WINDOW` = 16 KB | Serves only the "flash from Keil and set breakpoints" bypass; raw images never move and are not reclaimed |
| RAM pool | `SLOT_RAM_TOTAL` = 64 KB @ `0x20010000` | Buddy allocation, blocks from 1 KB to 32 KB |
| Shared-memory ABI | `ARKRTOS_PARTITION_VERSION` = **7** | The partition table, configuration region and development slot table all exchange this structure |
| Hardware compatibility id | `ARKRTOS_HW_COMPAT_ID` = **`0x42700005`** | The low 16 bits are the image compatibility generation; older `.svcapp` files are rejected by the compatibility check and must be repackaged |

**Two installation strategies, one per device**, chosen by the on-device configuration region
(compile time only supplies the fallback default):

| Strategy | Meaning |
|---|---|
| **Fixed slots** (`fixed`) | Image placement and RAM windows follow the configured slots. Uninstalling erases only that slot; nothing is compacted and no space returns to the pool. Suits "the board is handed to a customer who develops further and flashes from MDK directly" |
| **Automatic placement** (`auto`) | Installation finds the largest free run in the pool and packs at 1 KB granularity; uninstalling compacts globally or moves minimally according to `ARKRTOS_RECLAIM_MODE` |

> Two rules capture the boundary: **addresses are defined exactly once, in
> `config/arkrtos_partition.h`**, and everything else is derived; **loader and app projects are forbidden
> to include `arkrtos_partition.h`**, obtaining the layout at runtime through SVC 0x18.

The byte layout of configuration records, error codes, slot table semantics and host tooling are in
[配置区与安装策略.md](docs/配置区与安装策略.md).

## API reference

Kernel headers use Doxygen-style comments, so the reference can be generated in one command:

```bash
python tools/gen_api_doc.py          # HTML when Doxygen is present, Markdown otherwise
python tools/gen_api_doc.py --md     # force Markdown
```

- With Doxygen installed: `docs/api/html/index.html` (cross references, call graphs)
- Without Doxygen: `docs/api/Ark RTOS_API参考.md` (built-in parser, zero dependencies)

> The kernel sources mix GBK and UTF-8, so the script first writes UTF-8 copies into the system
> temporary directory and generates from those. No source file in the repository is modified;
> configuration lives in `Doxyfile` at the repository root.

## Board responsibilities: the tick entry point and the HAL millisecond base

`SysTick_Handler` belongs to the **board**; the kernel only exposes
`arkrtos_kernel_tick_handler()`. Besides feeding the kernel tick, a board that uses the STM32 HAL must
also advance the HAL's millisecond base there:

```c
void SysTick_Handler(void)
{
    /* kernel tick is 500us = 2kHz, the HAL base is 1ms = 1kHz, so tops it up every 2 ticks */
    if((arkrtos_kernel_get_tick() % (1000u / ARKRTOS_TICK_PERIOD_US)) == 0u)
    {
        HAL_IncTick();
    }

    arkrtos_kernel_tick_handler();
}
```

**Why this is mandatory**: the CubeMX-generated `SysTick_Handler` (the only caller of `HAL_IncTick()`
in the whole project) is masked out by `stm32f4xx_it.c`. Without this bridge `HAL_GetTick()` stays 0
forever and every `HAL_Delay()` waits forever, because that is exactly what it waits on. The HAL is
chip-dependent code, so the bridge can only live in `board/`, and the kernel keeps zero chip
dependencies.

## Porting

Ark RTOS ports to any ARM Cortex-M MCU by adding a chip directory under `board/`.

1. **Create the board directory**: `board/<your chip>/`
2. **Create `arkrtos_board_config.h`**: clock and memory addresses
3. **Implement `arkrtos_board.c`**: every interface declared in `arkrtos_port.h`, plus MPU operations
   (skippable on M3)
4. **Write the interrupt entry points**: `SysTick_Handler` forwards to
   `arkrtos_kernel_tick_handler()` (STM32 HAL boards must also call `HAL_IncTick()`, see above), and
   `HardFault_Handler` must hand over to the kernel fault handler instead of looping forever
5. **Port the context switch assembly**: start from
   `kernelsrc/port/arm/cortex-m4/arkrtos_context.S` (FPU handling differs between core revisions)
6. **Write the on-board drivers**: UART, LED and so on

**The key point: `kernelsrc/` needs no modification at all.**

Step-by-step instructions are in the [porting manual](kernelsrc/porting_manual.md).

## Out-of-kernel firmware (user apps and drivers)

Beyond compiling tasks into the kernel, Ark RTOS builds applications and drivers as **standalone
firmware** that is flashed into dedicated ROM partitions, scheduled by the kernel, and therefore
decoupled and independently upgradable.

Complete examples are `example/stm32f427/app_sdk/` (applications), `example/stm32f427/driver_sdk/`
(drivers) and the blue-LED end-to-end walkthrough in
`example/stm32f427/BLUE_LED_E2E_README.md`.

Integration points (details in part three of the [SDK user manual](kernelsrc/sdk/sdk_user_manual.md)):

1. The loader claims an installed image: it takes the entry point from the image header or the slot
   table, allocates the RAM block for the slot and registers the task (the entry carries the Thumb bit
   `| 1`)
2. Standalone firmware startup assembly must go through the C library entry `__main` so `.data` is
   copied and `.bss` cleared, otherwise the driver interface table holds random values and HardFaults
3. Kernel and firmware ROM/RAM partitions must not overlap

> **Installation and layout as it stands**: apps and drivers share one 768 KB image pool (F427) and
> are packed at 1 KB granularity. The installation strategy (fixed slots or automatic placement) and
> the slot table come from the **on-device configuration region**; compile time only supplies the
> fallback default.
> Tooling: `tools/arkrtos_layout.py` produces configuration records, `tools/arkrtos_cfg.py` writes them
> into the configuration region over serial, `tools/gen_scatter.py --target image --unit N` generates
> each firmware's scatter file, and `tools/pack_app.py` builds `.svcapp` images. Humans use the GUI
> `tools/arkrtos_host_gui.py` (connect / console / install / layout), automation follows
> `skills/arkrtos/SKILL.md` (see section 11 of the install and debug guide).
> The "customer flashes from MDK" path goes through the **development slot table** (raw images, no
> reclaiming).
> Full semantics in [配置区与安装策略.md](docs/配置区与安装策略.md) and
> [Ark RTOS应用安装与调试指南.md](docs/Ark RTOS应用安装与调试指南.md).

## Boot sequence

```
main()
  ├── arkrtos_port_board_init()      // early hardware init (board)
  ├── arkrtos_cfg_load()             // load the task configuration table
  ├── arkrtos_port_irq_init()        // interrupt priorities (board)
  ├── arkrtos_kernel_init()          // kernel modules (events / devices / MPU / ...)
  ├── arkrtos_port_start_timer()     // start SysTick (board)
  └── arkrtos_start_idle()           // switch to PSP, enter privileged mode
        └── WFI loop               // wait for the first task to become ready
```

## Naming conventions

Ark RTOS follows one naming scheme, in the spirit of FreeRTOS and RT-Thread:

| Category | Pattern | Examples |
|---|---|---|
| Application API | `arkrtos_<module>_<action>` | `arkrtos_task_wait()`, `arkrtos_dev_open()` |
| Internal kernel functions | `arkrtos_<module>_<action>_internal` | `arkrtos_task_wait_internal()` |
| Scheduler functions | `arkrtos_sched_<action>` | `arkrtos_sched_next()`, `arkrtos_sched_activate()` |
| Port layer functions | `arkrtos_port_<action>` | `arkrtos_port_board_init()` |
| Board implementation files | `arkrtos_board.c` | port interfaces plus interrupt entry points |
| Struct types | `arkrtos_<module>_t` | `arkrtos_task_t`, `arkrtos_fifo_t`, `arkrtos_dev_drv_t` |
| Enum constants | `ARKRTOS_<module>_<state>` | `ARKRTOS_TASK_READY`, `ARKRTOS_TASK_WAIT` |
| Macro constants | `ARKRTOS_<UPPER_DESCRIPTION>` | `ARKRTOS_FIFO_MAGIC`, `ARKRTOS_DEV_HANDLE_FLAG` |
| Configuration macros | `ARKRTOS_USE_<feature>` | `ARKRTOS_USE_FPU`, `ARKRTOS_USE_MPU` |

## Source encoding rules

- Historical sources are **GBK** so that Chinese comments stay readable in the Keil editor; modules
  added recently are **UTF-8**
- Editing a GBK file means inserting content as a **byte-level patch**; **never transcode a whole
  file**, or the Chinese comments turn into mojibake in Keil
- `*.md` documents are all UTF-8
- `tools/gen_api_doc.py` writes UTF-8 copies into the system temporary directory before running
  Doxygen, and never touches the repository

## Automated debug channel (mdkdebug MCP)

Building, flashing and on-board debugging for this project can run through an external MCP service:
[mdk_agent_mcp](https://gitee.com/xw19981010/mdk_agent_mcp.git). It wraps Keil uVision's UVSOCK/TCP
channel into a set of tools, so the loop "build -> flash -> enter debug -> run control -> read state
back" completes without anyone clicking in the Keil UI.

Capabilities available over that channel:

- Project builds: compile / full rebuild / flash, plus the combined "close old window -> build and
  flash -> reopen -> enter debug" flow
- Target inspection: memory and peripheral registers, variables and structs, CPU register banks,
  disassembly, source mapping and call stacks
- Run control: run / halt / step / reset / run to a location, software breakpoints, conditional
  breakpoints and data watchpoints
- Fault analysis: SCB fault registers and the fault site, memory map and memory search, function-level
  and sampling profilers
- Serial interaction: capture logs on the host (with incremental reads) and issue shell commands over
  the same handle
- Symbol management: switch .axf/.map symbol files at runtime, and set a global offset for symbols of
  apps that were relocated at runtime

Part of this project's board verification (kernel tick and scheduling, the install loop, uninstall and
space reclaim, image state after power loss) was carried out over that channel without any manual
clicking in Keil. Deployment, the tool list and usage examples are in that repository's README.

## Scheduler behaviour (measured trace on F427)

The structure of the scheduler (256-bit two-level bitmap ready set, PendSV pulled on demand, priority
preemption plus time slicing) is described in the [scheduler notes](docs/调度器说明.md). This section
reports **what it does on real hardware**: STM32F427VGTx @96 MHz, DAPLink (SWD, two wires, no SWO),
with kernel instrumentation events moved to the host over mdkdebug's SWD trace channel and rendered
there. 18314 raw events over 4.97 s.

> **Read the caveat first**: trace instrumentation itself costs roughly 1100-1500 cycles per PendSV
> round trip. **Only figure 7 of the third chart below (instrumentation off) may be quoted as an
> overhead figure.** The first two charts show who runs when and how regular the switching is - do not
> read their microseconds as a performance statement.

### 1. Overall: 5153 switches in 4.97 s, not one interval out of band

![Overall scheduling timeline and switch intervals](docs/img/sched-overview.png)

- **Top**: intervals of 5153 task switches over a 4.97 s window, all landing on two horizontal bands -
  10 us (a task yielding as soon as it is done) and 2000 us (one tick). Nothing falls outside the
  bands and there is no long tail.
- **Bottom**: zoomed to 21 ms, with the tick as a dashed grey line. `arkrtos_shell_task` is woken exactly
  every 2 ms and runs about 10 us before returning to `idle`; at the right edge the LED and the app
  slot arrive together and three tasks complete within a single refresh.

### 2. A single switch: two PendSV entries put the new task to work

![Single switch detail](docs/img/sched-switch-detail.png)

- **Top**: a complete `idle -> arkrtos_shell_task -> idle` stretch. The two PendSV entries cost 15.6 us
  and 14.0 us (1498 and 1341 cycles, **instrumentation on**), with the shell yielding in between
  (`ARKRTOS_TR_EV_WAIT`).
- **Bottom**: zoomed to 134 us. App task `slot5` is scheduled in and runs 72.7 us continuously, during
  which **three SVCall traps enter the kernel** - the privilege-separation path is exercised under
  real load; it finally yields through SVC and the scheduler switches back to the shell.

### 3. Distribution and A/B: the scheduler stays under 0.5% of CPU

![Statistics and optimisation A/B](docs/img/sched-stats.png)

| Item | Value (F427 @96 MHz) |
|---|---|
| Switch interval composition | 50% in the 10 us band, 50% in the 2000 us band, no samples outside them |
| CPU time share | `idle` 99.48%, `arkrtos_shell_task` 0.51%, app / driver / LED tasks together < 0.01% |
| PendSV round trip (instrumentation on) | 1682 trips, median 1347 cycles, min 679 / max 1656 |
| PendSV round trip (instrumentation off) | 710.5 cycles with a linear scan of the whole table -> **430.9** with a two-level bitmap plus per-priority lists (-39%) |
| PendSV share of CPU (instrumentation off) | 0.768% -> **0.448%** |

Figure 7 of the third chart is an A/B on the same board, the same app images and the same 3 s window,
measured with DWT window differences: after the ready set moved from "linear scan of the whole table"
to "256-bit two-level bitmap plus per-priority lists", the decision phase went from 627 to 331 cycles
(-47%) and the whole PendSV round trip dropped 39%. **Trace was off for that entire set, so it carries
no instrumentation overhead and may be quoted.** How to reproduce it (capture scripts, shell commands,
measurement conditions) is in the [scheduler notes](docs/调度器说明.md).

## Verification status

Verification stands on two layers of evidence: a **full Keil UV4 rebuild** (kernel plus four example
projects, 0 errors) and **F427 hardware** (DAPLink, SWD two wires, USART1 to host COM3).

Closed on hardware:

| Item | Evidence |
|---|---|
| Kernel tick and scheduling | A heartbeat task keeps printing (`APP_ALIVE`, `cpu=0%`); periods and timeout wake-ups behave |
| The install loop | A `.svcapp` is sent over serial, claimed by the boot scan, started from its slot |
| Driver install loop | A driver package (`--type driver`, 2164 B, `type = 2` inside) goes through the **same `install` window** into the unified pool: `install: ok, slot 1`, `drv list` shows `1 drv RUNNING`, and `pool map` lists the app and the driver side by side in one pool |
| Uninstall and space reclaim | The image is invalidated; the sector is erased only once the physical unit holding the last live slot is free, and `pool free` returns from 776244 B to 786432 B |
| Image state after power loss | After a reset the kernel still distinguishes valid installed images, invalidated ones and raw images |
| Raw-image (development slot) path | An image flashed straight into the pool is claimed, its RAM window `0x20014000` binds correctly, and it runs a ten-section self-test at boot; `app stop` puts it back to `RAW` and `app start` runs it again |
| Message queues | After the variable-length semantics and return values were corrected, `mq.send` / `mq.recv` / `mq.recv_timeout` all pass on hardware |
| POSIX / Windows compatibility layer | APP_DEMO section 9 self-tests (heap, pthread create/join/return value, mutex, empty semaphore, `usleep`, `CreateThread`/`Wait`, `strcpy_s` overflow) all report `OK` |
| On-device configuration region | `tools/arkrtos_cfg.py` `write` / `show` / `clear` all pass on hardware: 4x128 chunked download, read-back reporting `source: device config region`, a record with a bad CRC rejected by the device with the real reason, `clear` falling back to defaults. After `mode = fixed` and a reset, `pool` lists the fixed slots from the configuration and the shared partition table's `layout_mode` agrees with `cfg show` |
| F401 port | Both boards build from one source (F401 `Code=46526`) |
| 32-bit tick counter wraparound | Deliberate injection made `arkrtos_kernel_tick` start at `0xFFFFC000` and wrap: `t=` jumped from `2147478038 ms` back to a small value, the two `APP_ALIVE` lines around it are exactly 5.000 s apart, `fault` is empty and `sched` is consistent. That run exposed and fixed an inconsistency between the insertion sort on the delay list and the expiry test at the wrap point (see [docs/调度器说明.md](docs/调度器说明.md) section 2.3) |
| Concurrent VFS ports | Two writers plus a read-only third reader hammering one path: the reader must see both **complete** payloads (`vfs.conc_saw_both`); two clean boot self-tests at `pass=128 fail=0`, `sched` consistent, `fault` empty (see [docs/VFS路径命名空间.md](docs/VFS路径命名空间.md)) |
| Fixed-slot overwrite install by the resident installer (`SHELL_ENABLE=0`) | On an `INSTALLER_FIXED_SLOT=0` variant: at boot `fixed slot 0 holds a running image (slot 0): stopping it first`, then `fixed slot 0 cleared, send the file now`; overwriting no longer produces `err -4` and the image autostarts normally; a second frame in the same power cycle is cleanly refused (`one image already installed this boot: reboot before sending another one` plus `drained 1932 B of the rejected frame`) |
| Seamless upgrade while running | Two mini apps (`SEAMLESS_V1` / `SEAMLESS_V2`) hand the control loop over: V1 alone runs at 10.7 ms per iteration, V2 at 5.9 ms after taking over; handover gaps at the instant of handover of 27/31/224/407 ms (measured separately from the loading stall, already 45/64/72 ms, down from 242/381 ms); the iteration counter stays continuous (`it=994` -> `994`); the controlled variable `pv` never resets; `guard starves=0`; the number of `fault` lines is unchanged across the handover. Counter-examples: the old version cannot take control back, a version that times out releases nothing within 5000 ms, and a residual request is withdrawn (see [docs/无缝升级例程.md](docs/无缝升级例程.md)) |
| Hardware safe state on app crash (last will) | `HWSAFE_DEMO`: the app opens `led0`, lights it and declares a will (turn it off), then deliberately violates its region -> stopped by the MPU -> fault recovery kills the task; the kernel runs the will while reaping it, `hwsafe` reports `neutralized=6 last_owner=12`, `fault` goes `MEMFAULT` -> `RECOVER` x3 -> `TASKKILL` -> `APPDISABLED`, and the LED visibly goes off (two independent fresh installs, commit `c021168`) |
| Last-will channel split | `HWSAFE_DEMO 1.0.1`, two stages on hardware: `hwsafe` reports `will=1 cb=2 none=3 fail=0 handover=0`; stage 1/2 is neutralised through the will (channel B) and stage 2/2 declares no will and is neutralised by the driver callback (channel A); the LED visibly goes off in both (see [docs/App崩溃硬件安全与遗言机制.md](docs/App崩溃硬件安全与遗言机制.md) section 6) |
| Crash limit: three consecutive faults then disable, held across resets | After three faults: `CRASH:3006 slot N disabled: crash-limit, 3 consecutive faults`; after `reboot` the very first line is `CRASH: slot N held: crash-limit, 3 faults, last at tick <previous tick>`, `app list` shows `auto=no` / `INVALID` and the image no longer autostarts. It also survives a slot-index drift (1 -> 0) caused by uninstalling the low slot, and a second reboot is idempotent (before the fix it did not persist, see [docs/崩溃恢复与镜像版本把关.md](docs/崩溃恢复与镜像版本把关.md) section 1.7) |
| Placement of `install <slot>` in fixed-slot mode | `install 2` lands at `0x080A0000` and is still there after `reboot` (`RUNNING`); installing slot 1 does not disturb slot 2. Before the fix the boot scan moved the image to `0x08060000` and erased the config slot (see [docs/配置区与安装策略.md](docs/配置区与安装策略.md) section 3.2.1) |
| Soft bus (two nodes in one firmware) | `bus selftest` on F427 passes all 10 stages (`checks 56, failed 0`); `bus info` reports `ark_softbus 18c6ccf`, matching the synced copy |
| Soft bus over a physical line (QEMU) | Two QEMU LA64 instances joined over the second UART: A's heartbeat is really received (`rx topic=line/hb len=5`), the RPC reply passes a byte+1 check (`echo=ok`), and with no peer the node must fail (`result=fail (no reply)`). Not verified on real boards | [QEMU port](docs/QEMU模拟器移植与验证.en.md) section 9.14 |
| Virtualised app (two QEMU targets) | Same suite on LA64 and RV32: all 3 blobs load and both runs `exit 0`; `lx_demo` is **1762 instructions, identical every run**; `svc_demo` reports `traps=0 wakes=2` (instruction count 36117..36119 -- the spread is recorded, not hidden); the **linux stat line is byte-identical across targets** | [ark_vm integration](docs/ark_vm虚拟化应用接入.en.md) section 12 |

Still not verified on hardware, or not closed:

- **Real Ethernet traffic**: the board has no usable PHY (no PHY driver, no MDIO access, no `eth_`
  interface and no RMII pin assignment under `board/stm32f427/`). The network path runs on a loopback
  netif and has not been verified against a real link (see [docs/lwIP协议栈接入.md](docs/lwIP协议栈接入.md) section 1)
- **A mini app exiting normally takes the planned-handover path**: not obtained on Ark RTOS (this
  path has been verified on hardware on the svcrtos_nano side, see that repo's same-named document)
- **A two-node soft bus over a physical wire on a real board**: two QEMU instances joined over the
  second UART **do work** (row above), but a real board still needs a spare UART, baud-rate programming
  and hardware flow control, so **real hardware is not verified** (see [docs/soft bus](docs/软总线接入.en.md) section 8)
- **Security certification use cases**: T1-T12 **all have hardware readings** (T10 watchdog reset and
  T12 signature enforcement were closed on 2026-11-12: an unsigned image is rejected with `err -18`, a
  signed image installs and starts, and `sec` turns `images.signature` into PASS - see
  [docs/安全认证准备.md](docs/安全认证准备.md) section 8). What is left is deployment, not mechanism:
  production signing needs the real key in the build (the key never enters the repository), and the
  shell authentication and Flash option-byte read paths are still missing (same file, section 7)

The documentation index is [docs/README.md](docs/README.md).

---

## Documentation map

| I want to... | Read |
|---|---|
| Get apps and drivers debugged, installed and crash-handled | [Ark RTOS应用安装与调试指南](docs/Ark RTOS应用安装与调试指南.md) (operations manual, start here) |
| Understand installation strategies, the on-device configuration region, slots and RAM windows | [配置区与安装策略](docs/配置区与安装策略.md) |
| See the index of every document | [docs/README.md](docs/README.md) |
| Decide which features to build and resize the static limits | [Kconfig system](docs/Kconfig配置系统.md) |
| Describe what hardware the board has and let drivers bind by compatible | [Device tree](docs/设备树.md) |
| Understand the scheduler and how its cost was measured | [调度器说明](docs/调度器说明.md) |
| See how memory protection works and what an app violation does | [内存保护与App越权验证](docs/内存保护与App越权验证.md) |
| Move a C program written for Linux or Windows onto this kernel | [POSIX与Windows兼容层说明](docs/POSIX与Windows兼容层说明.md) |
| Write socket / select code | [socket与select兼容层](docs/socket与select兼容层.md) |
| Add a mini app that lives in the file system and runs on demand | [小程序设计](docs/小程序设计.md) |
| Build an upgrade that happens while running | [无缝升级例程](docs/无缝升级例程.md) |
| Keep hardware out of a dangerous state when an app crashes | [App崩溃硬件安全与遗言机制](docs/App崩溃硬件安全与遗言机制.md) |
| Let devices discover each other, publish events, call remotely and stream data (soft bus) | [软总线接入](docs/软总线接入.md) |
| Run unit tests on the board and add your own | [单元测试框架](docs/单元测试框架.md) |
| See real-time numbers and how worst-case latency is measured | [实时性与最坏延迟](docs/实时性与最坏延迟.md) |
| Check that the security baseline of this build is still intact | [安全基线自检](docs/安全基线自检.md) |
| Prepare for safety/security certification: assets, threat model, standard gaps, gap register | [安全认证准备](docs/安全认证准备.md) |
| Port to another chip | [Ark RTOS移植手册](Ark RTOS移植手册.md) |
| Look up API signatures and parameters | [api/Ark RTOS_API参考.md](docs/api/Ark RTOS_API参考.md) |
| Drive the board from an automated workflow (including AI agent workflows) | [skills/arkrtos/SKILL.md](skills/arkrtos/SKILL.md) |

## Related open-source repositories

| Repository | Relationship |
|---|---|
| [ark-rtos](https://gitee.com/xw19981010/ark-rtos) | This repository: kernel, board ports and examples |
| [svcrtos_new](https://gitee.com/xw19981010/svcrtos_new) | Predecessor project: Ark RTOS's kernel and examples are derived from it |
| [ark-shell](https://gitee.com/xw19981010/ark-shell.git) | Upstream of the kernel console (`kernelsrc/shell/` is that component plus a Ark RTOS platform layer) |
| [ark_vfs](https://gitee.com/xw19981010/ark_vfs) | Zero-dependency VFS, upstream of the file path namespace (`kernelsrc/components/ark_vfs/` is a synced copy) |
| [ark_vm](https://gitee.com/xw19981010/ark_vm) | RV32I interpreter and virtualised-app runtime, upstream (`kernelsrc/components/arkvm/` holds the synced amalgamated artifact; the version is written by `tools/sync_arkvm.py`) |
| [mdk_agent_mcp](https://gitee.com/xw19981010/mdk_agent_mcp.git) | Automated build / flash / on-board debug channel |

## Licence and version

- Licence: [MIT](LICENSE) (Copyright (c) 2026 春雫)
- Current version: **0.0.3** (preview tag `v0.0.3-preview.1`). Versions are recorded as git tags
  only; the list is at <https://gitee.com/xw19981010/ark-rtos/tags>; the numbering rules, release
  artefact list and bump criteria are in [docs/发行版与版本策略.md](docs/发行版与版本策略.md) (Chinese).
- **0.0.3 (preview)**: Kconfig became the single source of truth (project-level macros zeroed out,
  five defconfigs, a per-build header for the GCC projects), the softbus port glue layer can now be
  switched off, and the minimal build is 70.2 KB / 37.8 KB; tickless and the mempool SVC verified on
  hardware; planned handover of mini apps, A/B hot switch, crash ledger surviving reset; SVC numbers
  and return codes now named. Changes and **unverified items** are in
  [Release-0.0.3-preview.1](docs/Release-0.0.3-preview.1.md) (Chinese).
- **0.0.2**: the dynamic-installation main line completed - mini apps (a third kind of user-mode
  application living in the file system), seamless upgrade while running, socket / select on an lwIP
  loopback netif, and file POSIX; MPU violations and unprivileged FPU use verified on hardware; the
  scheduler ready set became a 256-bit two-level bitmap (-39% per PendSV round trip)
- **0.0.1**: first release with installable applications - configurable automatic-placement and
  fixed-slot modes, the graphical host tool and the in-project operations manual
- This file is English; the Chinese original is [readme.md](readme.md)

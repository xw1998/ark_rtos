# ark_vm Virtualized Applications (RV32I Interpreter)

**[简体中文](ark_vm虚拟化应用接入.md) | English([ark_vm虚拟化应用接入.en.md](ark_vm虚拟化应用接入.en.md))**

This document covers the wiring from **M2 through M4b** (`vm run --linux`):
integrating [ark_vm](https://gitee.com/xw19981010/ark_vm), an application-level RV32I
virtual machine, into Ark RTOS as a fifth application form — **virtualized
applications**.

In one sentence: **one application binary (`.arkvm`) runs on every architecture**;
the price is interpretation (slower). Isolation comes in two layers: the interpreter
checks bounds semantically (an out-of-bounds access only faults the VM), and the arena
is a static array living inside this task's memory window, so with MPU/PMP enabled the
hardware wraps it again — **a crash does not punch through into the kernel**.

## 1. Relation to the other application forms

| Form | Binaries | Isolation | Who writes it |
|---|---|---|---|
| Native app (`svcapp`) | one per arch | MPU / PMP | end users |
| Mini app | one per arch | same as app | lightweight scripted features |
| Native ELF (`exec`) | one per arch | MMU / PMP windows | end users |
| Downloadable module (`ld`) | one per arch | none (kernel mode) | kernel/driver developers |
| **`.arkvm` (this document)** | **one, cross-arch** | interpreter semantics + host MPU/PMP window | end users |

It does **not** replace any of the above: `exec` is for performance, `ld` is for calling
kernel APIs directly, `.arkvm` is for "one build, run anywhere". Each is selected by its
own Kconfig switch; any combination compiles.

## 2. Enabling it

A `menu "Application VM (ark_vm)"` menu is appended to `config/kconfig/Kconfig.features`:

| Symbol | Default | Meaning |
|---|---|---|
| `ARKRTOS_USE_ARKVM` | **n** | master switch; `depends on ARKRTOS_USE_VFS` (images are read from VFS) |
| `ARKRTOS_ARKVM_SHELL` | y | registers the `vm` command. **Deliberately has no `depends`**: it only gates one shell entry and is not coupled to the VM core; with a `depends` that is not satisfied, Kconfig forces the symbol to n and the command silently disappears |
| `ARKRTOS_ARKVM_ARENA_BYTES` | 20480 | linear arena per instance (8192..262144) |
| `ARKRTOS_ARKVM_STACK_BYTES` | 3072 | kernel stack of the VM task (guest stack lives inside the arena) |
| `ARKRTOS_ARKVM_IMAGE_MAX` | 24576 | maximum `.arkvm` file size (load buffer is static) |
| `ARKRTOS_ARKVM_TASK_PRIORITY` | 20 | VM task priority (numerically larger than shell's 14, i.e. lower priority) |
| `ARKRTOS_ARKVM_MAX` | 1 | concurrent instances (1..4) |

Regenerate the autoconf header after changing Kconfig:

```bash
python tools/kconfig/genconfig.py --defconfig config/arkrtos_defconfig \
       --out kernelsrc/include/arkrtos_autoconf.h
```

`kernelsrc/include/arkrtos_features.h` provides fallbacks
(`#ifndef ARKRTOS_USE_ARKVM → 0`), so projects that skip genconfig still compile.

## 3. Where the code lives

| File | Role |
|---|---|
| `kernelsrc/components/arkvm/arkvm_amalgam.{h,c}` | **amalgamated single file** of the ark_vm core (produced by that repo's `tools/amalgamate.py`), copied verbatim, never hand-edited |
| `kernelsrc/components/arkvm/arkrtos_arkvm.{h,c}` | slot management, static memory, the six `arkvm_port_t` callbacks, the VM task body, four shell commands |
| `kernelsrc/shell/arkrtos_shell.c` | registers the `vm` command (`need` estimate +1) |
| `example/qemu_riscv32/{Makefile,main.c}` | `USE_ARKVM=1` switch, `.arkvm`→C array blob rule, demo that writes the sample image into ramfs |
| `example/qemu_riscv32/arkvm/hello.arkvm` | sample container (9 608 B), checked in so builds do not depend on the ark_vm repo |
| `example/qemu_loongarch64/{Makefile,main.c}` | same `USE_ARKVM` switch wired into the LoongArch64 target; it **shares the very same `hello.arkvm`** as rv32 (`.arkvm` is architecture-independent — that is exactly what this proves) |

`arkrtos_arkvm.c` is entirely wrapped in `#if (ARKRTOS_USE_ARKVM == 1)`; the disabled
build gets an empty translation unit.

**Why a vendored amalgamation instead of a submodule**: when the two repositories are out
of sync, a submodule produces the worst kind of bug — "core was changed, the board still
runs the old one". The generated files are committed with the sources, and
`tools/gate.py` step 4 of the ark_vm repo (`amalgamate.py --check --self-test`) defends
against drift: out-of-sync sources, or an amalgamation that fails the unit tests
(including 41/41 instruction coverage), turns the gate red.

## 4. Port mapping (`arkvm_port_t`)

| Guest request (`a7` service) | Kernel action |
|---|---|
| `0x00` EXIT | handled in core: the task body takes the exit code, frees the slot, self-deletes |
| `0x01` WRITE / `0x02` READ | handled in core (fd=1/2 go through `console_write`) |
| `0x03` SBRK / `0x04` CLOCK_US / `0x08` VMINFO | handled in core |
| `0x05` SLEEP_US | `arkrtos_task_wait_internal((us + 999) / 1000)` |
| `0x06` YIELD | `arkrtos_task_yield_internal()` when `ARKRTOS_USE_LINUX_SCHED` is on, otherwise a no-op |
| `0x07` LOG | `ARKRTOS_CONSOLE_PRINTF("[vm] %s: %s\n", tag, msg)` |
| host range `0x10..0x3F` | always `ARKVM_ENOSYS` (time/random/file/network arrive in M3) |
| fault callback | prints `[VM] pc=… inst=… fault=… addr=… insns=…`, then kills the task |

`console_write` accumulates into a 160-byte static line buffer and calls
`arkrtos_console_puts` per line, so a guest byte does not enter the kernel log path
one byte at a time.

## 5. Usage and measured readings

```text
vm run [--linux] <path.arkvm> [args...]   start an instance (limit 1 today)
vm list                                   list instances (state / task id / exit code)
vm kill [n|task id]                       kill an instance (default: the first)
vm stat                                   slot and capacity readings (with abi=)
```

`--linux` switches the guest personality to the Linux syscall table (asm-generic rv32,
34 numbers) **at load time**; without it the guest gets ark_vm's own private ABI and the
default path stays byte-identical. Options may only appear before the path and `--` ends
the option list; everything after the path goes to the application untouched, so its own
`-x` flags are never eaten by the shell.

On QEMU `qemu_riscv32` (virt, rv32imac) with `USE_ARKVM=1`:

```text
[FS] ls /mnt/ram:
  hello.txt size=17
  hello size=9608
[ARKVM] write hello rc=0 bytes=9608
ark@arkrtos:~$ vm run /mnt/ram/hello
[VM] running /mnt/ram/hello as task 7, 9480 B image, 20480 B arena
hello, ark_vm
[VM] exit 0
TASK:4738 task 7 exits (self kill)
ark@arkrtos:~$ vm list
  no VM instance running (limit 1)
ark@arkrtos:~$ vm stat
vm stat: nothing running
```

Three negative controls:

| Input | Reading | Note |
|---|---|---|
| `vm run` | `usage: vm run <path.arkvm> [args...]` | missing argument does not claim a slot |
| `vm run /mnt/ram/nope` | `[VM] read: /mnt/ram/nope rc=-1` | VFS failure returns before registering a task |
| `vm kill` (nothing running) | `vm kill: no such instance` | no stray kill |

After a normal exit the slot is released (`vm list` / `vm stat` return to the empty
state) and the task deletes itself — no zombie VM tasks are left behind.

On QEMU `qemu_loongarch64` (virt, lp64d) with `USE_ARKVM=1`, using the path
`/mnt/ram/hello.arkvm` (reason below):

```text
[ARKVM] write hello rc=0 bytes=9608
ark@arkrtos:~$ vm list
  no VM instance running (limit 1)
ark@arkrtos:~$ vm run /mnt/ram/hello.arkvm
[VM] running /mnt/ram/hello.arkvm as task 11, 9480 B image, 20480 B arena
hello, ark_vm
[VM] exit 0
TASK:4739 task 11 exits (self kill)
ark@arkrtos:~$ vm list
  no VM instance running (limit 1)
ark@arkrtos:~$ vm stat
vm stat: nothing running
ark@arkrtos:~$ vm run
usage: vm run <path.arkvm> [args...]
```

Line-by-line against rv32: the **task id (11 vs 7) and the path** differ per platform;
everything else (`9480 B image, 20480 B arena`, `hello, ark_vm`, `[VM] exit 0`, the
`TASK:<tick> task <id> exits (self kill)` shape and all three negative controls) is
identical. In captured logs `hello, ark_vm` often lands on the same line as the shell
prompt (`ark@arkrtos:~$ hello, ark_vm`) — that is interactive tty echo interleaving, not
an output difference.

**One trap found on LA64**: that board's existing ELF demo (`elf_demo.c`) writes a
6 392 B ELF to `/mnt/ram/hello`, the same name as the VM sample. After the ELF overwrote
the image, `vm run /mnt/ram/hello` reported `[VM] not a valid .arkvm (rc=-2, 6392 B)`.
The LA64 profile therefore lands the image at `/mnt/ram/hello.arkvm` instead of touching
someone else's ELF demo; a temporary read-back probe confirmed the 9 608 B written at
boot reads back intact (`first_bad=4294967295 bad=0`).

## 6. Building

```bash
# full-feature profile (ELF / mini / softbus etc. also enabled)
make -f example/qemu_riscv32/Makefile USE_ARKVM=1 -j8
make -f example/qemu_riscv32/Makefile USE_ARKVM=1 run

# LoongArch64 target (same hello.arkvm, proving cross-architecture)
make -f example/qemu_loongarch64/Makefile USE_ARKVM=1 -j8
```

In `example/qemu_loongarch64/Makefile` the conditional block must come **after** the
`:=` definitions of `SRCS_C` and `INCLUDES` — those are immediate assignments, so any
earlier `+=` is silently overwritten (hit once during implementation; it showed up as
missing symbols at link time).

With `USE_ARKVM=1` the Makefile does three things: adds `-Ikernelsrc/components/arkvm`,
appends the two sources to `SRCS_C`, and makes `main.o` depend on the `.arkvm` blob header.

**One Windows trap**: the `python ...` line in the blob rule must end with `;`.
MinGW make 3.82 takes the CreateProcess fast path for commands without shell
metacharacters, and on machines where python lives in a directory with non-ASCII
characters the fast path cannot find it, producing
`process_begin: CreateProcess(NULL, python ...) failed` / `make (e=2)`.
The trailing semicolon hands the line to sh, which resolves `python` via PATH.

## 7. Be honest about isolation

Isolation has **two layers**, and it holds only with both:

* **Semantic layer (interpreter)**: every fetch and memory access goes through bound
  checks (`load-oob` / `store-oob` / `stack-overflow` / `illegal`); an out-of-bounds
  access only faults the VM itself. The guarantee of this layer equals interpreter
  correctness.
* **Hardware layer (window provided by the host)**: arena, stack and image buffer are
  static arrays inside this task's memory window. With `ARKRTOS_USE_MPU` (MPU/PMP
  backend) or `ARKRTOS_USE_PAGING` (TLB/PLV backend) enabled, **an interpreter bug**
  (a missed write check, a miscomputed pointer) makes the out-of-bounds access raise a
  fault, which the trap path turns into a trap code — **the crash does not punch through
  into the kernel**.
* So the accurate statement is "the interpreter is a logical sandbox, the host wraps
  another hardware window around it", not "isolation strength equals interpreter
  correctness only": the former names the interpreter's responsibility, the latter
  deletes the host's layer.
* In builds with MPU/PAGING off only the semantic layer remains and it really does
  degrade to a pure logical sandbox — that is an explicit Kconfig switch, not a hidden
  default.

Footprint (Cortex-M, see ark_vm `docs/体积与性能基线.md`): core 4.0 KB in M2/M3; after
M4 adds the Linux personality core is **7 088 B** (+2 892) and each `arkvm_vm` is
**512 B** (+24), still plus arena (20 KB default) and kernel stack (3 KB default).

## 8. Disabled build stays unchanged (measurement basis)

With `ARKRTOS_USE_ARKVM=0` (the default), compared against HEAD `9999830` built on the
same machine and day:

| Item | Result |
|---|---|
| `nm` symbol table (sorted by `type name`) | 1 293 entries, **line-by-line identical** (diff 0 lines) |
| text / data / bss | 237 280 / 144 / 627 204, **identical** |
| `.text` bytes | only 12 bytes differ, all inside the `__DATE__`/`__TIME__` string (`22:34:07` vs `22:38:39`) |

The repository does not wire `SOURCE_DATE_EPOCH`, so "byte-identical" can only be claimed
in the above sense: **no difference except the build timestamp**.

## 9. Untested items and follow-ups

| Item | Status |
|---|---|
| Matching output on `qemu_loongarch64` | **verified**: with `USE_ARKVM=1` it produces the same guest output (`hello, ark_vm` / `[VM] exit 0`) and the same three negative controls; the only differences are the task id and the image path (`/mnt/ram/hello.arkvm`). A byte-level diff must exclude those two plus `__DATE__`/`__TIME__` |
| `qemu_loongarch64` still builds with the feature off (`USE_ARKVM=0`) | **verified**: clean build passes, `arkvm` sources stay out of the compile |
| F427 / F401 hardware (including the 16 KB arena profile) | **untested**: no boards at hand |
| 100 start/stop cycles without stack/arena leaks | **not done**: only one cycle plus the empty-state check this round |
| Full 131-item `ci_gate` | **not run**: only a local build and the QEMU readings this round |

Next (M3): host-range services (time/random/file/network), multi-instance concurrency with
negative controls proving instances cannot touch each other, blocking semantics,
extended `vm stat` readings, and aligning the last-words format with the existing crash
parsers.

~~Pre-existing defect~~ **fixed (2026-12-03, see §10.4)**: the U-mode task in
`example/qemu_riscv32` (priority 12) used to hit `mcause=2` because
`arkrtos_board_putc` executed `csrrc mstatus` in U mode; the trap exit restarted it and it
triggered again — flooding the console and starving `task_fs` and the shell. It reproduced
on HEAD as well (2 294 `[PMP] fault` lines in 20 s) and was **not** introduced by ark_vm.
The §10 readings were taken with **no** temporary task removal or priority tweaks.

---

## 10. M3: service wiring and the boot self-test (2026-12-03)

### 10.1 Wiring

| Layer | Landing point | Note |
|---|---|---|
| Number range | `arkvm_svc_owns(nr)` | `0x10..0x2F` plus the single number `0x30` go to the hub; the rest still use the port callbacks |
| Instance | one per VM | `attach` after a successful load, `detach` before exit/kill; objects, fds and wait registrations never leak across instances |
| Files | `arkrtos_vfs_app_*` | open/read/close/seek/stat/unlink/mkdir; **every write returns `ARKVM_EROFS`** |
| Network | 8 callbacks set to 0 | no LwIP yet, the guest gets `ENOSYS` and degrades by capability |
| Clock | `arkrtos_kernel_tick * ARKRTOS_TICK_PERIOD_US` | 500 µs tick, microsecond resolution is enough for service timeouts |
| Blocking | service returns `-EAGAIN` | core rewinds pc, `blocks++`, sets `blocked`, calls `port->yield`; the host sees `blocked` and really sleeps 1 ms via `arkrtos_task_wait_internal(1)`; a later success counts as `wakes` |

Capacity (`arkvm_amalgam.h`, overridable per board): `MAX_OBJECTS 8`, `MAX_INST 4`,
`MAX_FD 8`, `MQ_BYTES 256`, `POOL_BLOCKS 256`.

`ark_vfs` has its own errno numbering (`-1 = NOENT`, `-2 = INVAL`, the inverse of Linux);
`arkvm_fs_err()` translates it into `ARKVM_E*` explicitly. Without that, an application
would read "file not found" as "invalid argument".

### 10.2 Boot self-test (no terminal input needed)

- `svc_demo.arkvm` (12 192 B container / 12 064 B payload) is compiled into the image and
  written to `/mnt/ram/svc_demo.arkvm` by `task_fs`;
- a new `task_vmdemo` (priority 14, 8 KB stack) sleeps 2 s, then calls
  `arkrtos_arkvm_shell_cmd(3, {"vm","run","/mnt/ram/svc_demo.arkvm"})` — the **same** path
  as typing `vm run`, not a side door;
- `[VM]` teardown now prints `[VM] stat abi=… insns=… ecalls=… traps=… blocks=… wakes=…`.
  `vm stat` needs the instance alive, but the demo exits immediately, so this line supplies
  the post-run picture.

Interactive capture was abandoned here on purpose: this host's QEMU batches piped
keystrokes into the 16550, whose FIFO is 16 deep, so a 32-character command loses exactly
half (`rx=16` observed) and never assembles. The boot self-test is deterministic and does
not depend on a terminal.

### 10.3 Readings from both targets

`qemu_riscv32` (rv32imac):

```text
[ARKVM] write svc_demo rc=0 bytes=12192
[VMDEMO] boot self-test: vm run /mnt/ram/svc_demo.arkvm
[VM] running /mnt/ram/svc_demo.arkvm as task 9, 12064 B image, 20480 B arena
[event] wait=0 bits=1
... (25 lines, identical to ark_vm tests/golden/svc_demo.txt)
[sync] mutex-destroy=0
[VM] stat abi=arkvm insns=36119 ecalls=69 traps=0 blocks=5 wakes=2
[VM] exit 0
```

`qemu_loongarch64` (lp64d):

```text
[ARKVM] write svc_demo rc=0 bytes=12192
[VMDEMO] boot self-test: vm run /mnt/ram/svc_demo.arkvm
[VM] running /mnt/ram/svc_demo.arkvm as task 7, 12064 B image, 20480 B arena
... (the same 25 lines)
[VM] stat abi=arkvm insns=36119 ecalls=69 traps=0 blocks=5 wakes=2
[VM] exit 0
```

These readings prove three things at once:

1. **One guest binary** produces line-identical output on rv32 and LA64 (`diff` 0 lines);
2. **the instruction count is bit-identical** (`insns=36119`, `ecalls=69`), so the
   interpreter has no target-specific behaviour;
3. `blocks=5 / wakes=2` are non-zero, i.e. services really returned `EAGAIN` and the VM
   really yielded and was woken again (`[sem] timeout=-110` and `[timer] wait=0` are the
   two wait kinds).

### 10.4 Two fixes made along the way

| Problem | Symptom | Fix |
|---|---|---|
| U-mode print hitting `csrrc` (**pre-existing**, reproduces on HEAD) | endless `[PMP] fault mcause=2 mtval=0x30053573`, starving FS/shell | `arkrtos_board_putc` now calls `board_putc_can_lock()`: it looks at the task table's `is_priv` (the same field the port uses for `mstatus.MPP`) and skips the critical section in U mode; inside a trap MIE is already off, so it skips there too |
| Self-test stack too small | on LA64, `[STK] task 4: stack bottom flag overwritten`, then `vm run` printed nothing | 2 KB → 8 KB (loading goes through VFS reads and console formatting) |

After the fix, `[U] round=1..5` and the three PMP negative controls appear one per round
with no flooding.

### 10.5 Untested and known issues

| Item | Status |
|---|---|
| Intermittent FS self-test failure | **known, not introduced here**: `[FS] format rc=-1 last_error=-28` (ENOSPC) about 1 run in 6; reproduced with a pristine HEAD build carrying only the same putc fix. On such a boot the blob is never written and the self-test reports `[VM] read … rc=-1`; a re-run is clean. Root cause not investigated (ram-NOR vs littlefs timing); left for a separate fix |
| Real hardware | **untested**: no boards at hand; QEMU readings cannot stand in for board timing |
| Multi-instance concurrency | **untested**: capacity is 8 objects / 4 instances / 8 fds, only a single instance was exercised |
| Network services | **not wired**: all `net_*` are 0, the guest gets `ENOSYS` |
| Console line atomicity | **pre-existing race, not introduced here**: when `arkrtos_console_lock()` spins past `ARKRTOS_CONSOLE_SPIN_LIMIT` it lets the write through (output is never dropped), so another context's log line can split a line in half. Under heavy machine load (full gate plus parallel sessions) the `linux-abi` gate occasionally reads `[sig] check 通过条数 30 != 31`; the same image passes 3/3 when run alone (all 31). Nothing is lost, the line is split. vmdemo only adds one more writer; the same image passing 3/3 alone shows it is not a guaranteed trigger |



---

## 11. M4b: `vm run --linux` (Linux personality wiring, 2026-12-04)

### 11.1 How it is wired

| Layer | Location | Note |
|---|---|---|
| Kernel side | `arkrtos_arkvm.c` | the slot gains one `abi` byte that is copied into `boot.abi`; **defaults to `ARKVM_ABI_ARKVM`**, and only an explicit `--linux` changes personality |
| Command parsing | `arkvm_cmd_run()` | only `--linux` / `--` before the path are options; an unknown option prints `vm run: unknown option '<opt>'`; everything after the path is forwarded untouched |
| Readings | `[VM] stat` and `vm stat` | both gained an `abi=arkvm|linux` column so the personality of a run is visible |
| Example | `example/qemu_riscv32/arkvm/lx_demo.arkvm` | the container of ark_vm `tests/linux/uname01` (2 368 B, 2 240 B payload), **shared by the rv32 and LA64 targets** |

The option order is deliberate: in `vm run --linux app.arkvm -v` the `-v` belongs to the
application; to hand an application an argument literally named `--linux`, write
`vm run -- app.arkvm --linux`.

### 11.2 Readings on both targets

`qemu_riscv32` (rv32imac), `USE_ARKVM=1`, boot self-test:

```text
[ARKVM] write lx_demo rc=0 bytes=2368
[VMDEMO] boot self-test: vm run --linux /mnt/ram/lx_demo.arkvm
[VM] running /mnt/ram/lx_demo.arkvm as task 9, 2240 B image, 20480 B arena
ok   uname -> 0
ok   sysname = Linux
ok   machine = riscv32
ok   uname(bad ptr) -> -EFAULT
ok   getpid -> 1
ok   gettid -> 1
ok   set_tid_address -> 1
ok   sched_yield -> 0
ok   getcwd -> "/"
ok   getcwd(1-byte buf) -> -ERANGE
PASS uname01
[VM] stat abi=linux insns=1762 ecalls=42 traps=0 blocks=0 wakes=0
[VM] exit 0
```

The same container on `qemu_loongarch64` (lp64d):

```text
[VMDEMO] boot self-test: vm run --linux /mnt/ram/lx_demo.arkvm
[VM] running /mnt/ram/lx_demo.arkvm as task 12, 2240 B image, 20480 B arena
... (the same 11 lines)
[VM] stat abi=linux insns=1762 ecalls=42 traps=0 blocks=0 wakes=0
[VM] exit 0
```

Line-by-line `diff` between the two targets: **only the task id differs (9 vs 12), 0
other lines**; `insns` and `ecalls` are bit-identical. The guest output is **byte for
byte** identical to ark_vm's `tests/golden/linux/uname01.txt` (11 lines including
`PASS uname01`).

The self-test runs `lx_demo` before `svc_demo` on purpose: the former exits in one shot
so the slot is free immediately, and the latter can then claim the single slot.

### 11.3 Not tested and known

| Item | Status |
|---|---|
| Interactive negative controls (`vm run --bogus`, `vm run --linux` without a path) | **not tested**: the QEMU UART FIFO is only 16 deep and piped input loses half of the characters (see §10.2), so the command never arrives intact. Both branches exist in code but have no run-time reading |
| The `abi=` column of `vm stat` | **not captured separately**: the `[VM] stat` teardown line uses the same ternary, and both personalities already printed `abi=linux` / `abi=arkvm` |
| Real musl static binaries | **still unsupported**: this tier is RV32I(+M) only; musl startup needs `sc.w.aqrl` (A extension) and C-extension decompression, which is a new criterion |
| Real boards | **not tested**: no board at hand |
| Application argument passthrough (`vm run --linux app a b`) | **not tested**: needs a guest that reads `argc`/`argv`, which this example does not |

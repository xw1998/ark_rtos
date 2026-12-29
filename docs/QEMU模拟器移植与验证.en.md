# QEMU emulator ports and verification

> Condensed English edition. The Chinese page (QEMU模拟器移植与验证.md) is normative: every number below is copied from it as of 2026-11-18, but if the two disagree, the Chinese page wins. This page adds no new claim and no new measurement.

> Evidence tiers used throughout:
> - **Build-only**: verified up to a linked ELF, never executed on the target.
> - **QEMU-executed**: actually run inside QEMU, with raw serial output as evidence.
> - **Not verified**: designed only; neither compiled nor run.
>
> Every "passes" in this page means **QEMU-executed**, not "should work".

## 1. Why this line exists

The main verification carrier is STM32F427 / STM32H743 hardware. When the boards are away, architecture-level changes (trap entry, context switch, syscall ABI, timers) have no landing evidence — you can only "infer correctness" by reading code, which is exactly the part hardest to self-check and most prone to silent wrong answers. QEMU gives a software target machine that **really executes instructions**: it does not verify peripheral drivers, but it does verify the most dangerous part of a port (push/pop order, `mepc` write-back, register-save completeness, timer reload, SVC argument and return paths).

So this line is positioned as **execution-level checking of the port layer**, not a replacement for the board.

## 2. Environment

### 2.1 QEMU

- Version **QEMU 9.2.3** (MSYS2 mingw-w64 build).
- Path `D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-riscv32.exe` (same directory holds `qemu-system-loongarch64.exe`).
- Source: Tsinghua MSYS2 mirror package `mingw-w64-x86_64-qemu-9.2.3-2-any.pkg.tar.zst`, about 163 dependency packages unpacked, 136+ DLLs in `bin/` at the end.
- **LA32 uses a separate binary**: neither stock QEMU 9.2.3 nor upstream ships `qemu-system-loongarch32`. Since 2026-12-02 this machine has a self-built copy (MSYS2 + mingw64 build of the Loongson-education LA32 fork) installed at `D:/AItools/qemu/la32/mingw64/bin/`, living alongside the 9.2.3 tree; build steps are in §6.1.4.

Two pitfalls while filling dependencies (you will hit them again on another machine):

1. **`libnfs-14.dll` must come from libnfs 5.0.3.** Other builds export an incomplete symbol set and QEMU dies at startup with `0xC0000139` (entry point not found).
2. **`vulkan-1.dll` is not in MSYS2's qemu dependency tree** and must be added separately.

Under Git Bash a missing DLL shows up as **exit 127 with zero output**, which looks like "command not found" and is easily misread as a bad path. Locate it by running through Python `subprocess` and reading the real return code:

| Return code (decimal) | Hex | Meaning |
|---|---|---|
| 3221225785 | 0xC0000139 | Entry point not found (wrong DLL version) |
| 3221225595 | 0xC000007B | Bitness mismatch (32/64-bit DLLs mixed) |

To find which dependency is missing: use `pefile` to diff the QEMU import table against the export tables of every DLL in `bin/`.

### 2.2 RISC-V toolchain

- Path `D:/Artchip/luban-lite-master/toolchain/bin/riscv64-unknown-elf-gcc.exe`.
- Version **Xuantie-900 V2.6.1 / GCC 10.2.0**.
- **Hard constraint: this toolchain has only three multilibs.**

  ```
  rv32imafc          / ilp32f
  rv32imafdc_xtheade / ilp32d
  rv64imafdc_zfh_xtheadc / lp64d
  ```

  There is no `rv32imac` / `ilp32` multilib, therefore:
  - **no libgcc** (it would look for a nonexistent multilib) — `-lgcc` is deliberately omitted from the link line;
  - **no libc** — every libc function used must be supplied locally (see §3.7 `libc_shim.c`);
  - **no 64-bit multiply or divide** — `__udivdi3` / `__divdi3` live in libgcc, so generating one is a link-time `undefined reference`. All time arithmetic is written as 32-bit integer expressions.

  Compiling with `-march=rv32imac -mabi=ilp32` is allowed (it only affects codegen, not multilib selection) as long as no link library is touched.

### 2.3 LoongArch toolchain

- Path `D:/LoongIDE/la64-tool/bin/loongarch64-newlib-elf-gcc.exe` (GCC 8.3.0).
- These toolchain executables are **32-bit PE**, so the i686 runtimes (`libgcc_s_dw2-1.dll` etc.) must be copied into **both `bin/` and `libexec/gcc/<target>/8.3.0/`**. With only `bin/` populated, `cc1` is a subprocess that goes through the libexec directory and you get **exit 127 / 0xC000007B / `cc1` failing silently** (the driver prints its version but a real compile produces nothing).
- LoongArch32 uses a separate toolchain: `D:/LoongIDE/la32-tool/bin/loongarch32-newlib-elf-gcc.exe` (also GCC 8.3.0), with `-march=loongarch32 -mabi=ilp32d`. It has **no runnable QEMU target** (see §6) and is used for build/link verification only.

## 3. RISC-V RV32 port (implemented, QEMU-executed)

### 3.1 Directory layout

```
kernelsrc/port/riscv/rv32imac/
    arkrtos_port.c          port implementation (interrupts, timers, atomics, stack init)
    arkrtos_context.S       context switch and trap entry
board/qemu_riscv32/
    arkrtos_board.c         16550 UART console + device init hooks
    arkrtos_board_config.h  board switches (including CHIP_* physical parameter overrides)
example/qemu_riscv32/
    main.c                  self-test program (A/B tasks + SVC path check)
    start.S                 reset entry, BSS clear, jump to main
    link.ld.in              linker script template
    gen_ldconsts.py         evaluates the partition header into a pure-numeric header
    libc_shim.c             minimal libc (printf family + memory functions)
    Makefile
```

### 3.2 Execution mode

| Item | Value | Note |
|---|---|---|
| Privilege | single **M mode** | `USE_MPU=0`, `USE_PRIV=0` |
| harts | 1 | `USE_SMP=0` |
| FPU | off | `USE_FPU=0` |
| Syscall number | **a7** | `ARKRTOS_ARCH_SVC_NUM_BITS = -1` (`ecall` has no immediate field) |

### 3.3 Trap frame: 144 bytes, 4-byte slots

`RV_FR_A0=9`, `RV_FR_A7=16`, `RV_FR_MEPC=31`, `RV_FR_MSTATUS=32`, `RV_FR_WORDS=36`. `mepc += 4` is done by the port, not by the trap entry. `mstatus` is set to `0x1880`.

### 3.4 Task switch and timer

- `start_timer = us * 10` (timebase 10 MHz).
- Interrupt-enable order matters: the CLINT `mtimecmp` reset value is 0, so enabling `MIE` before programming the comparator enters a trap immediately.
- RAM base `0x80000000`, CLINT `0x02000000`, 16550 UART at `0x10000000`.

### 3.5 Addresses and linking

- Six `CHIP_*` overrides in `board/qemu_riscv32/arkrtos_board_config.h`.
- The linker script cannot include the partition header, so `gen_ldconsts.py` evaluates it and generates `ldconsts.h` with plain numeric constants (semantics shared with the ARM scatter generation rule: addresses are defined once, in the partition header).
- Link line has no `-lgcc` and no libc.

### 3.6 Three build-time pitfalls

1. `-include arkrtos_board_config.h` must be forced into the compile so port sources see board macros.
2. `-Ikernelsrc/components/mdk_trace` is needed once trace support is vendored.
3. LittleFS trimming macros must be defined, and `-MMD -MP` must be used.

Two MinGW `make` quirks: it does not accept `/d/...` style paths, and a recipe ending without a shell metacharacter may be executed without a shell — appending `;` forces the shell path.

### 3.7 libc shim

`libc_shim.c` provides the printf family and the memory functions. It also has to provide libgcc intrinsics (`__popcountsi2`, `__bswapsi2`, …) and `strspn` / `strcspn` — see §6.8.3 for why this only surfaces when the feature set is really switched on.

### 3.8 Startup order and SVC

`start.S` clears `.bss`, runs the constructor table, then jumps to `main`. SVC numbers go through `a7`; the user-side path is verified by `svc_ok` printing all-green.

### 3.9 Measured results

```
text 46544 / data 48 / bss 22128        # with U mode + PMP + separate fault stack
text 42816 / data 48 / bss 15968        # single-M-mode build
```

Three readings from the serial output: 1000 ticks ↔ 500 ms, scheduling alternates correctly, and the SVC path prints `svc_ok` all green.

### 3.10 U mode + PMP

Four negative controls, all measured:

| Reading | Meaning |
|---|---|
| `mcause=5 mtval=0x02000000 mepc=0x8000a248 from=U task=3` | U-mode load from CLINT refused |
| printing must still succeed | the refusal is contained, the kernel keeps running |
| `ecall_u` increments 1→5 while `ecall_m` stays 1 | the U-mode ecall really arrives at the M-mode handler |
| `mcause=2 mtval=0x30046073 mepc=0x8000a21e` | U-mode privileged instruction (`mstatus` write) is illegal |

Three defects that were only found by executing:

1. **Really enabling `MIE` inside the trap handler allows nesting**, and a task silently ends up running in M mode. Located with `g_rv_ecall_u/m` counters; QEMU `-d int` identified `m_timer epc=0x800096b0`.
2. **The fault-restart path refilled the task stack**, producing a `0xcdcdcdcc` recursion: 8 frames per round, each 0xF0 = 240 B lower. Fixed with `rv_fault_enter()` plus a 256-word fault stack.
3. **U-mode privileged instructions surface as `mcause=2`**, not as a load/store fault.

Two constraints on example tasks: `arkrtos_task_delay` busy-waits and the tick only advances at ~5 Hz (18 ticks in 8 s), so real waits must use `arkrtos_task_wait`.

§3.10.4 states the boundary: **what is isolated is the privilege level, not tasks from each other.**

### 3.11 Interrupt-driven UART via PLIC

- PLIC base `0x0C000000`; enable bitmap at `+0x2000`; threshold at `+0x200000`; claim/complete at `+0x200004`.
- Claim limit is 8; no context switch inside the handler; 16550 `IER = RDA|RLS`; a `guard < 64` bound prevents an unbounded loop.
- Reading: `[R] wake=1 n=6 isr=2 rx=6 drop=0 -> hello.`
- End-to-end script `uart_irq_check.py` uses a TCP chardev with `wait=on`. Two constraints: `-kernel` must not contain a non-ASCII absolute path, and `[R]` is matched as a substring.

### 3.12 Full-feature build

- Reading `written=1024 rejected=1 erases=2`, `[FS] PASS`.
- Size `text 171296 / data 112 / bss 582672`.
- §3.12.1 random M-mode faults, root cause: `g_fs.stream.cfg` dangled. `lfs_file_opencfg` borrows the pointer and does not copy it, so `attr_count` retained `0xffffffac` (-84) from the stack; the unmasked `LFS_MKTAG` carried bit31, was decoded as a from-disk tag and dereferenced NULL, giving `mtval=0x4`. Fixed by giving LittleFS its own `g_fs.stream_cfg`. Verification went from 5 FAIL in 8 runs to 20/20 PASS.

### 3.13 Stack usage, U-12 / U-14

Soft-timer stack was 96 words = 384 B, measured 372 B (**96%** by the fill method), raised to 256 words = 1 KB (36%). `utest` stayed 13/13. Image `text 235828 / data 128 / bss 628228`, +640 B.

Same-method numbers on other ports: RV32 1024 B / 372 B = 36%, shell 3072 B / 2172 B = 70%; LA64 4096 B / 2172 B = 53%, shell 8192 B / 2700 B = 33%; LA32 (2026-12-04, self-built `qemu-system-loongarch32`) timer 320 B / 1024 B = 31%, shell **2320 B / 3072 B = 75%** over the full command chain (`help` … `log` / `stack raw`; two independent runs, identical numbers).

LA32 trap frames are 128 B on the task stack, so after one nested frame the shell still has 624 B (~4.9 frames): the "< 100% and remaining ≥ one frame" criterion holds, but 2320 B sits exactly on the 75% watch line of `stack check` — one deeper command would warrant a board-level `ARKRTOS_SHELL_STACK_SIZE` raise, as LA64 already does at 8 KB. **U-14 cannot be read across to RV32.**

## 4. Known limitations

Seventeen rows: no dedicated stack for ordinary traps; traps are not nestable; no task-to-task isolation; `mcause=2` halts on the M side; `mepc += 4`; no FPU; single hart; QEMU does not model peripherals; no IPI; PLV3 relies on static TLB entries; App pages are whole-page RWX; the low 16 MB mapping only holds on virt; serial receive is interrupt-driven on RV32 only; no generic external-interrupt registration API; LA32 has no execution carrier (superseded 2026-12-02 by the self-built `qemu-system-loongarch32`, see §6.1).

## 5. LoongArch64 port (implemented, QEMU-executed)

### 5.1 Directory layout

```
kernelsrc/port/loongarch/la64/arkrtos_port.c
kernelsrc/port/loongarch/la64/arkrtos_context.S
board/qemu_loongarch64/arkrtos_board.{c,h}
board/qemu_loongarch64/arkrtos_board_config.h
example/qemu_loongarch64/{main.c,start.S,link.ld.in,gen_ldconsts.py,libc_shim.c,Makefile}
```

### 5.2 Execution mode

Single PLV0 for kernel tasks, PLV3 for Apps; one hart; FPU off; SVC number in `a7`. **IPI is useless on this machine** (`ESTAT.IS` written directly is not delivered), so the switch is done in place.

### 5.3 Trap frame: 256 bytes, 8-byte slots

| Offset | Content | Offset | Content |
|---|---|---|---|
| 0 | ra | 88–152 | t0–t8 |
| 8 | tp | 160 | fp |
| 16 | original sp | 168 | s0 |
| 24–80 | a0–a7 | 176–232 | s1–s8 |
| 240 | ERA | 248 | PRMD |

`$r21` is not in the frame (psABI-reserved, usable as scratch — see §5.23).

### 5.4 PRMD bit order (a real trap)

`PPLV = bits[1:0]`, `PIE = bit2`, `PWE = bit3`; the initial value is `0x4` (return to PLV0 with interrupts on). Reading it as `0x1` hung the PLV1 transition with PC `0x20b824` and `Ecode=0x48` (ADEM). Fix: `andi $t0, $t0, 7`.

### 5.5 Addresses, UART, timers

| Item | Value |
|---|---|
| RAM base / link base | 0 / `0x200000` |
| UART (ns16550a) | `0x1FE001E0`, register shift 0 |
| `rdtime` | 100 MHz |
| Timer | TCFG 25 MHz, `TCFG = ((initval & 0x3FFFFFFF) << 2) | 0x3` |

CSR numbers are listed in the normative page. `-bios none` cannot be used, and `-serial file:` accepts relative paths only.

### 5.6 Build constraints

- Must be invoked from the repository root (`make -f example/qemu_loongarch64/Makefile`).
- Single multilib `lp64d`.
- Exclude `arkrtos_flashapp.c` and `arkrtos_vfs_lfs.c` in the minimal configuration.
- `gen_ldconsts.py` needs a trailing semicolon in its generated `#define`s.
- Header dependencies (`-MMD -MP` + `-include $(OBJS:.o=.d)`) do **not** track the command line:
  changing only `EXTRA_CFLAGS` (ten-tier <-> default) leaves every timestamp untouched, so the old
  `.o` files are reused as-is. That is how `ci_gate`'s `fdt` item went red on 2026-11-27 — the
  `arkrtos_context.o` left over from a manual ten-tier build still carried `bl la_refill_demand_c`
  while the default-flag `arkrtos_port.o` had no such definition, so the link failed with
  `undefined reference`. The Makefile now stores `cksum(CFLAGS|INCLUDES)` in
  `$(BUILD)/.cflags.stamp`; when the stamp changes it is rewritten with the current time so every
  `.o` is older than it (a full rebuild), and fixtures that consume `EXTRA_CFLAGS` (e.g.
  `linux_fork.elf`) depend on the same stamp. Measured: ten-tier -> default rebuilt all 139 TUs and
  linked; an immediate same-flag rerun says `Nothing to be done`.

### 5.7 Two LP64 silent wrong answers

1. `uint32` became 64-bit through a conditional typedef.
2. Frame slots must be `la_frame_word` = `unsigned long`; using `uint32` silently truncates saved registers.

### 5.8 Measured results

```
text 54536 / data 80 / bss 18032
```

### 5.9 Monitor over telnet

`-monitor telnet:127.0.0.1:4567,server,nowait`, with an ANSI/backspace cleanup regex on the captured text.

### 5.10 Software full stack

- Switches: `BLK / FS / VFS / VFS_LFS / PROCFS = 1`, `MPU / PRIV = 0`.
- Four project files; readings `mounts=4`, `overwrite-without-erase rc=4294967295 rejected=1`, `[FS] PASS`.
- Size `text 131656 / data 160 / bss 558096` (512 KB of that is the RAM block medium).
- Stack high-water marks: FS 2040/4096 = 49.8%, A 568/2048, B 552/2048, idle 1020/1024.
- **Bug A**: `$t0` was stored at `sp+256` instead of `sp+88`.
- **Bug B**: adjacent `u8` fields merged into an unaligned `st.w` under LP64. Fix: `-mstrict-align` **and a full rebuild**.
- §5.10.4 intermittent ADEM: `255` was used as a task number. `ready_top()` returned `0xFF` ⇒ 256 ⇒ `task_table[255]` ⇒ `0xFFFFFFFF` ⇒ ADEM. Three layers of containment: `ready_top` clears the bit and re-reads in place, a task-number range check, and an assertion that `next_sp` lies in `[0x300000, 0xB00000)` and is 16-byte aligned. After the fix, 90 consecutive runs produced 0 FATAL, but the guard counters were all 0 — so "no longer reproduces" is not "cannot happen again".

### 5.11 Shell, log, utest

- Polled serial, no reset, 10 criteria.
- **Erratum 2026-11-16**: the `utest` criterion used to be a false green (`0 matched, 0 passed, 0 failed`).
- **Erratum 2026-11-18**: the `stack` criterion was hard-coded at `5 task(s)`. The example later registered ELF/MOD demo tasks, the count became 9, and the script had been failing for a reason unrelated to the object under test. Replaced by three criteria that do not grow with the example: count >= 5, `stack` count == `ps` PID rows (two independent views disagreeing means one of them is inventing numbers), plus `0 unmeasured` and `0 at/over 90%`. Current reading `9 task(s)`, script PASS again.
- §6.1.6: the LA32 port missed that same gate; unfixed it printed `ecode=0x0d` (INE) after ~4k rounds of the 1 ms SVC stress, fixed runs were clean over ~155k rounds (see §6.1.6).
- §6.1.7: the freeze that §6.1.6 left open was the in-place switch path masking out `CRMD.PLV` instead of `CRMD.IE` (mask `1` vs `0x4`), letting the tick reorder "decide" and "switch" and turning a blocked task into a READY orphan; mask fixed, plus a target-state gate in `activate`; 8 lanes x 900 s = 2 376 414 rounds with zero orphans, zero FATAL and all counters 0 (see §6.1.7).
- §5.11.3, the third silent wrong answer: enabling interrupts inside the exception path left `s_in_trap` permanently off by 1, so `d_tick=0` while SVC lagged 500 ms. Fix: `enable_irq` returns immediately when `s_in_trap != 0`. Before the fix, 6 of 14 runs showed it; after, 0 of 18.

### 5.12 PLV3 + static TLB

> **Geometry change (2026-12-06).** The App window is now 4 MB
> (`0x02000000..0x02400000`), laid out over STLB ways 0 and 1; the App UART alias
> moved to `0x02402000`, the interpreter region is 1 MiB at `+0x100000` (grown
> from 256 KiB on 2026-12-06: musl's `libc.so` is 794 208 B), the
> heap/library span is `[+0x200000, +0x3E0000)` (1.875 MB), and the frame pool is
> 4096 frames (16 MB, two PS=22 identity pairs). Every 2 MB reading on this page
> is the measurement of its time and is kept as evidence — it does not describe
> the current layout. Why: glibc's `libc.so.6` LOAD segments total 1.521 MB, and
> the 640 KiB of heap left in a 2 MB window cannot hold them. See §5.12.0 of the
> Chinese page.

Five entries (the 2 MB layout of the time):

| # | Entry |
|---|---|
| 1–2 | two PS=22 kernel large pages |
| 3 | one 4 KB UART STLB entry, set `0x00` |
| 4 | one PS=20 App page `0x02000000 -> 0x00300000`, PLV3 |
| 5 | one 4 KB App UART alias `0x02202000 -> 0x1FE00000`, set `0x01` |

- `LOONGARCH_STLB 2048 / MTLB 64 / TLB_MAX 2112`, so MTLB indices are 2048..2111.
- Large pages must use `tlbwr` (`tlbfill` picks a random way); 4 KB entries use `tlbfill`.
- `STLBPS` reset value is 0 — `LA_CSRW(LA_CSR_STLBPS, 12UL)` is required.
- `.appprobe` has four disciplines; `la_app_magic = 0x4C413634`.

Three negative controls (all `plv=3`): `ecode=7 PPI badv=0x00300000`, TLB refill `badv=0x05000000`, `ecode=14 IPE badv=0x020012b0`. Positive control `svc_ok`.

Readings: `utest: 9 matched, 9 passed, 0 failed, 0 skipped; assertions 90 run / 0 failed`.

§5.12.9 explains why the test uses `SUB_WAIT` instead of `SUB_DELAY`: busy-waiting for 500 ms advanced the host clock by only 37 ms in 20 s. §5.12.10 lists six things not done.

### 5.13 Three real defects and one unresolved issue

1. `delay_us` threshold was off by 1000× — a 500 ms wait became 42.9 s.
2. The PI test case stack was too small — `era=0x300`.
3. `utest` false green. All three targets got `KEEP(.*.ctors)` and the criterion was tightened to `N matched, N passed, 0 failed` with `N>=1`. After the fix: 9/9, then 10/10, `assertions 93 run / 0 failed`.

§5.13.4, unresolved: a 1-in-12 intermittent `ecode=0x0d era=0 badv=0x0` (stack fully unwound ⇒ an entry function returned). The switch log's six fields showed every non-idle target at `st=0x1`; `heal=6`. After adding `kill_ret` diagnostics, 48 sessions produced 0 reproductions. Later closure: that diagnostic is a false positive under `in_isr`, so an `arkrtos_port_in_isr() == 0u` gate was added, `text +12 B`, RV32 image `2012876 -> 2012924 B`. **The root cause is still undetermined.**

**2026-11-19 addendum to 5.13.4 - one family of this fault is now explained by causal experiment.**
New diagnostics in the default build: the switch log grew from 6 to 8 words (it now records the
target frame's ERA and SP slots, sampled before `LA_PRIV_APPLY`), the fatal dump prints a frame
ownership line (`frame owner=task N ... is_init_slot=? ra0=? sp_is_top=?`, or `frame owner=none`),
and each task-table row carries `guard=<stack_bottom[0]>` (normally `0xed01`). Cost on LA64
default: `text 367512 -> 368024` (+512 B), `data`/`bss` unchanged, ELF `2585608 -> 2586816 B`,
sha256 `1ff448e6... -> 7b7929f6...`. RV32/LA32 were not rebuilt this round.

The captured site is always the same: `frame@0x003b5710`, `is_init_slot=1 ra0=1 sp_is_top=1`,
i.e. task 4's *initial* frame slot (`stack_top - 0x100`) - a frame that was never used - and the
switch log's last line shows the target frame already corrupt *before* the switch
(`target-era=0x00000041`, `target-sp=0x003b5810`). So `ra=0` plus `sp == stack top` is what
`arkrtos_port_stack_init()` writes, and must not be read as "the entry function returned".

The writer is the idle/boot stack that sits immediately above it: `arkrtos_port_enter_idle()` only
does `move sp, a0`, `main()` then loops on WFI, and `eentry` still runs `la_trap_c` on the
interrupted context's stack (the switch to `la_switch_stack_top` happens after it returns). So every
tick taken in the boot/idle context executes the whole kernel trap chain on the 1 KB idle stack -
the same shape as 5.14. Measured with HMP `xp` on a 4 KB control build: the high-water mark is
**960 B**, leaving 64 B below, while clobbering `frame[31]`/`frame[30]` needs only 24 B/32 B more.

Causal check, same sources, only `IDLE_STACK_WORDS` changed: `128u` (512 B) crashed **5/5 boots**
with exactly this signature (two further boots overflowed deeper and hit other `.bss`);
`256u` (1 KB, the default) gave 0 crashes in 8 boots x 3 `utest` (consistent with the known ~1/15);
`1024u` (4 KB) gave **12/12 clean boots, 13/13/0 `utest`**. Both directions hold, so the chain is
causal, not correlational. The fix is implemented as candidates 1 + 2 (see the recheck below).
The original 5.13.4 instance (`frame@0x003071d0`, `s_pi_chain_stack_mid`) was not re-sampled this
round - only its shape matches - so that debt is not closed.

**Recheck (2026-11-19, evening): the "108 B only" reading is withdrawn; 1 and 2 are both landed.**

While landing 1 + 2 a live high-water readout (`stack ctx:`) was added, and it reported that the
idle stack used only 108 B and never overflowed, with a request to drop candidate 1. **That reading
was wrong; the water-mark scanner itself was the bug.** Corrected, candidate 1 stands again. Three
corrections, so the wrong number is not reused later:

1. **The scan stopped at the first pattern word.** The old code walked down from `top` and stopped at
   the first `0xcdcdcdcd`. On rv32 the trap frame happens to leave the top 8 bytes unwritten
   (`0x801993f8/fc` still `0xcdcdcdcd`), so `low` stuck at `top` and `used` read 0 - both
   under-reporting usage and, worse, staying silent if the stack ever did bottom out. The new code
   scans the whole `[bottom, low)` region and takes the lowest non-pattern word (at most
   `stack_words` 32-bit reads per tick, i.e. 256 for a 1 KB stack).
2. **Arming required 16-byte alignment**, but rv32's `s_idle_stack` sits at `0x8019900c` (4-byte
   aligned), so `watch_context` refused to arm **silently** and the shell printed no line at all.
   The requirement is now word alignment (filling and scanning are word-wise anyway), and a refused
   arming prints `stack ctx: not armed (watch_context refused: ...)` - a silent failure is worse than
   no guard.
3. The previous "108 B" table and the "candidate 1 has no basis" conclusion drawn from it are void.

**Corrected measurements** (`stack ctx:` kernel readout and QEMU monitor `xp`, byte-identical):

| target | `IDLE_STACK_WORDS` | capacity | used | free |
| --- | --- | --- | --- | --- |
| LA64 qemu | `256u` | 1012 B | 824 B | 200 B |
| LA64 qemu | `1024u` (**adopted**) | 4088 B | **904 / 984 B** | 3192 / 3112 B |
| RV32 qemu | `256u` | 1012 B | 504 B | 508 B |
| RV32 qemu | `1024u` (**adopted**) | 4088 B | 504 B | 3580 B |
| LA64 qemu | `128u` | 512 B | **overflow** | 0 |

- LA64's true depth is **904-984 B** over two different boots, consistent with the 960 B HMP
  reading taken on the 4 KB control build above. The 824 B at `256u` is a reading **clipped by the
  1 KB stack**, not the real depth.
- With the corrected scanner the `128u` build makes the guard fire at once:
  `[STK] context stack overflow low=0x003b5820 margin=0B`, so the guard is not a paper switch.
- RV32 reads the same 504 B at both sizes, so its depth is real, not clipped.

**What 2 looks like** (compiled only under `ARKRTOS_USE_STACK_GUARD == 1`; the default build is
still 0 and byte-identical):

- `arkrtos_stack_guard_watch_context(bottom, size, top)` is called **before** `enter_idle()`
  (that is the moment the region is not a stack yet) and fills `[bottom, top)` with
  `ARKRTOS_STACK_FILL_PATTERN`; it refuses to arm when the size is < 256 B, either end is not
  word-aligned, `top <= bottom`, or the span exceeds `size`.
- `arkrtos_stack_guard_check_context()` runs once per tick from the tick body and reports **once**
  when the margin drops below `ARKRTOS_STACK_GUARD_CTX_MARGIN` (default 64 B, board-overridable) or
  the low word reaches the bottom: `arkrtos_fault_record(ARKRTOS_FAULT_STACKOVF, 0)` plus the line
  `[STK] context stack low margin|overflow low=0x... margin=NB`.
- `stack` gains one summary line: `stack ctx: idle/boot 0x<b>..0x<t> low=0x<l> used=N free=M`.
- All three examples arm before `enter_idle()`; la32 and rv32 boards now set
  `ARKRTOS_USE_STACK_GUARD 1`, otherwise there would be no readout.

**Candidate 1 landed**: all three examples use `IDLE_STACK_WORDS 1024u` (4 KB), because the measured
need is 904-984 B: 1 KB leaves 28 B and 512 B was measured overflowing. la32 takes the la64 size;
its idle stack has not been separately measured (the 2026-12-02 `stack check` reading covers the
five application tasks, worst 47%, not the idle stack).

**Size accounting (LA64, `SOURCE_DATE_EPOCH=1600000000`)**

| configuration | text | data | bss |
| --- | --- | --- | --- |
| `ARKRTOS_USE_STACK_GUARD=0` (board off) | 367320 | 440 | 768532 |
| `=1` (current board, 2 + `stack ctx`) | 369216 | 440 | 770580 |

The delta `text +1896 / bss +2048` includes the board's stack-guard demo task
(`s_stack_guard_demo`, 512 words) - feature 2 itself adds only five statics
(`s_ctx_guard_{armed,reported,bottom,top,low}`, 14 B, rounded up). The off build contains neither
`s_ctx_guard` nor `context stack` (pinned by gate step C), and its `stack` output is unchanged
(checked on hardware: 8 tasks, no `stack ctx` line).

**Verdict after the correction**

- The verdict of this addendum - the boot/idle stack overflow clobbered the neighbouring task's
  initial frame - **holds**: the two-way causal experiment and the 904-984 B depth support each
  other. The "108 B only" withdrawal is itself withdrawn and that number is now recorded as an
  under-report caused by a scanner defect.
- **One family is still open**: this recheck reproduced
  `[LA64U] KERNEL refill (plv0) badv=0xffffff00 era=0x00244d84` (the `eentry` frame built with
  `sp=0`, `addi.d sp, sp, -256` giving `0xffffff00`) even on the 4 KB build, which is a different
  shape from a clobbered initial frame. So only one family of the 5.13.4 debt is closed; the
  "is `sp` valid on the switch path" question stays open.
  **Addendum (2026-11-19 evening)**: the root cause of that other family is now found and fixed
  (the interrupt-disable `csrxchg` mask in the restore sequences was written as 1, which clears
  `CRMD.PLV`, not `CRMD.IE` at bit 2); QEMU runs give 0/48 fatal. See the closing section at the
  end of this chapter.

### 5.14 Soft-timer stack could not hold a trap frame

96 words = 384 B, `peak/low=0x00304C60`, 48 B left. A 256-byte frame written to `sp-256` put its 18th word on top of `g_hwsafe_dev_n`, so `devs=2210696` and the kernel touched unmapped `0x01000000` (`KERNEL refill`). Blowing the stack up 8× did not crash. Fix: board-level `ARKRTOS_TIMER_TASK_STACK_WORDS (512)`, 256 on LA32. After the fix, 10 `exec` runs had zero FATAL, `hwsafe: enabled, devs=0 owners=2 neutralized=8 last_owner=7`. RV32 still uses 96 words with 200 B left and only ~72 B in the handling chain, registered as U-12 and not fixed.

### 5.15 Stack bottom guard, U-13

`ARKRTOS_USE_STACK_GUARD` defaults to n; it is different from `STACK_CHECK`. It checks `stack_bottom[0] == 0xed01`, has two landing points and two flag bits, and is zero-symbol / zero-size when off.

Measured: `[STK] task 4: stack bottom flag overwritten`, plus `fault` table row `0 STACKOVF`. Repro: `python tools/qemu_shell_drive.py --stack-guard-check --boot 45 --port 45571`.

§5.15.1: the guard caught the shell's 3 KB stack failing to hold `ld` (empty 2452/3072 = 79%, after `ld` 3072 = 100%). Fix: board hook `ARKRTOS_SHELL_STACK_SIZE` = `1024*8`, after which 3956/8192 = 48%. It also exposed that `--modld-check` expected `argv[0]=modhello.o`, which had always been a **fake reading produced by corrupting memory**; the true value is the full path.

### 5.16 Runtime dynamic mapping: drivers registering MMIO spans (debt #5, 2026-11-17)

Before this round `arkrtos_port_paging_alias()` was a **placeholder that always returned -1**. This round made it real and produced QEMU readings.

#### 5.16.1 Interface and contract

```c
int32  arkrtos_paging_map_span(uint32 va, uint32 pa, uint32 size, arkrtos_mpu_mem_t mem);
uint32 arkrtos_paging_map_pages(void);
```

- `map_span()` registers `[va, va+size)` 4 KB at a time onto `[pa, pa+size)`. Returning 0 means every page went into the TLB **and** into the audit span table.
- Only **4 KB granularity**: any of `va`/`pa`/`size` misaligned, `size==0`, or `size > 16` pages (`ARKRTOS_PAGING_MAP_MAX_PAGES`) returns -1.
- **Kernel-visible (PLV0) mappings only.** App-visible dynamic mappings need ASID or a per-process table, which is U-1; approximating it here would be a "seemingly authoritative wrong answer", so it is refused explicitly.
- **No rollback on failure**: pages already registered stay registered (no re-map, no rollback). Callers must treat the call as "all or partial success"; the return value only says where it broke.
- Rejection codes are passed through unchanged, not flattened to -1:

| Code | Meaning |
|---|---|
| -1 | bad parameter/attribute (misaligned, illegal size, `mem` not one of RAM/ROM/PERIPH_RW/PERIPH_RO) |
| -2 | overlaps a static span already in `s_pg_spans[]` |
| -3 | dynamic table full (`LA_PG_DYN_PAIRS` = 8) |
| -5 | same VA already registered to a **different** PA or attribute; an exact duplicate is idempotent and returns 0 |

- `arkrtos_paging_map_pages()` returns the cumulative page count (monotonic, because there is no undo).

#### 5.16.2 Root cause: `tlbfill` picks a random STLB way and evicts the kernel UART entry

The first implementation reused `la_tlb_fill()`, which goes through `tlbfill`. On LoongArch, `tlbfill` with `PS == STLBPS(12)` **picks one of the 8 STLB ways at random**. The kernel UART static entry (VA `0x1FE00000`, set `(VA >> 13) & 0xFF = 0`) shares a set with the test VA `0x03000000`, so registration succeeded and the very next console print died:

```text
KERNEL refill (plv0) badv=0x1fe001e5 -> fatal
```

(`0x1fe001e5` is the UART LSR address; reading it triggered a refill because the entry was gone.) This is not intermittent — repeatedly writing 4 KB entries at runtime without being able to choose a way **necessarily** evicts same-set static entries.

#### 5.16.3 Fix: deterministic `tlbwr` into MTLB

New `la_tlb_write(vaddr, ps, index, lo0, lo1)` goes entirely through `tlbwr` (caller supplies the index, so behaviour is deterministic). Dynamic 4 KB entries are **deliberately placed in MTLB** (absolute index `LA_MTLB_INDEX + 3 + slot`, i.e. from 2048) rather than STLB:

- the MTLB index is deterministic and `tlbwr` writes exactly that entry;
- MTLB lookups compare VPPN against the entry's own PS and do not compete for the STLB set budget;
- the static large pages already occupy 2048..2050, so dynamics start at `2048 + 3`.

The cost is that MTLB has only 64 entries, which pins the dynamic table: `LA_PG_DYN_PAIRS` = **8 pairs** (a pair = even page + odd page, since one TLB entry covers LO0 and `LO0 + 2^PS`).

**The unregistered half must be written with V=0**; never "just open up" the neighbour page.

After the fix: `pmap: compare 16 words, mismatch=0`, `pmap test: PASS`, and the console no longer dies.

#### 5.16.4 Audit side: `check()` also honours dynamic entries

`arkrtos_port_paging_check()` gained a dynamic scan: the whole span must fall **inside one page** and that page's permission mask must cover `mem`. **RW covers RO** (a page registered `rw` checks 0 as `ro` and -1 as `ram`).

#### 5.16.5 `pmap` subcommands and measured transcript

```text
pmap                                      readings (init_rc / checked / bad / bad_base / pages)
pmap map  <va> <pa> <size> <ram|rom|ro|rw>
pmap check <va> <size> <ram|rom|ro|rw>    audit probe (cross-page / unmapped both return -1)
pmap rd   <va> [count]                    read through the mapping (one word per line, max 8)
pmap rb   <va>                            read one byte through the mapping
pmap wrb  <va> <byte>                     write one byte through the mapping (MMIO only)
pmap test                                 self-test: map a kernel ROM page and compare 16 words
```

`rd/rb/wrb` **do no protective checks** — an unmapped address is a fatal refill. That is deliberate: they verify "does it work", not "should it".

QEMU LA64, executed:

```text
$ pmap
pmap: init_rc=0 checked=0 bad=0 bad_base=0x00000000 pages=0

$ pmap test
pmap: map ROM 0x03000000 <- 0x00200000 rc=0
pmap: compare 16 words, mismatch=0
pmap test: PASS

$ pmap map 0x03000000 0x00300000 0x1000 ram      # same VA, different PA
pmap: map 0x03000000 <- 0x00300000 size=4096 rc=-5 pages=1

$ pmap map 0x02000000 0x00300000 0x1000 ram      # inside the App static span
pmap: map 0x02000000 <- 0x00300000 size=4096 rc=-2 pages=1

$ pmap map 0x03002000 0x1FE00000 0x1000 rw       # real device page: UART
pmap: map 0x03002000 <- 0x1FE00000 size=4096 rc=0 pages=2

$ pmap rb 0x030021E5      -> pmap: [0x030021E5] = 0x60     # UART LSR via the new VA
$ pmap rb 0x1FE001E5      -> pmap: [0x1FE001E5] = 0x60     # direct, same value
$ pmap wrb 0x030021E0 0x5A -> 0x5A written to UART THR; a real 'Z' came out of the serial line

$ pmap check 0x03002000 0x1000 ro  -> rc=0      # RW covers RO
$ pmap check 0x03002000 0x1000 ram -> rc=-1     # attribute mismatch
$ pmap check 0x03003000 0x1000 rw  -> rc=-1     # unmapped

$ pmap map 0x03004000 0x00300000 0x2000 ram -> rc=0 pages=3   # two pages in one call
$ pmap test (second time) -> still PASS (idempotent), page count keeps growing
```

Reading notes:

1. **`-5` was a real defect found by execution** — the first version had no "same VA, different PA" check, so `pmap map 0x03002000 0x00300000 ...` returned rc=0 and **really changed the translation**; a later `wrb` then hit kernel RAM instead of the UART. Only after adding the `pa[2]` comparison did -5 exist.
2. **Both UART read paths return the same value** (`0x60`), proving the dynamic entry really translates rather than "happening to map the same memory".
3. **`wrb` printing 'Z'** proves the write direction works too (not a read-only copy).

Regression in the same change:

```text
$ python tools/qemu_shell_drive.py --port <p> --modld-check
SHELL-DRIVE OK: all 7 commands matched

$ python tools/qemu_shell_drive.py --port <p> --stack-guard-check
SHELL-DRIVE OK: 1 command (0 173 4 STACKOVF)

$ python tools/paging_gate.py
PAGING-GATE OK: default build = 0 / LA64 build compiles (2 TU) / RV32 negative refused /
two backends mutually exclusive refused / dynamic-mapping wiring pins E-H hold and self-checks are effective
```

#### 5.16.6 Gate: pins E–H, each with a self-check

`tools/paging_gate.py` gained four **source pins**, each verified by corrupting the source string once and confirming the pin then fails:

| pin | Assertion |
|---|---|
| E | `arkrtos_paging.c` defines `arkrtos_paging_map_span(` and its body calls `arkrtos_port_paging_alias(` |
| F | the port has `static void la_tlb_write(`; the alias body contains `la_tlb_write(` and does **not** contain `(void)va;` (placeholder residue) |
| G | `#else` fallbacks: `arkrtos_hal.h` alias returns -1, `arkrtos_mpu.h` `map_span` returns -1 |
| H | the shell registers `pmap`, `#if (ARKRTOS_USE_PAGING == 1)` appears before the registration point, and `need` contains `(ARKRTOS_USE_PAGING ? 1 : 0)` |

Pin F's self-check was **vacuous** in its first version: the mutation string `la_tlb_write(pair, 12u` occurs twice in the alias body and `replace(..., 1)` only corrupted the idempotent branch, so the pin still passed. Replacing every occurrence fixed it.

#### 5.16.7 Explicitly not done

- **Revoking / reclaiming mappings**: this round completed it (U-15, §5.18). The concern that "issuing `invtlb` by VA would take out kernel entries too" was real, so the implementation is "invalidate by VA, then write a V=0 entry back at the MTLB absolute index", and static spans are always refused (-2). `arkrtos_port_paging_flush()` (whole-table flush) is still a no-op.
- **App-visible dynamic mappings**: belongs to U-1 (per-process tables); the interface always refuses.

### 5.17 Per-App address space: one VA, two physical frames (U-1, 2026-11-17)

#### 5.17.1 This port has no hardware page-table walk, so "per-process table" = one entry per process

The QEMU LA64 board runs with `cpu->ptw = OFF`: translation comes only from the TLB. So U-1 here can only mean **one App-window entry per address space, rewritten on switch**, not "a traversable page table per process".

- Space number is the frame number: `space n -> PA = ARKRTOS_QEMU_APP_BASE + n * ARKRTOS_QEMU_APP_SIZE` (2 MB stride; space 0 = `0x02000000`, space 1 = `0x02200000`).
- The VA is identical in every space (`0x02000000`), so an App **cannot even name** another App's frame — not "access denied", the address simply does not exist.
- Frames come from a fixed board array (`ARKRTOS_PAGING_APPS_MAX`), **default 1**: in that case `activate()` returns immediately when `space == s_pg_app_space` and the scheduling path is byte-identical to before.
- Kernel tasks (`is_priv != 0`) do not switch space; they run on the kernel identity map and must call `arkrtos_paging_space_activate()` explicitly to write a frame. The switch happens inside `arkrtos_mpu_set_app()`, and App tasks have `is_priv == 0`, so only Apps carry a space.
- The ELF loader lands in **whatever space is currently installed**: after writing the segments it binds the new task to that same space number (`arkrtos_paging_bind_task()`), otherwise you get "wrote frame A, ran frame B".

| Layer | Interface | Note |
|---|---|---|
| port | `arkrtos_port_paging_activate(space)` | 0 = done/already; -1 out of range; **-2 = write-then-readback mismatch** |
| port | `arkrtos_port_paging_space()` / `space_frame(n)` / `space_count()` | current space / frame base / board-provided count |
| port | `arkrtos_port_paging_lookup(va, &idx, &ppn, &ps)` | read-only diagnostic: which entry translates this VA |
| paging | `arkrtos_paging_space_count/space_frame/space_current/space_activate` | backend decoupled from port; window build always reports 1 |
| paging | `arkrtos_paging_bind_task(task, space)` / `space_of(task)` | binding stores only the number; the switch happens at the next schedule |
| shell | `pmap space [n]` / `pmap look <va>` / `pmap u1` | read, switch, inspect entry, run self-test |

#### 5.17.2 Root cause: QEMU's `tlbwr` does not flush the **odd page** of a large page

The first implementation rewrote entry 2050 (PS=20) and `pmap u1` failed outright:

```
pmap u1: va=0x02100000 space0=0xA5A50002 space1=0xA5A50002
pmap u1: FAIL (1 of 2 reads wrong)
```

A value written in `space 1` was readable in `space 0`, yet `pmap space 1` reported `rc=0` — the state said "switched", the translation did not change. The root cause is in QEMU, not here: in `target/loongarch/tcg/tlb_helper.c`, `invalidate_tlb_entry()` computes the even-page address with `& ~mask`, but the odd page with `& pagesize` (should be `| pagesize`):

```c
pagesize = MAKE_64BIT_MASK(tlb_ps, 1);            /* ps=20 -> 0x1FFFFE */
mask = MAKE_64BIT_MASK(0, tlb_ps + 1);            /*      -> 0x1FFFFF */
if (tlb_v0) { addr = (tlb_vppn << 13) & ~mask; ... }   /* 0x02000000: correct */
if (tlb_v1) { addr = (tlb_vppn << 13) & pagesize; ...} /* 0x02000000 & 0x1FFFFE = 0: wrong */
```

So the upper 1 MB (odd page) of a PS=20 entry never gets its softmmu translation invalidated: `tlbwr` changes the TLB entry to frame 1, but instruction fetch / loads / stores go through QEMU's translation cache, still pointing at frame 0. `pmap u1` puts its probe at `base + 1 MB` (middle of the odd page), so every read was wrong.

Fix: issue `invtlb` op=3 (PAGEASID) by VA before switching:

```c
static void la_tlb_inval_page(uint32 va)
{
    __asm__ volatile("invtlb 3, $zero, %0" :: "r"((unsigned long)va) : "memory");
}
```

`helper_invtlb_page_asid()` ends with a **whole-table** `tlb_flush()`, so the cache is cleared as well. The order must be "invalidate, then `tlbwr`", because `invtlb` matches VA against the **old** entry's PS. The cost is only at the switch instant (`APPS_MAX == 1` never reaches this path).

#### 5.17.3 `pmap look`: read-back diagnostics, and `tlbsrch` not writing `TLBELO`

`arkrtos_port_paging_lookup()` uses `tlbsrch` + `tlbrd`. The first version only did `tlbsrch` and read `CSR_TLBELO0` as the PPN — that is a **stale value left by the previous `tlbwr`**: `tlbsrch` only writes `TLBIDX` (INDEX/NE); the entry's VPPN/PS/LO0 must be read back with `tlbrd` at `TLBIDX.INDEX`. Without that step `activate()`'s read-back check "always matches" — a textbook false green. Current form:

```
pmap look: va=0x02000000 entry=2050 ps=20 ppn=0x02000000
pmap: space 1 rc=0 (current=1)
pmap look: va=0x02100000 entry=2050 ps=20 ppn=0x02200000
```

(Entry 2050 = MTLB absolute `LA_MTLB_INDEX + 2`; `tlbrd` also writes `CSR.ASID` from the entry, harmless here because ASID is always 0 in this build.)

#### 5.17.4 Readings

```
$ python tools/qemu_shell_drive.py --boot 50 --port <p> --cmd \
    "pmap space;pmap look 0x02000000;pmap u1;pmap test;exec /mnt/ram/hello a b c"

pmap: spaces=2 current=0
  space 0 -> frame 0x02000000
  space 1 -> frame 0x02200000
pmap look: va=0x02000000 entry=2050 ps=20 ppn=0x02000000
pmap u1: va=0x02100000 space0=0xA5A50001 space1=0xA5A50002
pmap u1: frame0=0x02000000 frame1=0x02200000
pmap u1: rc0=0 rc1=0
pmap u1: look0 entry=2050 ps=20 ppn=0x02000000
pmap u1: look1 entry=2050 ps=20 ppn=0x02200000
pmap u1: PASS - same VA, two frames
pmap: compare 16 words, mismatch=0
pmap test: PASS
[hello] argc=4
[hello] argv[1]=a
[ELF] /mnt/ram/hello: finished after 0 ms
```

Also verified: `exec` inside `space 1` loads and finishes in frame 1 (`argv[1]=z` as usual), proving the load point and the running space are bound together.

#### 5.17.5 Gate: pins I–M

| pin | Assertion |
|---|---|
| I | the port has `la_tlb_inval_page()` containing `invtlb 3`; `activate()` calls `la_tlb_inval_page(` **before** `la_tlb_write(ARKRTOS_QEMU_APP_BASE, 20u, LA_MTLB_INDEX + 2u` |
| J | `set_app()` calls `arkrtos_port_paging_switch_to(` and **does not** contain `arkrtos_port_paging_activate(` (the latter is the U-2 crash); `arkrtos_hal.h` off-switch fallback `lookup` returns 0; `arkrtos_mpu.h` declares `arkrtos_paging_space_activate(` |
| K | the port defines `arkrtos_port_paging_switch_to()` branching on `la_sp_in_app_window()` and only recording `s_pg_pending_space` inside the window; `la_switch_prepare()` clears pending, honours `new_frame == old_frame`, patches `LA_FR_PRMD`, and really calls `activate(space)` |
| L | `.S` contains `bl la_switch_prepare` and `la.abs $sp, la_switch_stack_top` twice each (the `eentry` and `switch_inline` restore paths), the stack swap precedes the first `bl`, and `.bss` holds `la_switch_stack_top` with `.space 2048` |
| M | `arkrtos_elf.c` has `elf_slot_live()` / `elf_copy_to_window()`, `exec_space()` calls `arkrtos_paging_space_activate(space)`, `arkrtos_paging_space_activate(prev)` and `elf_slot_live(space)`; the shell has the `pmap u2` PASS string |

Pin I is the guard for this exact pitfall: without `invtlb` the switch silently fails on QEMU while every state reading still says "success".

#### 5.17.6 Two programs running concurrently on the same VA (U-2, done 2026-11-17)

Loader (`kernelsrc/src/arkrtos_elf.c`):

- `s_elf_task[ARKRTOS_PAGING_APPS_MAX]` / `s_elf_info[]` / `elf_slot_live()` — the ledger goes from "one instance" to "one per space"; `exec_space()` picks the first free space and returns `ERR_BUSY` only when all are taken.
- Segments are no longer `memcpy`'d straight to the window pointer: with paging on they are first read into kernel staging `s_elf_stage[4096]`, then `arkrtos_paging_space_activate(space)` is called and the bytes are copied 4 KB at a time (`elf_copy_to_window()`). Reason: during load the kernel runs on the identity map, and the window VA belongs to the target App; a direct write relies on the implicit premise "the window happens to point at it".
- The current space is saved and restored around the load (`arkrtos_paging_space_current()`), including on failure, otherwise every later shell memory command reads someone else's frame.

Scheduling path (the real trap):

```
arkrtos_sched_activate() -> arkrtos_mpu_set_app() -> rewrite the App window MTLB entry
```

But the LA64 trap frame (`eentry`) and the inline switch frame (`arkrtos_task_switch`) both live on **the outgoing task's own stack**, and an App task's stack is inside its own 2 MB window VA. The moment the entry changes, that C code's return address, `$s0` frame-pointer slot and locals are read from **another App's frame** at the next `ld.d` or function return. Measured:

```
FATAL estat=0x00080000 ecode=0x00000008 era=0xcdcdcdcd badv=0xcdcdcdcd
      badi=0x002b0010 crmd=0x00000010
```

`0xcdcdcdcd` is this port's stack fill pattern, so `ertn` jumped there and ADEF halted in PLV3.

Fix (deferred window switch):

1. `arkrtos_port_paging_switch_to(space)` (contract in `arkrtos_hal.h`, off-switch macro returns -1): out of range -1; when `la_sp_in_app_window()` is true (current `sp` in `[APP_BASE, APP_BASE+APP_SIZE)`) it only records `s_pg_pending_space` and returns 0; otherwise it is `activate()`. The criterion is `sp`, not `current->is_priv`: the dangerous exact condition is "the frame we are about to restore from lives on the same VA".
2. The two restore paths in `arkrtos_context.S` (`eentry`, `arkrtos_port_switch_task_inline`), after `la_trap_c` / `la_switch_inline` returns and the target frame is available, first do `la.abs $sp, la_switch_stack_top` (a 2 KB static stack in `.bss`, identity-mapped), then `bl la_switch_prepare(new_frame, old_frame)`. After that no stack is touched; registers are restored via `$s0` only.
3. `la_switch_prepare()` (`arkrtos_port.c`): with no pending it returns; if `new_frame == old_frame` (the scheduler did not actually switch) it clears pending **without switching**, otherwise the restore would read from another App's frame; otherwise it calls `activate(space)` and then patches `new_frame[LA_FR_PRMD]` (the C-side `LA_PRIV_APPLY` ran while the window was still the old one, so it wrote into the old window's memory instead of the target frame).

The fault and refill paths need no change: they already swap `sp` to `la_fault_stack` / `la_refill_stack` before entering C, so `la_sp_in_app_window()` is false and they degrade to "take effect immediately".

Measured (`build/u2run2.log`, port 45841, `grep -c FATAL` = 0):

```
$ pmap u2
pmap u2: /mnt/ram/hello -> space 0 task 4, space 1 task 9
pmap u2: frame0=0x02000000 frame1=0x02200000
pmap u2: same VA 0x02000000 reads 0x00150064 / 0x00150064, other slot before/after 0xA5A50202 / 0x00150064
[hello] entry sp=35635200 argc=1
[hello] hello from an ELF64 program
[hello] argc=1
[hello] argv[0]=/mnt/ram/hello
[hello] bye
[hello] entry sp=35635200 argc=1
[hello] hello from an ELF64 program
[hello] argc=1
[hello] argv[0]=/mnt/ram/hello
[hello] bye
pmap u2: PASS - two instances, two spaces, neither frame overwritten
$ pmap elf
pmap elf: spaces=2 last=1
  space 0 frame=0x02000000 task=4 live=0 bytes=1732 entry=0x02000000
  space 1 frame=0x02200000 task=9 live=0 bytes=1732 entry=0x02000000
pmap elf: 0 live instance(s)
```

Criterion note: reading the **same** word (`0x00150064` = hello's first instruction, not the ELF magic — the entry is `0x02000000`) from two spaces is correct; identity is distinguished by `frame0/frame1`, `task 4/9`, and "the other slot was the `0xA5A50202` sentinel before load and got overwritten". The two `bye` lines are the evidence that both instances finished — `PASS` without two `bye` lines is not concurrency.

Regression (`build/regress_u2.log`, port 45851): `--modld-check` 7 + `--stack-guard-check` 1 + a single-instance `exec /mnt/ram/hello a b` (still `space 0`, `finished after 0 ms`) + `pmap elf`, `SHELL-DRIVE OK: all 10 commands matched`.

#### 5.17.7 Explicitly not done

- **Page-frame allocator (U-3)**: frames are a fixed board array sized by `ARKRTOS_PAGING_APPS_MAX`.
- **ASID / TLB shootdown (U-7)**: this section's image keeps ASID at 0 and switches by rewriting entries; the ASID build was done and measured the same day (§5.28), but shootdown still does not exist.
- **`copy_from_user` (U-6)**, demand paging (U-5) and App-side reverse probing are not in this round. The isolation evidence here is "same VA -> two physical memories"; privilege evidence still comes from the PLV/PLV3 probe set (see the memory-protection page).

### 5.18 Revoking dynamic mappings: unmap and slot reclaim (U-15, 2026-11-17)

#### 5.18.1 Interfaces and rejection codes

| Layer | Interface | Semantics |
|---|---|---|
| port | `int32 arkrtos_port_paging_unalias(uint32 va)` | 0 = revoked; -1 not 4 KB aligned; -2 inside a static span; -4 never registered |
| port | `uint32 arkrtos_port_paging_dyn_used(void)` | occupied dynamic slots (counts `used` flags, does not read TLB) |
| paging | `int32 arkrtos_paging_unmap_span(uint32 va, uint32 size)` | page by page; returns the first failing code; `s_pg_map_pages` decreases only for revoked pages |
| paging | `uint32 arkrtos_paging_dyn_used(void)` | delegates to the port |
| shell | `pmap unmap <va> <size>` / `pmap dyn` | command entry and reading |

Three design trade-offs, all for "rather an error than a seemingly authoritative wrong answer":

1. **Never registered => -4**, not silent success. A caller revoking a span it never registered is far more dangerous hearing "done" than "no such thing".
2. **Static spans always -2.** Revoking any of kernel image / App window / the two UART entries makes the next instruction fetch a KERNEL refill — a fault, not a "release".
3. **No rollback on partial failure** (same rule and same reason as `map_span()`), but already-revoked pages are honestly deducted from `s_pg_map_pages`.

A slot is reclaimed only when **both halves of an 8 KB pair** are empty: one MTLB entry covers a pair, so revoking one half leaves the other valid and `used` must not go to zero, or the next `map_span()` would hand the slot to a different VA pair.

#### 5.18.2 A real defect found this round: rewriting MTLB is not enough

The original design (and the old wording in §5.16.7) was "dynamic entries live at fixed MTLB indices, so overwriting the index with `tlbwr` removes the old translation, therefore revoking needs no `invtlb`". **The first half is right, the conclusion is wrong.**

Measured (first implementation, `tlbwr` only):

```text
pmap: map ROM 0x03000000 <- 0x00200000 rc=0
pmap: compare 16 words, mismatch=0
pmap: unmap 0x03000000 rc=0 left_entry=0 dyn=0
pmap: rebind 0x03000000 <- 0x00201000 rc=0 dyn=1
pmap: rebind compare 16 words, mismatch=16      <-- all 16 words wrong
pmap test: FAIL (rebind translation)
```

Root cause: once a VA has been **used**, the translation exists both in the STLB and in QEMU's softmmu cache. `tlbwr` only changes the machine TLB and never looks back at the STLB; QEMU's softmmu caches translated pages. That produces the worst combination:

- `pmap look` reports `no entry` (it queries MTLB, whose bookkeeping really is empty) — **looks successful**;
- reads through the same VA still return the old physical page — **actually not revoked**.

The fix is two steps whose order matters (`invtlb` matches against the old entry's PS, so writing it later would not find the old entry):

```c
la_tlb_inval_page(pair);            /* invtlb 3: invalidate STLB + softmmu by VA */
la_tlb_inval_page(pair + 0x1000u);  /* odd half separately (QEMU's odd-page computation is off) */
la_tlb_write(pair, 12u, ...);       /* then write the V=0 entry back into the machine TLB */
```

After the fix: `rebind compare 16 words, mismatch=0`, `pmap test: PASS`.

This is the same class as §5.17.2 (large-page switch not flushing the odd page): **written does not mean in effect; only read-back counts.**

#### 5.18.3 Readings (QEMU LA64, executed)

Positive (`pmap test` chains map / unmap / rebind / unmap into one criterion):

```text
pmap: map ROM 0x03000000 <- 0x00200000 rc=0
pmap: compare 16 words, mismatch=0
pmap: unmap 0x03000000 rc=0 left_entry=0 dyn=0
pmap: rebind 0x03000000 <- 0x00201000 rc=0 dyn=1
pmap: rebind compare 16 words, mismatch=0
pmap: final unmap rc=0 left_entry=0 dyn=0
pmap test: PASS (map / unmap / rebind / unmap)
```

The `rebind` step is the criterion for "the slot really was reclaimed": if only bookkeeping were cleared without reclaiming, rebinding the same VA to another PA would hit `-5`.

Rejection codes, each executed:

```text
pmap: unmap 0x00200000 size=4096 rc=-2 pages=0 dyn=0    # kernel image static span
pmap: unmap 0x03000123 size=4096 rc=-1 pages=0 dyn=0    # not 4 KB aligned
pmap: unmap 0x03000000 size=4096 rc=-4 pages=0 dyn=0    # never registered
pmap: unmap 0x03000000 size=6144 rc=-1 pages=0 dyn=0    # not a multiple of 4 KB
```

Negative evidence (actually touch the address after revoking — that is "revoked", not "bookkeeping zeroed"):

```text
pmap: map 0x03000000 <- 0x00200000 size=4096 rc=0 pages=1
pmap: [0x03000000] = 0x14016003
pmap: [0x03000004] = 0x03800063
pmap: unmap 0x03000000 size=4096 rc=0 pages=0 dyn=0
pmap look: va=0x03000000 no entry
pmap rd 0x03000000 1
[Ark RTOS] FATAL: estat=0x00010000 ecode=0x00000001 era=0x00225b20 badv=0x03000000 ...
```

`ecode=0x1` is a TLB refill and `badv` is exactly the revoked VA.

Regression: `utest` 13 matched / 13 passed / 0 failed (133 assertions); `pmap u1` and `pmap u2` still PASS. RV32 image identical to before: `text 235828 / data 128 / bss 628228` (with paging off, `unalias`/`dyn_used` are macro fallbacks and not one line enters the image).

#### 5.18.4 Gate: pins N / O with self-checks

| pin | Assertion |
|---|---|
| N | the port has `arkrtos_port_paging_unalias(` whose body contains `la_pg_static_hit(`, `la_tlb_inval_page(`, `la_tlb_write(`, the both-halves-empty test and `used = 0u`; `arkrtos_port_paging_dyn_used(` counts `used` flags |
| O | `arkrtos_paging_unmap_span(` exists, calls `arkrtos_port_paging_unalias(` and settles `s_pg_map_pages -= done`; `arkrtos_paging_dyn_used` delegates; two off-switch fallbacks in hal / mpu.h; the shell has `unmap` / `dyn` branches and the `pmap test` criterion chains unmap/rebind |

Pin N deliberately requires `la_tlb_inval_page(`: delete that line and the feature still **looks right** (`look` reports no entry), and only reading through the VA exposes it. This kind of check has to live in the gate, not only in the document.

#### 5.18.5 Explicitly not done

- **ASID and bulk invalidation**: ASID is still 0 in this build (ASID build in §5.28); no `flush_tlb_range` and no whole-table flush (`arkrtos_port_paging_flush()` is still a no-op).
- **Revoking App-visible dynamic mappings**: the App window goes through space switching (U-1) and its PS=20 entry is rewritten by `activate()`, never through `unalias`.
- **Physical page reclaim after revoke (U-3)**: the slot is reclaimed, the physical page is still held by the fixed board array; there is no frame allocator to return it to.
- **Invalidate-by-VA takes out the window entry too** (only discovered at U-6): `invtlb 3` also drops the PS=20 entry; the fix and evidence are in §5.19.3.

### 5.19 Controlled user-address access: copy_from_user / copy_to_user (U-6, 2026-11-17)

Before U-5, kernel paths reading user buffers relied on two verbal conventions: "the caller is definitely a user task" and "the pointer is definitely inside the window". If either fails, the kernel reads through the current translation — possibly another App's frame, more often an unmapped page giving the kernel itself a TLB refill. U-6 turns this into a primitive that can refuse.

#### 5.19.1 Interfaces and four rejection codes

```c
int32 arkrtos_copy_from_user(void *dst, const void *usrc, uint32 len);
int32 arkrtos_copy_to_user(void *udst, const void *src, uint32 len);
int32 arkrtos_copy_from_user_task(arkrtos_task_t *p_task, void *dst, const void *usrc, uint32 len);
int32 arkrtos_copy_to_user_task(arkrtos_task_t *p_task, void *udst, const void *src, uint32 len);
int32 arkrtos_paging_user_copy(uint32 rom_start, uint32 rom_size,
                               uint32 ram_start, uint32 ram_size,
                               uint32 space, uint32 installed,
                               void *kern, const void *user, uint32 len, uint8 write);
```

Three layers: `arkrtos_paging_user_copy` is the arithmetic + byte-copy body (no task table), `*_task` fetches the four spans and the bound space from the TCB, and `copy_*_user` uses the current task. The self-test drives the body layer, which runs the same gate code as production, without having to fake a TCB on the stack (`arkrtos_paging_space_of()` subtracting pointers that are not in the table is undefined behaviour).

0 means the whole span was copied; otherwise a negative value:

| Code | Meaning |
|---|---|
| -1 | bad parameter, or `uva + len` wraps 4 GB |
| -2 | this task has no user window (kernel task / `is_priv` non-zero) |
| -3 | the whole span is not inside the allowed window (write direction only accepts the RAM window) |
| -4 | a different App's address space is installed (copying would use the wrong translation — a silent wrong answer) |

The criterion is the **whole span**, not just the first address: checking only the first byte lets a pointer crossing the window end walk into unmapped pages and the kernel refills anyway — exactly the shape this interface exists to remove. The write direction only allows the RAM window; the code window is the task's own image and kernel paths have no reason to modify it, so it is -3 rather than "a gentle warning".

The body uses a `volatile uint8` byte loop: no word-wide copy that might cross pages; performance is not the current goal. On non-paging builds (ARM / RV32) all four entries are macro fallbacks to `(-1)` — those backends have no "per-task virtual space" concept, and pretending to support it would be worse than -1; this also keeps the default build byte-identical.

#### 5.19.2 Measurements (QEMU LA64, executed)

`pmap cu` runs after `pmap test`; 11 criteria all pass:

```
pmap cu: PASS - from/to user, refusals -1/-2/-3/-4, kernel survived
```

Coverage: `from_user` on the RAM window (0 + byte check), `from_user` on the ROM window, whole span outside (-3), kernel image pointer `0x00200000` (-3), unmapped pointer `0x80000000` (-3), range wraparound `0xFFFFF000+0x2000` (-1), `to_user` into the ROM window (-3), `to_user` into the RAM window (0 + byte check), no user window (-2), kernel task via `arkrtos_copy_from_user` (-2), space mismatch (-4, needs `space_count() >= 2`). "kernel survived" means the kernel printed its conclusion normally after all those illegal pointers, with no fault.

Same-round regression: `utest` 13/13 (133 assertions), `pmap u1` / `pmap u2` / `pmap test` still PASS, `pmap dyn` 0 slots 0 pages. RV32 image `text 235828 / data 128 / bss 628228`, byte-identical to after U-15.

#### 5.19.3 A real defect found along the way: `invtlb 3` also drops the App window's PS=20 entry

The first time `pmap cu` ran after `pmap test`, the kernel died:

```
pmap look: va=0x02000000 entry=2050 ps=20 ppn=0x02000000
pmap test: PASS (map / unmap / rebind / unmap)
pmap look: va=0x02000000 no entry
[LA64U] KERNEL refill (plv0) badv=0x02100000 era=0x00225c38 -> ...
[Ark RTOS] FATAL: ... ecode=0x0
```

Root cause: QEMU 9.2.3's `invtlb 3, $zero, <va>` (invalidate by VA) drops **every** entry of every page size at that VA, including the App window's PS=20 entry at MTLB+2; and `pmap test` ends by revoking its own dynamic mapping and doing an invalidate-by-VA. More expensive is `activate()`'s short-circuit: when `s_pg_app_space == space` it returns 0 saying "already installed" even though the entry is gone — a textbook silent wrong answer.

Two-step fix (both in `kernelsrc/port/loongarch/la64/arkrtos_port.c`):

1. New `la_pg_assert_window()`: rewrite the window entry as-is from `s_pg_app_space` -> `la_pg_app_frame()` (`la_tlb_write(ARKRTOS_QEMU_APP_BASE, 20u, LA_MTLB_INDEX + 2u, ...)`), called after each of the two invalidate-by-VA sites in `unalias()`. Content unchanged, cost one `tlbwr`.
2. `activate()`'s "already this space" short-circuit first calls `arkrtos_port_paging_lookup(ARKRTOS_QEMU_APP_BASE, 0, &probed, 0)` to confirm the entry still exists and the PPN matches `la_pg_app_frame(space)` before returning 0; otherwise it rewrites as usual.

After the fix the same command chain (`pmap test` -> `look` -> `cu` -> `dyn`) is all green and `look` shows `entry=2050 ps=20 ppn=0x02000000` again. This also explains why it only appeared "after a self-test that invalidates" — booting straight into the window never sees it.

#### 5.19.4 Gate: pins P / Q with self-checks

| pin | Assertion |
|---|---|
| P | `arkrtos_paging_user_copy` has the wraparound test, `((rom_start == 0u) && (ram_start == 0u))`, `space != installed`, byte loops in both directions, `if((write != 0u) ||`; `*_task` has `p_task->is_priv != 0u`, `arkrtos_paging_space_of(p_task)`, `arkrtos_port_paging_space()`; `copy_from_user` has `arkrtos_task_get_current()`; the shell has a `pmap cu` branch, five probe strings and the PASS string; mpu.h has both fallback macros |
| Q | the port has `static void la_pg_assert_window(void)`, `unalias` calls it, `activate` contains `lookup(ARKRTOS_QEMU_APP_BASE` and `probed == la_pg_app_frame(space)` |

The self-check here has a real pitfall: the first mutation string was `... < len` -> `... < lenX`, and the pin criterion is substring containment, so `lenX` still contains `len`; the mutation did not land yet the self-check reported "pin is vacuous". Rewriting it as `(0xFFFFFFFFu - uva)` -> `(0xFFFFFFFFu - uvaMut)` broke the criterion for real. **A mutation string must destroy the asserted substring itself, not its prefix or suffix.**

#### 5.19.5 Explicitly not done

- **The SVC handlers were not converted**: the boolean checks in `arkrtos_kernel_check.h` are unchanged; `copy_*_user` only delivers the primitive plus self-tests, it does not move the whole layer onto controlled copies.
- **No fixup table**: a mid-copy failure returns a negative value; there is no "already copied N bytes" partial-success semantics.
- **No copy-on-write / user page swap-out**: everything inside the window is a fixed board frame, permanently resident.
- **No performance work**: byte-wise `volatile` copy, not `memcpy` throughput.

### 5.20 Task exit-code channel (U-8, 2026-11-17)

#### 5.20.1 What was owed

After U-6 the shell could move user addresses into the kernel in a controlled way, but `exec` still only reported "finished, took N ms, in which space". To judge a program's success a script had to grep the strings the program printed — what the program **said**, not its **conclusion**. Linux's answer is `exit_group(status)` plus `wait()`. This step does the kernel half first (exit code plus ledger), and the shell-side `wait` was added the same day (§5.20.7) — it **polls the task table**, it is not POSIX semantics: no parent/child relation, no zombie queue, and no "wait for any child". The kernel half is:

- `THREAD_CTRL` (SVC `0x1B`) gained sub-command **4 = `ARKRTOS_THREAD_SUB_EXIT_CODE`**, with `p[1]` the exit code (`int32`, negatives preserved). Behaviour equals sub-command 3 (`EXIT`) — both end the calling task; the only difference is "whether there is a readable code".
- The code lands in the **TCB** first, then the **loader** takes it during "the one observation where the task became `INVALID`" and stores it in the instance ledger; the shell's `exec` reads the ledger when printing the closing line.

#### 5.20.2 Switch and size

| Item | Content |
|---|---|
| Switch | `ARKRTOS_USE_EXIT_CODE` (`config/kconfig/Kconfig.features`; default **0** in `arkrtos_features.h`) |
| On where | only `board/qemu_loongarch64/arkrtos_board_config.h` (`#undef` + `#define ... 1`) |
| Off cost | sub-command macro, two TCB fields, the `*_internal` implementation, the SVC branch, the shell's coded print and two ELF ledger fields are all removed by `#if` => **RV32 image `text 235828 / data 128 / bss 628228`, byte-identical to after U-6** |
| On cost | 8 bytes per TCB (4-byte code + 1-byte flag + 3 bytes padding), image about +240 B (first ungated version measured `text 236068` on RV32, i.e. +240) |

`arkrtos_thread_exit_code()` is **declared and implemented in both builds**: with the switch off it degrades to `(void)code; arkrtos_thread_exit();`, so App call sites need no `#if` (a macro switch should not force users to edit sources).

#### 5.20.3 Why no callback inside the exit path

Task suicide happens **inside the scheduler's switch path** (`arkrtos_thread_exit_internal()` never returns). Calling the loader there would mean the switch path knows about the ELF ledger, holds its lock, and guarantees the outgoing stack is still usable — U-2 already stepped on "touching the window in a switch path eats someone else's frame". So the exit point writes two TCB fields and **notifies nobody**; the loader does lazy cleanup:

```
elf_slot_live(space)               # reached by load / query / exec wait loop
  └ id = s_elf_task[space]
    └ status == INVALID ?          # precisely "task dead, slot not yet reused"
        arkrtos_task_exit_code(id, &code)   # write the ledger only if a code exists
        s_elf_task[space] = 0
```

`exit_code_set` exists for exactly one reason: `exit code 0` is a **valid conclusion** and must not be confused with "never reported". When nothing was reported the shell still prints the original codeless line (`finished after N ms (space N)`) and **does not invent a 0 that looks like an exit code**.

#### 5.20.4 Measurements (QEMU LA64, executed)

The `exec` wait loop is 20 ms per round and calls `arkrtos_elf_running_in(space)` each round, which triggers `elf_slot_live`, so the code is usually collected on the first poll after the task dies. `hello.c` deliberately uses **argc as the exit code**, so the program's own printed argc and the `exec` exit code corroborate each other:

```
$ exec /mnt/ram/hello one two
[hello] entry sp=35635200 argc=3
[hello] argc=3
[hello] bye, exit code = argc
[ELF] /mnt/ram/hello: finished after 0 ms (space 0, exit code 3)

$ exec /mnt/ram/hello
[hello] argc=1
[ELF] /mnt/ram/hello: finished after 20 ms (space 0, exit code 1)
```

Other criteria in the same run: `utest: 13 matched, 13 passed`, `pmap u1` / `u2` / `test` / `cu` still PASS, `dyn slot(s) in use=0`, `SHELL-DRIVE OK: all 3 commands matched`.

> One **measurement environment** pitfall (not a kernel defect): this round `qemu_shell_drive.py` ran three times in a row and each time "connected over TCP but received not one byte in 90 s". The same image with `-serial file:` immediately showed the full banner and prompt => the kernel is fine, it was a host-side TCP chardev race. **Criterion: an empty `buf` does not mean the kernel is dead**; confirm once through a file serial before deciding whether to retry or read code.

#### 5.20.5 Gates

`tools/elf_gate.py` gained **pin F** (8 files, ring-by-ring assertions): `svc_abi.h` has the sub-4 macro -> the TCB has two fields before `is_priv` -> `arkrtos_task.c` has the implementation, the `case`, and `arkrtos_thread_exit_code_internal((int32)p[1])` -> `arkrtos_elf.h` ledger fields -> `arkrtos_elf.c` calls `arkrtos_task_exit_code(id, &code)` -> the shell has `exit code %d` -> the user API is declared -> `hello.c` uses `ARKRTOS_THREAD_SUB_EXIT_CODE` with `params[1] = (ark_u32)argc;`. Pin F self-checks (`"exit code %d"` -> `"exit code X%d"`) and reports "pin is vacuous" if the self-check fails.

> The same lesson a second time: the first mutation string was `"exit code %d"` -> `"exit code %dX"`, the criterion is substring containment, `%dX` still contains `%d`, so **the mutation did not land** (same as §5.19.4).

**Pin F2 (`wait` and main-return conversion)**: 8 assertions over two files — `cmd_wait` is defined inside `#if (ARKRTOS_USE_EXIT_CODE == 1)`, the registry has `ARK_SHELL_CMD("wait", cmd_wait` with `min_args` 3, it refuses itself (`arkrtos_current_task_id`), it has `no such task`, it tests `ARKRTOS_TASK_INVALID` for completion, it calls `arkrtos_task_exit_code`, and the two print strings `exited (exit code %d)` and `exited (no exit code reported)`; `arkrtos_app_main.c`'s `arkrtos_app_exit` calls `arkrtos_thread_exit_code(code)` when the switch is on and `arkrtos_thread_exit()` in the `#else`. F2 has two self-checks.

**Pin F2b (two more exit paths)**: the mini-program SDK (`arkrtos_mini_main.c`'s `arkrtos_mini_exit(code)`) and downloadable modules (`arkrtos_modld.c`'s `mod_task_tramp`) — the former requires `exit(code)` to call `arkrtos_thread_exit_code(code)` inside the gate, the latter requires the entry return value to be **caught** first (`rc = (int32)p_fn(...)`) and then handed over (`arkrtos_thread_exit_code_internal(rc)`). "Is there an `#if`" cannot catch "code received then dropped", so the assertions sit on the catch and the hand-over, each with a self-check.

Pin F's print-string assertion was also **narrowed** from `"exit code %d"` to `"finished after %u ms (space %u, exit code %d)"`: `cmd_wait` also contains `"exit code %d"`, so without narrowing, the "corrupt the exec site" mutation would no longer fail pin F and the self-check would silently go vacuous (hit once this round).

#### 5.20.6 Explicitly not done

- **`wait` is not POSIX `wait()`**: no parent/child relation, no zombie queue, and the code is not delivered by the kernel. `wait <task id> [timeout ms]` is a shell-side 20 ms poll of the task table that **read-only** fetches the TCB code once `status` becomes `ARKRTOS_TASK_INVALID`. So it is not "reaping a child", and it cannot "wait for any child" (no such concept); after a slot is reused the code read belongs to the new task.
- **driver_sdk is not wired** (a trade-off, not a gap): driver tasks are not "run to completion" programs, they have no `exec` / `wait` observer, so a code in the TCB would have no reader. `app_sdk` and `mini_sdk` are both wired (the C library `exit()` code is converted to `arkrtos_thread_exit_code(code)`), and downloadable modules are forwarded by the loader after `module_main` returns (`arkrtos_thread_exit_code_internal(rc)`).
- **The code is only valid until the TCB slot is reused**: if a burst of create/delete happens right after the task dies, the code is lost (the 20 ms exec poll makes this practically unreachable, but there is no mechanism-level protection).
- **Only the LA64 board enables it**: `board/qemu_loongarch64/arkrtos_board_config.h` redefines `ARKRTOS_USE_EXIT_CODE` to 1 and the command line cannot turn it off; the RV32 board config does not enable it, so the 32-bit side only has the "off build unchanged" reading, **there is no RV32 QEMU reading with the switch on**.
- **ARM side compiles only, never on hardware**: `example/stm32f427/app_sdk/HELLO_APP/GCC` compiles and links `build/hello_app.elf` both off and on (`DEFS="-DARKRTOS_USE_EXIT_CODE=1"`); the mini-program `HELLO_MINI/GCC` also compiles both ways (off 484/8/28, on 480/8/28 — smaller when on because the "ignore the code and just exit" wrapper is gone), with no hardware reading for either.

#### 5.20.7 Readings: `wait` and main-return conversion (2026-11-17)

From this round `tools/qemu_shell_drive.py --script` supports **pipe expectations** (`command | expected substring | expected substring 2`); without a pipe it only sends. This has to be recorded honestly: **`SHELL-DRIVE OK` obtained through `--script` before this round had an empty expectation set — it only proved the commands were sent and those words appeared in the echo.**

LA64 default build (`build/qemu_la64_zero`: text 367744 for the `wait` change, **367824** after wiring the mini-program and module exit-code forwarding / data 416 / bss 767508); five criteria passed on the first run:

| Command | Expected substring | Observed echo |
| --- | --- | --- |
| `exec /mnt/ram/hello one two` | `exit code 3` | `finished after 0 ms (space 0, exit code 3)`, hello on task 4 |
| `wait 4` | `exited (exit code 3)` | `task 4 exited (exit code 3)` |
| `wait 5 100` | `still running after 100 ms` | `task 5 still running after 100 ms (status WAIT)` |
| `wait 47` | `no such task 47` | `wait: no such task 47` |
| `wait 0` | `usage` | usage string |

Module path (`ld /mnt/ram/modhello.o alpha 42`): the example module's `module_main` now `return argc;`, and the loader's exit path forwards it as the task exit code, so `wait 4` -> `task 4 exited (exit code 3)` — a **non-zero** reading, so 0 and "never reported" are distinguishable in the output (the never-reported line is `exited (no exit code reported)`, measured this round before the module wiring).

The mini-program (`mini_sdk`) path only reaches compilation: its host is an ARM project and there is no board reading here, so in the table it is "wired, not on hardware" — do not read it as "mini-program exit codes verified".

**Off-build zero change** is proven on RV32 byte for byte: the current tree (with the LA64 `wait` and app_main changes present, but `ARKRTOS_USE_EXIT_CODE` 0 on RV32) builds text 235828 / data 128 / bss 628228, and `objcopy -O binary` gives sha256 `2251eb0996a0485778da8e24e82a54596e4de35024d807b3fd0a4cd2a1b807bd`; a tree unpacked separately with `git archive HEAD` (`/d/tmp_ark_head2`) built the same way yields the **same sha256**. LA64 cannot prove this because that board hard-wires the switch to 1 (§5.20.6).

### 5.21 4 KB page-frame pool (U-3, first stage, 2026-11-17)

#### 5.21.1 What was owed

U-1 gave each App its own address space, but **where frames come from** was hard-wired: `space n -> APP_BASE + n * APP_SIZE` (2 MB stride). So three things were impossible:

- space number bound to frame number, so deleting an App never returned its frame (spaces could not be reclaimed);
- 2 MB granularity is meaningless for demand paging — a fault can only fall on a 2 MB boundary, and a `PS=20` entry is either wholly valid or wholly invalid;
- the kernel had no "borrow a page" interface, so future drivers, shared memory and page cache would each need their own scheme.

This stage only adds the first layer: **a 4 KB frame pool with alloc/free/count**. It deliberately leaves the App window mapping (still one `PS=20` per space) and every existing behaviour untouched: with the switch on the window is still that same entry and the `pmap u1/u2` readings are word-for-word identical.

#### 5.21.2 Switch and geometry

| Item | Content |
|---|---|
| Switch | `ARKRTOS_USE_PAGING_FRAMES` (default **0** in `arkrtos_features.h`; `depends on ARKRTOS_USE_PAGING` in `Kconfig.features`; board `#undef/#define 1`) |
| Off | the port only has four stubs returning `-1`/`0`, **not one byte of .bss** (RV32 off-build `text 235828 / data 128 / bss 628228`, byte-identical) |
| Pool | `ARKRTOS_QEMU_FRAME_BASE = 0x04000000` (64 MB), `ARKRTOS_QEMU_FRAME_COUNT = 2048` (8 MB) |
| Bitmap | `static uint32 s_fr_bits[(COUNT + 31)/32]` = 64 words = **256 B**, plus an `s_fr_used` counter |
| Mapping | `la_mmu_init()` adds a `PS=22` identity mapping for the pool at `MTLB[2059]` (`LA_MTLB_INDEX + 11`), avoiding the eight dynamic-mapping slots (2051..2058) |
| Compile-time guard | base must be 8 MB aligned, `1 <= COUNT <= 2048`, otherwise `#error` |

Why 8 MB alignment: a `PS=22` entry covers 2^23 bytes, so VA and PA must both be aligned to 2^(22+1). Why the identity mapping is mandatory: in paging mode the kernel accesses frames by **physical address**; without that entry it could only do so during the `DA=1` window, which ends early in boot, so allocated frames would be black holes the kernel cannot touch and the self-test pattern write would fault immediately.

Why `0x04000000` and **not** `0x03000000`: the latter is `pmap test`'s dynamic-mapping target VA (`PMAP_TEST_VA`). A `PS=22` static entry and a 4 KB dynamic entry on the same VA means whichever wins depends on entry order — a random wrong answer. The first version did put the pool at `0x03000000`; `pmap test` still reported PASS (it happened to hit the dynamic entry), but two mechanisms sharing one VA is itself the defect. Changing the base is the fix, not "the test happened to pass".

#### 5.21.3 Interfaces and return codes

Four port interfaces (declared in `arkrtos_hal.h`, forwarded by `arkrtos_paging.c` to `arkrtos_paging_frame_*`, macro `(-1)`/`(0u)` when off):

| Interface | Return |
|---|---|
| `arkrtos_paging_frame_alloc(count, &base)` | `0` success (`base` = first frame PA); `-1` bad parameter (`count == 0` / over total / null `p_base`); `-2` no **contiguous** free run that long |
| `arkrtos_paging_frame_free(base, count)` | `0` returned; `-1` outside the pool / not 4 KB aligned / `count` out of range; `-3` the span **contains a frame that was not allocated** (nothing is touched) |
| `arkrtos_paging_frame_total()` | total frames (0 when off) |
| `arkrtos_paging_frame_used()` | allocated frames (0 when off) |

Three deliberate "no guessing" rules:

1. Allocation must return a **contiguous** run (a future 2 MB window load needs one block); otherwise `-2`, never "here is part of it";
2. first-fit, scanning low to high, with **no defragmentation** — moving frames someone is using is not something an allocator should do quietly;
3. free validates everything before changing anything: if any frame in the span was already free the whole call is refused (`-3`). Otherwise one frame would be considered owned by two holders, and that bug only shows up much later.

#### 5.21.4 QEMU measurements (2026-11-17)

```
$ pmap frame
pmap: frames total=2048 used=0 free=2048

$ pmap ftest
pmap: frame alloc 1 rc=0 base=0x04000000
pmap: frame alloc 3 rc=0 base=0x04001000
pmap: frame free 1 rc=0
pmap: frame double-free rc=-3 (want -3)
pmap: frame free outside rc=-1 (want -1)
pmap: frame free 3 rc=0
pmap ftest: PASS (alloc/free/double-free/pattern, used back to 0)
```

`pmap ftest` criteria in order: a 1-frame and a 3-frame contiguous allocation both succeed; each of the four frames gets a 64-word pattern (`0xA5A50000 ^ (frame<<8) ^ k`) **and is read back word by word**; double free returns `-3`; free outside the pool returns `-1`; after both are returned `used` is back to its initial value. The pattern write/read-back is essential — it verifies both "the allocator accounting is right" and "the pool's `PS=22` identity mapping really works"; without it an implementation that accounts correctly but whose frames are unreachable from the kernel would also PASS.

Regression in the same boot (word for word unchanged):

```
$ pmap test      -> pmap test: PASS (map / unmap / rebind / unmap)
$ pmap u1        -> pmap u1: PASS - same VA, two frames   (entry=2050 ps=20)
$ pmap u2        -> pmap u2: PASS - two instances, two spaces, neither frame overwritten
$ utest          -> utest: 13 matched, 13 passed, 0 failed, 0 skipped
$ exec /mnt/ram/hello one two
                 -> [ELF] /mnt/ram/hello: finished after 0 ms (space 0, exit code 3)
```

#### 5.21.5 Gate

`tools/paging_gate.py` gained **pin R** (source pin with two anti-false-green self-checks): `s_fr_bits` bitmap and the `run == count` contiguous-run test; both `frame_free` refusals `-1`/`-3`; `la_tlb_fill(ARKRTOS_QEMU_FRAME_BASE, 22u, LA_MTLB_INDEX + 11u, ...)` in `la_mmu_init()`; `(-1)` fallbacks and the declaration in `arkrtos_hal.h` / `arkrtos_mpu.h`; the `arkrtos_paging.c` wrapper really forwarding; and the shell's `pmap frame` / `pmap ftest` plus the PASS string.

Two self-checks: change `run == count` to `run =X= count` (the pin must report "no contiguous-run search"); change the PASS string to `PASSX` (the pin must report "PASS string missing").

**The self-check itself hit a pitfall**: the first version changed `run == count` to `run == countX` and the pin **still passed** — because `"run == count"` is still a prefix of `"run == countX"`. A mutation string must destroy the judged substring itself, not merely append a suffix.

The `ARKRTOS_USE_PAGING_FRAMES` gate hangs on pin R in `paging_gate.py` and **adds no `ci_gate` item** (same convention as U-8).

#### 5.21.6 Explicitly not done

- **The App window is still one `PS=20` per space**: this stage is only "where frames come from", not "how the window is loaded page by page". Slicing the window into 4 KB pages needs one `PS=12` entry per page (2048 STLB entries hold 2 MB = 512 pages, 2 per set), and `activate` / `la_pg_assert_window` / the `pmap u1/u2` criteria all change with it — a separate stage.
- **No demand paging**: the "swap one in on demand" branch in `la_refill_c()` is not written.
- **Allocated frames have no owner**: this stage does not take over the App window, so nothing calls `frame_alloc`. The real users are the next stage's window load plus exit release.
- **No reclaimer check**: whoever allocates returns; the pool does not record "which space uses which frames".
- **Only the LA64 board enables it**: the RV32 board config does not, so the 32-bit side only has "off build unchanged".

### 5.22 Page-level App window (U-3, second stage, 2026-11-17)

#### 5.22.1 What was owed

§5.21 gave a frame pool but no user: the App window was still **one** `PS=20` (2 MB) entry per space, space number = frame number (`space n -> APP_BASE + n * 2 MB`). So:

- frames did not come from the pool; space and physical address were still bound, and `pmap frame`'s `used` stayed 0 forever;
- no page granularity. A 2 MB entry has only "whole block valid / whole block invalid", so demand paging (U-5) had nowhere to land.

This stage turns the window into **512 page mappings**: each address space takes 512 frames (2 MB) from the pool as one block and lays the window out as 256 `PS=12` entries. **Still eager, still no return** — it changes "how the window is loaded", not "when" or "how to reclaim".

#### 5.22.2 Geometry: one PS=12 entry covers two adjacent pages

LoongArch TLB entries come in pairs: `TLBELO0` covers `vaddr`, `TLBELO1` covers `vaddr + 4 KB`. Therefore

```
2 MB window = 512 pages = 256 PS=12 entries
set = (VA >> 13) & 0xFF; window base 0x02000000 -> set 0
entry = way * 256 + set   => 256 entries exactly fill one STLB way (256 sets)
```

The window owns **way 0**. That raises a problem which must be solved together: the two 4 KB UART pages (kernel UART and App UART, both in set 0) used `la_tlb_fill()` (whose way is **random**); one collision with way 0 evicts the window's first mapping, and the symptom is an App faulting on its first fetch to an address that "is obviously mapped". So with this stage on, the two UART pages take fixed ways: kernel UART **way 7**, App UART **way 6**.

With the switch off (`ARKRTOS_USE_PAGING_PAGES = 0`) these two `#define`s do not compile and `la_tlb_fill()` is unchanged.

#### 5.22.3 Switch flow and three "no guessing" rules

`arkrtos_port_paging_activate(space)` (page-level build):

1. `la_pg_space_ensure(space)`: the first time a space is installed, take `LA_PG_WIN_PAGES` (512) frames from the pool as one block; if unavailable `return -3` and **not one window entry is touched** — half a window (half valid, half refilling) is the hardest failure to diagnose;
2. same space, first entry PPN == that space's frame base and `ps == 12`: return 0 directly (the space number alone is not enough; an `invtlb` from another path can drop the entry, see §5.18);
3. `la_pg_drop_window()`: issue `invtlb 3` over the whole window VA 4 KB at a time. QEMU's softmmu records translations by VA, and `tlbwr` only clears its own 8 KB **with the odd-page address computed wrong** (`addr & pagesize`), so a window switch must explicitly invalidate 512 times;
4. `la_pg_install_space(space)`: 256 `la_tlb_write(va, 12u, ...)`;
5. spot-check **first and last page**: if either PPN / ps mismatches, `return -2` and `s_pg_app_space` is not changed (reporting an error and staying put beats the lie "switched").

Step 5 had a pitfall: `lookup` returns the PPN of the entry's **TLBELO0 (even page)**, so the expected value for the last page `0x02000000 + 2MB - 4KB` is the **even base** of that 8 KB pair, `base + 2MB - 8KB`; writing the last page itself gives a false failure (first QEMU run reported `pmap u1: rc1=-2`, after the fix `rc0=0 rc1=0`). A comment is left in the code.

Frame origin and ownership: `static uint32 s_pg_space_base[ARKRTOS_PAGING_APPS_MAX]`, `0` = not yet allocated; ~~taken and never returned~~ (honestly registered as debt at the time; **reclaim was added in §5.24** — not a "quietly returned and possibly taken by someone else" implementation: reclaim strictly does "drop window entries first, then return frames").

#### 5.22.4 Window VA moved out of the shell

In the page-level build the "space number -> VA" equality is gone (the VA is always the window base; the frame base only exists physically), so a new port interface `arkrtos_port_paging_window_va()` (-> `arkrtos_paging_window_va()`, fallback `(0u)` when off) was added. The shell's `pmap u1` / `pmap u2` / `pmap cu` used to hard-code `0x02000000` in three places; all now read this interface. The window VA is a port property, not something the shell should know.

#### 5.22.5 QEMU measurements (2026-11-17)

After boot, `pmap frame`'s `used` goes from 0 to **512** — the frame pool finally has a real user. Verbatim (`build/s2_run2.log`, `--boot 25 --timeout 4`, 7 commands):

```
$ pmap frame
pmap: frames total=2048 used=512 free=1536

$ pmap look 0x02000000
pmap look: va=0x02000000 entry=0 ps=12 ppn=0x04000000

$ pmap u1
pmap u1: va=0x02100000 space0=0xA5A50001 space1=0xA5A50002
pmap u1: frame0=0x04000000 frame1=0x04200000
pmap u1: rc0=0 rc1=0
pmap u1: look0 entry=128 ps=12 ppn=0x04100000
pmap u1: look1 entry=128 ps=12 ppn=0x04300000
pmap u1: PASS - same VA, two frames

$ pmap u2      -> PASS - two instances, two spaces, neither frame overwritten
$ pmap cu      -> PASS - from/to user, refusals -1/-2/-3/-4, kernel survived
$ pmap test    -> PASS (map / unmap / rebind / unmap)
$ utest run    -> 13 matched, 13 passed, 0 failed; assertions 133 run / 0 failed
```

Three readings must be read separately:

- `pmap look 0x02000000` reports `ps=12` (not 20) — the window really changed its mapping form;
- `used=512` and `free=1536` — each space takes a whole 2 MB, and space 0 took it in `la_pg_boot_map()`;
- `pmap u1`'s `look0 entry=128`: set 0, way 0, entry 0 = `0*256+0` (the first entry); `look1 entry=128` for the same reason, because both spaces' **same VA** is on the first entry — same number, different PPN (`0x04100000` vs `0x04300000`), which is exactly "one VA, two physical memories".

`pmap u1`'s VA is `0x02100000` (window + 1 MB), which pair it falls on is computed by the port, unrelated to the "last page is TLBELO1" pitfall; both reads here are even pages.

The first log (`build/s2_run1.log`) also has `pmap ftest` under the page-level build: the `used` baseline is 512 (not 0), `pmap: frame alloc 1 rc=0 base=0x04200000`, and the closing line is still `PASS (alloc/free/double-free/pattern, used back to 512)` — the pool's own contract does not change because the window uses it.

RV32 off build: `text 235828 / data 128 / bss 628228`, **byte-identical**.

#### 5.22.6 Gate

`tools/paging_gate.py` gained **pin S** (two self-checks), covering eight places:

- three switch sites: `arkrtos_features.h` default 0 / `Kconfig.features` `config ARKRTOS_USE_PAGING_PAGES` with two `depends on` (PAGING and FRAMES) / board `#define ARKRTOS_USE_PAGING_PAGES     1`;
- port: `LA_PG_WIN_ENTRIES` geometry, the combined guard `#error "ARKRTOS_USE_PAGING_PAGES=1 requires ARKRTOS_USE_PAGING_FRAMES=1"`, `frame_alloc(LA_PG_WIN_PAGES, &base)` plus `return -3;` in `la_pg_space_ensure`, `la_tlb_write(va, 12u, LA_STLB_INDEX(va, LA_PG_WIN_WAY),` in `la_pg_install_space`, `la_tlb_inval_page(` in `la_pg_drop_window`, `return -2;` plus the last-page expectation `(s_pg_space_base[space] + ARKRTOS_QEMU_APP_SIZE - 0x2000u)` and `(probed_ps != 12u)` in `activate`, `la_pg_boot_map();` actually called, and the two fixed UART ways;
- **the old PS=20 path is still there**: `la_tlb_write(ARKRTOS_QEMU_APP_BASE, 20u, LA_MTLB_INDEX + 2u` appears >= 2 times (one each in `la_mmu_init` and `la_pg_assert_window`; without it the default build has no window mapping);
- forwarding chain: hal declaration and `(0u)` fallback, mpu.h declaration and fallback, `paging.c`'s `window_va` really forwarding to the port, and >= 3 shell sites using `arkrtos_paging_window_va()`.

Two self-checks: change `#define LA_PG_WIN_ENTRIES` to `LA_PG_WIN_ENTRXIES`; change `LA_PG_WIN_PAGES` inside `frame_alloc(LA_PG_WIN_PAGES, &base) != 0` to `LA_PG_WIN_PAGEZ` (destroying the judged substring itself, not appending).

`ARKRTOS_USE_PAGING_PAGES` also hangs on `paging_gate.py` and **adds no `ci_gate` item** (same convention as U-8 / pin R).

#### 5.22.7 Explicitly not done

- **No demand paging (U-5)**: load still hands out 512 frames first and lays the whole span. `tlb_refill_entry` has no "BADV inside the window => swap one in" branch, and that entry currently **does not save general registers**, so adding the branch requires completing save/restore first — a separate stage.
- ~~**No space reclaim**~~: at this stage frames were taken and never returned, so once spaces ran out the next request was `-3`. **Added in §5.24** (`arkrtos_paging_space_release`; the loader reclaims the space's old window before activate). Page replacement **was added in §5.26** (the `ARKRTOS_USE_PAGING_SWAP` build; the default still falls back to the original fatal path).
- **No ASID in the default build**: switching spaces still does a whole-span `invtlb` (512 times). The U-7 ASID build exists and was measured (§5.28), but cross-core TLB shootdown is still out of reach.
- **The window owns way 0**: kernel UART / App UART moved to way 7 / 6 to get out of the way, but any other entry entering the STLB through `la_tlb_fill()` could still compete.
- **Only enabled on the LA64 board**: the RV32 side only has "off build unchanged".

### 5.23 Demand paging (U-3 third stage / U-5, 2026-11-17)

#### 5.23.1 What was owed

After §5.22 the window had page granularity but was still **eager**: `activate()` took all 512 frames and filled 256 entries. So "how much memory the App uses" and "how big the App is" were still unrelated numbers — a 2 MB window paid 512 frames even if it touched 4 KB.

The fault handling layer was missing not just code but three **preconditions**:

- `tlb_refill_entry` never **saves general registers**. The `la_refill_c()` it calls has only two exits: switch to another task's frame, or halt. Demand paging is different — after installing the entry it must `ertn` back to **the faulting instruction** and retry, so the interrupted registers must be restored exactly;
- the refill context (`TLBRERA.ISTLBR = 1`) exposes different CSRs than normal (see 5.23.2);
- assembly: §5.22 had the window "owning way 0, way number hard-coded", while demand paging needs the hardware `tlbfill` to choose set and way itself (see 5.23.4).

This stage still **does not return frames**: it changes "when to load", not "how to reclaim after loading". Reclaim is added separately in §5.24 (page-level build returns a whole block, demand build returns pair by pair).

#### 5.23.2 Three silent wrong answers (all hit in QEMU)

The difficulty here is not logic but three shapes that **run but answer wrong**. Each surfaced exactly once in a single real run and is worth pinning down:

1. **You cannot install entries in the refill context with `TLBEHI` + `tlbwr`.** With `ISTLBR = 1`, `helper_tlbwr` / `helper_tlbfill` only honour `CSR_TLBREHI / TLBRELO0 / TLBRELO1`, ignoring `TLBEHI / TLBELO0/1`. Measured shape: writing `TLBEHI` then `tlbwr` in the refill handler installs the entry at the hardware-filled `TLBREHI` (= the faulting address's VPPN) with `TLBELO` taken from the **stale** `TLBRELO0/1` => the entry has **V = 0**. The next access hits a V=0 entry, QEMU reports `TLBRET_INVALID` (**not** `TLBRET_NOMATCH`, so `ISTLBR` is not set) => `eentry` => `la_trap_c` treats it as a fatal PIS exception and halts: `FATAL ecode=0x2 (PIS) era=elf_memcpy`. The correct shape is the usual hardware refill idiom: write `TLBREHI / TLBRELO0 / TLBRELO1` then `tlbfill` (`TLBREHI.PS` is in bits[5:0] and VPPN starts at bit13, so OR-ing the page base with `12` gives the complete value).
2. **`CSR.SAVE0` (0x30) is unusable on QEMU 9.2.3.** The spec makes it optional; QEMU reads back **0**. The first version used it to stash `sp`, and the symptom was `sp = 0` in `la_refill_c`, dying a second time: `KERNEL refill (plv0) badv=0x15591570 era=arkrtos_sched_activate`. Only after moving to a static slot did it progress.
3. **You cannot use a register you need to save as the frame base.** The second version used `$t0` as the frame pointer: `la.abs $t0, <frame>` already **destroys the interrupted `$t0`**, so what `st.d $t0, ...` later stores is the frame address. Extremely subtle — boot, load and the first App all behaved, until `elf_memcpy` (where GCC uses `$t0`/`$t1` as source/destination pointers) faulted for the first time: source and destination pointers were shifted by a whole segment, the loop terminator no longer equalled `n`, and the **2 MB window was written 8 KB at a time past its end**, stopping at `badv=0x02200000 era=elf_memcpy`. Located by temporarily instrumenting the loader and disassembling (`21f4e0`–`21f504` show the loop using `$t0` as the source pointer). The decision was **`$r21`**: LoongArch psABI reserves it (the kernel and psABI-compiled Apps never use it, and the comment in `example/*/start.S` says the same), so it can be used as a pointer and need not be restored. The frame is 256 bytes, 16-byte aligned, GPRs only (`ERA` / `PRMD` stay in CSRs).

#### 5.23.3 Implementation: switch, granularity, ledger, flow

Three switch sites: `ARKRTOS_USE_PAGING_DEMAND` (`arkrtos_features.h` default 0 / `Kconfig.features` `config ARKRTOS_USE_PAGING_DEMAND` with `depends on` PAGING and PAGES / board default 0). The port has two combined guards: `=1 requires ARKRTOS_USE_PAGING_PAGES=1` and `=1 requires ARKRTOS_USE_PRIV=1`.

Granularity is **one 8 KB pair**, not one page: a `PS=12` entry yields two pages (`TLBELO0` covers `vaddr`, `TLBELO1` covers `vaddr + 4 KB`), and "half an entry" cannot be expressed => take both frames or install nothing.

The ledger is `s_pg_pair_pa[space][256]` (0 = this pair has not been touched). In the demand build `s_pg_space_base` is always 0 — a space no longer has "one whole 2 MB base", physical pages are taken pair by pair. This also changes the shell reading convention: `pmap u1` / `pmap u2` show `frame0` / `frame1` as `0x00000000` in this build (`look` reports `no entry ps=0`), and their PASS criterion relies on "the same VA reads two different contents and the other slot was not overwritten", not on frame numbers.

Flow:

- `activate(space)`: `invtlb` drops the old space's translations and only `s_pg_app_space` is changed — **not one entry is laid** and there is no "already this space" short-circuit (the truth in this build is `s_pg_pair_pa`; the short-circuit saves little and adds a lying path);
- first touch of a pair => `TLBRENTRY` => `la_refill_demand_c()`: read `TLBRBADV`, and if inside the window `frame_alloc(2u, &pa)`, record it, `tlbfill` one entry and `ertn` back to retry the instruction; outside the window / pool empty => `return 0` and the assembly falls back to `la_refill_c()` (the original report / kill path, which does not return);
- `la_pg_assert_window()` (re-lay after revoking a dynamic mapping): only re-fills the pairs **already paid for**.

This build deliberately **does not distinguish PLV**: kernel copies through the window (ELF load, `pmap` self-tests) and the App's own accesses take the same path, otherwise the loader's first write would die on "KERNEL refill -> fatal".

#### 5.23.4 `tlbfill` chooses a random way => the two MMIO pages must move into MTLB

§5.22 dodged the conflict with "window owns way 0, UART on way 7 / 6". That does not hold in the demand build: `tlbfill` with `pagesize == CSR.STLBPS` (12) goes through `set = get_random_tlb(0, 7)` — **the way is chosen by hardware at random** (`index = way*256 + set`, `set = (VA>>13) & 0xFF`). The window base `0x02000000` spans exactly one set (0..255) one entry each, so the window's own 256 entries cannot collide with each other; but **set 0 shares with kernel UART `0x1fe00000`** and set 1 shares with the App UART alias `0x02202000`, so the window's pair 0 (or 1) landing on that way evicts the console page.

Measured shape (twice, same form): `pmap u2` / `pmap test` fatal halfway with `badv=0x1fe001e5`. The fix moves the two MMIO pages into **MTLB** (`tlbfill` only touches STLB 0..2047 and never collides with MTLB), with slot assignment pinned in a comment in `la_mmu_init()`:

```
+0/+1     two kernel PS=22 large pages
+2        App whole block (non-page-level build, PS=20)
+3..+10   dynamic alias (LA_MTLB_DYN_FIRST, 8 pairs)
+11       page-frame pool (PS=22)
+12/+13   kernel UART / App UART alias (demand build only)
```

The first version put them at `+3/+4`, exactly competing with `arkrtos_port_paging_alias()` — `pmap test` registering a dynamic mapping evicted the console page (same shape, second occurrence), so they moved to `+12/+13`.

#### 5.23.5 Build and measured readings

The demand build gets its own `BUILD` directory; the baseline directory is untouched:

```bash
make -f example/qemu_loongarch64/Makefile -j8                      # baseline
make -f example/qemu_loongarch64/Makefile BUILD=build/qemu_la64_demand \
     EXTRA_CFLAGS=-DARKRTOS_USE_PAGING_DEMAND=1 -j8                # demand
```

`EXTRA_CFLAGS` goes into both `CFLAGS` and `ASFLAGS` — the `.S` also decides "whether the refill entry saves general registers" from the switch, so the assembly side must see board macros (`-include arkrtos_board_config.h` added to `ASFLAGS`; this alone changes not one byte of the default build, see 5.23.6).

Size: `size` reports text 366120 -> **366152** (+32 B), data 416 / bss 767508 unchanged (baseline `build/sde_final`, demand `build/qemu_la64_demand`).

Executed (`--boot 25 --timeout 6`, `build/s3_run1.log`):

```
$ pmap frame
pmap: frames total=2048 used=14 free=2034

$ exec /mnt/ram/hello one two
[ELF] /mnt/ram/hello: 1748 B, 2 segment(s), entry 0x02000000, sp 0x021FC000, argc 3, task 4, space 0
[hello] argv[0]=/mnt/ram/hello / [1]=one / [2]=two
[ELF] /mnt/ram/hello: finished after 0 ms (space 0, exit code 3)

$ pmap look 0x02000000
pmap look: va=0x02000000 no entry

$ pmap u1
pmap u1: va=0x02100000 space0=0xA5A50001 space1=0xA5A50002
pmap u1: frame0=0x00000000 frame1=0x00000000
pmap u1: rc0=0 rc1=0
pmap u1: look0 entry=0 ps=0 ppn=0x00000000
pmap u1: PASS - same VA, two frames

$ pmap u2
pmap u2: same VA 0x02000000 reads 0x00150064 / 0x00150064, other slot before/after 0xA5A50202 / 0x00150064
pmap u2: PASS - two instances, two spaces, neither frame overwritten

$ pmap cu      -> PASS - from/to user, refusals -1/-2/-3/-4, kernel survived
$ pmap test    -> PASS (map / unmap / rebind / unmap)
$ utest run    -> 13 matched, 13 passed, 0 failed; assertions 133 run / 0 failed
```

Three groups must be read separately:

- `used=14` instead of §5.22's 512 — the window pays per touched pair. One `hello` (two PT_LOAD segments + stack + argv area) touches very few pairs, and with the self-test's scratch space the total is 14;
- **`pmap look 0x02000000` reporting `no entry`** is the correct shape for the demand build, not a defect — after `activate` the window is empty and untouched pairs have no entry. The same for `pmap u1`'s `look0/look1 entry=0 ps=0` (it reads the post-switch space view);
- `pmap u1` / `pmap u2`'s `frame0/frame1 = 0x0` is a ledger convention (`s_pg_space_base` does not exist in this build), not "no frames" — the substance of the criterion is that the same VA reads two different contents in two spaces and the other slot is not overwritten after exit.

Off-build regression (baseline directory) all as before: `used=512`, `pmap look 0x02000000 entry=0 ps=12 ppn=0x04000000`, `pmap u1/u2/cu/test` all PASS, `utest 13/13`.

#### 5.23.6 The correct way to prove "off build unchanged"

This one hit a methodological error worth recording. The first comparison was "baseline image with changes sha256 != image rebuilt after `git stash` to HEAD", which suggested the new `-include` in `ASFLAGS` let `.S` see board macros. **That conclusion was wrong** — the two images differ anyway because each carries a `__DATE__` / `__TIME__` build-time string (`build : Nov 17 2026 17:12:43` inside `arkrtos_shell.o`).

The correct method is two steps:

```bash
# 1) pin the build timestamp (GCC honours SOURCE_DATE_EPOCH)
SOURCE_DATE_EPOCH=1600000000 make -f example/qemu_loongarch64/Makefile BUILD=<dir> -j8
# 2) strip debug info before comparing (DWARF line tables legitimately change with source edits)
loongarch64-newlib-elf-objcopy --strip-debug <dir>/ark_qemu_la64.elf <dir>/stripped.elf
sha256sum <head>/stripped.elf <now>/stripped.elf
```

Measured: HEAD and the modified workspace each produced a `stripped.elf` that was **byte-identical** (`027dcf53...`, 460264 B). The `-include` suspicion was also disproved: passing `EXTRA_CFLAGS` explicitly as `-DARKRTOS_USE_PAGING_DEMAND=0` (equivalent to "unconditionally let `.S` see board macros") produced the same hash.

The only remaining differences are two classes, neither behavioural nor size-related: the `__DATE__/__TIME__` string (unavoidably different without a pinned timestamp — HEAD itself rebuilt twice differs) and DWARF (sources changed, line tables follow).

#### 5.23.7 Gate

`tools/paging_gate.py` gained **pin T** (two self-checks), and this one **really compiles**:

- source assertions: three switch sites, the two port `#error`s, `s_pg_pair_pa`, `frame_alloc(2u, &pa) != 0` and `la_tlb_fill_refill(va,` in `la_pg_demand_fault`, `LA_CSRW(LA_CSR_TLBREHI` and `"tlbfill"` in `la_tlb_fill_refill`, `LA_CSRR(LA_CSR_TLBRBADV` in `la_refill_demand_c`, the MMIO slots `LA_MTLB_INDEX + 12u` / `+ 13u`, **the old path still present** (`LA_STLB_INDEX(... KUART_WAY)`), and on the assembly side `la.abs  $r21, la_refill_stack_top`, `st.d    $t0, $r21, 88`, `bl      la_refill_demand_c`, `ld.d    $sp, $sp, 16`, `ertn`, plus **`la.abs  $t0, la_refill_stack_top` must not exist** (pinning 5.23.2 item 3), and the old build's `la.abs  $sp, la_refill_stack_top` + `bl la_refill_c` still present;
- two self-checks: corrupt `s_pg_pair_pa`, and swap `$r21` back to `$t0`; pin T must fail both times;
- **real compilation**: `arkrtos_port.c` through `-fsyntax-only` with `-DARKRTOS_USE_PAGING_DEMAND=1`; `arkrtos_context.S` really assembled to `.o` with the same macros (`-fsyntax-only` does not cover assembly, and this must use `-c`, otherwise the whole class of "assembly written wrong" false greens is invisible).

Same convention as pin R / pin S: **no new `ci_gate.py` item**, the gate hangs on `paging_gate.py`.

#### 5.23.8 Explicitly not done

- ~~**Frames not returned**~~: at this stage the demand build only "pays per pair"; neither exit nor space switch reclaims. **Added in §5.24** (demand build frees `frame_free(pa, 2u)` pair by pair and clears the ledger); page replacement **added in §5.26** (switch `ARKRTOS_USE_PAGING_SWAP`, default 0).
- **No ASID in the default build**: switching still does a whole-span `invtlb`; the ASID build is §5.28 (U-7).
- **refill does not distinguish PLV**: kernel and App take the same path (5.23.3 explains why it must).
- ~~**No page replacement / eviction**~~: the default build still does "pool empty => `return 0` => original fatal path"; with `ARKRTOS_USE_PAGING_SWAP=1` it swaps out an 8 KB pair and retries (§5.26).
- **Measured on the LA64 board only**: the RV32 side only has "off build unchanged".
- **`pmap u1/u2` shows frame number 0x0**: the ledger in this build is `s_pg_pair_pa`, and the shell has no demand-build-specific reading (seeing every pair would need a new command, registered as optional).

### 5.24 Releasing a page-space window (U-3 leftover, 2026-11-17)

`paging_space_release(space)` undoes what `paging_space_activate` installed. Return codes:

| Code | Meaning |
|---|---|
| `0` | Released, or already free (idempotent) |
| `-1` | `space` out of range, or `PRIV == 0` (thread mode) |
| `-2` | No frame pool in this build (`PAGES != 1`) |
| `-3` | Caller `sp` lies inside the window being torn down |
| `-4` | Frame pool refused the free |

Two implementations exist:

1. **Whole-block**: `frame_free(base, LA_PG_WIN_PAGES)` frees the page-level window in one call.
2. **Per-pair on demand**: `frame_free(pa, 2u)` per pair, and each free clears its ledger entry `s_pg_pair_pa[space][i] = 0u`. This is what demand paging needs, because only some pairs may actually be resident.

**Order is not optional: retract the TLB entries before returning the frames.** Reversing it lets the MMU hand out a translation to a frame that has already been returned to the pool.

In the loader, `release` must run **before** `activate` of the next space. The gate pins this down by comparing source positions of `find` on the two calls, so a refactor that reorders them fails the check instead of silently corrupting the pool.

Readings (11 assertions):

```
pmap rel 1   -> used 512 -> 512   (idempotent, nothing to free)
pmap rel 0   -> used 512 -> 0
after exec   -> used 1024
```

`-3` (caller stack inside the window) has a source-level criterion only; it was never exercised at runtime, because no shell command can place `sp` inside the window.

Pin **U** covers the release path. The RV32 side only shows "off build unchanged", byte-identical: `7cf766ae...`.

### 5.25 Loading an ELF32 image on RV32 (U-4, 2026-11-17)

The RV32 side had no ELF loader; the LA64 loader in §5.10 assumed 64-bit ELF throughout. U-4 makes one translation unit serve both widths.

- **PMP window**: 1 MB at `0x80A00000`, same as the LA64 loader.
- **One TU, two tables**: the header layouts are selected at compile time by `__SIZEOF_LONG__`:

| Field | ELF32 | ELF64 |
|---|---|---|
| `EHDR` size | 52 | 64 |
| `PHDR` size | 32 | 56 |
| `e_phoff` offset | 28 | 32 |
| `e_phentsize` offset | 42 | 54 |
| `p_filesz` offset | 16 | 32 |

- `elf_gate.py`'s C-level criterion flips under U-4, and pin **G** covers 11 offsets.
- **`arkrtos_mpu_rom_window()` needed a new branch.** Without it the loader faulted with `mcause=1 mtval=0x02000000`: the MPU ROM window still described the old 64-bit image region, so the first fetch after the jump landed outside it.

Three defects appeared **only under a real run**:

1. **`-Ttext` fell back one page.** The linker placed `.text` a page lower than the loader's expectation. Fixed with `-Wl,-Ttext-segment=`.
2. **Sub-command 4 was not compiled in.** The build file listed the shell command but the object was missing from `KERNEL_SRCS`; the shell compiled, linked, and then **never returned** because the dispatch table pointed at an absent implementation.
3. **Register-then-demote-and-write-MPU race.** The loader registers the window, drops privilege, and writes the MPU in three steps; a trap between them could start an App whose window was not yet enforced. Fixed by wrapping the sequence in `ENTER_CRITICAL()` / `EXIT_CRITICAL()`.

Five consecutive runs, transcript:

```
entry sp=-2135965696
TASK:4717 task 8 exits
entry 0x80A00074
```

The default build changes in three places, all guarded:

- `ARKRTOS_MPU_ELF_WINDOW_*` conditionally defined: **+564 B**.
- `code_in_ram()` rewritten to an equivalent form: **-16 B**.
- The `hello32` blob is a conditional dependency.

Boundary: the ELF window is **shared**, so there is **no address-space isolation** between an App image and anything else mapped there. This is an image-loading facility, not a protection boundary.

### 5.26 Page replacement (U-16, 2026-11-17)

Swap is off by default: `ARKRTOS_USE_PAGING_SWAP=1`.

- **The swap area lives in a `.bss` array and does not save memory.** `bss` grows by 73 728 B (8 slots x 8192 B plus one 8192 B bounce buffer).

Three things the implementation refuses to guess:

1. **Never install a half-written page.** A slot is filled completely before it is linked into the ledger.
2. **On swap-out, `invtlb` first, then `frame_free`.** Same ordering rule as §5.24.
3. **On swap-in, copy into the bounce buffer first, then request a frame.** Requesting the frame first can deadlock when the pool is empty and the eviction path needs the frame it just handed out.

Slot numbering uses `k + 1` so that zero means "not in a slot".

Two-round victim selection: first prefer a pair belonging to **another** space; if none, advance a round-robin hand `s_pg_swap_hand`. `take_pair` gives up after at most 8 rounds rather than looping.

Shell surface: `pmap swap` prints five fields; `pmap swaptest` asserts three criteria.

Reading:

```
swap out 0 -> 20, in 0 -> 12, mismatch=0
```

Sizes: `366744` / `366824` / **`367784` text, plus `bss` 841236**.

Pin **V** carries three mutation self-checks (each mutation must break the assertion it targets) plus a real compile.

### 5.27 Console login gate (SEC-G01, 2026-11-17)

- **No plaintext password is stored.** The build keeps a 16-byte salt and a sha256 digest.
- **Constant-time comparison**: 32 XORs, no early exit on the first differing byte.
- `ARKRTOS_SHELL_AUTH_TRIES` defaults to **5**; after that the console is hard-locked until reset.
- **The gate hook sits before `ark_shell_find_command()`.** Placed after it, a `./prog` invocation would bypass the gate entirely.
- `tools/shell_auth_cred.py` generates `arkrtos_shell_auth_local.h`, which `.gitignore` blocks. Demo credentials: salt `ark-rtos-console`, password `arkrtos-demo`.

Three expected command sequences:

```
(1/5) ... (5/5)
ok, console unlocked
```

Size: `366744` -> **`370320` text**, `+24` data.

`KERNEL_SRCS` now wraps the list in `$(sort)`. Without it, NTFS directory enumeration order reorders the objects, which **invalidated the previous reproducible baseline**. New criterion: `objcopy -O binary` compared at `a510d493...`, 31 462 512 B.

Gate `shell_auth_gate.py` covers A through K; `ci_gate` went from 43 to 44 checks.

Honest boundaries: the password crosses the serial line in the clear; offline brute force against the digest is possible; the hard lock does not survive a reset; none of this is device identity or attestation.

### 5.28 Per-space ASID (U-7, 2026-11-17)

`ARKRTOS_USE_PAGING_ASID` defaults to **0**; it requires `PAGES` and `PRIV`, and
`APPS_MAX * LA_PG_WIN_WAYS <= 6` (ways 6/7 stay with the two UART pages).
Since T132 the `qemu_loongarch64` board uses `APPS_MAX = 4` (flex concurrent spaces),
so the ASID profile is not enabled on that board (4 x 2 ways = 8 > 6, rejected by the
compile-time assert).

Mapping: space `s` gets ASID `s + 1` and a **contiguous block of STLB ways** starting
at `(s * LA_PG_WIN_WAYS) % 8`. One way holds 256 entries of 8 KB pairs = 2 MB, so the
4 MB window takes two ways per space: space 0 -> ways 0/1 (entries 0..511), space 1 ->
ways 2/3 (entries 512..1023). Two spaces must **not** share a way: the entry number is
`way*256 + set`, so the later install would evict the earlier one.

Installation order for a space: call `la_asid_swap` first, then write the window's entries (512 for the 4 MB window). Switching writes `CSR.ASID` and then **reads the first and last pair back** to verify. Release switches ASID first. Boot sets space 0. Dynamically mapped MMIO entries carry `LA_PTE_G`.

Readings (multi-way layout). **Keep them on one shell line** (joined with `;`): the
switch lasts only until the next schedule — the shell task owns space 0, so any
command boundary switches the window back and a following `pmap look` reports
space 0 again (this was once misread as "the switch did not work").

```
pmap space 1; pmap asid
  mode=on current=2 spaces=2
  space 0 -> asid 1 way 0 frame 0x04000000
  space 1 -> asid 2 way 2 frame 0x04400000
pmap asid: refused timing - an ELF program is using the window

pmap look 0x02000000              -> entry=0   ppn=0x04000000   (space 0)
pmap look 0x02100000              -> entry=128 ppn=0x04100000   (space 0)
pmap space 1; pmap look 0x02000000 -> entry=512 ppn=0x04400000  (space 1, way 2 set 0)
pmap space 1; pmap look 0x02100000 -> entry=640 ppn=0x04500000  (space 1, way 2 set 128)
pmap pairs 1                      -> mapped=512/512 pair(s) of 8 KB (4096 KB)
```

Data-plane isolation, same VA in both spaces (the boot ELF is resident, so `pmap u1`
is refused by `arkrtos_elf_running()`; `pmap rd/rb/wrb` inside one line gives the same
evidence):

```
pmap rd 0x02000000                               -> 0x00150064  (space 0, running ELF)
pmap space 1; pmap rd 0x02000000                 -> 0x00000000  (space 1, fresh frame)
pmap space 1; pmap wrb 0x02100000 0xA5; pmap rb 0x02100000 -> 0xA5
pmap rb 0x02100000                               -> 0x00        (space 0 untouched)
pmap space 1; pmap rb 0x02100000                 -> 0xA5        (persisted in space 1)
```

Switch cost, three runs: **104910 / 97170 / 54960 ticks**, steady state **34.35 us per switch**. This includes the two `tlbsrch` read-back verifications; the CSR write alone has no independent reading.
These figures are from the 2026-11-17 single-way geometry (2 MB window, one way per
space). The current 4 MB/two-way build cannot be timed: `pmap asid` refuses the timing
loop while an ELF program owns the window. Steady-state switching does not reinstall
entries, so its cost does not depend on the way count; the one-shot window build now
installs 512 entries instead of 256.

`6859ec53...` was later invalidated by §5.29.4.

Pin **W** plus a real negative test.

### 5.29 ASID invalidation semantics (U-7b, 2026-11-17)

Rather than assume what each `invtlb` op does, U-7b measured it op by op:

| Op | Behavior |
|---|---|
| 0 / 1 / 2 / 6 | Kill the **entire** table: `badv=0x0023da58` |
| 4 / 5 | **No-op** (equivalent to doing nothing) |
| 7 | Illegal instruction: `ecode=0xd badi=0x0649b587` |
| 3 | Selects by **VA only**, ignoring ASID |

`pmap asidinval` A through D, two rounds, both print `OP3 IGNORES ASID`.

Consequence: only two diagnostic entry points survive, `asid_raw_swap` and `inval_va`. `inval_va_asid()` (which tried `invtlb 6`) was **deleted wholesale** — it killed the whole table, so it could not have provided per-ASID invalidation anyway.

Same-argument cross-check on three trees: all `3a6c4ba7...`; `6859ec53...` is void.

Sizes: `text 367264`; ASID build `369848`.

Three boundaries: this must **not** be read as "the kernel does not support shootdown" (it does not support per-ASID selective invalidation on this QEMU, which is a different statement); no real hardware was tested; and the four steps in `space_release` cannot be skipped.

### 5.30 Image pool on a QEMU flash backend (SEC-G17, 2026-11-17)

On QEMU the flash device powers up all `0x00`. The pool's `find_clean` looks for `0xFF` (erased), so it concluded **the pool had zero bytes free**:

```
pool free : 0 B
-14 (ERR_NOSPACE)
```

Fix: the board layer overrides five pool functions —

- `QEMU_POOL_FLASH_BEGIN` / `QEMU_POOL_FLASH_END`
- erase writes `0xFF`
- write is byte-wise
- sector size
- `board_init` erases the whole pool **before** `trace_init`

After the fix:

```
pool free : 524288 B (512K)
```

**2026-11-27: the kernel partition was doubled again, to 1 MB.** With `rseq`(293) and
`getcpu`(168) in place, the ten-tier build (fork + COW + SHM + futex + filemap + mprotect +
select + socket + thread + appq) pushed `__text_end` from `0x29DFD0` to `0x2A05F0`
(+0x820 = 2080 B), i.e. **1520 B past** the old `IMAGE_POOL_BASE` `0x002A0000`; the linker's
`ASSERT(__text_end <= 0x002A0000)` refused, which is exactly how `ci_gate`'s `fork` and
`icount-stack` items went red. The partition header static-asserts that `KERNEL_SIZE` is a
power of two (`ARKRTOS_IS_POW2`) and that `KERNEL_BASE % KERNEL_SIZE == 0`, so 640 KB is not
an option; the only move is to double it. New geometry: kernel `0x00200000..0x00300000`
(1 MB), config `0x00300000..0x00320000` (128 KB), image pool `0x00320000..0x00400000`
(896 K / usable 768 K, seven 128 K sectors). Live QEMU reading (shell `pool` driven over a TCP
serial chardev) is `pool free : 786432 B (768K)`, byte-for-byte the usable size. The change is
the `KERNEL_SIZE` line in `board/qemu_loongarch64/arkrtos_board_config.h`, whose comment
records the measurement and the overrun.

`loader_crc_recheck_pool_e2e` then failed on first install with `-5`:

```
DIAG got=f2a5e2fa want=56821d7f base=260000 total=148
```

Root cause: `load_buffer` never folded the relocation table into `crc_written`, so the CRC covered the payload but not the applied relocations. **The fix applies to the default build as well**, so the image hash moved: `6bbcda8b...` -> **`fbd1094e...`**, and `text 367264` -> **`367536`** (+272 B). This is one of the few places where a "fix" is explicitly *not* byte-identical in the default build, and it must not be described as such.

Readings: switch-on build 17/17, `assertions 155`; default build 13/13, `133`; `sec: 12 checks - pass 7, fail 0, finding 2, skip 3`.

`tools/sec_crc_gate.py` covers 8 pins and both builds of 4 translation units.
#### 5.30.5 Later size change (2026-11-18, unrelated to this section)

After a later purely structural cleanup the same default image is no longer `fbd1094e...`.
`svc_file_sys()` in `kernelsrc/src/arkrtos_task.c` (458 lines) was split along the path-model
boundary its own comment already described, into `svc_fs_volume()` (subcommands 1..10,
volume relative), `svc_fs_namespace()` (11..23, namespace absolute) and a `svc_file_sys()`
that is now only an argument check plus one branch. Case bodies were moved line for line and
dedented by 4 spaces; no return value or error code changed.

Same criterion (`SOURCE_DATE_EPOCH=1600000000`, `objcopy -O binary`):

```
before  text 367536 / data 440 / bss 767508   sha256 fbd1094e...   31,462,512 B
after   text 367584 / data 440 / bss 767508   sha256 66a09c13...   31,462,512 B
```

That is `text` +48 B (one extra call level plus constants `-O2` no longer shares); `data`,
`bss` and the image length are unchanged. **Do not claim byte-identical** - the binary did
change, only the behaviour did not. The behavioural criterion is that
`python example/qemu_loongarch64/shell_check.py` still prints `PASS` (all nine groups),
with `stack` reporting `9 task(s)`, `0 unmeasured`, `0 at/over 90%`.

#### 5.30.6 One more cleanup: `elf_load()` split into three stages (2026-11-18)

Directly on top of the previous subsection, `elf_load()` in `kernelsrc/src/arkrtos_elf.c`
(278 lines) was split along the three stages its own comment already named - **pass 1 validate,
pass 2 write, then register and drop privilege** - into three `static` functions:

| Function | Location | Responsibility |
|---|---|---|
| `elf_check_segments()` | `arkrtos_elf.c:558` | Walks the program headers for validation only (rejects `PT_INTERP`, rejects `p_filesz > p_memsz`, uses the subtraction form of the window range test); writes nothing; returns the visible `PT_LOAD` segment count |
| `elf_write_segments()` | `arkrtos_elf.c:621` | Does the actual writing: copy the `filesz` part, then zero `memsz - filesz` (BSS); paging builds go through `elf_copy_to_window()` / `elf_zero_window()`, non-paging builds through `elf_read_exact()` / `elf_memzero()` |
| `elf_start_task()` | `arkrtos_elf.c:694` | The whole `register -> drop privilege -> write back MPU window -> bind frames` sequence (`ARKRTOS_ENTER_CRITICAL()` through `ARKRTOS_EXIT_CRITICAL()`), returning the task id |

`elf_load()` itself drops from 278 to **143 lines**, keeping only argument checks, reading the
ELF header, the entry-point test, the three stage calls and filling `p_info`. Equivalence was
again argued with the normalised line multiset: the only permitted differences are the new
function skeletons, the `*p_segs` / `*p_bytes` / `return id` tails, the three calls, and
`win_base` becoming `(uint32)ARKRTOS_ELF_WINDOW_BASE` inside `elf_start_task()` (that function
no longer takes the parameter).

Same criterion (`SOURCE_DATE_EPOCH=1600000000`, `objcopy -O binary`):

```
before  text 367584 / data 440 / bss 767508   sha256 66a09c13...   31,462,512 B
after   text 367600 / data 440 / bss 767508   sha256 2968c36e...   31,462,512 B
```

`text` +16 B, `data` / `bss` and the image length unchanged; **again do not claim
byte-identical**. The behavioural criterion is that `example/qemu_loongarch64/shell_check.py`
still prints `PASS` (all nine groups, including the `[ELF]` / `[MOD]` tamper checks).

After the split the longest function reported by `doc_audit.py funcs` is `mod_one_rela()` in
`arkrtos_modld.c` (252 lines); `elf_load` leaves the front of the list.

#### 5.30.7 One more: `mod_one_rela()` split by machine class (2026-11-18)

`mod_one_rela()` in `kernelsrc/src/arkrtos_modld.c` (252 lines) was one big `switch` that
already grouped relocation types into four unrelated machines. It is now four `static`
functions, each keeping only its own `switch`, with `default` returning a local sentinel
`MOD_RELA_PASS` (= 1, meaning "not my type"):

| Function | Types it owns | What it needs |
|---|---|---|
| `mod_rela_push()` | `R_LA_SOP_PUSH_ABSOLUTE` / `PUSH_PCREL` / `PUSH_PLT_PCREL` / `PUSH_GPREL` | symbol value `S`, address `P`, the stack; `GPREL` also looks up the GOT slot |
| `mod_rela_alu()` | `R_LA_SOP_ADD` / `SUB` / `SL` / `SR` / `NOT` / `ASSERT` | the SOP stack only |
| `mod_rela_pop()` | `POP_32_S_10_12` / `S_5_20` / `S_10_16_S2` / `S_0_10_10_16_S2` / `POP_32_U` | the stack top plus `P` (it reads and writes instruction words) |
| `mod_rela_write()` | `R_LA_32` / `R_LA_64` | symbol value `S`, `addend`, `P` |

`mod_one_rela()` keeps only "compute `P` and `S` -> ask the four in turn -> if none of them
claims the type, set `c->last_reloc = type` and return `ARKRTOS_MOD_ERR_RELOC`", about 40
lines. Case bodies were moved line for line; equivalence was argued with the normalised line
multiset, where the only permitted differences are the four function skeletons, the
`MOD_RELA_PASS` `default`, the four dispatch calls and the signatures. The dispatch order is
irrelevant because the four type sets are disjoint.

Same criterion:

```
before  text 367600 / data 440 / bss 767508   sha256 2968c36e...   31,462,512 B
after   text 367392 / data 440 / bss 767508   sha256 1d94199f...   31,462,512 B
```

That is `text` **-208 B** (each helper only sees its own handful of `case` labels, so the jump
tables and constant loads under `-O2` shrink); `data` / `bss` and the image length are
unchanged. The behavioural criterion `shell_check.py` gave two `PASS` out of three runs; the
third failed on the `help` line and its raw transcript ends with the pre-existing intermittent
`FATAL estat=0x000d0000 ecode=0x0000000d era=0x00000008` described in section 5.13.4 - by the
conclusion recorded there this kind of intermittent is unrelated to code changes, and both
`PASS` transcripts contain the `[ELF]` / `[MOD]` tamper checks.

After this split `doc_audit.py funcs` reports **31** functions over 120 lines instead of 32;
the longest is now `arkrtos_apppack_build()` in `arkrtos_apppack.c` (244 lines).

#### 5.30.8 Third one: `arkrtos_apppack_build()` split into five stages (2026-11-18)

`arkrtos_apppack_build()` in `kernelsrc/src/arkrtos_apppack.c` (244 lines) was already a five-stage
pipeline separated by comments. Each stage is now a `static` function and the entry point only
wires them together and fills `stats`:

| Function | Lines | Responsibility | In / out |
|---|---|---|---|
| `apppack_resolve_entry()` | ~30 | the two legal entry forms (`e_entry` inside the payload / the header `entry_off` field) | out `*p_entry_off` |
| `apppack_count_pass()` | ~31 | first pass: count patch entries, write nothing | out `*p_count` / `*p_n` |
| `apppack_write_table()` | ~29 | second pass: fill the table, deterministic reconciliation, rebase offsets from payload-relative to image-relative | in `n`/`payload_off`, out `table[]` |
| `apppack_verify_payload()` | ~61 | copy A, apply the table, compare byte for byte against D, restore A | in `table`/`n`, out `payload` |
| `apppack_fill_header()` | ~51 | zero the header, fill fields, `image_id`, three CRCs | in `payload`/`table`/`n` |
| `arkrtos_apppack_build()` itself | **101** (was 244) | check arguments, derive `payload_off`/`total` and bounds, call the five, `*out_len = total`, fill `stats` | - |

`payload_off` / `total` / `table` / `payload` stay in the entry point: they only exist after the
first pass knows `n`. Case bodies were moved line for line, and equivalence was again argued with
the normalised line multiset: only-OLD is reduced to the deliberately rewritten statements
(`entry_off =` -> `*p_entry_off =`, the `count.n_* = 0u` resets,
`apppack_scan(..., &count)` -> `(..., p_count)`, `n = count.n_rom + ...` -> `p_count->...`) plus the
comment heads moved out of the function; only-NEW is function skeletons, five calls and
`if (rc != 0) { return rc; }`. **No statement was lost.**

**This change is byte-identical in the default configuration**, unlike the previous two splits, and
the reason has to be stated:

```
before  text 367392 / data 440 / bss 767508   sha256 1d94199f...   31,462,512 B
after   text 367392 / data 440 / bss 767508   sha256 1d94199f...   31,462,512 B
```

With `ARKRTOS_USE_APPPACK=0` the whole translation unit is an empty target, so splitting it cannot
change a single byte of the default build. That is not evidence that the split is invisible; it is
only evidence that this path is off by default.

**How was the `APPPACK=1` path checked?** Every board header does `#undef` then `#define ... 0`, so
a command-line `-D` cannot win, and neither `tools/arkmake_syntax_gate.py` nor `ci_gate.py`
compiles this TU. The workaround is a board-header shim used only for checking (written under
`build/`, not tracked):

```c
/* build/_apppack_chk/arkrtos_board_config.h */
#include "../../board/qemu_loongarch64/arkrtos_board_config.h"
#undef  ARKRTOS_USE_APPPACK
#define ARKRTOS_USE_APPPACK 1
```

Placed first in the `-I` list together with `-include arkrtos_board_config.h`, and compiled with the
same LA64 flags as the makefile (`-c kernelsrc/src/arkrtos_apppack.c`): `exit=0`, zero warnings, and
`nm` shows two real symbols, `T arkrtos_apppack_build` and `T arkrtos_apppack_error_name`. **This is
currently the only way to show the TU is type-correct with `APPPACK=1`.** It is not a behavioural
check; end-to-end behaviour of `APPPACK=1` remains unverified.

Readings and criteria:

- build: `make -f example/qemu_loongarch64/Makefile` `exit=0`, no warning in `arkrtos_apppack.c`;
- behaviour: `shell_check.py` **PASS once** (banner/help/uname/dt/ls/cat/stack/utest, with the
  `[ELF]` / `[MOD]` tamper checks present in the transcript);
- `format_gate.py`: `361 own C/asm file(s) clean on F1-F4`;
- `doc_audit.py funcs`: functions over 120 lines go **31 -> 30**, `arkrtos_apppack_build` leaves the
  list, and the longest function in `apppack.c` becomes `apppack_scan()` (185 lines, untouched).

Evidence tier: **compiles plus default-config QEMU end-to-end**; `APPPACK=1` only reaches
"type-correct", with no runtime evidence.

#### 5.30.9 Fourth one: `svc_fs_namespace()` split by four subcommand ranges (2026-11-18)

`svc_fs_namespace()` in `kernelsrc/src/arkrtos_task.c` (232 lines) serves SVC 0x1C subcommands
11..23. Those numbers already form four contiguous ranges that map to four kinds of object, so the
function is now four `static` helpers:

| Function | Subcommands | Responsibility | Lines |
|---|---|---|---|
| `svc_fs_ns_io()` | 11..14 | open / read / write / close (byte stream on a handle) | 74 |
| `svc_fs_ns_meta()` | 15..17 | stat / seek / readdir | 73 |
| `svc_fs_ns_tree()` | 18..21 | unlink / mkdir / rmdir / rename | 76 |
| `svc_fs_ns_size()` | 22..23 | truncate(path) / ftruncate(handle) | 36 |
| `svc_fs_namespace()` itself | - | four boundary tests, unknown number returns `EINVAL` | **24** (was 232) |

Case bodies were moved line for line and each family keeps the original `switch` / `default`
style. Equivalence was argued with the normalised line multiset: **only-OLD is empty** (no
statement lost), only-NEW is the four function skeletons, three extra `default` blocks and four
boundary tests. **No scheduler lock was added or removed**: the original note that ark_vfs's port
lock is `arkrtos_sched_lock`, so this side must not nest it, stays in the first family's comment
and the other three follow the same rule. The numbering is contiguous, so the entry point selects
a family by boundary only; 24 and above still falls through to `EINVAL`, as the old `default` did.

One real pitfall from this split, recorded for later: the generated section comment placed above
`switch` was missing its closing `*/`, so the C comment swallowed up to the first `*/` at the end
of the first `case` line, taking `switch`, `{` and that `case` with it. The normalised comparison
caught it immediately (only-OLD lost `case ARKRTOS_PATH_SUB_OPEN:`, only-NEW gained two `switch`
lines); `format_gate` would not have, because it only checks byte rules. **A split script has to
compare by itself; do not rely on the compiler or the format gate to catch this class.**

Readings:

```
before  text 367392 / data 440 / bss 767508   sha256 1d94199f...   31,462,512 B
after   text 367336 / data 440 / bss 767508   sha256 b0ad6a91...   31,462,512 B
```

`text` **-56 B**; `data` / `bss` and the image length are unchanged. `shell_check.py` `PASS` once;
`arkrtos_task.c` reports the same **147** warnings as before the change (all pre-existing
pointer-width casts; the new code adds none). `doc_audit.py funcs`: functions over 120 lines
**30 -> 29**, and the longest is now `arkrtos_mini_load_image()` (229 lines).

#### 5.30.10 Fifth one: `arkrtos_mini_load_image()` split by stage, stream and finish (2026-11-18)

`arkrtos_mini_load_image()` in `kernelsrc/src/arkrtos_mini.c` (229 lines) did three things: read the
image header and relocation table, borrow two blocks sized from what the header declares, and stream
the payload from the file into RAM while accumulating a CRC, then fix up the entry. It is now two
`static` helpers plus a short entry point:

| Function | Responsibility | Lines |
|---|---|---|
| `mini_load_stage()` | read header, `arkrtos_loader_check_header(p_hdr, 0, MASK_MINI)`, read the relocation table, check again, compute `code_size` / `code_span` / `ram_size_hdr` / `code_want`, the wrap-around self check, the `max_block` and stack-floor tests, then `arkrtos_ptable_mini_alloc()`; fills `pt_index` / `code_base` / `code_block` / `code_size` / `ram_base` / `ram_block` / `ram_size` on `p_img` | 92 |
| `mini_load_stream()` | `while(cur < total)` reads a chunk, copies it straight into `p_img->code_base` / `p_img->ram_base`, updates the CRC; `yield_credits` stays inside `#if (ARKRTOS_MINI_YIELD_CHUNKS > 0)`; one output `*p_crc` | 93 |
| `arkrtos_mini_load_image()` itself | environment test (`ARKRTOS_MINI_READ_VFS`), take the scheduler lock, call both helpers, compare the CRC, compute the entry (set the Thumb bit on ARM), unlock, fill `entry` / `crc`; each stage failure rolls back what that stage owns | **61** (was 229) |

Quantities that only exist once something has been counted (`payload_off`, `total`, `delta_rom`,
`delta_ram`) are not passed out as parameters; `mini_load_stream()` recomputes them from `p_hdr` /
`p_img`, otherwise the second helper would take seven or eight arguments. `free_out` / `unlock_out`
stay in the entry point only, and both helpers report failures with `return <code>`. Equivalence was
again argued with the normalised line multiset: only-OLD contains only the deliberately rewritten
statements (9 of `ret = X; goto unlock_out;` / `goto free_out;`, plus locals moved to their
declaration point), **no statement was lost**.

**This split caught two real errors that the default build cannot see at all.** `ARKRTOS_USE_MINIAPP`
defaults to 0 in every board header, so the whole translation unit is compiled away in the default
build (`size -A` on `arkrtos_mini.o` shows `.text 0`) and a plain `make` passing proves nothing. A
shim header (`#include` the board header, then `#undef` + `#define ARKRTOS_USE_MINIAPP 1`, placed
first on the `-I` list with `-include arkrtos_board_config.h`) forced the switch on for a `-c` build,
which immediately reported `code_base` undeclared in three places: it used to be a local of the main
function and does not exist inside `mini_load_stream()`. Those three uses (copy target, CRC range,
end test) became `p_img->code_base`, and `entry = code_base + ...` in the entry point became
`p_img->code_base + ...`. After the fix the `MINIAPP=1` build exits 0 with **5 warnings, the same 5
as the HEAD baseline**, and `nm` shows the 18 `T` symbols.

Readings:

```
before  text 367336 / data 440 / bss 767508   sha256 b0ad6a91...   31,462,512 B
after   text 367336 / data 440 / bss 767508   sha256 b0ad6a91...   31,462,512 B
```

**The default image is byte-identical**, but not because the split left no trace: with
`ARKRTOS_USE_MINIAPP=0` the translation unit is an empty object, so editing it cannot change a single
byte of the default build. It is the same shape as `apppack` in 5.30.8 and **must not be written as an
"minus N bytes" result**. `shell_check.py` still reports `PASS`, but it never enters this path in the
default build, so that reads as "the default build was not broken" and **not** as behavioural evidence
for this split. Verdict level: compiles (including the forced-switch shim build); **behaviour not
verified**. `doc_audit.py funcs`: functions over 120 lines **29 -> 28**, and the longest is now
`arkrtos_mod_load()` (220 lines).

#### 5.30.11 Sixth one: `arkrtos_mod_load()` split by read, parse, link and commit (2026-11-18)

`arkrtos_mod_load()` in `kernelsrc/src/arkrtos_modld.c` (220 lines) is the module loader's entry
point: validate arguments, read the whole object (plus an optional signature tag), parse the ELF
header and section table, run layout / GOT / copy / relocation / entry lookup, then record the slot
and start the task. It is now five `static` helpers:

| Function | Responsibility | Lines |
|---|---|---|
| `mod_args_valid()` | every `argv[i]` non-null and shorter than `MOD_ARG_LEN`; the "default to a single argument" shape is *not* built here, because that needs an array which outlives the call, so the caller keeps it | 17 |
| `mod_read_image()` | read the whole object into `s_mod_file`; under `ARKRTOS_USE_EXEC_SIGN` verify the 32-byte trailing tag and shrink `len` back to the body length (otherwise a crafted object can make the tag look like a section header table) | 35 |
| `mod_parse_elf()` | zero the link context, fill `img` / `base` / `size` from this slot, check the ELF header (magic / class / machine / `ET_REL`), check section table bounds, find `.symtab` / `.strtab` | 67 |
| `mod_link_image()` | `mod_place` -> `mod_got_alloc` -> `mod_copy` -> `mod_got_fill` -> `mod_reloc_all` (recording the missing symbol name or bad relocation type for diagnostics) -> `mod_find_entry` | 46 |
| `mod_commit_slot()` | basename, slot name and geometry, copy `argv` into the slot's own static area and add `argv[argc] = NULL` | 35 |
| `arkrtos_mod_load()` itself | argument shape and default, clear diagnostics, pick a free slot, chain the five stages, `arkrtos_task_register` (clearing `used` on failure) | **69** (was 220) |

The helpers take a `mod_link_t *`, so `field` becomes `->field`; `mod_commit_slot()` takes it as
`const`. Equivalence was again argued with the normalised line multiset: only-OLD contains just the
33 `.` -> `->` / `&c` -> `c` rewrites, **no statement was lost**.

**This is the first split in this round with real runtime readings.** `ARKRTOS_USE_MODLOAD=1` in the
LA64 default build, and `example/qemu_loongarch64/mod_demo.c` writes the embedded `modhello.o` into
ramfs after boot and links it on the spot. The QEMU serial output shows:

```
[MOD] write /mnt/ram/modhello.o rc=0 size=6256
[MOD] ld[modhello] hello from a relocatable module
[MOD] module finished after 0 ms; try: ld /mnt/ram/modhello.o a b
[MOD] tamper check PASS (bad tag refused, rc=4294967285)
```

That covers loading, relocation, entry lookup, argument passing, normal exit and the signature-tag
rejection. `shell_check.py` also reports `PASS`, but it does not run the `mod` command itself; the
module evidence is the serial output above.

Readings:

```
before  text 367336 / data 440 / bss 767508   sha256 b0ad6a91...   31,462,512 B
after   text 367400 / data 440 / bss 767508   sha256 a5403823...   31,462,512 B
```

`text` **+64 B** (five function prologues/epilogues plus one `slot` argument that `-O2` did not
inline away); `data` / `bss` and the image length are unchanged; `arkrtos_modld.c` compiles with
**0 warnings**. `doc_audit.py funcs`: functions over 120 lines **28 -> 27**, and the longest is now
`arkrtos_loader_stream_image()` (212 lines).

#### 5.30.12 Seventh one: `arkrtos_loader_stream_image()` split by table, payload and finish (2026-11-18)

`arkrtos_loader_stream_image()` in `kernelsrc/src/arkrtos_loader.c` (212 lines) is the programming
half of a serial install: receive the whole relocation table and validate it, then take the payload
in ACK-paced chunks, patch relocations as bytes arrive, keep two CRCs, and finally compare the CRC
and the signature. It is now two `static` helpers plus a short entry point:

| Function | Responsibility | Lines |
|---|---|---|
| `loader_stream_reloc_table()` | take the whole table in `ARKRTOS_LOADER_CHUNK_SIZE` chunks, program it verbatim (rolling both CRCs, feeding the signature), then validate the table in place with `arkrtos_loader_check_header()`; on failure print the reason before NAKing (the NAK byte is only 0x15, so those log lines are the host's only statement of why), on success ACK so the payload may start | 66 |
| `loader_stream_payload()` | `while(written < image_size)`: read a chunk, keep the tail of an entry split across blocks in `carry`, compute the nominal CRC before patching, call `arkrtos_loader_reloc_apply()`, program flash, roll the written-form CRC, ACK each block | 106 |
| `arkrtos_loader_stream_image()` itself | initial CRC values, `arkrtos_sign_stream_begin()`, chain the two helpers, compare `crc_recv` with the header `crc32`, `arkrtos_sign_stream_end()`, hand back `*p_crc_written` | **61** (was 212) |

Neither CRC is copied back out and in again: the helpers take `uint32 *p_crc_recv` /
`uint32 *p_crc_written` and keep rolling on the caller's values. Equivalence was argued with the
normalised line multiset: only-OLD holds the four `crc_recv = arkrtos_crc32(..., crc_recv)` rewrites
into `*p_crc_recv = ...`, one `int32 chk =` split into a declaration plus an assignment, and the outer
`if(rt_len != 0u)` guard (the `while` simply does not run when the length is zero, which is the same
thing). **No statement was lost.**

The behavioural evidence for this split comes in two parts, both real QEMU readings (a socket-based
sender drove the `install` window and paced blocks on the device ACK; the script lives in `build/`
and is not committed):

1. **Unsigned image** (`build/APP_DEMO/APP_DEMO.svcapp`, 28204 B = 256 header + 1612 table + 26336
   payload): the table was ACKed, all 52 payload blocks were ACKed, and the device then reported
   `LOADER:1242 signature mismatch: image rejected` / `INSTALL:266 rejected: err -18`. The failure is
   the signature and not the CRC, so **the transfer CRC already matched**: every byte through
   "take the table, validate it, stream the payload, patch relocations, program flash, roll the CRC"
   was correct.
2. **The same image signed with the local development key**: both phases ACKed again, and then the
   device went silent (no serial output for 60 s, and the periodic task prints stopped as well).
   Reverting this change with `git checkout` and running the same script against a HEAD build hangs
   in exactly the same way, so the hang is not caused by this split; it sits after the signature
   gate (read-back verification / commit).

**New debt, registered only, root cause unknown**: on QEMU the path after a passing signature hangs,
identically on HEAD and on the split build. The same path has completed on the real board (see the
application install and debug guide), so this looks
like this QEMU build's flash backend over "program a whole region, read it back, then write the state
word" rather than a kernel defect, and it is certainly not evidence against the split.

Readings:

```
before  text 367400 / data 440 / bss 767508   sha256 a5403823...   31,462,512 B
after   text 367384 / data 440 / bss 767508   sha256 660b94c9...   31,462,512 B
```

`text` **-16 B**; `data` / `bss` and the image length are unchanged; `arkrtos_loader.c` reports the
same **21** warnings before and after. `shell_check.py` `PASS`. `doc_audit.py funcs`: functions over
120 lines **27 -> 26**, and the longest is now `arkrtos_flashapp_write()` (211 lines).

#### 5.30.13 Eighth one: `arkrtos_flashapp_write()` split by gate, erase, program, verify and metadata (2026-11-18)

`arkrtos_flashapp_write()` in `kernelsrc/src/arkrtos_flashapp.c` (211 lines) is the write path that
burns a product into the on-chip flash application region. All five stages plus nine early returns
used to live in one function; each stage is now a `static` helper and the entry point only does the
gate, the scheduler lock and the error-code routing:

| Function | Responsibility | Lines |
|---|---|---|
| `flashapp_busy_claim()` | take the single-instance gate: read the state word, return `ERR_BUSY` if taken, otherwise write the `0xFFFFFFFF` placeholder. It deliberately does **not** call `arkrtos_flashapp_task_id()` (that helper takes the same lock and would self-deadlock) | 15 |
| `flashapp_busy_release()` | clear the state word; every return path goes through it | 8 |
| `flashapp_program()` | stage three: open the file, read `FLASHAPP_IO_CHUNK` at a time, program the application region with a monotonically advancing offset (H7 flash-word programming is read-modify-write, so one 32-byte block may only be programmed once) | 44 |
| `flashapp_verify()` | stage four: reopen the file, read flash back and compare byte by byte; a zero return from the write call only means "the request was accepted" | 46 |
| `flashapp_write_meta()` | stage five: write the 32-byte metadata at the region tail and read it back. It runs last so a power loss leaves no metadata and `info` reports "nothing here" instead of a half image that looks runnable | 33 |
| `arkrtos_flashapp_write()` itself | argument and VFS readiness checks, take the gate, run `flashapp_scan()` + `flashapp_check_shape()`, take the scheduler lock, chain the four stages, release the lock at `out_unlock`, release the gate at `out_busy` | **93** (was 211) |

Equivalence was argued with the normalised line multiset (comments stripped, whitespace removed,
counters compared): only-OLD is nine `goto out_busy` lines, nine inlined
`arkrtos_sched_unlock_internal()` calls, and the `ret = ...ERR_FLASH / ...MINI_ERR_FS /
...ERR_VERIFY` assignments that became `return` statements inside the helpers; only-NEW is the five
new signatures, `goto out_unlock`, the `out_unlock:` label, the `ret = flashapp_*(...)` calls and the
`return` statements. **No statement was lost**: every condition, return code and error code is
untouched, and `*p_len` plus the success log still run after the lock is released, only when
`ret == 0`.

Compilation evidence, stated plainly because this change has no runnable behaviour evidence:

* **The LA64 QEMU default profile never compiles this TU at all** — the `example/qemu_loongarch64`
  Makefile `filter-out`s it because that target has no flash controller. "Byte-identical default
  profile" here therefore means *not compiled*, not *compiled to the same bytes*:
  `text 367384 / sha256 660b94c9... / 31,462,512 B`, byte-identical to the previous commit.
* **On STM32H743 the switch defaults to `ARKRTOS_USE_FLASHAPP=0`**, so the whole TU is an empty
  object: armclang `-c` yields `Code/RO/RW/ZI` all zero (`fromelf -z` measured).
* With the switch forced on (`-DARKRTOS_USE_FLASHAPP=1 -DARKRTOS_USE_APPRUN=1
  -DARKRTOS_USE_VFS=1`, H743 configuration) `armclang -fsyntax-only` returns **exit=0** with the
  same **2** warnings (`code_base` / `code_size` set but not used, inside `arkrtos_flashapp_run()`,
  same count and location before and after). Object size `Code 3822 -> 3818` (-4 B),
  `RO Data 423 -> 447` (+24 B), `RW/ZI` unchanged.

**Verdict: compile only, never executed.** This QEMU target has no flash controller and does not
build `flashapp`; no H743 board was used for this path in this round. It must not be read as
"the programming path is verified".

Readings:

```
LA64 default    text 367384 / data 440 / bss 767508   sha256 660b94c9...   31,462,512 B   (identical to the previous commit)
H743 ON object  Code 3818 / RO 447 / RW 12 / ZI 1064   (baseline Code 3822 / RO 423)
H743 OFF object Code 0 / RO 0 / RW 0 / ZI 0            (empty TU)
```

`shell_check.py` `PASS` (the LA64 default profile is unaffected). `doc_audit.py funcs`: functions
over 120 lines **26 -> 25**, and the longest is now `arkrtos_layout_validate()` (199 lines).

#### 5.30.14 Ninth one: `arkrtos_layout_validate()` split by header, slot, overlap and knobs (2026-11-18)

`arkrtos_layout_validate()` in `kernelsrc/src/arkrtos_layout.c` (199 lines) is the single gate over a
configuration record: seven whole-record properties, six to nine field rules per slot, pairwise
non-overlap between slots, and the tail of runtime knobs plus "known but not wired" items. The split
follows those four groups:

| Function | Responsibility | Lines |
|---|---|---|
| `layout_check_header()` | whole-record properties: non-null pointer, magic, version, CRC (`arkrtos_layout_crc()`), hardware compat id, mode, `slot_count` ceiling | 33 |
| `layout_check_slot()` | one slot's fields: type, `flags`/`reserved` must be zero, flash range inside the image pool, minimum size, alloc-unit alignment; FIXED mode additionally requires whole-sector alignment and a pinned RAM window; RAM blocks must be a power of two, within bounds, base-aligned and inside the window | 66 |
| `layout_check_overlap()` | compare against the already-checked lower slots: flash ranges must not overlap, and pinned RAM windows must not overlap either | 29 |
| `layout_check_knobs()` | tail knobs: reclaim mode, log level, fault restart limit, `flags` accepting only RAW_ALLOW, refusing RAW_ALLOW when `APP_ALLOW_RAW_IMAGE != 1`, boot-delay ceiling, unwired items (watchdog/heap/default stack) must be zero, reserved words must all be zero | 59 |
| `arkrtos_layout_validate()` itself | header check, slot loop (skip unused slots and count `used`), mode-versus-table consistency (FIXED needs at least one slot, AUTO must not carry any), then hand over to `layout_check_knobs()` | **53** (was 199) |

Equivalence was argued with the normalised line multiset: **only-OLD is empty**; only-NEW holds the
five signatures, braces, the `rc` variable, the `rc = layout_check_*(...)` calls, the three
`if(rc != ARKRTOS_CFG_OK)` / `return rc` pairs and three `return ARKRTOS_CFG_OK`. **No statement was
rewritten or lost**: every condition, every returned error code and every comment stayed in place,
only moved into its stage.

This one is **live code in the default profile** (the LA64 build compiles this TU), so the size change
is reported as it is rather than claimed byte-identical:

```
before  text 367384 / data 440 / bss 767508   sha256 660b94c9...   31,462,512 B
after   text 367480 / data 440 / bss 767508   sha256 666ef74f...   31,462,512 B
```

`text` **+96 B** (call overhead and entry points of the four helpers); `data` / `bss` and the image
length are unchanged; `arkrtos_layout.c` reports the same **3** warnings before and after (existing
pointer-width casts). `shell_check.py` `PASS` — and this time it really exercises the validator, since
the default profile's layout goes through it. `doc_audit.py funcs`: functions over 120 lines
**25 -> 24**, and the longest is now `arkrtos_apprun_run_ex()` (195 lines).

#### 5.30.15 Tenth one: `arkrtos_apprun_run_ex()` split by gate, window, vectors and task start (2026-11-18)

`arkrtos_apprun_run_ex()` in `kernelsrc/src/arkrtos_apprun.c` (195 lines) is the single entry point for
running a raw image: single-instance gate, VFS precondition, window borrow, image read, vector-table
check, task start and publishing global state. Four of those became `static` helpers; the entry point
keeps only the ordering plus failure cleanup:

| Function | Responsibility | Lines |
|---|---|---|
| `apprun_gate_claim()` | single-instance gate: `g_apprun_task != 0` returns `ERR_BUSY`, otherwise the word is claimed as `0xFFFFFFFF` (loading). On success the caller owes exactly one `apprun_gate_release()` | 15 |
| `apprun_gate_release()` | clears `g_apprun_task` back to zero; every failure path must reach it | 8 |
| `apprun_borrow_window()` | borrows the 16 KB code plus data window via `arkrtos_ptable_mini_alloc()` and **checks every field** against `ARKRTOS_APPRUN_*` (a raw image is linked for one fixed window; running it elsewhere means jumping into the void). On mismatch it frees immediately and returns `ERR_WINDOW`; four out-params plus `pt_index` | 42 |
| `apprun_check_vectors()` | reads the image's own vector table: `+0` initial SP must equal the top of the data window, `+4` entry must land inside the code window (and `+2` must not run past it), then the first halfword at entry must be the arkc prologue `0xB5E0`; returns `ERR_LAYOUT` / `ERR_PROLOGUE`, with `p_entry` on success | 28 |
| `apprun_start_task()` | registers the task (stack is the last 4 KB of the data window), fills both TCB windows, calls `arkrtos_mpu_build_task()` and `arkrtos_ptable_set_slot()` to record the entry; returns `ARKRTOS_LOADER_ERR_TASK` on failure (caller returns the window) | 38 |
| `arkrtos_apprun_run_ex()` itself | argument check, gate, VFS ready, scheduler lock, the three calls with per-stage cleanup, unlock, task start, publish `g_apprun_pt/entry/task` and `*task_out`, log, `sched_activate_higher()`, and `release_slot:` releasing the gate | **92** (was 195) |

Equivalence was argued with the normalised line multiset: only-OLD holds 15 lines in 12 classes, all of
them shape rewrites internal to the split:

- `uint32 entry;` becomes `uint32 entry = 0u;` (declaration merged with initialisation);
- two `goto release_slot;` inside the borrow block become plain `return`s in the helper, with the entry
  point cleaning up once through a single `if(ret != 0)`;
- two `arkrtos_sched_unlock_internal();` inside the borrow block become one unlock on the shared borrow
  failure branch;
- two `ret = ARKRTOS_APPRUN_ERR_WINDOW;` plus one `ERR_LAYOUT` and one `ERR_PROLOGUE` become
  `return ARKRTOS_APPRUN_ERR_*` in the helpers;
- one `(void)arkrtos_ptable_mini_free(pt_index);` — the baseline prologue-failure branch freed the window
  on its own; it now shares the entry point's `if(ret != 0)` cleanup with `ERR_LAYOUT`, so **one failure
  still frees exactly once, never zero and never twice**;
- the four `code_base = c_base;` / `code_size` / `ram_base` / `ram_size` assignments become out-params
  `*p_code_base` and friends, and `entry = vec;` becomes `*p_entry = vec;`.

only-NEW holds 53 lines, all of them new signatures (with continuation lines), braces, out-param
assignments, `return X;`, `if(ret != 0)`, the four `ret = apprun_*(...)` calls and
`apprun_gate_release();`. **No condition was rewritten, no return code was swapped, no comment was
dropped.**

This is live code in the default profile (the LA64 build compiles `arkrtos_apprun.c`):

```
before (after the ninth commit)  text 367480 / data 440 / bss 767508   sha256 666ef74f...   31,462,512 B
after                            text 367480 / data 440 / bss 767508   sha256 666ef74f...   31,462,512 B
```

**Byte-identical** — all five helpers are `static` with a single call site, so `-O2` inlines them back
into the entry point and the machine code equals the pre-split one. That is stronger evidence than the
size number itself. `arkrtos_apprun.c` reports **0** warnings before and after (compiling the pre-split
copy with the same flags yields the same object file). `shell_check.py` `PASS`
(`build/shell_check_apprun.log`). `doc_audit.py funcs`: functions over 120 lines **24 -> 23**, and the
longest is now `svc_fs_volume()` (191 lines).

**Evidence tier: executed on QEMU (byte-identical default profile plus end-to-end PASS); not on board.**

#### 5.30.16 Eleventh one: `svc_fs_volume()` split by content I/O, metadata, namespace edits and the mount pair (2026-11-18)

`svc_fs_volume()` in `kernelsrc/src/arkrtos_task.c` (191 lines) serves `ARKRTOS_SVC_FILE_SYS`
sub-commands 1..10. Every one of them has the same skeleton — re-check the arguments, take the
scheduler lock, call `arkrtos_fs_*`, drop the lock, answer — only the payload differs. This split groups
them by argument shape and leaves the entry point as pure dispatch:

| Function | Sub-commands | Lines |
|---|---|---|
| `svc_fs_vol_io()` | 1 WRITE / 2 READ / 7 READ_AT — path plus caller buffer; the read variants answer with `got` when `fs_ret == 0` | 77 |
| `svc_fs_vol_meta()` | 4 STAT / 10 INFO — callers hand in 4-byte out-params, no user memory is read here | 41 |
| `svc_fs_vol_tree()` | 3 REMOVE / 8 RENAME / 9 LIST — edits and enumeration on the namespace | 61 |
| `svc_fs_vol_mount()` | 5 MOUNT / 6 UNMOUNT — the default-volume pair (MOUNT is idempotent on purpose, UNMOUNT is strict) | 30 |
| `svc_fs_volume()` itself | the ten cases fold into four dispatch groups, with `default` answering `ARKRTOS_VFS_EINVAL` | **31** (was 191) |

Equivalence was argued with the normalised line multiset: **only-OLD is empty** — not one case body, not
one argument check, not one lock/unlock pair and not one return value was rewritten or dropped; the ten
case bodies moved verbatim (even their indentation, because the helper `switch` sits at the same depth).
only-NEW holds 45 structural lines: four signatures, four `switch(p[0])`, eight braces, three
`int32 fs_ret;`, ten case labels (the ten labels in the entry point, once their trailing comments are
stripped, are textually identical to the originals and cancel out), four dispatch calls and four
`break;`.

This is live code in the default profile, and `shell_check.py` **actually exercises it** (`ls` and `cat`
go through this VFS SVC):

```
before (after the tenth commit)  text 367480 / data 440 / bss 767508   sha256 666ef74f...   31,462,512 B
after                            text 367528 / data 440 / bss 767508   sha256 f33290de...   31,462,512 B
```

`text` **+48 B** (constant overhead of four extra calls and four new function entry points — the inner
case bodies are byte-identical, so the growth is far smaller than the number of moved source lines);
`data` / `bss` and the image length are unchanged. `arkrtos_task.c` reports **147** warnings before and
after, all of them the file's existing `-Wpointer-to-int-cast` / `-Wint-to-pointer-cast` (this file
marshals user pointers; unrelated to the split). `shell_check.py` `PASS`
(`build/shell_check_fsvol.log`). `doc_audit.py funcs`: functions over 120 lines **23 -> 22**, and the
longest is now `apppack_scan()` (185 lines).

**Evidence tier: executed on QEMU (default profile plus end-to-end PASS, and the path is really taken);
not on board.**

#### 5.30.17 Twelfth one: `apppack_scan()` split into MOVW pair, word, same-instruction and rewritten pair (2026-11-18)

`apppack_scan()` in `kernelsrc/src/arkrtos_apppack.c` (185 lines) is the scanning core of the
four-pass differential packer: it walks bytes by Thumb instruction length and decides, at each
position, whether it is a ROM/RAM whole-word entry or a MOVW/MOVT immediate pair rewritten at link time.
The four checks have a hard ordering (the MOVW pair must come before the whole-word view, otherwise the
MOVT halfword reads as a ROM data word of `+delta`), so this commit **keeps the order** and only turns
each step into a "try once" helper:

| Function | Responsibility | Lines |
|---|---|---|
| `apppack_scan_movw_first()` | step 0: 32-bit MOVW/MOVT immediate pairs — only accepted when the three builds really differ, and `pos` must be even; on a hit it writes the entry, bumps the counter and advances 4 bytes | 66 |
| `apppack_scan_word()` | step 1: 4-byte data words (constant-pool pointers, constant tables); an entry also needs 4-byte alignment (the loader rejects unaligned entries), otherwise the position is handed back to the next step | 62 |
| `apppack_scan_same_insn()` | step 2: all three builds agree on the halfword, so skip by instruction length (2 or 4, via `apppack_is32()`) | 26 |
| `apppack_scan_movw_diff()` | step 3: the instruction itself differs, so it can only be a rewritten MOVW/MOVT pair; there is no "not mine" exit — consume one step or report `ERR_DIFF` | 59 |
| `apppack_scan()` itself | a `while(pos < len)` that calls the four steps in order, propagating `< 0` as an error and treating `!= 0` as "consumed a step" and continuing | **29** (was 185) |

All four helpers share one tri-state return contract: `1` = consumed a step (out-params `p_n` / `p_pos`
advanced, entry and counter written), `0` = not this class, negative = differential failure. To keep the
case bodies textually untouched, each helper works on local copies of `pos` / `n` and writes them back at
the end of the hit path.

The normalised comparison gives only-OLD of 7 lines in 4 classes — two `pos += ARKRTOS_APP_RELOC_MOV_SIZE;`,
one `pos += 4u;`, one `pos += adv;` and three `continue;` — each matched in only-NEW by a
`*p_pos = pos + ...;` and a `return 1;`. **No condition was rewritten, no entry encoding changed, no
counter changed, no error code swapped**, and the order of the four steps in the entry point is literally
unchanged.

Size: with the default profile (`ARKRTOS_USE_APPPACK=0`) the TU compiles to an empty object, so the
default image is **byte-identical** — text 367528 / sha256 `f33290de...` / 31,462,512 B. With the switch
forced on (the board-config shim in `build/_apppack_chk`, `-DARKRTOS_USE_APPPACK=1`), `-c` exits 0 with
**0 warnings, same as baseline**, and `text` goes 3851 -> 3947 (**+96 B**; all four helpers are inlined,
`nm` shows no symbols for them). `shell_check.py` `PASS` (`build/shell_check_apppack.log`) — the default
profile never takes this path, so that run proves "nothing was broken", not "the new code was executed".
`doc_audit.py funcs`: functions over 120 lines **22 -> 21**, longest now
`arkrtos_loader_load_buffer()` (176 lines).

**Evidence tier: compiles with the switch forced on (types and inlining checked) + byte-identical default
profile + end-to-end PASS; the scan path itself has not been executed on board or in QEMU (the default
profile does not pack), not on board.**

#### 5.30.18 Thirteenth one: `arkrtos_loader_load_buffer()` split into verify / program / commit (2026-11-18)

`arkrtos_loader_load_buffer()` in `kernelsrc/src/arkrtos_loader.c` (176 lines) is the "install an app from a
memory buffer" entry: verify -> program a slot (reserve, write header, write reloc table, write Flash in
chunks) -> read back and flip the state byte to `VALID`. The three phases have different preconditions
(read-only / holding a slot / committing it), so the split follows the phases rather than chopping statements:

| Function | Scope | Lines |
|---|---|---|
| `loader_verify_buffer()` | argument check, expose `p_src`, `arkrtos_loader_check_header(... TYPE_MASK_POOL)`, total length, whole-image CRC, signature gate; hands `p_src` / `total` to the next two phases through out-parameters | 49 |
| `loader_program_slot()` | `reserve_fixed` -> `delta_rom` / `delta_ram` -> header written as UNCOMMITTED -> header CRC -> reloc table folded into the CRC -> payload copied in chunks, patched through the table, written to Flash; **every failure path frees its own slot before returning**; success writes back `slot` / `base` / `hdr` / `crc_written` | 119 |
| `loader_commit_slot()` | read-back recheck, `p_hdr->state = VALID`, `slot_crash_cnt[slot] = 0`, `arkrtos_crash_forget`, `ptable_set_slot` | 29 |
| `arkrtos_loader_load_buffer()` itself | three calls, short-circuit per phase, plain `return` on failure | **33** (was 176) |

The middle phase stays long on purpose: it is a single straight line inside one slot, and each failure must
return the slot before returning; splitting it further would spread the "who owes a free" ledger across two
functions, which is where leaks come from. Split by phase, not by statement.

Normalised equivalence check: only-OLD holds **4 lines**, all one rename (`hdr.` -> `p_hdr->`) because the
header used to be a stack local and now has to be shared by the last two phases. only-NEW is 51 lines of
signatures, braces, four out-parameter writes and three `ret = loader_*(...); if(ret != 0){ return ret; }`.
No condition, error code, CRC rule or slot index changed.

Size: this translation unit **is** part of the LA64 default build, so this change is **not** byte-identical:
text `367528 -> 367576` (**+48 B**), `data` 440 / `bss` 767508 / total image 31,462,512 B unchanged; the
`BUILD=build/loadbuf_split` binary and a rebuilt default-directory binary are **sha256-identical**
(`eb5abe42...`) under `SOURCE_DATE_EPOCH=1600000000`. `arkrtos_loader.c` warnings stay at **21, same as
baseline** (same flags, `-c` on both the pre-split copy and the current file).

Behavioural evidence is stronger than in the previous entries because there is a real runtime reading:
`utest` case `sign_hmac_and_loader_gate` calls `arkrtos_loader_load_buffer()` twice — the first call has a
bad signature and the serial log shows `LOADER:452 signature mismatch: image rejected` (a phase-1 branch);
the second call restores the signature, but the assertion only requires "not `ERR_SIGN`", so the summary line
cannot say how far it got. A temporary probe (one log line after `loader_commit_slot` succeeds) built into
`build/_probe` produced `LOADER:2022 probe: load_buffer committed slot 0 base 0x00260000` — all three phases
ran and a slot was really committed (that reading is from the 2026-11-17 layout; on 2026-11-20 the image pool
base moved to `0x002A0000`, so slot 0 moved with it — the mechanism is unchanged). The probe was rolled back whole-file (`probe:` count 0, line endings
still `crlf 3483 / lf 3483`) and is not part of the commit. `shell_check.py` `PASS`
(`build/shell_check_loadbuf.log`, `13 matched, 13 passed, 133 assertions`).

One pitfall worth recording: `shell_check.py` hardcodes `build/qemu_loongarch64/`, so running it right after
building into another `BUILD=` directory tests the **previous** image (it happened in this round: PASS, but
that ELF was an hour older than the source). Size readings therefore come from `build/loadbuf_split`, and the
behavioural run happens only after the new source is rebuilt into the default directory.

Two gates went red on this change. Both were real, and both were fixed by adding evidence first, not by
lowering a threshold:

1. `coverage-host`: the new entry and its parameter checks are not executed by the host tests, so
   `arkrtos_loader` fell from 15.89% to 15.55%. The baseline was **not** lowered; instead
   `kernelsrc/tests/test_loader_host.c` gained `test_load_buffer_e2e()`, which fakes Flash with a RAM
   buffer (erase = fill 0xFF, program = `memcpy`, read-back = plain memory read) plus one fixed slot
   configuration, and drives verify -> program -> commit for real. Positive assertions: the slot ends up
   `VALID`, `runtime_ram_base` is frozen, the ROM table entry becomes "nominal + delta", the rest of the
   payload lands byte for byte. Negative assertions: short length -> `PARAM` with no slot taken, one
   corrupted payload byte -> `CRC` with no slot taken, a failing Flash program -> `FLASH` with exactly one
   slot taken and one returned. Coverage goes 15.55% -> **29.38%**, and the baseline is raised to 29.38 to
   freeze it; the case reports `75 passed, 0 failed` under the same flags `loader-host` uses.
2. `sec-crc`: the pin "load_buffer folds the table into crc_written" looked inside the `load_buffer` body,
   which is now in `loader_program_slot()`. The constraint did not change (fold the table before the
   payload loop), so the pin now checks "the fold line appears before the payload loop in the same file"
   and is renamed accordingly; the `drop_table_crc` mutation still turns it red (`SEC-CRC-GATE OK`,
   8 pins with mutation self-check).

`ci_gate.py` rerun: **47 check(s) passed, 0 failed, 0 skipped** (`build/ci_gate_loadbuf2.log`).

`doc_audit.py funcs`: functions longer than 120 lines go **21 -> 20**; the longest are now tied at 167 lines,
`arkrtos_mtx_lock_internal()` and `arkrtos_loader_move_slot()`.

**Evidence class: executed under QEMU (end-to-end PASS plus a utest case that really calls this function and
a measured successful commit), not on hardware.**

#### 5.30.19 Fourteenth one: `arkrtos_mtx_lock_internal()` split into fast paths / register waiter / block and claim (2026-11-18)

`arkrtos_mtx_lock_internal()` in `kernelsrc/src/arkrtos_sync.c` (167 lines) is the only mutex lock entry, and
it carries four different situations: the lock is free (take it right there), the caller already owns it
(deepen the recursion or report an error), `timeout == 0` (try once, never register a waiter), and a real
queue-and-wait (inherit priority, enqueue, block, then decide whether the wake was a handover). The
preconditions differ, but there is only one critical section, so the split follows "conclude, then re-enable
interrupts and return":

| Function | Scope | Lines |
|---|---|---|
| `mtx_lock_try_immediate()` | empty owner (including "the queue head is me, so drop my own registration and take it"), self-recursion / non-recursive error (one copy per `#if` branch), `timeout == 0` single try; returns 1 to keep waiting, 0 when `*p_ret` is final | 68 |
| `mtx_lock_register()` | priority inheritance (only when the owner's priority is lower than the waiter's) -> `waiters_add` (queue full rolls back via `recalc_priority`) -> user-mode waiter registers only (`appq_set(p_tsk, 1u)` + `WOULDBLOCK`); same 1/0 convention | 31 |
| `mtx_lock_block_and_claim()` | `propagate()` -> `trace_wait_obj()` -> `task_block_in_critical()`, then classify `reason`: `< 0` parameter error, `OBJ_DELETED`, `1` for the timeout-versus-handover race, and the spurious-wake self-check ("owner is not me, or no HANDOFF bit", with `arkrtos_diag_sync_ghost++` when the owner happens to be me); always final | 65 |
| `arkrtos_mtx_lock_internal()` itself | handle checks, critical-section entry, `arkrtos_task_get_current()` context check, three calls | **24** (was 167) |

The one rule: **each helper re-enables interrupts itself before returning**, and the entry never patches it up
afterwards - one failure, one re-enable, no double and no missing.

The helpers return "did I conclude" rather than an error code, because `ARKRTOS_SYNC_OK` is itself 0 and an
error-code return would collide with "keep going"; the verdict therefore leaves through an `int32 *p_ret`
out-parameter.

Normalised equivalence check (comments stripped, whitespace removed per line, multiset difference): only-OLD
holds **6 lines**, exactly the six `return ARKRTOS_SYNC_ERR_* / OK;` statements that moved into helpers;
only-NEW is six `*p_ret = ...; return 0;`, two `return 1;`, one `int32 ret;` and the three calls in the entry.
No condition, error code, inheritance rule or waiter-removal timing changed.

This translation unit is also linked by the host test (`kernelsrc/tests/test_sync_host.c`,
`-DARKRTOS_USE_MTX_RECURSIVE=1 -DARKRTOS_SYNC_HOST_TEST`), so the evidence includes it:
`SYNC-HOST OK (85 checks)`, plus a separate compile with `-DARKRTOS_USE_MTX_RECURSIVE=0` to prove the
non-recursive `#else` branch still builds.

Size: `arkrtos_sync.c` **is** part of the LA64 default build, so this is **not** byte-identical: text
`367576 -> 367672` (**+96 B**, the extra frames and call sites of the three helpers), `data` 440 / `bss`
767508 / total image 31,462,512 B unchanged; `BUILD=build/mtx_split` and a rebuilt default-directory binary
are **sha256-identical** (`d3c34f6e...`) under `SOURCE_DATE_EPOCH=1600000000`. Warnings for the file: **0**
(same flags, `-c` on both the pre-split copy and the current file).

Gates: `coverage-host` reports `arkrtos_sync` at **49.05%** (baseline 43.79, not lowered); `sec-crc` passes
all 8 pins (this change does not touch a CRC path); `format_gate` reports 361 own files clean;
`example/qemu_loongarch64/shell_check.py` **PASS** (`build/shell_check_mtx.log`).

`doc_audit.py funcs`: functions longer than 120 lines go **20 -> 19**; the longest is now
`arkrtos_loader_move_slot()` (167).

**Evidence class: host tests executed (85 checks) plus QEMU end-to-end PASS, not on hardware.**

#### 5.30.20 Fifteenth one: `arkrtos_loader_move_slot()` split into precheck / program / finalize (2026-11-18)

`arkrtos_loader_move_slot()` in `kernelsrc/src/arkrtos_loader.c` (167 lines) is the only in-pool move
implementation, and it did three unrelated things at once: prove the slot may move at all (state, downward
only, header valid, target erased), actually move the bytes (write an UNCOMMITTED header -> copy the reloc
table as-is -> read the payload's already-patched bytes and add the (new - old) delta -> roll every chunk
into a CRC), and finally re-verify the whole span, commit VALID with a single word and repoint the slot.
The three parts have different preconditions and different failure meanings, so they became:

| Function | Scope | Lines |
|---|---|---|
| `loader_move_precheck()` | slot state must be LOADED, `new_base` non-zero and strictly below the old base, `check_header(TYPE_MASK_POOL)`, total length, pool bounds, `span_erased()` on the target; on success hands out the old base, the total length and a header copy **already set to UNCOMMITTED** | 51 |
| `loader_move_program()` | write the UNCOMMITTED header -> `crc_header` -> copy the reloc table as-is (chunked, CRC-rolled, written) -> read the payload's old patched bytes and `reloc_apply(..., delta, 0u)` on top -> roll each chunk into the CRC; `*p_crc` hands out the CRC of what was actually written | 96 |
| `loader_move_finalize()` | full `image_crc` re-check -> single-word write of `state = VALID` -> `ptable_move` repoints the slot -> `ptable_set_slot` recomputes the entry | 32 |
| `arkrtos_loader_move_slot()` itself | three calls plus one `delta = new_base - old_base` | **25** (was 167) |

Three conventions: (1) old base / total length / header copy travel through out-parameters, so no part
re-reads the on-flash header - this function has already rewritten it, and re-reading would only fetch its
own half-written copy; (2) "decide to move" and "state is now UNCOMMITTED" happen in the same place inside
precheck instead of being a side effect in the middle of the function; (3) `delta` is computed once.

Normalised equivalence check (comments stripped, whitespace removed per line, multiset difference):
only-OLD is **19 lines, all `hdr.` -> `p_hdr->` renames** (including `hdr = *p_old;` / `hdr.state = UNCOMMITTED;`
moving into precheck); only-NEW is signatures, out-parameter writes, braces and the three calls. **No
condition, error code, CRC rule or commit order was changed.**

Size: text `367672 -> 367656` (**-16 B**), `data` 440 / `bss` 767508 / image length 31,462,512 B unchanged;
under `SOURCE_DATE_EPOCH=1600000000` the two `.bin` files from `BUILD=build/move_split` and a rebuild of the
default directory are **byte-identical** (`f7658a81...`). Single-file warnings **21 = 21 before the split**
(this file always had 21; the point is only that the count is strictly unchanged).

The host test is the real gain here: `find_clean()` / `move_slot()` / `pool_free()` all scan absolute
addresses starting at `IMAGE_POOL_BASE`, so on a host the move path used to contribute 0 covered lines. The
new `test_move_slot_e2e()` uses `VirtualAlloc` (POSIX branch: `MAP_FIXED`) to map `0x08060000` for real and
then runs one genuine reclaim against a RAM fake Flash: an image loaded at "pool base + one sector" is
compacted down to the pool base, the header is re-committed as VALID, the ROM word entry gets the
`(new base - old base)` delta added on top of what was already patched, the old range returns to erased
state, and a second reclaim moves nothing. `loader-host: 88 passed, 0 failed` (was 75).

Two pitfalls that only show up on a host:

1. **The mapping length must be `IMAGE_POOL_SIZE`, not `IMAGE_POOL_USABLE_SIZE`.** The reclaim
   sector loop runs `pool_units` (= `IMAGE_POOL_SIZE` / sector) sectors; the trailing reserved sector lies
   outside USABLE but is still read by `span_erased()` => mapping only USABLE reads unmapped memory and
   segfaults - it is not "a bit less coverage", it is a crash.
2. **`arkrtos_loader_reclaim()` returns the number of sectors actually erased, not a status code.** After
   the move the sector holding the old copy is unused, so that pass erases it and the first reclaim
   returns **1**; only the second returns 0.

Gates: `coverage-host` reports `arkrtos_loader` **45.25%** (previous baseline 29.38, **not lowered** - per
the standing rule the baseline was raised to the measured value with `--update`; `arkrtos_sync` was
likewise raised from 43.79 to the measured 49.05 in the same run); `sec-crc` 8 pins; `format_gate` 361 own
files clean; `example/qemu_loongarch64/shell_check.py` **PASS**.

`doc_audit.py funcs`: functions over 120 lines **19 -> 18**; the longest is now `arkrtos_guard_tick()` (166).

**Evidence tier: host tests really executed (88 checks) + QEMU end-to-end PASS; not verified on board.**
The runtime evidence for the move path comes from the **host** (`VirtualAlloc` pinning the pool at its real
absolute address + RAM fake Flash), not from QEMU or hardware; when the mapping fails the test prints
`SKIP` and returns instead of pretending it ran.

#### 5.30.21 Sixteenth one: `arkrtos_guard_tick()` split into free evidence / contract / audit / charge (2026-11-18)

`arkrtos_guard_tick()` in `kernelsrc/src/arkrtos_guard.c` (166 lines) runs every tick, but its parts run at
different cadences: "who ran" is recorded every tick, "contract violations" is evaluated every service tick,
"structure audit" runs once per `ARKRTOS_GUARD_AUDIT_DIV` service ticks, and "charge this reset to the broken
images" runs at most once per boot. Four different triggers in one function make it impossible to read which
part runs when:

| Function | Scope | Lines |
|---|---|---|
| `guard_mark_running()` | free evidence: record `cpu_tick` / `task_id` for whatever was on the CPU at this tick (**not** used to satisfy the contract, as the header says) | 8 |
| `guard_count_violations()` | judge each task that declared a period: a vanished task drops its contract (`declared--`), otherwise only the beat age matters; returns this tick's violation count | 40 |
| `guard_structure_audit()` | bump `g_audit_div` and run `arkrtos_audit_run()` once every `ARKRTOS_GUARD_AUDIT_DIV` service ticks, writing back `audit_mask` / `audit_runs` | 13 |
| `guard_starve_charge()` | the first time the verdict is bad, charge one crash per still-violating image (latch is `g_status.starves`): walk, `ptable_find_task`, `crash_fault`, log `CRASH` if the slot ended up held, then record `AUDITFAIL` / `GUARDHB` faults per verdict bit and log `GUARD` | 68 |
| `arkrtos_guard_tick()` itself | get tick -> free evidence -> service-tick gate -> violation count -> audit -> compose `verdict` -> feed or starve (the starve side only calls `guard_starve_charge()` while `starves == 0`) | **59** (was 166) |

Three conventions: (1) only `guard_count_violations()` writes `declared` / `misses`, so only it can shrink the
contract set; (2) audit and contract do not depend on each other, so their order does not change the readings -
it is kept as before (contract first) because `verdict` is the conjunction of both; (3) the `GUARD` log inside
`guard_starve_charge()` used to print the local `violating`, which is out of scope after the split, so it now
reads `g_status.violating` (written by the entry before the call) - **same number, same meaning**.

Normalised equivalence check: only-OLD is **a single line** - `(uint32)violating);`, exactly the rename in (3);
only-NEW is 20 lines of signatures, the two local declarations (`int32 id;` / `uint32 violating;`),
`return violating;` and the four calls from the entry. **No condition, error code, log text or charge timing
was changed.**

Size: text `367656 -> 367752` (**+96 B**, the four helper frames and call sites), `data` 440 / `bss` 767508 /
image length 31,462,512 B unchanged; under `SOURCE_DATE_EPOCH=1600000000` the two `.bin` files from
`BUILD=build/guard_split` and a rebuild of the default directory are **byte-identical** (`783c394d...`).
`arkrtos_guard.c` has **0** warnings.

Gates: `coverage-host` reports all 10 modules at or above baseline (this file is not one of the measured
targets, so no baseline was touched); `sec-crc` 8 pins; `format_gate` 361 own files clean; the LA64
`example/qemu_loongarch64/shell_check.py` run **PASSES**.

`doc_audit.py funcs`: functions over 120 lines **18 -> 17**; the longest is now `arkrtos_mbuf_recv_internal()`
(153).

**Evidence tier: compiles + same warning count + two reproducible builds with identical sha256 + QEMU
end-to-end PASS; not verified on board.** No new test came with this one: every branch of
`arkrtos_guard_tick()` needs a real task table, a real watchdog and a real crash counter; on a host that would
mean a pile of stubs whose readings say nothing about "should the watchdog be fed". `utest` and `shell`
exercise its call site, not its branches, so "ran once without crashing" is not written up as "branches
verified".

#### 5.30.22 Seventeenth one: `arkrtos_mbuf_recv_internal()` split into take-one / wait-one, dropping a verbatim copy (2026-11-18)

In `arkrtos_mbuf_recv_internal()` (`kernelsrc/src/arkrtos_sbuf.c`, 153 lines) the block that answers "has a
whole message arrived, and if so take it" appeared **twice, character for character**: once as the immediate
attempt before blocking, once as the retry after `ARKRTOS_WAKE_HANDOFF`. Editing one copy and not the other
would never be noticed:

| Function | Scope | Lines |
|---|---|---|
| `mbuf_recv_try_take()` | one "has it arrived" probe: returns 0 when incomplete (IRQ still off, caller decides); when complete it finishes the whole job - drop the message if `buf` is too small and hand back `TOO_SMALL`, otherwise skip the header, copy the payload, `wake_one`, trace, enable IRQ, switch task, hand back the length | 46 |
| `mbuf_recv_wait()` | known-incomplete and the caller is willing to wait: each round `waiter_add` -> handler check -> remaining time -> `trace_wait_obj` -> `task_block_in_critical`; without `WAKE_HANDOFF` it returns param error / timeout by `reason`, with it it retries `try_take()` and keeps looping if still incomplete | 52 |
| `arkrtos_mbuf_recv_internal()` itself | argument and handle checks -> disable IRQ -> immediate `try_take()` -> `timeout_ms == 0` immediate timeout -> `get_current` context check -> compute `start_tick` / `deadline` -> `mbuf_recv_wait()` | **47** (was 153) |

Three conventions: (1) the `mlen` test order and thresholds are unchanged - `(mlen <= 0) || (p_sb->count < ...)`
is exactly the negation of the old `(mlen > 0) && (p_sb->count >= ...)`, not a new condition; (2) "too small
means drop the whole message" stays inside the helper rather than being handed to the caller as an error code -
dropping is part of taking, and it must stay atomic with `wake_one` / IRQ enable / task switch; (3) every return
path still enables IRQ itself, and the only exit that does not is `try_take()` returning 0, because the caller is
still inside the critical section.

Normalised equivalence check: only-OLD **26 lines reduce to two things** - the second verbatim copy of the take
block (drop path and normal path, 19 lines), and `return ret_len;` / `return ARKRTOS_SBUF_ERR_TOO_SMALL;` being
rewritten as "write `*p_ret` then `return 1;`". only-NEW's 20 lines are the two signatures, `return 0;`,
`*p_ret = ...; return 1;`, the `mbuf_recv_wait()` loop and the three calls from the entry. **No condition, error
code, trace call, IRQ-enable or task-switch timing was changed.**

Size: text `367752 -> 367752` (**+/-0 B**), `data` 440 / `bss` 767508 / image length 31,462,512 B unchanged;
under `SOURCE_DATE_EPOCH=1600000000` the `.bin` from `BUILD=build/sbuf_split` and the rebuild in the default
directory are **sha256-identical** (`783c394d0acfa98e694bcec1effecffb19fe34a61aa3a738c75ccce24330a0cd`), and it is
the **same hash as the pre-split image** - the compiler had already merged the duplicate block, so this one buys
readability, not bytes. `arkrtos_sbuf.c` has **0** warnings.

Gates: `coverage-host` moves this file **44.85% -> 46.69%** (the second copy is never reached from the host flow,
so removing it removes permanently-unexecuted lines from the denominator; the baseline is raised with `--update`
to the measured **46.69**, **never lowered**), the other 9 modules stay at or above baseline; `sec-crc` 8 pins;
`format_gate` 361 own files clean; the LA64 `example/qemu_loongarch64/shell_check.py` run **PASSES** (`mbuf`
send/recv is really exercised by `utest`).

`doc_audit.py funcs`: functions over 120 lines **17 -> 16**; the longest is now `audit_partition()` (152).

**Evidence tier: compiles + same warning count + two reproducible builds sha256-identical to each other and to
the pre-split image + QEMU end-to-end PASS; not verified on board.** No new test came with this one: every branch
of `mbuf_recv_wait()` needs a real task table, a real blocking wake and a real timeout advance; on a host that is
stubs. `utest` and `shell` exercise the call site, not the branches.

#### 5.30.23 Eighteenth one: `audit_partition()` split into identity+Flash / pool / config / RAM / crash journal / image pool (2026-11-18)

`audit_partition()` in `kernelsrc/src/arkrtos_audit.c` (152 lines) was a **flat list of assertions**: every
group checked a different invariant of the same partition table, all reporting through the same
`audit_fail(p, ARKRTOS_AUDIT_PARTITION, INDEX_NONE)`. Flat, it hides both "which groups are independent" and
"after which group the function must stop":

| Function | Checks | Lines |
|---|---|---|
| `audit_part_basic()` | `p->checks++`; the three identity fields (magic / version / `hw_compat_id`) - if any is wrong it **returns 0** so the caller stops (a table that is not this table has meaningless fields); kernel and pool both exist inside Flash and do not overlap. Returning 1 means the rest can be checked | 31 |
| `audit_part_pool()` | pool geometry: sector alignment, `pool_units` matches `size/sector`, `reserve <= units`, `usable_size` deducts the reserve exactly once, `alloc_unit` is a power of two within `[4, sector]` | 26 |
| `audit_part_config()` | device config region: either wholly absent (both fields 0) or a real in-Flash range that overlaps neither kernel nor pool | 20 |
| `audit_part_ram()` | the three RAM regions (share / kernel / image): each non-empty, inside the chip, pairwise disjoint | 29 |
| `audit_part_crash()` | crash journal geometry (tail of share RAM, word-aligned); with `ARKRTOS_USE_CRASH_LOG` on it also compares the macros against `arkrtos_crash_area_base()/size()` and the journal size | 29 |
| `audit_part_image()` | image pool shape: min/max block are powers of two, min <= max, total size and base are both aligned to the min block | 12 |
| `audit_partition()` itself | fetch the table -> fail on a null table -> compute `flash_end`/`ram_end` -> stop when `basic()` returns 0 -> call the other five in the original order | **25** (was 152) |

Three conventions: (1) **only the identity group changes control flow** (the original `return`ed there; the
other groups only accumulate `mask`), so only `basic()` has a return value and 0 means "stop reading";
(2) the six groups share no mutable state - they read the table and write `p->mask/index/checks` only, and their
order is identical to the original except that identity comes first; (3) `p->checks++` still happens exactly
twice - once in `basic()` and once inside the `#if` of `crash()` - **no more, no fewer** (`checks` counts "how
many comparisons really ran"; its position cannot be moved casually).

Normalised equivalence check: **only-OLD is empty (0 lines)** - every statement of the original lives unchanged
in its new place, indentation included; only-NEW's 37 lines are the six signatures, seven brace pairs,
`return 0;` / `return 1;` and the six calls from the entry. This is the first split so far with **nothing
dropped and nothing renamed**.

Size: text `367752 -> 367752` (**+/-0 B**; all six helpers have a single call site and `-O2` inlines them back),
`data` 440 / `bss` 767508 / image length 31,462,512 B unchanged; under `SOURCE_DATE_EPOCH=1600000000` the `.bin`
from `BUILD=build/audit_split` and the rebuild in the default directory are **sha256-identical**
(`ae8aee71...`). `arkrtos_audit.c` has **0** warnings.

Gates: `coverage-host` keeps all 10 modules at or above baseline (this file is not a measured target, baseline
untouched); `sec-crc` 8 pins; `format_gate` 361 own files clean; the LA64
`example/qemu_loongarch64/shell_check.py` run **PASSES**.

`doc_audit.py funcs`: functions over 120 lines **16 -> 15**; the longest is now `arkrtos_loader_reserve_fixed()`
(148).

**Evidence tier: compiles + same warning count + two reproducible builds with identical sha256 + only-OLD empty
+ QEMU end-to-end PASS; not verified on board.** No new test came with this one: all six groups read the real
partition table (`arkrtos_ptable_get()` plus board macros); making one assertion red on a host would mean
faking a whole table, and a faked red only proves the assertion is written correctly, not that the real layout
is right.

#### 5.30.24 Nineteenth one: `arkrtos_loader_reserve_fixed()` split into window / conflict / detach / claim (2026-11-18)

`arkrtos_loader_reserve_fixed()` in `kernelsrc/src/arkrtos_loader.c` (148 lines) did four jobs inside one
loop: compute the RAM window, decide whether this slot can take the image, decide whether something is running
inside it, then detach old records and register the slot with a clean landing area. Four different failures with
four different return codes all lived in the same loop body:

| Function | Scope | Lines |
|---|---|---|
| `loader_fixed_ram_window()` | round the header's `ram_size` up to a power of two (same convention as the boot scan; the configured value is an upper bound, not the window), `ERR_SIZE` above `SLOT_RAM_MAX_BLOCK` | 17 |
| `loader_fixed_slot_busy()` | walk the partition table; any overlapping slot in state `RUNNING` gives `ERR_BUSY` (erasing it would set that image running off the rails); every other state is overwritable | 23 |
| `loader_fixed_slot_detach()` | overwrite install: `ptable_free` every old record overlapping this slot, so the table always equals the configured slot, no more, no less | 18 |
| `loader_fixed_claim()` | `ptable_alloc` the whole slot -> `ram_bind` -> `clear_span` the landing area; on a failed clear it logs `LOADER`, frees the slot and returns `ERR_FLASH`; on success it hands back `base` / `ram_base` through out-params and returns the slot number | 24 |
| `arkrtos_loader_reserve_fixed()` itself | fetch table / configured slots -> `want` -> window (fail => `ERR_SIZE`) -> consume the one-shot hint -> per-slot three filters (type, hint, fits) -> busy -> detach -> claim | **64** (was 148) |

Three conventions: (1) **the window is computed once**, the loop only compares - the original computed it before
the loop, so semantics are unchanged, but "cannot compute it means the whole thing does not apply" is now
expressed by a return value; (2) `ERR_BUSY` and `ERR_FLASH` still mean "an image is running" and "cannot clean
it", not one generic failure; (3) the one-shot hint is still consumed **before any slot is taken** (it is
consumed even if the window computation fails) - that is the original order and it was not adjusted.

Normalised equivalence check: only-OLD **4 lines** - `int32 slot;` merged with
`slot = ptable_alloc(...)` into `int32 slot = arkrtos_ptable_alloc(...)`, and the `ram_bind` / `*p_ram_base`
arguments renamed from `slots[i].ram_base` to the parameter `ram_base`; only-NEW's 35 lines are the four
signatures, `uint32 j;` / `uint32 ram_size;`, `return 0;` / `return ERR_*`, braces and the four calls from the
entry. **No condition, return code or log text was changed.**

Size: text `367752 -> 367752` (**+/-0 B**; all four helpers inlined), `data` 440 / `bss` 767508 / image length
31,462,512 B unchanged; under `SOURCE_DATE_EPOCH=1600000000` the `.bin` from `BUILD=build/reserve_split` and the
rebuild in the default directory are **sha256-identical** (`63796b55...`). `arkrtos_loader.c` has **21 warnings
= 21 before the split** (all pre-existing pointer-width casts).

Gates: `loader-host: 88 passed, 0 failed` (this file is also linked into the host suite); `coverage-host` moves
`arkrtos_loader` **45.25% -> 45.77%** (baseline raised to the measured value, never lowered); `sec-crc` 8 pins;
`format_gate` 361 own files clean; the LA64 `example/qemu_loongarch64/shell_check.py` run **PASSES**.

`doc_audit.py funcs`: functions over 120 lines **15 -> 14**; the longest is now `arkrtos_net_validate()` (144).

**Evidence tier: host suite really ran (88 checks) + compiles + same warning count + two reproducible builds with
identical sha256 + QEMU end-to-end PASS; not verified on board.** No new runtime reading for the fixed-slot path
itself: it needs a board-level slot table (`arkrtos_layout_slots()` is generated from `config/`) plus a real Flash
backend; on the host `test_load_buffer_e2e` goes through the in-pool AUTO path and never reaches this function.

#### 5.30.25 Twentieth one: `arkrtos_net_validate()` split by the argument shape of each sub command (2026-11-18)

`arkrtos_net_validate()` in `kernelsrc/src/arkrtos_net.c` (144 lines) was a flat switch of sixteen cases,
each case body doing its own "is this handle mine" plus its own buffer checks. Three kinds of check were
copy-pasted across a dozen cases, so verifying one rule meant reading the whole switch:

| Function | What it owns | Lines |
|---|---|---|
| `net_validate_own()` | the single exit for sub commands whose only requirement is "the handle belongs to the caller" | 5 |
| `net_validate_listen()` | `own` plus the backlog limit of 255 | 8 |
| `net_validate_send()` | `own` plus the `0xFFFF` length cap plus `user_ro_ok` when non-empty (**SEND and SENDTO had byte-identical case bodies**, they now share this one) | 13 |
| `net_validate_recv()` | `own` plus a non-zero length within `0xFFFF` plus `dev_buf_ok` | 13 |
| `net_validate_recvfrom()` | calls `net_validate_recv()`, then checks the two optional 4-byte outputs | 15 |
| `net_validate_getsockopt()` | `own` plus one optional 4-byte output | 13 |
| `net_validate_name()` | `own` plus two optional 4-byte outputs (shared by GETSOCKNAME / GETPEERNAME) | 15 |
| `net_validate_shutdown()` | `own` plus `how` not beyond `SHUT_RDWR` | 8 |
| `net_validate_poll()` | `own` plus a non-zero event mask without bits beyond IN/OUT/ERR | 14 |
| `arkrtos_net_validate()` itself | `SOCKET` still inline (the only sub command that does not look at a handle), every other case is `return net_validate_*(p);`, `default` still `EINVAL` | **49** (was 144) |

Three rules: (1) grouping is by **argument shape**, not one helper per sub command -- the five sub commands
that only check ownership (BIND/CONNECT/ACCEPT/CLOSE/SETSOCKOPT, written twice before) share
`net_validate_own()`; (2) `recvfrom` is a superset of `recv`, so it calls `net_validate_recv()` first and the
order "length and output first, then the two optional address outputs" is unchanged; (3) the entry point adds
no checks of its own; every helper returns its own verdict, and the set and order of return codes across the
sixteen cases is untouched.

Normalised equivalence: only-OLD is **24 lines**, each attributable -- 19 of them are the second copy of the
**byte-identical SENDTO case body** removed by merging into `net_validate_send()`, the rest are the two places
where `if(net_validate_own(p) != 0) return ...;` became one combined condition and the `return 0;` reshaping;
only-NEW is 36 lines of signatures, `return net_validate_*(p);`, braces and indentation.
**No condition, return code or case mapping was changed**; the SEND/SENDTO merge is a designed deduplication,
not a semantic change.

Size: text `367752 -> 367752` (**+/-0 B** -- all nine helpers inline, and the compiler had already merged the
two duplicate SEND/SENDTO bodies), `data` 440 / `bss` 767508 / image total 31,462,512 B unchanged; under
`SOURCE_DATE_EPOCH=1600000000` the `BUILD=build/net_split` and default-directory `.bin` files are **sha256
identical** (`63796b55...`), and identical to the previous split as well -- same shape as the seventeenth one:
this buys readability, not size. `arkrtos_net.c` has **0 warnings** (the file never had any).

Gates: `coverage-host` all ten modules at or above baseline (`arkrtos_net` is not a coverage target, baseline
untouched); `sec-crc` 8 pins pass; `format_gate` 361 own files clean; `shell_check.py` **PASS**.

`doc_audit.py funcs`: functions over 120 lines **14 -> 13**; the longest is now `arkrtos_mini_run()` (144).

**Verdict class: compiles + same warning count + two reproducible builds with identical sha256, identical to the
pre-split image + every only-OLD line attributed + QEMU end-to-end PASS, never run on hardware.**
No new test cases: the nine branches need real socket handles, a real `net_own` ledger and a real App window
boundary to tell apart; a host harness could only stub them, and a stubbed red/green would only prove the
predicates are written correctly, not that the real path is.

#### 5.30.26 Twenty-first one: `arkrtos_mini_run()` split into path / claim / start / commit / rollback (2026-11-18)

`arkrtos_mini_run()` in `kernelsrc/src/arkrtos_mini.c` (144 lines) did five things in a row: measure the
path, claim an instance slot, read the image and borrow two blocks, start the task and fill its TCB, then move
the slot from `LOAD` to `RUN`; any failure in the middle jumped to one `out:` label. Every step had its own
error code, and a single body made "which step failed" unreadable:

| Function | What it owns | Lines |
|---|---|---|
| `mini_run_check_path()` | measures the length: non-empty and within `ARKRTOS_MINI_PATH_MAX`, never truncated (truncation would let two different paths collide into one identity) | 19 |
| `mini_run_slot_claim()` | crash hash -> mask interrupts -> "disabled" / "loading busy" -> scan for a free slot and count the running ones (hitting the concurrency cap is also `BUSY`) -> clear the slot, set `LOAD`, store the path, pin this load's block limit, set `g_mini_busy`; hands out the slot and `max_block` | 57 |
| `mini_run_start_task()` | `arkrtos_task_register`; on failure it returns both blocks with `ptable_mini_free` first and yields `ERR_TASK`; on success fills `rom_*` / `ram_*` / `is_priv` and calls `mpu_build_task` | 26 |
| `mini_run_commit()` | under the lock, moves the slot from `LOAD` to `RUN`, writes `pt_index` / `ram_block` / the seven `info.*` fields, releases `g_mini_busy` | 20 |
| `mini_run_abort()` | rollback: clears the claimed slot and releases `g_mini_busy` (the old `out:` block) | 12 |
| `arkrtos_mini_run()` itself | five sequential calls plus one `MINI` log line and `sched_activate_higher` on success | **47** (was 144) |

Three rules: (1) **the atomicity of the claim is preserved** -- "check disabled / check busy / scan / set
LOAD / set busy" all still happen inside one interrupt-masked region, and by the time
`mini_run_slot_claim()` releases the lock the slot is sitting there with its path; (2) rollback still has a
single entry (`out:` -> `mini_run_abort()`), shared by the `load_image` and `start_task` failures, one cleanup
per failure, no double free; (3) `max_block` is still read **before** the lock is released (the original
comment "which limit this load uses is fixed right here" still holds).

Normalised equivalence: only-OLD is **21 lines**, all attributable -- 18 are `img.` -> `p_img->` renames
(the image struct is held by the entry point and shared by the later stages), 1 is
`max_block = g_mini_max_block;` becoming `*p_max_block = ...`, 1 is `uint32 irq2;` plus its lock/unlock
rewritten as `irq` inside `mini_run_abort()` (the rollback no longer borrows the entry point's `irq`);
only-NEW is 60 lines of signatures, local declarations, `return 0;` / `return ret;`, braces and the five
calls. **No condition, return code, log text or interrupt boundary was changed.**

Size: under the default QEMU LA64 board profile **this TU is an empty target** --
`board/qemu_loongarch64/arkrtos_board_config.h` sets `ARKRTOS_USE_MINIAPP` to 0 -- so text `367752 -> 367752`,
`data` 440 / `bss` 767508 / image total 31,462,512 B unchanged, and both `.bin` files are sha256 identical
under `SOURCE_DATE_EPOCH=1600000000` (`63796b55...`), **the same hash as before the split**. So that "empty
target" does not hide the change, the TU was compiled on its own with a shim header
(`build/_mini_chk/arkrtos_board_config.h`: real board config first, then `#undef` / `#define
ARKRTOS_USE_MINIAPP 1`): **exit=0**, warnings **5 = 5 in the baseline** (all pre-existing
`-Wint-to-pointer-cast`, the only difference being the function name printed with the warning, now
`mini_run_start_task` instead of `arkrtos_mini_run`).

Gates: `coverage-host` all ten modules at or above baseline (`arkrtos_mini` is not a coverage target,
baseline untouched); `sec-crc` 8 pins; `format_gate` 361 own files clean; `shell_check.py` **PASS**;
`ci_gate` **47 passed / 0 failed**.

`doc_audit.py funcs`: functions over 120 lines **13 -> 12**; the longest is now `arkrtos_mq_send_internal()`
(143).

**Verdict class: compiles (including the forced MINIAPP=1 build) + same warning count + default-profile
sha256 identical to the pre-split image + QEMU end-to-end PASS, never run on hardware.**
This one has **no runtime reading**: loading a MiniApp needs the file system, the instance table and a real
RAM pool, while the QEMU LA64 board profile keeps `ARKRTOS_USE_MINIAPP` off; turning it on means changing the
board profile, which is a different change (it would grow the default image), so it is not done here.

#### 5.30.27 Twenty-second one: `arkrtos_mq_send_internal()` split into deliver / no-wait / register / classify-after-block (2026-11-18)

`arkrtos_mq_send_internal()` in `kernelsrc/src/arkrtos_mq.c` (143 lines) was a three-stage
"fast path + sleep + re-check", with four unrelated jobs wedged in between: deliver and wake a receiver,
drop a stale registration when the queue is full and the caller will not wait, register itself in the waiter
table, and classify the five outcomes of the blocking call. In one body with a dozen `return`s, every one of
them required re-reading "is the interrupt still masked here, has my registration been removed":

| Function | What it owns | Lines |
|---|---|---|
| `mq_send_deliver()` | `arkrtos_mq_put` -> `wake_one` -> trace -> unmask -> switch task; **the fast path and the "space arrived" tail are the same piece** | 8 |
| `mq_send_no_wait()` | drops the caller's possibly stale registration (a user-mode poll finishes with `timeout==0`, and one stale entry would occupy a slot in the send waiter table forever), unmasks and returns `FULL` | 11 |
| `mq_send_waiter_push()` | `waiter_add`; `-2` (already registered) counts as success and the caller continues, a genuinely full table yields `NOSPACE` | 10 |
| `mq_send_after_block()` | five outcomes: `sync_in_handler` -> `WOULDBLOCK`; `ret<0` -> remove registration + `CONTEXT`; `OBJ_DELETED` -> **keep** the registration + `DELETED`; `WAKE_TIMEOUT` -> remove + `TIMEOUT`; anything else returns 1 meaning "woken, re-check the space" | 34 |
| `arkrtos_mq_send_internal()` itself | argument/handle/state checks -> mask -> deliver when not full -> `timeout==0` goes no-wait -> fetch the current task -> record start tick and deadline -> register -> block -> classify -> `while(count>=DEPTH)` re-queue against the remaining time -> deliver | **55** (was 143) |

Three rules: (1) **there is exactly one delivery piece** -- the old code had two verbatim copies of
`put` / `wake_one` / trace / unmask / switch (the immediate attempt before blocking, and the tail once space
was finally obtained), and breaking one of them gives no warning; both now share `mq_send_deliver()`, which
is **in-design deduplication, not a semantic change**; (2) every helper unmasks before returning (the rule
from the sixteenth split onward) and the entry point does not re-unmask; but "registration and
`block_in_critical` must stay in one critical region" is **not** broken apart -- the entry point still keeps
interrupts masked after `waiter_push()`, and the cut sits between those two lines; (3) the `OBJ_DELETED`
branch **deliberately does not remove the registration** (the queue was cleared by whoever deleted it; going
into their table to unlink ourselves would be an out-of-bounds operation), preserved verbatim with a comment.

Normalised equivalence: only-OLD is **11 lines**, all attributable -- 5 are the second verbatim delivery
copy (two -> one), 4 are `return ARKRTOS_MQ_ERR_*;` becoming `*p_ret=...; return 0;`, 2 are
`int32 added = ...` and `if((added < 0) && (added != -2))`; only-NEW is 32 lines of signatures, local
declarations, `return 0;` / `return 1;`, braces and the four calls from the entry point. **No condition,
error code, log text or interrupt boundary was changed.**

Size: this one is **not** byte-identical -- the deduplication really removes code: text `367752 -> 367608`
(**-144 B**), `data` 440 / `bss` 767508 / image total 31,462,512 B unchanged, and both `.bin` files are
sha256 identical under `SOURCE_DATE_EPOCH=1600000000`
(`c6f984f31f23080b8ab0d611ea56c37768916b635bae64bac34891813b402276`); `arkrtos_mq.c` warnings
**0 = 0 in the baseline** (the three warnings in the build log come from the pre-existing LA64 pointer-width
casts in `arkrtos_shell_image.c` / `arkrtos_shell_misc.c`, not from this file).

**Two gates turned red, both fixed by adding evidence, never by lowering a baseline:**

- `coverage-host` first failed with `arkrtos_mq 43.24% < baseline 43.42%`. A manual gcov reproduction (two
  directories, `build/_mqcov` and `build/_mqcov_base`, same host harness) showed this was not a coverage
  loss: before the split **155 of 357 executable lines ran**, after it **160 of 370** -- **executed lines +5,
  denominator +13** (the new helper signatures and `*p_ret=...` lines). It is purely "the denominator grew".
  The fix was to add **real test cases** to `kernelsrc/tests/test_mq_host.c`, not to touch a threshold.
- Those cases first make the two kernel stubs **programmable**: `arkrtos_task_get_current()` now returns
  `g_cur_task` (default 0) instead of a hard 0, and `arkrtos_task_block_in_critical()` returns one of five
  values selected by `g_block_mode` instead of a hard -1 (mode 0, the default, still returns -1). **The
  defaults are identical to the pre-split stubs, so the eight earlier sections run the exact same path**;
  only the new "10. blocking send" section flips them. Six paths are asserted one by one: A) a task exists
  but cannot block -> five attempts in a row must all be refused (a leaked registration would collide with
  the duplicate check on the second attempt); B) woken but the space was taken again -> re-queues once and
  finally times out; C) woken with space available -> delivered, FIFO preserved; D) the remaining time is
  already gone -> no re-queue, times out directly; E) the queue is deleted while waiting; F) a user-mode
  poll -> `WOULDBLOCK` (**the only outcome distinguishable by value: -4 rather than -1**). The suite went
  from **61 to 88 checks** (`MQ-HOST OK (88 checks)`). `coverage_gate.py --update` then raised
  `arkrtos_mq` from **43.42% to the measured 63.51%**, with the other nine modules at or above their
  baselines (the five `after_block` classes, the full waiter-table branch of `waiter_push()` and the
  delivery tail that used to be unreachable now really execute).

Gates: `coverage-host` all ten modules at or above baseline (the baseline was **raised**, not lowered);
`sec-crc` 8 pins; `format_gate` 361 own files clean; `doc_audit.py funcs` functions over 120 lines
**12 -> 11** (the longest is `elf_load()` at 143 again); `example/qemu_loongarch64/shell_check.py`
**PASS**; `ci_gate` **47 passed / 0 failed**.

**Verdict class: host test suite really executed (88 checks, including the six blocking-send paths) +
compiles + same warning count + two reproducible builds with the same sha256 + QEMU end-to-end PASS, never
run on hardware.** The runtime evidence for the blocking paths comes from the host (driven by programmable
stubs, judged on return values and queue state, not by a real scheduler); really sleeping, really being
woken by an ISR and really advancing to a timeout still need a hardware case.

#### 5.30.28 Twenty-third one: `elf_load()` split into args / window layout / entry / segments / stack (2026-11-18)

`elf_load()` in `kernelsrc/src/arkrtos_elf.c` (143 lines) was the pipeline itself: argument and signature
gates, window layout, reading the header, entry check, segment check + write, stack build, task start,
filling in the readings. Each of the first six gates was "return its own error code as-is", so eight error
codes lived in one body, with two blocks of comments that must stay whole (the stack-size rule and the
assembly-time race) wedged in between:

| Function | What it owns | Lines |
|---|---|---|
| `elf_prepare_args()` | non-empty path -> **signature gate** -> `argc` bounds -> `argv` defaulted to `path` -> every item non-null; hands out the final `argc`/`argv` | 53 |
| `elf_window_layout()` | the three window bands `win_top` / `argv_start` (16-byte aligned) / `stack_bottom`; any empty band is `ERR_LAYOUT` | 20 |
| `elf_check_entry()` | the entry lies in the executable band and is 4-byte aligned | 12 |
| `elf_load_segments()` | `elf_check_segments` first (writing not a single byte), then `elf_write_segments`; hands out `segs`/`bytes` | 27 |
| `elf_stack_build()` | with paging, activate the space before `elf_build_stack`; hands out `sp` | 22 |
| `elf_load()` itself | read the ELF header, five sequential calls, compute `stack_bytes`, start the task, fill the seven `p_info` fields | **88** (was 143) |

Three rules: (1) **the signature gate still sits after the non-empty-path check and before the ELF header
read** -- that order has a history (it keeps a "bad format" error from covering up "the file is unsigned",
and avoids running the HMAC for an empty path); it moved together with `elf_prepare_args()` and did not
shift; (2) the `#if (ARKRTOS_USE_EXEC_SIGN == 1)` and `#if (ARKRTOS_USE_PAGING == 1)` blocks each stay in
the helper they belong to, so a disabled branch emits no symbol at all (in a paging-off profile
`elf_stack_build()` swallows its parameter with `(void)space;` and raises no unused warning); (3) the two
"must stay whole" comments stay at the entry point right above `elf_start_task()` -- they explain why
"register -> drop privilege -> write back MPU" cannot be interrupted, which is the entry point's semantics,
not any helper's.

Normalised equivalence: only-OLD is **4 lines**, all "declaration merged with initializer" -- 1 is
`rc = elf_verify_signature(path);` (now `int32 rc = elf_verify_signature(path);`, scoped inside the
helper's `#if` block) and 3 are `win_top = ...` / `argv_start = ...` / `stack_bottom = ...` (now
initialised declarations, because their first assignment in the helper is already their value); only-NEW is
75 lines of signatures, local declarations, `return` / `*p_... =`, braces and the five calls.
**No condition, error code, address computation or conditional-compilation boundary was changed.**

Size: this one is **not** byte-identical -- text `367608 -> 367640` (**+32 B**), `data` 440 / `bss` 767508 /
image total 31,462,512 B unchanged, two independent builds under `SOURCE_DATE_EPOCH=1600000000`
(`build/qemu_loongarch64` and `build/_elf_repro`) produce the same `.bin` sha256
(`1b6982cceaf26da927284bfaf3ff7fdefabbe53ba06727d3d9774f871b21b7a3`), different from the pre-split one
(`c6f984f3...`); `arkrtos_elf.c` warnings **0 = 0 before the split** (the three warnings in the build log
are still the pre-existing LA64 pointer-width casts in `arkrtos_shell_image.c` / `arkrtos_shell_misc.c`).

Gates: `coverage-host` all ten modules at or above baseline (this file is not a coverage target, baseline
untouched); `sec-crc` 8 pins; `format_gate` 361 own files clean; `doc_audit.py funcs` functions over 120
lines **11 -> 10** (the longest is now `arkrtos_sync_release_task()` at 141); `shell_check.py` **PASS**;
`ci_gate` **47 passed / 0 failed**.

**The first end-to-end run failed and that is recorded here, not glossed over**: `FAIL: help output has no
command 'blk'`. The raw serial output shows `blk` is registered (`[boot] ... blk=1`); what actually happened
is the pre-existing intermittent `ecode=0x000d era=0x00000008` exception -- it killed the kernel right after
`[MOD] tamper check PASS`, so the shell never reached `help`. A plain re-run is **PASS**. This change
contains no exception / privilege / context-switch path (it only moved argument and layout computation) and
the exception landing after the mod demo is unrelated; the root cause of that intermittent exception is
still open under the §5.13.4 debt and was not touched this round.

**Verdict class: compiles + same warning count + two independent reproducible builds with the same sha256 +
only-OLD 4 lines all attributable + QEMU end-to-end PASS (second run), never run on hardware.**

#### 5.30.29 Twenty-fourth one: `arkrtos_sync_release_task()` split into detach-waiters / hand-over-lock / drop-own-objects (2026-11-18)

`arkrtos_sync_release_task()` in `kernelsrc/src/arkrtos_sync.c` (141 lines) is the reaper for a task going
offline: clear its appq marker, detach it from the waiter tables of conditions, semaphores and mutexes, then
handle "the lock I am holding" -- hand it to the highest-priority waiter and wake it, release it when there is
none, or recompute the lock owner's effective priority when the dead task is not the owner; finally take the
objects it created with it. The three detach loops are **verbatim copies of one another**, with a lock
hand-over wedged in the middle, which makes "detach" and "hand over" easy to read as one thing:

| Function | What it owns | Lines |
|---|---|---|
| `sync_wipe_conds()` | clear this task out of every used condition's waiter table | 19 |
| `sync_wipe_sems()` | the same for semaphores | 19 |
| `sync_wipe_mtxs()` | detach first, then check ownership: as owner, `waiters_pop_highest` hands the lock over (with `HANDOFF` semantics and `nest` set to 1 in the recursive profile) or releases it (`nest` cleared); otherwise `mtx_recalc_priority` | 49 |
| `sync_drop_own_sems()` | every semaphore with `creator_id == task_id` is dropped whole (waiters cleared, `used`/`name`/`count`/`creator_id` zeroed) | 19 |
| `sync_drop_own_mtxs()` | the same for mutexes; the **priority-inheritance rollback is deliberately not run** (the owner is usually the very task being torn down, already off the ready ring, and touching the ring for it again corrupts the scheduler) | 29 |
| `arkrtos_sync_release_task()` itself | clear the appq marker -> take this task's slot -> three detach calls -> two drop calls | **26** (was 141) |

Three rules: (1) **the function still does not touch interrupts; the caller owns the critical section** (the
original header comment stays at the entry point); (2) the three detach loops still clear **every** matching
slot instead of returning after the first hit -- `waiters_add` guarantees one slot per task, but the
defensive form is kept unchanged, so the semantics are identical; (3) the hand-over and the release both
happen inside `sync_wipe_mtxs()`, with the `wake_reason` of `HANDOFF`, the recursive-profile `nest` and the
ordering of `ready_add` all preserved.

Normalised equivalence: **only-OLD is 0 lines** (not a single statement was dropped, renamed or re-indented),
only-NEW is 24 lines of five signatures, braces and the entry point's two comments plus five calls.

Size: this one is **byte-identical** -- text `367640 -> 367640` (+-0 B, all five helpers inlined back by
`-O2`), `data` 440 / `bss` 767508 / image total 31,462,512 B unchanged, and the `.bin` sha256 under
`SOURCE_DATE_EPOCH=1600000000` is still
`1b6982cceaf26da927284bfaf3ff7fdefabbe53ba06727d3d9774f871b21b7a3` (**the same hash as before the split**);
`arkrtos_sync.c` warnings 0 = 0 before the split.

Gates: `coverage-host` shows `arkrtos_sync` at **49.05% -> 50.07%** (more executed lines, denominator almost
unchanged; raised to the measured value with `--update` as usual, never lowered) with the other nine modules
at or above baseline; `sec-crc` 8 pins; `format_gate` 361 own files clean; `doc_audit.py funcs` functions
over 120 lines **10 -> 9** (the longest is now `arkrtos_crash_scan_apply()` at 141); `shell_check.py`
**PASS**; `ci_gate` **47 passed / 0 failed**.

**Verdict class: compiles + same warning count + reproducible build with the same sha256 as before the split
+ only-OLD empty + QEMU end-to-end PASS, never run on hardware.** The reaping path itself gained no runtime
reading: exercising it needs a real task exit plus real waiter queues (the `sync-host` suite only covers
lock / semaphore waits and does not drive task teardown), so conclusions such as "who the lock was handed
to" still need hardware or a dedicated host fixture and are not claimed here.

#### 5.30.30 Twenty-fifth one: `arkrtos_crash_scan_apply()` split into claim-slot / sweep-unclaimed / publish-and-hold (2026-11-18)

`arkrtos_crash_scan_apply()` in `kernelsrc/src/arkrtos_crash.c` (141 lines) is the one-shot reconciliation of
the cross-reset crash journal at boot: the partition table is re-sorted by pool address on every reset while
the journal still carries the previous indices, so the function first re-files every journal entry under the
record that really owns its address, then sweeps the entries no record claims any more, and finally publishes
the counts and holds the slots that are at or past the limit. Three sweeps of the whole table, separated by
comments, which makes "claim" and "sweep" easy to read as one pass:

| Function | What it owns | Lines |
|---|---|---|
| `arkrtos_crash_scan_rebind()` | Pass 1: for every non-empty slot whose index does not match the journal's base, find another journal entry carrying the same base, move it in whole and blank the source (so one address cannot be charged twice in the same pass); when nothing carries the address, drop the entry (replaced image / reused record must not hand its crashes to a newcomer) | 52 |
| `arkrtos_crash_scan_drop_unclaimed()` | Pass 2: drop every journal entry whose base no non-empty slot claims (uninstalled image, address left the table) -- otherwise a later install landing on the same address would inherit the old count | 33 |
| `arkrtos_crash_scan_publish()` | Pass 3: copy the counts into `slot_crash_cnt`; for a non-empty slot that already carries a disable reason or has reached the limit, fill in the reason and tick, clear autostart, hold it via `arkrtos_ptable_set_slot(..., INVALID, ...)` and emit one `ARKRTOS_LOGE` | 51 |
| `arkrtos_crash_scan_apply()` itself | take the table / journal / limit -> three calls -> commit when anything changed | **16** (was 141) |

Three rules: (1) the three passes share one "did anything change" accumulator, now an out-parameter
`uint32 *p_changed`, and the entry no longer decides on committing inside a pass; (2) the limit `limit` is only
used by Pass 3, so only `publish()` takes the extra parameter -- nothing is stuffed into a shared parameter
struct just to make the signatures uniform, that only pushes each pass further from its own meaning; (3) the
loop bounds `(i < p_pt->slot_max) && (i < (uint32)ARKRTOS_SLOT_ARRAY_MAX)`, the local flags `taken` /
`claimed` and the position of every `break` are unchanged.

Normalised equivalence: **only-OLD is 4 lines**, all the same edit -- four `changed = 1u;` become
`*p_changed = 1u;` (one in Pass 1's move, one in its drop, one in Pass 2, one in Pass 3); only-NEW is 26 lines
of three signatures (9 lines), three brace pairs, `uint32 i;` twice and `uint32 k;` once lifted to the helper
tops, the `uint32 limit,` parameter, and the entry point's three calls.

Size: text `367640 -> 367640` (**+-0 B**, all three helpers inlined back into `scan_apply` by `-O2`),
`data` 440 / `bss` 767508 / image total 31,462,512 B unchanged. **The sha256 did change though**:
`1b6982cc...` -> `3d6a3c84a305a68f76417977c192306fba750cebef6d399475e3d282564c476b`. That is not a semantic
change: turning one long body into three inlined helpers made `-O2` re-order `scan_apply`'s stack slots. Both
builds disassemble `arkrtos_crash_scan_apply` to **0x354 bytes / 213 instructions**; with register numbers and
immediates masked to placeholders the **opcode stream is identical line by line** (`identical opcode stream:
True`), and only 5 `st.d` spill offsets swap places (`0xc8/0xb0/0xa0/0xe0/0xd8`). Three independent builds
(`build/_crash_repro`, `build/_crash_repro2`, and a rebuilt `build/qemu_loongarch64`) all produce the same
`.bin` sha256 under `SOURCE_DATE_EPOCH=1600000000`. `arkrtos_crash.c` warnings **0 = 0 before the split**.

Gates: `coverage-host` all 10 modules at or above baseline (`arkrtos_crash` is not a covered module, baseline
untouched), `sec-crc` 8 pins, `format_gate` 361 own files clean, `doc_audit.py funcs` functions over 120 lines
**9 -> 8** (longest is now `arkrtos_mq_recv_internal()` 139), `example/qemu_loongarch64/shell_check.py`
**PASS**, `ci_gate` **47 passed / 0 failed**.

**Conclusion tier: compiles + same warning count + three builds agree on sha256 + all 4 only-OLD lines
accounted for + instruction stream proven equivalent + QEMU end-to-end PASS, not run on hardware.** This one
adds **no new runtime reading**: `scan_apply` only does real work when a journal survives a reset *and* the
table indices drift across it; on QEMU a normal boot leaves the journal empty and all three passes rotate
through nothing, so "how many entries were claimed / swept / held" is not claimed here -- producing it would
mean crashing an image on purpose and then changing the pool layout, which is a separate job.



#### 5.30.31 Twenty-sixth one: `arkrtos_mq_recv_internal()` split into take / no-wait / register / classify-after-block, plus host tests for the blocking receive path (2026-11-18)

`arkrtos_mq_recv_internal()` in `kernelsrc/src/arkrtos_mq.c` (139 lines) mirrors the send side split in the
previous commit: validate -> disable IRQ -> take when a message is there -> report empty when the caller will not
wait -> register a waiter -> user-mode poll check -> block -> classify the wake reason -> re-queue on the
remaining budget when another receiver took the message. Read as one block, "take" existed twice as two
byte-identical copies, and getting one of them wrong produces no diagnostic at all.

| function | what it owns | lines |
|---|---|---|
| `mq_recv_take()` | `get` -> wake one sender -> trace -> enable IRQ -> switch task -> return the word count. **The fast path and the "woken up with a message" tail share this one copy; that is deliberate de-duplication.** | 10 |
| `mq_recv_no_wait()` | empty queue and no wait: drop any stale registration of our own (a user-mode poll ends with `timeout 0`, and one stale entry keeps a slot of the receive waiter table forever) -> enable IRQ -> `EMPTY` | 9 |
| `mq_recv_waiter_push()` | register the receiver; `waiter_add` returning `-2` ("already registered") is not a failure, only a genuinely full table is `NOSPACE` | 10 |
| `mq_recv_after_block()` | classification after the first block: `reason < 0` -> drop registration + `CONTEXT`; `OBJ_DELETED` -> **keep** it (the object is gone and the table dies with it) + `DELETED`; `WAKE_TIMEOUT` -> drop + `TIMEOUT`; anything else returns 1 = "woken, judge the queue once more" | 28 |
| `arkrtos_mq_recv_internal()` itself | validate -> disable IRQ -> take / no-wait / fetch current task -> record start tick and deadline -> register -> `in_handler` check -> block -> classify -> `while (count <= 0)` re-queue -> take | **97** (was 139) |

Four rules: (1) there is exactly one take segment; (2) every helper enables IRQ itself and returns, the entry
point never patches it up -- but "register + `block_in_critical` must stay in one critical section" is not
broken, and `arkrtos_trace_wait_obj()` still sits in that same section; (3) the `OBJ_DELETED` arm deliberately
keeps the registration; (4) the `in_handler` check stays in the entry point because it answers "should this call
proceed at all", not "what happened after blocking", and moving it would hide where "registered but never slept"
lives.

Normalised equivalence: **only-OLD 13 lines**, every one attributable -- `int32 got = 0;` (1),
`got = arkrtos_mq_get(...)` (one of the two lines is the second take copy), `wake_one` / `mdk_trace` /
`ENABLE_IRQ` / `SWITCH_TASK` / `return got` (one each, second take copy), `int32 added = ...` and
`if((added < 0) && (added != -2))` (second registration copy), and `return CONTEXT` / `return DELETED` /
`return SYNC_ERR_TIMEOUT` rewritten as the `*p_ret` out-parameter. only-NEW is 31 lines of four signatures,
three brace groups, `return 0|1`, `*p_ret = ...`, `return mq_recv_take(...)` twice, `return mq_recv_no_wait(...)`,
`if(reason != 0) return reason;` and the entry-point calls.

Size: this one **really did save code**. text `367640 -> 367432` (**-208 B**), `data` 440 / `bss` 767508 and the
31,462,512 B image length unchanged; sha256 `3d6a3c84...` -> `9caa8220238bda251737efeae12c51e8e61a78f0d280a72a1e256adb50d1d9b3`.
Four independent builds (`build/_mqrecv_repro`, `build/_mqrecv_doc`, `build/_mqrecv_new2` and the rebuilt
`build/qemu_loongarch64`) all hash to that value under `SOURCE_DATE_EPOCH=1600000000`. To prove where the -208 B
came from, the pre-split source was rebuilt once from `git show HEAD:kernelsrc/src/arkrtos_mq.c`
(`build/_mqrecv_base`, restored immediately afterwards with the sha256 re-checked): text 367640 / sha256
`3d6a3c84...`, i.e. exactly the pre-split value. Full-build warnings **270 = 270 before the split** (168
`int-to-pointer` + 99 `pointer-to-int`, all in the pre-existing LA64 code of `arkrtos_shell_image.c` /
`arkrtos_shell_misc.c`, plus 3 pre-existing unused-variable/function ones); `arkrtos_mq.c` itself has **0**.

**`coverage-host` went red first and green only after real tests were added -- the baseline was not cut.**
First run after the split: FAIL `arkrtos_mq 62.80% < baseline 63.51%`. A manual gcov reproduction
(`build/_mqcov2/`, same scope as the note at the top of `tools/coverage_gate.py`: only the single `.c` linked
into the host test) gave 379 lines / 238 executed against 370 / 235 for the old file -- **+3 executed, +9 in the
denominator**, a pure scope effect. Reading the uncovered lines showed the real problem was not the percentage:
**the whole blocking receive path (from `arkrtos_mq.c:581`) had zero coverage on the host**, and
`mq_recv_waiter_push()` / `mq_recv_after_block()` never ran -- the programmable stubs added for the send side in
the previous commit had no receive-side counterpart.

So section 11 "blocking receive" was added to `kernelsrc/tests/test_mq_host.c`, reusing those stubs (plus
`mode 7`: post one message to `g_block_free_handle` during the block, then return `WAKE_HANDOFF`): empty queue
without waiting / `timeout > 0` with no current task / a task that cannot block (five attempts, same verdict,
proving the registration is dropped each time) / woken with no message -> re-queue once then time out / woken
with the message -> take it, blocking exactly once / deadline used up -> no second block / queue deleted while
waiting / user-mode poll -> `WOULDBLOCK`. Checks went **88 -> 108** (`MQ-HOST OK (108 checks)`), then `--update`
raised the `arkrtos_mq` baseline from 63.51% to the measured **74.67%** (the other nine modules unchanged, the
diff touches exactly one line).

Gates: `coverage-host` all 10 modules at or above baseline, `sec-crc` 8 pins, `format_gate` 361 own files clean,
`doc_audit.py funcs` **8 -> 7** functions over 120 lines (the longest is now `arkrtos_mini_swap_at()` at 139),
`example/qemu_loongarch64/shell_check.py` **PASS**, `ci_gate` **47 passed / 0 failed**.

**Tier: host tests really executed (108 checks, 8 of them on the blocking receive path) + compiles + same warning
count + four builds with one sha256 + the -208 B reconciled against a HEAD-source build + QEMU end-to-end PASS,
not run on hardware.** The runtime evidence for the receive path comes from the host (programmable stubs, return
codes and queue state); really sleeping, really being woken by an ISR and really advancing a deadline still need
an on-board test.

**One documentation defect left by the previous commit is fixed here as well**: the `## 6. LoongArch32 ...`
heading and `#### 5.30.30 ...` had ended up on the same line, with the 5.30.30 body wedged between the section
heading and its own section content -- in both the Chinese and the English file. Both are restored (heading
split back into two lines, 5.30.30/5.30.31 back at the tail of section 5, section 6 back to
heading -> 6.1).

#### 5.30.32 Split #27: `arkrtos_mini_swap_at()` split into six helpers around path check, entering the in-flight state, loading and arming, and three exits (2026-11-18)

`arkrtos_mini_swap_at()` in `kernelsrc/src/arkrtos_mini.c` (139 lines) is the shell around the MiniApp A/B seamless
upgrade: check the path, take the lock and run three mutual-exclusion tests plus the crash-disable test, snapshot the
old version's geometry and mark the swap in flight, drop the lock and load the new image, verify the layout, arm the
switch, and then land on one of three exits (success, load failed, failed after load). Each exit had to re-take the
lock and touch a different set of bookkeeping entries, and the two failure exits were reached through `goto load_fail`
and `goto refuse`, which forces a reader to jump around to work out who cleared what.

| Function | Responsibility | Lines |
|---|---|---|
| `arkrtos_mini_swap_check_path()` | `path==0` and length (`0` or `>= ARKRTOS_MINI_PATH_MAX`) both return `PARAM`; otherwise 0 | 20 |
| `arkrtos_mini_swap_begin()` | All pre-checks under the lock: crash disable (`hash` from `arkrtos_crash_hash_path()`) then the three mutual-exclusion tests (`g_mini_busy` / `g_mini_swap.active` / `arkrtos_task_swap_pending()`), target must exist, snapshot `task_id/ram_block/ram_size/code_block/max_block`, mark in flight, record `slot_i`, clear `img.pt_index`, copy the path | 60 |
| `arkrtos_mini_swap_stage()` | Load outside the lock (`max_block` from `begin`), set **`*p_loaded=1`**, three layout comparisons, then `arkrtos_task_swap_arm()` | 30 |
| `arkrtos_mini_swap_commit()` | Success: release the load gate (`g_mini_busy=0`) and log `armed` | 15 |
| `arkrtos_mini_swap_abort_load()` | The load itself failed: clear the books only (`active=0`, `busy=0`); no `drop`, no `free` — nothing was borrowed | 9 |
| `arkrtos_mini_swap_abort_loaded()` | Loaded but a later step failed: take the receipt from `arkrtos_mini_swap_drop()`, clear `busy`, then `arkrtos_ptable_mini_free()` outside the lock | 14 |
| `arkrtos_mini_swap_at()` itself | Check path, enter in-flight state, load and arm, then dispatch on `loaded` to one of the two failure exits or commit | **35** (was 139) |

Four rules: (1) the two failure exits are deliberately **not** merged. `load_fail` (the load itself failed and the
image left no receipt behind) and `refuse` (the load succeeded and the borrowed block pair must go back to the pool)
mean different things; merging them would replace an invariant by an implicit assumption about whether load already
set `img.pt_index`. Instead `arkrtos_mini_swap_stage()` reports where the failure happened through the `*p_loaded`
out-parameter. (2) Every non-zero return still releases the lock first and still leaves `g_mini_busy` /
`g_mini_swap.active` untouched — identical to before. (3) `max_block` is snapshotted together with the old geometry:
the load releases the lock (file I/O), so neither `g_mini_max_block` nor `slot->info` may be re-read afterwards.
(4) The path copy loop is kept verbatim, including the `(k+1) < MAX` bound and the trailing `'\0'`.

Normalized equivalence (strip comments, strip per-line whitespace, multiset difference): **only-OLD 20 lines**, all
attributable — 10 lines of local declarations and renames, `goto load_fail`, `goto refuse` twice, the two labels, the
three former `ret = ...` assignments, and the three `old_*` comparisons now reading `p_ver->*`. only-NEW 65 lines
(44 distinct) are six signatures, nine brace groups, `return 0` / `return ret`, `p_ver->*`, `*p_loaded = 0|1` and the
three calls plus dispatch in the entry.

Size: the default QEMU LA64 profile has `ARKRTOS_USE_MINIAPP=0` (and `TASK_SWAP=0`), so the whole `.c` compiles to an
empty object and **this commit leaves size and sha256 byte-identical in the default profile** — text **367432**,
data 440, bss 767508, image total 31,462,512 B, sha256
`9caa8220238bda251737efeae12c51e8e61a78f0d280a72a1e256adb50d1d9b3`.

**Compiled-in check (guarding against a false green)**: an empty object proves nothing, so `build/_miniswap_chk/`
holds a board header that includes the real board configuration and then forces `ARKRTOS_USE_MINIAPP 1` and
`ARKRTOS_USE_TASK_SWAP 1`, and `arkrtos_mini.c` is compiled with `-c` against it. **The first attempt was a false
green**: `-include arkrtos_board_config.h` picked up the real header under `-Iboard/qemu_loongarch64` that pins
`MINIAPP` to 0, so `-dM -E` printed `MINIAPP 0` and `nm` had no `arkrtos_mini_swap_at` at all. Putting
`-Ibuild/_miniswap_chk` **before every other `-I`** makes both macros 1 (verified with `-dM -E` plus a sentinel
macro). With the code really compiled in: `exit=0`, **5 warnings** of the same class and count as the baseline (all
pre-existing `-Wint-to-pointer-cast` warnings in `mini_load_stream` / `arkrtos_mini_run`), and `nm` shows
`T arkrtos_mini_swap_at` / `T arkrtos_mini_swap_take`. Object-size reconciliation with identical flags, base vs new:
text **16392 -> 16440 (+48 B)**, of which `arkrtos_mini_swap_at` itself is `0x6c0 -> 0x6e4` (**+36 B**), while
`arkrtos_mini_swap_take` (`0x310`) and the `g_mini_swap` bss (`0x6c`) are unchanged — i.e. the function got smaller
but the object got slightly bigger. That is the normal cost of splitting and **must not be presented as a code
reduction**.

Gates: `doc_audit.py funcs` **7 -> 6** (longest is now `arkrtos_flashapp_run` at 139), `format_gate` 361 own files,
`sec_crc_gate` 8 pins + 4 TUs in both profiles, `coverage_gate` ten modules not below baseline (mini is not a covered
module), `mq_host_gate` 108 checks, `example/qemu_loongarch64/shell_check.py` **PASS**, `ci_gate`
**47 passed / 0 failed**.

**Confidence tier: default profile byte-identical (three independent builds, same sha256) + compiled-in build passes + same warning
count + QEMU end-to-end PASS, not run on hardware.** This commit **adds no new runtime measurement**: a mini swap only
acts at the target task's next system call, and the QEMU profile does not compile this code at all, so getting a
reading would require a runnable MiniApp plus a real SVC landing — a separate piece of work.

#### 5.30.33 Split #28: `arkrtos_flashapp_run()` split into gate, entry check, window borrow, task start and publish (2026-11-18)

`arkrtos_flashapp_run()` in `kernelsrc/src/arkrtos_flashapp.c` (139 lines) is the shell that runs the application
living in flash: claim the single-instance gate, read length and entry from the metadata, re-check that the entry
lies inside the region and starts with the expected prologue halfword, borrow a window and compare all four window
constants, register the task and write both windows into the TCB, build the MPU view, mark the slot RUNNING, then
publish the three bookkeeping entries, log and activate. Six failure paths used to converge on a single
`goto release_slot`, although the object that must be released differs between "borrow failed" and "registration
failed".

| Function | Responsibility | Lines |
|---|---|---|
| `flashapp_run_claim()` | Single-instance gate: lock, reject when `g_flashapp_task` is non-zero, otherwise stamp `0xFFFFFFFF` | 15 |
| `flashapp_run_release()` | Failure exit: clear `g_flashapp_task` only (each failure point releases its own window) | 8 |
| `flashapp_run_check_entry()` | `entry = vec & ~1u`, inside the region and `+2` not past the end, then first halfword equals `ARKRTOS_FLASHAPP_PROLOGUE` | 18 |
| `flashapp_run_borrow()` | `arkrtos_ptable_mini_alloc(APPRUN_CODE_SIZE, FLASHAPP_RAM_SIZE)` under the scheduler lock, then compare the four window constants; both failures unlock/release themselves | 39 |
| `flashapp_run_start()` | Register the task (stack at the last 4 KB of the window), write both TCB windows plus `is_priv=0`, build the MPU view, mark the slot RUNNING; **frees the borrowed window itself when registration fails** | 37 |
| `flashapp_run_publish()` | Lock, write `g_flashapp_pt/entry/task` and `task_out`, log, `arkrtos_sched_activate_higher()` | 23 |
| `arkrtos_flashapp_run()` itself | Calls the five stages in order; every failure lands on `release_slot` | **48** (was 139) |

Four rules: (1) **ownership of the window transfers on success** — once `flashapp_run_borrow()` returns 0 the window
belongs to this path, so `flashapp_run_start()` must free it when registration fails (exactly as before), and the
entry's failure exit only clears the gate. That makes "who releases the window" single-valued instead of an
inference from whether `pt_index` is non-zero. (2) The borrow stage takes and drops the scheduler lock itself, on both
failure paths; the entry no longer touches it. (3) The gate's stamp (`0xFFFFFFFF`) and clear (`0`) still share
`g_flashapp_lock`, now split across claim/release so the pairing is visible instead of being 139 lines apart.
(4) `task_out` is still handed out before `arkrtos_sched_activate_higher()` (the new task may finish immediately), so
publishing keeps "write the books and hand out the id" in the same function as activation; the order is unchanged.

Normalized equivalence: **only-OLD 18 lines**, all attributable — the two `code_base` / `code_size` locals are gone
(the window geometry is only checked inside the borrow stage), `uint32 entry;` becomes `uint32 entry = 0u;`, two
`goto release_slot` in the borrow stage become `return`, `entry = vec & ~1u` moved into the check stage, the three
former `ret = ERR_*` assignments, the merged `c_base/c_size/r_base/r_size` declaration split into four lines, the
removed `ret = ERR_WINDOW` pair, the four `code_base = c_base` family assignments, `ret = LOADER_ERR_TASK`, and the
two casts dropped because the ids are now `uint32`. only-NEW 65 lines (41 distinct) are six signatures, nine brace
groups, `return 0|ret|ERR_*`, `*p_* = ...` and the four calls in the entry.

Size: the LA64 default Makefile does not compile this TU at all (that target has no flash controller), so the
**default image and its sha256 are byte-identical** — text 367432, data 440, bss 767508, total 31,462,512 B,
sha256 `9caa8220…` (one build measured).

**Compiled-in check (guarding against a false green)** with armclang against the H743 board:
`armclang --target=arm-arm-none-eabi -mcpu=cortex-m7 -O2 -c` with `kernelsrc/include`, `config/stm32h743` (the
FLASHAPP address macros are only defined in `config/stm32h743/arkrtos_partition.h`), `board/stm32h743`,
`kernelsrc/port/arm/cortex-m7` and CMSIS, forcing `ARKRTOS_USE_FLASHAPP=1` / `ARKRTOS_USE_APPRUN=1` /
`ARKRTOS_USE_VFS=1`, disabling `ARKRTOS_USE_IMAGE_SIGN=0` and adding `-DSTM32H743xx`. **Two traps here**: the shim
left in `build/_flashapp_chk` by the previous commit points at STM32F427 (`stm32f4xx.h` does not exist on this
machine, so that path never compiled), and the H743 CMSIS headers need an explicit `-DSTM32H743xx` or they abort with
"Please select first the target STM32H7xx device". Compiling base and new with identical flags gives **0 warnings vs
0 warnings**, and `fromelf -z` reports Code **3818 -> 3888 (+70 B)**, RO Data 447 unchanged, RW Data 12 / ZI Data
1064 unchanged; 3818 matches the reading left by the previous commit (the `flashapp_write` split) exactly, which
cross-validates the measurement. **The +70 B is the real cost of splitting, not a code reduction.**

Gates: `doc_audit.py funcs` **6 -> 5** (longest is now `arkrtos_sem_wait_internal` at 138), `format_gate` 361 own
files, `sec_crc_gate` 8 pins + 4 TUs in both profiles, `coverage_gate` ten modules not below baseline,
`mq_host_gate` 108 checks, `example/qemu_loongarch64/shell_check.py` **PASS**, `ci_gate`
**47 passed / 0 failed**.

**Confidence tier: default profile byte-identical + compiled-in H743 armclang build passes with zero warnings +
QEMU end-to-end PASS, not run on hardware.** This commit **adds no new runtime measurement**: running a flash
application needs a real artifact in flash plus a real scheduler switch, and the QEMU profile has neither a flash
controller nor this code compiled in.

#### 5.30.34 Split #29: `arkrtos_sem_wait_internal()` split into handle check, fast path, try-once, enqueue and wake classification (2026-11-18)

`arkrtos_sem_wait_internal()` in `kernelsrc/src/arkrtos_sync.c` (138 lines) is the whole of a semaphore P operation:
three handle checks, the count-positive fast path (token belongs to the queue head, and the caller may only take it
when it *is* the head), the `timeout==0` try-once path, registering a waiter, the user-mode waiter that registers and
returns `WOULDBLOCK`, the kernel-mode waiter that enqueues and sleeps inside one critical section, and finally the
classification of the wake reason (bad parameter / object deleted / timeout / spurious wake / genuine handoff).
Ten return paths each opened interrupts on their own.

| Function | Responsibility | Lines |
|---|---|---|
| `sem_wait_check()` | Type bits, index range and slot-in-use; hands out the index. All before interrupts are disabled, touches no queue | 12 |
| `sem_wait_take()` | Fast path: yield when the count is `<=0`; yield when somebody is queued and the head is not the caller; otherwise `count--`, drop own registration, `appq_set(0)`, bump `dbg_sem_takes`, enable interrupts, return 1 | 25 |
| `sem_wait_try_once()` | `timeout==0`: drop a leftover registration of our own (a poster would otherwise park the token on a count nobody takes), enable interrupts, report `ERR_TIMEOUT` | 10 |
| `sem_wait_enqueue()` | `arkrtos_waiters_add`; genuinely full (`<0 && != -2`) reports `ERR_NOSPACE` with **interrupts left disabled** (handed back to the caller); a fresh registration bumps two `dbg_sem_*` | 15 |
| `sem_wait_classify()` | Five-way classification after blocking: `reason<0` drops the registration and reports `PARAM`; `OBJ_DELETED` **leaves the queue alone** (the deleter already emptied it) and reports `DELETED`; `1` drops and reports `TIMEOUT`; a wake without `WAKE_HANDOFF` books a ghost (`arkrtos_diag_sync_ghost++` plus three `dbg_sem_ghost_*`), drops and reports `TIMEOUT`; anything else drops and reports `OK` | 54 |
| `arkrtos_sem_wait_internal()` itself | Handle, current task, disable interrupts, fast path, try-once, context, enqueue, user mode, trace + `block_in_critical`, classify | **56** (was 138) |

Four rules: (1) the fast path reports its two outcomes through the return value — `sem_wait_take()` returning 1 means
"token taken, interrupts enabled" and the entry returns 0 immediately; returning 0 means "not taking it this time,
interrupts still disabled" and the entry continues. The original nested
`if(count>0){ peek; if(top==0||top==p_tsk){ ...; return 0; } }` became an early-exit variant with the condition
negated; the priority rule itself is untouched. (2) **Every exit enables interrupts itself** and the entry never
compensates — the same rule as split #15 (`arkrtos_mtx_lock_internal`), one failure one enable, nothing doubled or
missed. (3) The three "drop my own registration" sites are not merged (`try_once`, and the `1` and spurious-wake arms
of `classify`): they are three different reasons why a waiter does not count, and merging them would hide the
"object deleted means do not touch the queue" premise inside shared code. (4) Registering the waiter and calling
`block_in_critical` still happen inside the same critical section in the entry (no interrupt enable in between),
which is what keeps a wake from being delivered to a task that has not slept yet.

Normalized equivalence: **only-OLD 3 lines**, all attributable — `if(arkrtos_sems[idx].count > 0)` (now `<= 0` with
an early return), `arkrtos_task_t *p_top = arkrtos_waiters_peek(...)` (declaration and initialisation split, since the
early-exit arm does not need `p_top`), and `if((p_top == 0) || (p_top == p_tsk))` (now `(p_top != 0) && (p_top !=
p_tsk)` yields). Everything else — four long comments, ten error codes, four ghost bookkeeping lines — landed in the
new positions verbatim. only-NEW 38 lines (23 distinct) are five signatures, six brace groups, `return 0|1|ret` and
the six calls in the entry.

Size: the LA64 default profile **does compile this TU** (both the QEMU shell and the utest suite go through
semaphores), so this commit is **not** byte-identical: text **367432 -> 367512 (+80 B)**, `data` 440 / `bss` 767508 /
total 31,462,512 B unchanged, and under `SOURCE_DATE_EPOCH=1600000000` the sha256 moves from `9caa8220…` to
**`204d38d1…`** (one build, `build/_semwait_repro`). `arkrtos_sync.c` itself emits **0 warnings**; the whole build
stays at **270 = 270** `warning:` lines. **The +80 B is the real cost of splitting, not a code reduction.**

Gates: `doc_audit.py funcs` **5 -> 4** (longest is now `arkrtos_loader_scan_pool` at 134), `format_gate` 361 own
files, `sec_crc_gate` 8 pins + 4 TUs in both profiles, `coverage_gate` ten modules not below baseline
(`arkrtos_sync` **50.07% -> 50.39%**, raised not lowered; the baseline file was not edited this round),
`mq_host_gate` 108 checks, `example/qemu_loongarch64/shell_check.py` **PASS**, `ci_gate`
**47 passed / 0 failed**.

**Confidence tier: compiles, warnings unchanged, reproducible build, QEMU end-to-end PASS, not run on hardware.**
On that last point: the QEMU `utest` cases `sem_token_flow` / `sem_reject_bad_handle` really do exercise the fast
path, the try-once path and the bad-handle rejection, and `sem_pi_*` calls `sem_wait_internal(..., 500)`, i.e. the
timeout form — but that case normally takes the token immediately, so the "could not enqueue", "really timed out" and
"spurious wake" arms of `sem_wait_enqueue()` / `sem_wait_classify()` have **no runtime evidence** this round, only
compile-time correctness.

#### 5.30.35 Split #30: `arkrtos_loader_scan_pool()` split into scan prologue, raw-image skip, RAM rebind and header acceptance, plus a host end-to-end test for the pool scan (2026-11-18)

`arkrtos_loader_scan_pool()` in `kernelsrc/src/arkrtos_loader.c` (134 lines) is the only entry point that
rebuilds the slot table at boot: `scan_done` gate -> clear the slot table -> walk the pool's usable range in
allocation units -> skip whole regions already claimed by a raw (headerless) image -> hand every real image
header to `arkrtos_loader_accept()`, register the slot, store autostart, and rebind the RAM block from the
header -> after the walk, if raw images are allowed at runtime, let the dev slots claim their own ranges.
It used to be the longest function in this file, and it carried the hard constraint "a fixed RAM block that
cannot be reserved again is an error, never silently relocated".

| Function | Responsibility | Lines |
|---|---|---|
| `loader_scan_begin()` | The `scan_done` gate: already scanned returns 0; otherwise set it, `ptable_clear_slots()`, hand out `ptable_get()`, zero both counters, return 1. It clears slots only, **never re-seeds the whole partition table** | 15 |
| `loader_scan_skip_raw()` | Is this address inside a region already registered to a raw image: if so raise `addr` to the region end (taking `r_base` first when `r_base > addr`), hand out the next address, return 1; otherwise 0 | 17 |
| `loader_scan_rebind_ram()` | Rebuild the RAM binding from the header. With `runtime_ram_base != 0`: round `ram_size` up to the next power of two -> only `ram_bind` when `ptable_ram_reserve` succeeds, otherwise log `"fixed RAM 0x%08X is not available any more - reinstall the image"` (**never relocate**); otherwise `ptable_ram_alloc` + `ram_bind` | 36 |
| `loader_scan_accept()` | Bad `magic` returns 0; otherwise `arkrtos_loader_accept()` -> `ptable_alloc` -> `set_slot(LOADED)` -> write `pt->slot_autostart[slot]` -> `rebind_ram` -> count app/driver by type; then `*p_step = (total != 0u) ? total : ARKRTOS_POOL_ALLOC_UNIT;` and return 1 | 38 |
| `arkrtos_loader_scan_pool()` itself | Prologue -> `while(addr < BASE+USABLE)`: skip raw / accept header / step -> `claim_dev_slots()` when allowed | **38** (was 134) |

Four rules of the split: (1) both "skip" and "accept" express their outcome through return values, so the
entry only has to step -- `skip_raw` returning 1 means "this address is done, `next` is computed", `accept`
returning 0 means "not a header, step one allocation unit"; the two `continue`s and the ternary step that
used to live in the loop body now live in helpers. (2) The power-of-two rounding loop inside `rebind_ram`
moved verbatim together with its three comment blocks -- it encodes "a fixed RAM block must come back as the
same block it was at install time", which is semantics, not an optimisation. (3) The `magic` check in
`accept` stays first and **does not advance any counter**, equivalent to the original
`if(p_hdr->magic == ARKRTOS_APP_MAGIC) { ... }`; only the shape changed from wrapping to early-return. (4) The
final raw-image claim stays in the entry, because it is not about one address but a second pass over the
whole pool.

Normalised-equivalence diff: **only-OLD 10 lines / 9 distinct texts**, each attributable --
`addr += (total != 0u) ? total : ARKRTOS_POOL_ALLOC_UNIT;` plus `addr += ARKRTOS_POOL_ALLOC_UNIT;` and
`addr += total;` (three step forms now in helpers or folded into `*p_step`), `addr = IMAGE_POOL_BASE;` (moved
to the declaration), two `continue;` (now `next` / return-value control), `if(ptable_find_addr(...) >= 0)` and
`if(p_hdr->magic == ARKRTOS_APP_MAGIC)` (now the helpers' early exits), `pt = ptable_get();` (moved into
`loader_scan_begin`), and `uint32 addr;` (initialised at the declaration). Everything else -- including the
two-line concatenated `ARKRTOS_LOGE` string, the power loop and the three counters -- sits in its new place
unchanged. only-NEW is 35 lines (23 distinct texts): four signatures, six brace groups, four relocated
comment blocks and four call sites in the entry.

Size: in the default LA64 profile this change leaves text **exactly where it was** -- `367512 -> 367512`
(+-0 B) -- with `data` 440 / `bss` 767508 / total image 31,462,512 B all unchanged; but sha256 moved from
`204d38d1...` to **`dc72606e826c338e3f21506c6021cd36ca2f263ed207e6e91b5130c4b856f3ce`**.
**Same total length is not the same bytes**: the split changes instruction layout, and this record says so
plainly. Warnings in `arkrtos_loader.c` are **21 = 21**, the whole profile stays at **270 = 270**.

Gates: `doc_audit.py funcs` **4 -> 3** (both loader splits are gone; the longest is now
`arkrtos_loader_crc_recheck` at 133), `format_gate` 361 own files, `sec_crc_gate` 8 pin + 4 TU in two modes,
`mq_host_gate` 108 checks, `example/qemu_loongarch64/shell_check.py` **PASS**, `ci_gate` **47 passed / 0 failed**.

Coverage went **red first** this round: `coverage_gate` reported `arkrtos_loader 45.15% < baseline 45.77%`.
Diagnosis (compiling both revisions through `cg.find_cc` + `cg.measure`) showed the **executed line count was
498 -> 498, unchanged, while the denominator grew 1088 -> 1103 by 15 lines** -- exactly the four helper
signatures and their parameter checks. This is the same shape as split #22 (`arkrtos_mq_send_internal`), and
the handling is the same: **do not lower the baseline**, add real tests instead. `kernelsrc/tests/test_loader_host.c`
gained `test_scan_pool_e2e()`: it maps the image pool at the real `IMAGE_POOL_BASE` (`map_pool_at`, Windows
`VirtualAlloc` / POSIX `mmap MAP_FIXED`, **with `IMAGE_POOL_SIZE`, not `USABLE_SIZE`**), places four spots in
the pool -- a raw-image region (must not be registered), an app with fixed RAM, an app that goes through
allocation, and a driver whose fixed RAM is already taken by someone else -- and then really calls
`arkrtos_loader_scan()` and `arkrtos_loader_scan_driver()`. To observe internal actions the test stubs gained
four **default-off** programmable switches (`g_scan_on` / `g_raw_base,size` / `g_ram_alloc_ok` /
`g_ram_reserve_ok` / `g_ram_reserve_fail_base`); with them off the pre-existing 88 assertions are unchanged,
verified by running `git show HEAD:kernelsrc/tests/test_loader_host.c` against the new loader for
**88 passed / 0 failed**. After the addition `loader-host` goes **88 -> 107 passed, 0 failed, 0 SKIP**, and
`arkrtos_loader` coverage goes **45.77% -> 52.31%** (denominator 1103); `--update` raises the baseline to the
measured 52.31 (raise only; the same `--update` also records the previous round's `arkrtos_sync` 50.07 -> 50.39),
and all ten modules report `COVERAGE-GATE OK`.

**Evidence tier: host tests actually executed + compiles + warnings unchanged + reproducible build + QEMU
end-to-end PASS, not run on hardware.** The basis has to be stated: the **runtime evidence for
`arkrtos_loader_scan_pool()` comes from the host, not QEMU and not a board** -- the host pool is fake Flash in
memory mapped to the real absolute address, header structs are `memcpy`-ed in without CRC (`accept` does not
compare CRC), so "QEMU scans the pool at boot" produced **no new reading** this round; when the mapping fails
the test SKIPs instead of pretending to have run. Two real defects were fixed while adding the test, both in
the test harness rather than the code under test: the stub's `ptable_alloc` used to book a slot
unconditionally, leaving a stale entry from the previous install test that made `loader_fixed_slot_detach`
free one extra block (`g_free_n` 1 -> 2); and a second `VirtualAlloc` of the same address in one process
always fails, which made `test_move_slot_e2e` report SKIP. The first is fixed by booking (and returning an
increasing slot index) only when `g_scan_on` is set; the second by short-circuiting `map_pool_at()` when the
pool is already mapped.

#### 5.30.36 Split #31: `arkrtos_loader_crc_recheck()` split into head validation, per-entry back-calculation and the loop-and-compare tail (2026-11-18)

`arkrtos_loader_crc_recheck()` (133 lines, `kernelsrc/src/arkrtos_loader.c`) is the core of SEC-G17: it
turns an image in **as-written form** (absolute addresses in the payload already carry the install-time
delta) back into **nominal form** entry by entry, recomputes CRC over header + relocation table + payload,
and compares it with `hdr.crc32`. It used to hold parameter checks, header validation, both delta formulas,
the entry loop, the tail and the comparison all in one body -- the second-longest function in the file.

| Unit | Responsibility | Lines |
|---|---|---|
| `loader_crc_ctx_t` | Intermediate state: `hdr` / `p_rel` / `total` / `delta_rom` / `delta_ram` / `crc` / `pos`. Used only by the two statics below and the entry, **not exported, not persisted** | 11 (typedef) |
| `loader_crc_begin()` | First half: null-check `p_img` -> byte-copy the header (never dereference an unaligned pointer) -> `check_header` (pool flavour) -> `total` vs `cap` -> `runtime_ram_base == 0` means "cannot compute" -> both delta formulas -> header CRC -> fold the relocation table in. Returns 0 or an error code the caller can propagate as-is | 60 |
| `loader_crc_entry()` | One table entry: copy the 4-byte entry -> derive `kind`/`off`/`need` -> **`off < pos` returns `RELOC`** (going backwards would count a span twice) -> fold the gap when `off > pos` -> pick `delta_ram`/`delta_rom` by kind -> copy into an aligned buffer and subtract (`MOVW` goes through `arkrtos_loader_reloc_movw(word, 0u - delta)`) -> fold into CRC and advance `pos` | 54 |
| `arkrtos_loader_crc_recheck()` itself | Null-check `p_got` -> zero it -> `begin` -> per-entry `entry` -> tail `pos < total` -> `*p_got = crc` -> compare with `hdr.crc32` | **36** (was 133) |

Four rules: (1) **validation exists once**: header check, `cap` check, `runtime_ram_base` check and both
delta formulas all live in `begin`, and the entry repeats none of them -- the whole point of this function
is "rather report cannot-compute than derive a wrong delta and report a mismatch", and having that in two
places would be two rules. (2) The `p_got` null-check and zeroing stay in the entry (they are the calling
contract, not validation); the `p_img` null-check sits in `begin` (it is validation). (3) Each entry's
`need`/`delta` selection, aligned buffer and "subtract delta = add `0 - delta`" moved verbatim. (4)
`off < pos` still returns **immediately** instead of recording and continuing -- it is the only guard
against a backwards entry.

Normalised-equivalence diff: **only-OLD 29 lines / 29 distinct texts**, all falling under three mechanical
mappings: (a) variables became ctx members -- `hdr` -> `c->hdr`, `p_rel` -> `c->p_rel`, and
`total`/`delta_rom`/`delta_ram`/`crc`/`pos` -> `c->...` (17 lines, e.g.
`crc = arkrtos_crc32(p_img + pos, off - pos, crc);` -> `c->crc = arkrtos_crc32(p_img + c->pos, off - c->pos, c->crc);`);
(b) declarations moved -- `uint32 rt_len;` moved from the top into the `if` block (1 line) and
`if(rt_len != 0u)` became `if(c->hdr.reloc_count != 0u)` (1 line); (c) shape changes -- the
`if(p_got != 0) { *p_got = 0u; }` and `if((p_img == 0) || (p_got == 0))` pair became "entry checks
`p_got`, `begin` checks `p_img`" (2 lines), `*p_got = crc` -> `*p_got = c.crc` (1 line), the final ternary
now reads `c.crc` (1 line) and the `for` condition reads `c.hdr.reloc_count` (1 line). Everything else --
six long comments, both the `MOVW` and the `uint32` branch, three `arkrtos_crc32` calls -- is textually and
semantically unchanged. only-NEW is 53 lines (43 distinct texts): the typedef, two signatures, six brace
groups, `return 0|ret|ERR_*` and three call sites in the entry.

Size: **default profile text stays at 367512 (+-0 B)**, with `data` 440 / `bss` 767508 / total image
31,462,512 B all unchanged, but sha256 moves from `dc72606e...` to
**`d8a3afb0d1cdf75775bae29ca9890029843491e86921973406cf6e0df8f4eca0`**. This time the **cause was
established rather than assumed**: in one build directory with the same `SOURCE_DATE_EPOCH=1600000000`,
baseline and new revision were each built once and `cmp -l` shows only **21 differing bytes at 7
locations**, every one an immediate -- `addi.w $r6,$r0,1528` -> `1566`, `1458` -> `1496`,
`ori $r6,$r0,0x973` -> `0x999`, `1121` -> `1159`, ... **all exactly +38**, and the replacement block is
exactly 38 lines longer than the original function. Those seven sites are `__LINE__` constants inside log
and assert calls, **not behaviour**: instruction count, section layout and total length are untouched. So
"byte-identical" holds for the **code** and does not hold for the **line-number constants** -- both halves
have to be stated.

**Switched-on build (false-green guard)**: the whole implementation sits inside
`#if (ARKRTOS_USE_IMAGE_CRC_RECHECK == 1)` and the default profile never compiles it, so it needs its own
build. armclang on the F427 target with `-O2 -c` and `-DARKRTOS_USE_IMAGE_CRC_RECHECK=1`, same include
paths and defines for baseline and new revision: **0 warnings = 0 warnings**, and `fromelf -z` gives Code
**15852 -> 16196 (+344 B)** with RO Data 721 / RW Data 4 / ZI Data 521 unchanged. **+344 B is the real
cost of the split** (one extra call layer plus a 28-byte stack context that `-O2` did not inline back), not
a de-duplication win. `tools/sec_crc_gate.py` (8 pins each with a mutation self-check plus two-TU syntax
compiles in both modes) still reports `SEC-CRC-GATE OK (8 pin + 4 TU ...)`.

Gates: `doc_audit.py funcs` **3 -> 2** (the longest is now `arkrtos_loader_check_header` at 125),
`format_gate` 361 own files, `coverage_gate` ten modules OK (`arkrtos_loader` **52.31% -> 52.78%**,
baseline raised to 52.78 by `--update`, raise only), `mq_host_gate` 108 checks,
`example/qemu_loongarch64/shell_check.py` **PASS**, `ci_gate` **47 passed / 0 failed**.

**Evidence tier: host tests actually executed + default-profile size unchanged (except line-number
constants) + switched-on armclang F427 build clean + QEMU end-to-end PASS, not run on hardware.** The
runtime evidence for `arkrtos_loader_crc_recheck()` comes from the host: `test_crc_recheck()` in
`test_loader_host.c` builds an image whose landing address is not its nominal base and covers (1) the
positive case (back-calculation reproduces the packer's `crc32`), (2) one flipped payload byte reporting
`ERR_CRC`, (3) null `p_img` / null `p_got` each reporting `ERR_PARAM`, (4) `cap` four bytes short reporting
`ERR_SIZE` rather than "mismatch", (5) `runtime_ram_base == 0` reporting `ERR_PARAM` ("cannot compute" is
not "correct"), and (6) a backwards entry reporting `ERR_RELOC`; `loader-host` is **107 passed / 0 failed /
0 SKIP**. **Not covered**: running this check against a real pool image at QEMU boot (the switch is `n` in
the default profile) and real Flash bit-flips -- those remain the manual `utest run
loader_crc_recheck_pool_e2e` path with the switch on, outside this change's evidence.

#### 5.30.37 Split #32: `arkrtos_loader_check_header()` split into identity, layout and relocation-table checks (2026-11-18)

`arkrtos_loader_check_header()` (125 lines, `kernelsrc/src/arkrtos_loader.c`) is the hottest gate on the
load path: nine call sites across six kinds of paths (install, scan, move, streaming install, CRC recheck,
mini-app load) all pass through it. It
used to hold three unrelated groups of judgements in one body -- "is this header ours" (magic / compat id /
type bit), "how big is the image this header describes, where is the entry, where is the table", and "is
every relocation table entry itself legal". The three groups share no mutable state, only `p_hdr` (and
`p_rel`), so this change is a **pure move**: every original statement lives verbatim in its new position,
indentation included.

| Unit | Responsibility | Lines |
|---|---|---|
| `loader_hdr_check_id()` | Identity: `magic` -> `ERR_MAGIC`; `hw_compat_id` -> `ERR_COMPAT`; `(type >= 32u) || ((types_mask >> type) & 1u) == 0u` -> `ERR_PARAM`. **An out-of-range `type` has to be rejected first**, because `1u << 33` is undefined behaviour and must never be used as a mask test | 19 |
| `loader_hdr_check_layout()` | Shape: `image_size == 0` / `image_size > 0xFFFFFFFF - ARKRTOS_APP_HEADER_SIZE` (wrap) -> `ERR_SIZE`; `entry_offset >= image_size` -> `ERR_ENTRY`; `reloc_offset` / `reloc_count` limit / `reloc_kind` / `payload_offset` -> `ERR_RELOC` | 45 |
| `loader_hdr_check_reloc()` | Table body: per entry derive `kind`/`off`/`need`, pick the granularity by kind (`MOVW` halfword-aligned and 8 bytes wide, data entries word-aligned), require `[payload_offset, TOTAL_LEN - need]`, require ascending (`off < prev` -> `RELOC`) | 50 |
| `arkrtos_loader_check_header()` itself | `check_id` -> `check_layout` -> `if(p_rel != 0) check_reloc` -> **both `ram_size` checks -> `return 0`** | **36** (was 125) |

Three rules: (1) **order is priority**: the three groups run "is it ours -> is what it describes valid ->
is the table body valid" and any failure propagates immediately; a header with a wrong magic reports
`ERR_MAGIC` and never `ERR_SIZE` even when `image_size` is also 0. (2) The `ram_size` checks are
**deliberately kept last** (where they already were): first validate what the header describes, then
whether this device can hold it, so a table-body error outranks a RAM-size error; that priority is
untouched and the comment says why. (3) The `p_rel` null test stays in the entry -- it decides *whether*
to check the table, it is not validation itself (a streaming install only holds the first 256 bytes of
header, so `p_rel == 0` is a legal state and the caller must call again with an address once the table
has landed).

Normalised-equivalence diff: **only-OLD 0 lines / 0 distinct texts** -- after stripping comments and
whitespace, every line of the original appears verbatim at its new location; no statement lost, renamed or
merged. only-NEW is **28 lines / 12 distinct texts**, all of it new scaffolding: three
`static int32 ...(...)` signatures, three brace groups (6 `{` and 6 `}`), three `return 0;`, `int32 ret;`,
three `ret = loader_hdr_check_...(...);` and three `if(ret != 0) { return ret; }` (the third inside the
`if` block). This is the **second split with an empty only-OLD** (the first was `audit_partition`) and it
matches the choice of a pure move: the three helpers share no parameters, so there is no reason to rename
variables or hoist state.

Size: **default profile text stays at 367512 (+-0 B)**, with `data` 440 / `bss` 767508 / total image
31,462,512 B unchanged, but sha256 moves from `d8a3afb0...` to
**`9e59d69377d3e52d0c7ac478a1a19ddeab0bd4a7bea31ad07494e5e5a5804683`**. In one build directory with the
same `SOURCE_DATE_EPOCH=1600000000`, baseline and new revision were each built once and `cmp -l` reports
**292 differing bytes at 74 locations**, attributable to exactly three things: (1) `__LINE__` constants --
every line-number immediate in log calls is **+40** (`addi.w $r6,$r0,1566` -> `1606`, `1159` -> `1199`,
`1107` -> `1147`, `1778` -> `1818`, ...) because the inserted block pushes everything after the insertion
point down by 40 lines (3633 -> 3673 lines); (2) `arkrtos_loader_check_header` itself shrinks by
**8 bytes** (`nm -S` 0x150 -> 0x148) because `-O2` inlined all three helpers back (`nm` shows no
`loader_hdr_check_*` symbol at all) and only the branch encoding changed; (3) one shared error-return
basic block inside `arkrtos_loader_load_dev_hdr` moved (`0x84ac` -> `0x8400`) with its branch
displacements recomputed -- that function's size (0x8D8) and address are unchanged. **Instruction count
and section layout are untouched and the `text` reading does not move by a single byte; but
"byte-identical" does not hold for this change** and must not be claimed.

**Switched-on build (false-green guard)**: `check_header` sits under no `#if` (all six paths need it) and
the default profile really compiles it -- the LA64 reading above is its evidence. As a second target,
armclang on F427 with `-O2 -c`, same include paths and defines, baseline and new revision: **0 warnings
= 0 warnings**, `fromelf -z` gives Code **14620 -> 14616 (-4 B)** with RO Data 713 / RW Data 4 / ZI Data
521 unchanged (this path inlines the helpers too; the 4 bytes are a branch-encoding difference).
`tools/sec_crc_gate.py` still reports `SEC-CRC-GATE OK (8 pin + 4 TU ...)`.

Gates: `doc_audit.py funcs` **2 -> 1** (the only function above 120 lines left is
`arkrtos_sbuf_send_internal` at 124, `kernelsrc/src/arkrtos_sbuf.c:428`), `format_gate` 361 own files,
`coverage_gate` ten modules OK (`arkrtos_loader` **52.78% -> 53.41%**, baseline raised to 53.41 by
`--update`, raise only), `sec_crc_gate` 8 pins + 4 TUs, `mq_host_gate` 108 checks,
`example/qemu_loongarch64/shell_check.py` **PASS**, `ci_gate` **47 passed / 0 failed**.

**Evidence tier: host tests actually executed + default-profile size unchanged (except line-number
constants and one basic-block move) + armclang F427 build clean + QEMU end-to-end PASS, not run on
hardware.** The runtime evidence for `check_header` comes from the host: the many "this header must be
refused" cases in `test_loader_host.c` assert by error code (`ERR_MAGIC` / `ERR_COMPAT` / `ERR_PARAM`
(type bit out of range and type not accepted) / `ERR_SIZE` (`image_size` zero, wrapping, `ram_size` over
the limit) / `ERR_ENTRY` / `ERR_RELOC` (four header fields plus table-body out-of-range, granularity and
descending order)), and `loader-host` is **107 passed / 0 failed / 0 SKIP**; the QEMU default profile's
`exec` / `ld` run through the same function. **Not covered**: there is no per-call-site probe counting which of
the nine callers produced a given refusal (the existing cases check the returned code, not the caller).

#### 5.30.38 Split #33: de-duplicating the "write whatever fits" block in `arkrtos_sbuf_send_internal()` (2026-11-18)

`arkrtos_sbuf_send_internal()` (124 lines, `kernelsrc/src/arkrtos_sbuf.c`) was the last entry on the long
function list: parameter checks, fast-path delivery, no-wait, waiter registration, blocking and wake-up
classification all in one body. Split apart, it has exactly one real duplication -- the "write whatever
fits" block appears **twice, verbatim**:

once as the fast path before blocking (`if(room > 0u) { ... }`), once as the retry after a `WAKE_HANDOFF`
wake-up (`if(arkrtos_sbuf_room(p_sb) > 0u) { ... }`). The two copies differ in nesting depth (8 vs 12
spaces), so they are invisible to the eye; fixing one and not the other gives no warning -- the same shape
of problem `arkrtos_mbuf_recv_internal` (split #18) already had.

| Unit | Responsibility | Lines |
|---|---|---|
| `sbuf_send_fit()` | Compute `room` -> `return 0` when 0 -> `n = min(len, room)` -> `put_bytes` -> `wake_one` -> one `mdk_trace_arkrtos_obj_signal` -> `return n`. **Writes only, never sleeps**: enabling interrupts and switching tasks stay with the caller, because only the caller knows whether a successful write ends the call | 18 |
| `arkrtos_sbuf_send_internal()` itself | Three parameter checks (`buf`/`len`, handle, `len` not larger than the whole buffer) -> disable IRQ -> one `fit`, on success enable IRQ, switch task and return -> `timeout_ms == 0` returns without waiting (dropping its own stale registration) -> get current task -> compute `deadline` -> `for(;;)`: register when there is no room, user mode only registers, zero remaining time removes the registration and reports timeout, `block_in_critical`, without the `HANDOFF` bit classify by `reason` into "timeout" and "object deleted / could not block", with it `fit` once | **110** (was 124) |

Three rules: (1) **de-duplication, not rewriting**: every statement in `fit` is the original text of the
fast-path block; the only change is that the `room > 0u` early return became `return 0`, and the retry path
now tests `n > 0` instead of `if(room > 0u)` -- the same fact. (2) `fit` **never touches interrupts**: both
original call sites sat inside one critical section and did `ENABLE_IRQ + SWITCH_TASK` immediately after
writing; moving the IRQ handling into the helper would also have to encode "who switches the task", which
hides the ordering instead of stating it. (3) Nothing outside the two copies moved: the parameter checks,
the `NOSPC` comment, the `-2` exception for a full waiter table, the `WOULDBLOCK` user-mode branch, the
`HANDOFF` classification and the closing comment "woken but the space was taken again: sleep for the
remaining timeout, never report a fake success" are all kept verbatim.

Normalised-equivalence diff: **only-OLD 10 lines / 9 distinct texts** -- exactly the second copy
(`uint32 room = ...`, `uint32 n = ((uint32)len < room) ? ...`, `put_bytes`, `wake_one`, the two
`obj_signal` lines, `return (int32)n;`) plus the two room guards (`if(room > 0u)` and
`if(arkrtos_sbuf_room(p_sb) > 0u)`); only-NEW **15 lines / 12 distinct texts** (two
`n = sbuf_send_fit(...)`, two `if(n > 0)`, two `return n;`, `return 0;`, one `{` and one `}`, the helper's
two signature lines, `uint32 n;`, `if(room == 0u)`, `n = ((uint32)len < room) ? ...`, and `int32 n;` in the
entry). Every line is attributable; nothing else was touched.

Size: **the default profile is byte-identical** -- text **367512 (+-0 B)**, `data` 440 / `bss` 767508 /
total 31,462,512 B unchanged, sha256 **still `9e59d693...` with `cmp -l` reporting 0 differing bytes**,
and the file growing from 1134 to 1147 lines (+13) moved no `__LINE__` constant either (there are no
line-numbered log calls after this function in `arkrtos_sbuf.c`). Same cause as split #18: **GCC on LA64
already merged the two identical blocks**, so the de-duplication buys readability, not size.

**The same code is not like that on ARM**: armclang F427 with `-O2 -c`, one TU (with
`-DARKRTOS_USE_SBUF=1` -- without it the default profile compiles the TU to nothing, `fromelf -z` reports
all zeros, which is itself evidence that `-c` produced zero bytes of code) for baseline and new revision:
**0 warnings = 0 warnings**, Code **9150 -> 9214 (+64 B)**, RO Data 176 -> 184 (+8), ZI 1264 unchanged.
**+64 B is the real cost of this split on ARM** (one extra call layer; armclang neither inlined the helper
nor expanded the two identical copies), which does not contradict the +-0 B on LA64: the two compilers
treat duplicated code differently, and both readings have to be reported -- picking the flattering one is
not allowed.

Gates: `doc_audit.py funcs` **1 -> 0** -- the long-function list is **empty for the first time** (lower-bound
measure: only functions whose name and parenthesis share a line are counted); `format_gate` 361 own files,
`sec_crc_gate` 8 pins + 4 TUs, `coverage_gate` ten modules OK (`arkrtos_sbuf` **46.69% -> 47.57%**,
`--update` raised it to 47.57, raise only -- it rose for the same reason as split #18: the duplicate copy
was unreachable on the host, so removing it removed a permanently-unexecuted block from the denominator),
`mq_host_gate` 108 checks, `example/qemu_loongarch64/shell_check.py` **PASS**, `ci_gate` **47 passed /
0 failed**.

**Evidence tier: host tests actually executed (`SBUF-HOST OK`, measured coverage rose) + default profile
byte-identical (`cmp -l` 0 bytes) + armclang F427 with the switch on compiles clean (+64 B code, +8 B RO)
+ QEMU end-to-end PASS, not run on hardware.** The runtime evidence for `send_internal` comes from the
host: `test_sbuf_host.c` covers ring-buffer and message-framing send/receive, but **the blocking-send path
has no programmable-stub cases on the host** (the "six blocking paths" test that `test_mq_host.c` has does
not exist for `sbuf` yet) -- that is a **known gap**, recorded rather than papered over; the `utest` suite
that `shell_check.py` drives has no blocking-send case for `sbuf` either.

### 5.31 LSX vector register context (U-19, 2026-11-21; board default on for `qemu_loongarch64` since T105)

`ARKRTOS_USE_LSX` saves the 32 128-bit LSX vector registers `$vr0..$vr31` per task: the trap frame
grows from 528 to **1040** bytes (`528 + 16*i` -> `$vr{i}`, 16-byte aligned), `start.S` sets
`EUEN.SXE` (bit 1) and deliberately leaves `EUEN.ASXE` (bit 2) clear, so LASX raises an explicit
`Ecode=13 INE` instead of silently corrupting another task. `arkrtos_config.h` keeps a bare default
of 0 with the `ARKRTOS_USE_FPU=1` `#error` guard.

Since T105 (2026-12-22) the `qemu_loongarch64` board enables it by default: `config ARKRTOS_USE_LSX`
in `Kconfig.qemu_loongarch64`, `ARKRTOS_USE_LSX=y` in `config/qemu_loongarch64_defconfig`, and a
guard-form `#ifndef / #define ... 1 / #endif` in the generated `board/qemu_loongarch64/arkrtos_board_config.h`,
so `EXTRA_CFLAGS="-DARKRTOS_USE_LSX=0"` still forces it back to 0 without warnings. `tools/lsx_gate.py`
now has seven checks (`switch-default` / `board-enable` / `frame-size` / `euen` / `parser-selfcheck` /
`default-build` / `off-build`) and reads `7 passed, 0 failed` / `LSX-GATE OK`: the default build emits
two `[lsx] pre bad=0` lines, `[lsx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (vr0..vr31 per task across switches)`
and the `[fcsr]` PASS line, while the `-DARKRTOS_USE_LSX=0` build emits zero `[lsx]` lines with
`[fcsr]` PASS still present. Both builds are warning-free.

Distribution static binary reading (T105): the unpacked Debian official
`busybox-static_1.38.0-3+b2_loong64.deb` binary (signed, 2,111,248 B) on the default-LSX image
(`WIN_VA=0x120000000 EXTRA_CFLAGS="-DARKRTOS_LINUX_ABI_SYSSTAT=1"`) ran `echo ark-lsx-ok` -> `ark-lsx-ok`,
no-arg -> `BusyBox v1.38.0 (Debian 1:1.38.0-3+b2) multi-call binary.` plus the full usage/applet list,
and `cat /mnt/ram/hello.txt` -> `ark la64 vfs ok`; all three end with `finished after 0 ms (space 1, exit code 0)`,
with zero `app fault` lines and `lxstat handled=20 enosys=1 efault=0 other=2 mprotect=1`. The same busybox on the
`-DARKRTOS_USE_LSX=0` image still faults explicitly with `app fault ecode=16 era=0x120005958`, proving the
success comes from SXE and the frame save. Details in
[Linux二进制100%兼容-T105-LSX向量上下文与发行版静态二进制-选型与判据](Linux二进制100%兼容-T105-LSX向量上下文与发行版静态二进制-选型与判据.md) section 4.

Boundaries: LASX was not saved at T105 (`ASXE` stayed 0) but **is saved since T107** (see section 5.38); each task stack grows by 512 bytes (with LASX on, 1040 more bytes; see section 5.38); readings come from
`qemu-system-loongarch64`, not silicon; the user-mode filesystem has been writable since T106 (§5.37) and `lxstat enosys=1`
is busybox's own probe, not frozen to 0.

### 5.37 Linux-ABI user-mode filesystem write support and heap-base fix (T106, 2026-12-23)

**Gap**: at T105 the Linux-ABI user-mode filesystem was still read-only -- `lx_open_core()` answered `-EROFS` for any write intent on a regular file, `lx_write_body()` answered `-ENOSYS` for `LX_FD_FILE`, `pwrite64`/`pwritev` answered `-EROFS`, `access(W_OK)` always answered `-EACCES`, `fallocate` answered `-EROFS`; busybox write applets (`mkdir`/`cp`/`mv`/`rm` ...) could not run.

**Implementation** (`071aeef`, 12 files +1221/-92):

- VFS: `ark_vfs_fsdrv_t` gains an optional `write_at` callback and an `ark_vfs_write_at()` facade (RO mount `ARK_E_ROFS`, directory `ARK_E_ISDIR`, no-callback fallback to `open(ARK_O_RDWR)`/`lseek`/`write`/`close` after dropping the lock); the littlefs bridge adds `lfs_write_at()` registered on `arkrtos_vfs_lfs_fsdrv.write_at`, reusing `arkrtos_fs_write_at()` (`LFS_O_RDWR|LFS_O_CREAT`, no truncate, random-offset writes, zero-fill past EOF, one commit); new `arkrtos_vfs_write_at()` and `arkrtos_vfs_app_writable()` facades; devfs/ldrvfs/procfs/ramfs initialisers gain `write_at = NULL`.
- Linux ABI: `lx_open_core()` accepts `O_WRONLY`/`O_RDWR`/`O_CREAT`/`O_TRUNC`/`O_APPEND`/`O_EXCL` (missing `O_CREAT` checks `app_writable` then creates an empty file via `write_file(path, NULL, 0)`; `O_TRUNC` calls `app_truncate_path(path, 0)`; `O_EXCL` on an existing file answers `-EEXIST`; RO mount `-EROFS`; directories stay `-EISDIR`); new `lx_file_write_at()` (chunks via `LX_IO_CHUNK`, `copy_from_user` -> `arkrtos_vfs_write_at`, short write returns bytes written); the `LX_FD_FILE` branch of `lx_write_body` (read-only fd `-EBADF`, `O_APPEND` takes the live size, advances the OFD offset and size); `pwrite64`/`pwritev` on `LX_FD_FILE` do not move the OFD offset; `pwritev2` with non-zero flags still `-EOPNOTSUPP`; `SEEK_END` reads the live size via `app_stat`; `access(W_OK)` checks mount writability; `fallocate(mode 0)` extends via `truncate_path(off+len)` when needed, `KEEP_SIZE` returns 0, unknown bits / `PUNCH_HOLE` without `KEEP_SIZE` answer `-EOPNOTSUPP`.
- Pre-existing root cause fixed in the same batch: `lx_heap_base()` used to be fixed at the window midpoint (`0x120200000`). The 2.1 MB Debian official busybox LOAD2 segment (`vaddr 0x120208f20 / memsz 0xfb38`) ends at `0x120218a58`, past the midpoint; the heap grows up from `0x120200000`, so `ls -l` on a non-empty directory had glibc malloc path strings (from `0x120209020`) overwrite the `.data.rel.ro` printf jump table at `0x1202090e0`, and `vfprintf` read `0x21` out of the trampled table and jumped (site: `PC=0x21`, `BADV=0x21`, `CRMD=0x17`, `ESTAT=0`, registers matching `__vfprintf_internal`'s `%lu` dispatch at `0x120089020`; the jump table held stat-like data `0x81a4`/`0x000a0000`). Fix: `lx_image_end()` reads the ELF header/program headers from the window base via `arkrtos_copy_from_user`, takes `max(p_vaddr+p_memsz)` aligned to 8 KB (ELF32/64, returns 0 when no ELF magic is readable), `lx_heap_base()` returns `max(midpoint, image end)` (limit = `WIN_BASE+WINDOW_SIZE-128K`), and `arkrtos_linux_abi_reset()` / execve clear the cache. The T105 image reproduces the same fault (pre-existing bug, not introduced by T106).

**QEMU readings** (same signed Debian official `busybox-static`, 2,111,248 B, sha256 `a66abe2d...62503d4`, exec path `/mnt/ram/busybox`; `WIN_VA=0x120000000 EXTRA_CFLAGS="-DARKRTOS_LINUX_ABI_SYSSTAT=1"`, board-default LSX): `mkdir /mnt/ram/d1` -> exit code 0; `ls -l /mnt/ram` -> `total 3452` with 15 entries including `d1`; `sh -c "echo ark-t106 > .../f.txt"` -> 0; `cat f.txt` -> `ark-t106`; `sh -c "echo more >> .../f.txt"` -> 0; `cat f.txt` -> `ark-t106` / `more`; `ls -l .../d1` -> `f.txt` size 14; `cp f.txt g.txt` -> 0 and `cat g.txt` matches the source; `mv g.txt h.txt` -> 0 and `ls` shows `h.txt` without `g.txt`; `rm f.txt h.txt` -> 0; `rmdir d1` -> 0; zero `app fault` lines throughout. Anti-false-green: `sh -c "echo x > /dev/null"` -> `sh: line 0: can't create /dev/null: nonexistent directory`, exit code 1. `lxstat handled=27 enosys=1 efault=0 other=2 mprotect=1`. Both builds are warning-free and `tools/lsx_gate.py` reran `7 passed, 0 failed`. Details in [Linux二进制100%兼容-T106-用户态文件系统写能力-选型与判据](Linux二进制100%兼容-T106-用户态文件系统写能力-选型与判据.md) section 4.

**Boundaries**: writes re-resolve by path per chunk, there are no real inodes (old fds still follow the path snapshot after unlink/rename); `O_EXCL` is only checked with a stat in the ABI layer and is not atomic; ramfs is 512 B per file / 8 files / 16 directories and `p_ensure_parents` auto-creates parents; no permission model (uid/gid always 0); `copy_file_range`/`splice`/`sendfile`/AIO writes still answer `-EROFS`/`-EOPNOTSUPP`; `fallocate` does no real block reservation; `ls -l` showing directory size 655360 is the pre-existing littlefs `lfs_stat` behaviour; `lxstat enosys=1` was recorded at T106 as a busybox probe and **is corrected and fixed in T107** (the real number is 99 `set_robust_list`, see section 5.38); readings come from QEMU, not silicon.

### 5.38 LASX vector context save and `lxstat enosys=1` fix (T107, 2026-12-23)

**Gap**: the LSX tier of section 5.31 saved only the 128-bit `$vr0..$vr31` and kept `EUEN.ASXE` clear, so real LASX instructions raised `Ecode=13 INE`; the T105/T106 `lxstat` reading was `enosys=1`, explained then as "a busybox probe", while in fact the failure ring hard-coded the `0xFFFFFFFF` placeholder and erased the number.

**LASX joins the frame** (frame grows from 1040 to **2080** bytes when LASX is on):

- Layout: GPR 0..255, FPR 256..511, FCSR 512, LSX 528..1039 (`528 + 16*i`), **LASX slot area 1040..2079** (32 registers x 32 bytes); `arkrtos_port.c` matches with `LA_FR_SIZE (2080u)` / `LA_FR_WORDS (260u)`.
- `xvst`/`xvld` require 32-byte alignment: save and restore each run the alignment arithmetic `addi.d $t0, $base, 1056; srli.d $t0, $t0, 5; slli.d $t0, $t0, 5` (a 32-aligned base gives 1056, a base offset by 16 gives 1040, so both frame alignments land on a 32-aligned slot area; max offset 992+32 stays in bounds), followed by 32 `xvst`/`xvld $xrN, $t0, 32*N`; the original `$t0` is already saved at frame offset 88, so borrowing it is safe.
- EUEN: `start.S` and the secondary-core entry `arkrtos_smp_secondary_entry` set `ASXE` in the LASX block (`ori $t1/$t2, $zero, 0x4`); the LSX block still sets only SXE (`0x2`).
- Immediate limit: the 12-bit signed immediate of `addi.d` tops out at 2047, so 2080 overflows directly; open/close/original-sp computations go through the `LA_FRAME_OPEN`/`LA_FRAME_CLOSE`/`LA_FRAME_OFF` macros, which split the LASX tier into 2047+33 two-instruction steps (target register only, no scratch register borrowed), while the LSX and lower tiers keep the single instruction.
- Stacks: the frame lives on the task stack (`eentry` and `arkrtos_port_switch_task_inline` both do `sp -= LA_FRAME_BYTES`), and 2080 bytes exceed the former 512-word (2048-byte) stacks, so the example fixture stacks (`TASK_STACK_WORDS`, `s_fcsr_stack_a/b`, `s_lsx_stack_a/b`, `STKGUARD_STACK_WORDS`, `s_lasx_stack_a/b`) are raised to 1024 words, and `ARKRTOS_TIMER_TASK_STACK_WORDS` goes from 512 to 1024 with the board header regenerated.
- Switch: `ARKRTOS_USE_LASX` (bare default 0 in `arkrtos_config.h`, `#error` when `(ARKRTOS_USE_LASX == 1) && (ARKRTOS_USE_LSX == 0)`); `Kconfig.qemu_loongarch64` gains `config ARKRTOS_USE_LASX`, `config/qemu_loongarch64_defconfig` adds `ARKRTOS_USE_LASX=y`, and the `tools/kconfig/genboard.py` guard list gains LASX (generated header guard defaults to 1 so `-DARKRTOS_USE_LASX=0` still forces it back without warnings).

**`lxstat enosys=1` root cause and fix**: after `exec /mnt/ram/busybox echo hi`, the diagnostic probe's `lxstat` failure ring ends with `nr 99 set_robust_list ret -38 arg 2021a100 00000018 00000000` and `nr 78 ? ret -2 ...` -- the real unimplemented number is **99 `set_robust_list`** (musl calls it unconditionally at startup, len=24). The `set_robust_list`/`get_robust_list` cases, `lx_robust_set`/`lx_robust_get`, the `s_robust_head/len` arrays and the `LX_ROBUST_LIST_LIMIT`/`LX_ROBUST_HEAD_MIN` macros all sat inside `#if (ARKRTOS_USE_LINUX_FUTEX == 1)` while `qemu_loongarch64` leaves the futex tier off (default 0), so number 99 fell into the `lx_dispatch` default and returned `-ENOSYS`; the default branch hard-coded `lx_note_fail(0xFFFFFFFFu, ...)`, recording `nr 4294967295` and making it look like a busybox probe. Fix: the registration path (arrays, macros, `lx_robust_set`/`lx_robust_get`, both cases) moves out of the FUTEX guard and compiles unconditionally; `lx_robust_exit` (marking `FUTEX_OWNER_DIED` on exit) stays in the FUTEX tier; both branches of `arkrtos_linux_abi_on_task_exit` and `arkrtos_linux_abi_reset` clear `s_robust_head/len` unconditionally after the FUTEX block (task ids are reused); the default failure ring records `num` (the real number).

**Host tests**: `t_t107` covers `set_robust_list` argument validation (short length / misaligned / null pointer -> `-22`, valid -> `0`), `get_robust_list` reading back its own head and length, another pid -> `-3`, and `on_task_exit(7)` clearing the slot; the old "unknown number recorded as 0xFFFFFFFF" assertion is corrected to the real number 300. Five host tiers with `-Wall -Wextra -Werror`: 0 warnings / 0 failed, default 14437 / fork 16973 / 64 14667 / socket 23832 / 64sock 23378 checks.

**QEMU readings** (same signed Debian official `busybox-static`, 2,111,248 B, sha256 `a66abe2d...62503d4`, exec path `/mnt/ram/busybox`; `WIN_VA=0x120000000 EXTRA_CFLAGS="-DARKRTOS_LINUX_ABI_SYSSTAT=1"`, board-default LSX + LASX):

- `tools/lsx_gate.py` **8 passed / 0 failed** (`switch-default` / `board-enable` / `frame-size` / `euen` / `parser-selfcheck` / `default-build` / `off-build` / `lasx-off-build`), all three builds warning-free; the default build prints two `[lsx] pre bad=0`, two `[lasx] pre bad=0`, `[lsx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (vr0..vr31 per task)`, `[lasx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (xr0..xr31 per task across switches)` and `[fcsr]` PASS; the LASX-off build (`-DARKRTOS_USE_LASX=0`) has zero `[lasx]` lines with `[lsx]` PASS still present; the LSX-off build (`-DARKRTOS_USE_LSX=0 -DARKRTOS_USE_LASX=0`, since LSX=0 alone is stopped by the dependency `#error`) has zero `[lsx]`/`[lasx]` lines.
- `exec /mnt/ram/busybox echo hi` -> `hi`, `exit code 0`; then `lxstat: handled=15 enosys=0 efault=0 other=1 mprotect=1` with per-number counts `nr 214 brk x5 / nr 96 set_tid_address x1 / nr 99 set_robust_list x1 / nr 293 rseq x1 / nr 261 prlimit64 x1 / nr 278 getrandom x1 / nr 78 ? x1 / nr 226 mprotect x1 / nr 167 ? x1 / nr 174 getuid x1 / nr 64 write x1 / nr 94 exit_group x1`, and the failure ring holds only `nr 78 ? ret -2`; zero `app fault` lines throughout.

**Boundaries**: LASX saves/restores only the `$xr0..$xr31` register contents (no other LASX control/status registers; no claim of using LASX inside the kernel); a 2080-byte frame requires task stacks of at least 2080 bytes (unadjusted configurations could overflow with LASX on; the bare default 0 guards this); with the futex tier off there is no robust exit cleanup (no way to express `FUTEX_OWNER_DIED`), while registration and read-back work; other unimplemented numbers still answer `-ENOSYS` and now record their real number; readings come from QEMU, not silicon. Details in [Linux二进制100%兼容-T107-LASX向量上下文与lxstat-enosys修复-选型与判据](Linux二进制100%兼容-T107-LASX向量上下文与lxstat-enosys修复-选型与判据.md) section 4.

### 5.35 Device identity on QEMU (SEC-G13, 2026-11-27)

**Build** (the ten-tier build plus one more switch, everything else unchanged):

```bash
export EXTRA_CFLAGS="-DARKRTOS_USE_LINUX_FORK=1 -DARKRTOS_USE_PAGING_DEMAND=1 \
  -DARKRTOS_USE_PAGING_COW=1 -DARKRTOS_USE_PAGING_SHM=1 -DARKRTOS_USE_LINUX_FUTEX=1 \
  -DARKRTOS_USE_PAGING_FILEMAP=1 -DARKRTOS_USE_PAGING_MPROTECT=1 -DARKRTOS_USE_LINUX_SELECT=1 \
  -DARKRTOS_USE_LINUX_SOCKET=1 -DARKRTOS_USE_LWIP=1 -DARKRTOS_USE_LINUX_THREAD=1 \
  -DARKRTOS_USE_APP_QUOTA=1 -DARKRTOS_APP_MAX_TASKS=3 -DARKRTOS_USE_DEVICE_ID=1"
make -f example/qemu_loongarch64/Makefile -j8
```

The build exits 0 with zero warnings, and `build/qemu_loongarch64/ark_qemu_la64.elf` contains
`arkrtos_devid.o`. The board implements only the uid hook (it returns a fixed 9-byte `qemu-la64`,
**a simulated value**); the secret hook keeps its weak default (returns -1, i.e. "this board has no
key slot").

**Readings** (`tools/qemu_shell_drive.py --script ...`, three commands, all as expected):

```
$ devid
source   : uid-only
ready    : no
uid      : 9 byte(s)
secret   : 0 byte(s)
id       : 16 byte(s) 7E6531AEA1B30A80590B0E96F3AC2F23
note     : uid only - the ID names this chip, but nothing can be proved

$ devid prove 0102
devid: no usable secret - refusing (fail closed), no MAC produced

$ devid check 0102 0011
devid: mac must be 32 bytes, got 2
```

**How to read those three**:

1. `id` is the first 16 bytes of `SHA256("ark-devid-v1" || "qemu-la64")` (recomputed independently:
   `7E6531AE A1B30A80 590B0E96 F3AC2F23`). It **only names** the device and proves nothing -- which is
   why the next line matters.
2. `devid prove` refuses outright and **produces no MAC**: this board has no key slot, so the
   implementation takes the fail-closed branch rather than a "here is a zero MAC" shape that looks like
   success. A MAC of zeros would let any device impersonate it.
3. `devid check` reports the length first when the MAC is the wrong size and never reaches the
   comparison -- the length check sits before the compare, so "prefix-compare a short MAC" cannot become
   a forgery entry point.

`sec` item 15, `device.identity`, reports SKIP in this profile (source is `UID_ONLY`, neither OTP nor
`BUILTIN`) -- **"cannot look" is never reported as PASS**. Seeing a PASS needs a board that really
implements the OTP secret hook, and that belongs to the production line (see `docs/已知限制.en.md`
section 4 and the SEC-G13 row of `docs/安全认证准备.en.md`).

### 5.36 `dup`/`dup3` readout on QEMU (2026-11-27)

**Build**: this pair is **live in the default profile**, so no `EXTRA_CFLAGS` at all -- `dup`/`dup3`
only copy one fd-table slot, with no new mechanism and no new switch. It therefore uses the default
build that the gate and `ci_gate` already run:

```bash
make -f example/qemu_loongarch64/Makefile clean
make -f example/qemu_loongarch64/Makefile -j8
```

`build/qemu_loongarch64/ark_qemu_la64.elf` gains one `ark_example_linux_dup` array (the fixture ELF
turned into a 9792-byte blob); `elf_demo.c` writes it into `/mnt/ram/linux_dup` and execs it. (The
ten-tier build must compile it too -- every tier of `tools/fork_gate.py` carries this block.)

**Readings** (same firmware, serial verbatim, 53 checks in the `[dup]` block):

```
[dup] write /mnt/ram/linux_dup rc=0 size=9792
[dup] pipe2 rc = 0 ok
[dup] dup(writer) is a new fd = 1 ok
[dup] write through the copy = 5 ok
[dup] read from the original reader = 5 ok
[dup] content matches = 1 ok
[dup] close the original writer = 0 ok
[dup] copy still writable after close = 3 ok
[dup] read the second write = 3 ok
[dup] second content matches = 1 ok
[dup] close the copy = 0 ok
[dup] read after all writers closed -> EOF = 0 ok
[dup] dup(999) -> -EBADF = -9 ok
[dup] dup3(1, 1, 0) -> -EINVAL = -22 ok
[dup] dup3(1, 6, O_CLOEXEC) returns 6 = 6 ok
[dup] F_GETFD(6) sees FD_CLOEXEC = 1 ok
[dup] dup3(999, 1, 0) -> -EBADF = -9 ok
[dup] dup3(writer, 1) returns 1 = 1 ok
[dup] write(1) lands in the pipe = 3 ok
[dup] read the redirected write = 3 ok
[dup] redirected content matches = 1 ok
[dup] close(1) drops the alias = 0 ok
[dup] dup3(reader, writer) overwrites = 4 ok
[dup] overwritten fd is no longer a writer = -9 ok
[dup] overwrite dropped the only writer -> EOF = 0 ok
[dup] dup(0) is a console reference = 1 ok
[dup] read the console reference -> EOF = 0 ok
[dup] fcntl: pipe2 rc = 0 ok
[dup] F_GETFD on a fresh fd -> 0 = 0 ok
[dup] F_SETFD(FD_CLOEXEC) -> 0 = 0 ok
[dup] F_GETFD reads FD_CLOEXEC back = 1 ok
[dup] F_GETFL(reader) = O_RDONLY|O_NONBLOCK = 2048 ok
[dup] F_GETFL(writer) = O_WRONLY|O_NONBLOCK = 2049 ok
[dup] F_SETFL clearing O_NONBLOCK on a pipe -> -EINVAL = -22 ok
[dup] F_GETFL(console) = O_RDWR|O_NONBLOCK = 2050 ok
[dup] F_DUPFD(0) allocates a new fd = 1 ok
[dup] F_DUPFD_CLOEXEC(9) -> 9 = 9 ok
[dup] the F_DUPFD_CLOEXEC copy carries FD_CLOEXEC = 1 ok
[dup] unknown cmd 99 -> -EINVAL = -22 ok
[dup] F_GETFD on a bad fd -> -EBADF = -9 ok
[dup] PASS: dup new fd, data through the copy, alias survives close, dup3 redirects stdout,
             dup3 overwrites, console reference, O_CLOEXEC accepted with FD_CLOEXEC readback,
             fcntl FD/flags/dupfd, EBADF/EINVAL on the failure surfaces
[dup] finished after 0 ms, exit code 56
```

In the same boot, `[linux] exit code 7`, `[pipe] exit code 55`, `[sig] exit code 138` and the
`[hello]` / `[ELF] tamper check PASS` / `[FS] PASS` readouts are all unchanged -- the compatibility
layer gained a pair of syscall numbers and moved no existing readout.

**How to read the 53 checks** (the first 41 are dup/dup3 and the last 12 are fcntl(25); each one blocks a specific false green):

1. `dup(writer) is a new fd = 1` -- a **new** number comes back, not the source number echoed.
   "greater than zero" alone would not be enough.
2. `write through the copy = 5` + `read from the original reader = 5` + `content matches` -- the copy
   and the source refer to the **same pipe**; otherwise those 5 bytes could not be read back.
3. `close the original writer = 0` followed by `copy still writable after close = 3` -- each
   descriptor holds its own writer reference; an implementation that copies the number without
   bumping the count short-circuits to `-EPIPE` here.
4. `read after all writers closed -> EOF = 0` -- the count really reached zero. Without this line,
   "bumped the count but never dropped it" stays green until some later full table.
5. `dup3(writer, 1) returns 1` + `write(1) lands in the pipe = 3` -- `write` really routes through
   the alias instead of printing to the console (which would also "look like success").
6. `close(1) drops the alias = 0` + `read after both writers gone -> EOF = 0` -- the alias occupies
   a **real slot**, so closing it drops a reference too; a shared-source-slot implementation loses
   one writer here and reads back `-EAGAIN`.
7. `dup3(reader, writer) overwrites = 4` + `overwritten fd is no longer a writer = -9` +
   `overwrite dropped the only writer -> EOF = 0` -- the order must be "release the old target,
   then install the copy"; the reverse would release the copy just installed.
8. The failure surfaces read back **specific** negative values (`-9` / `-22` / `-9`), not merely
   "some negative number"; the `O_CLOEXEC` slot is now a **success** reading:
   `dup3(1, 6, O_CLOEXEC) returns 6` plus `F_GETFD(6) sees FD_CLOEXEC = 1`, proving the bit really
   lands on that slot instead of "no error was returned".
9. `dup(0) is a console reference = 1` + `read the console reference -> EOF = 0` -- when the source
   is a standard stream with no alias, what gets copied is the **console object**
   (`LX_FD_CONSOLE`), and reading it returns EOF.

**A trap only visible in hindsight**: `lx_fd_release()` used to decide "pipe?" by
`kind != LX_FD_FILE`, and the new `LX_FD_CONSOLE` has `pipe == 0`, so it would have been treated as
"reader of pipe 0" and decremented a real pipe. The test is now explicit `PIPE_R`/`PIPE_W`. Without
that fix the symptom appears **elsewhere** (some pipe reaching EOF early), far from the scene.

**Why the fixture prints on fd 2**: case group 3 redirects fd 1 into a pipe, so printing the readout
on fd 1 would push `[dup] ...` lines into the pipe and read them back as something else -- not a
single byte would reach the serial port.

**Boundaries**: sockets are explicitly not `dup`-able (`-EINVAL`) and file copies keep independent
offsets (the only visible deviation); `O_CLOEXEC` now has real semantics (`openat` / `dup3` /
`pipe2` / `socket` record the bit, `execve` releases the slots after the frame swap). Each reason is
spelled out in sections 8.12 (dup) and 8.13 (fcntl) of
[Linux可执行文件兼容-系统调用ABI](Linux可执行文件兼容-系统调用ABI.en.md). The `qemu-readout` step
of `tools/linux_abi_gate.py` now covers this block (53 checks + `exit code 56`), and
`parser-selfcheck` adds four dup-specific mutations (drop the PASS line / change the exit code /
insert a FAIL / delete one check).

## 6. LoongArch32 port (MCU tier; a self-built Windows `qemu-system-loongarch32` now runs it)

> **Summary (2026-12-02)**: LA32 is supported at the **MCU tier** (ruling: only MCU-class LA32
> silicon exists, none with an MMU). The carrier is now self-built: MSYS2 + mingw64 compiling
> `gitee.com/loongson-edu/la32r-QEMU` (branch `la32_debug`, `VERSION` = 6.2.50) into
> `qemu-system-loongarch32.exe` (machine `ls3a5k32`). Tick, wakeup, storage stack and Shell all
> ran. Build steps: §6.1.4; readings and gate: §6.1.5. The 2026-11-17/11-19 checks below are kept
> as history (their verdict was `carrier_unavailable_on_this_machine`), **superseded by §6.1.4**.

### 6.1 Carrier status

QEMU 9.2.3 ships `qemu-system-loongarch64` only. There is no `qemu-system-loongarch32`.

The only candidate is the `la32r-QEMU` fork. Its machine is `ls3a5k32`, `max_cpus=32`, ROM at `0x1c000000`, and it initializes serial with `serial_mm_init(0x1fe001e0)`. It reads time with a `rdtime.d` register pair — a 64-bit read — and it **exits with `exit(1)` if no `-drive if=sd` is present**.

§6.1.1 lists four carriers in three tiers:

| Tier | Count |
|---|---|
| Can be built here | 2 |
| Linux prebuilt binary | 1 |
| Runs natively on this machine | **0** (as of 2026-11-17; **superseded 2026-12-02**: la32r-QEMU was built locally, see §6.1.4) |

§6.1.2 records the five commands that were tried locally and the verdict:

> `carrier_unavailable_on_this_machine`

The user ruled on 2026-11-17 to **close this line as-is** rather than keep shopping for a carrier. That verdict only denied "LA32 runs on this machine **on that day**" and has since been overturned by building the missing piece (§6.1.4), not by routing around it.

### 6.1.3 Carrier re-check (2026-11-19): verdict unchanged

§6.1.2 recorded whether *this machine* could run LA32 today. This subsection records
whether the upstream world grew a carrier since then. Three facts, all looked up on
2026-11-19 rather than recalled:

1. **Upstream QEMU master still has no LA32 target.** The GitLab API listing of
   `target/loongarch/` returns 23 entries and none of them is loongarch32-specific;
   the `Kconfig` in that directory contains exactly one symbol:

   ```
   config LOONGARCH64
       bool
   ```

   Checked with:

   ```bash
   $ curl -s "https://gitlab.com/api/v4/projects/11167699/repository/tree?path=target/loongarch"
   $ curl -s "https://gitlab.com/qemu-project/qemu/-/raw/master/target/loongarch/Kconfig"
   ```

   Consequence: release notes saying "LoongArch TCG got more instructions" mean the
   **LA64** instruction set, not a new 32-bit target. Do not read them as "upstream
   has LA32 now".

2. **The `la32r-QEMU` fork still ships Linux binaries only.** The gitee releases API
   lists v0.0.2 (2024-05-10) with `la32r-QEMU-x86_64-ubuntu-22.04.tar` and
   `aarch64-ubuntu-22.04.tar`, and v0.0.1-alpha (2022-04-15) with MAC/debian/centos
   binaries plus a cross gdb. Every asset is an ELF/Linux executable; none is a PE.
   Repo state: default branch `la32_debug`, second branch `la32_release`, last push
   2025-12-26, GPL-2.0.

3. **This machine still has only the WSL stub.** `wsl.exe -l -v` prints the
   "no distribution installed" guidance (`wsl.exe --list --online`,
   `wsl.exe --install <Distro>`), not a list of distributions. `wsl.exe` exists in
   `C:/Windows/system32/`, but there is no Linux environment behind it -- consistent
   with §6.1.2, re-confirmed today.

One positive fact, so that "cannot run" is not read as "nothing exists": the
**compile side is complete**. `D:/LoongIDE/la32-tool/bin/loongarch32-newlib-elf-gcc.exe`
(GCC 8.3.0) is present and `example/qemu_loongarch32` builds; only the execution carrier
is missing.

**Verdict unchanged: `la32_execution_carrier` = `carrier_unavailable_on_this_machine`
(re-checked 2026-11-19, no new carrier).** The three forbidden readings still stand:
this is not a defect in the LA32 port, not a claim that upstream will never have an
LA32 target, and not something a different RTOS or a different compiler can route around.

### 6.1.4 Self-built Windows `qemu-system-loongarch32` (2026-12-02)

Upstream ships no Windows binary, but the source builds. This machine has no WSL distro, so the
mingw64 toolchain in MSYS2 compiles it natively (a real PE, not a cross build).

1. `winget install --id MSYS2.MSYS2 -e`, then `pacman -S --needed mingw-w64-x86_64-{gcc,glib2,pixman,ninja,meson,python} make diffutils git` (gcc 16.2.0, meson 1.12.1).
2. `git clone -b la32_debug https://gitee.com/loongson-edu/la32r-QEMU.git` (HEAD `7a42525`, `VERSION` = 6.2.50).
3. Three local patches, each tagged `[ark-rtos local patch]`:
   - `meson.build`: `version_res = []` — skip `win.compile_resources('version.rc')` (windres fails under this ninja setup; version metadata only);
   - `hw/loongarch/la32_soc.c`: `setenv(...)` -> `g_setenv(..., TRUE)` (no `setenv` on Windows);
   - `hw/loongarch/la32_soc.c`, `main_cpu_reset()`: the non-BIOS branch now sets `CSR_DMW[0]=0; CSR_DMW[1]=0; CSR_CRMD=0x8` (DA=1 / PG=0, direct address translation) instead of `CRMD=0xb0` (paging). A bare-metal image is linked at physical addresses, so the old value faulted on the very first fetch at `0x00200000` (`Page invalid exception for fetch`). DA mode matches real LA32 MCU fetch semantics.
4. `./configure --target-list=loongarch32-softmmu --disable-werror --disable-docs --disable-tools --disable-gtk --disable-sdl --disable-vnc --disable-capstone --disable-slirp --disable-guest-agent --disable-opengl --extra-cflags="-Wno-error=implicit-function-declaration -Wno-error=incompatible-pointer-types -Wno-error=int-conversion -Wno-error=return-mismatch -Wno-error=declaration-missing-parameter-type"`, then `ninja -j8 qemu-system-loongarch32.exe` (the `.exe` suffix is required). The five `-Wno-error` flags are needed because GCC 16 promotes those diagnostics to errors while 6.2-era code relies on the old lenient behaviour.
5. Copy the 26-DLL dependency closure (found with recursive `objdump -p | grep "DLL Name"`) next to the exe; otherwise it exits 127 with no output. Installed at `D:/AItools/qemu/la32/mingw64/bin/` (not committed).
6. `make -f example/qemu_loongarch32/Makefile run` calls `tools/la32_run.py` instead of writing shell logic into the recipe: MinGW make 3.82 truncates a single-line recipe containing CJK full-width brackets/`§` and `| && { } >` when it hands it to `sh -c` (`unexpected EOF while looking for matching '"'`), while the same text runs fine under `sh` directly.

Input caveat: the ns16550a model has no FIFO, so commands must be sent one character per 0.1 s, with `\n` as the line terminator.

### 6.1.5 Readings and gate (2026-12-02)

`tools/la32_mcu_gate.py` (ci_gate item `la32-mcu`) pins the MCU-tier switches
(`ARKRTOS_USE_PRIV/MPU/FPU` all 0), pins `-march=loongarch32 -mabi=ilp32d`, self-checks the log
parser against 10 samples, then builds and runs `-M ls3a5k32` for 20 s. Eighteen criteria, ending
with `LA32-MCU-GATE OK`.

```
[Ark RTOS] board: qemu_loongarch32 (generic la32, 1 core)
[Ark RTOS] arch=loongarch uart=0x1fe001e0 timer=25000000Hz rdtime=100000000Hz
[boot] sem=19922944 taskA=1 taskB=2 taskFS=3 blk=1 fs=1 vfs=1 shell=5 log=1 utest=1 crasharea=0x00301e00 boots=1 tick_period_us=500
[A] round=1 tick=1000 d_tick=1000 ms=500 d_ms=500 ms_svc=500 svc_ok
[B] woke, round=1
[FS] PASS   (format/mount/write/read/ls ok; overwrite-without-erase rc=-1 rejected=1)
stack: check ok - 5 task(s) measured, worst 47% (task 5), none at/over 90%
```

Criteria: `d_tick` within +-5% (no `-icount`), `d_ms` in {500, 501}, `ms_svc` within 2 of `ms`,
`[A]`/`[B]` round numbers pairing, `round=0` excluded from the period check, `[FS] PASS` plus the
NOR negative control, and `stack check` worst < 90%.

**Do not read this as silicon**: QEMU models no cache, bus timing, Flash ionization or external
interrupt latency, and there is no LA32 board to cross-check. Timing conclusions hold only inside
the emulator.

### 6.1.6 LA32 missed the same gate: no interrupt enabling inside the exception path (2026-12-02)

§5.11.3 records LA64's third silent wrong answer. The LA32 port **did not copy this one**:
`arkrtos_port_enable_irq()` in `kernelsrc/port/loongarch/la32/arkrtos_port.c` wrote `CRMD.IE`
unconditionally, so the "re-enable at the end of a blocking SVC" call opened the tick *inside*
the exception handler. That nests a trap; the nested exit can switch tasks, the outer handler's
C frame never returns, and its `s_in_trap--` is never executed. `s_in_trap` then stays at 1
forever, so every later task-context switch request is only latched as pending (same symptom as
LA64: `wait(500)` occasionally returns after 0 ticks, `d_tick=0`, while the SVC-read millisecond
count lags by one full period).

**How it was found — code comparison, not a guess**: comparing all three ports against the
§5.11.3 checklist, la64 and rv32 both have `if(s_in_trap != 0u) return;` in front of the
`csrxchg`, la32 did not. Counting `s_in_trap` sites: la64 has nine (the definition, two gates, the `in_isr`
read, two assignments on the TLB-refill path, and the `++` / `--` in `la_trap_c`); la32 had only
five before the fix (the definition, the `in_isr` / `switch_task` reads, and the `++` / `--` in
`la_trap_c`) — the missing one is exactly this gate.

**Fix**: the same gate, verbatim: return immediately when `s_in_trap != 0`. On the way out,
`PRMD.PIE` restores the interrupted state and `ertn` re-enables interrupts; doing nothing here is
the correct behaviour.

**Deterministic reproduction** (the hard part was making the defect appear, not fixing it). The
default example used `arkrtos_task_wait_internal()` (in-kernel direct call), which never enters
SVC, so the unfixed build ran 4 instances × 305 s (756 periods of 500 ms) with zero hits. Switching
the example to `arkrtos_task_wait()` (the SVC blocking path its own file header describes) and
shortening the period to 1 ms raises the SVC rate to thousands per second and turns the defect
from rare into routine:

| Build | Configuration | Readings |
| --- | --- | --- |
| Unfixed | example at 1 ms + SVC blocking, 3 instances × 90 s | **one hit**: that instance printed `FATAL: estat=0x000d0000 ecode=0x0000000d era=0x00000002 crmd=0x00000008` (INE) after round 4054 and halted |
| Fixed | same, 3 instances × 150 s (host wall clock) | 38396 + 37233 rounds, every `d_tick=2`, no FATAL |
| Fixed | same, 4 instances × 120 s (host wall clock) | 39339 + 38717 + 38976 + 39659 rounds, every `d_tick=2`, no FATAL |
| Fixed | shipping configuration (SVC blocking + 500 ms), 4 instances × 200 s | 529 rounds, every `d_tick` in {1000, 1001, 1002} and every `d_ms` in {500, 501}, no FATAL |

The six fixed instances add up to **232,320 clean rounds** (the earlier "roughly 155k" only summed the first four
rows and does not match the table; this sentence is authoritative). The unfixed build reproduced within a few
thousand rounds under the same stress configuration.

**Time base (measured 2026-12-04, must read)**: the "s" in the table above is **host wall clock**, not guest
time. Without `-icount` the self-built `qemu-system-loongarch32` runs the guest clock at about **1/3** of wall
clock: the same 1 ms stress image ran **60.26 s of wall clock**, during which task A covered **19,968 ms**
(`tick=39,936`) and **19,863 rounds** - a ratio of **0.331**, i.e. **994.7 rounds per guest second** (one round
per ms, exactly the wait period). So the six rows must be read as "about 780 s of wall clock = about 258 s of
guest time, about 230k block/wake cycles"; never quote the wall-clock seconds as guest time.

Reproduction (the stress tier is a build switch, not a temporary source edit, so anyone can re-derive the same
reading):

```sh
make -f example/qemu_loongarch32/Makefile EXTRA_CFLAGS=-DARK_QEMU_A_WAIT_MS=1
qemu-system-loongarch32 -M ls3a5k32 -m 128M \
  -kernel build/qemu_loongarch32/ark_qemu_loongarch32.elf \
  -display none -serial file:D:/tmp/t1_1ms.log
```

This run: `d_tick` histogram 2 x 19,655 / 3 x 207 (1.5 ms, read jitter without `-icount`), plus one 0 and one 5 on
the first-round baseline and the boot path (`round=0` has no "previous"), **zero FATAL, zero ORPHAN**.

**Open observation (closed on 2026-12-03)**: in the 1 ms stress run, 1 of the 8 fixed instances
froze just as the shell started (`tick` stuck at 29, no output for 150 s, no FATAL). The shipping
500 ms configuration (4 instances × 200 s) and the 20 s gate never reproduced it. It was then read
as a separate issue on the artificial "1 ms period plus shell start" path; **this round located and
fixed it**. The real root cause is the interrupt-disable `csrxchg` mask on the in-place switch path
being `1` (clearing `CRMD.PLV[0]` while leaving `IE` open), so the tick could reorder between the
decision and the switch, an already-blocked task was forced `RUNNING`, and it became a READY orphan
on its next switch-out. Sample, mechanism and post-fix readings are in §6.1.7.

**Example change**: `task_a()` in `example/qemu_loongarch32/main.c` now calls
`arkrtos_task_wait(500u)` instead of `arkrtos_task_wait_internal(500u)`. Two reasons: the file
header already claimed the blocking path goes through `arkrtos_task_wait()` / syscalls, so the code
now matches its own documentation; and only the SVC blocking path keeps the gate covering
"interrupt enabled inside a trap" — an uncovered path is a path nobody can promise stays fixed.
Gate readings are unchanged (`d_tick=1000`, `d_ms=500`, `ms_svc=500`, `LA32-MCU-GATE OK`).

### 6.1.7 The in-place switch path masked out CRMD.PLV instead of CRMD.IE: READY orphans and the "freeze at shell start" (2026-12-03)

§6.1.6 left an open observation: in the 1 ms stress run one of eight instances froze just as the
shell started (`tick` stuck at 29, no output for 150 s, no FATAL). This round traced it to the root
and fixed it. It is not a leftover of the §6.1.6 gate; it is a separate, better-hidden port typo on
the in-place switch path in `arkrtos_context.S`, and it also explains the family of
`sp=0x1fe2d000` (device window) FATALs seen in the 500 us stress runs.

**Symptom**: the frozen instance's serial output stops at or after the shell banner, `tick` no longer
advances, there is no FATAL and no exception frame, HMP shows the CPU still spinning in idle with
`CRMD.IE=1`, and the ready chain holds only idle and shell. The system did not crash; it **lost a
task**.

**Evidence chain** (each step eliminates one possibility):

1. First rule out a leftover of the §6.1.6 gate: `s_in_trap` reads 0 on the frozen instance and the
   tick keeps arriving; `tick` is frozen because there is no task left to switch to, not because
   interrupts are off.
2. The event ring cannot be used as evidence: it is written inside a critical section that only
   clears `IE`, which does not stop nested exceptions, so the ring itself tears. Replaced by
   **decision-point counters**: the id `activate` actually received versus the id `is_switching`
   last recorded (recorded as `stale`), plus the target task's `status` at `activate` time
   (recorded as `actbad`).
3. Readings on a hit: `stale=1`, `actbad=1` (target `status=WAIT`), `ra=0x238968`. `0x238968` is the
   return address of `bl arkrtos_sched_is_switching` inside `la_switch_inline` (the function starts
   at `0x238910`), not the `la_trap_c` exit (`0x238cb8`) — so the stale id came from the
   **in-place switch path**, not from an exception exit.
4. The same sample has `crmd=0x0c`: `IE` (bit 2) is 1, while this code is supposed to disable
   interrupts. The instructions there are `ori $t1,$zero,1` followed by `csrxchg $zero,$t1,0x0`.
   `csrxchg` takes its mask from `rj`, and `1` only clears `CRMD.PLV[0]`; bit 2 is untouched. la64
   has always been `ori $t1,$zero,0x4` at the same place. **This is an la32 port typo.**

**Mechanism** (one root cause, two windows):

- **Window one: between deciding and switching.** `la_switch_inline` first calls `is_switching` to
  record "who to switch to", then a few instructions later calls `activate` to actually switch.
  With `IE` open, the 2 kHz tick can land between the two: the nested trap's exit runs
  `is_switching` again and rewrites `g_la_last_next` to idle (0); the outer frame then calls
  `activate` with the **stale** `next=1`. By then target task A has blocked on its own `wait()` and
  was unlinked from the ready chain (`ready_next=NIL`); `activate` ignores the status and sets it
  `RUNNING`, so A's next switch-out leaves it `status=READY` with `ready_next=NIL` — an **orphan**
  that is not in the bitmap and can never be scheduled. What remains is idle plus shell (blocked
  reading the UART), i.e. the freeze.
- **Window two: the frame-restore sequence after `activate` returns.** Those `ld.d`s also run with
  interrupts open. A tick there rewrites `ERA`/`PRMD` (hardware writes them on trap entry and
  restores `IE` from `PRMD.PIE` on exit), so `ertn` lands in the middle of the restore sequence,
  continues with half a register set and reads the frame as garbage. This is the **same defect
  shape** as the family behind the la64 §5.13.4 closure (cross-reference: the SMP row of
  `docs/欠账盘点.md`, where changing the la64 mask to `0x4` gave 0/48 fatal). On LA32 it is the
  `sp=0x1fe2d000` (device window) FATAL family from the 500 us stress runs.

**Fix** (two parts; the second is a defence, not a substitute):

1. Change the mask to `0x4`: `ori $t1,$zero,0x4` / `csrxchg $zero,$t1,0x0`, verbatim as la64.
   Disabling interrupts changes nothing semantically: `ertn` restores `IE` from `PRMD.PIE`, which
   was saved from `CRMD` before this section.
2. Add a **target-state gate** at the top of `arkrtos_sched_activate()`: for an id in
   1..task_count, `status` must be `READY` or `RUNNING`; otherwise bump
   `arkrtos_sched_stale_cnt`, record `arkrtos_sched_stale_id/_st` and `return 0` (the caller keeps
   its current frame and the next tick decides again). Same trade-off as the existing out-of-range
   rejection: **better one tick late than pushing a non-runnable task onto the CPU** — the stale id
   may refer to a task that blocked on purpose, and forcing it to run would break its own wait
   semantics. The three counters are non-static and readable from the QEMU monitor; being zero is
   the health invariant.

**Readings** (`-M ls3a5k32 -m 128M`, DIAG build, example pressed to `arkrtos_task_wait(1u)`, i.e.
1 ms SVC blocking; exposure counted in lane-seconds):

| Build | Configuration | Readings |
| --- | --- | --- |
| Before (only the §6.1.6 gate) | 16 lanes x 12-15 s | 1-2 READY orphan/freeze hits per lane (`stale=1`, `actbad=1`, `ra=0x238968`, `crmd=0x0c`) |
| Mask only | 16 lanes x 60 s = 960 lane-s | zero ORPHAN, zero FATAL; `g_la_stale_cnt` / `g_la_actbad_cnt` / `g_la_badnext_cnt` / `g_la_orphan_cnt` all 0; 11k-61k rounds per lane |
| Mask + state gate | 8 lanes x 900 s = 7200 lane-s | **zero ORPHAN, zero FATAL**; all six counters (including `arkrtos_sched_stale_cnt`) 0; 283 690-312 539 rounds per lane, 2 376 414 rounds total, `d_tick` all 2/3 |

The gate pins two things (`tools/la32_mcu_gate.py`, `--source-only` 15 passed / 0 failed):

- `switch-ie-mask`: the in-place switch path must contain `ori $t1,$zero,0x4` immediately followed
  by `csrxchg $zero,$t1,0x0`, and must **not** contain the mask-`1` variant;
- `activate-state-gate`: `arkrtos_sched_activate` must contain `arkrtos_sched_stale_cnt++` and
  `arkrtos_sched_stale_id = (uint32)new_task;`.

**Criterion correction**: `d_tick=2` under the 1 ms stress says "two ticks (1 ms) elapsed between
two rounds, the block returned on time", which is exactly what the `s_in_trap` leak needed; but it
does **not** cover the "reordered between decide and switch" layer, where a tick can slip in one
beat late and leave the reading at 2 all the same. So the "~155k clean rounds" in the §6.1.6 table
cannot be passed off as evidence of "no reordering on the switch path". From this section on the
criteria are three: **zero orphans, zero FATAL, `stale` counters identically zero**.

**Boundary**: still emulator readings with no LA32 board to cross-check; 1 ms / 500 us are
artificial stress and the shipping 500 ms configuration never reproduced the freeze. And this
closes one root cause ("the mask was wrong"), not the whole switch path: the second gate exists
precisely so that a future reordering window shows up as a non-zero `stale` counter instead of as
an orphan.

### 6.2 Toolchain

`D:/LoongIDE/la32-tool/bin/loongarch32-newlib-elf-*`, with `-march=loongarch32 -mabi=ilp32d`.

Note: `-mabi=ilp32` is **not accepted**; only `ilp32d` works.

### 6.3 Trap frame: 128 bytes, 4-byte slots

| Constant | Value |
|---|---|
| `LA_FR_WORDS` | 32 |
| `LA_FR_A0` | 3 |
| `LA_FR_ERA` | 30 |
| `LA_FR_PRMD` | 31 |
| ERA offset | 120 |
| PRMD offset | 124 |

`rdtime.w` is **not recognized** by this toolchain.

### 6.4 The most expensive trap: the toolchain does not reject `.d` instructions

The LA32 assembler happily accepts 64-bit `.d`-suffixed instructions (for example `st.d`, `ld.d`, `addi.d`, `lu32i.d`, `lu52i.d`, `pcalau12i`) and emits something, even though they are not valid in the 32-bit encoding. Nothing fails at build time.

Mitigation is a written discipline, applied in four places: **only `.w` forms are used**. §7.3 gives the grep that should return zero occurrences.

Cross-reference: §6.4 and §8.4.7 both quote the disassembly line

```
21a050: 0000680c  rdtime.d $r12,$r0
```

as the concrete example of what slips through.

### 6.5 Minimum build

`52280` / `56` / `15968` (text / data / total).

`run` now actually starts QEMU (see §6.1.4-6); as of 2026-11-17 it deliberately `exit 1` because there was no carrier at the time.

### 6.6 Six rows carried over from la64 (now with LA32 run readings where available)

§6.7 tabulates six items copied from the LA64 port with the 32-bit adjustment applied (frame layout, PRMD bit order, address constants, UART, timer, linker script). This table exists so a future carrier can be brought up without re-deriving them.

### 6.7 Full-feature build

`284336` / `216` / `615956`.

Three steps: `52280` -> `213480` -> `267712` -> `284336`.

Under `-nostdlib`, littlefs needs four symbols the LA32 newlib does not provide: `__popcountsi2`, `__bswapsi2`, `strspn`, `strcspn`. They are supplied locally.

§6.8.4 is explicit: **no reading in this section was ever executed on a carrier.** §6.8.5 gives the first-run command and six groups of expected readings, recorded so that whoever brings up a carrier has something to compare against.

## 7. Reproducing these results

### 7.1 RV32

```
cd example/qemu_riscv32
make -j4
```

### 7.2 LA64

**Must run from the repository root:**

```
make -f example/qemu_loongarch64/Makefile
python tools/shell_check.py
```

The monitor session (§5.9) is typed by hand over telnet.

### 7.3 LA32 (MCU tier, runs on QEMU)

`make -f example/qemu_loongarch32/Makefile run` starts `qemu -M ls3a5k32` with the serial on
stdio (via `tools/la32_run.py`, see §6.1.4-6). The carrier lives at
`D:/AItools/qemu/la32/mingw64/bin/qemu-system-loongarch32.exe` (not committed).

A flag change now forces a full rebuild by itself: the Makefile stores
`cksum(CFLAGS|INCLUDES)` in `$(BUILD)/.cflags.stamp` and rewrites the stamp whenever the
signature changes, so every `.o` is older than it. `rm -rf build/qemu_loongarch32` is no longer
required (belt and braces only).

Then verify no 64-bit instruction slipped in:

```
grep -cE "\b(st\.d|ld\.d|addi\.d|lu32i\.d|lu52i\.d|pcalau12i)\b"
```

Expected result: **0**.

Windows quirk: file locks during parallel builds surface as `Invalid argument`.

### 7.4 ARM Cortex-M4 (MPS2-AN386)

```
make -f example/qemu_mps2_an386/Makefile -j4

cd build/qemu_mps2_an386
"D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe" \
  -M mps2-an386 -cpu cortex-m4 -nographic \
  -kernel ark_qemu_m4.elf -serial file:out.txt
```

`-kernel` takes a bare file name only: the repository path contains non-ASCII
characters and QEMU opens this argument with the narrow-character API, so an
absolute path fails (same trap as the RV32/LA64 `run` targets).

```
python tools/qemu_m4_gate.py            # pins + build + 20 s run + self-check
python tools/qemu_m4_gate.py --no-build # reuse the existing ELF
```

## 8. Three-target feature matrix

### 8.1 Measured

| Target | Status | text | data | total |
|---|---|---|---|---|
| RV32 | runs | 235800 | 128 | 624132 |
| LA64 | runs | 305024 | 416 | 636436 |
| LA32 | runs | 284336 | 216 | 615956 |

All three print a `[boot]` line; the LA32 one is
`[boot] sem=19922944 taskA=1 taskB=2 taskFS=3 blk=1 fs=1 vfs=1 shell=5 log=1 utest=1 crasharea=0x00301e00 boots=1 tick_period_us=500`.

### 8.2 Matrix

Roughly 22 rows, each in one of three states: **executed**, **compiles**, **not done**. The matrix is the single place where the three-tier classification is applied consistently; a feature is only marked "executed" if a §-reference points at a transcript.

### 8.3 Four gaps

Four capability gaps remain and are listed with the reason each is blocked (carrier, hardware, or scope).

### 8.4 Per-switch evidence

8.4.1 through 8.4.10 record each configuration switch separately:

| § | Switch | Key reading |
|---|---|---|
| 8.4.1 | AUDIT | `checks=30/29` |
| 8.4.2 | CRASH_LOG | `.noinit` section, `journal: 0x80101E00 +512 bytes` |
| 8.4.3 | MDK_TRACE | `total=14729 lost=0 wrapped=1`; `MDK_TRACE_USE_RDTIME` |
| 8.4.4 | SECCHECK | `iso=1/2`; requires `ARKRTOS_ARCH_HAS_PAGING` |
| 8.4.5 | SOFTBUS | `checks 56 failed 0`; `ARK_BUS_FLAGS` must be set **before** `CFLAGS :=` |
| 8.4.6 | RTSTAT / SCHED_STAT | deliberately left off (cost) |
| 8.4.7 | IMAGE_SIGN | `-18` on unsigned image |
| 8.4.8 | HW_SAFE | `devs=0 owners=2` |
| 8.4.9 | KERNEL_GUARD | `[FIND] guard.watchdog` |
| 8.4.10 | KERNEL_GUARD self-audit | one genuine race found: not ISR-safe |

## 9. SMP status

### 9.1 Modeling

9.1 tabulates the three machine models (RV32 `virt`, LA64 `virt`, LA32 `ls3a5k32`) with core count and IPI modeling.

### 9.2 Current state

`USE_SMP=0`; `cpu_start` and `send_ipi` return `-1`.

- **RV32 `-smp 2`: crashes.** Serial output tears (`mepc=0x0`), `exit 124` (timeout). The second hart starts executing without the kernel having set up a per-hart stack, and both harts write the same UART.
- **LA64 `-smp 2`: 13/13 checks pass, but the second hart neither crashes nor participates.** It is parked.

### 9.3 Four gaps

Four items are listed in §9.3 with what each requires.

### 9.4 Verdict

> `smp_not_implemented_four_gaps`

Three readings that are **not** permitted:

1. It must not be read as "SMP is hard on this kernel" — the gaps are unimplemented code, not discovered obstacles.
2. It must not be read as "the LA64 result shows SMP works" — a parked hart proves nothing.
3. It must not be read as "RV32 SMP is broken" — it was never implemented; the crash is the expected consequence.

### 9.5 Why the second hart cannot be started under QEMU `-kernel`

> `smp_park_unreachable_on_qemu_kernel_boot`

QEMU's `hw/loongarch/boot.c` sets `kernel_entry` on **`first_cpu` only**. Every other CPU gets `VIRT_FLASH0_BASE` as its entry, so secondary harts never execute `start.S` at all. There is no code path in the guest that could bring them up under `-kernel` boot.

Four places were landed anyway, so that a real bootloader path would work:

1. `start.S` reads `CSR.TID` (`0x40`).
2. `cpu_id` derives from it.
3. `smp_init` parks non-zero IDs.
4. The board layer guards the block with `#ifndef`.

Size: SMP build `text 366440` (**+320 B**).

Pin **U** asserts the three instructions:

```
csrrd $t0, 0x40
beqz  $t0, 7f
idle  0
```

Cross-check: `027dcf53...6114b`, 460264 B, byte-identical across the three trees.

### 9.6 Bring-up landed (2026-11-19, QEMU LA64 executed): `smp_bringup_ok_on_qemu`

> Scope (user's words: "do SMP with the simulator"): make §9.3 items ② (secondary
> bring-up) and ③ (IPI path) real and show serial evidence; **④ (per-core
> scheduling) is explicitly not done** -- a design boundary, not a pending task.

**The only path that works under `-kernel` boot.** §9.5.1 found that secondary harts
start in the pflash `slave_boot_code`. Reading that firmware (QEMU 9.2.3
`hw/loongarch/boot.c`) shows it: clears EENTRY, clears `CRMD.IE`, clears mailbox
`0x1020`, sets `ECFG` bit12 and `CORE_EN=0xfff`, then idles until `0x1020` is non-zero,
then reads `0x1000`, writes `0x100C`, and `jirl`s to the address taken from `0x1020`.
So bringing a secondary core up is exactly two writes from CPU0:

```
MAIL_SEND (0x1048, 64-bit): (entry << 32) | (cpu << 16) | byte mask   (0 = write all 4 bytes)
IPI_SEND  (0x1040, 32-bit): (cpu << 16) | vector
```

The secondary core never executes `start.S`; it enters with `CRMD.DA=1`, `IE=0`, a
garbage `sp`, `EENTRY=0`, and must build its own stack / install EENTRY / open
ECFG+CORE_EN+IE. `IPI_SEND` only sets `status |= BIT(vector)` -- **repeating the same
vector is coalesced**, so the self-test has to send one and wait for that one.

**What was landed (all under `ARKRTOS_USE_SMP == 1`)**

| file | what |
|---|---|
| `port/loongarch/la64/arkrtos_port.c` | IOCSR macros + `la_iocsr_write_w/d`; `cpu_start` (MAIL_SEND then IPI_SEND), `send_ipi` |
| `port/loongarch/la64/arkrtos_context.S` | `eentry` branches on `CSR.TID` (0x40); `la_smp_trap_entry` (status read, clear, handler, `ertn`); `arkrtos_smp_secondary_entry` |
| `src/arkrtos_smp.c` | `arkrtos_smp_stacks[CPU_NUM][SEC_STACK_SIZE]` in `.bss` |
| `board/qemu_loongarch64/arkrtos_board_config.h` | `ARKRTOS_SMP_SEC_STACK_SIZE` (8192), shared by C and `.S` |
| `example/qemu_loongarch64/main.c` | `arkrtos_smp_self_test()` after module init |

The secondary core deliberately does **not** call `la_trap_c` or
`arkrtos_port_irq_init()`: `la_switch_stack_top`, `s_in_trap`, the ready bitmap and
the delay queue are all single-core globals. It only clears its pending bit, bumps
`ipi_count`, and returns to idle.

**A real bug found on the way: `atomic_cas` wrote to the wrong address.** With the
bring-up working, the secondary core came online (`online/started/idle_count` all
visible from CPU0 -- plain stores are fine) but `arkrtos_smp_online_mask` stayed 0.
The old inline asm was `sc.w %0, %2, 0`, i.e. rd = output, rj = `new_value`; but
`sc.w rd, rj, si14` takes the value from **rd** and reports failure in rd. So the
CAS used `new_value` as the address, wrote garbage, returned "success", and left the
target untouched; the failure branch (`sc.w $zero, %0, 0`) actually wrote 0 into the
target. Fixed by `or %0, %2, $zero` + `sc.w %0, %1, 0` and returning without a write
when the compare fails.

**Readings**

```
[smp] cores=2 mask=0x00000003 sent=1 ipi1=5 result=ok
```

**Timeliness note (2026-11-21):** the `ipi1=5 result=ok` reading above was taken on
11-19 and is **no longer reproducible on the 11-21 HEAD** -- the FPU/LSX context saves
added after that date make the secondary core take Ecode=15 on its very first trap, and
the machine hangs at the IPI step (see the section right before 9.7). The same command
reproduces the reading again once the fix lands, so this was a regression, not a
difference in environment.

`-d in_asm` shows the secondary hart's trail: `0x1c000000` -> `0x1c000038` (idle) ->
`0x1c000048` (mailbox non-zero, `beqz` not taken) -> `arkrtos_smp_secondary_main` ->
`smp_mask_set`.

`-smp 2` still passes `[FS] PASS`; the SMP build does not disturb the single-core
baseline.

**Gate:** `tools/smp_gate.py` gained pin **V** -- assemble `arkrtos_context.S` with
SMP=1 and require `arkrtos_smp_secondary_entry` / `iocsrwr` / `ertn` in the
disassembly, then assemble the same file with SMP=0 and require all of them to be
absent (otherwise the markers were pinned on unconditional code); plus the three
IOCSR macro names in `arkrtos_port.c` with a removal self-check.
`ci_gate.py`: 47 passed / 0 failed / 0 skipped.

**Default image is NOT byte-identical this time.** `objcopy -O binary` stays
31,462,512 B but sha256 moved `9e59d693...` -> `69919f39...fedc6c3`; `cmp -l` shows
27 differing bytes, all inside `arkrtos_port_atomic_cas` (0x23D495..0x23D4BB, checked
with nm/objdump). The cause is the CAS fix, not the SMP switch -- and the only way to
restore "zero change" would be to keep a broken CAS.

**Verdict: `smp_bringup_ok_on_qemu`.** ②③ executed on LA64/QEMU `-smp 2`; ④ not done;
real hardware not verified; RV32/LA32 untouched.

Five readings that are **not** permitted:

1. Not "SMP is supported": the scheduler is still one global copy; secondaries only
   come online, count, and idle.
2. Not "the secondary ran `start.S`": it entered through the firmware's mailbox path.
3. Not "vector 1 fired five interrupts": it is five send-and-wait round trips.
4. Not "works on real boards": every IOCSR/mailbox fact comes from QEMU source.
5. Not "RV32 can do it now": RISC-V uses ACLINT/CLINT `msip`, a different mechanism,
   not implemented here.


**Unresolved: ~10% intermittent halt under `-smp 2` (registered, not fixed)**

Four distinct crash signatures were captured on disk: (1) `KERNEL refill (plv0)
badv=0x1648cf48 era=0x00215920` with `era` inside `arkrtos_sched_activate`; (2)
`ecode=0x0d era=0x0021f080 badv=0x0021f080 badi=0x00000001 crmd=0x10` where
`0x21f080` is `mdk_trace_send.part.0+0x180`, the instruction being `jirl $r0,$r1,0`
(a function return); (3) `ecode=0x0d era=0x8 badv=0x8 badi=0x0 crmd=0x10` with
`frame@0x003b5710`, the initial frame of task 4 whose PRMD slot holds
`0x00323fdc` (`arkrtos_ready_heal_g`) and whose ERA slot holds `8`; (4)
`KERNEL refill (plv0) badv=0xffffff04 era=0x00244894` (a second exception inside
EENTRY `0x244890`), right after the shell prompt appears.

Signature 3 belongs to the same family as the unresolved §5.13.4 case
(`ecode=0x0d era=0 badv=0 badi=0 crmd=0x10`, frame at stack top minus 0x100). The
multi-core readings add samples to that family; they do not explain it.

Same image, same command line, only `-smp` and `-accel` changed:

| Configuration | Crashes | Note |
|---|---|---|
| default image, `-smp 1` | 0 / 6 | baseline |
| SMP image, `-smp 1` | 0 / 24 | every run `mask=0x1 result=FAIL(secondary offline)` |
| SMP image, `-smp 2` (MTTCG) | 3 / 20 | other 17 runs `result=ok` |
| SMP image, `-smp 2`, `SMP_DBG_NO_IPI=1` | 1 / 20 | IPI is not a required trigger |
| default image, `-smp 2` (MTTCG) | 2 / 20 | SMP code was never compiled in |
| default image, `-smp 2`, `-accel tcg,thread=single` | 0 / 20 | |
| SMP image, `-smp 2`, `-accel tcg,thread=single` | 1 / 10 | all 10 runs `FAIL(secondary offline)` |

Two decisive readings. First, the default image (`ARKRTOS_USE_SMP=0`) also crashes
with `-smp 2` (2/20), so the crash cannot have been introduced by this round's SMP
code. Second, `thread=single` is not a remedy: it still crashes 1/10 on the SMP image
and, worse, starves the secondary hart -- 10/10 runs report `secondary offline`,
because with one TCG thread CPU1 never gets scheduled while CPU0 spins. SMP bring-up
therefore depends on real concurrency, and real concurrency (MTTCG) is exactly what
carries the ~10% halt.

What the secondary hart is actually doing was measured, not inferred. On the default
image with `-smp 2`, HMP `info registers -a` shows `CPU#1 PC=0x1C00003C`,
`CRMD=0x8` (IE=0), `EENTRY=0`, `GPR12=0xffffffffffffffff`, `GPR13=0x1020`, with the PC
and all GPRs bit-identical across three samples. `0x1c000000` is `virt.flash0`
(confirmed by `info mtree -f`); `xp /32wx 0x1c000000` contains `0x06488000` (`idle 0`)
and `0x43fff59f` (the `beq` back-edge) -- the firmware's `slave_boot_code` parking
loop from 9.6.1. So under the default image CPU#1 never executes kernel code and
never writes guest RAM; the "the secondary hart ran kernel code and crashed" path is
excluded by measurement.

A stronger observation: the default image also halts with a **single vCPU**. During
wrap-up, the default build (`ARKRTOS_USE_SMP=0`, no `-smp` on the command line) ran
`utest` three times and one run died with
`FATAL: estat=0x000d0000 ecode=0x0000000d era=0x00000008 badv=0x00000008 crmd=0x10`;
the other two printed `utest: 13 matched, 13 passed, 0 failed, 0 skipped`.
That signature belongs to the same family as the unresolved 5.13.4 case and matches
signature 3 above, so the intermittent halt needs neither two vCPUs, nor MTTCG, nor
any SMP code. It is an older, independent defect that this round merely ran into more
often under `-smp 2`.

Sixth reading that is **not** permitted: `-accel tcg,thread=single` must not be
presented as a working recipe -- it does not stop the crash and it keeps the
secondary hart permanently offline.

#### Secondary core never set `EUEN.FPE`: SMP combo regression and fix (2026-11-21)

The FPU/LSX context saves on the shared `eentry` path (`b104c11`, `1477bdb`) turned a
missing CSR write in the secondary-core entry into a fatal hang.

**Symptom (deterministic, not intermittent).** The SMP image
(`BUILD=build/la64_smp_only EXTRA_CFLAGS="-DARKRTOS_USE_SMP=1 -DARKRTOS_CPU_NUM=2"`)
stops after 8 lines on every `-smp 2` run:

```
[smp] cores=2 mask=0x00000003 sent=1 ipi1=0 result=FAIL(ipi not received)
```

The 11-19 image `build/la64_sms_on/ark_qemu_la64.elf` still prints 122 lines and
`ipi1=5 result=ok` with the same command line: a HEAD regression, not a QEMU or
command-line difference.

**Evidence: `-d int` shows the exception entry faulting on itself.**

```
loongarch_cpu_do_interrupt enter: pc 000000000024f0f4 ERA 0000000000246584 exception: 15 (Floating Point Disabled)
loongarch_cpu_do_interrupt: PC 000000000024ee00 ERA 000000000024f0f4 cause 15
, ESTAT 00000000000f1000 EXCFG 0000000000001000 ... cpu 1 asid 00000000000a0000
```

(1.73 M identical lines.) `ESTAT` Ecode = **15 (FPD)**, the faulting vCPU is **cpu 1**,
`PC = 0x24ee00` is `eentry` itself and `ERA = 0x24f0f4` is the `fst.d` that saves FPRs
inside it. `ipi_count` therefore never advances and CPU0 spins until the whole machine
stops.

**Root cause chain.** `example/qemu_loongarch64/start.S` sets `EUEN.FPE` for the boot
core and its comment already spells out the consequence ("without this bit even the
`fst.d` that saves FPRs in `eentry` will fault") -- but that is the **primary** core's
`_start`. The secondary core enters `arkrtos_smp_secondary_entry` in
`kernelsrc/port/loongarch/la64/arkrtos_context.S` with the hardware-reset CSR state and
never writes `EUEN` (CSR 0x2); it only sets `EENTRY` / `ECFG` / `CORE_EN` / `CRMD.IE`.

**Fix (three instructions + comment, inside `#if (ARKRTOS_USE_FPU == 1)`).** Before
`EENTRY` is installed, `arkrtos_smp_secondary_entry` now does:

```
csrrd   $t1, 0x2
ori     $t2, $zero, 0x1        /* EUEN.FPE */
or      $t1, $t1, $t2
csrwr   $t1, 0x2
```

with a second block for `EUEN.SXE` under `ARKRTOS_USE_LSX == 1` (SXE only, no ASXE, same
as `start.S`). Chosen over "make `eentry` save FPRs conditionally" because it is exactly
symmetric with the boot core, is three instructions, and the whole body sits inside the
`ARKRTOS_USE_SMP == 1` function so the default build compiles none of it.

**Readings after the fix (QEMU; the simulator counts as "on target", not real silicon).**

| Build | Reading |
|---|---|
| SMP | `[smp] cores=2 mask=0x00000003 sent=1 ipi1=5 result=ok`; 191 lines within 25 s, `[A]/[B]` still running at round 17 |
| SMP + `SMP_SCHED` | `[sched] to cpu1 rc=0` -> `cur1=0x00000006 q=1 sw=1 owned=1 loops=+2951/+3426/+3024` -> `[sched] back rc=0` -> `cur1=0xffffffff owned=0` |

**Mutation self-check.** Replacing the `ori $t2, $zero, 0x1` (FPE) instruction with a
comment and rebuilding reproduces the original failure byte for byte
(`ipi1=0 result=FAIL`, hang after 8 lines); restoring it brings back `ipi1=5 result=ok`.
So that instruction is the cause, not a cosmetic addition.

**Gate.** `tools/smp_gate.py` pin V now additionally requires a write to CSR `0x2`
inside the `arkrtos_smp_secondary_entry` body, plus a mutation self-check that replaces
that `csrwr` with `nop` and demands the assertion goes red (otherwise the pin is not
pointing at the write).

**Default build: no code change.** Building the default (SMP=0) image twice -- once with
the new file, once with the file reverted to HEAD -- gives identical `.text/.data/.bss`
sizes (`449096 / 448 / 5128740`) and a `.text` diff of exactly **8 bytes**, all inside
the `__DATE__`/`__TIME__` build-timestamp strings. Byte-for-byte repro of the whole image
needs `SOURCE_DATE_EPOCH` as described in the readings section above.

**Boundaries.** Every reading comes from `qemu-system-loongarch64` -- QEMU counts as
"on target", not real hardware; this repo has no LA64 SMP board. The failure here is
deterministic and is **not** the ~10% intermittent stop registered earlier in this
chapter, which stays open. And this does not mean the secondary core's CSR setup is
complete: it still does not enable paging (`CRMD.PG` stays 0, identity-mapped DA mode),
installs no TLB entries, and `arkrtos_port_send_ipi()` still refuses core 0 -- all three
are prerequisites for TLB shootdown, tracked in `docs/欠账盘点.md`.

### 9.7 RV32 side of ②③: ACLINT `msip` (2026-11-19, QEMU RV32 `-smp 2` executed)

LA64 uses the IOCSR mailbox; RISC-V uses a completely different mechanism: **one `msip`
word per hart**, and writing 1 to it pends a machine software interrupt on that hart.
QEMU 9.2's `virt` machine instantiates the aclint device
(`hw/intc/riscv_aclint.c`) with CLINT-compatible offsets; `msip[1]` was measured to
bring up the secondary hart.

The decisive difference from LA64: **on RV32 the secondary hart really does execute
our `start.S`** (LA64 goes through pflash firmware), so the start protocol lives in
the assembly entry:

1. First instruction is `csrr t0, mhartid`; any hart other than 0 branches away;
2. The secondary hart parks by **polling `mip.MSIP` with CSR reads only** — it touches
   zero bytes of memory, which avoids the race with CPU0 still clearing `.bss`;
3. After CPU0 writes `msip[cpu]=1`, it clears its own `msip`, switches to its own
   static stack (its slot in `arkrtos_smp_stacks`), installs `mtvec`, enables
   `MIE`/`MSIE`, and enters `arkrtos_smp_secondary_main(mhartid)`, never returning.

Kernel-side landing points:

- `kernelsrc/port/riscv/rv32imac/arkrtos_port.c`: per-hart `msip` addressing
  (`base + 4*cpu`, where `cpu` is `mhartid`), `rv_clint_msip_write()`, real
  implementations of `arkrtos_port_cpu_start()` / `arkrtos_port_send_ipi()`, and
  `arkrtos_port_cpu_id()` actually reading `mhartid`;
- `kernelsrc/port/riscv/rv32imac/arkrtos_context.S`: dedicated secondary-hart
  `rv_smp_trap_entry` / `rv_smp_trap_c` that **only accept machine software
  interrupts** (clear the pending bit, then count); every other `mcause` prints a
  fatal report and halts;
- board layer: `ARKRTOS_USE_SMP` changed from `#undef` to `#ifndef` (the old `#undef`
  swallowed the command-line `-D`), default for `ARKRTOS_SMP_SEC_STACK_SIZE` added,
  banner reports the hart count for the active tier;
- `example/qemu_riscv32/Makefile`: `ASFLAGS` also `-include` the board header,
  otherwise the `.S` files cannot see the SMP macros.

**Reading** (`qemu-system-riscv32 -machine virt -smp 2`):

```
[smp] cpus=2 mask=0x00000003 sent=1 ipi1=5 result=ok
```

The `-smp 1` control run prints `result=FAIL(secondary offline)`. That failure is more
important than the success: it proves the success line is not the self-test reporting
itself, but a real second hart coming online and answering five IPI round trips.

**No change in the default tier**: the allocatable sections of `port`, `context`,
`start`, `main` and `board` objects are byte-identical (`objcopy -O binary` sha256),
and a full default rebuild has 0 warnings (this also fixed the `guard` / `audit`
`-Wformat` hits where `uint32` is `unsigned long` on RV32).

Verdict: **`smp_rv32_msip_ok_on_qemu`**. Boundaries: ④ per-core scheduling landed on
LA64 only in this round (see §9.8); the RV32 secondary hart still spins in
`arkrtos_smp_idle_loop()`. The `msip` set/clear semantics come from QEMU's aclint
model; whether a real ACLINT behaves the same, or needs extra fences, is unverified.

### 9.8 ④ Per-core scheduling / task migration: AMP, not symmetric scheduling (2026-11-19, QEMU LA64 `-smp 2` executed)

#### 9.8.1 Why AMP

Splitting the global scheduler into one copy per core would touch the body of
`arkrtos_task.c`: current task id, ready bitmap, delay list, statics — every one of
them becomes a per-core array, every one needs locking, and a single missed spot is a
silent data race. The blast radius is far larger than one session can verify.

So this round implements **AMP**: **the global scheduler is untouched**, the secondary
core gets its own run queue, and tasks are moved there and back **explicitly by the
caller**. This is neither symmetric multiprocessing nor load balancing; it is a route
with a verifiable, clearly stated boundary. Switch `ARKRTOS_USE_SMP_SCHED` (default 0)
with two `#error`s requiring `ARKRTOS_USE_SMP=1` and `ARKRTOS_CPU_NUM>=2` (placed in
`arkrtos_config.h`, the only place that sees `ARKRTOS_CPU_NUM`).

#### 9.8.2 The new module: `arkrtos_smp_sched.c` / `.h`

All per-core state lives in one module: current task (-1 = idle), idle frame pointer,
slice remainder, per-core ticks, switch count, migration-in/out counters, the per-core
run queue (`s_q[cpu][TASK_MAX]`, pick the smallest priority, FIFO rotation within a
priority), per-core spinlock, plus the CPU0 → secondary hand-back request and the
secondary → CPU0 released flag.

Public surface is five things:

| API | Meaning |
|---|---|
| `arkrtos_smp_sched_enter(cpu)` | Secondary core joins its scheduling domain: starts its own tick and waits in WFI for a task (does not return) |
| `arkrtos_smp_sched_task_to(id, cpu)` | Migrate a task to a core. `-2` core 0, `-3` not READY, `-4` already owned elsewhere, `-5` queue full |
| `arkrtos_smp_sched_task_back(id)` | Ask for the task to come back to CPU0 (request, reclaimed next tick) |
| `arkrtos_smp_sched_cur(cpu)` / `_selftest(out[8])` | Readings and self-test |
| `_poll()` / `_switch()` / `_tick()` / `_owned_by_other()` | Internal hooks used by the kernel and the port |

Four boundaries, written into the header (they are not "not implemented yet"):

1. **The secondary core must not issue SVC or call kernel APIs**: the object table,
   file system and device table have no cross-core protection. `la_smp_trap_c` treats
   any `SYS` as fatal (report + halt) and **never lets it through silently** — letting
   it through is a data race, and a loud stop is the only honest answer;
2. **Only READY tasks may be migrated**: migrating `RUNNING` needs an insertion point
   in the source core's switch path, and migrating `WAIT`/`DELAY` breaks wait
   semantics; both are rejected with `-3`;
3. **Secondary ticks do not advance the global tick**: otherwise the delay list and
   time base would run twice;
4. **Migration is "request + poll each tick"**: worst-case latency one tick (500 µs).
   Scheduling directly inside the IPI would risk re-entrancy between the IPI and the
   timer paths.

Ownership uses the module-private `s_owner[]` rather than a new TCB field: the TCB is
layout-sensitive, and adding a field would change sizes in the default (off) tier,
which directly conflicts with "zero change when off".

#### 9.8.3 Landing points (five)

| File | Change |
|---|---|
| `kernelsrc/src/arkrtos_smp_sched.c` / `include/arkrtos_smp_sched.h` | New module (empty translation unit when off) |
| `kernelsrc/src/arkrtos_smp.c` | `secondary_main()` calls `arkrtos_smp_sched_enter(cpu)` when on |
| `kernelsrc/src/arkrtos_task.c` | `poll()` in the tick body; `ready_rebuild`, `sched_check` (two loops) and the linear best-task scan skip tasks owned by another core |
| `kernelsrc/port/loongarch/la64/arkrtos_port.c` | `la_smp_trap_c()`: timer → clear TICLR + tick + swap frame; IPI → clear pending + default handler; `SYS` and anything else → fatal |
| `kernelsrc/port/loongarch/la64/arkrtos_context.S` | when on, `la_smp_trap_entry` hands the frame and `CSR.TID` to `la_smp_trap_c` and resumes from the frame it returns |

The third point deserves its own sentence: a migrated task is still `READY` (meaning
"runnable"). Without the skips, one migration would make `schedcheck` report an
inconsistency and make `ready_rebuild` re-link the task onto CPU0's ready list — two
cores touching the same frame.

#### 9.8.4 Readings

On tier: `EXTRA_CFLAGS="-DARKRTOS_USE_SMP=1 -DARKRTOS_CPU_NUM=2 -DARKRTOS_USE_SMP_SCHED=1"`,
`qemu-system-loongarch64 -machine virt -smp 2 -kernel ark_qemu_la64.elf -nographic`:

```
[smp] cores=2 mask=0x00000003 sent=1 ipi1=5 result=ok
[sched] to cpu1 rc=0
[sched] r=1 cur1=0x00000004 q=1 sw=1 in=1 out=0 t=2042 owned=1 loops=+4452
[sched] r=2 cur1=0x00000004 q=1 sw=1 in=1 out=0 t=4054 owned=1 loops=+3693
[sched] r=3 cur1=0x00000004 q=1 sw=1 in=1 out=0 t=6058 owned=1 loops=+3184
[sched] back rc=0
[sched] r=4 cur1=0xffffffff q=0 sw=2 in=1 out=1 t=8062 owned=0 loops=+3395
[sched] r=5 cur1=0xffffffff q=0 sw=2 in=1 out=1 t=10066 owned=0 loops=+4760
[sched] r=6 cur1=0xffffffff q=0 sw=2 in=1 out=1 t=12092 owned=0 loops=+4056
```

How to read it: `cur1=0x4` is the task id (`s_id_w`); `q=1` means it is still in the
queue (a switched-out task is pushed back to the tail); `owned=1` means the private
ownership table says the secondary core owns it. `loops` grows by three thousand-plus
every 2 s, which means the task **is actually executing on the secondary core** rather
than "linked but never run". After `back rc=0`, `cur1=0xffffffff`, `q=0`, `out=1`
(hand-back counter) and `owned=0`: the secondary core is idle again. All pre-existing
functionality is unchanged: `[A]/[B]` ticks with `svc_ok`, `[FS] PASS`, `exec rc=0`,
`[MOD] ld rc=0`, both tamper checks, the expected `[STK] task 4` stack-guard demo, and
the shell.

**2026-12-06 re-check (same switches, rebuilt on HEAD)**: the readings still hold, and both
tiers were captured this time as evidence that the secondary core really runs tasks:

```
[smp] cores=2 mask=0x00000003 sent=1 ipi1=5 result=ok
[smp] ping ipi0=2 self=1 back1=1 result=ok
[smp] pg cpu1 on=1 rc=0 look=1
[sched] to cpu1 rc=0
[sched] r=1 cur1=0x00000006 q=1 sw=3 in=2 out=1 t=2354 owned=1 loops=+5528
[sched] r=2 cur1=0x00000006 q=1 sw=3 in=2 out=1 t=4406 owned=1 loops=+17069
[sched] back rc=0
[sched] r=4 cur1=0xffffffff q=0 sw=4 in=2 out=2 t=8504 owned=0 loops=+8620
```

Command: `make -f example/qemu_loongarch64/Makefile BUILD=build/qemu_la64_sched
EXTRA_CFLAGS="-DARKRTOS_USE_SMP=1 -DARKRTOS_CPU_NUM=2 -DARKRTOS_USE_SMP_SCHED=1"`, then
`qemu-system-loongarch64 -M virt -m 128M -smp 2 -nographic -display none
-serial file:build/_sched_run.txt -kernel build/qemu_la64_sched/ark_qemu_la64.elf`.
`loops` grows by 5,000-17,000 per round while `owned=1`, so the task really executes on the
secondary core. This note is here to correct the earlier inference that "the secondary run
queue has never actually run a task" — that came from misreading **the QEMU reset entry living
in pflash firmware** as "the secondary core never reaches our code". What is actually missing
is a user-side migration entry (no `sched_setaffinity`) and the ability of a secondary core to
take SVCs (`la_smp_trap_c()` makes any SYS fatal, and a user thread necessarily issues them) —
not a carrier, and not the address space either: a secondary core installs the space window
itself before switching to a task (R3) and cross-core invalidation plus ack landed as R4, both
measured in sections 9.12 / 9.13 of this page.

#### 9.8.5 A reading defect found and fixed in this round: idle→idle counted as a switch

In the first run, `sw` jumped from 8 to 1010 → 2011 → 3011 after the task was handed
back and the secondary core was purely idle, which looks like "switching wildly every
tick". Root cause: the switch function unconditionally incremented `s_switch_cnt[cpu]`
at the end; every idle tick entered the switch path and picked idle again, counting a
switch with no task change.

The fix is an early return after the "pick next" step: when `handed == 0` and both
`next` and `cur` are NIL, the frame was already saved into `s_idle_sp[cpu]`, so return
it in place without counting. Restricting it to `handed == 0` matters: on the hand-back
path `cur` has just become NIL, but `frame` belongs to the task being handed back, so
that path must fall through to the `else` branch and fetch `s_idle_sp`. After the fix
the readings are `sw=1` (switched into the task) → `sw=2` (switched back to idle after
the hand-back) and stop growing; every other reading is unchanged.

#### 9.8.6 Zero change in the default tier (two independent pieces of evidence)

1. In the default tier `arkrtos_smp_sched.o` has `text/data/bss` all zero (`elf-size`),
   i.e. the new file contributes no allocatable content when the switch is off;
2. Compared against the baseline (`58ab9d6`) built the same way in a separate
   worktree, an instruction-by-instruction disassembly diff (mnemonic + operands +
   relocation names) over `arkrtos_task.o` (11072 lines), `arkrtos_port.o` (5323),
   `arkrtos_context.o` (338) and `main.o` (3487) shows **exactly two differences**,
   both `ori $r6,$r0,0x<line>` — the `__LINE__` constants fed to log calls (the source
   file moved 34 lines because of this round's insertions). Instruction streams,
   symbol sets and section sizes are identical. The linked image (`objcopy -O binary`,
   31 462 512 B) differs in 3 bytes, all inside that same function and both `ori`
   constants.

**Do not read this as "the default image is byte-identical"**: those two log line
numbers did change; that is recorded honestly.

#### 9.8.7 Verdict and four things this is not

Verdict: **`smp_amp_sched_ok_on_qemu`** — on LA64 / QEMU `-smp 2` a task can be
migrated to the secondary core, really runs there (`loops` grows), and can be taken
back by CPU0, with all pre-existing functionality unchanged; the RV32 side and real
hardware are **unverified**.

1. **This is not "symmetric multi-core scheduling"**: the global scheduler is still a
   single-core copy, there is no automatic load balancing, tasks must be migrated
   explicitly by the caller, and tasks on the secondary core must not call kernel APIs.
2. **`loops=+4452` is not "two cores computing in parallel"**: a task runs on exactly
   one core at a time; migration moves it, it does not duplicate it. `owned=1` on the
   secondary side and the `owned_by_other()` skips on the CPU0 side are two faces of
   the same fact.
3. **`sw=1/2` is not a scheduler-performance reading**: it counts switches on the
   secondary core, measured from the moment that core entered its scheduling domain.
4. **This is not "works on real hardware"**: the timer/IPI decoding in `la_smp_trap_c`
   depends on QEMU's `ESTAT` encoding and `TICLR` semantics, and the IOCSR mailbox byte
   masks come from QEMU 9.2.3 sources; real firmware and silicon are unverified.

### 9.9 ⑤ AMP automatic load balancing (2026-11-23, QEMU LA64 `-smp 2` executed)

#### 9.9.1 Where it sits: a policy layer on top of ④, scheduler untouched

④ left "who moves, and when" to the caller. ⑤ automates only the **decision**: if a
secondary core is idle, move one candidate over; if a secondary core has two queued and
CPU0 has zero ready tasks, pull one back. The global scheduler is still **not touched by
a single line**, and a task on a secondary core still may not call kernel APIs — what is
avoided is not a lock, it is the situation "two paths mutate the same state". So this is
not symmetric multiprocessing; it is a load-balancing policy over AMP.

#### 9.9.2 Switch and dependencies

`ARKRTOS_USE_SMP_BALANCE` (default 0), with two `#error`s in `arkrtos_config.h`: it
requires `ARKRTOS_USE_SMP_SCHED==1` and `ARKRTOS_CPU_NUM>=2`. Kconfig has
`config ARKRTOS_USE_SMP_BALANCE` (`depends on ARKRTOS_USE_SMP_SCHED`, default n).

#### 9.9.3 The two rules and why the thresholds are what they are

| Rule | Trigger | Action |
|---|---|---|
| ① move out | that core has `s_qn==0 && s_cur==NIL` **and** CPU0 has >=2 ready tasks | migrate the first READY task in the candidate table to that core |
| ② pull back | CPU0 has 0 ready tasks **and** that core has >=2 queued | pull one back from the tail of that core (`task_back`) |

The `>=2` and `==0 / >=2` thresholds exist to prevent ping-pong: moving out requires CPU0
to have spare work, pulling back requires CPU0 to be truly empty and the secondary core to
be genuinely backlogged. No notion of "balanced" is defined, so the policy never shuffles
tasks back and forth when one is left on each side. The move itself is still ④'s
"request + poll each tick", latency bounded by one tick.

**A task currently running on this core is never migrated**: `task_to` returns `-6` when
idx == current task, and the policy's candidate filter excludes the current task as well.
Same reason as ④'s boundary 2 — a RUNNING migration would need logic inserted at the
source core's switch point; since that is not done, the move is refused outright rather
than "tried and hoped for".

#### 9.9.4 Interfaces

| Interface | Meaning |
|---|---|
| `arkrtos_smp_sched_auto_add(id)` | add to the candidate table (cap `ARKRTOS_SMP_BALANCE_MAX`=4). `-1` table full / `-3` not a valid task |
| `arkrtos_smp_sched_auto_del(id)` | remove from the candidate table (mandatory at teardown, otherwise the policy keeps moving it) |
| `arkrtos_smp_sched_auto_count()` | number of live entries |
| `arkrtos_smp_sched_balance_stat(out[4])` | `out[0..3]` = automatic moves out / automatic pulls back / secondary idle with nothing to move / policy ticks |

The candidate table **must be filled in explicitly by the caller** — there is no "guess
who should move" capability: a wrong guess means a task ends up on a core it does not
belong on, with no reading able to prove the guess wrong.

#### 9.9.5 Measurements

`EXTRA_CFLAGS` adds `-DARKRTOS_USE_SMP=1 -DARKRTOS_CPU_NUM=2 -DARKRTOS_USE_SMP_SCHED=1 -DARKRTOS_USE_SMP_BALANCE=1`,
then `qemu-system-loongarch64 -machine virt -smp 2 -kernel ark_qemu_la64.elf -nographic`
for 25 s:

```
[bal] id1=7 id2=8
[bal] add b1 rc=0
[bal] add b2 rc=0 n=2
[bal] r=1 out=1 back=0 idle=0 tick=1003 cur1=6 q1=1 b1=+2925 c1=1 b2=+2919 c2=0
[bal] r=2 out=1 back=0 idle=0 tick=2004 cur1=6 q1=1 b1=+2894 c1=1 b2=+2841 c2=0
[bal] r=3 out=1 back=0 idle=0 tick=3004 cur1=6 q1=1 b1=+2975 c1=1 b2=+2966 c2=0
[bal] r=4 out=1 back=0 idle=0 tick=4004 cur1=6 q1=1 b1=+3029 c1=1 b2=+3022 c2=0
[bal] r=5 out=1 back=0 idle=0 tick=5004 cur1=6 q1=1 b1=+2956 c1=1 b2=+2952 c2=0
[bal] r=6 out=1 back=0 idle=0 tick=6004 cur1=6 q1=1 b1=+2923 c1=1 b2=+2917 c2=0
[bal] park b1=7 b2=8 done
```

All four criteria hold:

1. `out=1` while `tick` climbs from 1003 to 6004 — **the move was made by the policy
   itself**; `back=0` because CPU0 was never truly empty, not because the pull-back path
   is broken (do not read this backwards);
2. `cur1=6` (= id1-1) and `c1=1` show the secondary core runs b1; `c2=0` shows b2 stayed
   on CPU0;
3. both counters rise **together** by roughly 2900-3030 per 200 ticks — the two cores run
   in parallel, and equal priority lets the one left on CPU0 still get slices (a lower
   priority would be starved by same-core busy-waiters; hit this round, see 9.9.6);
4. after `[bal] park b1=7 b2=8 done` the workers sit in `wfi` and the image's original
   `[A]/[B]` periodic tasks keep printing normally (`svc_ok`).

#### 9.9.6 Mutual exclusion with ④'s manual demo (a real problem hit this round)

The first version built both demos at once; the reading was `out=0` (never migrated) and
`cur1=6` was permanently the manual demo's `task_w` (id 7) — **the two demos fought over
the same secondary core**: the manual one took it first, so the balancing policy saw "not
idle" and never acted. The policy was not wrong; two demos were competing for one
resource.

So in BALANCE builds the manual SMP demo is gated off in three places via
`(ARKRTOS_USE_SMP_BALANCE != 1)` (block header, registration block, `task_to` block, plus
the `s_stack_chk` declaration that only served it). The manual demo's reading is re-run in
a `SMP_SCHED=1`-only image and matches §9.8.4 (`to cpu1 rc=0` → secondary progresses →
`back rc=0` → `cur1=0xffffffff`) — **what was switched off is the demo, not the
capability**.

A worker cannot exit at teardown: task exit goes through the kernel scheduler and a task
on a secondary core must not take that path. So `park` does "remove from the candidate
table → drop priority to 200 (same as idle) → re-link to the ready chain only if not owned
by someone else", and the worker body parks in `wfi` after `s_bal_stop`, never returning.

#### 9.9.7 A pre-existing defect fixed along the way: a task function returning jumps to 0

The first demo run produced `ecode=0x0d (INE) era=0`: `task_bal_chk` returned after six
rounds, the entry frame's `ra` was 0, and `ret` jumped to address 0. **This was not
introduced by balancing** — a `SMP_SCHED=1`-only reference image crashed the same way.

Fix: add `arkrtos_task_entry_return()` (`arkrtos_task.c`) which logs
`task <id> entry returned -> auto exit`, then `arkrtos_task_kill_internal()`, then spins in
`wfi`; LA64 and RV32 `arkrtos_port_stack_init` point the entry frame's `RA` at it. The
criterion is a real run showing `task 9 entry returned -> auto exit` with no `FATAL`.
**LA64 executed; RV32 compiles only, not executed.**

#### 9.9.8 Zero change in the default build

`ARKRTOS_USE_SMP_BALANCE` defaults to 0: all new state (candidate table, four counters)
sits inside `#if` in `arkrtos_smp_sched.c`, the demo inside `#if` in `main.c`, and the
default build's `arkrtos_smp_sched.o` is still an empty translation unit. pin Y in
`tools/smp_gate.py` pins symbol by symbol with `objdump -t` that "the BALANCE=1 object
defines all four contract symbols / the BALANCE=0 object defines none", and actually
compiles two bad configurations to prove the `#error`s fire while the good one builds.
`build/la64_def_chk` (default build, 20 s): 0 `FATAL`, no `[bal]`/`[sched]` output at all.

#### 9.9.9 Verdict and three forbidden readings

Verdict: **`smp_amp_balance_ok_on_qemu`** — on LA64 / QEMU `-smp 2`, the policy moves a
task out by itself when a secondary core is idle, both cores advance their own counters in
parallel, and teardown stops cleanly and hands CPU0 back; the default build and the
④-only build are both unchanged. RV32 and real hardware **unverified**.

1. **Must not be read as "symmetric multiprocessing / general load balancing"**: no global
   clock sync, the secondary core may not enter the kernel, no TLB shootdown; the candidate
   table is filled in by hand and the policy acts only at two extremes ("secondary idle"
   and "CPU0 truly empty"), never in between. Two tasks is a self-check, not a statement of
   a capability ceiling.
2. **Must not read `b1=+2925 / b2=+2919` as "speedup from balancing"**: it is the reading
   of "two tasks, one per core", with no same-shape single-core control, so it is not
   speedup evidence.
3. **Must not be read as board-ready**: secondary bring-up, IPI and the IOCSR mailbox all
   go through QEMU 9.2.3's model; real firmware and hardware are unverified.

### 9.10 ⑥ Main-core IPI receive path (R1, 2026-11-23, QEMU LA64 `-smp 2` executed)

#### 9.10.1 The gap: the dispatch table has no such vector

Until now `arkrtos_port_send_ipi(0)` returned -1 with an explicit reason: **the main core has no
IPI handling path**. Concretely, the INT branch of `la_trap_c()` only recognises the timer bit of
`ESTAT.IS`; every other interrupt falls through to `arkrtos_port_fatal_report()` and halts. So
"send an IPI to the main core" was never a question of delivery — it was that delivery would turn
into a fatal stop.

This is R1 of [SMP symmetric scheduling and TLB shootdown: design ruling](SMP对称调度与TLB-shootdown-设计裁定.en.md)
§5.3, and the fix §5.4 fixes as the minimal first step: it touches neither paging nor scheduling,
so it is the only piece that can ship alone.

#### 9.10.2 Four changes; miss one and the path does not exist

| # | Change | Why it is mandatory |
|---|---|---|
| 1 | Pend-clearing collapses into `la_ipi_clear_pending()` (read `STATUS 0x1000` -> write `CLEAR 0x100C`) | The sequence only existed in the scheduler-split secondary path; without clearing, `ertn` re-enters immediately = interrupt storm |
| 2 | `la_trap_c()` gains `else if((estat & LA_ESTAT_IS_IPI) != 0u)` after the timer branch, **clears first and then** calls `arkrtos_smp_ipi_handler()`, **never touches `s_switch_pending`** | Reversed order is the storm above; touching `s_switch_pending` would misread "an IPI arrived" as "switch tasks" |
| 3 | `arkrtos_port_irq_init()` writes `CORE_EN = 0xfff` (IOCSR `0x1004`) and sets `ECFG.LIE[12]` under `#if SMP` | QEMU's loongson-ipi **only raises the interrupt when this core's `CORE_EN` selects that vector**; a pending bit alone never enters. `ECFG.LIE` off means the same |
| 4 | `arkrtos_port_send_ipi()` no longer refuses core 0 (out of range still returns -1) | The old refusal reason (no main-core path) no longer exists |

The vector number stays 1 as elsewhere in the repo (`IPI_SEND` carries `(target << 16) | vector`).
**Two IPIs on the same vector back to back get merged by QEMU**, so the caller is strictly
"send one, wait for it" — the counter can never be used as a bandwidth measurement.

**Back-receipt** (no new switch; everything under `ARKRTOS_USE_SMP`): `arkrtos_smp_cpu_t` gains
`ipi_back` / `ipi_back_req`; `arkrtos_smp_ping_main(cpu)` registers the request before sending, and
the default `arkrtos_smp_ipi_handler()` on a secondary core answers CPU0 once, bumps `ipi_back` and
consumes the request. A core that is offline or a send that fails withdraws the request (no
dangling registration). **One-shot receipt, not a heartbeat** — a heartbeat would make `ipi_count`
a function of time, and then the number stops being evidence that this path works.

**RV32 stays untouched on purpose**: there CPU0's `msip` is the PendSV pend bit, so mixing IPIs and
the handler into it would scramble the semantics (`arkrtos_port_send_ipi(0)` still refuses on RV32,
with the reason in a comment).

#### 9.10.3 Zero change in the default build (measured, not assumed)

Same machine, same toolchain, default build (no `EXTRA_CFLAGS`), built twice: once from a clean
`d7ab1c1` checkout (`git worktree`), once with these changes.

| | text | data | bss |
|---|---|---|---|
| `d7ab1c1` default | 449888 | 456 | 5128740 |
| default with R1 | 449888 | 456 | 5128740 |

Section by section, all 12 loadable sections are equal; only `.debug_info` / `.debug_line` /
`.debug_str` differ by 1-12 bytes (the two build directory names have different lengths, and the
paths land in the `-g` info). I.e. **code and data are unchanged**; the 24-byte file-size delta is
entirely debug sections.

#### 9.10.4 Measured readings

SMP-only build (`-DARKRTOS_USE_SMP=1 -DARKRTOS_CPU_NUM=2`), `-smp 2`, 25 s:

```
[smp] cores=2 mask=0x00000003 sent=1 ipi1=5 result=ok
[smp] ping ipi0=2 self=1 back1=1 result=ok
```

- `ipi0=2`: one is CPU0 pinging itself (`self=1` says that one really came back), one is the
  secondary's registered back-ping;
- `back1=1`: the secondary's handler really answered, once (a second IPI in the same image answers
  nothing — see the host test);
- `ipi1=5` on the line above is the pre-existing secondary-side reading, unchanged.

SMP_SCHED + BALANCE build (`+ -DARKRTOS_USE_SMP_SCHED=1 -DARKRTOS_USE_SMP_BALANCE=1`), both paths
in one image, neither disturbing the other:

```
[smp] ping ipi0=2 self=1 back1=1 result=ok
[bal] r=1 out=2 back=1 idle=0 tick=1004 cur1=7 q1=1 b1=+2665 c1=0 b2=+2688 c2=1
...
[bal] park b1=7 b2=8 done
```

**Command-line trap hit this round**: `-nographic` together with `-display none` puts the monitor on
stdio and QEMU never exits on its own (`rc=124`), while `-serial file:<log>` still writes normally.
Use `-monitor none`, or wrap the call in `timeout` (these readings used the latter).

#### 9.10.5 Gates

- `tools/smp_gate.py` gains **pin R1**: four markers checked one by one, **each with a mutation
  self-check** (delete it from `port.c` and the marker check must report the loss). The first marker
  is `else if((estat & LA_ESTAT_IS_IPI) != 0u)` rather than `LA_ESTAT_IS_IPI`: the first version was
  too loose and the self-check immediately caught it (removing the dispatch branch still passed
  because the `#define` matched), so the marker was narrowed to the branch itself. Plus: really
  compile SMP=1 / SMP=0 objects and assert with `nm` that `la_ipi_clear_pending` exists only in the
  ON object; and the fixture (`example/qemu_loongarch64/main.c`) must actually call
  `arkrtos_smp_ping_self_test()`.
- `kernelsrc/tests/test_smp_host.c` section 10, about 20 assertions: `ping_main` refuses CPU0,
  out-of-range ids and offline cores; a refusal never reaches the port layer and leaves no dangling
  request; an online core gets exactly one send addressed to it; the secondary handler answers CPU0
  once and consumes the request; a second IPI without a request answers nothing; CPU0 never pings
  itself even when a request is set. Reading: `SMP-HOST OK (66 checks)`.
- Coverage: `arkrtos_smp` rises from 89.19% to **90.11%** (baseline untouched).

#### 9.10.6 Verdict and three forbidden readings

Verdict: **`r1_main_core_ipi_ok_on_qemu`** — on LA64 / QEMU `-smp 2` the main core receives IPIs
and accounts for them honestly (self-ping and secondary receipt both have readings in the same
image); the default build's code and data sections are unchanged item by item; RV32 untouched.
**Real hardware unverified.**

1. **Must not be read as "TLB shootdown is available"**: R1 is only the first item of §5.3. R2
   (secondary paging), R3 (real cross-core shared-VA caller), R4 (invalidation receipt) and R5
   (silicon) are all still open; shootdown is still not implemented.
2. **Must not be read as "symmetric multiprocessing / secondaries may enter the kernel"**: an SVC on
   a secondary is still a fatal stop, and there is still exactly one global scheduler.
3. **Must not read `ipi0=2` as "IPIs are lossless" or as bandwidth**: back-to-back IPIs on one vector
   are merged by the model and the code waits after each send; the number only proves "this one
   arrived and was answered", nothing about throughput.

### 9.11 (7) Secondary cores enable paging (R2, 2026-11-23, QEMU LA64 `-smp 2` executed)

#### 9.11.1 The gap: secondary cores run identity-mapped, not "cannot use a TLB"

A secondary core stays in `CRMD.DA=1` identity mode (`arkrtos_smp_secondary_main()` only does the ping
acknowledgement and the AMP run queue), so the addresses it sees have nothing to do with the primary's
mapping view. The moment it touches an app window VA, or executes an instruction that needs a refill on
its own core, "the secondary TLB is empty" turns into a fault.

So R2 is not "call `arkrtos_port_paging_enable()` on the secondary": that path takes another 2 MB from the
frame pool for space 0 and installs 256 page-level window entries - that is the **primary's** app address
space, and copying it would put two machines in the same house. (Cross-core shared VA is R3.)

#### 9.11.2 Approach: replay the snapshot of "the static entries the primary installed"

| # | Change | Why it is required |
|---|---|---|
| 1 | `la_tlb_fill()` and `la_tlb_write()` each record one snapshot at their end (`la_pg_snap_add()`, **exactly 2 sites**) | static entries only pass through these two writers; missing one leaves an entry out of the snapshot |
| 2 | `s_pg_snap_on` is on only inside the static part of `la_mmu_fill_static()`; `la_pg_boot_map()`'s 256 page-level window entries are excluded (off/on around it) | otherwise the 8-entry cap is blown immediately, and those 256 entries belong to the primary's window |
| 3 | Cap 8 entries; overflow **sets `s_pg_snap_overflow` instead of silently dropping** | silently dropping means the secondary has one mapping fewer while reporting success - a false green |
| 4 | `arkrtos_port_paging_enable_secondary()`: write `ASID=0` / `STLBPS=12` / `invtlb 0` -> replay each snapshot entry with `la_tlb_write()` -> write `TLBRENTRY` -> DA->PG | those CSRs and `CRMD` are **per-core**; the primary having written them does not help the secondary |
| 5 | Read back and self-verify immediately: `arkrtos_port_paging_lookup((unsigned long)&s_pg_snap_n, ...)` + `la_pg_identity_ok()`, return -3 on mismatch | "paging is on" and "addresses still resolve after it is on" are different claims; only the latter proves the core keeps running |

The snapshot is exactly the 5 entries `la_mmu_fill_static()` installs: kernel `0x00000000` PS=22 @MTLB+0,
kernel `0x00800000` PS=22 @MTLB+1, console UART `0x1fe00000` PS=12 @STLB way7, the app UART alias
PS=12 @STLB way6, and the frame pool `ARKRTOS_QEMU_FRAME_BASE` PS=22 @MTLB+11. Runtime entries
(dynamic aliases, per-space windows) are **not** snapshotted.

To keep the snapshot limited to the static part, `la_mmu_init()` is split into three pieces:
`la_mmu_fill_static()` (the original body), `la_mmu_enable_paging()` (clear DA, set PG, `ibar 0`) and
`la_mmu_init()` (arm the snapshot state -> install static entries -> disarm -> write
`TLBRENTRY=&tlb_refill_entry` -> enable paging). Behaviour is identical to before the split.

#### 9.11.3 One 8 KB refill stack per core

The `la_refill_c` entry in `.S` saves 30 GPRs on a **static** stack. When both cores refill at once a
single 256-byte frame would overwrite the other core's saved state (and `ertn` would jump to an address
computed by the other core). The secondary therefore gets its own entry `tlb_refill_entry_secondary`
and its own 8 KB stack (`la_refill_stack_sec_bottom/top`); `TLBRENTRY` points per core.

The DEMAND fallback branch used to hard-code `la.abs $sp, la_refill_stack_top`; it is now
`addi.d $sp, $r21, 0` (`$r21` is this core's frame base), otherwise the fallback on a secondary would
build its frame on the primary's stack.

#### 9.11.4 Two wrong predicates: both were "wrong reading", not "wrong function"

First cut (`on=0 rc=-3`): the read-back compared against `va & ~0xFFF`. `arkrtos_port_paging_lookup()`
returns the **page base PPN**; with PS=22 that is a 4 MB aligned value, never equal to `va & ~0xFFF` -
a false failure.

Second cut (`rc=-3` persisted; printing `hit/ppn/ps` showed `hit=1 ppn=0x00000000 ps=22`): lookup reads
only **TLBELO0 (even page)**, one entry covers a page pair. `&arkrtos_smp_cpu[cpu]` lives in kernel `.bss`
(4.9 MB, crossing the 4 MB boundary) and lands on an **odd** page, so the expected value needs one page
size added:

```
(ppn + (va & (1UL << ps))) == (va & ~((1UL << ps) - 1))
```

This is factored into `la_pg_identity_ok()` and used by both the port self-check and the independent
read-back in `smp.c`. It is also why the caller repeats the lookup with a kernel `.bss` address and
unconditionally stores `hit/ppn/ps` into the status block: `rc=-3` and "never enabled" must be
distinguishable, and readings are the only way to distinguish them.

#### 9.11.5 Failure does not park the core

Return codes of `arkrtos_port_paging_enable_secondary()`: `0` success, `-1` no snapshot, `-2` snapshot
overflow, `-3` read-back mismatch. On failure the secondary keeps spinning with DA=1 and is **not parked**:
parking would disguise "paging not enabled" as "core did not come up", which are two different faults.
The primary's self test reads `pg_rc` and reports `result=FAIL(secondary paging)`.

#### 9.11.6 Default build unchanged (measured, not inferred)

No new switch: everything sits under the existing `ARKRTOS_USE_SMP` (default 0). Same machine, same
toolchain, two builds:

| | text | data | bss |
|---|---|---|---|
| `4cbf8d4` default build | 449888 | 456 | 5128740 |
| default build with R2 | 449888 | 456 | 5128740 |

`nm` shows **no** symbols matching `pg_snap` / `enable_secondary` / `refill_entry_secondary` /
`refill_stack_sec`.

#### 9.11.7 Readings

SMP build (`-DARKRTOS_USE_SMP=1 -DARKRTOS_CPU_NUM=2`), `-smp 2`:

```
[smp] cores=2 mask=0x00000003 sent=1 ipi1=5 result=ok
[smp] ping ipi0=2 self=1 back1=1 result=ok
[smp] pg cpu1 on=1 rc=0 look=1
[smp] pg result=ok
```

`on=1` is written only after the port-level self-verify passed; `look=1` means the secondary looked up
`&arkrtos_smp_cpu[1]` (a kernel `.bss` address) itself and got an identity mapping matching the VA;
`rc=0` (0xFFFFFFFF would mean "not reported").

#### 9.11.8 Gate

`tools/smp_gate.py` gains **pin R2**: five markers (the `la_pg_snap_add` definition, the overflow flag,
the off/on around `la_pg_boot_map()`, `TLBRENTRY` repointed to the secondary entry, the
`la_pg_identity_ok` definition), each with its own mutation self-check; the snapshot call sites must be
**exactly 2** (removing one makes it 1 and fails); real SMP=1 / SMP=0 objects, with `nm` asserting
`arkrtos_port_paging_enable_secondary` exists only in the ON build; `context.S` assembled in both modes -
the ON object must contain `<tlb_refill_entry_secondary>:` and reference `la_refill_stack_sec_top`, and
after swapping **all three** references of that symbol (`$r21` load, `$sp` load, `.globl`/label
definition) the symbol must disappear from the object; the OFF object must contain neither symbol; and
the fixture must actually call the secondary paging self test and print `[smp] pg cpu`.

The first version of that mutation was a false failure: it only swapped `la.abs $r21,
la_refill_stack_sec_top`, while the secondary entry's `la.abs $sp` and the `.bss` label still referenced
the symbol, so the symbol stayed in the object and the self-check reported that the pin did not point at
it. Kept here because it is exactly why the mutation must swap the definitions too.

#### 9.11.9 Verdict and three forbidden readings

Verdict: **`r2_secondary_paging_ok_on_qemu`** - on LA64 / QEMU `-smp 2` a secondary core enables paging
itself (per-core CSRs), replays the primary's static mapping snapshot, and looks up an identity TLB
entry using a kernel `.bss` address; the default build keeps identical text/data/bss and no new symbols.
**Not verified on real hardware.**

1. **Not "cross-core shared VA exists"**: what the two cores share is the same **static** snapshot, not
   the same app window. R3 requires a real non-demo caller (a user-mode task migrated by `task_to` with
   both cores touching the same window VA) - none of it is done.
2. **Not "TLB shootdown exists"**: R4 has no receipt and no invalidation protocol. R2 only gives the
   secondary entries of its own; shootdown needs entries of someone else's to invalidate.
3. **`look=1` is not "mappings are coherent"**: it only says that one identity mapping resolves on this
   core. The snapshot is the primary's view at that instant; entries installed later at runtime are
   invisible to the secondary - which is precisely what R3/R4 must solve.

### 9.12 (8) Cross-core shared VA (R3, 2026-11-23, QEMU LA64 `-smp 2` executed)

#### 9.12.1 The gap: the window is per-core drifting state, and R2 shares only a static snapshot

After R2 a secondary core has its own TLB and can run kernel code, but the app window it sees is only the
handful of static entries the primary installed at `la_mmu_init()`. The 2 MB app window at `0x02000000`
(page-level window build) is made of 256 page entries whose **physical landing place is decided by "which
space is installed right now"** - per-core state that drifts on every task switch. The secondary never
installed it, so:

- when a user task's stack/frame lives in window VA, the secondary restores it against an empty window and
  the very first `ld.d` takes a refill fault;
- even if it happened to install once, once the two cores drift to different spaces "the same VA" means two
  different physical memories - that is two machines talking past each other, not sharing.

R3 has exactly one claim to prove: **the same window VA translates to the same physical frame on both
cores**. That needs three things: the secondary installs the window itself before switching to a user task;
frame privilege is decided from the frame's own return address; and the task-registration write lands in its
own space's physical page.

#### 9.12.2 Approach: four port pieces, a per-core prepare stack in sched, frame rebuild on bind

| # | Change | Why it is required |
|---|---|---|
| 1 | `arkrtos_port_paging_install_space_window(space)`: `la_pg_drop_window()` then `la_pg_install_space(space)`; in the ASID build write `CSR.ASID` and **do not restore it**; finish with a read-back of the first and last entry pair by index | the previous task may belong to another space; stale entries on the same VA translate straight into someone else's frame. And `ertn` follows immediately, so restoring ASID would refill on the user code at once |
| 2 | that function **does not touch** `s_pg_app_space` | that is the primary's switching bookkeeping; the secondary has its own view, and rewriting it to the secondary's current space would corrupt the primary's next switch decision |
| 3 | `arkrtos_port_paging_va_in_window(va,len)`: returns 1 only when the whole range lies in `[LA_WIN_VA, +2 MB)` | "do we need to install the window" is decided by **address**, not privilege: a privileged task whose stack sits in the window translates every push through it |
| 4 | `la_frame_priv_auto(f, want_user)`: intersect `want_user` with "does the frame's ERA lie in app window VA" and write `PRMD.PPLV` | a user task switched out inside a syscall has a frame saved from kernel mode; forcing PLV3 makes it fetch kernel code at PLV3 -> PPI loop |
| 5 | `arkrtos_smp_sched.c`: per-core `s_pend_space/s_pend_priv`, `sms_plan_prepare()` (decide on switch-out), `arkrtos_smp_sched_prepare()` (apply before restore, three steps in order: install window -> set privilege -> clear request), and `arkrtos_smp_trap_stacks[CPU_NUM][4096] aligned(16)` | the decision can only be made on **switch-out** (only then is `next` known); application can only happen **before restore** (only then must the window change); and the frame itself may live in the new space's pages, so the order cannot be swapped |
| 6 | `arkrtos_context.S` secondary entry: move to this core's static stack, then `bl arkrtos_smp_sched_prepare` | at that moment `sp` still points at the interrupted task's stack (possibly inside the old window); writing the stack in place would overwrite someone else's frame |
| 7 | `arkrtos_paging_bind_task()`: after a successful bind, call `arkrtos_port_paging_relocate_frame()` to rebuild the initial frame inside the target space, the whole block under `((SMP==1)&&(PRIV==1))` | registration writes the initial frame at `stack_top` directly; if that stack is in window VA while another space is installed, the write lands in the wrong physical page and the restored ERA/PRMD are zeros from the pool |
| 8 | `relocate_frame` writes straight through the **frame-pool physical address** (`pa = space frame base + (va - LA_WIN_VA)`); no window install, no ASID swap, no `s_pg_app_space` touch | the frame pool has a PS=22 identity mapping, so one word-wise write is enough; the "install window, write by VA" route costs 768 TLB operations just to write 264 bytes |

`sms_plan_prepare()` decisions, in order, first match returns:

1. `next < 0` (idle): `pending_priv=1`, window untouched - idle runs identity-mapped;
2. `next` is a privileged task: `pending_priv=1`; if its **stack is not in the window**, return at once
   (kernel tasks keep the window as it was); if the **stack is in the window** (the new R3 case), install
   its bound space;
3. `next` is a user task: `pending_priv=0`, install its bound space.

A window already holding that space is skipped (a request is recorded only when `sp != s_win_space[cpu]`).
This step is per-core and needs no cross-core lock: a core's switch path only writes that core's fields.
Application (`arkrtos_smp_sched_prepare`) is also three steps in fixed order: install the window (the frame
may live in the new space's pages), set `PRMD.PPLV`, then clear the request (consumed exactly once, never
left over for the next restore).

#### 9.12.3 Failure codes: "not installed" and "installed but wrong" are reported separately

`arkrtos_port_paging_install_space_window()`: `0` ok, `-1` space out of range, `-2` this build has no
page-level window (a static PS=20 window is identity-mapped and already present in the secondary's
snapshot), `-3` frame pool refused (the space has not got its 2 MB yet), `-4` demand build unsupported (the
secondary fault path is not verified, so it does not pretend to run), `-5` read-back mismatch on the first
and last entry pair.

On failure `arkrtos_smp_sched_prepare()` **resets** `s_win_space[cpu]` to `0xFFFFFFFF` rather than keeping
the stale value, and `[shva] win inst/rc/space` prints "how many installs / last return code / which space
is installed" verbatim. The next user task on the secondary will then fault on its first fetch, and the
readout reports FAIL honestly - nothing here pretends success.

`arkrtos_smp_sched_win_stat(out)` returns `[0]=installs`, `[1]=rc`, `[2]=space`, and **calls
`sms_lazy_init()` before its first read**: without it `s_win_space` is still `.bss` zero and reports "the
window holds space 0, zero installs" - an authoritative-looking wrong answer.

#### 9.12.4 Eight lessons measured the hard way

1. **The window is per-core drifting state, so kernel accesses must be paired inside a critical section.**
   Once the observer blocks in `wait_internal`, another user task can swap the window to its own space;
   reading window VA after waking then returns someone else's frame, or traps outright (measured:
   `badv=0x02000808`, exactly the mailbox ACK slot). So every window-VA access is written as
   `ARKRTOS_ENTER_CRITICAL` -> install space 0 -> read/write -> `ARKRTOS_EXIT_CRITICAL`.
2. **Code in `.appprobe` cannot be fetched in the page-level window build.** Where window VA lands is
   decided by the installed space; space 0's window points at its own 2 MB inside the frame pool, not at the
   physical memory QEMU loaded `.appprobe` into. The demo task therefore keeps its code in the kernel
   identity mapping (PLV0) and puts only its **stack and mailbox** in window VA - what is being measured is
   stack/data sharing through the window, not PLV3 protection.
3. **The initial frame must be written through the frame-pool physical address.** Mind the in-page offset:
   the 264 bytes written are exactly `stack_init`'s four slots (`ra/sp/era/prmd`), everything else zero.
4. **One 2 MB window cannot host a hand-made task and the ELF loader at the same time.** The loader's
   segments start at `0x02000000` (6392 bytes) and the user stack grows down from the window top (32 KB),
   so the demo reserves 1 MB in: `[0x02100000,0x02100800)` for the 2 KB task stack and
   `[0x02100800,0x02100810)` for the 4-word mailbox, with the reason written into the comment.
5. **`tlbsrch` and MTLB `tlbrd` read-back are both unusable on QEMU 9.x.** MTLB entries report miss for
   any VA lookup and `tlbrd` reads them as invalid; the same window entry reads back fine and bit-exact
   through a **by-absolute-index** `tlbrd`. Using `tlbsrch` as the mapping self-check yields a stable false
   negative (`activate` used to return `-2` every time and `install_space_window` `-5`). Reading back
   exactly the entry we just wrote tests what install actually did; real silicon supports both, so this is
   not a downgrade. `activate`'s "already in that space, return early" fast path got the same first/last
   entry-pair self-check.
6. **`PRMD.PPLV` must not be written from task attributes alone.** It must be intersected with "does the
   frame's ERA lie in app window VA" (`la_frame_priv_auto` / `arkrtos_port_frame_apply_priv_auto`). With
   attributes alone, a user task switched out inside a syscall returns at PLV3 onto kernel code; PPI does
   not save ERA and `ertn` returns to the same instruction - measured as a whole machine going silent on
   the serial port (`QEMU -d int` caught `pc=0x002203C4 arkrtos_task_wait_internal+0xa4` repeating
   exception 7).
7. **Every restore path must share one privilege function.** The local trap exit (`la_frame_apply_priv`),
   the switch path (`la_switch_prepare`) and the secondary prepare
   (`arkrtos_port_frame_apply_priv_auto`) all go through `la_frame_priv_auto` now; three copies would be
   three different holes.
8. **Demo/test code must not hand-roll CSR critical-section inline assembly.** The hand-written version
   (`csrrd CRMD` + `csrxchg` clearing bit2) kept the mask constant in a callee-saved register across calls
   at `-O2`, and once the mask turned out to be `0x10` (`CRMD.PG`) - so it disabled **paging** instead of
   interrupts, turning any cross-page fetch into PPI and hanging the machine (`-d int` caught `pc=0x24e640`
   repeating exception 7). Use the kernel's `ARKRTOS_ENTER_CRITICAL`: the mask is a local inside the
   function and entry/exit are paired, independent of the caller's register allocation.

9. **`want_user` and `is_priv` mean opposite things, and getting it backwards is silent.**
   The second parameter of `la_frame_priv_auto(f, want_user)` says "should this run as user" (1 = user),
   while `s_next_pplv` is a raw PRMD value (0 = kernel, 3 = user) and `s_pend_priv` stores `is_priv`
   (1 = kernel). All three R3 call sites passed the `is_priv` sense straight through, so **every user task
   was restored at PLV0**: every default-build case went green, the SMP `[shva]` readings went green, and
   even the eight `-smp 2` PASS lines went green while isolation had silently evaporated. What exposed it
   was the `mprotect` case of the `fork` gate - that path branches on `PRMD.PPLV` to decide between
   "kill the task" and "kernel wrote a read-only page = fatal", so it failed 8/8 deterministically (the
   same case passes 2/2 on the R2 commit, and bisecting the R3 diff located it). Fix: convert explicitly at
   all three sites and pin `(s_next_pplv != 0u) ? 1u : 0u` in `tools/paging_gate.py`'s pin K (reverting to
   `==` must fail). The lesson matters more than the defect: **loosening a privilege check never reports
   itself; only a case that must distinguish privilege levels can see it.**

#### 9.12.5 Zero footprint in the default build (with one +144 B, fully explained)

R3 adds no switch; it all sits under the existing `ARKRTOS_USE_SMP` (default 0) + `ARKRTOS_USE_PAGING` +
`ARKRTOS_USE_PRIV`. Same-configuration builds:

| | text | data | bss |
|---|---|---|---|
| R2 baseline (`751b1cc`) | 449888 | 456 | 5128740 |
| default build with R3 | 450032 | 456 | 5128740 |

`text +144 B`; `nm` shows zero R3 symbols (`install_space_window` / `va_in_window` / `relocate_frame` /
`apply_priv_auto` / `smp_sched_prepare` / `win_stat` / `smp_trap_stacks`). The 144 bytes have exactly one
source: `arkrtos_port_paging_activate()`'s self-check moved from a `tlbsrch` version to a by-index
`tlbrd` comparison of the first and last entry pairs (`la_pg_win_entry_ok`) - a **defect fix** (lesson 5),
not new functionality: the default build has always run activate's self-check on every call.

`smp_gate` pins this at the source: the `relocate_frame` call site inside `arkrtos_paging_bind_task()` must
be preceded by the `((SMP==1)&&(PRIV==1))` guard with no `#endif` in between; weakening the guard to
`PAGING` alone must make the same check fail.

#### 9.12.6 Executed readout

SMP build (`-DARKRTOS_USE_SMP=1 -DARKRTOS_CPU_NUM=2 -DARKRTOS_USE_SMP_SCHED=1`, board
`PAGING=1 PRIV=1`), `-smp 2`, 30 s:

```
[smp] pg cpu1 on=1 rc=0 look=1
[smp] pg result=ok
[sched] to cpu1 rc=0
[shva] id=9 to rc=0
[shva] win inst=1 rc=0 space=0
[shva] ack=1 core1=1 data=0x00001235 loops=46896894
[shva] back rc=0 owned=0 winrc=0
[shva] result=ok
```

Line by line:

- `win inst=1 rc=0 space=0` - the secondary **installed it itself** before restoring the task, and the
  read-back self-check passed;
- `core1=1` - during the migration core 1's `cur` really pointed at the task (not "migrated but never ran");
- `data=0x00001235` - CPU0 wrote seed `0x1234` at `0x02100800`, the secondary read it through the **same
  VA**, added one and wrote it back, and CPU0 read it again at the same VA. That is direct evidence of
  shared VA, not "both sides wrote something";
- `loops=46896894` - the secondary really spun tens of millions of times inside that task;
- `back rc=0 owned=0 winrc=0` - ownership is back on CPU0, core 1 is idle, and the observer's own window
  accesses never failed;
- the same boot also reports 8 other PASS lines (FS / ELF tamper / linux / execve / pipe / sig / MOD tamper
  / fcsr) and no FAIL.

#### 9.12.7 Gate

`tools/smp_gate.py` gains **pin R3**, five layers, each with its own self-check:

1. 5 port markers + 5 sched markers must each be present; replacing any of them with `/* removed */` must
   make the check fail;
2. `arkrtos_port_paging_install_space_window` must have **exactly 2 definitions** (page-level window flavour
   / static window flavour);
3. the `relocate_frame` call site in `paging.c` must be covered by the `((SMP==1)&&(PRIV==1))` guard;
   changing the guard to `PAGING` alone must fail the check (otherwise "not compiled by default" is a
   coincidence);
4. object level: `smp_sched.c` built with `SMP=1 + SMP_SCHED=1` must contain `arkrtos_smp_sched_prepare`,
   `arkrtos_smp_sched_win_stat` and `arkrtos_smp_trap_stacks`; with both switches off none of them may
   appear; renaming `prepare` and rebuilding must make the check fail (proving it reads real symbols);
5. the fixture (`example/qemu_loongarch64/main.c`) must actually print `[shva] win inst=` / `[shva] ack=` /
   `[shva] result=` and call `arkrtos_smp_sched_selftest` (it has a verdict, not just prints).

On the host side two coverage cases are added to `tools/coverage_gate.py`: `pagingsmp` (`arkrtos_paging.c`
built with `SMP=1`, covering `bind_task`'s relocate call and its rollback) and `smpschedwin`
(`arkrtos_smp_sched.c` built with `SMP=1/PAGING=1/PRIV=1/CPU_NUM=3`, covering the three `sms_plan_prepare`
decisions and the three-step order in `prepare`). One check was added only while closing this batch: pin K in `tools/paging_gate.py` now pins the
`want_user` conversion (lesson 9). It is not part of R3's feature surface but the only guard against the
silent regression found here - without the `mprotect` case, all three call sites could be inverted and
still be green.

`kernelsrc/tests/test_smp_sched_win_host.c` is the new
case; `smp_sched` state is all static with no reset hook, so every case normalises the fixture and reads
deltas rather than absolute values.

Measured: `arkrtos_paging 100.00%` (baseline 100.0), `arkrtos_smp_sched 98.67%` (baseline 97.89).

#### 9.12.8 Verdict and three forbidden readings

Verdict: **`r3_cross_core_shared_va_ok_on_qemu`** - on LA64 / QEMU `-smp 2` a secondary core installs the
task's space window into its own TLB before switching to it and proves it by an indexed read-back, sets the
restore privilege from the frame's own return address, and both cores read and write the same physical
frame through the same window VA; the default build gains no new symbols (`text +144 B` is the activate
self-check defect fix). **Not verified on real hardware.**

1. **Not "TLB shootdown exists"**: R3 is only the third of the five prerequisites in section 5.4. What the
   secondary got is "the entries as of that instant"; COW / space switches / mprotect rewriting those
   entries on the primary afterwards are **invisible** to it - R4 (invalidation receipt) is not started and
   shootdown is still not implemented.
2. **Not "symmetric multiprocessing"**: an SVC on a secondary is still a fatal stop and there is still one
   global scheduler; R3 only lets an explicitly migrated user task run on a secondary.
3. **`[shva] result=ok` is not "the two windows are coherent"**: it only proves that this run, this
   reserved VA range, at this moment, hit the same frame. The window is drifting state; when the two cores
   run in different spaces their windows are not supposed to agree. Coherence is guaranteed by the
   scheduler (whoever runs in a space installs it), not by hardware.

### 9.13 (9) Cross-core TLB invalidation + acknowledgement (R4, 2026-11-23, QEMU LA64 `-smp 2` executed)

#### 9.13.1 The gap: R3 gives the secondary core "the entries of that moment", but no way to revoke them

After R3 both cores can read/write the same physical frame through the same window VA. But that is an
"install once, use forever" arrangement: the secondary core's entries are a static copy it wrote itself with
`tlbwr` before switching tasks. The boot core changes three kinds of things at run time -- space switch, COW
rewrite of a page, `mprotect` permission change -- and after changing them it only drops its own 256 entries;
the secondary core still holds the old ones:

- the secondary core keeps accessing memory through stale entries and may read a **physical frame already
  recycled to another space**;
- worse, "the stale entry is still there and valid" and "it should have been invalidated" are **indistinguishable
  in the readings** -- nobody is wrong, nobody reports an error.

Linux solves this with shootdown: the initiator changes the page table, sends an IPI to every core that may
cache the mapping, and **waits for their acknowledgement** (`flush_tlb_mm_range` +
`smp_call_function_many`'s completion). R4 is the minimal usable version of that protocol. Note what R4 proves
is not "the stale entry really disappeared" (that needs a run-time remap API or real hardware) but **that the
protocol holds**: the request is really processed by the target core, the result is really returned, and
failures are really reported.

#### 9.13.2 Approach: one request slot per core + `seq` as the publication point + target writes `ack`

| # | Change | Why it must be this way |
|---|---|---|
| 1 | `arkrtos_smp_shootdown.h` + `.c`: one `arkrtos_smp_sd_slot_t` per core (`seq/ack/space/va/pages/last_rc`) plus global `sd_sent/sd_ack/sd_inval/sd_skip/sd_fail/sd_timeout` | The slot is **per core**: two initiators sending at once cannot overwrite each other; `ack` is a counter written by the target, only read by the initiator |
| 2 | Initiator: fill fields -> `__sync_synchronize()` -> write `seq` -> `__sync_synchronize()` -> send IPI | `seq` is the only publication point. Writing data after `seq` lets the target see "new sequence + old parameters" and invalidate the wrong range -- an error that is invisible in the readings |
| 3 | Target: `arkrtos_smp_sd_target_poll()` hooked at the tail of `arkrtos_smp_ipi_handler()`, acts only when `seq != ack` (idempotent) | Idempotence is required: a re-delivered IPI, or a second one arriving during processing, must not invalidate twice |
| 4 | The invalidation action is `arkrtos_port_paging_install_space_window(space)` (drop old -> rebuild from the ledger -> read back by index for self-proof) | This carrier's window entries are not filled by hardware page faults; the kernel writes them with `tlbwr`. **Dropping without rebuilding** makes the target's next access die with `KERNEL refill (plv0)` -- this is not caution, it is the only way to come back alive. Equivalent to Linux's "shootdown carrying the new PTE" |
| 5 | The target really invalidates only when "the window I currently hold == the requested space"; otherwise `sd_skip++` and **still acknowledges** | Another space has no entries on this core, dropping it is meaningless; but a skip is also a processing result and the initiator must learn it, otherwise it cannot tell "skipped" from "not received" |
| 6 | Failure also acknowledges: on `rc < 0` do `sd_fail++`, record the negative code in `last_rc`, and still write `ack` | Without `ack` the initiator can only time out with -2 -- reading "could not rebuild" as "no response", two completely different faults collapsed into one number |
| 7 | The initiator does **not** drop its own entries | Its window is dropped and rebuilt by `activate` / `install_space_window` after the ledger change; dropping again here would destroy the caller's live stack mapping |
| 8 | Two `#error`s in `arkrtos_config.h`: enabling `ARKRTOS_USE_SMP_TLB_SD` requires `SMP=1` and `CPU_NUM >= 2` | "Enabled but single core" would compile and always return -1 -- that is a fake feature |
| 9 | Secondary trap entry switches to the Trap stack (`la_smp_trap_entry` in `arkrtos_context.S`), Trap stack 4096 -> 8192 | See 9.13.4 item 1: this is the defect actually fixed this round, not an opportunistic optimisation |

Window geometry is unchanged: 2 MB from `0x02000000` = 256 PS=12 entries, stack page `0x02100000` is entry 8.
The fixture requests `(space=0, va=0x02100000, pages=1)` -- a short range that really exists and is really held
by the secondary core.

#### 9.13.3 Failure codes: installed, skipped, acknowledged are three different things

`arkrtos_smp_tlb_shootdown()`: `0` every target acknowledged, `-1` parameters/environment not allowed
(zero pages, VA not 4 KB aligned, fewer than 2 online cores, online mask inconsistent with the count so nothing
was sent), `-2` some target did not acknowledge within the iteration cap, `-3` the IPI could not be sent.

The timeout is an **iteration cap** (`ARKRTOS_SMP_SD_SPINS`, default 2 million), not a time cap -- the latter is
meaningless on QEMU (time depends on host scheduling), iteration counts are comparable on both sides. A timeout is
**never** treated as success: `sd_timeout++` then return -2.

The `sent == 0` case was added at the end: when the online count says 2 but the online mask only contains this
core, the old implementation had `done == sent == 0` and returned 0 -- **doing nothing counted as success**.
Judged an API defect, changed to return -1.

#### 9.13.4 Lessons (five; item 1 is the defect really fixed this round)

1. **The invalidation action must not run on a stack that may live in the window being invalidated.**
   When the secondary core takes the IPI, its `sp` points at **the interrupted task's stack** -- and that task may
   be a user task whose stack sits at the very window VA `0x02100000` being invalidated. The old trap entry did
   "enter C on the interrupted task's stack", so the first stack write in `install_space_window`'s prologue hit the
   **window being swapped**: `la_pg_drop_window()` had just dropped the entries and had not yet rebuilt them, so
   that store died with `KERNEL refill (plv0) badv=0x02100568`, the secondary core halted at `idle 0`, the
   acknowledgement never came, and the initiator timed out with -2.
   This was not "shootdown logic written wrong", it was **wrong place to run**. The fix follows the Linux
   convention: **the trap entry always switches to a kernel stack**. `la_smp_trap_entry` now, before
   `bl la_smp_trap_c`, derives this core's Trap stack top from `CSR 0x40` (`CPU_ID`), switches `sp`, and puts the
   original frame pointer in `$a0`; on return it reloads `$a0` (the target frame may already be another task).
   Since the whole trap dispatch now runs on that stack, the Trap stack goes from 4 KB to 8 KB. **Bonus**: tick,
   task switch and SVC paths could also run on a stack inside the window; one change closes that whole family.
2. **The stack switch forgot `$a1` (core id) and the secondary core stopped scheduling.** The original code filled
   `$a1` via `csrrd $a1, 0x40` and passed it to C; in the rewrite I computed the stack address from `$t1` and
   forgot `move $a1, $t1` -- so C got a garbage core id and `[sched] cur1=0xffffffff sw=0`, the secondary core
   stuck at "no current task". **The rewrite touched `sp` and `$a0`, and the `$a1` I also broke showed up as a
   single `0xffffffff`** -- remember: when changing inline-assembly ABI arguments, re-check **all** of them.
3. **Changing only the `Kconfig` default does not take effect.** The Trap stack change 4096 -> 8192 first went into
   the default of `config/kconfig/board/Kconfig.qemu_loongarch64` and still built 4096. The effective value lives
   in `config/qemu_loongarch64_defconfig`; after editing it you must run
   `tools/kconfig/genboard.py --board qemu_loongarch64` to land it in
   `board/qemu_loongarch64/arkrtos_board_config.h`. **Missing any one of the three means unchanged.**
4. **A pin's mutation self-check was fooled by substring matching.** The pin R4 self-check breaks the source and
   expects the check to fail. The first mutation was `arkrtos_smp_trap_stacks_x`, while the check looks for the
   substring `arkrtos_smp_trap_stacks` -- so the mutation still matched and the self-check was falsely green.
   Changed to `ark_smp_trap_stack_blk` (not prefixed by the original symbol) and noted it in the pin comment
   ("actually hit"). **Any "break it and it must fail" self-check must not use a mutant containing the original
   string.**
5. **The `[sddbg]` diagnostic print must not be deleted, it must become a switch.** Locating item 1 relied on the
   line "this core's ledger space `win=0` equals the requested `space=0`" -- it eliminated the tempting wrong
   direction ("the ledger is wrong") once and for all and pushed the attention to "where it runs". That evidence
   should not be lost: it became `ARKRTOS_SMP_SD_DEBUG` (default 0) with a comment saying what it was for.
   Default off = zero code, zero output.

#### 9.13.5 Default configuration zero footprint (byte-identical to the R3 baseline)

R4 is entirely under the existing `ARKRTOS_USE_SMP_TLB_SD` (default **0**), which `arkrtos_config.h` requires to
come with `SMP=1 && CPU_NUM>=2`. Building the default configuration twice with the same recipe:

| | text | data | bss |
|---|---|---|---|
| R3 baseline (`62e9a99`) | 450032 | 456 | 5128740 |
| default with R4 | 450032 | 456 | 5128740 |

Byte-identical; `nm` shows 0 SD symbols (`tlb_shootdown` / `sd_target_poll` / `sd_slot` / `sd_seq` all absent).
The Trap stack enlargement needs no separate explanation: `arkrtos_smp_trap_stacks` only exists under
`SMP_SCHED=1`, so the default build does not compile it.

#### 9.13.6 Measured readings

SMP build (`-DARKRTOS_USE_SMP=1 -DARKRTOS_CPU_NUM=2 -DARKRTOS_USE_SMP_SCHED=1 -DARKRTOS_USE_SMP_TLB_SD=1`,
board `PAGING=1 PRIV=1`), `-smp 2`, 30 s:

```
[sd] win=0 pos rc=0 dack=1 dinval=1 dskip=0 dtimeout=0 dipi1=1 seq1=1 ack1=1 rc1=0
[sd] neg rc=4294967294 dack=0
[sd] rec rc=0 dack=1 dinval=1
[sd] result=ok
[shva] win inst=1 rc=0 space=0
[shva] ack=1 core1=1 data=0x00001235 loops=38403464
[shva] back rc=0 owned=0 winrc=0
[shva] result=ok
```

Line by line:

- `win=0` -- the secondary core currently holds space 0's window (`0xFFFFFFFF` would mean "unknown");
- `pos rc=0` -- the positive request returns 0: **every target wrote its own acknowledgement**;
- `dack=1` -- `sd_ack` grew by 1; that cell is **written by the target**, not incremented by the initiator;
- `dinval=1` -- the target really performed one "drop + rebuild", and `install_space_window`'s read-back by index
  passed;
- `dskip=0` / `dtimeout=0` -- neither "skipped" nor "timed out";
- `dipi1=1` -- the secondary core's IPI counter really grew by 1 (not "sent something fake and returned");
- `seq1=1 ack1=1` -- the slot's sequence equals its acknowledgement; the ack belongs to this request;
- `rc1=0` -- the target recorded return code 0 (rebuilt successfully);
- `neg rc=4294967294` = `-2` with `dack=0` -- negative control: with `sd_drop=1` the target **looked at the
  request but refused to acknowledge**, so the initiator could only time out and `sd_ack` did not move by one.
  This is the single most important reading in the set: it proves `dack/dinval` are not counted by the initiator;
- `rec rc=0 dack=1 dinval=1` -- after clearing `drop` the same request works again, so the negative control left
  no residue;
- the four `[shva]` lines look exactly like R3 (`core1=1`, `data=0x00001235`, `loops=38403464`), showing the
  Trap-stack switch did not break cross-core shared VA;
- the other 8 items in the same run PASS (FS / ELF tamper / linux / execve / pipe / sig / MOD tamper / fcsr), no
  FAIL, no `refill`, no `FATAL`, and the run continues past A/B round 28.

#### 9.13.7 Gates

`tools/smp_gate.py` gained **pin R4**, five assertion layers:

1. Source markers: the slot array, the `seq` publication point, the target's `ack` write, the `sd_drop` negative
   control, and `last_rc` must all exist; removing any of them must be reported;
2. In `arkrtos_context.S`, the stack-switch symbols (`ARKRTOS_SMP_TRAP_STACK_SIZE` and the address of
   `smp_trap_stacks`) must appear **before** the `la_smp_trap_c` call, and the order "switch stack first, then
   enter C" is asserted;
3. Mutation self-check one: renaming the stack switch to `ark_smp_trap_stack_blk` (not prefixed by the original
   symbol) must make the check fail;
4. Mutation self-check two: renaming `tlb_shootdown` must make the check fail (proving it reads real symbols);
5. Object level: the object built with `SMP=1 + SMP_TLB_SD=1` must define `arkrtos_smp_tlb_shootdown` /
   `arkrtos_smp_sd_target_poll` / `arkrtos_smp_sd_slot`; with the switch off none of them exists;
6. The fixture must really print `[sd] result=` and call `sd_self_test` (asserted, not just printed).

The summary line printed is: `SMP-GATE OK ... U/V/R1/R2/R3/R4/W/Y`.

Host side gains a coverage case `smpshootdown` (`kernelsrc/tests/test_smp_shootdown_host.c`, 12 groups / 41
checks, prints `SMP-SD-HOST OK`). The stub for `arkrtos_smp_send_ipi` is **synchronous delivery** (temporarily
switch `g_cpu_id`, call `target_poll`, switch back), so the acknowledgement really is written by the target side.
Covered: parameter rejection (`pages=0` / unaligned), no second core, normal ack, space mismatch skip, ledger
`0xFFFFFFFF` not treated as space 0, window install failure recorded as fail with a negative `last_rc`, `drop`
negative control -> -2, IPI send failure -> -3, idempotence (same `seq` does not re-ack/re-install), empty slot has
no side effect, only online cores are targeted (returns -1), `CPU_NUM` traversal (one IPI per core, the initiator
does not send to itself).

Two measured figures: `arkrtos_smp_shootdown 96.88%` (new module, baseline the same) and `arkrtos_smp_sched
98.43%` (baseline 97.89 -- the rise comes from adding 6 assertions for the new `arkrtos_smp_sched_win_space`,
not from lowering the baseline).

#### 9.13.8 Verdict and four disallowed readings

Verdict: **`r4_shootdown_ack_ok_on_qemu`** -- on LA64 / QEMU `-smp 2`, the initiator publishes a request by
`seq` and waits for acknowledgement; the target, inside the IPI, drops and rebuilds that space's window, proves it
by reading back by index, and **writes `ack` itself**; failures and skips are accounted honestly; the negative
control (`sd_drop=1`) leaves the initiator with -2 and no `ack` movement. Default build has zero footprint
(byte-identical to the R3 baseline). **Real hardware not verified (R5).**

1. **Not "TLB shootdown fully implemented"**: one request slot per core, one request covers a single contiguous
   range, no batching, no fine-grained "invalidate just these pages" (what it really does is rebuild the whole
   window), no wait queue. It proves the **protocol and the acknowledgement**, not **performance** or
   **concurrency correctness**.
2. **Not "the stale entry really disappeared"**: R4 proves "the target processed the request and acknowledged".
   Proving "that old translation was really replaced" needs a run-time remappable API (or real hardware where
   MTLB can be read back) plus a second access comparison -- on QEMU both `tlbsrch` and MTLB `tlbrd` are unusable
   (see 9.12.4 item 5), so this **cannot be done on this machine** and is left open honestly.
3. **`dskip=1` is not a failure**: when the target currently holds another space, the requested space has no
   entries on it, so skipping is the **correct conclusion**, and it still acknowledges -- an acknowledgement means
   "I looked at it", not "I invalidated it".
4. **Not "symmetric multiprocessing"**: SVC on the secondary core is still fatal, and there is still only one
   global scheduler; R4 only makes "a user task explicitly migrated over + IPI processing" work on the secondary
   core. R5 (real hardware carrier) remains the only outstanding precondition in §5.4.

#### 9.13.9 Addendum (2026-12-05): guide-core window exception - the deterministic path behind `[shva] FAIL(shared va)` and `ecode=0x0d`

The R3 demo kept printing `[shva] result=FAIL(shared va)` (`ack=0 core1=1 data=0x00000000`) under `-smp 2`,
with a `[LA64U] KERNEL refill (plv0) badv=0xfffffe48 -> fatal` (`ecode=0x0d` INE) in between. It had only been
recorded as "fork five-mode low-frequency INE (~1/18)". This round reduced it to **two deterministic root causes**.

**Root cause 1: `la_target_of_current()` lacked the R3 exception.** This function is the single source of
"which space to install" on the CPU0 restore path; it returned early for `is_priv != 0` ("a kernel task owns no
address space"), while the secondary-core `sms_plan_prepare()` already had the R3 exception: "a privileged task
whose stack lies in the App window VA must install the window of its bound space". Without it, restoring its
frame reads the same-VA physical page of whatever space is installed (zeroed), so `ERA/sp` are 0, `ertn` jumps
to 0 (INE), and the `eentry` frame is built with `sp=0`, so the first push refills to
`badv = 0 - 528 + 88 = 0xfffffe48`. Fix: identical to the secondary core - predicate on the address, not the
privilege level (`arkrtos_port_paging_va_in_window(stack_bottom, stack_size)`); when in the window,
`*p_space = arkrtos_paging_space_of(task)` and `want_user` stays 0.

**Root cause 2: ELF stole the R3-bound space 0.** `arkrtos_elf_exec_space()` scans from `space = 0` for the
first `elf_slot_busy(space)==0`, but `elf_other_live_in()` **skips `is_priv != 0` tasks**, so the R3 demo's bound
space 0 looked free; `arkrtos_paging_space_release(space)` on ELF exit returned its 2 MB of frames to the pool
and reallocated them zeroed, so the frame content was lost even with the window installed (`data=0`). Fix: new
`arkrtos_paging_space_task_live(space)` (implemented in `arkrtos_paging.c`, declared in `arkrtos_mpu.h`)
counting live tasks with valid `status`, non-zero `stack_top`, matching `space_of`, **and a `stack_bottom`
inside the App window VA** (**regardless of privilege level**); both `arkrtos_elf_exec_space()` and
`arkrtos_elf_fork()` skip such spaces.

The extra window condition is required, and this round hit two traps on the way: (1) looking at `space_of`
alone counts every **unbound** task (`s_pg_task_space[]` defaults to 0) as owning space 0, and since LA64 has
only two spaces the fork picker had to take the one space that is not the parent's, saw it busy, and returned
`-11` (`-EAGAIN`) from `clone` - the whole fork gate went red; (2) an inverted window test (`continue` when
`va_in_window != 0`) pins space 0 busy as well - the probe read `[dbgf] sp=0x0 slot_live=0 task_live=1` while
no task in the table had a window stack. The final criterion matches the R3 exception in
`la_target_of_current()` and the `relocate_frame` test in `arkrtos_paging_bind_task()` exactly: **a stack
inside the App window VA is what "this task is really bound to a space" means**.

The port contract had to be completed as well: `arkrtos_port_paging_va_in_window()` used to exist only in
the LA64 port (`arkrtos_hal.h` declares it but does not define it under `PAGING=1 && PRIV=1`), so the new call
in `arkrtos_paging.c` broke the A7 tier (`PAGING=1 LX=1` in `qemu_a7_linux_gate.py`) at link time with
`undefined reference`. The A7 port (`cortex-a7/arkrtos_a7_paging.c`) now implements the same contract: return 1
only when the whole range is inside `[A7PG_WIN_BASE, +A7PG_WIN_SIZE)`. The A7 gate was re-run and reads
`QEMU-A7-LINUX-GATE OK` (`win VA=0x40000000 sp=0x403FC000`, signal fixture 21 checks + nesting depth 2 +
default action).

**Gate (no more run-away-to-0):** the fetch-address gate in `la_switch_prepare()` only rejected
`ERA & 3 != 0`, letting `ERA == 0` through (exactly the zero-frame case). It now also rejects `ERA == 0`:

```
[LA64U] prepare: target ERA bad (0 or not 4-aligned) era=0x00000000 f=0x021005f0 sp=0x00000000 cur=9 spc=0 bad=1 -> halt
```

**Readings (SMP build, `-smp 2`, `SMP_SCHED=1`, `CPU_NUM=2`):** before 3/3 `FAIL(shared va)` + `ecode=0x0d`;
after 3/3

```
[shva] win inst=1 rc=0 space=0
[shva] ack=1 core1=1 data=0x00001235 loops=28405394 / 34158104 / 28869467
[shva] back rc=0 owned=0 winrc=0
[shva] result=ok
```

with every other demo unchanged and no `refill` / `FATAL`.

**Demand-mode boundary (not a defect):** with `ARKRTOS_USE_PAGING_DEMAND=1` the window installs pairs on first
touch and is empty after a space switch; a "stack/code in the window, migrated to the secondary core" kernel task
takes a demand fault there, restores `sp = 0`, and refills to `0xfffffe48`. That path (secondary core restoring a
window-resident kernel frame) is not covered by demand mode yet, so the R3 demo is compiled out there
(`main.c` adds `(ARKRTOS_USE_PAGING_DEMAND != 1)` to two `#if`s); the full demand-mode demo has a separate
0-FATAL reading.

#### 9.13.10 Addendum (2026-12-07): the secondary-core trap stack is not reentrant - the root cause of the low-frequency `ecode=0x04` / `0x0d` halts in the fork segment

On the SMP profile (`-smp 2`), the fork demo used to halt about two times out of three, right after
`[fork] clone for blocking writer > 0 -> 1 ok` and at `[LA64U] pg cow copy idx=16 ref=2`:

```
[DIAG] nested-trap depth=1 ecode=0x00000004 era=0x00227694 sp=0x00437460 frame=0x00437250
[Ark RTOS] FATAL: estat=40800 ecode=0x00000004 era=227694 badv=2020410 badi=29c06085 crmd=8
[LA64U] KERNEL refill (plv0) badv=0xffffffff era=0xfffffffc -> fatal
```

`ecode=0x04` is PME (page modify), and `era=0xfffffffc` says the *restored* context jumped to garbage: the
page fault is not what is fatal - **the frame the outer trap restored from had been overwritten**. `nm` maps
`0x00227694` to `arkrtos_paging_user_copy()`; the frame arithmetic is self-consistent: `0x00437460 - 528 =
0x00437250` (FPU profile `LA_FRAME_BYTES = 528`), and both addresses fall inside CPU1's trap stack range
`[0x00435880, 0x00437880)` - **a second exception was taken inside the first**.

**Root cause: the secondary core's static trap stack is not reentrant.** The secondary exception entry
`la_smp_trap_entry` used to do an unconditional `add.d $sp, $t2, $t3` (jump to the top of this core's trap
stack) on every entry. But `arkrtos_paging_user_copy()`, called from the SVC path, runs *on that trap stack*;
writing a COW page raises PME, so **the exception re-enters itself**; the inner C frames (`la_smp_trap_c` and
below) overwrite the outer handler's frame wholesale. On return every register is clobbered and `ertn` jumps to
garbage (`badv=0xffffffff`, i.e. `-1` as a frame pointer; `era=0xfffffffc`). The boot core has no such gap: its
`eentry` builds the frame **in place on the interrupted stack** (`arkrtos_context.S:253-265`), so nesting is
inherently safe; only the secondary core uses a static trap stack.

**Fix 1 (port, `arkrtos_context.S` secondary entry): nesting awareness.** On entry, `move $s1, $sp` keeps the
original `$sp`; `csrrd $t1, 0x40` yields the core id, from which the trap-stack base `$t2` and top `$t5` are
computed. The decision is **purely interval-based**: if `s1` is in `[base, top)` we are nested (the outer
handler is already using this core's trap stack), so the C stack continues at `$sp + LA_FRAME_BYTES`; otherwise
we do the old `move $sp, $t5`. `$s2` (callee-saved across both `bl`s) carries "the C stack for this exception",
and `arkrtos_smp_sched_prepare` reuses it instead of re-reading `0x40` and re-adding the stack top. The test
does not read `s_in_trap`: a task's own stack can never land inside this static array, so the interval alone is
sound and does not depend on counter ordering.

**Fix 2 (scheduler, permanent guard):** `arkrtos_smp_sched.c` gains two accessors,
`arkrtos_smp_trap_stack_base()/_end()` (first and last address of `arkrtos_smp_trap_stacks`), and
`sms_sym_switch()` **refuses any frame inside that range** - it bumps `s_nested_skips[cpu]`, rolls
`s_cur[cpu]` back to idle (`cur - 1`, or `ARKRTOS_SMP_SCHED_NIL` when `cur == 0`) and returns the frame
unchanged. The rule is "any path that treats a trap-stack frame as a switchable task frame is a caller bug";
better to skip the switch than to corrupt memory.

**Readings (SMP profile, `-smp 2`, `SMP_SCHED=1`, `CPU_NUM=2`)**: before the fix, 4 of 6 runs halted with
byte-identical signatures; after, 14 consecutive runs (run90-95 plus run100-107) show **0 FATAL**, every run
prints `[fork] PASS: child ran in its own space, exit 42 reaped`, 13 of 14 print
`[fork] finished after 1360-1620 ms, exit code 0` (run101 was cut by the 45 s timeout before the finished
line, but PASS is already there), and `[xc] cross-core exit_group reaped -> 16 ok` is unchanged.

**Boundary**: this closes one class - exception nesting. The entry test and the two accessors stay inside the
existing contract of the LA64 port plus per-core static trap stacks (`arkrtos_smp_trap_stacks` has always been
one array per core); no scheduling semantics change, no new `ARKRTOS_USE_*` switch, and other architectures
(A7 etc.) use their own exception stacks and are unaffected.

### 9.14 (10) Soft-bus physical line between two nodes (2026-11-24, two QEMU LA64 instances over the second UART)

#### 9.14.1 The gap: in the "two nodes over in-board loopback" demo, no byte ever leaves the CPU

The "two nodes" in `docs/软总线接入.en.md` is a loopback inside one process: protocol layer, framing, QoS,
RPC and discovery all run the real code, but the bytes are copied through local memory. The path on a real
board has always been missing for a concrete reason: **the console owns the only debug UART**. So "the soft
bus can run two nodes" was, in terms of evidence, only "the protocol is self-consistent", not "two nodes over
one wire".

What this step proves is **the physical-line segment**: bytes really leave one side's UART registers, travel
over a wire, enter the other side, are parsed by that side's bus into a message, and a RPC is answered. The
protocol itself is out of scope here (that is the component's host test).

#### 9.14.2 Carrier: QEMU's second ns16550a, two instances joined by a socket chardev

QEMU's `loongarch virt` does not expose just one UART. Evidence first, code second:

```bash
qemu-system-loongarch64 -M virt -m 128M -display none -monitor none \
    -machine dumpdtb=D:/tmp/la64_virt.dtb -kernel <elf>
strings D:/tmp/la64_virt.dtb | grep -i serial
```

Four ns16550a: `0x1FE001E0` (console), `0x1FE002E0`, `0x1FE003E0`, `0x1FE004E0`. This step uses **the second**:

- side A: `-chardev socket,id=u2,path=<sock>,server=on,wait=off -serial chardev:u2`
- side B: same socket, `server=off`, connects to it;
- the console goes to `-serial file:` or stdio and **never shares the data line**.

The original assumption "the second UART is at `0x1FE00200`" was wrong (that is the plic area); every register
offset had to be redone -- dump first, then write code.

#### 9.14.3 How: board registers, a platform-free line interface, and an integration layer -- three layers, one job each

| # | File | Responsibility |
|---|---|---|
| 1 | `board/qemu_loongarch64/drvuart_line.c` (new) | Second-UART registers: IER=0 / LCR=0x03 / FCR=0x07 / MCR=0x03, with `_init` / `_write` / `_read` (non-blocking FIFO drain) / `_tx_timeouts`. The whole file sits inside `#if ARKRTOS_USE_BUS_UART && ARKRTOS_USE_SOFTBUS` |
| 2 | `kernelsrc/components/ark_softbus/port/ark_bus_line_port.h` (new) | The component side only knows these four hooks (`stdint` types, same signatures as the board implementation). The bus core is untouched |
| 3 | `kernelsrc/src/arkrtos_softbus_line.c` + `kernelsrc/include/arkrtos_softbus_line.h` (new) | Integration layer: install the board port -> install the component's `transport_uart` -> `ark_bus_init/start` -> expose `pump/subscribe/publish/rpc/rpc_register/probe/stats` |
| 4 | `config/kconfig/Kconfig.features`: `ARKRTOS_USE_BUS_UART` (bool, depends on SOFTBUS, **default n**) | A default-off switch, paired as the MCU profile rule in `docs/软总线接入.en.md` requires |
| 5 | `config/kconfig/board/Kconfig.qemu_loongarch64` + `config/qemu_loongarch64_defconfig`: `ARKRTOS_QEMU_UART2_BASE` | Board constant; **the default does not take effect, the effective value lives in the defconfig**; after editing you must run `tools/kconfig/genboard.py --board qemu_loongarch64`, and the symbol must be listed in `genboard.py`'s `BLOCKS` table or it is never emitted |
| 6 | `example/qemu_loongarch64/main.c`: `ARKRTOS_BUS_LINE_DEMO` + `ARKRTOS_BUS_LINE_ROLE` (1 = A publishes heartbeats and issues RPC / 2 = B only receives and answers / 0 = probe) | Three roles, one source, selected by `-D`; `LINE_GIVE_UP_TICKS` lets the gate shrink the 20 s window to 2 s without changing the criterion |
| 7 | `kernelsrc/tests/test_softbus_line_host.c` (new, host) | Real component + fake serial FIFO: only the four hooks are replaced by memory queues, to check "is the wiring correct" |
| 8 | `tools/bus_line_two_nodes.py` (new, standalone gate) | Builds four tiers, runs three cases, applies the criteria plus a **mutation self-check** (feeds good/bad/truncated logs to the checker first) |

**Why polling, not interrupts**: this LA64 port has no external interrupt controller wired up. Faking an
interrupt would hand the reader a false fact; a real board with an IRQ only replaces the four hooks with a ring
buffer plus an ISR, and neither the bus core nor the integration layer changes.

#### 9.14.4 Criterion: no ACK counter, so use "peer received + reply content"

`ark_bus_stats_t` has no ACK counter, so "bytes were sent" is not evidence. Two things must hold at once:

- **the peer really received it**: side B prints `[line] rx topic=line/hb len=5` (the payload is A's 5-byte heartbeat);
- **the reply content is right**: A increments every byte of the RPC answer by one before reading it, so `ping`
  must come back as `qjoh` (`reply_len=4 echo=ok`).

Plus a **negative** criterion: with no peer the node must print `result=fail (no reply)` -- otherwise an
"always succeeds" green light stays green forever. A waits `LINE_GIVE_UP_TICKS` (default 40000 ticks ~= 20 s)
before printing that line, and `rpc_fail` is reported separately.

#### 9.14.5 Lessons (seven; the first three only surface once a real wire is attached)

1. **QEMU's second UART never sets THRE when no peer is connected.** The original transmit timeout was
   "1e6 iterations per byte", which made a 149-byte frame hang for ten-plus seconds and starved the task -- the
   symptom was "the gate cannot read the 20 s line". Changed to a **whole-frame millisecond** timeout
   (`ARK_BUS_LINE_TX_TIMEOUT_MS`, default 250 ms, leaving room for a real board at 9600 bps / 149 B ~= 155 ms),
   with the iteration cap demoted to a second-line guard. This also separates "slow peer" (still completes) from
   "no peer" (honestly counted as a timeout).
2. **An RPC timeout also fires the callback: `status != 0` with `len == 0`.** The demo used to count any callback
   as "a reply arrived", so with no peer it printed `reply_len=0 echo=BAD result=fail` yet counted a successful
   exchange. Fixed by counting only `status == 0` and adding `s_line_rpc_fail`; the gate also treats
   `reply_len=0` as no reply.
3. **"Drain the receive FIFO" loops forever when the back end pins `LSR.DR` to 1.** `SB_LINE_DRAIN_LIMIT`
   (32 rounds x 64 B = 2048 B per call) guarantees `pump` returns; a host stub (`g_read_stuck`) pins this down.
4. **A short probe write was counted as a full line.** `probe(2)` with "fail after 5 bytes" counted the same
   half line twice (reporting 10 B). Now `n != line length` means failure and returns the bytes already sent; the
   host test asserts `probe(2)==5` and a negative return for `fail-at-0`.
5. **`puthex` already prints `0x`.** The demo wrote `"node=0x"` plus `puthex` and printed `node=0x0x00002101`,
   which the gate regex did not match -- noise generated by the readings themselves is the easiest thing to fool
   an eye with.
6. **On the LLP64 host, `uint32` is not `uint32_t`.** This kernel's `uint32` is `unsigned long` on 32-bit
   targets; under MinGW `long` is a *different* 4-byte type, so the `uint32_t` hook declarations in the header
   conflicted with the `uint32` stub definitions (`conflicting types`). The host stubs now use the `<stdint.h>`
   `_t` types (identical on the target, so nothing changes there).
7. **The criterion read a `-serial file:` console, and QEMU's file chardev buffers -- so a correct run was
   judged red.** On 2026-11-24 the full `ci_gate --build` failed `bus-line` once, reading "A already reports
   `echo=ok reply_len=4` (so B really did answer) plus only B's `init` line", which fails `case two`; twelve
   back-to-back standalone runs of the same script minutes later did not reproduce it. The root cause is not in
   the kernel: **A can only receive `qjoh` from B's RPC handler, so B's `rx`/`served` counters must already be
   non-zero -- only the two console lines were missing**. QEMU's file chardev accumulates output until it has a
   block to flush, and the criterion gave up before the tail appeared. Fixed by moving all three cases' consoles
   to socket chardevs (`socket,id=con,...,server=on,wait=off` plus `-serial chardev:con`) read incrementally by
   Python: **what has been read counts, with no need to wait for exit and no reliance on flush at terminate
   time**. In the same run B now prints its later `rx` lines live (`rx=2`), which is exactly what the buffer had
   been hiding. General rule: **any gate whose criterion reads another process's console must not use a
   buffered file chardev**; otherwise a red run cannot be told apart from a real defect, and a green run does not
   prove no line was dropped.
8. **Switching to a socket chardev still drops whole lines; the difference is only whether a drop can be
   recognised.** On 2026-12-06 the full `ci_gate` turned `dynlink` red once, with `qemu-readout` reporting
   "同一次启动里丢掉了 签名反例自检 的读数": the `[dyn]` PASSes, both `exit 105` and the bad fixture's
   `exit 127` were all there, but the boot-time `[ELF] tamper check PASS` line was missing; re-running
   `tools/dynlink_gate.py` alone on the same artifacts printed `13 passed, 0 failed` at once. A dropped line
   and a self-check that never ran look identical in the log, so "it looks similar" cannot decide it; only
   **re-opening once and seeing whether it reproduces** can. `dynlink_gate.py` therefore gained a **bounded
   retry** (`--retries`, default 3 rounds), gated on the previous round failing **only with lost-readout
   problems** (`should_retry()`). Semantic problems (wrong counts, a bad fixture let through, wrong exit
   codes) are red on the first attempt and are never retried, otherwise a real defect would be masked by
   retries. When a retry was needed the readout line says so ("第 N 次启动才收全，前 N-1 次串口丢行"); when
   retries are exhausted it says "共启动 N 次，每次都红，不是丢行". The classifier has three assertion
   self-checks (lost readout allowed, semantic problem blocked, empty problem blocked). The other
   single-readout QEMU checks (`fork` / `linux-abi` / `cpp` / `fdt` / `la32-mcu` / `posix-rw` / `ldrv` /
   `a7-*` / `m4` / `net-virtio` / `lsx` / `icount-stack`) have no such gate yet; add it the same way when
   needed.

#### 9.14.6 Measured output (`tools/bus_line_two_nodes.py`, QEMU LA64, PASS)

```
[build] probe / a / b / solo  four tiers
case probe : recv=b'ARK-BUS-LINE' -> ok        # proves only "the wire carries bytes"
case two   : A: [line] init node=0x00002101 role=1 rc=0
             A: [line] node=0x00002101 pubs=2 rpc=1 reply_len=4 echo=ok result=ok
             B: [line] init node=0x00002102 role=2 rc=0
             B: [line] rx topic=line/hb len=5
             B: [line] rx topic=line/hb len=5
             B: [line] node=0x00002102 rx=2 served=1 result=ok
             B: [line] rx topic=line/hb len=5
case solo  : A: [line] node=0x00002101 pubs=7 rpc=3 rpc_fail=0 result=fail (no reply)
RESULT: PASS
```

The `solo` tier is "no peer": 7 publishes and 3 RPCs all time out honestly within 2 s and print
`result=fail (no reply)`, and **the gate requires this case to fail** for the tier to count as passing.

The host case (`softbusline`) reports **98.85%** line coverage (the only uncovered line is the defensive
`ark_bus_start` failure branch).

#### 9.14.7 Default-off zero footprint + verdict

- With `ARKRTOS_USE_BUS_UART=n` (the default) both new `.c` files are empty translation units: measured
  text `450032` / data `456` / bss `5128740`, and `nm` shows zero `softbus_line|bus_line_uart` symbols --
  **bit-identical** to the R4 baseline.
- Verdict: **`bus_line_two_nodes_ok_on_qemu`**.
  Qualified three ways: QEMU only, two instances joined over the second UART; polling, not interrupts; no
  hardware flow control and no baud-rate programming (QEMU's ns16550a does not check the baud divisor).
- Forbidden readings: (1) it does not mean "real boards support the physical line" -- a real board still needs
  a free UART, baud-rate programming and hardware flow control; (2) the `probe` connectivity is not protocol
  correctness (it only proves the wire carries bytes); (3) the host coverage is not end-to-end evidence (it
  uses a memory fake port).

---

## 10. Enabling `-Wconversion` (2026-11-19): default image byte-identical

`tools/warn_gate.py` goes from six options to seven; the new one is `-Wconversion`, which in
GCC also implies `-Wsign-conversion`. The 21 host-compilable TUs reported 33 items (6
narrowing + 27 sign), long filed as "fixing them means touching data paths, so agree on a
policy first". Two policy lines, now satisfied:

1. Add **explicit casts only** -- no type changes, no comparison-semantics changes, no
   algorithm changes. Narrowing sites get `(uint8)` / `(uint16)` so the implicit truncation is
   written down; handle-mask comparisons become `((uint32)handle & MASK)`, which is
   value-preserving int32 to uint32 with an identical bit pattern.
2. The criterion is **the default LA64 image being byte-identical**, not "it compiled".

The 33: `arkrtos_sync.c` 15, `arkrtos_mq.c` 7, `arkrtos_eset.c` 5, `arkrtos_fifo.c` 3,
`arkrtos_sbuf.c` 2 (empty object in the default profile; covered by the armclang switch-on
build), `kernelsrc/tests/test_eset_host.c` 1.

Same caliber (`SOURCE_DATE_EPOCH=1600000000`, `objcopy -O binary`):

    before  text 367512 / data 440 / bss 767508   sha256 9e59d693...   31,462,512 B
    after   text 367512 / data 440 / bss 767508   sha256 9e59d693...   31,462,512 B

`cmp -l` reports **0 bytes**. This is not "it compiled the same by accident": the sources were
patched at 09:03:00 and the objects/ELF were rebuilt at 09:03:20, so the new image really is
built from the changed code. Explicit casts change what the compiler is told, not the
instructions or data it emits.

**Switch-on build (anti-false-green)**: `arkrtos_sbuf.c` is an empty object in the default
profile, so all five TUs were also compiled with armclang F427 at `-O2 -c`, once at HEAD and
once from the working tree: **0 warnings in both**, and identical Code / RO / RW / ZI
(`mq` 3932/128/0/1568, `sync` 9726/288/4/2248, `fifo` 300/48/0/12, `eset` 2504/72/0/432,
`sbuf` 9290/184/0/1264 with `-DARKRTOS_USE_SBUF=1`).

Gates: `warn_gate.py` -> `WARN-GATE OK (21 host TUs ... -Wconversion clean)`;
`ci_gate.py` -> **47 passed / 0 failed / 0 skipped**.

`-Wcast-qual` was enabled in the same pass: the 2026-11-17 count of 14 (all in
`kernelsrc/tests/test_eset_host.c`) had already dropped to **0** by the intervening commits,
so enabling it required **no source change** and the image cannot have moved. The count was
redone before writing the policy into the gate rather than trusting the old number.

`-Wwrite-strings` was enabled in the same pass: 20 items, all `create(name)` passing a
literal to a `char *` parameter (`sbuf` 6 / `sync` 10 / `mq` 4). The 53 `name` parameters
(23 public headers / 16 kernel definitions / 14 SDK) plus the 4 internal `copy_name` `src`
parameters became `const char *`. The tree was grepped for `name = name` assignments first:
only `arkrtos_rt.c` / `arkrtos_sec.c` keep the name and both already took `const char *`;
every other site copies it into a fixed array, so this is a pure signature relaxation
(callers passing `char *` still compile, ABI and instructions unchanged). The 14 redundant
casts in `test_eset_host.c` were removed too. **Lesson: `-Wcast-qual` and
`-Wwrite-strings` are coupled** -- with only `-Wcast-qual` the literal is still `char[N]`
and none of the 14 is reported, so "cast-qual alone reports 0" is not evidence that the
casts were fixed. `-Wpointer-arith` / `-Wundef` / `-Wbad-function-cast` were enabled in the
same pass (0 each, no source change, purely to pin against regressions), bringing the option
set to twelve.

**Verdict tiers: 21 host TUs clean on seven options + default LA64 image byte-identical
(`cmp -l` 0) + switch-on build (armclang F427, five TUs) clean with unchanged sizes; not
on-board.** This commit only adds type annotations with no new on-board behaviour, so an
on-board run would add no information -- no fourth tier is claimed.

## 5.13.4 closed (2026-11-19 evening): the `KERNEL refill (plv0) badv=0xffffff00` family was caused by a wrong `csrxchg` mask

This closes the family the previous section left open ("another family is still alive":
`badv=0xffffff00 era=0x00244d84`, `eentry` building a frame with `sp=0`), plus the two
sibling shapes with the same cause:

| shape | signature | what it means |
| --- | --- | --- |
| A' | `KERNEL refill (plv0) badv=0xffffff00 era=0x00244d84` | `eentry`'s `st.d $ra,$sp,0` with `sp=0` hits `0xffffffffffffff00` |
| A  | `badv=0x154548f8 era=0x00215a20` | `st.w` inside `arkrtos_sched_activate` writes a wild address (`$r24` came from another context) |
| B  | `ecode=0x0d era=0x9` | fetch/fault from an already-corrupted context |

### 1. Instrumentation: `-d int`, zero code change

Earlier rounds bolted snapshots onto the hot path (`g_r24_pre/in/post`, a register snapshot at
the refill entry), which is a Heisenberg problem of its own (the v4 snapshot gave 0/80 shape-A
hits while the clean baseline gave 2/16). This round used QEMU's own exception tracing and
changed no source at all:

```
cd build/qemu_loongarch64
qemu-system-loongarch64.exe -M virt -m 128M -display none \
  -serial file:ser.txt -kernel ark_qemu_la64.elf -d int -D int.log
```

The decisive sequence, read out of a 167 MB / 3.4 M-line log:

```
loongarch_cpu_do_interrupt: PC 0000000000244d80 ERA 000000000023e458 cause 0
helper_ertn: ERA 000000000023e458
loongarch_cpu_do_interrupt: PC 0000000000244d80 ERA 0000000000245000 cause 0   <-- tick inside the restore sequence
helper_ertn: ERA 0000000000245000                                              <-- ertn jumps back to itself
... (about 250 times)
loongarch_cpu_do_interrupt enter: pc 0000000000244d84 ERA 0000000000245000 TLBRERA 1
                                    exception: 2 (Page invalid exception for store)
```

`0x245000` sits in the middle of the GPR restore sequence of
`arkrtos_port_switch_task_inline` (after ERA/PRMD are written, before `ertn`). The two
"disable interrupts" instructions there read:

```asm
ori     $t1, $zero, 1
csrxchg $zero, $t1, 0x0
```

### 2. Root cause: mask `1` clears CRMD.PLV, not CRMD.IE

`CRMD` is `PLV[1:0]` (bits 0/1), **`IE` (bit 2)**, `DA` (bit 3), `PG` (bit 4). `csrxchg rd, rj, csr`
takes **`rj` as the mask**, so mask `1` only touches bit 0 (PLV) and **IE stayed on** -- the
comment claimed the restore sequence was protected, but nothing was ever disabled.

Two independent cross-checks:

1. The C side `arkrtos_port_enable_irq()` uses `addi.w $r12,$r0,4` + `csrxchg $r12,$r12,0x0`
   (mask 4 = bit 2) and it does let ticks in; the SMP secondary-core entry in the same `.S`
   also uses `ori $t1,$zero,0x4 /* CRMD.IE */`. Only the "disable" sites had 1.
2. After fixing the mask, `-d int` recorded **36 971 interrupts in 60 s with 0 having an ERA
   inside any of the three restore windows** (`0x244e44..0x244ed0`, `0x244fa4..0x24502c`,
   `0x245038..0x245068`).

The chain is therefore complete:

1. a tick takes the CPU at `0x245000` (IE was never cleared);
2. hardware stores `ERA = 0x245000` into the new frame, so `ertn` returns to `0x245000`;
3. nothing between `0x245000` and `0x24502c` writes `CSR.ERA` => **`ertn` loops on itself**,
   each pass using the previous `$r23` as the frame base, so the `sp` slot is re-read from
   random memory until it becomes 0;
4. with `sp=0` the next tick makes `eentry`'s `st.d $ra,$sp,0` land on
   `0xffffffffffffff00` -- exactly `badv=0xffffff00 era=0x00244d84`.

Shape A is the other half of the same cause: a tick inside the restore sequence restores an
`$r24` that belongs to another context, `mul.d` in `arkrtos_sched_activate` magnifies it and
`st.w` faults.

> Caveat learned this round: the `era/badv/crmd` fields of the `[Ark RTOS] FATAL:` line are
> **stale**. A LoongArch TLB refill only writes `TLBRERA/TLBRPRMD/TLBRBADV`, never
> `ERA/PRMD/BADV`. Only `[LA64U] KERNEL refill (plv0) badv=... era=...` (read from the
> refill mirror CSRs) is a real scene.

### 3. Fix

`kernelsrc/port/loongarch/la64/arkrtos_context.S`: four sites change the mask from `1` to `0x4`:

- the existing one after the frame is saved in `arkrtos_port_switch_task_inline` (it had been
  a no-op all along);
- three **new** copies at the head of each restore sequence (`eentry`,
  `arkrtos_port_switch_task_inline`, `arkrtos_port_resume_task`), because
  `la_switch_inline` / `la_switch_prepare` restore IE to its entry value when they leave their
  critical sections, so the restore sequence must disable it again itself.

`ertn` re-enables IE from `PRMD.PIE`, so this does not change semantics. Cost is just the
3x2 new instructions: linked `text 369216 -> 369240` (**+24 B**), `data`/`bss` unchanged
(the four mask edits are equal-length replacements).

### 4. Readings (all tiered "actually ran", not "it compiles")

Baseline (`77c0470`, clean worktree): `_parboot.py` 16 instances x 12 s used to hit 4/16 and
5/16 fatal.

After the fix (same machine, same QEMU, same `utest` command):

| batch | scale | result |
| --- | --- | --- |
| 1 | 16 x 15 s, `utest` | **0 / 16 fatal**; `PASS audit_structures_consistent` 16/16, `FAIL` 0 |
| 2 | 16 x 30 s, `utest` | **0 / 16 fatal**; 15 `PASS` per instance, `FAIL` 0 |
| 3 | 16 x 30 s, no command (boot + demo + tick only) | **0 / 16 fatal** |
| 4 | single `-d int` run x 60 s (36 971 interrupts) | 0 ERAs inside the restore windows, no `KERNEL refill`, no `ertn` self-loop |
| 5 | `-smp 2`, 8 x 30 s + `utest` | **0 / 8 fatal** |

`tools/ci_gate.py`: **47 passed / 0 failed / 0 skipped** (unchanged).

**Task B (`audit_structures_consistent` reporting `r.mask == 0x40`) closed by the same fix**:
48 instances of `utest` across the three batches all print `PASS audit_structures_consistent`,
so `arkrtos_sched_check()` needed no change -- that `0x40` (`ARKRTOS_AUDIT_SCHED`) was a
downstream symptom of a wild write into `.bss`, not a defect in the scheduling predicate.
An instance of "do not fix a downstream symptom as if it were an independent bug".

### 5. Boundaries (do not over-read)

- Only **QEMU LA64** was exercised. `csrxchg` semantics are the same on real Loongson
  hardware, but nothing was run on board.
- The `-smp 2` batch is only 0/8 with **no frozen criterion**; it is not proof that the SMP
  intermittent halt is fixed. The debt table records the reading, not a conclusion.
- The original §5.13.4 instance (`frame@0x003071d0`, `s_pi_chain_stack_mid`, `ra=0`) is a
  mid task returning from its entry function -- a different family from the two above and
  still governed by the previous section's verdict.

## 11. Open-source CPU simulators: ARM / RISC-V / LoongArch, with MMU and with MPU (2026-11-19)

This section does not rank simulators by reputation. It answers two narrower questions:
which machines can *this Windows box* start today, and what does it cost to run a
**third ISA family**. Evidence is graded three ways and the grades must not be mixed:

- **local measurement**: a command was run on this machine today, output reproducible;
- **repo / release-page fact**: an upstream file or API was read, nothing executed;
- **unverified**: candidate only, not evidence.

### 11.1 Local measurement: what QEMU 9.2.3 can start

```bash
$ ls D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-*.exe | wc -l
58
$ qemu-system-arm.exe -M help
lm3s6965evb / lm3s811evb   Stellaris boards (Cortex-M3)
microbit                   BBC micro:bit (Cortex-M0)
mps2-an385/an386/an500     ARM MPS2: Cortex-M3 / M4 / M7
mps2-an505/an511/an521     Cortex-M33 / DesignStart M3 / dual Cortex-M33
musca-a, musca-b1          dual Cortex-M33
netduino2, netduinoplus2   Cortex-M3 / M4
olimex-stm32-h405          Cortex-M4
stm32vldiscovery           Cortex-M3
versatileab, versatilepb   ARM926EJ-S
vexpress-a9, vexpress-a15  Cortex-A9 / A15
virt-*                     ARM Virtual Machine
$ qemu-system-aarch64.exe -M help   # mps3-an524/an536/an547, sbsa-ref, virt, raspi0..4b, vexpress-a9/a15
$ qemu-system-riscv32.exe -M help   # opentitan, sifive_e, sifive_u, spike, virt
$ qemu-system-loongarch64.exe -M help  # virt only
$ qemu-system-arm.exe -accel help   # tcg
```

Two direct conclusions:

1. **Windows official builds are TCG-only** (`-accel help` lists only `tcg`), so host
   speed is not a selection criterion.
2. **ARM has by far the densest machine list**, and `kernelsrc/port/arm/` already holds
   cortex-m3 / cortex-m4 / cortex-m7 ports (SysTick, PendSV, SVC, MPU branches) —
   yet `example/` has **no** QEMU ARM target, only `qemu_riscv32`, `qemu_loongarch64`,
   `qemu_loongarch32` and three STM32 hardware boards.

### 11.2 Where MMU and MPU actually live

| Mechanism | Machines present locally | Relation to our code |
|---|---|---|
| MPU (PMSAv7) | `mps2-an385/an386/an500/an505`, `netduino2/plus2`, `stm32vldiscovery`, `lm3s*` | `ARKRTOS_USE_MPU` code already written in the Cortex-M ports, never executed in a simulator |
| MMU (VMSA) | `vexpress-a9`, `vexpress-a15`, `aarch64 virt`, `sbsa-ref` | Needs exception levels, page tables, TLB maintenance; several times the MPU effort |
| RISC-V MMU (Sv32/39/48) | `riscv32/64 virt`, `sifive_u` | rv32 already runs (no-MMU path); rv64 needs 64-bit `long` |
| RISC-V PMP | every RISC-V machine (`sifive_e` has no MMU) | usable as a "physical protection without MMU" control |
| LoongArch software TLB | `loongarch64 virt` (la464 / la132) | already runs, process model and ELF loading included |

### 11.3 Candidate list

| Project | License | Windows | MMU | MPU | Cost for this repo | Evidence |
|---|---|---|---|---|---|---|
| QEMU 9.2.3 (installed) | GPL-2.0 | official w64 build, in use | yes | yes | 0, board only | local measurement |
| Upstream QEMU master / 11.x built locally | GPL-2.0 | needs MSYS2 or a Linux host | yes | yes | high (whole host toolchain) | repo fact: `target/loongarch/Kconfig` has LOONGARCH64 only |
| `la32r-QEMU` | GPL-2.0 | Linux/Mac assets only | no | no | medium (needs Linux/WSL) | release API |
| Renode | Apache-2.0 | Windows installer | yes (external models) | yes (Cortex-M) | medium: `.repl` platform + UART mapping | upstream docs, not installed here |
| TinyEMU | MIT | source builds with mingw; official assets Linux/JS | yes (RV32/64) | no | RISC-V only | Windows binary unverified |
| rv32emu | MIT | build from source (MSYS2/mingw) | yes (Sv32) | no | medium: RV32IMAFC + virtio | unverified |
| mini-rv32ima | permissive, single header | any C compiler | **no** | no | low, but cannot isolate apps | unverified |
| Spike | BSD | mainly Linux | yes | no | reference ISS, no peripherals | unverified |
| SkyEye | GPL-2.0 | Windows build exists | yes | partial | old code base | unverified |
| Unicorn | GPL-2.0 | Windows wheels | yes (CPU) | yes (CPU) | **CPU core only, no board** | unverified |

Hard rule for reading this table: **"supports architecture X" is not "runs our image".**
We need specific peripherals (CMSDK APB UART, CLINT/ACLINT, PLIC, 16550) plus fixed load
addresses and boot conventions; instruction-set-only simulators run computation, not a
kernel that prints.

### 11.4 Recommended order (by existing port times cost, not by fame)

1. **`mps2-an385` (Cortex-M3 + MPU)** — shortest path: the port is already written;
   what is missing is a board (CMSDK APB UART0 at `0x40004000`), a startup file and a
   linker script. It gives the repo its first **third ISA family** under simulation and
   the only place where the MPU protection paths can be exercised.
2. **`riscv64 virt` (Sv39)** — rv32imac already runs; rv64 is mostly `long`/pointer
   width, `-mcmodel=medany` and page tables.
3. **`aarch64 virt` (EL1/EL0)** — highest payoff for MMU isolation cross-checks, highest cost.
4. **LA32** — carrier self-built on 2026-12-02 (§6.1.4) and running at the MCU tier (§6.1.5); this older ranking predates it.

### 11.5 Verdicts and forbidden readings

- `sim_machine_matrix_local` (the 58-emulator machine list) = **measured**, §11.1;
- `arm_sim_target_missing` (ARM port exists, no QEMU target) = **measured**;
- `next_sim_target_is_mps2_an385` = **a recommendation**, not a result, and not "done".

Forbidden readings: (1) "Renode/TinyEMU support RISC-V" does not mean our image boots
there; (2) "many simulators have an MMU" does not mean our MMU code is verified;
(3) nothing in this section was executed on Renode, TinyEMU, rv32emu, mini-rv32ima,
Spike, SkyEye or Unicorn — those rows are candidates only.

## 12. ARM Cortex-M4 bring-up (MPS2-AN386, 2026-11-19, executed on QEMU)

This lands item 1 of the recommendation in §11.4. The result first:

**the image runs on QEMU's `mps2-an386` model and produces readings for four
independent paths -- tick, task switch, SVC time, semaphore hand-off.** And in the
same breath: **this build does not verify the MPU**, because the MPU is explicitly
disabled here (why: §12.3). The two sentences belong together.

### 12.1 Why an386 rather than the an385 named in §11.4

§11.4 said `mps2-an385` (Cortex-M3 + MPU) because "`port/arm/cortex-m3` already has
SysTick, PendSV, SVC and MPU written". Reality stopped one step earlier:

| Target | Context-switch assembly | Compilable with `arm-none-eabi-gcc` |
|--------|-------------------------|-------------------------------------|
| `cortex-m3` | only `arkrtos_context.S` (Keil `AREA`/`PROC`) | no |
| `cortex-m4` | `arkrtos_context.S` + **`arkrtos_context_gcc.s`** (GNU as) | yes |
| `cortex-m7` | Keil only, like M3 | no |

The GNU toolchain does not accept Keil assembly syntax, so the M3 target could not
be brought up "with zero porting work": either write a GNU-as context switch for M3
(a new port file, i.e. a different task) or take M4. M4 is identical to M3 in
SysTick / PendSV / SVC / NVIC and is a superset of it instruction-wise, so **these
readings hold for the M3 boot chain as well, except for MPU and FPU.**

### 12.2 Machine facts (from QEMU 9.2.3 `hw/arm/mps2.c`)

| Item | Value |
|------|-------|
| SYSCLK | 25 MHz (also the UART `pclk`) |
| Image region | `0x00000000..0x003FFFFF` (4 MB), aliased at `0x00400000` |
| Data region | `0x20000000..0x203FFFFF` (4 MB) |
| Console | CMSDK APB UART0 @ `0x40004000` (`DATA 0x00`, `STATE 0x04` bit0 TXFULL, `CTRL 0x08`, `BAUDDIV 0x10`) |
| Timers | CMSDK timer0..3 @ `0x40000000 + i*0x1000`, IRQ 8..11 (unused; SysTick is used) |
| Load limit | `armv7m_load_kernel(cpu, kernel, 0, 0x400000)` |

**Do not pick the AN511 variant**: it puts ssram1 at `0x00400000` with 8 MB, so the
vector table would not land at address 0.

Cortex-M boot semantics differ from both RV32 and LA64: the hardware ignores
`ENTRY()` and reads the initial SP from `0x0` and the reset PC from `0x4`. The vector
table therefore has to sit *physically* first in the image, which is why the first
line of `.text` is `KEEP(*(.text.start))`. Without that KEEP, `--gc-sections` drops
the whole table as unreferenced and the linker reports nothing.

### 12.3 Why MPU / FPU are off in this build

`board/qemu_mps2_an386/arkrtos_board_config.h` writes FPU / MPU / PRIV as an
explicit 0. That is required, not laziness:

- `ARKRTOS_USE_FPU` / `ARKRTOS_USE_MPU` default to `ARKRTOS_ARCH_HAS_FPU` /
  `ARKRTOS_ARCH_HAS_MPU`, and both are 1 on M4. **Omitting the line turns them on**
  -- the "the default happens to match the intent" false-green shape this repo has
  already been bitten by once.
- This build uses `-mfloat-abi=soft`; enabling the FPU would only add a context save
  nobody uses.
- The MPU needs its own criteria (trigger an illegal access, prove it lands in
  MemManage), which is separate work. **So "it runs" here does not include the MPU.**

FS / VFS / SHELL / LOG / BLK / MINIAPP / POSIX / SOFTBUS / IMAGE_SIGN / SMP are off
too; only "tick + tasks + SVC + console" remains.

### 12.4 Readings and the four criteria

Excerpt of a 20-second run:

```
[ark] mps2-an386 cortex-m4 bring-up
[ark] task_a=1 task_b=2 sem=19922944 sysclk=25000000 tick_us=500
[A] round=0 tick=7 d_tick=7 ms=3 d_ms=3 ms_svc=5 svc_ok
[B] woke, round=1 tick=18
[A] round=1 tick=1014 d_tick=1007 ms=507 d_ms=504 ms_svc=507 svc_ok
...
[A] round=11 tick=11018 d_tick=1000 ms=5509 d_ms=500 ms_svc=5509 svc_ok
[B] woke, round=12 tick=11018
```

Size: `text 34304 / data 48 / bss 17072`.

1. **Tick**: steady-state `d_tick` in 990..1010. With `tick_us=500` and a 500 ms
   delay the expectation is 1000 ticks; measured 1000..1002.
2. **Delay**: steady-state `d_ms` in 490..515; measured 500..504.
3. **SVC reading**: `arkrtos_get_time_ms()` (via `svc #imm` and the kernel-side
   conversion) versus the caller-side `tick*500/1000`, sampled at the same instant,
   tolerance +-1 ms. Zero mismatches in 13 rounds, and `ms == tick*500/1000` holds
   every round -- the two conversions agree, rather than both being wrong together.
4. **Semaphore hand-off**: every wake of task B matches a round of task A, in order
   and without repeats -- PendSV context switching and the wait queue really work.

Plus one criterion only this family has: **the first 8 bytes of the image** must be
`SP=0x20400000` (top of RAM) and a reset PC inside the image region with the Thumb
bit set. That is what proves "the vector table is really at address 0", a boot
contract unique to M-profile (RV32/LA64 get this from the ELF entry point and simply
do not have this failure mode).

### 12.5 Verdict and boundaries

- `arm_cortex_m4_runs_on_qemu` = **executed on QEMU**. Evidence: the four criteria in
  §12.4, the image header, and `tools/qemu_m4_gate.py` green (13 checks).
- MPU / FPU / PRIV are off, so this is **not** a verification of either.
- QEMU is not silicon: timing, UART FIFO behaviour and post-reset peripheral defaults
  are QEMU's model. Do not write "runs on M4 hardware".
- No FS / SHELL here: the flash/shell stubs in
  `example/qemu_mps2_an386/kernel_stubs.c` return -1 by design, and the filesystem
  comes from the `ARKRTOS_USE_FS == 0` facade inside `kernelsrc/src/arkrtos_fs.c`
  (one implementation shared by every board without storage). The stubs carry
  compile-time guards: flipping the corresponding switch makes the build `#error`,
  so "switch on, implementation still a stub" cannot go green.

Forbidden readings:

1. "ARM family runs" is **not** "all three ISA families are verified in full-feature
   mode" -- this is the *minimal* tier, FS/SHELL/LOG/SMP all off, not comparable to
   the RV32/LA64 full builds;
2. "Cortex-M4 runs" is **not** "Cortex-M3 was verified" -- the M3 context switch
   exists only in Keil assembly and nothing on that path was compiled here (§12.1);
3. "runs on QEMU" is **not** "ready to flash an STM32" -- the board header carries
   `mps2-an386` values (UART at `0x40004000`, `SystemCoreClock` 25 MHz).

### 12.6 Traps hit this round (ordered by cost)

| Trap | Shape | Fix |
|------|-------|-----|
| `IRQn_Type` undefined | CMSIS `core_cm4.h` expects the device header to define it first; direct include explodes within 30 lines | define the full enum in our own device header before including |
| `SystemCoreClock` undeclared | this CMSIS version does not declare it; three references in the port layer fail | `extern` in the device header, define in the board C file |
| `__weak` undefined | this version only provides `__WEAK`; `__weak` used to come from the vendor HAL header | `#define __weak __attribute__((weak))` in the device header |
| lowercase `.s` skips the preprocessor | `arkrtos_context_gcc.s` contains `#if`; raw assembly treats it as a comment | compile with `-x assembler-with-cpp` |
| no libc under `-nostdlib` | no `snprintf` / `memcpy` | ship a minimal `libc_shim.c` (same source as RV32/LA64) |
| `arkrtos_dev_board_init` missing | `arkrtos_kernel_module_init()` calls it unconditionally | explicit empty stub in the board C file, with a comment saying "no registerable device in this tier" |
| `-kernel` rejects absolute paths | the repo path has Chinese characters and QEMU uses the narrow API | `cd` into the build dir and pass the file name only |
| the fs facade was `filter-out`ed | the Makefile copied RV32's exclusion of `arkrtos_fs.c`, which is exactly the symbol source when FS=0 | add it back to `SRCS_C` explicitly, plus the `-DLFS_NO_*` switches the littlefs config header asserts |
## 14. i.MX6ULL (Cortex-A7) carrier: `mcimx6ul-evk` works (2026-11-29, executed on QEMU)

### 14.1 Why this section exists

None of the existing lines (RV32, LA64, LA32 and the MPS2-AN386
Cortex-M4 of §12) covers **ARM32 + MMU + 512 MiB DDR + board peripherals**. Before
writing any port for i.MX6ULL, the first gate is: *can this machine's QEMU bring up
a Cortex-A7 and get characters out of the UART?* Otherwise every later failure is
ambiguous between "port is wrong" and "carrier is wrong".

### 14.2 Facts: no Ubuntu VM and no 100ask QEMU binary needed

| Question | Fact | Evidence |
|---|---|---|
| Does the 100ask download contain a QEMU binary? | **No** | `D:/BaiduNetdiskDownload/04_100ask_imx6ull-qemu/` holds only: the manual (docx), `100ask-vmware_ubuntu18.04.7z` (2.9 GB), and `01_Tools/01_Tools.zip` (VMware / MobaXterm / FileZilla / SD Formatter / win32diskimager / Qt Creator; password `100ask.org`) |
| Where does their QEMU come from? | Built inside Ubuntu 18.04, i.e. a **Linux build** | manual: `git clone https://e.coding.net/weidongshan/ubuntu-18.04_imx6ul_qemu_system.git`, launchers `qemu-imx6ull-gui.sh` / `-nogui.sh` |
| Who defines the machine name? | **Upstream QEMU**, not 100ask | `mcimx6ul-evk` is listed verbatim by QEMU 9.2.3: `Freescale i.MX6UL Evaluation Kit (Cortex-A7)` |
| Does it work here? | **Yes** — same machine, `cortex-a7` CPU present | `qemu-system-arm -M help` and `-cpu help` both match |

So this round introduces no Ubuntu VM and copies no QEMU binary: it uses the
QEMU 9.2.3 already on this machine (`D:/AItools/msys2/msys64/ucrt64/bin`).
The unified local layout and launchers (`bin/ark-qemu-selfcheck.sh`,
`bin/ark-qemu-arm-imx6ull.sh`, `bin/ark-qemu-loongarch64.sh`) are documented in
that directory's `README.md`; that is a **host toolchain fact**, not repo content.

**Cost (stated, not glossed)**: what 100ask changed relative to upstream is
**visual peripherals** — LCD, touch, LED, keys, at24cxx (EEPROM), NIC. Upstream
9.2.3 has none of those models. Kernel / ABI / load-chain work does not need them.

### 14.3 Measured reading (2026-11-29, QEMU 9.2.3 win64)

Toolchain `arm-none-eabi-gcc 8.2.1`, flags `-mcpu=cortex-a7 -marm`. Program:
`tools/imx6ul_probe/` (three files, `-nostdlib -nostartfiles -ffreestanding`, MMU off).

```
$ bash tools/imx6ul_probe/probe.sh
gcc  : 8.2.1  (/d/env/tools/gnu_gcc/arm_gcc/bin/arm-none-eabi-gcc.exe)
qemu : QEMU emulator version 9.2.3
--- serial output ---
hello from mcimx6ul-evk cortex-a7
probe: uart1=0x02020000 sp=0x9ff00000
1611469364
--------------------
IMX6UL-PROBE OK
```

The three lines prove, in order: machine name and CPU class; that UART1 base
`0x02020000` and stack top `0x9FF00000` took effect; that the decimal printer is
correct (`0x600D1234` = 1611469364). `rc=124` from `timeout 8` is the normal path
(the probe ends in an infinite loop).

### 14.4 Traps hit this round (ordered by cost)

| Trap | Shape | Fix |
|---|---|---|
| **QEMU leaves SP = 0 when starting the A7** | the first `push {r4,lr}` writes `0xFFFFFFF8` → Data Abort (`ESR 0x9600007f`, `DFSR 0x808`); the vector table at `0x0` is all zeros, so it lands in a loop at `IFAR 0x18000` with no UART output at all | first instruction of `start.S` is `ldr sp, =0x9FF00000` (RAM top `0xA0000000` minus 1 MiB); `_reset` must sit first in `.text.start` |
| **Never poll the UART status bits** | `USR1`(+0x94) / `USR2`(+0x98) TX-ready bits never get set ⇒ spins forever, looking like "UART misconfigured" | write `UTXD`(+0x40) then a 2000-iteration spin; enough for slow prints |
| **QEMU's narrow-character path API** | `-kernel` with an absolute path containing Chinese characters (`D:\工作\git_project\ark rtos`) fails | `cd` into the build dir and pass the bare file name |
| QEMU monitor over a pipe | piped `info mtree` is eaten by readline into `nfo` ⇒ `unknown command` | use `-qmp stdio` if you need the memory map |

### 14.5 Boundaries (what this must not be read as)

1. **This is an L2 carrier, not real hardware.** Per
   [verification carrier levels](验证载体分级.en.md), it cannot be promoted to L3
   and cannot replace board-level readings.
2. It proves **the carrier works**, not that Ark runs on i.MX6ULL, and not that a
   Linux `zImage` + `rootfs.img` boots (neither artifact is at hand; no dtb check).
3. No LCD / touch / LED / EEPROM / NIC models exist (§14.2 cost).
4. The probe does not enable the MMU, the clock tree, or exception vectors — that
   is port work, not carrier work.

### 14.6 Next (not started; scope must be fixed first)

`kernelsrc/port/arm/cortex-a7` (VBAR vectors, MMU page tables and `pmap` backend,
GIC-400, i.MX GPT/EPIT timer, UART1 console) → `board/imx6ull_100ask` (DDR
`0x80000000` linker script, `-kernel` boot convention, `ttymxc0` console) → and only
then user mode and the ABI question: **ARM32 syscall numbers are a completely
different numbering from the asm-generic set** (`write`=4, `read`=3, `exit`=1,
`mmap2`=192, …), so the existing `LX_SYS_*` table cannot be reused as-is.

## 15. Cortex-A7 platform layer (M1): MMU / GIC / generic timer

§14 only answered "the carrier prints". This section is one step up: the first layer
of `kernelsrc/port/arm/cortex-a7/` actually produces readings on `mcimx6ul-evk`.
**It is not the Ark port yet** — no task switching, no SVC semantics, no syscalls.
It only proves the ground the port will stand on is solid.

### 15.1 Files

| File | Contents |
|---|---|
| `kernelsrc/port/arm/cortex-a7/arkrtos_a7_platform.h` | console / MMU / vectors / GIC / GPT / generic-timer entry points |
| `kernelsrc/port/arm/cortex-a7/arkrtos_a7_platform.c` | implementation (UART1 direct write, identity section map, GIC-400, GPT free-run, CNTP tick) |
| `example/qemu_imx6ull/start.S` | reset entry (SP first), 8 vectors, IRQ and FIQ **share** one dispatcher |
| `example/qemu_imx6ull/main.c` | self-check readings and the verdict `IMX6ULL-BOOT OK` |
| `example/qemu_imx6ull/link.ld` | `.text.start` first, `__stack_top = 0x9F000000` |
| `example/qemu_imx6ull/Makefile` | `make -f example/qemu_imx6ull/Makefile [run]` |
| `tools/qemu_a7_boot_gate.py` | gate: build + QEMU run + four reading classes, with a judge self-check |

### 15.2 Measured readings

```
$ make -f example/qemu_imx6ull/Makefile run        # carries -icount shift=auto
[imx6ull] Ark platform bring-up (Cortex-A7, mcimx6ul-evk)
[imx6ull] vbar = 0x80000000
[imx6ull] sctlr = 0xc50079
[imx6ull] mmu: on
[imx6ull] gic: dist=0xa01000 cpu=0xa02000 enabled, se=1
[imx6ull] gpt: base = 0x2098000
[imx6ull] gpt: cnt a = 0x3
[imx6ull] gpt: cnt b = 0x74049
[imx6ull] cntfrq = 62500000
[imx6ull] tick reload = 62500
[imx6ull] irq: count = 21
[imx6ull] irq: last iar = 0x1d
[imx6ull] irq: spurious = 0
[imx6ull] tick: ppi = 29
[imx6ull] tick: counts/tick min = 62521
[imx6ull] tick: counts/tick max = 62530
[imx6ull] IMX6ULL-BOOT OK
```

Item by item: `vbar` is our vector table; `sctlr.M = 1` with console still alive means
translation works and the map is right (a wrong table aborts on the first fetch);
`last iar = 0x1d` is PPI 29 and `spurious = 0` means no phantom interrupts;
`counts/tick` is the inter-tick period measured by stamping CNTPCT **inside the
handler**, 62521–62530 against 62500 is < 0.02 % error.

### 15.3 Four root causes (the kind that look like something else)

| Symptom | Root cause | Fix |
|---|---|---|
| pending bit set, `IAR` returns `0x3FF`, CPU never takes the exception | the interrupt sits in **group0**, and group0 is signalled as **nFIQ** in the secure world while we only did `cpsie i` | use group0 and let `_irq` / `_fiq` share one entry (real silicon takes the FIQ vector, QEMU takes the IRQ vector; the layer above only sees "IRQ N arrived") |
| after switching to group1, `IAR/HPPIR` return **1022** and still nothing | in GICv2, 1022 = "the group this interrupt belongs to is not signalled by this interface"; QEMU's A7MPCore model behaves exactly that way for group1 while group0 is delivered as nIRQ | use group0 only (see previous row) |
| writing `CNTP_TVAL/CTL` sets **bit29** of `GICD_ISPEND0`, not bit30 | CP15 `CNTP_*` in ARMv7 is banked by security state: after reset SCR.NS=0, so `CNTP_*` is the **secure** physical timer whose interrupt is PPI 29; PPI 30 is the non-secure physical timer (the number Linux sees in the NS world) | `A7_TIMER_PPI = 29` and `A7_TIMER_PPI_NS = 30`, both enabled, dispatcher accepts both, the self-check prints which one fires |
| first interrupt arrives, then never again | `GICD_ICFGR` reset value is `0xAAAAAAAA` (all **edge**) while the generic timer holds its line **level** | `a7_gic_enable_irq()` clears the two config bits to level |
| tick period wanders between 1 and 5 periods | without `-icount`, QEMU's virtual clock follows host wall time and timer expiry is only checked at TB boundaries — that measures host jitter, not the kernel period | gate and `make run` always pass `-icount shift=auto`; virtual time is pinned to instruction count and the same ELF reproduces |

Two more facts confirmed here (same as §14): QEMU's `imx_gpt` model uses the old i.MX
register layout (`SWR@15`, `OM1@20-22`), not the i.MX6UL manual one (`OM@12:10`,
`SWR@31`), so **GPT is only a free-run counter sanity check and is not the tick
source**; the tick uses the ARMv7 architectural timer (CNTP), independent of the SoC
clock tree.

### 15.4 Gate

`tools/qemu_a7_boot_gate.py` → the `imx6ul-boot` entry in `ci_gate.py`. Criteria: MMU
on with a live console, `IAR = 0x1d`, `spurious = 0`, `counts/tick` within 62500±64,
the two GPT readings differ, last line `IMX6ULL-BOOT OK`; the judge runs a synthetic
log self-check (missing line, out-of-range period, frozen GPT, self-declared FAIL,
MMU off — all five degradations must be caught).

The `±64` here is the same tolerance as `TICK_TOL` in `main.c`; change one and change
the other.

### 15.5 Boundaries

1. **L2 carrier, not silicon** ([carrier levels](验证载体分级.en.md)); cannot be
   promoted to L3.
2. MMU only turns on `SCTLR.M`; **D-cache and I-cache stay off** (cache needs
   clean/invalidate and page-attribute writeback — that is M2).
3. No Ark kernel: no task switch, no SVC frame, no syscall, no tick consumer.
4. Single core; SGI/PPI routing for SMP is not covered.

### 15.6 Next

1. `kernelsrc/port/arm/cortex-a7/arkrtos_port.c`: implement the HAL contract (SVC
   frame, task stack init, critical sections, tick interface,
   `arkrtos_port_switch_task`);
2. `board/imx6ull_100ask`: DDR `0x80000000` linker script, `-kernel` boot convention,
   `ttymxc0` console, `arkrtos_board_config.h`;
3. only then user mode and the Linux ABI: **ARM32 syscall numbers are a completely
   different numbering from the asm-generic set** (`write`=4, `read`=3, `exit`=1,
   `mmap2`=192, …), so the existing `LX_SYS_*` table cannot be reused.


## 16. Cortex-A7 kernel bring-up: tick / task switch / SVC running on `mcimx6ul-evk`

§15 stopped at "the platform layer prints readings". This section goes one step up:
`example/qemu_imx6ull_ark/` links **`kernelsrc` itself** — scheduler, semaphores,
tick consumers and the SVC dispatcher all run; only the console and board constants
are swapped for QEMU. This is the first time the A7 runs as an *Ark kernel*.

### 16.1 Files

| File | Contents |
|---|---|
| `kernelsrc/port/arm/cortex-a7/arkrtos_context.S` | 8 vectors; **cross-mode entry** (IRQ/FIQ, SRSDB into the SVC stack) and **same-mode entry** (SVC/reset, explicit frame); `arkrtos_port_switch_task_inline` (build frame in place + rfeia); `arkrtos_port_resume_task` |
| `kernelsrc/port/arm/cortex-a7/arkrtos_port.c` | HAL contract: trap dispatch, tick interface, critical sections, GIC/CP15 helpers, stack-frame init |
| `board/imx6ull_100ask/arkrtos_board_config.h` | board constants: DDR `0x80000000`, `ttymxc0`, `ARKRTOS_MACHINE_TIMER_HZ 62500000`, stack guard on, MPU/FPU/SMP off |
| `example/qemu_imx6ull_ark/{main.c,start.S,link.ld,libc_shim.c,kernel_stubs.c}` | boot, the three-task A/B/idle reading program, linker script |
| `example/qemu_imx6ull_ark/Makefile` | `make -f example/qemu_imx6ull_ark/Makefile [run]`, `QEMU_ICOUNT ?= shift=3` |
| `tools/qemu_a7_kernel_gate.py` | gate: build + 60 s run + four reading classes, with a judge self-check |

### 16.2 Measured readings (2026-11-29, `-icount shift=3`, 512-word task stacks)

```
[a7] gic enabled, typer=00000404 timer ppi=29/30 vbar=80000080

[ark] mcimx6ul-evk cortex-a7 bring-up
[ark] task_a=1 task_b=2 sem=19922944 sysclk=62500000 tick_us=500
[A] round=0 tick=0 d_tick=0 ms=0 d_ms=0 ms_svc=3 svc_ok
[B] woke, round=1 tick=16
[A] round=1 tick=1011 d_tick=1011 ms=505 d_ms=505 ms_svc=510 svc_ok
[B] woke, round=2 tick=1029
...
[A] round=25 tick=25351 d_tick=1015 ms=12675 d_ms=507 ms_svc=12680 svc_ok
[B] woke, round=26 tick=25370
```

40 s of wall-clock run: 26 `[A]` rounds, 26 `[B] woke`, all `svc_ok`, no
`[A7 FATAL]`, no `[STK]`. The accounting: `d_tick` is ticks per round (500 ms),
expected `500 ms / 500 µs = 1000`, measured 1011–1015 (+1.1 %–1.5 %, from the print
itself straddling ticks); `d_ms` expected 500, measured 505–508; `ms_svc` (time read
through SVC) tracks `ms` (user-side reading) within 5 ms every round. **All three
must hold together**: any one alone can be produced by a different bug.

### 16.3 Five root causes (each looks like something else)

| Symptom | Root cause | Fix |
|---|---|---|
| after a synchronous exception taken from SVC, return goes to garbage (`pc=0x80202BD4`, `lr=&s_sem`) | **SRSDB has architecturally UNPREDICTABLE behaviour when the target mode equals the current mode.** Tasks here run in SVC, so SVC/UNDEF/PABT are all "SVC into SVC" and SRSDB hits exactly that path. QEMU 9.2 measurably writes LR/SPSR at `sp-8`/`sp-4` but **does not write back sp**, so the frame base sits 8 bytes too high and PC/CPSR land in the r12/lr slots | split entries by the mode at entry: cross-mode (IRQ/FIQ/UND/ABT) uses SRSDB, same-mode (SVC/reset) builds the same 16-word frame explicitly with `sub sp,#64` + `stmia` |
| the abort handler aborts on itself, endless loop (GDB: `sp=0xf7b8a8c0`, mode 0x17) | UND/PABT/DABT were initially classified as "same mode", so the entry did `sub sp,#64` in its own ABT mode — using **`sp_abt`, which was never initialised** | classify UND/ABT as **cross-mode** (they have their own bank); the frame still lands on the SVC stack |
| in-place switch gets interrupted by the tick on its very first instruction and the frame is corrupted | `cpsid if` came after switching stacks / building the frame. CPSID modifies the CPSR of the **current mode**, and that is exactly the CPSR restored on return | `arkrtos_port_switch_task_inline` starts with `cpsid if` |
| occasional re-entry / stack wobble while in a trap | the critical-section exit called `cpsie i`, but we are still inside the trap; re-enabling IRQs there lets an IRQ land on an unsettled frame | `arkrtos_port_enable_irq()` returns immediately when `s_in_trap != 0` (same shape as the LoongArch64 port) and `exit_critical` calls it |
| with `-icount shift=auto`, a "1 instruction = 1 tick" storm ends in `[A7 FATAL] dabt` | `shift=auto` back-computes the shift from measured instruction throughput, but idle is a **WFI loop** and icount's `sleep=on` counts WFI stalls as virtual time ⇒ auto estimates an enormous shift ⇒ every instruction straddles a 500 µs tick. **This is a measurement-setup issue, not a kernel defect** | pin `-icount shift=3` (1 insn = 8 ns ≈ 125 MIPS, same order as the real A7 rate under QEMU); control experiment: 512- and 2048-word stacks both crash with auto, 512 words with shift=3 is stable for 40 s — so it depends on shift, not on stack size |

Frame layout (16 words / 64 B, byte-identical from both entries, and identical to
`arkrtos_port_stack_init()`):

```
words 0..7  r0..r7        words 8..12  r8..r12
word 13     lr (interrupted)   word 14  PC (exception return address)   word 15  CPSR
```

In `A7_TRAP_XMODE` both `stmia sp,{r0-r12,lr}` and the exit `ldmia sp,{r0-r12,lr}`
**have no `!`** (measured encoding `e89d5fff`, W=0), so `add sp,#56` lands sp exactly
on the PC slot for `rfeia sp!` to read [56]/[60]. For IRQs frame[14] means `LR_irq`
(interrupted instruction + 4); do not read it as an exact PC while debugging.

### 16.3.1 Sixth root cause: the critical-section exit had the I bit inverted (2026-12-01)

How it surfaced: while reconciling the Linux driver shim's shared lines / threaded
bottom halves on QEMU, `[IRQSHARE] a=0` and `[IRQTHREAD] hard=0` — the injected SGI
was pending, but the handler only ran at the **next `putc`**, so the readouts moved
with code layout (the same code flipped from pass to fail just by reordering a demo).

| Symptom | Root cause | Fix |
|---|---|---|
| Readings right after an SGI injection are sometimes right, sometimes 0; a pure compute spin (even with `wfi`) does not help; they only settle after some print | `arkrtos_port_exit_critical()` read `if (state & A7_CPSR_I_BIT) enable_irq()`. On A-profile CPSR.I is **1 = masked**, the opposite polarity of LoongArch's `CRMD.IE` and RISC-V's `mstatus.MIE` (**1 = enabled**) ⇒ after a critical section entered from the *enabled* state, interrupts were never turned back on (a task would then silently stop taking ticks and lose preemption), while one entered from the *masked* state opened them on exit. Reset leaves I=1, so the main flow only got interrupts as a side effect of some `putc` entering a critical section while already masked | invert the condition to `if ((state & A7_CPSR_I_BIT) == 0u)` and call `arkrtos_port_enable_irq()` explicitly at the end of port init (after GIC/timer setup): turning interrupts on after reset must be a deliberate step, not a critical-section side effect |

After the fix, the same code passes three runs in a row with `[IRQSHARE] a=1 b=1`
and `[IRQTHREAD] hard=1` regardless of layout; all eleven A7 readout groups (GPIO /
gpiod / regmap / pinctrl / DMA / scatterlist / shared line / threaded half) are green.
Lesson: **when porting across architectures, bit polarity is part of the contract** —
every bit of an `enter/exit_critical` return value has to be checked against that
architecture's manual instead of copied from another port's "intuition".

### 16.4 Gate

`tools/qemu_a7_kernel_gate.py` → the `imx6ul-kernel` entry in `ci_gate.py`. Criteria:
`[A] round` ≥ 6, `[B] woke` ≥ 5, `svc_ok` ≥ 5 with no `SVC_MISMATCH`,
`d_tick ∈ 1000±100`, `d_ms ∈ 500±30`, no `[A7 FATAL]` / `[STK]`, and the last line
`QEMU-A7-KERNEL-GATE OK`; the judge runs a synthetic-log self-check (fatal, SVC
mismatch, d_tick out of range, d_ms out of range, too few A rounds, too few B wakes,
STK alarm — seven degradations must all be caught). Missing toolchain or QEMU is a
hard FAIL — skipping would turn "not verified" into "passed".

### 16.5 Boundaries (what this must not be read as)

1. **L2 carrier, not silicon** ([carrier levels](验证载体分级.en.md)). `-icount` gives
   determinism, not device timing.
2. Tasks run in **SVC privileged mode**: r13 for User mode is a different bank and
   this tier (`ARKRTOS_USE_PRIV=0`) neither saves nor switches it. §17's `PRIV=1` tier
   fills both in (18-word frames + per-task r13_usr), but that tier still has a global
   trap stack and no per-task page tables.
3. **No VFP/NEON context** (`ARKRTOS_USE_FPU=0`), no per-task MMU page tables, no
   fault recovery (UND/ABT dump the site and `wfi`; nothing pretends to recover).
4. Single core. SMP, GIC SGI routing and cache maintenance (D/I-cache stay off) are
   not covered.
5. **No Linux-ABI conclusion whatsoever**: the ARM32 syscall numbering (`write`=4,
   `read`=3, `exit`=1, `mmap2`=192, …) is completely different from the existing
   `LX_SYS_*` table; user mode and the ABI are later tiers.

### 16.6 Next

1. ~~User mode + per-task SVC stacks~~: user mode and per-task r13_usr landed in §17;
   per-task SVC/trap stacks are **still missing** (global 4 KB today) and stay tracked
   under §17.7;
2. VFP/NEON context save (lazy save + FPEXC/FPSCR);
3. per-task MMU page tables (M2, together with the cache maintenance noted in §15.5);
4. hooking up fault recovery (`arkrtos_fault_record` on A-profile);
5. ARM EABI numbering + musl dynamic loading (`PT_INTERP` / `PT_DYNAMIC`).

## 17. Cortex-A7 User mode: per-task r13_usr + 18-word frames + SVC from user

§16 ran all three tasks in SVC(0x13). This section puts `task_u` in **User(0x10)**, so
"an unprivileged task can issue a syscall, be interrupted, be switched away and come
back" runs for the first time. The switch is `ARKRTOS_USE_PRIV` (default 0; both
`PRIV=0` and `PRIV=1` tiers coexist — see 17.5).

### 17.1 Why User mode is a magnitude harder on A-profile than on M-profile

Cortex-M user/privileged thread mode **share r13** (main vs process stack selected by
`CONTROL.SPSEL`), so "the user task's stack pointer" follows the task for free.
Cortex-A is not like that:

- `r13_usr` / `r14_usr` are **CPU banks**: no C code can read or write them, and
  `stmia` cannot target them. `cps #0x1F` (System, which shares the bank) reads them
  indirectly — but the `CPS` instruction itself is UNDEF *in* User mode.
- Therefore the user sp must be stored **per task, inside the frame** (word 13), and
  moved in/out of `r13_usr` by assembly on every entry/exit.
- The frame grows from 16 to **18 words / 72 bytes**: one extra word for the user sp
  plus one reserved.

### 17.2 The 18-word frame

| Word | Content | Byte offset |
|---|---|---|
| 0..12 | r0–r12 | 0 / 48 |
| 13 | **user sp (usp)**; 0 for kernel frames | 52 |
| 14 | interrupted lr | 56 |
| 15 | reserved (`A7_BOOT_MAGIC 0x00A7B007` marks a first-entry frame) | 60 |
| 16 | PC (exception return address) | 64 |
| 17 | CPSR | 68 |

Both entries (cross-mode SRSDB / same-mode explicit build) stay byte-for-byte
isomorphic; only three things changed: `sub sp,#72`, the exit's `add sp,#64` followed
by `rfeia sp!` (PC/CPSR sit at 64/68), and **word 15 must be written explicitly** — it
distinguishes "first entry" from "resume", and a stale value cross-talks the check
(root cause 3 in 17.4).

### 17.3 First entry and per-switch handover

- **First entry**: `arkrtos_port_stack_init()` builds the frame with
  `PC = task entry` and `word15 = A7_BOOT_MAGIC`; the first time the task is switched
  in, `a7_first_entry_fixup()` rewrites the frame (word 13 = frame base, i.e. the user
  stack top; word 17 = `0x00000010`, User). From there the `A7_EXIT` User branch
  installs `r13_usr` and `rfeia`s down to User — the very same path as "returning to a
  user task from SVC", with no dedicated trampoline (the old `a7_user_bootstrap` is
  deleted; see §18.3 item 1 for why).
- **Per switch**: `A7_EXIT` inspects the mode bits of word 17; for 0x10 it moves word
  13 into `r13_usr` (via System mode), loads word 14 into `lr`, then
  `ldmia sp,{r0-r12}` and `rfeia`.
- **Interrupted context**: when IRQ/UND/ABT arrive from User, r13/r14 live in the User
  bank; the entry macro borrows System mode (`cps #0x1F`) to read them into words
  13/14 (r0–r12 are already stacked at that point, so they are free as scratch).

### 17.4 Four root causes

| Symptom | Root cause | Fix |
|---|---|---|
| Crash site shows `r3=0x00000013` (the restored r3 was overwritten with the SVC mode number) | The old `A7_EXIT` tested the mode bits with `r3` **after** the caller's `ldmia sp,{r0-r12}`. **Never use a restored register as scratch after restoring the context** | Move `ldmia sp,{r0-r12}` into the macro, after the mode test and r13_usr install; test with r0 |
| Right after `[U] round=0`: `UNDEF pc=0x8000BFD4 psr=0x20000010` (mode bits 0x10 = User) | The user task called the kernel-side `arkrtos_task_wait_internal()`, which executes `cps`/`rfeia`/interrupt masking — **all UNDEF in User mode** | User tasks must use the SVC flavour `arkrtos_task_wait()`; that is an implementation constraint of unprivileged code, not a style choice |
| With forensic prints on: "one interrupt per instruction" | **Printing over UART inside the interrupt**: ~2000 busy-wait loops per character, which under `-icount shift=3` advances virtual time by milliseconds ≫ the 500 µs tick period ⇒ the comparator is already due again. It looks like a storm and pushes execution onto a path unrelated to the real defect | Debug prints must be switchable (`A7_DBG`, default 0); **never run regressions with them on** |
| First-entry detection occasionally cross-talked | `A7_TRAP_XMODE` never wrote word 15 (PAD), so it held a stale value that collided with `A7_BOOT_MAGIC` | XMODE entry now does `mov r0,#0 / str r0,[sp,#A7_OFF_PAD]`, matching the other entry |

### 17.5 Measured readings (2026-11-29, 20 s, `-icount shift=3`)

`PRIV=0` (kernel tier): 13 A/B rounds, all `svc_ok`; `PRIV=1` (user tier) adds 14
`[U]` lines:

```
[ark] task_a=1 task_b=2 task_u=3 sem=19922944 sysclk=62500000 tick_us=500
[A] round=0 tick=0 d_tick=0 ms=0 d_ms=0 ms_svc=3 svc_ok
[B] woke, round=1 tick=16
[U] round=0 mode=user svc_from_user=0 ms=12
[A] round=1 tick=1011 d_tick=1011 ms=505 d_ms=505 ms_svc=510 svc_ok
[U] round=1 mode=user svc_from_user=2 ms=519
...
[U] round=13 mode=user svc_from_user=26 ms=6603
```

Three criteria must hold together: `mode=user` (the frame's CPSR mode bits really are
0x10), `svc_from_user` **+2 per round** (`arkrtos_get_time_ms` plus
`arkrtos_task_wait`, both issued from User), and `ms` monotonic and consistent with
the A tier.

> With the §18 fault task `task_f` in the same image there are two user tasks, and the
> global `svc_from_user` is stirred into a +2/+3 alternation by `task_f`'s once-a-second
> `task_wait`. The gate therefore judges the **per-task bucket** `svc_self` (each `[U]`
> line prints both `svc_from_user=` and `svc_self=`); see §18.5. The reading above was
> taken with a single user task, so it only has the global column.

### 17.6 Gate

`tools/qemu_a7_kernel_gate.py` now builds and runs both tiers: tier 1 (PRIV=0) checks
the four §16 readings; tier 2 (PRIV=1) re-runs the same criteria and additionally
requires `[U]` rounds ≥ 5, a constant `svc_from_user` step of 2, a final value ≥
2×(rounds-1) and monotonic `ms`. The judge's self-check grew to nine degradations
(added: no `[U]` in the user tier, step ≠ 2, non-monotonic `ms`, FATAL in the user
tier).

### 17.7 Boundaries (what this must not be read as)

1. User mode is proven only up to "runs, issues SVC, gets switched back": there are
   **no per-task SVC/trap stacks** (the trap stack is still the global 4 KB
   `a7_trap_stack`) and no user memory isolation (per-task MMU tables are not done).
2. In **this tier** a user-mode fault is still fatal (UNDEF/ABT dump the site and
   `wfi`): the §18 recovery path is behind its own switch `ARKRTOS_USE_A7_USER_FAULT`,
   default 0.
3. The trap stack is 4 KB and global: nested traps inside a user task share it, and
   the depth bound is not modelled.
4. No VFP/NEON context save (`ARKRTOS_USE_FPU=0`), so user tasks may not use floats.
5. No Linux-ABI conclusion: this tier only proves the "unprivileged + syscall"
   mechanism works.

## 18. Cortex-A7 user-mode fault recovery: restart the task on UNDEF/ABT instead of halting

§17 stopped at "runs and can SVC"; a user task shooting itself in the foot (illegal
instruction, illegal address) still parked the whole machine in `wfi`. This section
closes that gap: switch `ARKRTOS_USE_A7_USER_FAULT` (default 0, wired as
`UFAULT ?= $(PRIV)` in `example/qemu_imx6ull_ark/Makefile`, so the user tier has it on),
whose semantics are **restart the task** — not kill it, not resume at the faulting
instruction.

### 18.1 Stance: relax only for "the user task tripped on its own"

Four criteria must hold together (`a7_user_fault_recover()`):

1. the frame is non-null and its CPSR mode bits == 0x10 (the trap **came from User**);
2. `kind` ∈ {UNDEF, PABT, DABT};
3. `0 < arkrtos_current_task_id <= ARKRTOS_TASK_MAX_NUM`;
4. the task table marks that task `is_priv == 0` (a real user task, not a "user-mode
   frame paired with a kernel task" mismatch).

Any criterion failing → return 0 → the caller follows the original `a7_fatal()` halt.
**Kernel-context UNDEF/ABT stay fatal**: they mean the kernel has a bug, and quietly
restarting into "looks fine" is more dangerous than halting (the aviation-grade stance
needed to compete with VxWorks; the switch does not relax it).

Mapping: UNDEF → `ARKRTOS_FAULT_USGFAULT`, PABT/DABT → `ARKRTOS_FAULT_BUSFAULT`.

### 18.2 Mechanism: reuse the kernel fault chain, do not switch by hand

```
a7_trap_c(frame, kind)
  └─ else branch (not SVC / IRQ / FIQ)
       └─ a7_user_fault_recover(frame, kind, &p_new)
            ├─ four criteria ── any failure → return 0 (fatal path)
            ├─ print [A7 FAULT] task= kind= pc= psr= lr= usp= [fsr= far=]
            ├─ s_user_faults++
            └─ arkrtos_cpu_fault_handler(ft)        ← reuses the existing kernel chain
                 └─ returns the new frame sp; 0 = unrecoverable → `recover failed`, 0
```

Why reuse `arkrtos_cpu_fault_handler()` (`arkrtos_task.c`) instead of calling
`arkrtos_task_recover()` directly: the latter only raises a switch request
(`s_switch_pending = 1`) and expects the trap exit to settle it. But the faulting task
is often **the only ready task**, the scheduler concludes "next is itself",
`arkrtos_sched_is_switching()` returns `ARKRTOS_TASK_NONE(-1)`, and the whole settle
step is skipped — the task never comes back while the log looks like a successful
recovery. `arkrtos_cpu_fault_handler()` is the only place on the fault path that calls
`arkrtos_sched_activate()` directly, and it carries the App repeated-fault limit
(`arkrtos_loader_on_fault`), resource reclamation and priority reset; reusing it also
avoids a double switch ("port switches once, exit settle switches again").

### 18.3 Three root causes (including the important one of this round)

| Symptom | Root cause | Fix |
|---|---|---|
| After recovery the task repeats once a second: `kind=4 pc=… psr=00000010 usp=00000000 fsr=00000808 far=FFFFFFF8`, `[F] alive` never appears | The old `a7_user_bootstrap` drop-privilege path implied the contract "on entry `sp == frame base + 72`"; frames on the recovery path are **rebuilt in place** by `arkrtos_task_stack_init()`, the contract does not hold ⇒ `sub ip, sp, #72` yields 0 ⇒ `r13_usr = 0` ⇒ the user task's first `push` writes `0xFFFFFFF8` ⇒ DABT ⇒ recovered again ⇒ endless restart | **Delete the bootstrap**: `a7_first_entry_fixup()` writes "word 13 = frame base, word 17 = 0x10" straight into the frame, and dep privilege + `r13_usr` install are entirely the `A7_EXIT` User branch (the same path as "returning to a user task from SVC", with no register contract at all) |
| `[A7 FAULT]` reports the pc of the instruction **after** the faulting one | `fixlr` only did `sub lr, lr, #4`; on ARMv7 A32 only **data abort** uses "faulting instruction + 8", the rest are "+4", and SVC/IRQ/FIQ/RESET are "+0" | The macro parameter is now a byte count: UNDEF/PABT/RESERVED pass 4, DABT passes 8, the rest 0 |
| Gate judged "`svc_from_user` increment is not always 2: [2, 3]" | The fault case `task_f` is also a user task, and its once-a-second `task_wait` is also a user-mode SVC, stirring the global count into a +2/+3 alternation | Counting became **per-task buckets** (`arkrtos_port_svc_user_count_task(tid)`); `[U]` lines also print `svc_self=`; the gate judges the task's own bucket at +2 and the global only for "never goes backwards, never below the task bucket" |

> How it was found (reproducible without leaving code behind): `-d exec,cpu -D ec.log`
> prints R00–R15 and PSR between translation blocks. After `cps #0x1F` the printed R13
> is the **System/User bank** value — that is what pinned the bug to `r13_usr = 0`
> rather than a wrong `sp_svc`. `-d in_asm` misleads: each TB is recorded only on its
> first translation, so repeated executions never appear and it cannot tell you whether
> something executed.

### 18.4 Measured readings (2026-11-29, 25 s, PRIV=1, `-icount shift=3`)

```
[ark] task_a=1 task_b=2 task_u=3 task_f=4 sem=19922944 sysclk=62500000 tick_us=500
[A] round=0 tick=0 d_tick=0 ms=0 d_ms=0 ms_svc=3 svc_ok
[B] woke, round=1 tick=15
[U] round=0 mode=user svc_from_user=0 svc_self=0 ms=13
[F] enter faults=0

[A7 FAULT] task=4 kind=1 pc=8000B5F4 psr=60000010 lr=8000B428 usp=80206950
[F] alive faults=1
[A] round=1 tick=1011 d_tick=1011 ms=505 d_ms=505 ms_svc=510 svc_ok
[B] woke, round=2 tick=1029
[U] round=1 mode=user svc_from_user=3 svc_self=2 ms=520
...
[U] round=5 mode=user svc_from_user=13 svc_self=10 ms=2548
```

Key points: `psr=60000010` has the **User** mode bits (not the kernel's 0x13) and
`usp=80206950` is non-zero (first-entry frame rewrite took effect); there is **exactly
one** `[A7 FAULT]`, after which `[F] alive faults=1` appears once a second; the A/B/U
chains are unaffected (`d_ms=507`); the 3/5/8/10/13 +2/+3 alternation of
`svc_from_user` is exactly the `task_f` contamination, while `svc_self` is strictly +2.

### 18.5 Gate

Tier 2 (PRIV=1) of `tools/qemu_a7_kernel_gate.py` adds a "user-mode fault recovery"
group on top of the existing criteria. It fails on:

- `[A7 FAULT]` line count != 1 (0 = treated as fatal; >1 = endless restart);
- `kind != 1` (not UNDEF) or `psr & 0x1F != 0x10` (not raised from User);
- any `[A7 FAULT] recover failed`;
- `[F] enter faults=0` appearing != 1 time;
- `[F] alive` lines < 2, or `faults` not constantly 1 (counter reset / task not alive);
- `svc_self` step != 2, final value < 2×(rounds-1), or a global count that goes
  backwards or drops below the task bucket.

The judge's `self_check()` gained 9 degradations for this group plus 1 regression guard
("failing when the global count is stirred = the criterion is wrong"); all pass, and
both tiers report `QEMU-A7-KERNEL-GATE OK`.

### 18.6 Boundaries (what this must not be read as)

1. The semantics are **restart the task** (rebuild the initial frame via
   `arkrtos_task_stack_init()`, make it ready again, keep the task id) — not kill, and
   not resume at the faulting instruction: post-fault state is gone.
2. **No per-task memory isolation**: every segment in the `a7_mmu_init()` table has AP
   `0x0C00` (both PL1 and PL0 may read/write), so user tasks can read the whole
   physical space. `task_f` distinguishes "before / after restart" with the static
   `s_f_faulted` only because of this; that case must change once per-task page tables
   land.
3. Each restart rebuilds the stack frame (one stack reuse); the fault site is not kept,
   so there is no core dump.
4. No throttling: a task that crashes every round restarts on every tick and floods the
   UART; the gate turns precisely that into a failure ("`[A7 FAULT]` lines > 1").
5. Coverage is UNDEF/PABT/DABT only; an illegal syscall number inside SVC is handled by
   `SVC_Server`; there is no VFP context save (`ARKRTOS_USE_FPU=0`), so a fault inside a
   floating-point instruction restarts with reset-value FP state.

### 18.7 Next

- Per-task SVC/trap stacks — **done on 2026-11-30, see §19**;
- Per-task MMU tables (the gap in §18.6 item 2);
- VFP/NEON context save;
- ARM EABI sections + musl dynamic loading (the next step toward the Linux ABI).

## 19. Cortex-A7 per-task trap stacks: turning "non-reentrant" from a cross-task constraint back into a per-task one

### 19.1 Why one global block is not enough

The exception entry switches sp to a **dedicated** C stack before calling
`a7_trap_c()` (reason at the end of `arkrtos_context.S`: the exception frame sits on
top of the task stack and, for a User task, the space below the frame base is exactly
where the *user* stack grows; pushing a C frame there overwrites the user locals and
return addresses — observed as `UNDEF` after the exception return, with pc landing in
another stack region). Until §18 that block was **one global 4 KB buffer**
(`a7_trap_stack`), safe only under "there is never more than one exception C session
in flight".

That assumption stopped holding after §18: fault recovery goes through
`arkrtos_cpu_fault_handler()`, which calls `arkrtos_sched_activate()` and therefore
**switches to another task while task A's trap C session has not returned yet**. When
B traps, its C frame lands on top of the block A is still using and destroys A's
return address; when A is resumed, `rfeia` restores garbage. This is not theoretical:
one global block upgraded "non-reentrant" into a **cross-task** constraint, and this
port provides no mechanism that guarantees cross-task safety.

### 19.2 Mechanism: one pointer plus two exits

- **The entry does no decision making**. In `A7_TRAP_XMODE` / `A7_TRAP_LOCAL`

  ```asm
  ldr sp, =a7_trap_stack_top
  ```

  becomes

  ```asm
  ldr r2, =a7_trap_stack_cur
  ldr sp, [r2]
  ```

  The reason is hard: at that instant the frame has just been built on the task stack,
  no C stack is available yet, the task table cannot be read and no function can be
  called (any call would immediately use sp). So "which block" must be computed
  **ahead of time**.
- **The pointer is synchronised at two exits** (`arkrtos_port.c`):
  - `a7_switch_inline()`: after `arkrtos_sched_activate()` has decided to switch to
    `next` and before returning the new frame, it calls
    `a7_trap_stack_select(arkrtos_current_task_id)`;
  - `a7_trap_c()`: after the exit settlement (which may land a pending switch, or may
    already have switched tasks through fault recovery) and before
    `a7_first_entry_fixup()`, the same call runs.
  Both run at a moment when the CPU is no longer on the target task's trap stack, so
  no reentrancy protection is needed (the entry's first instruction is `cpsid if`; on a
  single core the trap C session is naturally non-reentrant).
- **Default after reset**: `a7_trap_stack_cur` is initialised to the idle block at its
  definition; only the main context can trap between reset and the first switch, and
  any block is correct there.
- **Pool**: `s_trap_stack_pool[ARKRTOS_TASK_MAX_NUM][1024]` (4 KB per task, 8-byte
  aligned) plus one idle block. 32 tasks × 4 KB = 128 KB of `.bss`, covered by the
  link assertion `__bss_end <= KERNEL_RAM_BASE + KERNEL_RAM_SIZE` (~7.9 MB).
- **Watermark**: the pool is filled with the pattern `0xA7C0DE01` in
  `arkrtos_port_irq_init()`; any trap C session destroys the pattern exactly where it
  writes, and `arkrtos_port_trap_stack_watermark(tid)` scans upwards from the pool
  bottom for the first non-pattern word to derive the **historical worst-case** usage.
  The fill lives in init, not on the trap path: 4 KB × 33 blocks of stores is tens of
  milliseconds at 62.5 MHz and must never enter interrupt latency.
- **Compared with Linux**: Linux on ARM does not use per-task exception stacks either —
  it uses **per-CPU** IRQ/abort/SVC-mode stacks, because Linux never switches tasks
  inside the exception; the switch happens only at the very end of the return path.
  Ark's fault recovery **does** switch tasks inside the exception (A-profile has no
  PendSV, so "which frame to restore" must be computed on the spot), which is why
  per-task is the correct minimum cost here. Moving the switch out of the fault path
  would require inventing a PendSV equivalent on A-profile and belongs to a later
  redesign.

### 19.3 Measured readings (2026-11-30, 15 s, PRIV=1, `-icount shift=3`)

```
[ark] tstack a=802069A0 b=802079A0 u=802089A0 f=802099A0 idle=802059A0
[U] round=0 mode=user svc_from_user=0 svc_self=0 tstack=188 ms=14
[F] enter faults=0 tstack=188
[A7 FAULT] task=4 kind=1 pc=8000B70C psr=60000010 lr=8000B4FC usp=80227960
[F] alive faults=1 tstack=248
[U] round=1 mode=user svc_from_user=3 svc_self=2 tstack=188 ms=521
...
[U] round=10 mode=user svc_from_user=25 svc_self=20 tstack=188 ms=5085
```

- Every pair of stack tops differs by 0x1000 = 4096 bytes, exactly the block size, so
  the blocks **do not overlap**; all addresses are 8-byte aligned (the AAPCS stack
  alignment requirement).
- Watermarks: `task_u`'s SVC C session reaches **188 bytes**, `task_f`'s fault C
  session (including one full line of context printing) reaches **248 bytes**; capacity
  is 4096, i.e. more than 16× headroom. This is far below the earlier comment's "about
  1 KB" estimate, because that estimate also counted the stack-guard scan, which is not
  on this chain (it scans task stacks and the idle stack).
- `tstack` stays constant (it is not "current usage"), confirming the reading really is
  the historical worst case.

### 19.4 Gate (`tools/qemu_a7_kernel_gate.py`)

Structural evidence and runtime evidence are checked separately; neither is optional:

| Check | Meaning | Degradation |
| --- | --- | --- |
| banner `[ark] tstack` present | without it there is no evidence | fail |
| addresses all distinct | a repeat means "back to one global block" | fail |
| addresses 8-byte aligned | broken alignment breaks the AAPCS stack check | fail |
| adjacent addresses ≥ 4096 apart | closer means overlapping ranges | fail |
| `[U]` watermark `0 < t < 4096` | 0 = that task's stack was never used | fail |
| `[U]` watermark non-decreasing | a drop means the pattern was refilled | fail |
| `[F]` watermark `0 < t < 4096` | the fault path must also use the task's own block | fail |

`self_check()` gained 4 degenerations — missing banner, duplicate addresses, zero
watermark, full watermark — each of which must fail; the good log and the
"global `svc_from_user` was disturbed" regression guard must pass.

### 19.5 Boundaries (what this must not be read as)

1. **It is not stack-overflow protection**: the watermark is diagnostics; hitting the
   cap can only be detected after the fact. There is no guard page (the A7 MMU currently
   maps every segment read/write; adding an inaccessible guard page requires per-task
   page tables). "4 KB per task and silently trample the neighbour on overflow" is
   memory corruption on real silicon: the gate can catch the reading but not the
   corruption.
2. **Watermarks are not reset when a tid is reused**: the reading is the max over the
   previous and current occupant — an upper bound, never an underestimate.
3. **Still one address space**: per-task only means "physically different stacks", not
   isolation. A user task that can write arbitrary memory (which it still can, see
   §18.6 item 2) can still trample another task's trap stack.
4. **"The trap C session cannot reenter" is unchanged**: it is still protected by
   `cpsid if` per task; that did not change and does not need to.
5. The 4 KB capacity is 16× the measured 188/248 bytes. Adding VFP context save does not
   change call depth, but if `a7_fatal()` printing is later extended to a full stack
   backtrace, the number must be re-measured.

### 19.6 Next

- Per-task MMU tables (§18.6 item 2): also add an inaccessible guard page under every
  trap stack, upgrading "watermark diagnostics" to "overflow faults immediately";
- VFP/NEON context save;
- ARM EABI sections + musl dynamic loading.

## 20. Cortex-A7 per-task page tables: narrowing "a user task can read and write all physical memory" to one page

### 20.1 Why (the debt, verbatim)

With `ARKRTOS_USE_PRIV` on, a user task does run in `User(0x10)` and can only enter the
kernel through SVC — but it can still **read and write the entire physical address
space**. This target (`example/qemu_imx6ull_ark`) never enables the MMU: addresses are
physical addresses and there is no AP check anywhere. `User` decides *who* accesses, not
*where*. A single `ldr r0,[r1]` aimed at kernel `.data`, at another task's stack, or at
UART MMIO is a legal access.

In an aviation-grade system that is unacceptable: tasks trampling each other, user mode
rewriting kernel data, user mode poking peripheral registers — any one of them turns
"time/space isolation" into an empty phrase. This section closes it.

### 20.2 Mechanism: identity-mapped kernel table + one AP-adjusted copy per task

1. **Turn the MMU on (only when `ARKRTOS_USE_MMU_PER_TASK=1`)**: `main()` calls
   `a7_mmu_init()` (`arkrtos_a7_platform.c`) right after `arkrtos_port_board_init()` and
   before any task starts. The kernel L1 table identity-maps 4 GB in three ranges:
   `0x00000000..0x7FFFFFFF` device (XN, non-cacheable),
   `0x80000000..0x9FFFFFFF` normal memory (WB-WA, executable),
   `0xA0000000..0xFFFFFFFF` device. **Identity** is the point: enabling the MMU changes
   no address, so the next instruction still fetches; only permission bits can bite.
   Only `SCTLR.M` is set; I-cache / D-cache / branch prediction stay off (same M1
   discipline: every extra bit is one more variable).
2. **One L1 table per task**: `a7_mmu_task_table_build(tid)` copies the kernel table
   entry by entry and rewrites permissions:
   - all 4096 entries become `SEC_AP_PL1_ONLY` (PL1 only; PL0 access = permission abort);
   - the image range `[CHIP_FLASH_BASE, +CHIP_FLASH_SIZE)` becomes `SEC_AP_PL0_RO`
     (PL1+PL0 read-only: user mode can fetch and read constants, not write);
   - the 1 MiB section holding the task's registered page gets an L2 table: all 256
     small-page entries PL1-only, only that one page `PG_AP_FULL` (PL0 read/write).
   Tables live in `.bss` (32×16 KB L1 + 32×1 KB L2 = 544 KB, fits `KERNEL_RAM`), and the
   **page tables themselves are PL1**: a user task can neither read nor edit them.
3. **Two switch hooks**: `a7_switch_inline()` (switching to the task about to resume) and
   the exit of `a7_trap_c()` (settle the schedule, then return). "Load whose table" and
   "return whose frame" must be paired, otherwise you restore B's frame with A's table.
   Switching = write TTBR0 → `DSB` → `TLBIALL` → `DSB` → `ISB`.
4. **The user stack moves**: the old scheme put the user stack top at the trap frame base
   (frame and user stack in the same memory). Once that memory is PL0-writable it is a
   **privilege-escalation channel**: the user rewrites the CPSR saved in its own frame
   and one `msr spsr_cxsf` gets back to SVC mode. Now the frame stays on the kernel stack
   (PL1 only) and the user stack moves to the tail of the user page
   (`a7_mmu_user_stack_top(tid)`); `a7_first_entry_fixup()` branches per task.
5. **Where the user page comes from**: the `.userram` section (`link.ld.in`) sits at the
   head of the `SLOT_RAM` pool, `NOLOAD` (no image bytes; `main()` zeroes it before the
   scheduler starts). `SLOT_RAM` rather than `SHARE_RAM`: the latter's last 512 bytes are
   the crash-log partition, so a second page there would hand the user task a writable
   crash log. Not `KERNEL_RAM` either: `arkrtos_kernel_ptr_ram_ok()` rejects kernel RAM
   outright, so SVC argument blocks and print buffers would fail validation. The linker
   asserts `__userram_end <= SLOT_RAM_BASE + SLOT_RAM_TOTAL`.
6. **No silent degradation**: a user task without a registered page falls back to the
   kernel table and prints **once**
   `[a7] mmu: task N has no user page -> kernel table (isolation off for it)`, so the
   reading shows it, and the gate routes on the `mmu on=` banner.

### 20.3 Permissions per user task

| Physical region | That user task's permission |
| --- | --- |
| Image range `[CHIP_FLASH_BASE, +CHIP_FLASH_SIZE)` | PL0 read-only, executable (fetch + constants) |
| Its one registered 4 KB page | PL0 read/write (line buffer, counters, user stack) |
| Kernel `.data`/`.bss`/trap stacks/page tables | PL1 only (PL0 access = DABT, fsr = permission) |
| Another task's page, other `SLOT_RAM` windows | PL1 only |
| Peripheral MMIO (UART/GIC/GPT) | PL1 only |

### 20.4 Measured readings (2026-11-30, 15 s, PRIV=1 MMU=1, `-icount shift=3`)

```
[ark] tstack a=80208960 b=80209960 u=8020A960 f=8020B960 idle=80207960
[ark] mmu on=1 u=809F1000 f=809F0000 kmark=80202030 slot_base=809F0000 slot_total=00010000
[U] round=0 mode=user ms=16
[F] enter pass=1

[A7 FAULT] task=4 kind=4 pc=8000BBC0 psr=60000010 lr=8000BBB0 usp=809F0FF0 fsr=0000000D far=80202030
[F] pass=2 udf

[A7 FAULT] task=4 kind=1 pc=8000BC98 psr=60000010 lr=8000BC98 usp=809F1000
[F] alive pass=3
[K] svc_user=7 svc_u=3 tstk_u=188 svc_f=4 tstk_f=248 faults=2 f_pass=2 u_round=1
```

Reading it line by line:

- `u=809F1000` / `f=809F0000`: each user task owns one page of the `SLOT_RAM` pool,
  4 KB aligned, distinct; `kmark=80202030` is in kernel RAM (from
  `KERNEL_RAM_BASE=0x80202000`) and below `slot_base`.
- First `[A7 FAULT]`: **kind=4 (DABT)**, `far=80202030` exactly equal to `kmark` — the
  fault *is* task_f's user-mode read of kernel `.data`, not some stray pointer;
  `fsr=0000000D` is a **permission fault (section)**, not a translation fault (which
  would mean the mapping was never built). `usp=809F0FF0` shows the user stack really is
  at the page tail (16 bytes below 0x809F1000).
- Second `[A7 FAULT]`: kind=1 (UNDEF); `udf #0` was caught and the task restarted.
- `[F] alive pass=3`: after two recoveries the task is still running.
- `[K]` (read by the kernel side, since the user task cannot read kernel `.bss`):
  `svc_u` grows per round, `tstk_u=188` (the user task's trap-stack watermark),
  `faults=2`, `f_pass=2`.

### 20.5 Gate criteria (`judge_priv` in `tools/qemu_a7_kernel_gate.py`)

1. The `[ark] mmu` banner must exist; both user pages must be 4 KB aligned, distinct, and
   inside `[slot_base, slot_base+slot_total)`; `kmark` must lie in
   `[0x80202000, slot_base)` (really in kernel RAM, and not inside the user-writable pool);
2. at least 3 `[K]` rows: `svc_user`/`svc_u`/`u_round` monotonic, final `svc_u` ≥
   2×(rounds-1), the window maximum of `tstk_u`/`tstk_f` inside (0, 4096), `faults` never
   decreasing and ending at 2, `f_pass` ∈ {2, 3}, and final `u_round` ≥ `[U]` rows - 1;
3. exactly 2 `[A7 FAULT]` rows, kinds 4 then 1, both psr mode bits `0x10`, same task; the
   DABT row must have `far == kmark` and `fsr` low nibble ∈ {0xD, 0xF} (permission fault);
4. exactly one `[F] enter pass=1`, one `[F] pass=2 udf`, at least 2 `[F] alive pass=3`;
   with page tables on, `no fault on kmark read` must not appear;
5. when the MMU is off (`mmu on=0`) the "no isolation" reading is judged honestly:
   exactly one `no fault on kmark read`, and no `[A7 FAULT]` at all (final `faults` = 0).
   The last two tripwires (writing the read-only page, the `udf` recovery) only make
   sense when the access is actually refused; without isolation they would just
   fabricate faults, and the Linux-executable gate treats "a user fault appeared" as a
   red line.

Self-check (`self_check()`) gains 25 degradations: missing banner, unaligned/duplicate/
out-of-pool user page, out-of-range `kmark`, missing `[K]`, stalled `svc_u`, watermark
zero/full, short `faults`, missing DABT, reversed kind order, wrong `far`, `fsr` being a
translation fault, `no fault` present while tables are on, absent while off — each must be
judged red.

### 20.6 Boundaries (what this must not be read as)

1. **No ASID reuse**: every switch does `TLBIALL`, so a user↔kernel round trip flushes the
   whole TLB (tens of microseconds on real silicon). A correctness-first trade-off, not an
   impossibility; reducing it needs per-task ASIDs and `TLBIASID`.
2. **User code and kernel `.text` share one read-only region**: a user task can jump into
   kernel code (read-only, cannot modify). True per-image executable windows need the ELF
   loader to plan a range per image.
3. **4 KB granularity**: other pages in the same 1 MiB section stay PL1-only and only the
   registered page is granted to PL0, so neighbours are safe; but a task can register only
   **one** page today — there is no multi-region (`.text`/`.rodata`/`.data`/`.bss`) policy.
4. **`.userram` is a fixed QEMU-side placement**: it sits at the head of the `SLOT_RAM`
   pool with a linker assertion on the upper bound; on real hardware the image loader puts
   the user page into that image's own `SLOT_RAM` window. This section only proves the
   mechanism.
5. **No guard page**: pages below the user page are PL1-only (PL0 access aborts), so a
   user stack overflow **aborts immediately** instead of trampling a neighbour — but the
   kernel-side trap stacks still have no guard page and rely on the §19 watermark.
6. **Only `SCTLR.M` is set**: D-cache / I-cache remain off; that is the M1 discipline
   carried forward, not a conclusion of this section.

### 20.7 Next

- ~~VFP/NEON context save~~ — **done**, see §21;
- multi-region permissions for the user page (map `.text`/`.rodata`/`.data` separately);
- ASIDs and `TLBIASID`, cutting the switch cost from "full TLB flush" to "flush by ASID".

## 21. Cortex-A7 VFP context save: closing "two tasks share one register file"

### 21.1 Why (the debt, verbatim)

`docs/已知限制` row A7 item ④ reads: "no VFP/NEON context save (board
`ARKRTOS_USE_FPU=0`); User tasks cannot use floating point". Unpacked, this is a
**correctness** gap rather than a missing feature:

- `s0-s31` is the *only* physical register file on the core and it does not follow the
  task. A-profile VFP has no M-profile style lazy stacking on exception entry — whoever
  switches must move it;
- not moving it does not crash, it **silently corrupts numbers**: task A parks an
  intermediate in `s13`, is switched out; task B computes into the same registers; A comes
  back and reads B's garbage from `s13`. The symptom looks exactly like memory corruption
  ("logic is right, readings are randomly wrong") while the root cause is different, so
  debugging it as a memory bug is a dead end;
- this port compiles with `-mfloat-abi=soft` (all floating point through software
  helpers), so the compiler never emits VFP code and the gap stays invisible — until any
  task uses VFP (a library memcpy variant, or hand-written assembly) and it becomes a real
  defect. An aviation-grade RTOS cannot lean on "we don't use it today": either the
  feature is off by default, or it has to be real.

### 21.2 Mechanism: one 33-word per-task FP area + two switch exits

1. **Switch**: `ARKRTOS_USE_A7_FPU` (`features.h` default 0, board header repeats the
   default 0, `config/kconfig/Kconfig.features` has `depends on ARKRTOS_USE_PRIV` and
   `default n`). The demo Makefile uses `FPU ?= $(PRIV)` so "user-mode build = everything
   on" is an executable discipline; **turning it off keeps behaviour byte-for-byte
   identical** (the PRIV=0 build was re-run and matches the pre-change output).
2. **Assembly half** (`arkrtos_context.S`, wrapped in `#if (ARKRTOS_USE_A7_FPU == 1)`):
   - `a7_fp_save(uint32 *p)`: `vstmia p, {s0-s31}` + `vmrs r1, fpscr` + `str r1,[p,#128]`;
   - `a7_fp_restore(const uint32 *p)`: `vldmia` + `vmsr fpscr`;
   - `a7_fp_hw_init()`: `CPACR` (CP15 `c1,c0,2`) grants CP10/CP11 full access → `isb`
     → `FPEXC.EN` → `isb`. **Both steps are required**: CPACR only "allows access to the
     coprocessor"; the unit's master switch is `FPEXC.EN`, and with only the first step the
     very first VFP instruction still UNDEFs. It lives in assembly rather than C because
     `-mfloat-abi=soft` neither generates VFP instructions nor emits a `.fpu` directive for
     us, and each C inline-asm site would have to spell `.fpu vfpv4` itself (the fixture
     does exactly that, see `fp_load8` in `main.c`).
3. **Storage** (`arkrtos_port.c`): `s_fp_save[ARKRTOS_TASK_MAX_NUM][33]`, 8-byte aligned;
   33 = `s0..s31` (128 bytes) + `FPSCR`. With four tasks that is 4×132 bytes — negligible;
   even 32 tasks is only 4224 bytes.
4. **Handover point**: `a7_fp_switch(prev, next)` is called at **both** switch exits, at
   exactly the same point as the trap-stack sync and the MMU table load:
   - `a7_switch_inline()`: `prev` is read **before** `arkrtos_sched_activate()` (activate
     rewrites `current_task_id`, so a later read no longer knows whose state is still in
     the registers); `next` is `arkrtos_current_task_id` after activate;
   - `a7_trap_c()`: `prev` captured on entry (traps can switch tasks too: SVC blocking,
     fault recovery), handover at the exit settlement, before stack-select / table-load.
   Both paths obey one rule: **the frame we return, the trap stack we load, the page table
   we load and the FP state we load are updated as a group**. When `prev == next` (the
   scheduler picked the same task) the helper returns immediately — save-then-restore is
   an identity, but it would move 33 words for nothing and, worse, would write the
   fault-point state back into a slot that fault recovery had just cleared.
5. **Fault-recovery semantics**: after a successful `a7_user_fault_recover()` the port sets
   `s_fp_reset_tid = tid`; the next real switch away from that task **does not save** the
   `s0-s31` of the fault instant — the slot stays zeroed, so a task restarted from its entry
   sees reset values instead of the half-finished intermediates it died with.
6. **Fixture** (`main.c`, `#if PRIV && A7_FPU`): two **privileged** tasks (they do not take
   user pages and do not feed the user-mode judgments; priorities 14/15):
   - `task_v` writes `s0..s7` with round-derived values (`0x5A5A0000 + (round<<8) + i`,
     different every round) → sleeps 300 ms → reads them back word by word →
     `[V] round=N ok` or `[V] round=N BAD i=.. want=.. got=..`;
   - `task_w` writes garbage into the same registers every round
     (`0xDEAD0000 + (round<<8) + i`) → `[W] clobber round=N` → sleeps 250 ms.
   The staggered periods (300 vs 250) guarantee that W wakes at least once inside V's sleep
   window and **really wrote the registers**; a `[V] ok` without any W row would be a
   vacuous check, so the gate judges both sides.

### 21.3 Measured readings (2026-11-30, 25 s, PRIV=1 MMU=1 FPU=1, `-icount shift=3`)

```
[ark] fpu on=1 v=5 w=6
[W] clobber round=0
[W] clobber round=1
[V] round=0 ok
[W] clobber round=2
[V] round=1 ok
...
[V] round=9 ok
```

Reading it:

- consecutive `[V] round=N ok` with no `BAD`: after "switched out → W scribbles → switched
  back", V's `s0..s7` are still **word for word** its own eight values — that is the hard
  evidence that the state was actually handed over;
- more `[W] clobber` rows than `[V] ok` rows, interleaved: the check window really had
  someone writing the same registers, so `[V] ok` is not vacuous;
- `got=` only appears on a BAD line — on the healthy run not a single word is reprinted.

**Counter-test (mandatory, otherwise "all ok" may just mean the fixture is inert)**: add a
`return` as the first line of `a7_fp_switch()` (nothing else changed), rebuild the same
`main.c` and run it; `[V]` immediately becomes

```
[V] round=0 BAD i=0 want=5A5A0000 got=DEAD0100
[V] round=1 BAD i=0 want=5A5A0100 got=DEAD0200
... (22 BAD rows in 25 s)
```

`got` is exactly task_w's `0xDEAD..` sequence — the fixture catches "switch did not hand
over the state", not some unrelated failure. The `return` was removed and the image rebuilt
right after; no experiment switch is left in the source.

### 21.4 Gate criteria (`judge_priv` in `tools/qemu_a7_kernel_gate.py`)

- with `[ark] fpu on=1`: the banner must carry two distinct `v=`/`w=` task ids; `[V]
  round=N ok` ≥ `MIN_V_ROUNDS`(5); **not a single BAD**; `[W] clobber round=N` ≥
  `MIN_W_ROUNDS`(5);
- with `[ark] fpu on=0`: neither `[V]` nor `[W]` rows may appear — this is what stops
  "off" from being read as "on";
- the synthetic-log self-check (`self_check()`) gains five degenerations that must each go
  red: missing `[ark] fpu` banner, a `[V] ... BAD` row, too few `[V] ok` rows, too few
  `[W]` rows (no clobberer), and `[V]` rows while `fpu on=0`.

### 21.5 Boundaries (what this must not be read as)

1. **Whole VFP state only**: no lazy stacking (33 words moved unconditionally on every
   switch — Linux's `TIF_NEED_FPU` laziness is not reproduced) and no separate NEON
   accounting — `d0-d15` alias `s0-s31` so saving `s0-s31` covers them, but **`d16-d31`
   (the NEON upper half) is not covered**; this port does not use the NEON data path.
2. **Save/restore only, not "may a user task use floating point"**: CPACR grants CP10/CP11
   to PL0 and PL1 (`0xF << 20`), so user tasks can use VFP too. Narrowing it to
   "privileged only" means flipping the CPACR PL0 bits per task — separate work (same
   layer as the §20 page permissions, but CPACR is not in the page tables).
3. **`FPSCR` is saved/restored as-is**, including exception flags and rounding mode. That is
   the correct choice ("do not leak the previous task's FP exception state into the next
   task"), but it also means **no stop-the-machine diagnostics**: FP exceptions
   (INV/OVF/DIV0) do not trap by default; the flags just accumulate in `FPSCR`.
4. **FPU power-up point = `arkrtos_port_irq_init()`**, before the first task runs. No VFP
   instruction may execute before it — the boot path (`start.S`) never touches floating
   point.
5. **The fixtures are privileged tasks**: their readings prove "the switch hands the state
   over", **not** "a user task may use floating point". The latter needs item 2 above.

### 21.6 Next

- per-task CPACR narrowing (may a user task use FP at all — same layer as §20 permissions);
- `d16-d31` (NEON upper half) and lazy loading (`TIF_NEED_FPU` style);
- FP exception trapping (`FPSCR` enable bits), upgrading "silent wrong numbers" to "fault
  on the spot".

### 21.7 A real defect caught while wrapping up: non-reentrant console `putc` drops bytes (2026-11-30)

**Symptom**: with the VFP fixtures in place, a full gate run intermittently failed the
`imx6ul-user` tier on "`[U] ... ms=` sequence is not monotonic". The raw serial text read:

```
[U] round=31 mode=user ms=6004[W] clobber round=62
```

`16004` came out as `6004`: the leading `1` and the trailing `\n` were dropped and the
`[W]` line ran on. This was **a lost serial byte**, not a time regression (15488 < 16004 <
16520 — the value itself is consistent).

**Root cause**: `arkrtos_board_putc()` in `board/imx6ull_100ask/arkrtos_board.c` used to
write UTXD then spin a fixed 2000 iterations to "guess" the timing, with the write outside
any critical section. With two writers (the user task's SVC print path plus `task_w`/
`task_v` writing directly) the latter overwrote UTXD before the former's character had
shifted out — a dropped byte. The file header also claimed "QEMU does not set TDRE", which
is also wrong: after configuring UCR2/UCR3 at boot we measured `USR1=0x00006040` (bit14
TDRE, bit13, bit6 TC all set) — **QEMU does set TDRE**.

**Fix** (localized to the board layer, shared by both tiers):

1. `putc` now **polls `USR1.TDRE` (bit14)** until the transmitter is ready before writing,
   instead of guessing with a fixed spin; a bounded fallback (200000 tries, then the old
   2000-iteration spin) keeps output going if the status bit ever stops being set — slow
   rather than lossy.
2. The "ready check → write UTXD" pair is wrapped in
   `arkrtos_port_enter_critical()/exit_critical()` — a one-store window. Otherwise two
   writers both see "ready" and the second overwrites an unshifted character.
3. The header comment is corrected to the measured value and `UART_USR1`/`UART_USR1_TDRE`
   are defined.

**Verification**: after the fix, a 6-way × 70 s parallel stress (`-icount shift=3`) gave six
logs with monotonic `[U]` lines, contiguous rounds, `faults=2` (only `task_f`'s two intended
traps), and zero occurrences of the `[U] ... ms=<digits>[` missing-newline pattern;
`qemu_a7_kernel_gate.py` passed both tiers.

> **One "phantom fault" clarified**: the earlier full-gate `imx6ul-kernel` failure with
> `faults=3` turned out to be judged against an 18:18 stale image (`port.c` only gained the
> `[A7 FRAME]` forensics at 18:52, so that image had no such line) that did not match the
> source. Rebuilt from current source, 6×70 s plus the official two-tier gate were all green
> and the third exception never reappeared. **Lesson**: when a gate runs the `build/`
> artifacts in the repo, check that the artifact timestamps are not older than the source —
> otherwise both "reproduces" and "does not reproduce" can be false.

### 21.8 Closing the same class of defect: whole-line console atomicity + the critical section on the other seven boards (2026-12-01)

21.7 fixed **one byte** being overwritten; this round hit **one whole line** being split.
Same root cause: the console is shared, and a *line* composed of several `puts` calls has
no arbitration at all.

**Symptom**: the full `ci_gate` `fork` check failed with "missing
`[fork] write /mnt/ram/linux_fork rc=0`". The raw serial text read:

```
[fork] write /mnt/ram/l[A] round=1 tick=1036 d_tick=1003 ms=518 d_ms=502 ms_svc=518 svc_ok
[B] woke, round=2 tick=1039
inux_fork rc=0 size=51208
```

The `[A]`/`[B]` lines were spliced whole into the middle of the `[fork]` line — **no byte
was lost** (the tail `inux_fork rc=0 size=51208` follows intact). A line-oriented judge
naturally misses it, and `parser-selfcheck` fails along with it (69 passed / 2 failed).

**Root cause A (line level, platform independent)**: in `example/qemu_loongarch64/main.c`
the 500 ms heartbeats `task_a`/`task_b` compose one line from a dozen `arkrtos_board_puts/
putu` calls with **no lock**, and `[fork] write` in `elf_demo.c` is likewise split across
seven `demo_puts` calls although every other evidence line in that file is wrapped in
`demo_lock()` (the scheduler lock). One tick landing between two puts lets another task
splice a whole line in.

**Fix A**: make the heartbeat lines and `[fork] write` **non-preemptible as a whole line** —
`task_a`/`task_b` hold the scheduler lock across the line (the SVC reading is taken before
the lock, which never spans a syscall; with `ARKRTOS_USE_SCHED_LOCK=0` the macro degrades to
a plain write), and `elf_demo.c` follows its own `demo_lock()/demo_unlock()` convention. No
new mechanism: the log side already has `arkrtos_console_lock()`, and `demo_lock()` is the
established kernel-task precedent — these two sites simply missed it.

**Root cause B (byte level, real-silicon semantics)**: the "ready check → write" race fixed
in 21.7 was fixed on **imx6ull only**. The other seven boards (`qemu_loongarch32`,
`qemu_riscv32`, `qemu_loongarch64`, `qemu_mps2_an386`, `stm32f401`, `stm32f427`,
`stm32h743`) still poll then store bare. QEMU always reports ready and there is usually a
single writer, so it never shows up there; on real silicon two writers both see "empty" and
the second overwrites an unshifted character.

**Fix B**: on all seven boards the store is wrapped in
`arkrtos_port_enter_critical()/exit_critical()` (a one-store window), with a comment pointing
at 21.7's measured evidence. `putc` is a board contract: one board missing it reintroduces
lost bytes when you change hardware.

**Evidence**: `python tools/fork_gate.py` went from `69 passed, 2 failed` to
`71 passed, 0 failed` + `FORK-GATE OK` (all ten tiers, including the 322-check `appq` tier);
the seven boards plus LA64 (`fork+…+appq` tier)/RV32/LA32/MPS2/STM32F401/F427/H743 all build
with zero errors and zero warnings; the full `tools/ci_gate.py` run is green.

**Boundary**: whole-line atomicity relies on **writer discipline** (scheduler lock for
kernel tasks, `arkrtos_console_lock()` for the log/SVC paths), not on hardware. The console
remains a diagnostic channel, not a data path; a non-zero `arkrtos_console_busy_count()`
still means "lock budget expired, wrote anyway" — that trade-off is unchanged.

### 21.9 Whole-line atomicity, one layer deeper: the arbiter is the console lock, not the scheduler lock (2026-12-02)

21.8 put the heartbeat lines under the **scheduler lock** and called it done. The `fdt`
item of the full `ci_gate` disproved that: **the scheduler lock cannot stop a writer that
already holds the console lock.**

**Symptom**: line 4 of the `qemu-shell` check in `build/gate_logs/fdt_gate.log` differed:

```
dt : '  serial@1fe001e0 compat=ns16550a reg=0x1fe001e0/0x100 okay'
fdt: '  serial@1fe001e0 compat[A] round=3 tick=3010 d_tick=1001 ms=1505 d_ms=501 ... svc_ok'
```

The `fdt` node line was cut right after `compat` by a whole `[A]` heartbeat line;
`shell-selfcheck` went red with it (`12 passed, 2 failed`).

**Root cause**: three writers take the console lock — the shell
(`platform_console_begin()` → `arkrtos_console_lock()`), kernel log lines
(`arkrtos_log_emit()`, one lock per line) and user-mode output relayed by SVC 0x10
(`arkrtos_console_write()`). They only know the console lock. The heartbeat used the
scheduler lock: it stops *other tasks from being scheduled in*, but not a writer that is
already holding the console lock and pushing bytes one at a time. **The console lock is
the only arbiter between writers**; the scheduler lock is just an approximation of it.

**Fix**: `kernelsrc/include/arkrtos_log.h` gained a macro pair that turns "assemble one
line yourself" from a convention into a readable interface:

```c
int32 held = ARKRTOS_CONSOLE_LINE_BEGIN();
arkrtos_board_puts("[A] round="); ... arkrtos_board_puts("\n");
ARKRTOS_CONSOLE_LINE_END(held);      /* held==0 (lock budget expired) => do not release */
```

With `ARKRTOS_USE_LOG=0` the lock returns 0 and the unlock is a no-op, so the macros still
expand and behaviour falls back to the old direct write. All five demo boards now use it:
`qemu_loongarch64` (`task_a`/`task_b` heartbeats, plus `demo_lock()/demo_unlock()` in
`elf_demo.c` — 27 call sites, implemented with a file-scope `s_demo_held` flag so the call
sites stay a lock/unlock pair), `qemu_riscv32` (`[A]`/`[B]`/`[R]`), `qemu_mps2_an386` and
`qemu_loongarch32` (`[A]`/`[B]`), `qemu_imx6ull_ark` (`[A]`/`[B]`/both `[V]`/`[W]`).

The SVC reading is always taken **before** the lock: a whole-line lock must not span a
`syscall`/`ecall`, otherwise the console write inside it hits the lock the task already
holds. Those boards used to print `ms_svc=` from a second `puts` block; the read moved up
and the print joined the locked block.

**Evidence**: `python tools/fdt_gate.py` → `14 passed, 0 failed`, with `qemu-shell`
reporting "5 lines identical (dt flat table == fdt parse), nodes=10"; all five boards build
with zero errors and zero warnings; `tools/format_gate.py` reports 567 own C/asm files
clean; the full `ci_gate` run is in §7.

**Boundary**: the bounded spin of `arkrtos_console_lock()` is unchanged — past the budget
the writer **writes anyway** (`arkrtos_console_busy_count()` records it), so a splice is
still theoretically possible. That is the trade-off for "never drop output, never wedge an
interrupt context", not an oversight. `arkrtos_board_puts()/putu()` remain raw byte sinks:
they cannot make a line atomic, so kernel tasks that print a line use this macro pair.

### 21.10 Demo output moves to a line buffer: atomicity moves from call-site discipline into the writer (2026-12-02)

The fix in 21.9 was "every hand-assembled line takes the console lock itself". The same gate
went red a second time, on a different line:

```
dt : 'model=QEMU virt loongarch64 nodes=10'
fdt: 'model=QEMU[dup] write /mnt/ram/linux_dup rc=0 size=10024'
```

`[dup] write ...` is the first fragment of the dup demo line in `elf_demo.c`. **Same root
cause, missed at site 28**: `elf_demo.c` has 28 hand-assembled lines, 27 of them wrapped in
the lock pair, and the dup line's seven `demo_puts()/demo_putu()` fragments went straight to
the UART. Discipline does not hold at 27/28, and a miss produces no compiler warning and no
static-check signal.

**Fix**: move atomicity out of "the call site remembers to lock" and into the writer.

- `demo_puts()/demo_putu()` now append to a 160-byte file-scope line buffer and only take
  the console lock when they see `'\n'` or the buffer is about to overflow (159 bytes);
  then they write the whole run and release. A writer is therefore whole-line by
  construction, and call sites neither need nor are allowed to add a lock.
- All 27 `demo_lock()/demo_unlock()` pairs (55 lines) were deleted; call-site text is
  unchanged.
- `demo_putu()` formats decimal itself (it used to call `arkrtos_board_putu()`, a board-level
  direct write that bypasses the line buffer).

Cost and precondition are documented at the function head: if the task dies mid-line, that
half line never reaches the serial port (output happens on overflow or newline) — every demo
criterion is whole-line text, so this is accepted; anything that must show a half line goes
through the kernel log (`arkrtos_log_emit()` holds one lock per line and is atomic already).
The buffer is file-scope because **only one task calls it** (`task_elf_demo`); a second
caller would need a per-task (or stack) buffer, otherwise two lines merge.

Four further sites in `example/qemu_loongarch64/main.c` were wrapped in the lock pair —
they print from task context while the shell is live and were also bare: the `[fcsr]`
report, `[lsx] pre`, the `[lsx]` report, and the procfs directory line (`fs_list_cb`).

**Evidence**: `python tools/fdt_gate.py` → `14 passed, 0 failed`; `qemu-shell` reports
"5 lines identical (dt flat table == fdt parse), nodes=10"; `qemu-overlay` passes all
seven checks; the LA64 build is error-free and warning-free.

**Remaining boundary**: a number of task-context hand-assembled lines in `example/*/main.c`
(SMP self-tests, soft bus, the rb demo, ...) still take no lock. They print far less often
than the heartbeats, but the mechanism can still split a line. The thorough fix is a kernel
primitive that makes "one line = one call" (`arkrtos_console_printf`: format into a stack
buffer, then write once under the lock) and eliminates bare fragments wholesale. Not done in
this round; tracked in `docs/欠账盘点.md`, not claimed as solved.

### 21.11 Two root causes behind whole-line atomicity: pin the task while the lock is held, and identify an exit code by instance sequence (2026-12-02)

The third `ci_gate` round after §21.10 turned `linux-abi` red, and not on one or two
lines: `[linux] exec rc=0`, `[dup] exec rc=0`, `[rseq] exec rc=0` and `[sig] exec rc=0`
were all missing, `[pipe] finished after ... exit code 55` was missing, and `[dup]`
reported 55 passing checks instead of 56. Two independent root causes, neither of them
fixed by adding one more lock at a call site.

**(a) Whole-line atomicity is not just holding the console lock**

The console lock only excludes another writer that also holds it; it does not stop the
scheduler from **switching the writer out**. In practice one line was switched out
between its 40 bytes, and another task's output landed in the middle:

```
[MOD] tamper check PASS (bad tag refuse[pipe] finished after 30 ms, exit code 55)
```

`[pipe] finished after ...` is therefore no longer at the start of a line, and a
line-oriented gate declares it missing. Both writers (`demo_flush()` in `elf_demo.c`,
`mod_demo_flush()` in `mod_demo.c`) already buffered whole lines under one lock, so they
were atomic by construction — what was missing was "this task is not switched out while
it holds the lock".

Fix (`kernelsrc/src/arkrtos_log.c`): after `arkrtos_console_lock()` acquires the lock it
calls `arkrtos_sched_lock_internal()`, and `arkrtos_console_unlock()` releases it again;
a new `g_console_pin` flag records "I pinned it", and interrupt context never pins (there
is no current task there, and the scheduler-lock nesting count belongs to a task). Two
details matter:

- **Pin the scheduler, do not disable interrupts**: the console drains its FIFO from the
transmit interrupt, so masking interrupts deadlocks the write (the old trap from §21.7).
- **Releasing must not trigger a reschedule**: `arkrtos_sched_unlock_internal()` starts a
  task switch as soon as the count hits zero, and the release point may sit inside the
  caller's critical section (entering the switch path with interrupts already masked).
  Hence the new `arkrtos_sched_relax_internal()`, which only decrements the nesting count
  and lets the next tick make up the deferred switch, at most 1 ms later.

**(b) An exit code must not be read back from the TCB by task id**

`[pipe] finished after 30 ms, exit code 3` — 3 is the return value of the module loaded by
the mod demo; the pipe fixture's code is 55. The root cause is **task ids are reused**:
this board has a single ELF space (`elf_space_capacity()` returns 1), so every demo reuses
space 0 and task id 11. After pipe's `exit(55)`, the mod demo grabbed the same id and
exited with 3 within the two 5 ms polls the waiter makes; a late "read the TCB by task id"
then necessarily reads the successor. Three layers of fix:

1. **Record at the exit path**: `arkrtos_thread_exit_code_internal()` and
   `arkrtos_cpu_fault_kill()` call `arkrtos_elf_note_task_exit(id, code)` (pure bookkeeping:
   no sleep, no scheduling, no user memory).
2. **Instance sequence in the ledger**: every successful load gets a monotonically
   increasing `seq` (`arkrtos_elf_info_t.seq`); on exit `(seq, space, task, code)` is
   appended to an 8-entry ring, and the new `arkrtos_elf_result_info(space, task_id, seq,
   out)` identifies the instance by `seq`, so the code can be recovered even after the
   ledger was overwritten by a later load.
3. **Space selection is read-only**: the new `elf_slot_busy()` (a read-only neighbour of
   `elf_slot_live()`) treats "a result nobody has claimed yet" as busy and only frees the
   space after `ELF_RESULT_GRACE_MS` (2 s) — better to lose a reading than to read someone
   else's.

On the demo side (`elf_demo.c`) "the most recent load" became "my load":
`demo_exec_tracked()` captures the space, task id and `seq` at exec time, and everything
afterwards goes through `demo_running()` / `demo_result()` instead of the global
`arkrtos_elf_running()` / `arkrtos_elf_info()`. `mod_demo.c` was converted to line
buffering as well — it is the second writer, and the `[MOD]` line split by `[pipe]` came
from it.

**Evidence**: `python tools/linux_abi_gate.py` → `14 passed, 0 failed`; `qemu-readout`
reports "all 14 checks ok, the PASS line and exit code 7 present, pipe 30 / signal 31 /
dup 56 / rseq 16 checks all ok (exit codes 55 / 138 / 56 / 57)";
`tools/fdt_gate.py` → `14 passed, 0 failed`; `tools/format_gate.py` clean.

**Remaining boundary**: `seq` only exists in the `ARKRTOS_USE_EXIT_CODE=1` profile. The
8-entry ring is sized for "at most two loads in flight" with a 4x margin; dozens of
concurrent instances would need a longer or per-space table. The 2 s grace period is a
trade-off: a caller that never claims its result holds a space for at most 2 s.

### 21.12 A whole-line writer: making "one line = one call" the default (2026-12-02)

§21.8 through §21.11 kept fixing **atomicity leaks**: first the console lock, then pinning
the scheduler across the lock, then identifying exit codes by instance. With the last of
those done, one more fundamental item remained on the backlog:

> **TODO (bare-line assembly audit)**: the demos and examples assemble a line from many
> consecutive bare writes through `arkrtos_board_puts()` / `putu()` / `puthex()`. Those
> calls take **no** lock and rely on caller discipline. A lock excludes another *lock-
> holding* writer; it does nothing against a bare line assembled without one.

This round turned that backlog item into an interface rather than sprinkling locks over
364 call sites — locks would only copy the discipline to every site, and the next new
demo would break it again.

**New interface: `arkrtos_console_puts()` + `ARKRTOS_CONSOLE_PRINTF()`**

```c
int32 arkrtos_console_puts(const char *s);   /* takes the lock once, writes the whole string */

#define ARKRTOS_CONSOLE_PRINTF(...)                                          \
    do {                                                                  \
        char arkrtos_line_buf_[ARKRTOS_CONSOLE_LINE_BUF_SIZE];                \
        (void)snprintf(arkrtos_line_buf_, sizeof(arkrtos_line_buf_), __VA_ARGS__); \
        (void)arkrtos_console_puts(arkrtos_line_buf_);                        \
    } while(0)
```

`arkrtos_console_puts()` lives in `kernelsrc/src/arkrtos_log.c` **after**
`#endif /* ARKRTOS_USE_LOG */`, so it exists in both log profiles.

Three design points, each with a cost:

1. **It goes through `arkrtos_board_putc()`, not the device layer.** With
   `ARKRTOS_USE_LOG=0` the device layer is a stub that always fails (§21.8: no log switch
   means no kernel log lines). But the UART is physically wired to the board-level exit,
   and the demo readouts must still appear. The log switch decides whether *kernel log
   lines* exist, not whether the UART can be written. Cost: the whole-line writer bypasses
   the device layer's accounting and redirection hooks, keeping only the lock and the
   board exit.
2. **An overlong line is truncated, never split.** The buffer is
   `ARKRTOS_CONSOLE_LINE_BUF_SIZE` (192 by default, overridable per board). `snprintf`
   truncation drops the tail of an overlong line but **never** produces "first half here,
   second half after another task's output". Line-oriented gates would rather miss a line
   than see half of one.
3. **The lock must be re-entrant within the same context.** See below.

**Same-context re-entrancy of the console lock (owner/depth)**

Not every site converts cleanly to "one line, one call". A few are composite outputs
that must be assembled from several pieces to form one line — the FPU/LSX reports in
`task_fcsr_b` / `task_lsx_b` (head plus conditional tail), `task_rx` in
`qemu_riscv32` (head, byte echo loop, newline), and the line-buffer flushes in
`elf_demo.c` / `mod_demo.c`. They already sit inside a hand-written
`ARKRTOS_CONSOLE_LINE_BEGIN/END` pair. Converting some of their pieces to
`ARKRTOS_CONSOLE_PRINTF` would take the lock again inside an already-held region — spin
out the whole budget and then record "console perpetually busy" into `busy_count`,
turning the readout into noise.

Fix: the lock gains an owner and a depth.

```c
#define ARKRTOS_CONSOLE_OWNER_NONE   (0xFFFFFFFFu)
#define ARKRTOS_CONSOLE_OWNER_ISR    (0xFFFFFFFEu)

static volatile uint32 g_console_owner = ARKRTOS_CONSOLE_OWNER_NONE;
static volatile uint32 g_console_depth = 0u;
```

- `arkrtos_console_owner_key()` returns the ISR sentinel in interrupt context and the
  current task id otherwise. This kernel does not nest interrupts, so one sentinel
  suffices to recognise "the same ISR".
- `arkrtos_console_lock()`: if `g_console_busy != 0 && g_console_owner == key`, it bumps
  `depth` and returns 1 without CAS and without pinning. Otherwise, after a successful
  CAS it stores the owner, sets `depth = 1`, and pins the scheduler (§21.11's
  `arkrtos_console_pin()`).
- `arkrtos_console_unlock()`: with `depth > 1` it only decrements; the outermost release
  clears the owner, releases `g_console_busy` and unpins.

Cost: one extra comparison and two global words per acquisition. Benefit: "forgot to
unwrap" turns from fatal (spin to the end of the budget plus false contention counts)
into harmless, and the whole-line writer can appear safely inside any region that
already holds the lock. The host test `test_log_host.c` pins all of it down: re-entrancy
uses exactly one CAS, pins once, a `console_write` inside the region is not counted as
contention, the outermost release relaxes exactly once, and another task id can still
acquire and release normally.

**Example migration: 364 bare line assemblies → one macro**

Seven files, 364 call sites (mechanical script conversion plus manual review):

| File | New `ARKRTOS_CONSOLE_PRINTF` | Notes |
| --- | --- | --- |
| `example/qemu_loongarch64/main.c` | 125 | includes a hand-merged `fs_list_cb()` |
| `example/qemu_imx6ull_ark/main.c` | 131 | adds `ldrv_console_line()` for `arkrtos_ldrv_console_set()` |
| `example/qemu_riscv32/main.c` | 53 | hand-merged `fs_list_cb()` |
| `example/qemu_loongarch32/main.c` | 32 | two single-statement lock pairs unwrapped |
| `example/qemu_loongarch64/net_demo.c` | 10 | — |
| `example/cpp_demo/cpp_demo.cpp` | 11 | adds `#include "arkrtos_log.h"` |
| `example/qemu_mps2_an386/main.c` | 3 | — |

Conversion discipline:

- `putu(x)` → `%lu` with `(unsigned long)(x)`. On these targets newlib defines
  `uint32_t` as `unsigned long`, so `%u` triggers `-Wformat`, and the gates treat a
  warning as failure.
- `putc(var)` → `%c`; `puts(var)` → `%s`; `puts("literal")` is folded into the format
  string, escaping `%` and backslashes.
- **`puthex` format is chosen per board** (see below).
- Only lock pairs whose body holds a single PRINTF are unwrapped; composite lock pairs
  stay as they are.

**`puthex` semantics differ per board: byte-exact preservation this round, no
opportunistic unification**

> **Superseded (2026-12-02)**: all eight boards now follow "`0x` + 8 fixed-width
> lowercase" and `tools/puthex_gate.py` holds them. The table and the "filed as a
> new backlog item" text below are the readings of that round, kept as history;
> the current contract is §21.14.

The contract in `kernelsrc/include/arkrtos_hal.h` is "hexadecimal, **no 0x prefix**,
fixed width 8". Reality:

| Board | Actual output | vs. contract |
| --- | --- | --- |
| `imx6ull_100ask`, `qemu_mps2_an386` | `00000120` (no 0x, **uppercase**) | conforms |
| `qemu_loongarch64`, `qemu_loongarch32`, `qemu_riscv32` | `0x00000120` (**0x prefix**, lowercase) | does not conform |
| `stm32f401/f427/h743` | not implemented | — |

The first conversion pass normalised everything to `0x%08lx`, and `ldrv_gate` went red
immediately: it parses `imx6ull_ark` output by `gdir=%08x` (no 0x), and nothing matched.
That is exactly the gate treating the format as a contract. The conversion now picks the
format per board, **reproducing every board's current bytes**, and "unifying the HAL
semantics" is filed as a new backlog item: change all five boards, three parsing gates
and the sample output in the docs in one go, not mixed into the whole-line atomicity
commit, or verification cannot be attributed.

**Evidence**

- `tools/format_gate.py` clean; LA64 / RV32 / M4 / imx6ull_ark / la32 examples plus the
  `USE_CPP=1` C++ profile build with `-j8` at **0 warnings, 0 errors**.
- `tools/qemu_m4_gate.py` → 13/0; `tools/qemu_a7_boot_gate.py` /
  `qemu_a7_kernel_gate.py` → OK; `tools/ldrv_gate.py` → `LDRV-GATE OK` (it parses
  `[LDRV]`/`[GPIOD]` readouts by line start, so any format drift goes red);
  `tools/elf_gate.py` clean; `tools/linux_abi_gate.py` → 13–14/0 (an occasional QEMU
  timing wobble with `build` enabled; `--no-build` rerun is green, recorded in §21.11).
- Host profiles: `LOG-HOST OK 81 checks` / `LOG-HOST NORING OK 61 checks` /
  `LOG-HOST OFF OK 12 checks`.

**Remaining boundary**

- Two bare writes are **deliberately kept**: `arkrtos_board_putc(s_*_line[i])` at
  `elf_demo.c:157` and `mod_demo.c:81`. They are byte-by-byte flushes of a line buffer
  which already runs under the lock; the bare byte exit is the design there.
- Whole-line output from interrupt context still needs care: `puts` in an ISR takes the
  lock with the ISR sentinel, and if a pinned task holds it the ISR spins to its budget
  and gives up (returning the bytes written) rather than deadlocking. Whole-line output
  in an ISR is not the intended use of this interface.
- `snprintf` is a libc dependency, the same one `ARKRTOS_LOGI` and friends already have;
  a bare-metal profile without libc must supply `snprintf` or call
  `arkrtos_console_puts()` with a ready-made string.

### 21.13 The load ledger must be written before the task can be scheduled (2026-12-02)

**Symptom: the readout is lost, not the program**

```
[sig] exec rc=0
[sig] finished after 0 ms, exit code (not reported)
```

The same `linux_abi_gate` was 14/0 green a few runs earlier; this run both
`[linux]`'s `exit code 7` and `[sig]`'s `exit code 138` vanished, while all 31
checks of those two fixtures (and every check of the pipe, dup and rseq blocks)
were `ok`. The programs finished; what went missing was the kernel-side **exit
code readout**. This intermittent used to be filed as "QEMU timing flakiness".
It is not.

**Root cause: a window between "task is runnable" and "ledger is written"**

Exit codes are booked on the spot, keyed by "who exited, in which space":
`arkrtos_elf_note_task_exit()` walks the ledger and only records when it finds
`s_elf_task[space] == task_id`. The loader used to do this in two steps:

1. `elf_start_task()` calls `arkrtos_task_register()`, which puts the new task
   into the **ready set** — from that instruction on, one tick can switch to it;
2. only after returning to `arkrtos_elf_exec_space()` were `s_elf_task[]`,
   `s_elf_info[]` and the instance sequence number written.

A tick landing in between lets a fast program (the sig fixture kills itself, the
dyn fixture finishes in 0 ms) reach its exit path while `s_elf_task[space]` is
still 0. `note_task_exit()` cannot tell whose exit it is, so the code is dropped.
Whether it happens depends purely on scheduling order, which is why the same
image passes and fails on alternate runs — and why "just rerun it" is a lying
criterion.

**Fix: write the ledger inside the same critical section — not wait longer, not
loosen the check**

- `elf_start_task()` takes a `p_info` parameter and, after
  `arkrtos_task_register()` and before `ARKRTOS_EXIT_CRITICAL()`, writes
  `p_info->task`, `p_info->seq` (via `elf_result_new_instance()`),
  `s_elf_task[space]`, `s_elf_info[space]` and `s_elf_last` in one go.
  Interrupts are off inside that section, so the task cannot run; the moment the
  section ends the ledger is already in place.
- The ledger block at the tail of `arkrtos_elf_exec_space()` is deleted — one
  fact, one place. A "second source of truth" would eventually diverge.
- The `fork` path is the same shape (the child is runnable right after
  registration), so its ledger block moves into the critical section too.
  `execve` (`arkrtos_elf_exec_replace()`) needs no change: it replaces the
  caller's own image, and the caller cannot exit before the call returns.

**Verification**

- `linux_abi_gate`: `2 failed` → `14 passed, 0 failed`, with
  `exit code 7 / 55 / 138 / 56 / 57` all present and the parser self-check still
  rejecting all 16 corrupted samples.
- Repeated `--no-build` runs of the same image no longer swing.

**Why this deserves its own section**

This was not "an unstable gate" but **an exit-code channel that silently drops
codes at certain scheduling points**. A flight-grade readout channel cannot rely
on luck: every window where "the task is runnable but the ledger is not yet
written" must be closed by a critical section, never papered over by longer
waits or reruns.

### 21.14 One contract for the board-level hex outlet (2026-12-02)

**Symptom**: the same `arkrtos_board_puthex()` was written three different ways
across eight boards.

| Board | Implementation at the time | Shape on the wire |
| --- | --- | --- |
| `qemu_loongarch64` / `qemu_loongarch32` / `qemu_riscv32` | `puts("0x")` + lowercase table | `0x00000120` |
| `imx6ull_100ask` / `qemu_mps2_an386` | no prefix + uppercase table | `0000012A` |
| `stm32f401` / `stm32f427` / `stm32h743` | **no implementation at all** | missing symbol at link time |

This was not a style question. (1) The gates parse console readings by line
prefix, so a different board means a different assertion -- exactly the coupling
a multi-arch RTOS must not have. (2) The same diagnostic code looked different on
different boards, so an operations script written against "the reading format"
works only sometimes. (3) Three STM32 boards had no implementation, i.e. the
HAL contract lived only in a header with nothing proving it had ever been
executed. The previous round preserved each board's shape byte for byte so the
row-buffer migration stayed attributable, and filed the unification as debt;
this round clears it.

**Contract** (`kernelsrc/include/arkrtos_hal.h`, now fixed):
exactly 10 characters -- `"0x"` + 8 fixed-width **lowercase** hex digits,
**no leading-zero suppression**. Same shape as `printf("%08x")` plus the `0x`:
addresses, masks and error codes on the console must be distinguishable from
decimal at a glance, and fixed-width matters to line-prefix parsers.

**Why "with 0x" rather than "without"**: the three QEMU boards and every
historical reading (`FATAL estat=0x... ecode=0x...`, `uart=0x...`) already had
that shape. Removing the prefix would make hundreds of recorded evidence lines
disagree with current output -- either rewriting evidence or annotating every
sample, both far more expensive than touching two boards. The other direction
touches only `imx6ull_100ask` and `qemu_mps2_an386`, whose `puthex` has **no
call site on a normal path** (fault reporting only), so the visible surface is
zero.

**Why not factor out a shared implementation**: `putc` is the only hardware
point; format logic travels with it, so each board `.c` compiles and runs on its
own with just its `putc/puts`. Moving the 8-line formatter into a kernel file
would make every board file depend on "the kernel also compiled thatTU" -- eight
Makefiles / `sources.mk` (including Keil projects) would need the new file. That
is eight build couplings for eight lines of formatting. The price of duplication
is that the eight texts must agree, so a gate holds them.

**Gate**: `tools/puthex_gate.py`, registered in `ci_gate` as `puthex`.

1. **Static (A)**: all eight boards define `arkrtos_board_puthex()`; after
   stripping comments the body must contain the lowercase table
   `0123456789abcdef`, call `puts("0x")` first, and loop
   `for(shift = 28; shift >= 0; shift -= 4)`. Any `ABCDEF`, `started` or
   `nib == 0` is a failure (leading-zero suppression breaks fixed width).
2. **Behaviour (B)**: the **real function body** is cut out of each board's
   source (not copied), compiled on the host behind `putc/puts` stubs, and run
   against `0 / 1 / 0xABCDEF12 / 0xFFFFFFFF / 0x0000BEEF`, comparing character
   by character with `0x%08x`. A grep can only show "looks like"; this shows
   "is" -- eight separate compilations and executions, no shared reference
   implementation.
3. **Self-check (C)**: six bad shapes (uppercase table / missing 0x /
   leading-zero suppression / 7 digits / hardcoded constant / missing function)
   must all be refused. A checker that goes blind must not stay green.
4. **QEMU (D, `--qemu`)**: a real LA64 run; the banner's `uart=<value>` must
   equal `"0x%08x" % ARKRTOS_QEMU_UART_BASE` (read `uart=0x1fe001e0` this
   round). Off by default -- the full `ci_gate` already has QEMU items; this is
   the manual evidence port.

**Verification**

- `tools/puthex_gate.py`: `PUTHEX-GATE OK: 8 board(s) share one contract`,
  `behaviour: 8 board(s) executed on the host`, `self-check: 6 bad shape(s)
  refused`; `--qemu` read `uart=0x1fe001e0`.
- `tools/format_gate.py`: `FORMAT-GATE OK: 567 own C/asm file(s) clean on F1-F4`.
- No gate needed changing: `ldrv_gate` / `linux_abi_gate` / `elf_gate` contain
  no assertion that depends on "no 0x" ( `puthex` appears only in the boot
  banner, fault dumps and the virtio-net MAC, none of which are parsed by hex
  shape). The debt line "sync the three parsers" was a precaution; measured, it
  needed zero edits.
- Full `ci_gate`: `131 check(s) passed, 0 failed` (132 items after adding
  `puthex`).

**One risk noted, not acted on**: `drvnet.c` prints the MAC by calling `puthex()`
per byte, so it reads `000000ab:000000cd:...` -- ugly but **correct**, and no
gate depends on it. Making it 2 digits would need a separate "byte hex" outlet;
out of scope here, to avoid turning "unify the contract" into "change output
while at it".

## 22. Cortex-A7 Linux ABI port surface + ARM 32-bit EABI numbering (2026-11-30)

### 22.1 Why the numbering table comes before the board switch

"A7 supports the Linux ABI" is two independent facts; doing them together only
produces a sentence nobody can falsify:

1. **Numbering**: ARM 32-bit EABI numbers are **not** asm-generic (`write`=4,
   `read`=3, `exit`=1, `openat`=322, `mmap2`=192). Reusing `LX_SYS_*` maps every
   call onto a *different* syscall — "it runs, but everything is wrong", worse
   than refusing to load. This part is register-agnostic and can be pinned by a
   pure-data host test.
2. **Port surface**: frame size, semantic register ids, signal-frame placement,
   `execve` landing, `fork` replay, TLS and cache maintenance. This one needs the
   real A7 frame layout.

So: numbering first (`ARKRTOS_LINUX_ABI_ARM_EABI` + host ARM tier), then the port
surface. The board-level `ARKRTOS_USE_LINUX_ABI` stays **off** (see 22.5).

### 22.2 Table: static data + one translation at entry

- `static const lx_arm_nr_t s_arm_nr[]`, one `{hw, canonical}` per row, comparable
  line by line with `arch/arm/tools/syscall.tbl`;
- `lx_nr_arm_to_canon()` handles the private range (`0x0f0000 + n`: 2 =
  `cacheflush`, 5 = `set_tls`) first, then a linear scan; miss returns
  `0xFFFFFFFF`;
- `lx_nr_norm()` translates exactly once at entry; internal numbers stay
  asm-generic, so the dispatch table needs no second copy;
- `lx_note_nr()` records the **hardware** number (the histogram must match what
  the program actually sent); misses count into `LX_STAT_OTHER` and return
  `-ENOSYS`;
- `mmap2`'s `offset` is a **page number**: the conversion lives in the dispatch
  layer and checks overflow first. Doing it inside `lx_mmap_file()` is wrong —
  anonymous mappings never reach there, and "the page number does not fit" is the
  request's own fault, not something `MAP_ANONYMOUS` should excuse.

### 22.3 Why a table and not a `switch`

The first version was 60 `case N: return X;` lines. The union coverage dropped
from 97.00% to 96.66%: each `case` is one executable line and the host ARM tier
only exercises 19 representative mappings, i.e. **adding numbers forced the gate
to move**. As a static table the rows produce no code and the union went back to
97.35%. Bonus: the whole table prints, diffs and can be audited against Linux;
switching to "sorted + binary search" later only touches the lookup function.

### 22.4 The eleven port entries (`#if (ARKRTOS_USE_LINUX_ABI == 1)`)

| symbol | A7 answer | difference from LA64 |
|---|---|---|
| `linux_syscall_num` | `svc 0` (imm24 == 0) ⇒ frame word `A7_FR_R0+7` = **r7** | number register differs (`$a7` on LA64) |
| `svc_set_ret_signed` | writes `r0` directly | 32-bit registers: no sign extension needed |
| `svc_frame_bytes` | 72 (18 words) | LA64: 256/528/1040 |
| `svc_frame_reserve` | below the **user sp**, 16-byte aligned, floor = user page base | A7's C section runs on the trap stack, so it need not dodge a kernel call chain |
| `svc_frame_export/import` | whole 72-word copy; import keeps mode bits only, clears T, `PAD=0` | same semantics |
| `svc_user_reg/set_user_reg` | 0=pc 1=sp 2=lr 3=**TPIDRURO** 4=r1 5=r2 | tp is not in the frame: `mrc/mcr p15,0,Rt,c13,c0,3` |
| `svc_exec_frame` | zero 18 words, write `USP/PC/CPSR(User\|ARM)`, entry must fall inside `ARKRTOS_ELF_WINDOW_BASE/SIZE`, then `dsb`+`ICIALLU`+`isb` | same job |
| `svc_restart` | `PC -= 4` | same job |
| `set_user_tls` | write TPIDRURO + `isb`, return 0 | ARM has no `arch_prctl`; `__ARM_NR_set_tls` is the only path |
| `user_cache_flush` | 32-byte-line `DCCIMVAC` + `ICIALLU` + `DSB/ISB` | I/D caches are currently off (`a7_mmu_init` only sets `SCTLR.M`), so this is a no-op today; still maintained unconditionally |

`arkrtos_port_svc_get_arg()` widens to six arguments in the Linux ABI tier
(`mmap` takes six; not widening reads the fd as 0 ⇒ "a valid but foreign fd" and
`-EBADF` that looks like the caller's bug).

### 22.5 Why the board switch stays off

`arkrtos_port_paging_*` exists **only** for LA64 (`grep -rn "arkrtos_port_paging_"
kernelsrc/port/arm` is empty). Turning on `ARKRTOS_USE_LINUX_ABI` for A7 needs a
whole A7 paging backend (`mmap` / demand paging / page permissions); flipping the
board config now only yields an image that links and dies at boot, and turns the
two green A7 gates red. Therefore the port code is entirely inside
`#if (ARKRTOS_USE_LINUX_ABI == 1)` (zero bytes in default builds; both QEMU tiers
re-run unchanged), and it is compile-verified standalone with
`-DARKRTOS_USE_LINUX_ABI=1 -DARKRTOS_USE_ELF=1 -DARKRTOS_ELF_WINDOW_BASE=...`.
The remaining work is listed in [欠账盘点](欠账盘点.md) §6 and [已知限制](已知限制.md):
A7 paging backend, board enablement, and the 32-bit `sigcontext` layout (the ABI
layer's signal frame is 64-bit today, so `rt_sigaction` answers `-ENOSYS` on ARM).

### 22.6 Readings

- Host: `LINUX-ABI ARM-HOST OK 46 checks, 0 failed` (plus a FILEMAP tier, 46);
  baseline tier still `LINUX-ABI HOST OK 544 checks, 0 failed`;
- Coverage: with `linuxabiarm` / `linuxabiarmfilemap` merged into the union,
  `linux_abi` = 97.35% (baseline 97.00%) ⇒ `COVERAGE-GATE OK`;
- QEMU: `QEMU-A7-KERNEL-GATE OK` (both `imx6ul-kernel` and `imx6ul-user` green).

## 23. Syscall surface: `lseek` / `_llseek` / `dup2` / `ioctl` / `getrandom` / `madvise` (2026-11-30)

### 23.1 Why this batch: no refactor of the existing read/write path

All six numbers share one precondition: **they touch only the fd table's cursor or
flags, never the data movement**. `readv`/`writev` are not in this batch because
they would require splitting `lx_read`/`lx_write` into `core + wrapper` (the socket
branch also has to read the `p_ctx` arguments); that is a refactor rather than a
missing number, so it gets its own batch where both the risk and the diff stay
bounded.

### 23.2 `lseek` and `_llseek`: one cursor arithmetic, two return channels

`lx_seek_core(fd, off, whence, &pos)` holds the only cursor arithmetic:

| whence | base |
|---:|---|
| 0 `SET` | 0 |
| 1 `CUR` | `s_fd[idx].off` |
| 2 `END` | `s_fd[idx].size` (the size recorded at open) |

`lx_lseek` and `lx_llseek` differ only in the **channel**:

- `lseek`'s `off_t` is 32-bit **signed**, so the argument is sign-extended from
  32 bits (`(long long)(int32)ARG`); without that, `lseek(-1, SEEK_CUR)` would jump
  forward by 4 GiB.
- `_llseek` is ARM 140 with `(fd, hi, lo, uresult, whence)`; the result is split
  into two u32s written to user memory and `hi/lo` are combined **unsigned** (Linux
  does `((loff_t)hi << 32) | lo`), so negative positions cannot be expressed on that
  path -- no invented sign rule.

### 23.3 The return value collides with the dispatcher's sentinel range

The dispatcher uses `0x7FFFFFxx` as an internal sentinel (`LX_RET_PTR_DONE` /
`LX_RET_EXEC_DONE` / `LX_RET_RETRY`). A 32-bit `lseek` legitimately returns up to
`0x7FFFFFFF`, right inside that range. In the first implementation `lx_finish()` saw
`rc == LX_RET_PTR_DONE` and returned on the assumption that the handler had already
written the value, so **user-mode `a0` was left untouched**; `ck_ret()` reported
`ret not written` and the test went red immediately.

The fix is not "make `lseek` return something smaller": when `pos >= 0x7FFFFE00`,
`lx_lseek` writes the result itself with `lx_ret()` and returns `LX_RET_PTR_DONE`.
The sentinel range is an internal dispatcher convention and no syscall's value range
should have to bend around it -- otherwise the next return value that lands in that
range (`pread64`'s byte count, `write`'s byte count on a larger volume) would be
swallowed silently in exactly the same way.

### 23.4 `ioctl`: four commands only, honest `-ENOTTY` for the rest

| cmd | meaning | where it lands |
|---|---|---|
| `FIOCLEX` 0x5451 | set `FD_CLOEXEC` | `lx_fd_set_cloexec(idx, 1)` |
| `FIONCLEX` 0x5450 | clear `FD_CLOEXEC` | `lx_fd_set_cloexec(idx, 0)` |
| `FIONBIO` 0x5421 | set/clear `O_NONBLOCK` | flips that one bit, all other flags preserved, via `lx_fd_set_fl()` |
| `TIOCGWINSZ` 0x5413 | answer 24x80 | a fixed value: this board has no real terminal size, and a fixed value beats `-ENOTTY` (many programs treat failure as "not a terminal" and change behaviour) |
| `FIONREAD` 0x541B | bytes left in a pipe read end | `s_pipe[pi].count`, 0 for other fds |
| `TCGETS`/`TCSETS` family | **`-ENOTTY`** | this layer has no termios state machine; faking an all-zero `termios` (or pretending to accept `cfmakeraw`) would make a program believe it changed echo and line buffering when nothing happened |

`FCNTL(F_SETFD)` and `ioctl(FIOCLEX)` express the same thing, so the landing point
is factored into one `lx_fd_set_cloexec()` (on the socket tier it also keeps the
`sflags` copy in sync, which `exec` relies on when handing the fd back).

### 23.5 `getrandom`: a PRNG, said out loud

A self-driven xorshift64* seeded once from "kernel millisecond count + static
address" (the all-zero state is a fixed point, so it is folded with a non-zero
constant). **Not unpredictable**; the intended uses are hash seeds, temporary names
and sentinel values. This kernel has no entropy pool, no `/dev/urandom` and no
hardware RNG peripheral, so the interface is documented at that level instead of
being wrapped as "secure random" -- such a wrapper is an unverifiable hazard in a
system that expects audit trails.

The flags test matches Linux's `GRND_VALID_FLAGS` (`NONBLOCK|RANDOM|INSECURE`) and
**flags are checked before the length** (again the Linux order).

### 23.6 `madvise`: arguments validated as Linux does, the action is honestly empty

The address must be 4 KiB aligned and `advice` must be in `0..15` / `18..21`,
otherwise `-EINVAL`; otherwise 0. `len` plays no part: this layer has no page cache,
readahead or reclaim, so "doing something" keyed on the length would be wrong.

### 23.7 Two details worth recording

- **`_llseek` checks `ures == NULL` before touching the cursor**: Linux also copies
  first and only then moves `f_pos`, otherwise a failure would leave the cursor
  already moved and a retry would read misaligned data.
- **`FIONBIO` on the console is a no-op, not an error**: programs routinely set
  `0/1/2` non-blocking together and should not fail wholesale just because one of
  them is the console.

### 23.8 Readings

- Host: `LINUX-ABI HOST OK 614 checks, 0 failed` (baseline tier; 544 in section 22);
  `LINUX-ABI ARM-HOST OK 52 checks, 0 failed` (ARM tier; 46 in section 22, plus six
  numbering assertions);
- Coverage: `arkrtos_linux_abi` union 97.24% (baseline 97.00%) ⇒ `COVERAGE-GATE OK`;
- QEMU: **no new fixture** in this batch (the six numbers' semantics depend neither on
  page tables nor on the port, and the host tier runs the same `lx_dispatch`
  branches); listed in
  [Linux ABI](Linux可执行文件兼容-系统调用ABI.en.md) section 1.1.

## 24. Syscall surface continued: `readv` / `writev` (2026-11-30)

### 24.1 Why the core split comes first

`readv`/`writev` must match `read`/`write` line by line: fd resolution (including
`fd 0..2` aliases after `dup2`), console reads returning EOF, blocking pipe with
tick replay, file cursor advance, partial delivery on `-EFAULT`. Copying that into
`readv` guarantees two implementations that drift apart, so `lx_read`/`lx_write`
were first split into `lx_read_body(p_ctx, fd, ua, want, allow_sock)` /
`lx_write_body(...)`, leaving the syscalls as thin wrappers that pull three
arguments out of `p_ctx`.

### 24.2 iovec layout follows the target word size, with no `#if`

`struct iovec { void *iov_base; size_t iov_len; }` has two target-word-sized
fields, so the implementation copies `unsigned long[2]` in one go: 16 bytes on
LA64, 8 bytes on ARM EABI and RV32. One code path, two layouts -- and the host tier
(32-bit) exercises exactly the ARM one.

### 24.3 Validate the fd before walking the iovec (a real deviation the ARM tier caught)

The first version walked the iovec and called the body per segment: a table of
all-zero lengths hit `continue` for every entry, so **a bad fd returned 0**. The
caller reads that as "EOF", while Linux's `readv`/`writev` do `fdget` first and
return `-EBADF`. The ARM tier (`readv(145, iov, 1)` on a bad fd) went red on the
first run; `lx_fd_valid()` now runs up front: `fd 0..2` are always valid (alias if
present, EOF/console otherwise) and anything else must exist in the fd table.

### 24.4 Edge table

| Case | Behaviour | Why |
|---|---|---|
| `iovcnt == 0` | 0 | same as Linux: nothing to move, and the iovec pointer is not touched |
| `iovcnt < 0` or `> 1024` | `-EINVAL` | `UIO_MAXIOV` is 1024; anything larger is caller error |
| a segment `len > INT32_MAX` | `-EINVAL` (never truncated) | a truncated "legal but wrong" count can only be found by comparing data upstream |
| a segment `len == 0` | skip it, continue | a zero-length segment is not EOF; treating it as EOF would drop later data |
| a short read/write | stop right there, return the total | Linux stops at that segment too; continuing would invent data the kernel refused |
| a failing segment after bytes were moved | return the amount moved | partial success is partial success; the delivered count must not be erased |
| socket fd | `-ENOSYS` | `lx_sock_read()` reads `(fd, buf, len)` out of `p_ctx`; reusing it would treat the iovec pointer as a buffer |

### 24.5 A host harness bug fixed along the way

`host_copy_from()` / `host_copy_to()` checked
`(a < U_BASE) || (len > U_SIZE - (a - U_BASE))`: for an address far above the
window base, `U_SIZE - (a - U_BASE)` wraps unsigned into a huge number, so an
**out-of-window high address was accepted** and `memcpy` read outside `g_user` --
a test that meant to check `-EFAULT` segfaulted instead. The offset is now computed
first and addresses below the base fold into a value that always fails.

### 24.6 Readings

- Host: `LINUX-ABI HOST OK 641 checks, 0 failed` (614 in section 23);
  `LINUX-ABI ARM-HOST OK 54 checks, 0 failed` (52 in section 23, plus two numbering
  assertions), FILEMAP tier identical;
- Coverage: see `python tools/coverage_gate.py` for the merged `arkrtos_linux_abi`
  figure;
- QEMU: **no new fixture** in this batch; `readv`/`writev` are listed in
  [Linux ABI](Linux可执行文件兼容-系统调用ABI.en.md) section 1.1.

## 25. Cortex-A7 paging backend: per-space page tables + 4 KB pages + frame pool (2026-11-30)

### 25.1 Why (the debt, verbatim in spirit)

The debt ledger section 6 said the `arkrtos_port_paging_*` family existed **only
on LA64**, and that A7 could not open `ARKRTOS_USE_LINUX_ABI` before a full A7
paging backend existed. This section delivers the first tier of that: **the
backend** -- window, page tables, frame pool, release and dynamic aliases all
produce readings on `mcimx6ul-evk`. Binding Apps to spaces, ELF loading and
`mmap` are the next tier (B8-M2).

### 25.2 Relation to the per-task page tables (section 20)

The two ports are **mutually exclusive**, not stacked: `MMU_PER_TASK` copies the
kernel table per task and changes AP bits (one 4 KB page per task, enough to
prove the privilege mechanism); `PAGING` copies the kernel table per space and
replaces the whole 4 MB window with a coarse L2 of 4 KB pages backed by the
frame pool (what a loader and multi-space accounting need). Both switch by
writing TTBR0, so enabling both would fight; `arkrtos_a7_paging.c` has an
`#error` guard and the Makefile forces `MMU := 0` when `PAGING=1`.

### 25.3 Mechanism

1. **Kernel-table take-over**: `arkrtos_port_paging_init()` copies the identity
   table built by `a7_mmu_init()` into `s_a7pg_kern_l1`, installs it and reads
   TTBR0 back (installed != read back, reported separately).
2. **One L1 + one L2 per space**: `a7pg_space_build()` copies the kernel table,
   replaces the window's 4 section entries with a coarse-table pointer, sets all
   256 small-page entries to PL1-only, then fills the 1024 4 KB frames taken for
   that space (`AP=PL0 RW`, `TEX=WB-WA`, `C=1 B=1`). The tables live in `.bss`
   and stay in PL1.
3. **Switch**: `TTBR0 <- space L1`, `DSB`, `TLBIALL`, `DSB`, `ISB`. Kernel
   stacks are identity-mapped, so writing TTBR0 and fetching immediately after is
   safe; no LA64-style deferral is needed.
4. **Frame pool**: 4096 frames at `0x89000000`, bitmap first-fit. A space takes
   the whole window (1024 frames) and **zeroes the run** (returned frames must
   not carry another space's bytes).
5. **Release**: drop the space's window entries, invalidate its table, give the
   1024 frames back; if the caller is standing in that space, switch to the
   kernel table first.
6. **Dynamic aliases**: 8 VA slots (for driver `ioremap`-style use); registering
   one turns the kernel entry into a small page and invalidates every space
   table so they rebuild.

### 25.4 Two root causes found and fixed in this round

| Symptom | Root cause | Fix |
|---|---|---|
| Probe writing the window VA produced `[A7 FATAL] dabt fsr=00000808 far=40000000` (synchronous external abort); with another VA it "succeeded" but read back the other space's value | **The MMU was never enabled in the PAGING tier**: `main()` only called `a7_mmu_init()` when `MMU_PER_TASK == 1`; with the MMU off, writing TTBR0 changes nothing and `0x40000000` has no RAM behind it | condition in `example/qemu_imx6ull_ark/main.c` became `#if (ARKRTOS_USE_MMU_PER_TASK == 1) \|\| (ARKRTOS_USE_PAGING == 1)` |
| After that, the window still walked the identity section; a print added inside `arkrtos_port_paging_init()` **never appeared** | **`arkrtos_mpu_module_init()` was compiled out**: `arkrtos_init.c` guarded it with `#if (ARKRTOS_USE_MPU == 1)`, so the PAGING tier never built `s_a7pg_kern_l1` and installed an empty table -- it looked like "TLB one step behind" but initialisation had never run | `kernelsrc/src/arkrtos_init.c`: guard is now `#if ((ARKRTOS_USE_MPU == 1) \|\| (ARKRTOS_USE_PAGING == 1))` |

Plus one **real bug** rather than a wiring issue: for a small page the TEX bits
are at **8:6**, while for a section they are at **14:12**. The first
`a7pg_page_from_section()` copied bits 14:12 straight into the page entry, which
overwrote PA bit 12 (`0x8900103E`, PA bumped to `0x89001000`): the whole window
shifted by one page, **silently** -- still a legal page, just the wrong one. Fix:
`A7PG_TEX_WBWA_PAGE (1u << 6)` and `(((sec >> 12) & 0x7u) << 6)`; the section
macro is kept only as a side-by-side reminder.

### 25.5 Probe and gate

`a7pg_probe()` prints six lines before `arkrtos_start_idle()`:

```
[PG] spaces=4 pool=0 pairs=512
[PG] act0=0 wr_a=1
[PG] act1=0 zero=1 wr_b=1
[PG] iso=1 used0=0 used1=2048
[PG] rel=0 used2=1024 re=0 used3=2048 zero2=1 keep=1
```

`tools/qemu_a7_paging_gate.py` (ci_gate item `imx6ul-paging`) **derives** the
expected `spaces` / `pairs` / `usedN` from the board header
(`ARKRTOS_PAGING_APPS_MAX`, `ARKRTOS_A7_PG_WIN_SIZE`, `ARKRTOS_A7_PG_POOL_FRAMES`)
instead of hard-coding them, and requires: same VA disjoint across spaces,
first read in space 1 is zero, write/read-back in both spaces, release drops one
window, re-activate takes a fresh **zeroed** window, space 0 untouched, plus the
kernel still alive after the switch (`[A]`, `[B]`, `svc_ok`, `d_tick`, `d_ms`,
no `[A7 FATAL]`, no `[STK]`). The parser self-check feeds 24 degenerate logs and
every one must be rejected.

### 25.6 Readings

```
$ env -u PYTHONHOME -u PYTHONPATH python tools/qemu_a7_paging_gate.py
ok   imx6ul-paging      window iso (space0/space1 disjoint), frame pool 2048/4096
                         (2 win), release/re-activate 1024/2048 (fresh zeroed),
                         512 pairs, S=4, tick+switch+SVC alive on mcimx6ul-evk
QEMU-A7-PAGING-GATE OK (per-space page tables + frame pool on mcimx6ul-evk)
```

The same image ran 40 s with 16 `[A]` rounds, 16 `[B]` wakes, 16 `[K]` rows and
no `[A7 FATAL]`.

### 25.7 Boundaries (not covered)

- **User tasks are not bound to spaces yet** (`arkrtos_paging_bind_task()` is
  called from the ELF loader tier, B8-M2). They still run from `.userram` at its
  identity address, so user-pointer checks (`copy_from_user`) return -2 and the
  `[U]`/`[F]` lines do not appear -- **expected**, not lost output; `[K]`'s
  `u_round` / `f_pass` still prove both user tasks run.
- No demand paging, no `mmap`, no per-page permissions (`mprotect`), no COW /
  fork / swap, no ASID (every switch does `TLBIALL`). Those come with the Linux
  ABI / ELF tier.
- QEMU is an L2 carrier, not silicon; see the board acceptance checklist.

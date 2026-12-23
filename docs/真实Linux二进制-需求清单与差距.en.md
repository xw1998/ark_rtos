# Stock distribution LA64 binaries: what they need and where Ark stands

> Carrier: QEMU LoongArch64 (`board/qemu_loongarch64`). **QEMU counts as on-board,
> not as real hardware.**
> Instruments: `tools/elf/realbin_probe.py` (probe) + `tools/realbin_gate.py`
> (7 gates). `ci_gate` tracks it as the `realbin` item.

---

## 1. The one-line conclusion

**A statically linked distribution binary ran to completion on 2026-11-20; a
dynamically linked one followed on 2026-12-06** (both under QEMU LA64). What runs is
a `hello` from the LoongArch glibc toolchain: the static one is 623 728 B (§5.3); the
dynamic one has `PT_INTERP=/lib64/ld.so.1` + `DT_NEEDED libc.so.6` and uses glibc
2.28's **real** `ld.so.1` and `libc.so.6`, not a self-written loader. Criteria and
readings: [Real Linux dynamic linking](真实Linux动态链接-范围与分期.md) §3 (P3) and
[QEMU emulator port](QEMU模拟器移植与验证.md) §29.

**This is not "distribution programs run now"**: only one minimal
`printf` + `write` + `return 3` program was verified; `dlopen`, `locale`, `pthread`
and `malloc` have no fixture readings, it is QEMU only, and real musl dynamic has no
toolchain yet.

The difference is not size, it is **what the binary asks the kernel for**: which
virtual address it wants, whether it has `PT_TLS`, whether its dynamic section
carries `GNU_HASH` / symbol versions / `INIT_ARRAY`, whether its relocations
include TLS and `IRELATIVE`, and how deep the dependency chain goes. `readelf`
prints all of it, but `readelf` never tells you which of those Ark cannot do.

---

## 2. What this page delivers, and what it does not

| | Status | Evidence |
| --- | --- | --- |
| A recomputable list of "what a real binary needs" | **Delivered** | two real samples, §4 |
| The probe cannot pass bad input and cannot disagree with `ldso.c` | **Delivered** | 7 gates green, §9 |
| Per-number syscall histogram (which numbers really get issued) | **Delivered, switch defaults off** | QEMU readout, §8 |
| A stock distribution binary **actually running** | **Static yes, dynamic no** | §5.3: a glibc static hello loads, runs and exits; dynamic linking still has no `ld.so` surface (§7) |
| The full syscall profile of one distribution image | **No** | cannot be sampled before the binary reaches `main`, §8 |

Evidence grading is unchanged: *compiles only* / *verified under QEMU* /
*unverified*. Every number below is the second or third kind, and the third kind
is labelled as such.

---

## 3. Using the probe

```bash
py -3 tools/elf/realbin_probe.py hello_dyn.elf hello_static.elf
py -3 tools/elf/realbin_probe.py hello_dyn.elf --sysroot <sysroot dir>
py -3 tools/elf/realbin_probe.py hello_dyn.elf --sysroot <dir> --json
```

Exit-code semantics are the part that gets misread:

- `0` — everything this binary needs is already supported and it lands in the
  current window;
- `1` — there are blockers; the list *is* the to-do list, in dependency order;
- **`1` is a normal probe result, not a script failure**.

The probe is pure `struct` parsing: it never shells out to `readelf`, so the gate
runs anywhere. The relocation-name table is reconciled against binutils by the
gate's `reloc-name-audit` instead (SKIP with a printed reason when the toolchain
is absent, never a silent pass).

`--sysroot` is recursive (depth 3, cycles marked `cyclic`). "The dependency
exists" is **not** a blocker; "the dependency has blockers of its own" is.

---

## 4. Measured: two real samples

Both built with the local Loongson toolchain
(`loongson-gnu-toolchain-8.3-i686-mingw-loongarch64-linux-gnu-rc1.4`, glibc
rc1.4 / gcc 8.3.0) rather than downloading an Alpine/Debian image: reproducible,
offline, and path-controlled.

### 4.1 Dynamically linked (`hello_dyn.elf`, 20 464 B)

```
type=ET_EXEC machine=258 entry=0x120000570 size=20464 B
PT_LOAD x2  span=32896 B  [0x120000000, 0x120008080)  max_align=0x4000
PT_INTERP: /lib64/ld.so.1
PT_TLS: no   RELRO=True   exec-stack=False
DT_NEEDED: libc.so.6
hash: gnu=True sysv=True | versym=True verneed=True | init_array=True | relr=False | bind_now=False
relocs: R_LARCH_64 x5, R_LARCH_JUMP_SLOT x3
symbol versions needed: libc.so.6:GLIBC_2.27
blockers (4, dependency order):
  1. [address]         span [0x120000000, 0x120008080) vs window [0x2000000, 0x2200000)
  2. [interp-path]     /lib64/ld.so.1 is not in the VFS
  3. [dynamic-tags]    INIT_ARRAY, FINI_ARRAY, INIT_ARRAYSZ, FINI_ARRAYSZ,
                       GNU_HASH, VERSYM, VERNEED, VERNEEDNUM
  4. [needed]          libc.so.6 itself has blockers (interp-path/tls/dynamic-tags/relocations)
```

Three things that are easy to miss:

- **The main program is nearly clean** (5 `R_LARCH_64` + 3 `R_LARCH_JUMP_SLOT`).
  The hard part is `libc.so.6`: 1 571 208 B and 1 353 relocations
  (`R_LARCH_RELATIVE x1239, R_LARCH_64 x68, R_LARCH_IRELATIVE x20,
  R_LARCH_TLS_TPREL64 x17, R_LARCH_JUMP_SLOT x9`, matching `readelf -rW`
  item by item).
- `R_LARCH_IRELATIVE` is IFUNC: glibc uses it to pick `memcpy`/`strlen`
  implementations, so it is not "one more relocation kind" but **running user
  code at load time**.
- `GLIBC_2.27` in the version table means that even exporting every symbol under
  the right name would bind the wrong version without `VERSYM`/`VERNEED`
  matching.

### 4.2 Statically linked (`hello_static.elf`, 623 728 B)

```
type=ET_EXEC machine=258 entry=0x1200008e0 size=623728 B
PT_LOAD x2  span=572216 B  [0x120000000, 0x12008bb38)  max_align=0x4000
PT_INTERP: (none, static)
PT_TLS: yes   RELRO=True   exec-stack=False
DT_NEEDED: (none)
relocs: (none)
blockers (2, dependency order):
  1. [address] PT_LOAD span [0x120000000, 0x12008bb38) vs window [0x2000000, 0x2200000)
  2. [tls]     PT_TLS filesz=32 memsz=96 align=8
```

Static is **the closest tier**: no dynamic tags, no relocations, no dependency
chain — only address and TLS. Since 2026-11-20 its 623 728 B does fit in
`/mnt/ram` (the volume grew from 512 KiB to 4 MiB, see gate 6), but the probe
still reports the `[address]` and `[tls]` blockers. `[tls]` is descriptive:
with `ARKRTOS_USE_ELF_TLS` on, the loader does lay the TLS segment down (§5.1);
what still stops this file is `[address]`.

---

## 5. The six gates

| # | Gate | What the real binary wants (measured) | Ark today | Missing | Probe tag |
| --- | --- | --- | --- | --- | --- |
| 1 | Address space | `[0x120000000, …)` | **address width is 64-bit now (2026-11-20)**: no more `p_vaddr > 0xFFFFFFFF` rule, and the window VA is decoupled from physical frames (`make ... WIN_VA=0x120000000` lifts window base, kernel link base and fixture bases together). The wide-window profile runs `linux_hello` under QEMU: `PASS` + `exit 7`, no fatal (see [MMU进程模型与ELF装载](MMU进程模型与ELF装载.en.md) §11) | per-process VA space and runtime page tables (**the real static hello has already run inside the wide window**, 2026-11-20, §5.3); the native SVC parameter block is still `uint32[]`, so a wide-VA App must pass pointers through the Linux ABI | `[address]` |
| 2 | Interpreter | `PT_INTERP=/lib64/ld.so.1` | default: rejected (`ERR_FORMAT`); with `ARKRTOS_USE_DYNLOAD`: loads this repo's `ld-ark.so` only | the real glibc `ld.so` capability surface (§7) | `[interp-path]` |
| 3 | TLS | `PT_TLS` (16/144 inherited from libc; 32/96 static) + 17 `R_LARCH_TLS_TPREL64` + `set_tid_address` | default build: `arkrtos_elf.c` **never reads `PT_TLS`**. With `ARKRTOS_USE_ELF_TLS` on it reads the segment, lays down `tdata`, zeroes `tbss` and points `$r2` at it (2026-11-20, static local-exec, see §5.1). **The repo's own `ld-ark.so` now does `PT_TLS` + `R_LARCH_TLS_TPREL64`** (2026-11-21, §5.6) | a real libc's TCB layout (`tcbhead_t`/`dtv`), `DTPMOD`/`DTPREL`, `set_tid_address` semantics | `[tls]` |
| 4 | Dynamic tags | `INIT_ARRAY`/`FINI_ARRAY`, `GNU_HASH`, `VERSYM`/`VERNEED`/`VERDEF`, `RELACOUNT`, `FLAGS` | `ld-ark.so` handles only `NEEDED/STRTAB/SYMTAB/RELA/RELASZ/RELAENT/STRSZ/SYMENT/JMPREL/HASH` | run constructors, match symbol versions, GNU hash, `DF_1_NOW` | `[dynamic-tags]` |
| 5 | Relocations | `RELATIVE`, `64`, `JUMP_SLOT`, `IRELATIVE` (IFUNC), `TLS_TPREL64` | the kernel's static loader does only `R_LARCH_64 / RELATIVE / JUMP_SLOT` (both-aligned with `ldso.c` by the gate); **`ld-ark.so` also does `R_LARCH_TLS_TPREL64`** (2026-11-21, §5.6) | an IFUNC resolver (user code at load time) and `DTPMOD`/`DTPREL` | `[relocations]` |
| 6 | Dependency chain and storage | `libc.so.6` 1 571 208 B; static hello 623 728 B | `/mnt/ram` is a littlefs on a **4 MiB** RAM block device (`ARKRTOS_QEMU_BLK_SIZE = 4 * 1024 * 1024`, raised from 512 KiB on 2026-11-20); flash 2 MB, RAM 8 MB. **Capacity itself is now measured**: a 640 KiB file is written and read back byte-identical at boot | only dependency recursion (`DT_NEEDED` chain) is left | `[needed]` |

### 5.1 TLS path readings (2026-11-20)

This round moves gate 3 from "never reads `PT_TLS`" to "the static TLS path runs
and has a QEMU readout". It does **not** build a TCB, so it is still not the
same thing as "a distribution binary runs".

| Item | Reading |
| --- | --- |
| Switch | `ARKRTOS_USE_ELF_TLS` (default 0, `depends on ARKRTOS_USE_ELF`; on any non-LoongArch port turning it on is a compile-time `#error`) |
| Convention | **static local-exec**: `TP = PT_TLS.p_vaddr + bias`, non-negative TPREL |
| How the convention was established | two independent toolchains (this repo's newlib cross gcc and Loongson's 8.3 glibc `loongarch64-linux-gnu-gcc`) compiled the same two-variable TLS fixture; both disassemblies are `lu12i/ori/lu32i/lu52i + add.d $r12,$r12,$r2` with offsets **0** (`.tdata`) and **4** (`.tbss`) |
| What the loader does | reads `p_type=7`; validates (`filesz<=memsz`, alignment, a second `PT_TLS` is refused); copies `filesz` bytes into the task space; zeroes `memsz-filesz`; extends `hi` to the TLS end; passes `tls_va` as `tp` to `elf_start_task`, which writes it into the task frame slot `LA_FR_TP` (frame offset 8 = `$r2`) **after** the privilege drop |
| Fixture | `example/qemu_loongarch64/elf/tls_main.c` -> a signed 5008 B ELF whose exit code carries the verdict: 9 = `.tdata` template/TP wrong, 10 = `.tbss` not zeroed, 11 = `write` return wrong, **3 = both cells pass** |
| QEMU readout | `[tls] write /mnt/ram/tls_main rc=0 size=5008` / `[tls] exec rc=0` / `TLSOK` on the console / `[tls] finished after 0 ms, exit code 3` |
| Size (default -> on) | image `414896/448/5112340` -> `420944/448/5112340` (+6048 B text): `arkrtos_elf.o` `5003` -> `5531` (+528), `arkrtos_port.o` `11872` -> `11920` (+48), the rest is the 5008 B fixture blob and the demo prints. The default profile sits 688 B above the earliest 414208 baseline, from the 64-bit address arithmetic and the wide-VA diagnostics |
| Gate | `tools/elf_gate.py` section H: LA64 with the switch on must compile both TUs; RV32 with it on must **fail** and the error must name `ARKRTOS_USE_ELF_TLS` (measured); `ELF_PT_TLS=7` plus the four wiring points (read segment -> copy template -> zero tbss -> write frame) are pinned, with one mutation self-check |

**Amended 2026-11-20 (readings in §5.4)**: the row above that says "copies
`filesz` bytes into the task space; zeroes `memsz-filesz`" is **wrong** for a
real glibc static binary. Its `PT_TLS` `.tbss` is `NOBITS` and shares its address
with `.init_array` (measured: both at `0x120083638`), so zeroing by `p_memsz`
erases the constructor table. The rule is now "fill only the gaps": any byte
already backed by some `PT_LOAD`'s `p_filesz` range is left untouched, and `TP`
is preset **only when the loader actually wrote bytes** (when the block is fully
image-backed, that address holds other data and the program's own C runtime owns
the TLS block).

**Why both `__thread` variables in the fixture are `volatile`**: the first version
was not, `-O1` folded the TLS accesses into constants, and the linked output had
**no `PT_TLS` at all** — a fixture that measures nothing while looking green.

**What this does not do (do not read it as more)**:

1. **No TCB.** TP points at the TLS block; that is not glibc's TCB layout
   (`tcbhead_t`, `dtv`, the self pointer, module offsets all live on glibc's side).
2. **No TLS relocations.** The 17 `R_LARCH_TLS_TPREL64` in the real samples are
   still unhandled.
3. **No `set_tid_address` semantics.**
4. **Static local-exec only.** `initial-exec` / `local-dynamic` and dynamic TLS
   are untouched.
5. The probe's `[tls]` tag stays descriptive; what still stops the real static
   hello is gate 1 (`[address]`).

Two readings to keep straight:

- Gate 6 is a **precondition**, not an optimisation. If it does not fit, there is
  nothing to measure. It was measured once on 2026-11-20 (below).
- Gate 1 blocks the other five from being measured against a real distribution.
- Until gate 1 is solved, the other five cannot be sampled on a real binary —
  which is exactly the root cause of the §8 boundary.

### 5.3 A real static glibc binary loads and runs (2026-11-20)

First time a binary **not built on Ark** went from load to exit in one piece. The
sample is `hello_static.elf` from the LoongArch glibc toolchain: 623 728 B,
`e_entry=0x12000008E0`, no `PT_INTERP`, no relocations, no `DT_NEEDED`,
`PT_TLS` 32/96. The source is `D:/tmp/realbin/hello.c` (`printf` -> `fflush` ->
`write(1, ...)` -> `return 3`).

Readings (QEMU, **not silicon**; the image is uploaded with `fs put`):

```
$ exec /mnt/ram/realhello
hello from real loongarch64 linux binary, argc=1
direct write ok
[  115.113] <6>TASK:4009 task 4 exits (self kill)
[ELF] /mnt/ram/realhello: 543511 B, 2 segment(s), entry 0x00000001200008E0,
      sp 0x00000001201FC000, argc 1, task 4, space 0
[ELF] /mnt/ram/realhello: finished after 0 ms (space 0, exit code 3)
```

Four things have to line up before this counts as "ran":

| Item | Why it proves something |
| --- | --- |
| `hello from ... argc=1` | glibc's `printf` went through the `stdio` buffer and `write` to fd 1; `argc=1` shows the on-stack `argc/argv` layout matches the Linux convention |
| `direct write ok` | the direct `write(1, ...)` path works too, not just whatever `printf` happened to hit |
| `task 4 exits (self kill)` | `exit_group` reached the kernel's `arkrtos_task_kill_internal()` (`kernelsrc/src/arkrtos_task.c:4008`) — the program exited itself, it was not killed |
| `entry 0x00000001200008E0` / `exit code 3` | the former is bit-for-bit the ELF header's `e_entry`; the latter is the `return 3` in the source |

`543511 B` is the sum of the `p_filesz` bytes actually written into the window, not
the 623 728 B file size (which includes debug sections); the two are different
measures on purpose.

**Three changes that made this possible** (each with its own evidence):

| # | Symptom before | Root cause | Fix | Evidence |
| --- | --- | --- | --- | --- |
| 1 | the task trapped in an `FPD` loop as soon as it dropped privilege, before eentry could even run | user-mode FPU was off on LA64 (`EUEN.FPE` is **bit 0**, not bit 1), and the kernel is compiled `-mabi=lp64d`, so any C function may contain FP instructions | set `EUEN.FPE` in `_start` of `example/qemu_loongarch64/start.S` (must be before any C code; the weak `board_init` hook in port.c is overridden by this board's `arkrtos_board.c` and is dead code) | QEMU `-d int`: `exception: 15 (Floating Point Disabled)`, `enter: pc 0x24cd98 ERA 0`, then `0x24cb44` trapping repeatedly; both disassemble to `fst.d $f0,$r23,256`. With bit 0 the boot completes |
| 2 | with the FPU on, task switches leaked float state | the trap frame had no FPR slots (only 32 GPRs) | frame 256 -> **528**: `LA_FP_SAVE/RESTORE` with 32 `fst.d/fld.d $fN, base, 256+8*N` each, wired at eentry / SMP split / in-place switch / resume; the off build defines them as empty macros, zero instructions | disassembly counts: 64 `fst.d` (eentry + in-place switch, 32 each), 96 `fld.d` (+32 in resume); the `[A]/[B]` stopwatch stays green for 15 s |
| 3 | the program died on a null pointer before reaching `PT_TLS` | auxv carried only `AT_PAGESZ/AT_ENTRY/AT_PHDR/...`; glibc dereferences `AT_RANDOM` immediately | add `AT_RANDOM` (16 B weak-random block) plus `AT_SECURE/UID/EUID/GID/EGID/CLKTCK/HWCAP/EXECFN`, `ARKRTOS_ELF_AUX_MAX` 20 | before: `badv=0x1`; after: gone, the program reaches its own `main` |

The switch is the existing capability-layer `ARKRTOS_USE_FPU` (help text rewritten in
`config/kconfig/board/Kconfig.qemu_loongarch64`, `qemu_loongarch64_defconfig` set to
`=y`, and the board header **regenerated by `genboard.py`** rather than hand-edited —
CI has a `board-config-generated` item watching it).

**One wrong reading that deserves its own paragraph**: the `[ELF]` line used to print
`unsigned long` with `0x%08X`, and `libc_shim.c`'s `vsnprintf` dropped the `l` length
modifier and always did `__builtin_va_arg(ap, unsigned int)` — so the real
`0x12000008E0` came out as `0x200008E0`, which **looks like the loader put the image
at `0x20000000`**. Both were fixed (the shell side now uses `%016lX` and passes
`unsigned long`; `vsnprintf` honours the length modifier). The same fixtures then
print `0x0000000120000000`, and the real hello prints `0x00000001200008E0`.
This is the standing example of "the reading itself can be wrong": **prove the
instrument before trusting the instrument**.

**What this does not cover** (do not read it as more):

1. Only the **static** path. `PT_INTERP` + glibc `ld.so` is untouched (§7).
2. No TCB (`tcbhead_t` / `dtv` / self pointer), no `R_LARCH_TLS_TPREL64` relocations,
   no `set_tid_address`. The static hello touches none of them, so it running does
   **not** prove those work.
3. `exit code 3` is the program's own `return 3`, not a broken exit path.
4. FCSR (rounding mode and exception-enable bits) **is saved per task now** (§5.5:
   QEMU PASS plus a control run with the save/restore lines removed that prints
   FAIL). **LSX (`$vr0..$vr31`) is saved per task since 2026-11-21** (§5.7, switch
   `ARKRTOS_USE_LSX`, bare default 0, board default 1 on `qemu_loongarch64` since T105, frame 528 -> 1040); **LASX (`$xr0..$xr31`) is saved per task since T107** (§5.38, switch `ARKRTOS_USE_LASX`, bare default 0, board default 1 on `qemu_loongarch64`, frame 1040 -> 2080).
5. The upload path measures 2 151-2 240 B/s, so 623 760 B takes 278-339 s. It goes over
   the serial console instead of "embedded into the image" because the 2 MB flash
   window / 512 KB kernel pool geometry cannot hold this binary (see the header of
   `tools/realbin_probe.py`).

---

### 5.4 `__thread` variables in a real glibc static binary (2026-11-20)

The criterion is the one from §5.1: a **real** glibc static program that touches
a `__thread` variable must read its own copy. Sample:
`D:/tmp/realbin/tls_real.c` -> `tls_real.elf` (623 800 B, `ta=5 / tb=7 /
tc[0]='x'`, `return 3` only when all three match). Two `readelf -l` lines:

```
LOAD  0x07f575 0x0000000120083575  filesz 0x6fdb  memsz 0x85c3  RW  align 0x4000
TLS   0x07f610 0x0000000120083610  filesz 0x0028  memsz 0x0078  R   align 8
```

Readings (`WIN_VA=0x120000000`, QEMU, **not silicon**):

| Profile | Reading |
| --- | --- |
| `ARKRTOS_USE_ELF_TLS=0` (default) | `tls-real a=5 b=7 c=x` + `[ELF] ... entry 0x00000001200009A0 ... exit code 3` |
| switch on, **before the fix** | **silent**: not one byte after `exec`, even the `[A]/[B]` heartbeats stop |
| switch on, **after the fix** | `tls-real a=5 b=7 c=x` + `exit code 3`, byte-identical to the default profile |

**Read the default-profile row honestly**: that profile does not compile the
`PT_TLS` code at all and the initial frame has `$tp=0`; glibc's own
`__libc_setup_tls()` sets TP from `AT_PHDR/AT_PHNUM`. So it proves that glibc can
start when nobody touches TLS — **not** that our TCB path works.

**The hang before the fix**: `-d int -D` produced a 252 MB exception stream. The
program had already executed several `Syscall`s (`SYS_NUM 214` = brk), then looped
on `exception: 7 (Page Privilege error)` at `ERA 0x12001e7cc` with
`enter: pc 0x0000000000000000` — a PLV3 fetch into the PLV0 page at `0x0`, i.e.
an unbounded PPI loop. `0x12001e7cc` sits in `__init_misc`, right after
`bl -> 0x120000610` (an IFUNC entry such as `strrchr`): the call went through a
null pointer.

**The cause is the zeroing, not TP.** `.tbss` is `NOBITS` and its run-time address
overlaps `.init_array`:

```
[ 9] .tdata       PROGBITS    0x0000000120083610  off 0x7f610
[10] .tbss        NOBITS      0x0000000120083638  off 0x7f638
[11] .init_array  INIT_ARRAY  0x0000000120083638  off 0x7f638
```

The old code zeroed `0x120083638..0x120083688` (`p_memsz - p_filesz`), which is
exactly `.init_array`; `__libc_csu_init` then called a null entry. The earlier
"byte-identity" argument failed here: it only compared the 0x28 `.tdata` bytes
(which are indeed identical) and never noticed that the 0x50 bytes being zeroed
sit on a different section.

**Two control runs separated "TP" from "zeroing"** (same binary, one switch at a
time):

1. `if(tp != 0u)` forced false (no TP write, nothing else changed) -> still hung
   silently, so **TP was not the cause**.
2. The built-in `tls_main` fixture disabled as well (without TP it faults and
   blocks the shell) -> the real binary still hung, so the fixture was irrelevant.

**The fix** (`kernelsrc/src/arkrtos_elf.c`):

| Rule | Criterion |
| --- | --- |
| Collect every `PT_LOAD`'s `p_filesz` range first (`elf_load_file_spans()`) | unreadable segment table or more than 8 ranges -> write **nothing** (better no TLS than a damaged image) |
| Copy `.tdata` and zero `.tbss` segment by segment, skipping image-backed bytes (`elf_write_tls_piece()`) | real glibc binary: block fully covered -> 0 bytes written; fixture: `.tbss` beyond the last LOAD -> only that part is zeroed |
| Preset `TP` only when bytes were really written (`tls_placed`) | glibc binary gets `tp=0` (its C runtime builds the TCB); the fixture still gets TP and still exits 3 |
| Gate H3 gained three pins plus one mutation self-check | renaming `elf_write_tls_piece(` turns the gate red (it did, once) |

**Reading after the fix** (switch on, `WIN_VA=0x120000000`):

```
$ exec /mnt/ram/tlsreal
tls-real a=5 b=7 c=x
TASK:4009 task 4 exits (self kill)
[ELF] /mnt/ram/tlsreal: 543527 B, 2 segment(s), entry 0x00000001200009A0,
      sp 0x00000001201FC000, argc 1, task 4, space 0
[ELF] /mnt/ram/tlsreal: finished after 0 ms (space 0, exit code 3)
```

The built-in fixture still passes in the same profile: `[tls] finished after
0 ms, exit code 3`.

**What this still does not do (write it down)**:

1. What runs is the **static** `__thread` path, and TP is built by glibc.
   `ARKRTOS_USE_ELF_TLS` implements the variant-I convention for programs
   without libc initialisation (`TP = TLS block start`), **not** glibc's
   `tcbhead_t`/`dtv` layout.
2. `R_LARCH_TLS_TPREL64` is still absent from the kernel's static loader (the
   static local-exec path does not need it); the repo's own `ld-ark.so` does it
   now (2026-11-21, §5.6). `set_tid_address` (number
   96) **is implemented**: it only reports the caller's tid and writes nothing to
   user memory (this kernel has only the WAIT/WAKE futex tier; robust-list registration
   can be set and read back since T107, but without the futex tier exit-time cleanup
   does not run, so the registered pointer has no consumer).
3. When the `PT_TLS` block is fully image-backed we do **not** build a TLS block
   for the program; that is its own C runtime's job.

---

### 5.5 FCSR as thread context (2026-11-20)

Criterion: two tasks each pin one rounding mode and run 50 rounds of "set RM ->
compute `2^24+1` -> sleep 1 ms (guaranteed preemption) -> read RM back and compute
again". `2^24+1` is not representable in single precision: RZ rounds it to
16777216, RP to 16777218. So "the read-back RM is mine" and "the computed value is
mine" are two independent pieces of evidence.

Reading (`qemu_loongarch64`, default profile `ARKRTOS_USE_FPU=1`, **QEMU, not
silicon**):

```
[fcsr] A rm=1 bad=0 rounds=50 | B rm=2 bad=0 rounds=50 -> PASS (FCSR per task across switches)
```

Single-switch control: delete the two lines that save/restore FCSR inside
`LA_FP_SAVE/LA_FP_RESTORE`, change nothing else, and the same path becomes

```
[fcsr] A rm=1 bad=98 rounds=50 | B rm=2 bad=0 rounds=50 -> FAIL (FCSR leaked between tasks)
```

=> the PASS is not "nothing was ever switched" (otherwise the control could not
fail).

**Why the literals instead of mnemonics**: the binutils 2.31 `as` in this toolchain
does not accept `movfcsr2gr`/`movgr2fcsr` (`Fatal error: no match insn`; tried
`$fcsr0`/`$fcsr`/`$FCSR0`/`$0`/`0`/swapped operands; both mnemonics are present in
`strings as.exe`, so the register class is simply not wired). The `.S` therefore
carries **literal encodings**, and they were not guessed:

1. Build `fe.elf` with the real glibc toolchain (`fesetround`/`fegetround`, static,
   623 744 B); it really contains both instructions;
2. Disassemble it with **the same** `loongarch64-newlib-elf-objdump -d` and read the
   encodings production code uses: `0114c804 movfcsr2gr $r4,$r0`,
   `0114c080 movgr2fcsr $r0,$r4`, `0114c80c movfcsr2gr $r12,$r0`,
   `0114c180 movgr2fcsr $r0,$r12`;
3. Feed `.word 0x0114c804 / 0x0114c080 / 0x0114c80c / 0x0114c180` back to `as.exe`,
   reassemble and dump: every one decodes to the original mnemonic and registers
   (round trip consistent).

Shapes: `movfcsr2gr rd,fcsr = 0x0114C800 | (fcsr<<5) | rd`,
`movgr2fcsr fcsr,rj = 0x0114C000 | (rj<<5) | fcsr`.

**Where it lives** (`kernelsrc/port/loongarch/la64/arkrtos_context.S`):

| Site | Action |
| --- | --- |
| `LA_FP_SAVE` | `.word 0x0114C80C` (`movfcsr2gr $t0,$fcsr0`) + `st.d $t0, base, 512` |
| `LA_FP_RESTORE` | `ld.d $t0, base, 512` + `.word 0x0114C180` (`movgr2fcsr $fcsr0,$t0`), done last so exception enables never precede the FPR reload |
| `arkrtos_port_fcsr_get/set` | `$a0`-based primitives for the C side (used by the self-test); placed in `.text.arkrtos_port_fcsr` |

**Frame size does not change**: the slot at offset 512 has existed since the 528-byte
frame was defined (the old comment said "reserved, not saved yet"), so this step
touches **no stack budget**. New tasks get a fully zeroed frame from
`arkrtos_port_stack_init()`, so their FCSR slot starts at 0 (RN, no exception
enables); `$t0` is borrowed only after its live value is stored into slot 88 at every
save/restore site. The three save sites (eentry / inline switch / secondary-core
entry) and the one restore-only site (`arkrtos_port_resume_task`, which never saves)
were each verified in the disassembly.

**LSX landed on 2026-11-21** (§5.7): `$vr0..$vr31` are saved per task, switch
`ARKRTOS_USE_LSX`, bare default 0, board default 1 on `qemu_loongarch64` since T105, frame 528 -> 1040. **LASX (`$xr0..$xr31`) is saved per task since T107** (§5.38): switch `ARKRTOS_USE_LASX`, bare default 0, board default 1 on `qemu_loongarch64`, frame 1040 -> 2080, `EUEN.ASXE` set; with LASX off, ASXE stays 0 and a real LASX instruction raises `Ecode=13 INE` — an explicit fault, not a silent wrong answer.

---


### 5.6 Dynamic TLS: the loader builds a thread block and applies `R_LARCH_TLS_TPREL64` (2026-11-21)

Criterion: a main program on the `PT_INTERP` path uses `__thread`; both its own
thread variable and the **library's** thread variable read back correctly, and
the library's offset must come from the library's own relocation slot, not from
the main program's offset.

| Item | Reading / rule |
| --- | --- |
| Switch | `ARKRTOS_USE_DYNLOAD` (default 0). The fixture's `PT_TLS` is carried over **verbatim** from the statically linked image by `tools/elf/dynfixture.py` — no hand-written template |
| What ld.so does | Scan every object's `PT_TLS` (`p_type=7`); assign block offsets in load order (main program first), 16 B aligned; `mmap` one RW anonymous block and zero it; the main program's template is copied from **mapped memory**, a library's from its file via `read_file` (in this output layout `file offset == vaddr - base`); before jumping back, `move $tp, <block base>` |
| Relocation | `R_LARCH_TLS_TPREL64 = 11`, value `S + A - TP`, i.e. a **signed offset relative to `$tp`**. The slot does **not** hold an absolute address; user code dereferences `tp + off` itself |
| Symbols | `STT_TLS = 6`. In `.dynsym` `st_value` is the **offset inside the block** (measured: `m_tls=8`, `lib_tls=0`), so `lookup()` must skip `STT_TLS` — otherwise it returns `base + offset`, an address that is not the variable, and points silently at the wrong place |
| QEMU readout | `[ldso] tls base=0x0000000002116000 size=32 objs=2 offs=0,16,`; `reloc libanswer.so: RELATIVE=1 64=1 JUMP_SLOT=0 TPREL64=1`; `reloc dynmain: ... TPREL64=1`; all 14 `check` lines `ok`; `[dyn] PASS: RELATIVE + R_LARCH_64 + JUMP_SLOT + TLS all applied`; `exit code 105`, once for `dynmain` (ET_DYN) and once for `dynmain_exec` (ET_EXEC at `0x02000000`) |
| Single-switch control | Make the type 11 branch in `apply_rela()` a bare `return 0` (slot stays 0): the same path immediately prints `TPREL64=0`, then `TPREL64 m_tls offset -> 0 FAIL (want 8)`, `TPREL64 offset nonzero -> 0 FAIL (want 1)` and `TLS lib value -> 4369 FAIL (want 4242)` (4369 = 0x1111, the neighbouring `__thread` pad), `exit code 1` |
| Gate | `tools/dynlink_gate.py`: new `fixture-tls` (PT_TLS sizes, count of type 11 in `.rela`, `.dynsym` `STT_TLS` values must be `m_tls=8` / `lib_tls=0`) plus message pins (`[ldso] tls base=` ×3, `TPREL64=1` lib 3 / main 2, `m_tls offset -> 8` ×2, `TLS lib value -> 4242` ×2, `after write -> 4243` ×2); self-check bad samples grew from 4 to 7 |

**Three anti-false-green design points** (drop one and this PASS is not credible):

1. `m_tls`'s block offset is **deliberately non-zero**: declared next to
   `m_tls_pad`, with the declaration order chosen against this repo's gcc
   `.tdata` layout, measured `st_value=8`. Otherwise "relocation not done, slot
   still 0, happens to read offset 0" would read a value that looks right.
2. The library case **must go through the library's own `got_libtls`**:
   `lib_tls_addr()` returns `$tp + slot`, and the main program compares it with
   `lib_tls_off()` (the library reporting its own slot); equality is what proves
   the symbol lookup is cross-object and found the library's `tls_off`, not a
   made-up number.
3. One isolation check on top: after writing the library's TLS, the main
   program's `m_tls` must still be 77.

**Boundaries (write them down; do not read them as anything else)**:

1. Only the **static block + `TPREL64`** form (initial-exec) is done.
   `DTPMOD`/`DTPREL` (bound after dlopen) are not.
2. **`local-exec` code inside a library cannot be used directly**: at static link
   time its `$tp + 0` is baked into the machine code assuming "block start = 0",
   and a loader does not patch instruction immediates. It holds only for the main
   program, which sits at offset 0; a library must go through its `TPREL64` slot
   (that is how this repo's fixture is written). This is a capability boundary,
   not a shortcut.
3. This is not glibc's TCB: `tcbhead_t`/`dtv`/the self pointer are still absent,
   so the real `ld.so` does not start (§7).

---

### 5.7 LSX vector register context (2026-11-21; board default on for `qemu_loongarch64` since T105)

Criterion: two tasks each hold a 32 x 16 B pattern; every round loads all 32 `$vr`
with `vld`, gets switched away, stores them back with `vst` and compares word by word
against its own pattern. After 50 rounds both sides report `bad == 0`.

| Item | Reading / rule |
| --- | --- |
| Switch | `ARKRTOS_USE_LSX` (bare default 0, requires `ARKRTOS_USE_FPU=1`; otherwise a compile-time `#error`; since T105 the `qemu_loongarch64` board default is 1 via a guard-form generated header, and `-DARKRTOS_USE_LSX=0` forces it back to 0) |
| Frame layout | GPR/ERA/PRMD `0..255`; FPR `256..511` + FCSR@512; vector area **`528 + 16*i` -> `$vr{i}`**, frame length **1040** |
| `EUEN` | bit0 FPE (already set) + **bit1 SXE = 1**; bit2 ASXE stays 0 in the LSX profile and is set in the LASX profile since T107 (see §5.38) |
| QEMU reading | two `[lsx] pre bad=0 ...` lines (control: load and store immediately, no switch) + `[lsx] A bad=0 rounds=50 \| B bad=0 rounds=50 -> PASS (vr0..vr31 per task across switches)` |
| Negative control | flipping both `#if (ARKRTOS_USE_LSX == 1)` to `#if 0` gives `bad=50` / `bad=49` FAIL while `pre` stays `bad=0` (the failure is exactly the switch path); reverted afterwards |
| Bare default profile | with fixed `SOURCE_DATE_EPOCH` and `--strip-debug` the sha256 equals the pre-switch image (`3e6858e8...`), i.e. **byte-identical** (reading before T105; since T105 the change is the `qemu_loongarch64` board default, the bare default stays 0) |
| Distribution binary (T105) | the unpacked Debian official `busybox-static_1.38.0-3+b2_loong64` (signed, 2,111,248 B) on the board-default-LSX image: `echo ark-lsx-ok` prints `ark-lsx-ok`, the no-arg usage prints `BusyBox v1.38.0 (Debian 1:1.38.0-3+b2) multi-call binary.`, `cat /mnt/ram/hello.txt` prints `ark la64 vfs ok`; all three end with `finished after 0 ms (space 1, exit code 0)`, zero `app fault` lines; `lxstat handled=20 enosys=1 efault=0 other=2 mprotect=1`; the LSX-off control on the same busybox still faults with `app fault ecode=16 era=0x120005958` |
| Gate | `tools/lsx_gate.py`, seven items (`switch-default` / `board-enable` / `frame-size` / `euen` / `parser-selfcheck` / `default-build` / `off-build`; since T107 eight items, adding `lasx-off-build` and checking `[lsx]`/`[lasx]` both ways, see §5.38); since T105 the default build must emit two `[lsx]` pre lines, the cross-switch PASS line and the `[fcsr]` PASS line, while `-DARKRTOS_USE_LSX=0` must emit zero `[lsx]` lines with `[fcsr]` PASS still present |

**Boundaries**: LASX is saved per task since T107 (§5.38: switch `ARKRTOS_USE_LASX`, bare default 0, board default 1 on `qemu_loongarch64`, frame 1040 -> 2080, `EUEN.ASXE` set, slot area 32-byte aligned; with LASX off, ASXE stays 0 and a real `xv` instruction raises `Ecode=13 INE`); every task stack grows by 512 bytes, judged by the caller's headroom (plus 1024 bytes with LASX on, stack must be >= 2080 bytes); since T105 the `qemu_loongarch64` board enables LSX by default (Kconfig `ARKRTOS_USE_LSX` + defconfig=y + genboard guard header) and `-DARKRTOS_USE_LSX=0` forces it off; the user-mode filesystem has been writable since T106 (write applets have busybox readings, see T106 section 4); T107 correction: the `lxstat enosys=1` read in T105/T106 was not busybox's own probe but syscall 99 `set_robust_list` falling into the default branch with the futex tier off and the old failure ring rewriting it as `0xFFFFFFFF`; after T107 moved `set/get_robust_list` out of the FUTEX guard and recorded the real number, the same busybox reran `lxstat handled=15 enosys=0 efault=0 other=1 mprotect=1` (§5.38); the readings come from QEMU, not silicon. Details in
[QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.31 / §5.38 (Chinese page).

---

## 6. Four tiers and what each costs

Nearest first. "Passed" means the probe reports 0 blockers **and** QEMU produces
a readout — not "it compiles".

| Tier | Target | Gates already passed | Still missing | Size of work |
| --- | --- | --- | --- | --- |
| 0 | **Probe + ledger** (this round) | — | — | **delivered**, 7 gates green |
| 1 | static musl hello | static already has only address + TLS | load at the requested VA, TLS/TCB, plus musl's startup numbers (`set_tid_address`, `rt_sigaction`, `ioctl`, …) | medium: VA model is harder than the syscall table |
| 2 | dynamic musl (`ld-musl-loongarch64.so.1` + `libc.so`) | as above | musl has no IFUNC (the biggest chunk drops), but needs real `PT_INTERP` resolution, `NEEDED` recursion, `RELATIVE`/`JUMP_SLOT`/TLS relocations | medium-large: `ld.so` must serve a real libc |
| 3 | glibc dynamic (the question as asked) | — | all six gates + IFUNC + symbol versions + `rseq`/`futex` + a much wider syscall surface | project-level |
| — | static glibc (between 1 and 3) | static two + `INIT_ARRAY` | glibc's startup needs a pile of numbers before `__libc_start_main` | large |

**How to read it**: the smallest honest step toward "run a distribution binary"
is tier 1 — it turns address and TLS from "not done" into "done with a readout",
and both are prerequisites for every later tier.

---

## 7. Why not "write our own `ld.so` and point it at glibc"

The tempting shortcut is: we already load `PT_INTERP`, so ship a loader that
serves glibc. It fails on contract, not on effort:

1. glibc's `ld.so` and `libc.so.6` are **a pair**: libc references `_dl_*`
   (`_dl_find_object`, `_dl_catch_exception`, …) exported by that exact loader.
2. glibc's startup needs TLS (`__libc_setup_tls` assumes a usable TP),
   `INIT_ARRAY`, IFUNC via `IRELATIVE`, `rseq` registration and `futex`
   **before** `__libc_start_main`. Missing one is not a degradation — it does
   not start at all.
3. Symbol versions require `VERSYM`/`VERNEED` matching; name-only binding picks
   the old implementation, which fails silently and computes the wrong answer —
   exactly the "authoritative-looking wrong answer" this project forbids.

`ld-ark.so` serves **this repo's own libraries** (four relocation kinds, no
symbol versions). It proves the kernel-side Linux convention and the relocation
path work; it does **not** prove glibc compatibility. The two must not be read
as the same thing.

**Update 2026-12-06: this is still "not done", but the conclusion changed from
"cannot be done" to "does not need to be done".** The three points above are about
*writing our own `ld.so` to serve glibc*; what happens now is the other route: the
kernel loads **glibc's own `ld.so`** by the Linux convention and jumps to its entry,
so relocations, symbol versions, `rseq` and TLS are all done by glibc, and the kernel
only provides the calls it asks for (`mmap`, `mprotect`, `brk`, `fstat`, ...). A real
glibc 2.28 dynamic `hello` now runs to completion under QEMU LA64 (four criteria plus
the reverse check; see [Real Linux dynamic linking](真实Linux动态链接-范围与分期.md) §3 P3).
The price is that the kernel-side ABI must be honoured as Linux defines it: `MAP_FIXED`,
file mapping and `mprotect` accounting cannot be faked - faking one brings back a
single errno sentence.

---

## 8. Per-number histogram (`ARKRTOS_USE_LINUX_ABI_SYSSTAT`)

The totals in the syscall-ABI page (handled / enosys / efault) cannot answer
"which numbers did this binary actually issue". With the switch on the kernel
keeps a **16-slot sparse table** (first-seen order, overflow counted and never
silently dropped) and the shell gains `lxstat`.

```bash
make clean
make -f example/qemu_loongarch64/Makefile -j8 \
     EXTRA_CFLAGS="-DARKRTOS_USE_DYNLOAD=1 -DARKRTOS_LINUX_ABI_SYSSTAT=1"
```

QEMU readout (`elf_demo.c` prints it after the demo battery, because this board has
no interactive input — an unprinted table is an unverified function). Note the ABI
state is **reset on every exec** (`arkrtos_elf.c` calls `arkrtos_linux_abi_reset()`
before the new task joins the ready set), so the histogram always belongs to the
**most recently exec'd program** — here the signal demo that ran last before the
print:

```
[lxstat] slots=7 overflow=0
[lxstat] nr 172 x1      (getpid)
[lxstat] nr 64 x168     (write)
[lxstat] nr 134 x8      (rt_sigaction)
[lxstat] nr 129 x7      (kill)
[lxstat] nr 139 x3      (rt_sigreturn)
[lxstat] nr 135 x3      (rt_sigprocmask)
[lxstat] nr 131 x1      (tgkill)
```

The Linux demo's own per-number readout lands on the serial as `[linux] ...` lines:
`[linux] sigaltstack(NULL,NULL) -> 0 ok` (132 implemented since T3), `[linux] unknown
nr 103 -> -38 ok` (unimplemented number returns `-ENOSYS`), `PASS: every syscall
answered as specified` and `exit code 7` all stay in the same boot, and the
`[ELF]`/`[FS]` readouts are untouched.

**Boundary, stated plainly**: these numbers come from the **synthetic** traffic of
the demo programs (here the signal demo's kill/rt_sigprocmask/rt_sigaction/rt_sigreturn;
the Linux demo's own numbers are the `[linux]` lines above), not from a real
distribution binary. The real profile needs gate 1 solved first. The `lxstat` shell
command itself has compile-and-register evidence only (no interactive stdin under
QEMU); the serial evidence is the demo printout above. `linux_hello.c` now carries
`sigaltstack(NULL,NULL) -> 0` (132 implemented since T3) and an unimplemented-number
negative case `<nr 103> -> -ENOSYS` (earlier `getrandom`(278) became a real syscall in
B4 and answers `-EFAULT` for a null buffer, so a private number 103 is used instead).
This version has 15 checks, and the "unknown number gets counted" property is covered
by the nr 103 case.

### 8.1 Failure look-back ring (same switch, 2026-12-06)

The histogram answers "what was called"; the ring answers "why it failed". When a real
binary stalls, glibc prints one errno sentence (e.g. `libc.so.6: failed to map segment
from shared object`), and without the return value and arguments there is nothing to go
on. The ring keeps the last 8 calls whose number was implemented but whose handler
returned a negative value - `nr`, `ret`, `a0..a2` - and `lxstat` reads them out:

```
ark> lxstat
lxstat: handled=9 enosys=0 other=4 mprotect=1
...
fail: last 4 of 4 negative returns (oldest first)
  nr  48 faccessat  ret -2  arg ffffff9c 2011c590 00000004
  nr  56 openat     ret -2  arg ffffff9c 203fabb0 00080000
  nr  79 newfstatat ret -2  arg ffffff9c 203fabb0 203fac50
  nr 222 mmap       ret -38 arg 202ba000 00008000 00000003
```

Those four lines are raw evidence from running a real glibc 2.28 `ld.so.1` under QEMU on
2026-12-06 (the run before file mapping plus `MAP_FIXED` was fixed): the first three `-2` are `ENOENT` (normal probing of `/etc/ld.so.cache` and the
library search path); the last one, `nr 222 ret -38`, was the blocker - file mapping plus
`MAP_FIXED` was not implemented yet. Fix and readings: [Linux ABI](Linux可执行文件兼容-系统调用ABI.en.md)
section 8.5b. **Without this line, all that is left is `exit code 127` and one errno sentence.**

Three rules:

- **Negative returns only**: successful calls do not enter the ring (the 8 slots would
  otherwise be flushed by `write`/`brk`). Unknown numbers take the other path - they show
  up in the histogram's `enosys`/`overflow` and are also recorded once under the real
  normalised number (before T107 the ring wrote a fixed `0xFFFFFFFF` placeholder, which
  collapsed every unknown number into one value and caused the `lxstat enosys=1`
  misreading), so "we do not know this number" can be matched to a `ret` as well.
- **Ring with overwrite, never silently dropped**: `fail_slots()` is how many are present
  (<= 8), `fail_count()` is the monotonic total; if they differ the ring has wrapped and
  `lxstat` prints `last N of M`.
- **Oldest first**: `fail(0)` is the oldest still present. The host test exercises a full
  wrap: 12 failures => `slots=8`, `count=12`, oldest `fd=102`, newest `fd=109` - asserted,
  not eyeballed.

---

## 9. The gate

```bash
py -3 tools/realbin_gate.py        # 7 checks, prints REALBIN-GATE OK
```

| Check | What it pins |
| --- | --- |
| `fixture-near` | in-window static fixture: 0 blockers (exit 0) |
| `fixture-far` | far base `0x120000000`: **exactly one** `address` blocker (exit 1) |
| `fixture-dyn` | dynamic fixture: 0 blockers (`interp=/mnt/ram/ld-ark.so` is not misjudged) |
| `probe-negatives` | four bad inputs (not ELF / ELF32 / `e_phentsize=40` / `e_phoff` out of range) all rejected with reasons |
| `table-alignment` | 12 DT tags and 3 relocation types aligned **both ways** with `ldso.c` |
| `reloc-name-audit` | 5 relocation names and counts match `readelf -rW` (SKIP with reason when absent) |
| `sysroot-semantics` | a missing and an empty sysroot are both stated aloud |

`probe-negatives` is not ceremony: it caught a real defect in the probe itself
(bad ELF → `AttributeError` on `e.e_type`). The negative cases test the
instrument.

Two implementation notes worth keeping:

- **Relocation de-duplication**: glibc's `DT_RELASZ` spans `.rela.plt` as well
  (`32472 = 31776 + 696`), so `DT_JMPREL` points into the same bytes and two
  scans double-count (`JUMP_SLOT` 9→18, `IRELATIVE` 20→40). The probe de-dups
  by file offset and then matches `readelf` exactly — which also re-confirms
  `R_LARCH_IRELATIVE=12` and `R_LARCH_TLS_TPREL64=11`.
- **`DT_RELAENT` has no `case`**: `ldso.c` hard-codes a 24-byte entry, so the
  probe checks `DT_RELAENT != 24` on its own and the gate classifies it as
  "covered by a dedicated check", not "unwired".

### Default-off is zero change, measured

Two layers, both measured.

**(a) Kernel code: identical object code.** The four touched TUs were compiled
with the same default flags from `HEAD` and from the working tree; `size`
text/data/bss match item by item:

| file | HEAD | working tree |
| --- | --- | --- |
| `kernelsrc/src/arkrtos_linux_abi.c` | `4236 / 0 / 632` | `4236 / 0 / 632` |
| `kernelsrc/shell/arkrtos_shell.c` | `10341 / 0 / 9752` | same |
| `kernelsrc/shell/arkrtos_shell_misc.c` | `3706 / 0 / 0` | same |
| `example/qemu_loongarch64/elf_demo.c` | `22278 / 0 / 4096` | same |

This was not true at first: the three readout functions started as
"return 0 when off" stubs, which added 128 B of object code to the default
build. The fix moves the definitions inside
`#if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)`, with the header not declaring them when
off — **a stub is still size**.

**(b) Image: the extra 56 B is the demo program, not the kernel.** A clean
rebuild gives `.text / .data / .bss = 413808 / 448 / 786964` against a
`413752 / 448 / 786964` baseline. All 56 B come from the **`linux_hello` blob
compiled into the image**: the same source without the unknown-number
check compiles to 2736 B of text instead of 2792 B. Kernel side 0 B,
`.data/.bss` 0 B.

**(c) No new symbols in a default build**: `nm` counts zero for `lxstat` /
`nr_slot` / `nr_overflow`.

---

## 10. Boundaries and what is not done

1. ~~**Dynamically linked** stock binaries still do not run~~ - **they run since
   2026-12-06** (QEMU LA64, real glibc 2.28 `ld.so.1` + `libc.so.6`, four criteria
   plus a reverse check; [Real Linux dynamic linking](真实Linux动态链接-范围与分期.md) §3 P3).
   The static path has run since 2026-11-20, see §5.3. **Still not done**: real musl
   dynamic (no toolchain), real hardware, and the `dlopen`/`locale`/`pthread` surfaces
   of libc that have no fixture readings.
2. Storage, address width and FPU context are all passed now: 4 MiB volume (§5.1 in
   the Chinese page), 64-bit address width (2026-11-20), `EUEN.FPE` + a 528-byte
   frame (§5.3). **The real static hello has run inside the wide window.** Still
   missing: per-process VA spaces and runtime page tables, the native SVC parameter
   block (still `uint32[]`), the TCB and `R_LARCH_TLS_TPREL64` relocations.
   Since T105 the `qemu_loongarch64` board enables LSX by default and the Debian official `busybox-static` 1.38.0-3+b2 (loong64)
   has produced `echo`/no-arg/`cat` stdout with exit code 0 and `lxstat efault=0` (§5.7).
   Static TLS placement (§5.4), FCSR (§5.5) and LSX vector registers (§5.7) all have
   readings now; since T107 LASX (`$xr0..$xr31`) is saved too (frame 2080, `EUEN.ASXE`
   set, §5.38), and the same busybox reran `lxstat handled=15 enosys=0 efault=0 other=1 mprotect=1`.
   Since T106 the user-mode filesystem is writable: `ark_vfs_write_at` / `arkrtos_vfs_write_at` facades + a littlefs `write_at` callback, `open` write intents, `write`/`pwrite`/`SEEK_END`/`access(W_OK)`/`fallocate` are wired, and the same busybox ran `mkdir`/`echo >`/`cat`/append/`ls -l`/`cp`/`mv`/`rm`/`rmdir` all with exit code 0; still no real inodes (old fds follow the path snapshot after unlink/rename), `O_EXCL` is not atomic, no permission model (see [T106](Linux二进制100%兼容-T106-用户态文件系统写能力-选型与判据.md) section 4).
3. The `[lxstat]` numbers are **synthetic** (currently the signal demo's 7), not a real profile.
4. The probe does not parse `PT_NOTE` or `.gnu.attributes` (ABI flags), and the
   `RELRO=True` field is descriptive, not a blocker.
5. The sysroot search covers 7 conventional subdirectories to depth 3; a
   `RUNPATH=$ORIGIN/../lib` from a distribution image is not resolved.
6. ~~No compatibility testing against a real `ld.so`~~ - **there is since
   2026-12-06**: a real glibc 2.28 `ld.so.1` + `libc.so.6` + `hello` runs under QEMU
   LA64, with the reverse check that removing `libc.so.6` must fail explicitly (§7
   explains the difference between that and writing our own `ld.so` for glibc).

**Done (2026-11-20)**: the loader chain works in **64-bit addresses** and the window
VA is decoupled from physical frames (the `WIN_VA=` build knob). Wide-window QEMU
readings: `linux_hello` (Linux ABI) `[linux] PASS` + `brk(+4096) -> 4832890880` +
`exit code 7`, `[MOD]` / `[FS]` PASS, no fatal. Two real 32-bit truncations sat on
that path - the `~0x7u` mask in `elf_build_stack()` cut the address to `0x0201FFFF8`,
and `uint32 pc = frame[LA_FR_ERA]` in the port fetched the instruction from a
truncated ERA; both root causes and the disassembly evidence are in
[MMU进程模型与ELF装载](MMU进程模型与ELF装载.en.md) §11.

**The new smallest next step**: give the static path a TCB — glibc's `tcbhead_t`
layout (self pointer, `dtv`, static-TLS module offsets) together with
`set_tid_address`; the criterion is "a **real** glibc static program that uses
`__thread` can read its own thread variables". `R_LARCH_TLS_TPREL64` relocations and
dynamic linking come after that.

**Why the order changed (deliberately)**: this paragraph used to say "64-bit
addresses first, then TLS". This round did the static half of TLS first, because
the two are independent and TLS does not touch the address model (read one
segment, copy one template, write one register), so a single QEMU run closes the
loop; widening the address model touches checks, window split and port at once.
The state now is: static TLS is done with a readout (§5.1); the remaining
TCB/dynamic TLS work depends on addresses plus relocations and therefore lines
up after the 64-bit work.
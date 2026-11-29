# C++ support

**[简体中文](C++支持.md) | English**

> Condensed English edition. The Chinese page ([C++支持.md](C++支持.md)) is normative: if the two
> disagree, the Chinese page wins. Every number below is copied from it as of 2026-11-28.

## In one sentence

This kernel runs C++, and where the boundary sits is exactly known: virtual functions,
function-local statics, `new`/`delete`, global constructors and destructors, and
"pure-virtual call stops the machine" are all in. Exceptions, RTTI, `libstdc++` containers and
algorithms are out — not "not done yet", but deliberately not done on this target (no libstdc++,
no `.eh_frame` unwind tables, no RAM budget for them).

Master switch `ARKRTOS_USE_CPP` (default **0**). When off, `arkrtos_cpp.c` compiles to an empty
translation unit, `nm` shows zero defined global symbols, and the image is byte-identical.

## 1. Three separate boundaries

"C++ does not work" was historically three unrelated problems. Their fixes are completely
different; mixing them produces wrong conclusions such as "just write an init function".

| Category | What it is | Owner | Switch |
|---|---|---|---|
| 1. Headers | Every public header needs an `extern "C"` wrapper; without it the same function is C++-linkage in a C++ TU and C-linkage in a C TU, and the link fails with `conflicting declaration with 'C' linkage` | Each public header (`kernelsrc/include/*.h`, 89 of them) | **No switch**; `__cplusplus` does not exist in a C compiler, so the wrapper is byte-neutral for C builds |
| 2. Runtime symbols | The compiler emits calls to the C++ runtime (`__cxa_*`, `operator new`); there is no libstdc++ on target to link against | `kernelsrc/src/arkrtos_cpp.c` (this module) | `ARKRTOS_USE_CPP` |
| 3. Global constructors | Who walks `.init_array` | **Not this module**: linker script + startup code (see §5) | Per port |

Real trap found on 2026-11-28: `arkrtos_event_set_from_isr` was declared both in
`arkrtos_event.h` and in the umbrella `arkrtos.h`; wrapping only one of them made the C++ side
fail with `conflicting declaration`. That is why the all-headers C++ syntax probe exists — it
compiles all 89 headers in one TU, so a miss fails immediately instead of the day someone first
does `#include <arkrtos.h>`.

## 2. How to use it

```bash
# 1) flip the switch (Kconfig is the recommended path)
#    config/arkrtos_defconfig:
#      ARKRTOS_USE_CPP=y
#      ARKRTOS_CPP_HEAP_BYTES=8192     # 0 = no C++ heap at all (new stops the machine)
#      ARKRTOS_CPP_ATEXIT_MAX=16       # 0 = no atexit table
py -3 tools/kconfig/genconfig.py --kconfig Kconfig \
    --defconfig config/arkrtos_defconfig \
    --out kernelsrc/include/arkrtos_autoconf.h

# 2) QEMU demo project
make -f example/qemu_loongarch64/Makefile USE_CPP=1 CPP_HEAP=4096 CPP_ATEXITMAX=8
```

| Switch | Default | Meaning |
|---|---|---|
| `ARKRTOS_USE_CPP` | 0 | Master switch. Off = empty TU, zero symbols |
| `ARKRTOS_CPP_HEAP_BYTES` | 0 | Static arena size (0..1048576, rounded to 8 bytes). **0 means "no C++ heap"**: neither `operator new` nor `arkrtos_cpp_malloc` exists, so `new` is a compile/link-time absence, not a runtime null return |
| `ARKRTOS_CPP_ATEXIT_MAX` | 16 | Number of destructor slots (0..256). 0 = no table; `__cxa_atexit` returns `ERR_OFF` and global objects with destructors are **not** registered |

Both `CPP_HEAP` and `CPP_ATEXIT_MAX` mean "absent", not "present but tiny", in the default build.

## 3. Runtime symbol table

| Symbol | What it does | Failure semantics |
|---|---|---|
| `__cxa_pure_virtual` | A pure virtual function was called | Log `ARKRTOS_FAULT_CPPFAIL`(14), print one line, **stop the machine with interrupts off**. It does not "return and continue" — that would keep running an already disproved state |
| `__cxa_atexit(fn, arg, dso)` | Register a destructor | Full → `ERR_FULL` (`ERR_OFF` when `ATEXIT_MAX=0`), **no overwrite, no drop**: dropping one destructor means one resource is never released |
| `__cxa_finalize(dso)` | Run the registrations of one dso | Runs only for `dso == 0` or `&__dso_handle` (this module has one dso) |
| `__dso_handle` | Static-object ownership marker | Points to itself, non-null |
| `__cxa_guard_acquire(guard)` | First-initialisation guard for function-local statics | 0→1 returns 1 (you construct), already 1 returns 0; null guard = `CPPFAIL` stop |
| `__cxa_guard_release` / `__cxa_guard_abort` | Construction done / failed | Write 1 / write 0 |
| `operator new` / `new[]` | Allocate from the static arena | Does not fit = `CPPFAIL` stop (under `-fno-exceptions`, returning null makes the caller dereference null). Need a checkable failure? Call `arkrtos_cpp_malloc()` |
| `operator delete` / `delete[]` / sized delete | Free | Bad block magic (double free / someone else's pointer) = `CPPFAIL` stop |

There is also an **application-facing** API in `kernelsrc/include/arkrtos_cpp.h`:
`arkrtos_cpp_malloc` / `arkrtos_cpp_free` / `arkrtos_cpp_heap_info` /
`arkrtos_cpp_heap_used` / `arkrtos_cpp_atexit` / `arkrtos_cpp_run_atexit` /
`arkrtos_cpp_atexit_pending`. They return checkable codes (`OK / ERR_PARAM / ERR_OFF /
ERR_NOMEM / ERR_FULL`) and **never stop the machine** — stop semantics belong only to the
compiler-generated call sites, where the caller has nowhere to check a return value.

## 4. Static arena heap

Why a static arena rather than the kernel pool: `operator new` must work in any task context and
under any initialisation order, while the kernel heap has preconditions. A static arena simply
exists.

* Layout: `{uint32 size; uint32 magic;}` 8-byte header + 8-byte-aligned payload; the first block
  sits at the start of the arena. `ARKRTOS_CPP_HEAP_BYTES=4096` ⇒ `total=4096`, first free block
  `maxfree=4088`.
* Algorithm: first fit; split only when the remainder fits `header + minimum payload (8)`; on
  `free`, coalesce adjacent free blocks in place.
* Lazy init: `g_cpp_heap_ready` plus a critical section that builds the first block on first use.
  It must not rely on a global constructor — "did the constructor run" is one of the problems this
  module exists to solve.
* Single-core, interrupt-masked mutex (not CAS). A large `CPP_HEAP_BYTES` lengthens the critical
  section; that is a trade-off written here rather than left for the reader to discover.

## 5. Global constructors: per-port contract (**not in this module**)

There is no `arkrtos_cpp_init()`. Walking constructors is the job of the linker script plus
startup code; making it a library function only adds one more call that can be forgotten — and the
symptom ("all globals are zero") never names itself in any log.

| Port | State | Note |
|---|---|---|
| LoongArch64 (`example/qemu_loongarch64/start.S`) | **Wired** | After `.bss` clear, before `main`, walks `__init_array_start..__init_array_end`; treats zero slots and the old `.ctors` `-1` terminator; cursor in `$s0/$s1` (callee-saved) |
| ARM (armcc / armclang) | **Wired** | C library init `__main` does the same via `.init_array` |
| RISC-V 32 (`example/qemu_riscv32`) | **Wired** | `example/qemu_riscv32/link.ld.in` lines 34-40 already define `__init_array_start/end` and `KEEP(*(.ctors))` / `KEEP(*(.init_array))`; `example/qemu_riscv32/start.S` lines 52-68 walk that range after the `.bss` clear (skipping the zero slots and the `-1` terminator). Confirmed by the RV32 `[cpp] ctor-runs=1` reading in U-52 |

The acceptance criterion is a reading, not a document claim: both QEMU targets print
`[cpp] ctor-runs=1 tag=0x55aa0001`; anything but 1 means the constructor did not run or ran twice.

## 6. ASM labels for `operator new`, and the armcc / IAR limit

The C++ compiler calls **mangled** names: `operator new(size_t)` = `_Znwm` under LP64,
`new[]` = `_Znam`, `delete(void*)` = `_ZdlPv`. Every build manifest in this repo is an explicit
file list, so adding a `.cpp` means adding a line to each of them; therefore this group is
implemented as **C functions renamed with `__asm__("_Znwm")`** — one `.c` file is enough.

The price is that naming depends on the compiler:

* **GCC / clang**: supports `__asm__` labels; the group exists (verified on LA64 / RV32 / host GCC).
* **armcc5 / armclang / IAR**: `__asm__` labels are not the same thing (armcc5 has none at all).
  So the group is wrapped in `#if defined(__GNUC__) || defined(__clang__)` and is **explicitly
  absent** there, rather than shipping a file that cannot compile. Use `arkrtos_cpp_malloc()` /
  `arkrtos_cpp_free()`, or implement `operator new` yourself forwarding to them (mind duplicate
  definitions against libstdc++).
* Mangled names are tied to pointer width: LP64 is `_Znwm` / `_ZdlPvm`, ILP32 is `_Znwj` /
  `_ZdlPvj` (`j` for an `unsigned int` `size_t`; the **sized** delete also ends in `j`, not `m`).
  Both are implemented and selected with `sizeof`; nothing assumes LP64. This is not guesswork:
  the first RV32 build in U-52 reported `undefined reference to 'operator delete(void*, unsigned int)'`,
  tracing back to this module and the host case both writing `_ZdlPvm` for ILP32 — they were wrong
  identically, so a 32-bit host stayed self-consistent and only a real ILP32 cross target exposed
  it. `cpp_gate.py`'s `symbols-rv32` criterion now pins "ILP32 names all present, no LP64 names".

## 7. What is not provided (trade-offs, not omissions)

| Item | Reason |
|---|---|
| Exceptions (`-fno-exceptions`) | Needs `.eh_frame`/`.gcc_except_table` unwinding plus a libgcc unwinder, and per-stack "can I catch this" metadata. Neither RAM nor code can pay for it, and "an exception crossing an RTOS task boundary" has no meaning (the stack is switched) |
| RTTI (`-fno-rtti`) | Needs `type_info` per polymorphic class and the `__cxa_*` type system |
| `std::nothrow` / non-throwing `new` | `nothrow` is a libstdc++ constant and overload; under `-fno-exceptions` a caller that wants "null on failure" should use `arkrtos_cpp_malloc()` |
| `libstdc++` containers / algorithms / iostream | There is no libstdc++, and vendoring it means first proving it does not depend on the two rows above — that is a separate project |
| Concurrent first construction of one function-local static on SMP | `__cxa_guard_*` is two-state plus interrupt masking, not atomic CAS. Single-core mutual exclusion holds; concurrent first construction on multiple cores is **outside the guarantee** (a spinning alternative was rejected: it can spin before the scheduler exists) |

## 8. Evidence

### QEMU LoongArch64 (`make -f example/qemu_loongarch64/Makefile USE_CPP=1`)

```
[cpp] ctor-runs=1 tag=0x55aa0001
[cpp] vcall area=42 kind=7
[cpp] guarded area=2 calls=2
[cpp] heap rc=1 total=4096 used=0 maxfree=4088
[cpp] new ok=1 area=42 used=24
[cpp] delete used=0 maxfree=4088
[cpp] newarr sum=46
[cpp] atexit pending=2
[cpp] atexit ran=2 pending=0 dtor-runs=1
[cpp] done
```

The ten lines are: 1 global constructor ran before `main`; 2 virtual call through a base pointer;
3 function-local static (this build deliberately keeps `-fno-threadsafe-statics` off so
`__cxa_guard_acquire/release` really run); 4 arena initial values; 5 `used=24` after `new`
(`Rect` is a 16-byte payload plus an 8-byte header); 6 coalesced back to one block after
`delete`; 7 `new[]`/`delete[]`; 8 two destructors registered at construction time (global object
plus function-local static); 9 both ran in reverse order, table empty, global destructor ran once;
10 reached the end without stopping.

### QEMU RISC-V 32 (`make -f example/qemu_riscv32/Makefile USE_CPP=1`)

The same `example/cpp_demo/cpp_demo.cpp` (shared by both architectures since U-52); the ten
readings are **byte-for-byte identical** to the LA64 block above:

```
[cpp] ctor-runs=1 tag=0x55aa0001
[cpp] vcall area=42 kind=7
[cpp] guarded area=2 calls=2
[cpp] heap rc=1 total=4096 used=0 maxfree=4088
[cpp] new ok=1 area=42 used=24
[cpp] delete used=0 maxfree=4088
[cpp] newarr sum=46
[cpp] atexit pending=2
[cpp] atexit ran=2 pending=0 dtor-runs=1
[cpp] done
```

Its value is not "one more target" but actually compiling the ILP32 mangled names: `nm` shows
`_Znwj` / `_Znaj` / `_ZdlPvj` and no `_Znwm` / `_ZdlPvm` at all.

### Host cases (two configurations)

`kernelsrc/tests/test_cpp_host.c`: heap 512 / atexit 4 gives **89 checks**, heap 0 / atexit 0
gives **18 checks**, zero warnings under `-Wall -Wextra -Werror`. Failure paths (new exhaustion,
double free, delete on a foreign pointer, pure-virtual call, null guard) are turned into
assertions on the host with `EXPECT_PANIC`, wrapping the stop in setjmp/longjmp — those paths can
only stop the machine on real hardware, where no assertion can run.

### Gate

`tools/cpp_gate.py` (wired into `tools/ci_gate.py` as the `cpp` item; skipped remotely per
`LOCAL_TOOLCHAIN`):

| Criterion | Content |
|---|---|
| `switch-default` | Three switch defaults plus Kconfig / defconfig / autoconf all agree |
| `symbols-off` | LA64 build with the switch off; `nm` shows zero defined global symbols |
| `symbols-on` | All 13 ABI names present one by one |
| `headers-cxx` | 89 public headers in one TU, compiled by g++ (`-std=c++14`) and gcc (`-std=gnu11`) |
| `host-cases` | Both host configurations |
| `abi-guard` | `operator new` group uses asm labels only under GNU/clang; new failure and pure-virtual call go through `cpp_fatal` |
| `symbols-rv32` | ILP32 build; `nm` shows `_Znwj` / `_ZdlPvj` etc. and no LP64 names (`_Znwm` / `_ZdlPvm`) |
| `default-build` / `cpp-build` | Real QEMU(la64) runs: default build has zero `[cpp]` lines; the enabled build's ten readings **equal the expected values item by item** |
| `rv32-default` / `rv32-cpp` | Same for QEMU(rv32): zero `[cpp]` when off; ten readings byte-identical to LA64 when on |
| `parser-selfcheck` | A good log passes; missing line / wrong reading / atexit table not emptied / `[cpp]` leaking into the default build all fail |

## 9. Known limitations (summary)

See §2 of [known limitations](已知限制.en.md). Key points: single-core semantics; no
exceptions/RTTI/libstdc++; the `operator new` group is absent under armcc5 and IAR; concurrent
first construction on SMP is not guaranteed; not verified on real hardware (this machine only has
QEMU); the critical section inside `CPP_HEAP_BYTES` grows with the size.

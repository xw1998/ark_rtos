# Remote CI and Gate Trimming

> Condensed English edition. The Chinese page (远程CI与门禁裁剪.md) is normative: every number below is copied from it as of 2026-11-18, but if the two disagree, the Chinese page wins. This page adds no new claim and no new measurement.

This page says one thing only: after `tools/ci_gate.py` runs on a Gitee runner, **which checks actually ran, which did not, and why** — and how to read that log without fooling yourself.

In one line: the remote profile runs a **trimmed check set**, `skip` is not `pass`, and the log carries one line `NOT VERIFIED on this run: ...` listing everything that did not run.

## 1. Why trimming is needed

17 of the gate's forty-odd checks drive **toolchains that exist only on the development machine**:

| Toolchain | Who needs it | Used for |
|---|---|---|
| Keil `armclang` | `tickless` `rtstat` `eset-syntax` `waitmulti-syntax` `waitq` `smp` `seccheck` `swap` | compile the "switch-on" TUs with `-fsyntax-only` |
| `arm-none-eabi-gcc` | `arkmake` | syntax tier of the on-board make |
| LoongArch64 / RISC-V cross gcc | `paging` `elf` `modld` `payload-sign` `stack-guard` | `paging_gate.py` / `elf_gate.py` / `modld_gate.py` etc. really build two TU sets and run negative cases |
| RV32 cross gcc (needs GCC 10+, `-fanalyzer`) | `analyzer` | path-sensitive static analysis per TU (48 TUs + 2 poisoned self-checks) |

None of these exist on a Gitee Go runner. Three ways of faking it are unacceptable:

* **keep running them** on the runner ⇒ every build is a wall of false red (a missing toolchain reported as "the code is broken");
* **delete them** from the table ⇒ they stop running locally too, and real regressions go unseen;
* **call a missing toolchain a pass** ⇒ the worst of the three, turning the gate into decoration.

So the fourth option is used: under `--remote` these checks are **explicitly skipped and counted separately**, the list is printed at the end, and the exit code only reflects real failures.

## 2. Reading the remote profile

`.workflow/ci.yml` triggers on every push to master:

```
python3 tools/ci_gate.py --remote
```

The tail of the log looks like this (actual reading from a local run with `--remote` on 2026-11-18; a runner should match):

```
skip tickless                   needs armclang (Keil MDK) (not on the runner)
...
skip stack-guard                needs LA64 / RV32 cross gcc (not on the runner)
skip analyzer                   needs RV32 cross gcc with -fanalyzer (GCC 10+) (not on the runner)
ok   remote-ci                  workflow calls the gate with --remote; 17 skipped check(s) all named in the table

30 check(s) passed, 0 failed, 17 skipped (remote profile)
NOT VERIFIED on this run: analyzer, tickless, arkmake, rtstat, eset-syntax,
waitmulti-syntax, waitq, smp, seccheck, swap, paging, elf, shell-auth, modld,
payload-sign, stack-guard, sec-crc
```

Three conventions:

1. **A `skip` line is not an `ok` line**: skipped checks do not enter `PASSED` and do not change the exit code; a check that never ran can never be read as passing because it "did not fail".
2. **`remote-ci` is a real check**: it confirms `.workflow/ci.yml` exists, really points at `tools/ci_gate.py` with `--remote`, and that every name in `LOCAL_TOOLCHAIN` appears in `CHECK_TABLE` (a misspelt name would make the local check keep demanding a toolchain on the runner).
3. The local run is still the **full profile** (`python tools/ci_gate.py`); the remote profile is a supplement, not a replacement.
4. **The local full profile can run in parallel**: `python tools/ci_gate.py --jobs 12`
   (`auto` or `0` = core count; the default stays 1, which is what CI uses). Every
   check is already an independent subprocess with its own temp directory, so
   concurrency changes no criterion; output is still printed in check-table order
   (finished checks are buffered) and a trailing `slowest:` line lists the top ten.
   `--timeout S` (default 1200 s, `0` = off) is a per-check watchdog: on expiry it
   kills the check and records `FAIL` instead of letting the whole gate hang — on
   2026-12-09 a spinning WFE retry loop in `task-host` left a serial run with no
   reading at all. `coverage-host` parallelises too (`--jobs` is passed down via
   `ARKRTOS_GATE_JOBS`); on 12 cores it dropped from "the only single-threaded tail
   of the gate" to about 59 s. Serial semantics and exit codes are unchanged.

### Host environment for the local full run (pinned 2026-12-11)

Run the full profile from **MSYS2 bash** (`D:/AItools/msys2/msys64/usr/bin/bash`),
not Git Bash, and set these before starting (each entry is a false red already seen,
not a precaution):

```bash
export PATH="D:/AItools/msys2/msys64/mingw32/bin:D:/AItools/msys2/msys64/ucrt64/bin:D:/AItools/msys2/msys64/usr/bin:/d/PortableGit/cmd:$PATH"
export TMP='D:/AItools/tmp' TEMP='D:/AItools/tmp' TMPDIR='D:/AItools/tmp'
export CC="D:/AItools/msys2/msys64/mingw32/bin/gcc.exe"
export ARKRTOS_HOST_CC="D:/AItools/msys2/msys64/mingw32/bin/gcc.exe"
export ZIG_GLOBAL_CACHE_DIR='D:/AItools/tmp/zig-cache' ZIG_LOCAL_CACHE_DIR='D:/AItools/tmp/zig-cache'
export PYTHONUTF8=1 PYTHONIOENCODING=utf-8
```

1. **bash must be the MSYS2 one.** `fdt`'s host self-test links `.exe` files under
the repo path, which is not ASCII; started from Git Bash, msys2 `ld` reads the path
as GBK, produces `cannot open output file D:\<mojibake>\...: No such file or
directory`, and all 7 boards go red. The same script passes 7/7 under MSYS2 bash.
2. **`ucrt64/bin` belongs on PATH**: `qemu-system-*` and `arm-none-eabi-gcc` live
there, and `smp` / `imx6ul-*` / `paging` / `elf` / `smp-sym` locate them with
`which`; without it they degrade to "qemu not found (skip = fake green)".
3. **`TMP` / `TEMP` / `TMPDIR` must be set to `D:/AItools/tmp` (Windows form)**:
with no setting, msys2 `cc1` / `as` fall back to `C:\Windows` and fail with
`Fatal error: can't create C:\Windows\ccXXXX.o`. Temp files never go to C: here.
The MSYS form `/d/AItools/tmp` also looks like it works: a login bash (`bash -l`)
rewrites `/d/...` to `D:\...` when it starts native children. That rewrite only
happens under `-l`, and a non-login bash does not pass `TMP` to native children
at all — on 2026-12-11 a native python saw `tempfile.gettempdir()` return
`C:\Windows\Temp`, and every check that uses temp files (`format`, `encoding`,
`api-doc`, `layout-check`, ...) went red in 0.1 s. Use the Windows form; do not
rely on the rewrite.
4. **`CC` and `ARKRTOS_HOST_CC` must both be the mingw32 gcc, with `mingw32/bin`
ahead of `ucrt64/bin` on PATH**: with `ucrt64/bin` first, `which gcc` picks the
ucrt64 one (x86_64, not i686/ILP32), whose binutils report the same `cannot open
output file` on non-ASCII paths. Worse, `ci_gate._find_host_cc()` only honours
`ARKRTOS_HOST_CC` and `HOST_CC_CANDIDATES`, then falls back to `which gcc`; landing
on the ucrt64 x86_64 gcc makes 16 host checks fail together (`warn-clean` 72 TU /
1175 warnings, `linux-abi-host` futex want 0x3 got 0x4, ...) and looks like broken
code. So pin `CC` (read first by `test_fdt.py`'s `find_gcc()`) **and**
`ARKRTOS_HOST_CC`, and fix the PATH order too.
5. **zig needs an explicit cache**: `musl-dyn` builds its fixture with `zig cc`, and
under MSYS2's `HOME` zig reports `unable to resolve zig cache directory:
AppDataDirUnavailable`; point both `ZIG_*_CACHE_DIR` at a writable directory.
6. **`git` must be on PATH**: MSYS2 bash ships no git, and `ci_gate._run_check()`
spawns children that call `git` immediately; without it they die with
`FileNotFoundError: 'git'` and every git-dependent check fails. Add
`/d/PortableGit/cmd` (or your PortableGit `cmd` dir) to PATH.
7. **`PYTHONUTF8=1 PYTHONIOENCODING=utf-8`**: otherwise a gate line containing a
Greek letter (`:η`) raises `UnicodeEncodeError: 'gbk' codec can't encode '\u03f5'`
and the run dies. Start Python itself with `env -u PYTHONHOME -u PYTHONPATH` (the
host `PYTHONHOME` points at C:\ 3.12 and yields `SRE module mismatch`).

8. **Do not start a new round right after killing one**: the parallel profile
puts the 28 checks that share `build/<board>` on a mutex lane, but that only
keeps them from overlapping. When a round is killed, the `make` /
`qemu-system-*` children it started can still be rewriting the same tree, and
the next round's `linux-abi` reads an image someone else is rebuilding: red
readings like `[rseq] 17 != 16` plus four FAILs even though the code is fine
(seen on 2026-12-11: `tools/linux_abi_gate.py` alone was green, and the full
run was green again after dropping `build/qemu_loongarch64`). To recover:
confirm no `qemu-system-*` / `make` is left, delete `build/qemu_loongarch64`,
then rerun.

`tools/arkvm_gate.py` handles items 2 and 3 itself: `build()` prepends `ucrt64/bin`
and `usr/bin` to the child `PATH`, pins `TMP*` to `D:/AItools/tmp`, and calls `make`
by absolute path, so running it alone needs none of the exports above.

## 3. What the remote profile covers (and what it does not)

**Really runs on the runner**: structural checks (partition twins, single address source, encoding/line endings, doc index, API freshness, layout, no partition header, Kconfig output, DTS output, release consistency, softbus sync header) + host build and run checks (utest/sdk-stdio/sbuf/mempool/mq/sync/eset/waitmulti/loader/fifo/fault/coverage/warn-clean/sign-host) + `remote-ci` itself.

Note `warn-clean` uses host gcc (`-Wall -Wextra -Wshadow`), which the runner has; `analyzer` needs **GCC 10+** with `-fanalyzer`, which locally only exists as the cross compiler, so the remote profile skips it — that is a different thing from `warn-clean`, do not conflate them.

**The four groups that do not run, and where their evidence lives instead**:

| Not run | Substitute evidence |
|---|---|
| Keil syntax tier (tickless/rtstat/eset/waitmulti/waitq/smp/seccheck/swap/sec-crc) | full `python tools/ci_gate.py` on the development machine; the criterion is that line's `ok`/`FAIL` |
| `arkmake` | same as above |
| paging / ELF / shell-auth / modld / stack guard / payload signing (LA64 + RV32) | same as above; plus QEMU run readings (see QEMU模拟器移植与验证.md) |
| static analysis (`analyzer`, RV32 + `-fanalyzer`) | same as above; the criterion is `tools/analyzer_gate.py` printing `ANALYZER-GATE OK (48 TU, 0 diagnostic, 2 self-check probes fired)` |
| Keil project build (`--build`, never in the remote profile anyway) | `--build` on the development machine + hardware regression |

## 4. Status of this file (the unverified parts are pinned down)

* **The workflow file itself is unverified**: there is no Gitee Go runner here; `.workflow/ci.yml` is written against fields from the Gitee Go help centre ("trigger events", "task orchestration"), so the first time the pipeline is enabled in the web UI, the platform's validation decides. The fields used are only: `version` / `name` / `displayName` / `triggers.push.branches.precise` / `stages[].stage.name` / `displayName` / `strategy` / `trigger` / `steps[].step: build@python` / `pythonVersion` / `commands`.
* **Readings on the runner are unverified**: the **local** behaviour of `--remote` has readings (30/0/17 quoted above), but "can Python 3.9 + system gcc on the runner make all 30 pass" has never been run. Two known risks: `coverage-host` needs `gcov`; `api-doc` needs `git diff` readable in the work tree (a Gitee Go checkout is a plain clone, which should satisfy it).
* Therefore **the existence of the remote profile must not be read as "the gate has left the local machine"**: it is one more evidence chain elsewhere; real failures are still found mainly by the full local profile.

## 5. What remains after wiring it in

1. First real run on a runner, then record the `NOT VERIFIED` list and any failures into this page (this step can only be written after seeing a result, it is not pre-filled).
2. To get the Keil half into the cloud, either self-host a runner (with MDK installed) or rewrite the syntax tier into a form `arm-none-eabi-gcc` can compile — the latter changes the convention "which compiler represents the board's answer", so it must be decided first.
3. **Real static analysis is wired** (2026-11-18): the `analyzer` item runs 48 TUs through `-fanalyzer` of the local cross toolchain's GCC 10, with criteria and boundaries written into the static-analysis row of 欠账盘点.md. It parts ways with remote CI here: analysis runs only on machines that have the toolchain, and is explicitly skipped on the runner.

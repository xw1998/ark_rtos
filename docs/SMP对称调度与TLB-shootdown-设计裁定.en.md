# SMP symmetric scheduling and TLB shootdown: design ruling

> Status: **ruling made, not implemented** (2026-11-23); **2026-12-07 the user ruled to open R5 and
> symmetric scheduling landed on the BKL (big-kernel-lock) route** - see §R5.
> The first part of this page still explains "why not then, and what would reopen it"; §R5 is the
> implementation record and the measurements of this round. Code behaviour is authoritative in the
> gates and sources cited by §R5.
> The English page is a condensed edition. The Chinese page
> [SMP对称调度与TLB-shootdown-设计裁定.md](SMP对称调度与TLB-shootdown-设计裁定.md)
> is normative and carries the full wording, the source quotes and the check commands.
> This page adds no new claims and no new measurements.

## 0. Conclusion in three sentences

1. The kernel stays at **AMP (asymmetric multiprocessing)**: every secondary core has its own
   run queue, time slice and switch path, but only CPU0 is a "kernel core" - secondary cores issue
   no SVC, call no kernel API and do not advance the global tick.
2. **TLB shootdown is not implemented.** It only makes sense if user-mode tasks concurrently touch
   the same virtual address on two cores, and that premise does not exist here. Implementing it now
   would produce a function that sends an IPI and *assumes* the entry is gone - worse than nothing on
   real silicon.
3. ~~**Symmetric scheduling is not done either.** It would rewrite the architectural premise of the
   "kernel core" itself (per-core kernel stack, interrupt path, SVC dispatch, shared ready structure),
   at a cost out of proportion to what can be verified. The reopening conditions are in §5.~~
   **Overturned 2026-12-07**: the user explicitly chose "open R5-level symmetric scheduling".
   What landed is not "turn every critical section into a fine-grained lock" but a **BKL**: one
   cross-core spin lock is taken at **kernel entry**, so "two cores inside the kernel at once"
   degenerates to "only one core inside the kernel at any moment", and thousands of lines of
   single-core logic are untouched. This is the Linux 2.0->2.6 road, not the VxWorks road;
   scalability pays for it, but correctness follows directly from the single-kernel invariant.
   For an aviation-grade delivery that reasoning chain matters more than throughput. See §R5.

## 1. Three rungs, the kernel stands on the first

| Rung | Meaning | This kernel |
|---|---|---|
| **AMP policy split** | Per-core run queues and switch paths; CPU0 explicitly moves tasks out and back; secondary cores never enter the kernel | **Yes** (manual migration, then automatic balancing) |
| **Symmetric scheduling** | Any core can take any task from one shared structure; the decision is not bound to a core | No |
| **Full SMP** | Symmetric scheduling + any core may enter the kernel (SVC / exception / locks) + cross-core coherence protocol (including TLB) | No |

The four boundaries are design constraints written into headers, not a temporary state:

- secondary cores may not issue SVC and may not call kernel API (a SYS from a secondary core is a
  fatal stop, never silently allowed);
- only READY tasks are accepted for migration (refuse code -3); a task currently running on CPU0 is
  refused with -6 so that two cores never share one stack frame;
- per-core timers exist but the global tick is advanced by CPU0 only;
- migration is "request + per-tick poll": `task_to` / `task_back` only register, the actual move
  happens at the secondary core's switch point, latency bounded by one tick.

Automatic balancing sits on top of this layer as pure policy and changed none of the four.

## 2. What symmetric scheduling would cost

In dependency order: (1) a globally consistent notion of time (one master clock plus drift handling,
or per-core local ticks with a global number used only when needed); (2) secondary cores entering the
kernel - per-core kernel stack, full save/restore on their interrupt entry, SVC dispatch usable in a
secondary context, kernel critical sections still correct with two cores inside at once; (3) the
scheduling structure itself (`ready_rebuild` / `sched_check` / the linear pick would all be rewritten);
(4) locks and memory ordering - cross-core ordering goes from "only at migration hand-off" to
"everywhere"; (5) verification cost - QEMU can prove both cores run and both receive IPIs and the
queue states agree, but it cannot prove real-silicon races or coherence protocol behaviour.

Any one of these five costs at least as much verification as the two balancing rounds together.

## 3. TLB shootdown: what this QEMU can even do

Measured readouts (see the QEMU page) on `invtlb` op:

| `invtlb` op | Behaviour on this QEMU |
|---|---|
| 0 / 1 / 2 / 6 | clears the whole table, after which kernel refill turns `KERNEL ... fatal` |
| 4 / 5 | no-op (no error, no invalidation) |
| 7 | illegal instruction |
| 3 | invalidates by VA and **ignores ASID** |

So there is no "invalidate one ASID" instruction on this carrier. Even with every prerequisite in
place, shootdown could only be "wake the target core and let it invalidate by VA", not a broadcast
flush. That caps both the shape and the cost.

## 4. Three prerequisites, none of them met

1. `arkrtos_port_send_ipi()` explicitly refuses core 0 (core 0 is the boot core and has no IPI
   handler path installed; it returns -1). A secondary core therefore cannot force the main core to
   invalidate an entry.
2. The secondary entry `arkrtos_smp_secondary_entry` never enables paging (never writes `CRMD.PG`,
   never builds a TLB), so it has no entries that could go stale.
3. There is no user-mode task concurrently accessing one VA on two cores; a SYS from a secondary core
   is fatal, and the only `arkrtos_smp_sched_task_to()` callers are demo code.

Judgement = the first no longer returns -1, the second shows a `CRMD.PG` write, the third shows a
non-demo caller.

## 5. Ruling

### 5.1 Keep AMP and say so

The only permitted wording is "SMP support = two cores running in parallel plus explicit/automatic
task migration, secondary cores are compute-only". It must **not** be described as symmetric
multicore, load-balancing SMP, or full SMP support.

### 5.2 Shootdown is not implemented, and no look-alike substitute either

Three fake implementations are explicitly rejected: sending an IPI and assuming the target
invalidated; wrapping `invtlb` op 4/5 and claiming per-ASID invalidation (it is a no-op here); using a
full table clear in place of a targeted invalidation (it kills our own refill). The existing shape -
each core only changes mappings it can see, cross-core sharing only at the migration hand-off - is
the correct shape when no shootdown exists.

### 5.3 Reopening conditions (all of them, none optional)

| # | Condition | Test |
|---|---|---|
| R1 | Main core has an IPI path | **Met (2026-11-23, measured on QEMU LA64 `-smp 2`)**: `arkrtos_port_send_ipi(0)` returns 0; the INT branch of `la_trap_c()` has an `ESTAT.IS` IPI arm that reaches `arkrtos_smp_ipi_handler()`; `arkrtos_port_irq_init()` enables this core's `CORE_EN` and `ECFG.LIE[12]`. Reading `[smp] ping ipi0=2 self=1 back1=1 result=ok`; gate `tools/smp_gate.py` pin R1. See [QEMU emulator port and verification](QEMU模拟器移植与验证.en.md) §9.10 |
| R2 | Secondary cores enable paging | **Met (2026-11-23, measured on QEMU LA64 `-smp 2`)**: `la_mmu_init()` is split in three, static entries now come from a replayed snapshot (5 entries); `arkrtos_port_paging_enable_secondary()` writes its own `ASID`/`STLBPS`, replays the snapshot, repoints `TLBRENTRY` to `tlb_refill_entry_secondary` (one 8 KB stack per core) and finally goes DA->PG; after enabling it looks up an identity mapping through a kernel `.bss` address and returns -3 on mismatch. Reading `[smp] pg cpu1 on=1 rc=0 look=1 result=ok`; gate `tools/smp_gate.py` pin R2. See [QEMU emulator port and verification](QEMU模拟器移植与验证.en.md) §9.11 |
| R3 | A real cross-core shared-VA caller exists | **Met (2026-11-23, measured on QEMU LA64 `-smp 2`)**: the path used is the real `arkrtos_smp_sched_task_to` migration (not a hand-rolled simulation); the task's stack and mailbox both live in window VA at `0x02100000`, and both cores read and write the same physical frame through that VA. Three pieces on the secondary side: it installs the space's window itself before switching to the user task (`arkrtos_port_paging_install_space_window` drops the old entries first, then proves the first and last entry pairs by **indexed** read-back, with codes -1/-2/-3/-4/-5); the restore privilege comes from the frame's own return address (`la_frame_priv_auto` intersects "should be a user task" with "ERA inside app window VA", shared by all three restore paths); and task binding rebuilds the initial frame inside the target space (`relocate_frame` writes straight through the frame-pool physical address, no window involved). Readings `[shva] win inst=1 rc=0 space=0` / `[shva] ack=1 core1=1 data=0x00001235 loops=46896894` / `[shva] back rc=0 owned=0` / `[shva] result=ok`; gate `tools/smp_gate.py` pin R3. See [QEMU emulator port and verification](QEMU模拟器移植与验证.en.md) §9.12 |
| R4 | There is a receipt, not a timeout | **Met (2026-11-23, measured on QEMU LA64 `-smp 2`)**: `arkrtos_smp_tlb_shootdown()` fills a request slot per online core (`space/va/pages` first, `seq` published last), sends the IPI and **waits for the target to write `ack` equal to that `seq`** -- the receipt is a counter written by the target, not an initiator spin count. The target calls `arkrtos_smp_sd_target_poll()` at the tail of `arkrtos_smp_ipi_handler()`: when its own window is exactly the requested space it does "drop old -> rebuild from the ledger -> prove by indexed read-back", otherwise it records `sd_skip` but **acknowledges anyway**; failures also acknowledge and record a negative `last_rc`. Timeout is an iteration cap and honestly returns -2. Readings `[sd] win=0 pos rc=0 dack=1 dinval=1 dskip=0 dtimeout=0 dipi1=1 seq1=1 ack1=1 rc1=0`, negative control `[sd] neg rc=-2 dack=0`, recovery `[sd] rec rc=0 dack=1 dinval=1`, `[sd] result=ok`; default build zero footprint (byte-identical to the R3 baseline). Gate `tools/smp_gate.py` pin R4. **Limit**: it proves the protocol and the receipt, not that the stale entry really disappeared (`tlbsrch` and MTLB `tlbrd` are unusable on QEMU), and it is not a full shootdown (one slot per core, whole-window rebuild, no batching, no fine-grained page range). See [QEMU emulator port and verification](QEMU模拟器移植与验证.en.md) §9.13 |
| R5 | A real-board carrier exists | races and coherence protocol behaviour cannot be judged on QEMU alone |

R1-R4 can be advanced on this machine; R5 needs silicon. Until then shootdown can at most be
"demonstrated on QEMU", never announced as supported.

### 5.4 If reopened, the minimal first step

The order is fixed: ~~R1 first (the only independent increment touching neither paging nor
scheduling)~~ **done 2026-11-23** (four changes, host and emulator readings, and the gate are in the
R1 row of §5.3 and [QEMU emulator port and verification](QEMU模拟器移植与验证.en.md) §9.10; next is R2),
~~then R2 (only then does a secondary core have entries to invalidate)~~ **done 2026-11-23**
(snapshot scope, per-core refill stack, the -3 self-verify and the two wrong predicates are in the R2 row
of §5.3 and [QEMU emulator port and verification](QEMU模拟器移植与验证.en.md) §9.11; next is R3), ~~R3~~ **done 2026-11-23** (the R3 row of §5.3 and
[QEMU emulator port and verification](QEMU模拟器移植与验证.en.md) §9.12; only R4's receipt and
R5's silicon are left for shootdown), then the protocol
~~(target core receives IPI, invalidates by VA at a safe point, writes a readable counter; the initiator
waits for the counter with a bound and reports failure honestly - never "timeout means success")~~
**done 2026-11-23 (R4)**: protocol, failure-code split, negative control and measured readings are in the R4 row
of §5.3 and [QEMU emulator port and verification](QEMU模拟器移植与验证.en.md) §9.13. Shootdown now only lacks
**R5 (real hardware)**, which needs silicon -- so until a board is available shootdown can still only be
"demonstrated on QEMU", never announced as supported.

### 5.5 Cost estimate (order of magnitude, no false precision)

| Change | Magnitude |
|---|---|
| Main-core IPI path (R1) | one trap branch + one handler + gates |
| Secondary paging (R2) | secondary boot sequence + its own mapping install + readout |
| Invalidation protocol (R3/R4) | new module + call sites + real-board verification (highest risk, no local precedent) |
| Full symmetric scheduling | rewrite clock / ready structure / locks / interrupt surface |

## R5. Symmetric scheduling implementation record (2026-12-07)

### R5.1 Shape: one big kernel lock plus the shared global ready set

| Element | Implementation |
|---|---|
| Switch | `ARKRTOS_USE_SMP_SYMMETRIC`, **0 by default** (`arkrtos_features.h`); five `#error` guards in `arkrtos_config.h` require `SMP` / `SMP_SCHED` / `SPINLOCK` / `CPU_NUM >= 2` / `PRIV` all on |
| Kernel lock | `kernelsrc/src/arkrtos_smp_symmetric.c`: `ARKRTOS_SPINLOCK_DEFINE(s_bkl)`; `arkrtos_smp_bkl_enter()` tries the lock, then falls back to test-and-test-and-set spinning (`arkrtos_port_spin_hint()`); nesting depth is per owner, `s_contended` / `s_spin_rounds` / `s_spin_max` / `s_max_depth` are the readout |
| Entry points | Main core `la_trap_c()` enters with `bkl_enter()` and leaves with `bkl_leave()`; secondary `la_smp_trap_c()` takes the same lock and funnels every exit through `la_smp_trap_out:`; the in-place switch path `la_switch_inline` accounts separately (it only restores the task's own depth) |
| Depth semantics per switch | `switch_out` stores `release_all()-1`; the trap path's `switch_in` restores `stored+1` (re-adding the entry level); the in-place `switch_in_task` restores `stored` |
| Secondary picks a task | `sms_sym_switch()` drops the per-core queue and calls the global `arkrtos_sched_is_switching()` (inside, `arkrtos_sym_pick()` skips tasks running on another core and filters by affinity/privilege boundary) and `arkrtos_sched_activate()` - the same implementation CPU0 uses, which is what "symmetric" actually means here |
| SVC | The SYS branch of the secondary's `la_smp_trap_c()` is no longer fatal; like the main core it enters `SVC_Server((void *)frame)`, so a PLV3 thread issuing SVCs on a secondary core now works |
| Affinity | `sched_setaffinity` (122/123) now covers secondary-bit masks; when the running task is moved out of its allowed set, a one-tick-delayed self-migration flag (`arkrtos_smp_sym_take_migrate`) sends it back to the global ready set on the next tick; the mask is reset when a slot is reused, inherited by `fork`/`clone` and kept across `execve` (see section R5.5) |
| Switch off | `arkrtos_smp_symmetric.c` is an empty translation unit, the header declares no symbol, the default image is byte-identical and `nm` finds zero symbols |

### R5.2 Gates

`tools/smp_sym_gate.py`, registered as the `smp-sym` item in `tools/ci_gate.py`:

1. **Parser self-check**: six bad samples must be judged red and the good sample green (so a wrong anchor predicate fails loudly);
2. **Static anchors**: port (two entry lock sites, two exit unlock sites, the main-core exit re-adding the entry level, the in-place switch accounting separately, two sites of the secondary SYS reaching the same `SVC_Server`, the unified exit label), task (two switch-out unlock sites, two latch sites, skipping tasks of another core, affinity filtering), sched (task-id to index conversion, half-configured refusal, readout increments, the `sym_stat` interface, the self-migration flag, secondary online registration), symmetric (running-registration encoding, depth-table size, privileged tasks refused on secondary bits), five `config` prerequisites, `features` defaulting to 0, three cross-core lock sites in `elf.c`;
3. **Object symbols**: nine exported with the switch on, zero with it off;
4. **End-to-end QEMU** `-smp 2`: waits for `[sym] cpu1 user_in=`, requires `user_in>=1 && sw>=1 && tick>=1`, and additionally `[FS] PASS`, `[hello] bye`, and no `KERNEL refill` / `FATAL` on the serial line.

### R5.3 The real race fixed this round: a half-configured task taken by the other core

- **Symptom**: the end-to-end gate went red about 1 run in 4. Red serial sample:
  `[PLAN] cpu=1 next=14 space=0 ...` -> `[WIN] zero-frame cpu=1 win=0 rc=0` ->
  `KERNEL refill (plv0) badv=0xfffffe48` -> `FATAL estat=d0800 ecode=0x0000000d era=0`.
  The same line in a clean run says `space=1`. A second form: INE at entry `0x02000000` right after
  `[hello] entry sp=`. A third: the board goes silent after ~0.33 s and every `exec` returns `-7`
  (`ARKRTOS_ELF_ERR_BUSY`).
- **Root cause**: `elf_start_task()` performs "register -> drop privilege -> write window -> bind space"
  in **task context**, while `arkrtos_task_register()` immediately puts the task into the global ready
  set; `ARKRTOS_ENTER_CRITICAL()` only masks this core's interrupts and cannot stop the other core's
  tick. During those microseconds the task is "selectable but unbound", the secondary installs the
  window of `space_of()==0` (identity map), reads zeros out of the frame, `ertn`s to 0 and halts on INE.
  In addition `s_pg_task_space[]` was not cleared when a slot was recycled, so `space_of()` could
  return the previous instance's stale space number.
- **Fix (two layers, neither sufficient alone)**:
  1. **Lock at the source**: after masking interrupts, `elf_start_task()` takes the cross-core kernel
     lock (`ARKRTOS_SMP_KERNEL_LOCK/UNLOCK`; with the switch on it is the BKL, with it off it expands to
     `(void)0`), so the whole "register -> drop privilege -> bind space -> update ledger" sequence is
     invisible to the other core; failure paths unlock before re-enabling interrupts.
  2. **Guard at the consumer**: the TCB gains `uint8 paging_bound` (present only when
     `ARKRTOS_USE_PAGING` and `ARKRTOS_USE_SMP` are both on); `arkrtos_paging_bind_task()` sets it to 1
     on success and back to 0 on rollback, `arkrtos_task_register()` clears it on slot reuse;
     `sms_plan_prepare()` returns `1 = may switch / 0 = refuse`, with the predicate
     "`paging_bound==0` and (task is unprivileged or its stack lies in the App window VA)" - the address
     space of such a task is a guess, so this tick does not switch and the caller returns the current
     frame untouched. The unprivileged half is required because a **thread** records
     `stack_bottom/stack_size` as 0 ("bounds unknown"), which the address test alone would miss.
- **Verification**: before the fix 3 of 10 consecutive runs went red; after it 22 of 22 consecutive runs
  passed (the gate plus an independent loop script, same predicates). The gate pins both the consumer
  guard and the loader's cross-core lock, so deleting either turns it red.

### R5.4 What is still open

- **Real two-core board**: QEMU (MTTCG) can show "both cores run, and a task really executes SVCs at
  PLV3 on the secondary core"; it cannot show cache/TLB coherence or bus-level visibility ordering on
  real silicon - that is R-22 in [真机验收清单](真机验收清单.en.md).
- **BKL scalability**: one lock means only one core is inside the kernel at any moment; under I/O-heavy
  load the second core's gain comes mostly from user-mode parallelism. This is a deliberate trade-off
  (§0 conclusion 3), not a defect; improving it needs per-object fine-grained locks with per-path
  arguments, i.e. new pre-registered work.
- **Secondary-core starvation fairness**: `arkrtos_sym_pick()` is "scan the ready set, skip tasks owned
  by another core"; beyond keeping the two cores on different tasks it guarantees no stronger fairness,
  and cross-core rotation of equal-priority tasks has only the tick-rotation layer.

### R5.5 Three corner cases of the affinity array: slot-reuse reset, parent inheritance, next-tick effect (2026-12-07)

**Symptom.** The tick-preemption fixture of `linux_rseq` (both threads `pin_self(1)`, i.e. both
pinned to CPU0) failed intermittently:
`[rseq] tick preemption aborted the critical section = 0 FAIL (want 1)`, and the same image
passed on a rerun.

**Root cause (two layers; the second amplifies the first).**

1. `s_affinity[]` is a static array indexed by **task slot**, and `arkrtos_task_register()` did
   not reset it when reusing an `INVALID` slot -- a new task inherited the mask of "the task
   that sat in this slot before". The sibling thread happened to inherit "only CPU1", so
   `arkrtos_sym_pick()` pinned it to the secondary core for its whole 20-million-iteration
   spin; the main thread spun alone on the boot core, the tick never had a same-priority peer
   to switch to, and the rseq critical section was never aborted.
2. Even with the reset, `clone`/`fork` did not copy the parent mask to the child (Linux
   semantics: `fork`/`clone` copy it, `execve` keeps it). The fixture clones first and each
   thread pins itself afterwards, so between birth and its own `setaffinity` the child has a
   "all cores" mask and can be taken by the secondary core.

**Fix.**

- `arkrtos_task_register()` calls `arkrtos_smp_sym_affinity_reset()` while filling the TCB: a
  reused slot always goes back to "all cores", the same discipline already applied to
  `exit_code`, `app_owner` and `paging_bound`;
- the three loader registration points (`elf_start_task` / `elf_fork` / `elf_thread`) call
  `arkrtos_smp_sym_affinity_inherit()` inside the **critical section + cross-core lock**:
  `fork`/`clone` copy the parent mask, a new App inherits the current (loader) task, and
  `execve` keeps it because the task is not replaced;
- if the child is already running on a core the inherited mask forbids, inheritance also raises
  the self-migration flag, i.e. the same "back to the global ready set on the next tick" path as
  `sched_setaffinity` (`s_affinity[idx] == 0` means "all cores" and needs no migration).

**Verification.** Host: `SMP-SYMMETRIC-HOST OK (90 checks)`, including new assertions for
"reset", "inherit", "illegal index changes nothing" and "inheritance raises the migration flag
when the child is already on a forbidden core". QEMU `-smp 2`: three consecutive runs, with
`[rseq] tick preemption aborted the critical section = 1 ok` stable and zero FAIL in the whole
serial log.

**Why the kernel and not the fixture.** The fixture asserts "two same-priority threads spin on
one core, so the tick must switch between them", which is the standard rseq-preemption scenario
on Linux. It used to work around the defect by having each thread pin itself again, but
`sched_setaffinity` semantics already include "a reused slot does not keep the old mask" and
"a child inherits its parent", both of which Linux tests. Changing the fixture would leave the
kernel gap in place and the next fixture would hit it again.

### R5.6 Reentrancy of the secondary core's exception context: nested trap stacks (2026-12-07)

**Symptom.** The fork segment halted about two times in three with a fixed signature:
`ecode=0x04` (PME), `[LA64U] KERNEL refill (plv0) badv=0xffffffff era=0xfffffffc -> fatal` - the restored
entry was garbage.

**Root cause.** The secondary entry `la_smp_trap_entry` unconditionally reset `$sp` to the top of this core's
static trap stack on every entry, while `arkrtos_paging_user_copy()` - called from the SVC path - runs on
that very stack. Writing a COW page raises PME, so **the exception re-enters itself**; the inner C frame
overwrites the outer handler's frame wholesale and every register is clobbered on return.

**Contract: the trap stack must be reentrant.** The entry keeps the original `$sp` and decides by interval
alone: if it lies in this core's trap-stack range `[base, top)` we are nested and the C stack continues at
`$sp + LA_FRAME_BYTES`; otherwise the old stack top is used. `$s2` carries "the C stack for this exception"
and `arkrtos_smp_sched_prepare` reuses it instead of re-setting the stack top. The test reads the interval,
not `s_in_trap`: a task's own stack can never land in this static array, so no counter ordering is assumed.
On the scheduler side `sms_sym_switch()` **refuses** any frame inside `arkrtos_smp_trap_stacks` (delimited
by the `arkrtos_smp_trap_stack_base/_end()` accessors), bumps `s_nested_skips[cpu]`, rolls `s_cur[cpu]` back
to idle and returns the frame unchanged - a permanent guard, not an assertion.

**Verification.** Before: 4 of 6 runs hit FATAL with byte-identical signatures. After: 14 consecutive runs
(run90-95 plus run100-107) show **0 FATAL**, with `[fork] PASS` and `exit code 0` in every one.

**Why the port.** The boot core's `eentry` builds its frame in place on the interrupted stack, so nesting is
inherently safe; only the secondary core uses a static trap stack. The change stays inside the LA64 port and
the existing "one trap stack per core" contract; other architectures keep their own exception stacks and are
unaffected. No new switch; the default image is bit-identical.

### R5.7 The app window is *per-core* state: activate and the store must be one indivisible step (2026-12-08)

**Symptom.** `smp-sym` still failed about 1/8 to 1/39 of runs under `-smp 2` after R5.3.
The serial shape is always the same: instruction fetch at the app entry `0x02000000` reads 0,
`FATAL estat=d0000 ecode=0x0000000d era=2000000 badv=2000000`, then `halted.`
The secondary core looks perfectly fine: `install_space_window` returns 0, the first/last pair
self-check passes, and a raw physical read of that page is 0 -- i.e. the first 4 KB of the
image was **never written into the frame it was supposed to land in**.

**Evidence.** Built with `-DARK_PG_TRACE=1` and probed at three places: the store side
(before each `memcpy` in `elf_copy_to_window()`), the consumer side (`smp_sched_prepare()`
after installing the window, `la_switch_prepare()`), and every exit of `activate()`.
The decisive reading (probe log, not committed):

```
[PGTA] activate cpu=0 space=1 ... rc=0 path=inst      <- installed space 1
[PGTA] activate cpu=0 space=0 ... rc=0 path=inst      <- same core installs space 0 in between
PGT3  copy space=1 exp=4400 got=4000 ps=12 spc=0      <- the store saw space 0's window
```

**Root cause.** The app window (`s_pg_app_space` plus those 256 PS=12 entries) is
**per-core local state**. The scheduler reinstalls it when switching to an app task; when it
switches back to a **kernel task**, `la_target_of_current()` yields `space=NONE`, so nothing is
reinstalled (kernel tasks have no address space). The ELF loader runs exactly in that kernel
task context: if a single tick preemption lands between "`activate(space)` returned 0" and
"the `memcpy` stores", the window stays on whichever app was switched in, and after resuming
the same VA refers to **someone else's frames**. The image is written, just to the wrong
place, silently. The old comment claimed "the memcpy has no blocking call, so it cannot be
preempted midway" -- that only holds when kernel tasks are non-preemptible, and tick
preemption here applies to kernel tasks too.

**Fix (four parts; the first two are the root-cause fix, the rest close the same family).**

1. **Make the store section atomic**: `elf_copy_to_window()`, `elf_zero_window()` and
   `elf_stack_build()` wrap "`arkrtos_paging_space_activate(space)` + write the window" in
   `ARKRTOS_ENTER_CRITICAL()` (disabling **this core's** interrupts is enough: the window is
   this core's TLB state, other cores have their own). If the space cannot be installed,
   **not a single byte is written**; the new error code `ARKRTOS_ELF_ERR_WINDOW` (-11) is
   returned instead -- writing into whatever window happens to be current is a silent wrong
   answer, which is far worse than failing.
2. **Judge by hardware, not by cache**: `la_switch_prepare()` used to short-circuit on
   `space == s_pg_app_space`. Now any target other than `NONE` calls
   `arkrtos_port_paging_activate()`, whose hit fast path already requires "cache matches
   **and** first/last pairs read back correctly". When cache and hardware diverge, the cost
   is one reinstall instead of "running a task in a window without its entry".
3. **`install_space_window()` updates this core's cache**: it deliberately avoided writing
   `s_pg_app_space` ("the secondary core has its own view"), which left the secondary with
   **hardware = A, cache = B** -- exactly the false positive part 2 removes. It now writes
   this core's `s_pg_app_space` once the install has passed its self-check (that variable is
   `s_pg_cpu_space[arkrtos_port_cpu_id()]`, so it only ever touches the calling core's copy).
4. **Document "the window is a per-core resource"** at the three store points, `activate()`,
   `install_space_window()` and `la_switch_prepare()`, so nobody treats installing a window as
   a global action again.

**Verification.** A temporary busy-wait at the top of `elf_start_task()` (trace-only, since
removed) raised the reproduction rate from ~1/39 to ~1/8: 2 hits in 16 runs before the fix,
0 hits in 45 runs after it. Production-profile runs of `tools/smp_sym_gate.py` are recorded in
§R5.2.

**Narrowing part 2 (second pass, same day): demand mode keeps the cache short-circuit.**
"Call `activate()` whenever the target is not `NONE`" is right for the **page-window profile**
(`DEMAND=0`, the profile of the crash above), but copying it into the **demand profile**
(`ARKRTOS_USE_PAGING_DEMAND=1`) is pure loss: there `activate()` does nothing except drop every
translation in this core's window, and the next access refills pair by pair. So "call it again
even when the cache matches" pays **one extra page fault on every kernel entry/exit** (the user
task's first instruction after `ertn` refills). Measured cost on the symtk full profile, QEMU
`-smp 2`, same host, same source except this one line: with always-activate the demo profile did
not finish within 156 s (`[lxkill]` at 156 s, `[fork] PASS` never appeared, the gate timed out
red); with the demand short-circuit it finishes in **12.6 s with all 9 stop tokens and zero
`FAIL`**. In demand mode the truth already is `s_pg_app_space` (`activate()`,
`install_space_window()` and `space_release()` all keep it in sync), so the short-circuit cannot
run a task in the wrong window. The rule in `la_switch_prepare()` now is: `DEMAND=1` skips when
the cache matches; `DEMAND=0` always lets `activate()` read the first/last pairs back.

**Two real fixture defects (fixed in the same pass).** The 13x slowdown above surfaced three
`FAIL` lines; none of them was a kernel-semantics bug:

- `[ELF] tamper check FAIL (cannot write /mnt/ram/hello_tampered)`: `arkrtos_fs` allows one
  writer per volume, so while the [MOD] demo task was writing, this task got `ARK_E_BUSY` (-15).
  Every other write site already retries 100x100 ms (the contract is spelled out in
  `arkrtos_vfs.h`); the tamper write was the one that did not. It now uses the same retry and
  prints rc on failure instead of a bare "cannot write".
- `[fork] blocking pipe read waited >= 40 ms -> 0 FAIL` and `socket round trips ... -> 0 FAIL`
  are timing readouts that printed only 0/1. They now also print the measured value
  (`parent reached the read after N ms`, `socket section took N ms`). After the performance
  regression was removed the same image reads `waited 60 ms`, `parent reached the read after
  0 ms`, `socket section took 115 ms` -- an order of magnitude away from each threshold.

## 6. Relation to existing records

- `docs/QEMU模拟器移植与验证.md` §9.6.10, §9.6.11, §9.9, §5.28, §5.29 - the readouts and the
  verdicts this page relies on.
- Rows `SMP 多核`, `每空间 ASID / TLB 切换（U-7）` and `每进程地址空间（MMU 档）` in
  `docs/欠账盘点.md`.
- This page rules; it does not replace any of those readouts.

## 7. Boundary and unverified

- The `invtlb` semantics are **this QEMU carrier's** behaviour; whether real silicon offers targeted
  invalidation cannot be established here. §3 holds only for "QEMU as the verification carrier".
- "Secondary cores never enter the kernel" is deliberate, not an omission; changing it is an
  architectural change that needs a new pre-registration.
- No new experiment was run for this page, so it adds no "verified" item. The ruling is a trade-off,
  not a performance conclusion.

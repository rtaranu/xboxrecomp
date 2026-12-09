# kernel_threads: the one-guest-CPU conformance title

Called the stress-test title (`conformance/stress_title`) until 2026-12-08.
Nothing loads the machine: it runs fixed cases and compares them with a
console.

One homebrew XBE, built with [nxdk](https://github.com/XboxDev/nxdk) from
the sources here (no XDK code), that runs the cases of
`docs/technical/one-guest-cpu.md` ("The kernel_threads title") and prints one
line per case. The same XBE runs on the console's kernel (xemu or hardware)
and through the recompiler on its one guest CPU; `compare.py` lines the
runs up. It is not a CMake test: `tools/fork/test-all.py`
does not build it.

## Build

nxdk on Linux or WSL (Ubuntu 24.04 here): `make clang lld llvm bison flex
cmake` from apt, then `git clone --recursive https://github.com/XboxDev/nxdk.git ~/nxdk`
(built and run with nxdk fc80bac4, 2026-12-04). nxdk's `cxbe` wants `g++`;
with only clang installed build it once with
`make -C ~/nxdk/tools/cxbe CXX=clang++`.

    NXDK_DIR=~/nxdk conformance/kernel_threads/build.sh
    # from Windows:
    wsl.exe -d Ubuntu-24.04 -- bash /mnt/c/<toolkit>/conformance/kernel_threads/build.sh

gives `bin/default.xbe` and `kernel-threads.iso` here (ignored by git). The
Makefile turns jump tables off in the title and in the nxdk libraries the
same make builds (see "Lifting notes"); after changing such a flag run
`build.sh clean` once so the libraries rebuild.

## Run

- **Console (xemu):** load `kernel-threads.iso`. The lines go to the screen and
  to `E:\TDATA\kernel-threads\results.txt` on the hard disk.
  `python hdd_read.py <xemu's xbox_hdd.qcow2> -o console.txt` copies that
  file out of the disk image (read-only, plain Python); close xemu first so
  the last lines are in the image.
- **Console (hardware):** copy `bin/default.xbe` to a folder on the console
  and run it; the lines go to `E:\TDATA\kernel-threads\results.txt`, which
  comes off by FTP. A build from before the rename (2026-12-08) writes to
  `E:\TDATA\stress-test\results.txt` instead, and its banner line reads
  `STRESS` rather than `KERNEL_THREADS`.
- **Recompiled:** the project that lifts this XBE is a game-style repository
  (Pressure Cooker, local, laid out as the games, static-cling's `regen.sh`
  with `--back-edge-yield`). Its `tools/rebuild.sh` builds the XBE, seeds the
  hand-written routines, regens and builds; `tools/run.py <label>`
  runs it muted, in a window that never takes focus, ends it by PID, and
  leaves `runs/<label>/results.txt`.

## Compare

    python compare.py console=<results> one=<results>

Any `label=file`; `console` is the reference. A file may be `results.txt` or
a log: lines `<case> <kind> <payload>` with kind `invariant` (the title
decided: `ok` or `FAIL`), `exact` (must equal the console's) or `measured`
(each `name=ticks` within `--range` of the console's) are read, the rest
skipped. `WATCH` lines (the watchdog, once a second, naming the running case
and each worker's progress; `STALL Ns` once nothing moved for 5 s) are a
running record and never compared.

## Console reference

`console-hw-5101.txt` holds the result lines of the v9 title on a real
Xbox (2026-12-08): hardware revision 1.4, retail kernel 1.0.5101.1, stock
hard disk, softmodded with Rocky5 1.3.0 (what the softmod patches in memory
is not checked). It is the first of five runs, which agree in all 119
`exact` lines and all 34 `invariant` verdicts. Only four measured values
move, by a tick or two (`io.spin_on_vblank_word.ticks` 487-491,
`io.stall_processor.ticks` 301-302, `io.counter_busy_wait.ticks` 300-301,
`io.read_plain.ticks` 352-353), and the loop counts in the payloads of
`irq.cli_sti`, `irq.synchronize_execution` and `irq.pushfd_cli_popfd`.
Both reference files were recorded before the rename: only their banner
lines were changed from `STRESS` to `KERNEL_THREADS` to match the title
(compare.py skips banner lines); every case line is as the console
printed it.

    python compare.py console=console-hw-5101.txt one=<results>

`console-4627.txt` is the earlier reference, kept for comparison: the same
v9 title in xemu on retail kernel 1.0.4627 (2026-12-06), copied out with
`hdd_read.py`. Against the hardware file 159 of its 168 cases agree; 9
differ:

- `wake.resume.above` and `wake.create.above`: hardware `atb`, xemu `abt`.
- The four `wake.dpc_*.level`: hardware `abct`, xemu `abtc`.
- `io.kick_flush.ticks` (4 against 1), `io.kick_flush.longest` (5 us
  against 53) and `io.read_plain.ticks` (352 against 127).

`io.stall_processor.ticks` (301 against 232) is inside compare.py's
default range. The kernels differ (5101 against 4627), so whether the wake
orders differ because of the kernel version or because of xemu's timing is
not known.

The reference replaces the expectations "from the NT rules" in the tables
and findings below, which were written before it and are not yet
rewritten: where they disagree, the file is right. The counts in the rest
of this paragraph are against the xemu file, before the hardware run. Of
144 cases, `one` matched it in about 100
before the fixes of toolkit 847b2963, in 118 after (runs `one-19` and
`one-22`), and in 120 since the translator lifts `cmpxchg8b` and `lock
bts`/`btr` with a register bit (8d5b98a2, run `one-23`; the whole run now
takes about 20 s). The reference is now the v7 run (160 cases; its
earlier lines agree with the v5 and v6 runs): `one` matched 120 of them
before the scheduler had boosts, 129 with them (toolkit 49f88d03, 847b2963,
run `one-24`) and 136 once file I/O boosts its caller too (run `one-26`).
With stage 4 (interrupt levels, the flag and DPCs on the one CPU, toolkit
626d08bb, 1fd988b6 and 847b2963) it matches 142 (run
`one-29`, title v8). The reference is now the v8 run (164 cases,
2026-12-06; the four new nesting cases, and its earlier lines agree with
v7): `one-29` matches 145 of them. Since the v9 run (168 cases, the
KickOff case `io.kick_flush`) `one-30` matches 148. Against the hardware
file, `one-35` matches 154 of 168.

Until stage 8 the runtime could also run guest threads side by side
(`RECOMP_CPU=parallel`; local tag `one-cpu-two-models` builds that tree).
Its last runs: `par-6` matched 91 of the v8 run's 164 cases and `par-7`
105 of the v9 run's 168, against 145 and 148 for `one`.

What still differs from the hardware file (`one-35`, 14 of 168):

- **Measured times:** `io.read_plain.ticks` (6 against 352: the host's
  disk, not the scheduler) and `io.kick_flush.ticks` (0 against 4, not
  looked into). `io.stall_processor.ticks` (300
  against 301) and `io.kick_flush.longest` (5 us, as the hardware) agree.
  `io.sleep_1ms` follows the host's timer resolution, which any running
  program can raise: 171-204 at 1 ms, 109 and 125 with another game
  running (`one-32`, `one-33`; 0.5 ms likely, not confirmed); the hardware
  reads 200 (193 in `one-35`). A guest sleep is a host `Sleep`.
- **Runtime calls that are stubs or differ:** `lock.read_write` (`FAIL`,
  7982 overlaps: the read-write lock calls are stubs),
  `lock.critical_region_suspend` (`eawl` against `ewal`),
  `io.apc_alertable_wait` and `io.apc_running` (APCs are stubs).
- **The main thread's priority at eight steps:** the hardware gave the same
  in all five runs, so these are differences of ours, not run-to-run
  timing (as they were filed against the xemu file):

  | Case | Hardware | `one-35` |
  |---|---|---|
  | `who.sleep0_level` | `mbn` | `mnb` |
  | `wake.resume.above` | `atb` | `abt` |
  | `wake.create.above` | `atb` | `abt` |
  | `wake.thread_end.above` | `aetb` | `aebt` |
  | `boost.resume.above` | `atb`, caller 8 on base 8 | `abt`, caller 9 on base 8 |
  | `boost.create.above` | `abt`, caller 8 on base 7 | `atb`, caller 7 on base 7 |
  | `boost.set.level.inc0` | caller 8 | caller 9 |
  | `boost.after_io` | `main=8` | `main=9` |

  Where the hardware's main thread reads 8 on base 8, ours still carries
  the boost of 1 its own file I/O gives it (9); after lowering its base to
  7 it is the other way (hardware 8, ours 7). Not looked into further.
  The four `wake.dpc_*.level` now agree (`abct`, where xemu gave `abtc`).
  - `wake.thread_end.above`: a thread's end wakes with increment 0, so the
    waiter stays at 9. The hardware ran it before the caller, which the
    ender had preempted and which was at 8 there. Ours still carries the
    boost, so the caller (9, back at the front of its level after the
    preemption) goes first.
  - Ours would still read `aebt` with the caller at 8: the waiter on a
    thread's handle is made ready only when the host thread has gone,
    after the caller has the CPU again. Not changed: no case shows it
    while the caller's priority differs.

What the xemu runs (v6, v7) showed about boosts, which the scheduler
models:

- A boost is what orders `who.boost_on_wake`, the four `wake.dpc_*.level`,
  `wake.resume.above` and `wake.create.above`, and file I/O gives one: a
  fresh thread reads 9 after a `WriteFile`, a flush or a `ReadFile` on the
  hard disk, 8 after `DbgPrint` or the screen (`boost.after_io`, as on the
  hardware). The main thread's result lines are such I/O, which is where
  its boost of 1 comes from.
- A fresh thread's Priority after a wait (base 8): a sleep 8, a thread's
  end 8, a resume 8, `KeSetEvent` with increment 0 8 and with 2 10, a
  Win32 `SetEvent` 9.
- A boost of 4 wears off one step at each quantum's end: 12, 11, 10, 9, 8,
  the first step 14 ticks after the wake and then every 20 (also with a
  thread at the base ready; `boost.decay.ticks` 14, 34, 54, 74 on the
  hardware too).
- With the caller's boost of 1, a thread resumed or created one above the
  caller does not run first (`abt`); with the caller's boosts disabled and
  worn off it does (`atb`).
- An event set at DISPATCH_LEVEL with increment 1 puts a level waiter
  first (`abtc`, the waiter at 9); with the waiter's boosts disabled or an
  increment of 0 it does not (`abct`). Set from PASSIVE_LEVEL with
  increment 2 the waiter (10) runs before the caller (9) goes on (`atb`).
- Lowering the base keeps the boost: 9 on base 8 becomes 8 on base 7
  (`boost.create.above`), as 12 on base 10 became 8 on base 6
  (`who.priority_readback`).

Findings below that the console run settled:

- A read's completion routine runs inside `NtReadFile` on the console too
  (`io.read_with_apc`): not a difference.
- The console has no priority inheritance either (`lock.inversion`).
- `suspend.running_lower` (the thread kept running) was a runtime bug under
  `one`, fixed in 847b2963: the suspend call gave the CPU to its own target.
- The intermittent start stall was a runtime bug under `one`, fixed in
  847b2963: the scheduler found a thread by its host handle's value, the
  title closes its watchdog thread's handle while that thread lives, and a
  worker whose new handle got the same value had its resume land on the
  watchdog. Threads are found by id now.

## Cases

State as of run `one-10` (2026-12-06, toolkit 4df3b09a of tag `one-cpu-unsquashed`,
complete). "No reference" until the XBE has run on the
console's kernel; the expectations named below are mine, from the NT
scheduling rules, until then.

### Atomics (`cases_atomic.c`, `atomic_ops.s`)

Four threads, 8M rounds each, one shared word.

| Case | Kind | `one` | Console |
|---|---|---|---|
| `atomic.plain.inc`, `dec`, `add`, `sub` | invariant | ok | no reference |
| `atomic.plain.xadd`, `cmpxchg` | invariant | ok | no reference |
| `atomic.plain.or_and`, `xor`, `bts_btr` | invariant | ok | no reference |
| `atomic.lock.*` but the two below, `atomic.xchg.spinlock` | invariant | ok | no reference |
| `atomic.lock.cmpxchg8b` | invariant | ok since 8d5b98a2 (was FAIL: lifted as unimplemented) | ok |
| `atomic.lock.bts_btr` | invariant | ok since 8d5b98a2 (was FAIL: `lock bts`/`btr` with a register bit lifted as unimplemented) | ok |

### Who runs (`cases_who.c`)

Priorities are increments on the base; trace letters are appended in the
order the steps run (the comment above each case names them).

| Case | Kind | `one` |
|---|---|---|
| `who.low_never_runs` | invariant | ok |
| `who.raise_priority_lock` (raise to +7 around a shared pair) | invariant | ok |
| `who.lower_self` | exact | `mnb` |
| `who.raise_other` | exact | `mbn` |
| `who.prio_on_waiting` | exact | `mncb` |
| `who.prio_on_suspended` | exact | `mcnb` |
| `who.priority_readback` | exact | Priority/BasePriority fields read 0; `setpri_old=10` |
| `who.turns_two`, `turns_three` | measured | 16 ticks a turn, ABAB / ABCABC |
| `who.yield_level`, `sleep0_level` | exact | `mbn` |
| `who.yield_below`, `sleep0_below` | exact | `mnb` |
| `who.boost_on_wake` | exact | `pri=0 base=0` |

### Wakes (`cases_wake.c`)

Each way of waking a thread, with the waiter above, level with and below
the caller: `a` before the wake, `b` after it (`c` after lowering from
DISPATCH_LEVEL), `t` when the waiter runs, `e` a thread that ends.

| Case | Kind | `one` |
|---|---|---|
| `wake.{set_auto,set_manual,pulse,semaphore,mutant,critical_section}.*` | exact | `abt` at every level |
| `wake.resume.above` / `level`, `below` | exact | `atb` / `abt` |
| `wake.thread_end.*` | exact | `aebt` (the console's `above` is `aetb`: boost timing) |
| `wake.dpc_{set_auto,set_manual,pulse,semaphore}.*` | exact | `abct` |
| `wake.create.*` | exact | `abt` |
| `wake.timer.above`, `level` / `below` | exact | ran / did not run during a 60-tick spin |
| `wake.order_same_priority`, `order_rising_priority` | exact | `xyz`, `xyz` |
| `wake.wait_any`, `wait_all`, `wait_all_one_missing` | exact | as expected by the Win32 rules |
| `wake.signal_and_wait`, `signal_then_wait` | exact | status 0, 0 |
| `wake.zero_timeout` | exact | `atb` |
| `wake.timeout_50ms` | measured | 47 ticks |
| `wake.set_before_wait` | exact | ret 0 |

### Suspend and resume (`cases_suspend.c`)

Run `one-12` (toolkit 1894469c of tag `one-cpu-unsquashed` plus these sources). The caller
runs at +2; `a` is its step, `t` the other thread's.

| Case | Kind | `one` |
|---|---|---|
| `suspend.counts` (suspend twice, resume three times) | exact | `s1=0 s2=1 r1=2 r2=1 r3=0` |
| `suspend.resume_first` | exact | `r0=0 s0=0 trace=at` |
| `suspend.created_suspended` | exact | ran 0 times before the resume, 1 after |
| `suspend.running_lower` | exact | `stopped=no`: kept counting while suspended |
| `suspend.ready`, `suspend.waiting` | exact | `at` |
| `suspend.self` | exact | `resume_ret=1 trace=sar` |
| `suspend.owns_critical_section`, `owns_mutant` | exact | `halg` (the other waiter stays blocked until the resume) |
| `suspend.feeder` (20,000 items, a worker that suspends itself when empty) | invariant | ok |

### Locks and other objects (`cases_lock.c`)

| Case | Kind | `one` |
|---|---|---|
| `lock.cs_contention` (6 threads, -2 to +2, with recursion) | invariant | ok |
| `lock.cs_recursion` (try-enter from another thread at each depth) | exact | `held3=0 held2=0 held1=0 held0=1` |
| `lock.cs_order` (waiters -1, +1, 0 in that order) | exact | `axyz`: by arrival |
| `lock.mutant_calls` | exact | release by a non-owner `0xc0000046`; previous counts `-1`, `0` |
| `lock.mutant_abandoned` | exact | wait `0x80` (abandoned) |
| `lock.semaphore` (limit 2) | exact | past the limit: `0xc0000047`, count kept |
| `lock.inversion` (low holds, high waits, middle spins 300 ticks) | exact | `holder_ran_during_spin=no` |
| `lock.read_write` | invariant | FAIL: writer and readers overlap (the lock calls are stubs) |
| `lock.critical_region_suspend` | exact | `eawl` |
| `lock.tls_churn` (compiler thread-locals, three waves of 8 threads) | invariant | ok |

### Interrupt level, DPCs and interrupts (`cases_irq.c`)

Run `one-29` (title v8, stage 4). The title connects its own
routine to the GPU's vertical blank (vector from `HalGetInterruptVector(3)`),
as nxdk's video library does. Trace letters: `a`/`b` the caller
before/after lowering, `d` or `1`-`3` DPCs, `i` the interrupt routine.

| Case | Kind | `one` |
|---|---|---|
| `irq.connect` | exact | connected, vector 51, IRQL 23 (the console's) |
| `irq.vblank_rate` | measured | 59 a 1000 ticks |
| `irq.irql_readback` | exact | 0 at PASSIVE, 2 raised and in a DPC, 23 in the routine |
| `irq.dpc_from_passive` | exact | `da` |
| `irq.dpc_from_dispatch`, `dpc_from_dpc`, `dpc_from_isr`, `dpc_order` | exact | `adb`, `12b`, `id`, `123` |
| `irq.dpc_twice_and_removed` | exact | inserts 1,0, one run; remove 1,0, no run |
| `irq.timer_oneshot`, `timer_cancel`, `timer_cancel_race` | exact / invariant | set 0,1, one run; cancel 1, none after; ok |
| `irq.timer_periodic` (10 ms) | measured | 48 runs in 500 ticks |
| `irq.chain` (routine, DPC, event, thread, 120 vblanks) | invariant | ok, 120 each |
| `irq.spin_for_isr` (no kernel call in the loop) | exact | ended |
| `irq.cli_sti`, `irq.synchronize_execution` | invariant | ok |
| `irq.dispatch_list` (thread at DISPATCH and a timer DPC) | invariant | ok |
| `irq.isr_list` (lock-free push at DISPATCH, routine empties) | invariant | ok |
| `irq.interrupt_flag` (IF read with `pushfd`) | exact | 1, 0, 0, 1 |
| `irq.pushfd_cli_popfd` | invariant | ok |
| `irq.after_popfd` | exact | a vblank afterwards |
| `irq.raise_masks` (100 ticks raised to the routine's level, then one below) | exact | none at its own level, one at the lower, some one below (the console's) |
| `irq.clock_in_isr` (the tick count inside a 5 ms routine) | exact | yes (the console's; run `one-35`) |
| `irq.dpc_after_isr` (queued inside the routine) | exact | `ird`, the DPC at 2 (the console's) |
| `irq.dpc_from_device_level` (queued raised to 23, lowered to 2, then 0) | exact | `abdc` (the console's) |

The `pushfd` cases ran last while the runtime's `popfd` left the
interrupts off (fixed in 1fd988b6); they still do. Of the four nesting
cases (v8), `one` matches the console in three. `irq.clock_in_isr`
measures the runtime's own clock: on the console the tick count moves at
least three ticks during a 5 ms routine. Until 626d08bb `KeTickCount` was
`GetTickCount()`, which moves in 15-16 ms steps on Windows, so three ticks
in 5 ms were never seen; it now moves in 1 ms steps.

### Device waits, blocking calls and APCs (`cases_io.c`)

Run `one-16`. A thread at +1 spins, stalls or reads while a
thread at the base counts; `lower_ran` says whether the counter moved.

| Case | Kind | `one` |
|---|---|---|
| `io.spin_on_vblank_word` (KickOff's shape, 30 vblanks) | exact / measured | `lower_ran=no`, 485 ticks |
| `io.stall_processor` (300 x `KeStallExecutionProcessor(1000)`) | exact / measured | `no`, 297 ticks |
| `io.counter_busy_wait` (300 x 1 ms on the performance counter) | exact / measured | `no`, 313 ticks |
| `io.kick_flush` (1000 x D3D's KickOff: set NV2A 0x100410 bit 16, poll until it clears; run `one-30`) | exact / measured | `lower_ran=no`, 0 ticks, no timeouts, longest 0 us |
| `io.read_plain` (8 MB in 64 KB `ReadFile`s) | exact / measured | `lower_ran=yes`, 15 ticks |
| `io.read_plain.data` | invariant | ok |
| `io.read_with_event` | exact | status 0, 65536 bytes, event set |
| `io.read_with_apc` (4 reads with a completion routine) | exact | all 4 routines ran inside `NtReadFile`, before any wait; the alertable waits time out (`0x102`) |
| `io.apc_alertable_wait`, `apc_plain_wait`, `apc_running` | exact | `NtQueueApcThread` returns 0 and the routine never runs (`aw`, `aw`, `aws`) |
| `io.sleep_1ms` | measured | 193 ticks per 100 (run `one-35`; depends on the host timer) |
| `io.sleep_0` | measured | 2 ticks per 10,000 (run `one-35`) |

The other tables of the design document (thread lifecycle, the seeded
all-at-once case) are not written yet.

`run_jobs` gives up on a worker case once no worker has counted for 10 s and
writes `<case>.stalled invariant FAIL progress ...` (my choice, so one hang
does not hide the cases after it).

## Findings

Against my expectation from the NT rules (no console reference yet, so
none of these is confirmed as a bug):

- **A higher-priority waiter does not preempt the thread that wakes it.**
  `wake.*.above` is `abt` for events, pulse, semaphore, mutant and critical
  section, and `wake.create.above` is `abt`: the woken thread runs only once
  the caller blocks. Only `wake.resume.above` (`atb`) preempts.
- **Lowering yourself below a ready thread does not yield** (`who.lower_self`
  `mnb`, expected `mbn`).
- **Resuming lower-priority threads let one of them run before the caller**
  (`who.prio_on_suspended` `mcnb`: the +1 thread ran while the +2 caller was
  still ready).
- **A zero-timeout wait gives the CPU away** to a same-priority thread
  (`wake.zero_timeout` `atb`).
- **Priority is not mirrored into the guest KTHREAD:** `Priority`,
  `BasePriority` and `DisableBoost` read 0 after every call, and a boost
  leaves `Priority` 0. `KeSetPriorityThread` returns 10 as the old
  priority.
- **A suspended lower thread that is running keeps running**
  (`suspend.running_lower` `stopped=no`). The suspend
  reaches `xbox_CpuSuspend`, which marks the thread in the scheduler; the
  thread, spinning with no kernel call, counted on through the caller's
  sleep. Not looked into further.
- **No priority inheritance:** `lock.inversion` holds the
  low thread off for the middle thread's whole spin. Whether the console
  does the same is the case's question.
- **The read-write lock is not implemented:** `ExAcquireReadWriteLockShared`,
  `ExAcquireReadWriteLockExclusive` and `ExReleaseReadWriteLock` are stubs
  that return at once. A real one would also have to give up
  the CPU while it waits, which is a `kernel_cpu.c` change, so it is left
  for the user's word.
- **A critical region does not hold off a suspend:** `KeEnterCriticalRegion`
  and `KeLeaveCriticalRegion` are no-ops, so the thread is stopped inside
  the region (`eawl`; the NT rule, by my reading, defers the suspend to the
  region's end: `ewal`).
- **Not the same from run to run under `one`:** `who.prio_on_waiting` was
  `mncb` in `one-10` and `mnbc` in `one-12`; `wake.signal_then_wait`
  (signal, then wait as two calls, against a pulser at +1) returned 0 in
  `one-10` and `0x102` in `one-12`.
- **Fixed in stage 4:** `popfd` did not restore the interrupt flag, so
  after `pushfd; cli; ...; popfd` no routine ran again (1fd988b6); the
  vertical blank started only at the first `KeSetTimer`, which the title
  worked around until v8 (626d08bb); `KeGetCurrentIrql` always returned 0
  (626d08bb); a DPC queued at PASSIVE_LEVEL ran after the caller's next
  step (`ad`; `da` with stage 4).
- **`KeTickCount` moved in 15-16 ms steps** until 626d08bb: it was
  `GetTickCount()`, written by the NV2A ack thread. On the console it
  moves at least three ticks in a 5 ms interrupt routine (v8,
  `irq.clock_in_isr`), so it keeps counting while a routine runs; every
  case that times itself in ticks reads this clock. With 1 ms steps
  `boost.decay.ticks` reads 16, 35, 55, 74 (the console 14, 34, 54, 74;
  15.6 ms steps gave 16, 31, 47, 62 or 78).
- **D3D's KickOff is short on the console** (v9, `io.kick_flush`, with the
  GPU idle): on the hardware the flush bit clears within 5 us and 1000
  KickOffs take 4 ticks (xemu: 53 us, 1 tick),
  and the thread one below the spinner does not run meanwhile. A title's
  long spins on that bit here come from the flip hold, which leaves it set
  until the vblank; what the bit does while the console's GPU sits at a
  FLIP_STALL is not measured.
- **APCs are not implemented:** `NtQueueApcThread` and
  `KeInsertQueueApc` are stubs that return success, so a queued routine
  never runs, in an alertable wait or anywhere else.
- **A file read's completion routine runs inside `NtReadFile`** (both modes),
  before the caller waits; NT runs it in the caller's next alertable wait,
  which here then times out with nothing to deliver. The runtime has a
  deferred mode for this (`xbox_SetDeferredIoApc`), off for this title.
- **Spins, stalls and busy waits on the performance counter keep the CPU
  under `one`**: a ready lower thread did not run during 30 vblanks of a
  spin on the routine's word, 300 ms of `KeStallExecutionProcessor`, or
  300 ms of polling the counter. That is the console's behaviour as I read
  it (nothing preempts a higher thread that never blocks), to be confirmed.
- **Intermittent start stall:** `atomic.plain.cmpxchg` in run `one-6`,
  `atomic.lock.inc` in `one-8`, `atomic.plain.bts_btr` in `one-12` and
  `atomic.plain.sub` in `one-15`: one
  worker of four never finished its first chunk (`one-12`: progress `2048 0
  2048 2048`, reported as `atomic.plain.bts_btr.stalled`), with no
  `[CPU] ... ready for 1 s` line. Not seen in `one-7`, `one-9`, `one-10`, `one-11`
  or `one-16`; not explained.
- `NtSignalAndWaitForSingleObjectEx` was a stub that returned success
  without signalling, so `wake.signal_and_wait` hung in both modes; now
  implemented (toolkit 2e3e91c9).
- `lock cmpxchg8b`, `lock bts` and `lock btr` (register bit) lifted to
  `RECOMP_UNIMPL`, a no-op; they lift atomically since toolkit 8d5b98a2.

## Lifting notes

- **Jump tables:** clang dispatches a `switch` with `mov reg, [table + i*4];
  jmp reg`. The translator lifts that as an indirect call and cannot resolve
  the case labels, so the title is built with `-fno-jump-tables`. A
  translator gap, left as it is: MSVC-built titles use `jmp [table + i*4]`.
- **Hand-written routines** are reached only through pointers and have no
  `push ebp` prologue: the lifting project seeds them by their common entry
  sequence (its `tools/asm_seeds.py`).
- nxdk reaches `rdmsr` (it reads the CPU multiplier to time the TSC; a no-op
  when lifted, so nxdk keeps its default frequency), `rep bsf` (the
  `tzcnt` encoding, which the Pentium III runs as `bsf`; lifted as
  unimplemented, so nxdk's `FlsAlloc`, and `TlsAlloc` over it, return a
  bad index and assert: the TLS case uses compiler thread-locals instead)
  and `cli; hlt` after a failed assert. The
  lifting project names the assert at the `hlt` and ends the run.
- The runtime's `DbgPrint` writes only within the kernel log budget (200
  calls), so the recompiled run's record is `results.txt`.
- The title always makes its own `E:` link: the runtime reported `E:` as
  mounted with no link behind it, and the bare `E:\...` path then went to
  the host's own E: drive.

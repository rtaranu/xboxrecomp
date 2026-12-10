# kernel_threads: the one-guest-CPU conformance title

One homebrew XBE, built with [nxdk](https://github.com/XboxDev/nxdk) from
the sources here (no XDK code). It runs the cases of
`docs/technical/one-guest-cpu.md` ("The kernel_threads title") and prints
one line per case. The same XBE runs on a real Xbox and through the
recompiler; `compare.py` lines the runs up. Nothing loads the machine: the
cases are fixed and compared with the console's answers. It is
not a CMake test, and `tools/fork/test-all.py` does not build it.

Called the stress-test title (`conformance/stress_title`) until 2026-12-08.

## Build

nxdk on Linux or WSL (Ubuntu 24.04 here): `make clang lld llvm bison flex
cmake` from apt, then
`git clone --recursive https://github.com/XboxDev/nxdk.git ~/nxdk` (built
and run with nxdk fc80bac4, 2026-12-04). nxdk's `cxbe` wants `g++`; with
only clang installed, build it once with
`make -C ~/nxdk/tools/cxbe CXX=clang++`.

    NXDK_DIR=~/nxdk conformance/kernel_threads/build.sh
    # from Windows:
    wsl.exe -d Ubuntu-24.04 -- bash /mnt/c/<toolkit>/conformance/kernel_threads/build.sh

This gives `bin/default.xbe` and `kernel-threads.iso` here (ignored by
git). The Makefile turns jump tables off in the title and in the nxdk
libraries the same make builds (see "Lifting notes"); after changing such a
flag, run `build.sh clean` once so the libraries rebuild.

## Run

| Where | How | Results |
|---|---|---|
| Console (hardware) | copy `bin/default.xbe` to a folder on the console and run it | `E:\TDATA\kernel-threads\results-<n>.txt`, taken off by FTP: each run takes the first number not used yet (since v11; before, `results.txt`, overwritten by each run) |
| xemu, without a console | load `kernel-threads.iso`; close xemu when it ends, so the last lines reach the disk image | the same file: `python hdd_read.py <xemu's xbox_hdd.qcow2> -o console.txt` copies it out (read-only, plain Python). Not a reference: xemu differs from the hardware in wake orders and timing. |
| Recompiled | Pressure Cooker, a local game-style repository that lifts this XBE with static-cling's `regen.sh` and `--back-edge-yield`. Its `tools/rebuild.sh` builds the XBE, seeds the hand-written routines, regens and builds; `tools/run.py <label>` runs it muted, in a window that never takes focus, and ends it by PID. | `runs/<label>/results.txt` |

The lines also go to the screen. Since v10 the title waits 5 s after its
end line and quick-reboots to the dashboard; `tools/run.py` ends a
recompiled run at the end line, before that. A build from before the rename writes to
`E:\TDATA\stress-test\results.txt`, and its banner reads `STRESS` instead
of `KERNEL_THREADS`.

## Compare

    python compare.py console=<results> one=<results>

Takes any number of `label=file`; `console` is the reference. A file may be
`results.txt` or a log. Lines `<case> <kind> <payload>` are compared, the
rest skipped:

| Kind | Verdict |
|---|---|
| `invariant` | the title decided: `ok` or `FAIL` |
| `exact` | `same` or `differs` from the console's payload |
| `measured` | each `name=ticks` `in range` or `out of range` of the console's (`--range`, default ±25%) |

`WATCH` lines (the watchdog, once a second: the running case and each
worker's progress; `STALL Ns` once nothing moved for 5 s) are a running
record and never compared. `run_jobs` gives up on a worker case once no
worker has counted for 10 s and writes
`<case>.stalled invariant FAIL progress ...`, so one hang does not hide the
cases after it.

## Console reference

    python compare.py console=console-hw-v11.txt one=<results>

`console-hw-v11.txt` holds the v11 title's lines (196 cases: v9's 168 and
v10's 28 `prio.*`) from a real Xbox, 2026-12-09: revision 1.4, retail
kernel 1.0.5101.1, stock hard disk, softmodded with Rocky5 1.3.0 (what the
softmod patches in memory is not checked). It is the first of three runs,
which agree in every `exact` line and `invariant` verdict. Measured values
move by a tick or two (`io.spin_on_vblank_word.ticks` 499-500,
`io.counter_busy_wait.ticks` 300-301, `io.kick_flush.ticks` 3-4,
`prio.call.*.ticks` `call=` by 1-2), `io.read_plain.ticks` by more
(421-437), and so do the loop counts in the payloads of
`irq.synchronize_execution` and `irq.pushfd_cli_popfd`.

Older references, for older title versions only:

| File | Title | Runs |
|---|---|---|
| `console-hw-5101.txt` | v9, 2026-12-08 | the first of five, which agree in every `exact` line and `invariant` verdict. Recorded before the rename: only its banner lines were changed, from `STRESS` to `KERNEL_THREADS`. |
| `console-hw-v10-1.txt` | v10, 2026-12-09 | one run; its v9 lines all equal `console-hw-5101.txt` |

**Why v11 needed its own reference.** Up to v10 each result line was written,
flushed and drawn on the screen as its case ended. The write boosts the
main thread by 1, and on the console drawing the line takes about 11
ticks of its quantum, often enough to wear the boost off again (v10's
`prio.line.*`: 11 ticks and back to 8 on the console, 1 tick and still 9
here). So each case began with whatever boost printing the last one left,
which depends on CPU speed, not on the scheduler. That alone made eight
cases differ (`who.sleep0_level`, `wake.resume.above`, `wake.create.above`,
`wake.thread_end.above`, `boost.resume.above`, `boost.create.above`,
`boost.set.level.inc0`, `boost.after_io`). In the v10 probes the runtime
and the console followed the same rules: the I/O boost, its wearing off
and a base change. Since v11 the lines wait in memory until the end
(`report.c`), so every case starts unboosted. On the console 15 v9 lines
changed with it, exactly the 15 that changed here: the ten `wake.*.level`
(a waiter woken with a boost of 1 now outranks the caller at 8: `atb`,
`abtc`), `boost.create.above` and four `boost.*.level` cases (the caller
now 8). `suspend.feeder` too, in its counts: the worker is found suspended
every time, on both.

## The runtime against the reference

Run `kt-v11-1` (runtime ee041f8f, title v11) matches 161 of the 168 v9
cases and 17 of the 28 `prio.*` cases. Run `kt-hold-1`, the same with a
thread's end keeping the idle CPU for a higher waiter, matches 162: only
`wake.thread_end.above` changed, to the console's `aetb`. The tables below
are `kt-v11-1` with that one row as `kt-hold-1`.

### What still differs (`kt-hold-1`)

Marked in bold in the case tables below.

| Cases | Why |
|---|---|
| `lock.read_write` | the read-write lock calls are stubs |
| `lock.critical_region_suspend` | the critical region calls are no-ops |
| `io.apc_alertable_wait`, `io.apc_running` | APCs are stubs |
| `io.read_plain.ticks` | the host's disk, not the scheduler |
| `io.kick_flush.ticks` | not looked into |
| `prio.main.opened`, `prio.main.begun` | opening the results file boosts the console's main thread by 1 (9), not ours; which call of `report_open` gives it is not known |
| the nine `prio.call.*.ticks` | the guest thread object's `Quantum` is not kept by the runtime (reads 0); `drop` is within a tick or three |

Two more vary from run to run in ours: `io.kick_flush.longest` (`kt-v11-1`
in range, `-2` and `-5` not) and `who.boost_on_wake` (8 instead of 10 in
`kt-v11-2`; likely the waiter came back from its host wait after the signaller's
2 ms). `io.sleep_1ms` follows the host's timer resolution, which any running
program can raise, because a guest sleep is a host `Sleep`: 171-204 at
1 ms, and 109 and 125 with another game running (`one-32`, `one-33`; 0.5 ms
likely, not confirmed).

## Cases

Hardware is `console-hw-v11.txt`; ours is run `kt-v11-1` (runtime
ee041f8f, title v11). "same" means the payload equals the hardware's;
measured values are shown as read.

### Atomics (`cases_atomic.c`, `atomic_ops.s`)

Four threads, 8M rounds each, one shared word.

| Case | Kind | Hardware | Ours |
|---|---|---|---|
| `atomic.plain.*`: `inc`, `dec`, `add`, `sub`, `xadd`, `cmpxchg`, `or_and`, `xor`, `bts_btr`, no lock prefix | invariant | ok | same |
| `atomic.lock.*`: the same nine and `cmpxchg8b` | invariant | ok | same |
| `atomic.xchg.spinlock` | invariant | ok | same |

### Who runs (`cases_who.c`)

Priorities are increments on the base. Trace letters are appended in the
order the steps run; the comment above each case names them.

| Case | Kind | Hardware | Ours |
|---|---|---|---|
| `who.low_never_runs` | invariant | ok | same |
| `who.raise_priority_lock` (raise to +7 around a shared pair) | invariant | ok | same |
| `who.lower_self`, `who.raise_other` | exact | `mbn`, `mbn` | same |
| `who.prio_on_waiting`, `who.prio_on_suspended` | exact | `mncb`, `mncb` | same |
| `who.priority_readback` | exact | 8 on base 8; 10 on 10 after a base +2; 12 after a boost; 8 on 6 at the lowest | same |
| `who.turns_two`, `turns_three` | measured | 20 ticks a turn, `ABAB` / `ABCABC` | 20, the same order |
| `who.yield_level`, `yield_below` | exact | `mbn`, `mbn` | same |
| `who.sleep0_level`, `sleep0_below` | exact | `mbn`, `mnb` | same |
| `who.boost_on_wake` | exact | 10 on base 8 | same |

### Wakes (`cases_wake.c`)

Each way of waking a thread, with the waiter above, level with and below
the caller. `a` is before the wake, `b` after it, `c` after lowering from
DISPATCH_LEVEL, `t` when the waiter runs, `e` a thread that ends.

| Case | Kind | Hardware | Ours |
|---|---|---|---|
| `wake.{set_auto,set_manual,pulse,semaphore,mutant,critical_section}.above` | exact | `atb` | same |
| the same, `.level` | exact | `atb`: the waiter, woken with a boost of 1 (Win32 `SetEvent`, `KeSetEvent` 1), outranks the caller at 8 | same |
| the same, `.below` | exact | `abt` | same |
| `wake.resume.above`, `wake.create.above` | exact | `atb` | same |
| `wake.resume`, `wake.create`: `.level`, `.below` | exact | `abt` | same |
| `wake.thread_end.above` | exact | `aetb` | same |
| `wake.thread_end.level`, `.below` | exact | `aebt` | same |
| `wake.dpc_{set_auto,set_manual,pulse,semaphore}.above` | exact | `abtc` | same |
| the same, `.level` | exact | `abtc`: the waiter, boosted to 9, runs at the lower | same |
| the same, `.below` | exact | `abct` | same |
| `wake.timer.above`, `level`, `below` (does the waiter run during the caller's 60-tick spin) | exact | yes, yes, no | same |
| `wake.order_same_priority`, `order_rising_priority` | exact | `xyz`, `xyz` | same |
| `wake.wait_any`, `wait_all`, `wait_all_one_missing` | exact | 0 (one consumed), 0 (both consumed), `0x102` | same |
| `wake.signal_and_wait`, `signal_then_wait` | exact | 0, `0x102` | same |
| `wake.zero_timeout` | exact | `abt`: the caller keeps the CPU | same |
| `wake.timeout_50ms` | measured | 51 ticks | 49 |
| `wake.set_before_wait` | exact | 0 | same |

### Suspend and resume (`cases_suspend.c`)

The caller runs at +2; `a` is its step, `t` the other thread's.

| Case | Kind | Hardware | Ours |
|---|---|---|---|
| `suspend.counts` (suspend twice, resume three times) | exact | returns 0, 1; 2, 1, 0 | same |
| `suspend.resume_first` | exact | returns 0, 0; `at` | same |
| `suspend.created_suspended` | exact | runs 0 times before the resume, 1 after | same |
| `suspend.running_lower` | exact | stops while suspended | same |
| `suspend.ready`, `suspend.waiting` | exact | `at` | same |
| `suspend.self` | exact | resume returns 1; `sar` | same |
| `suspend.owns_critical_section`, `owns_mutant` | exact | `halg`: the other waiter stays blocked until the resume | same |
| `suspend.feeder` (20,000 items; a worker that suspends itself when empty) | invariant | ok | same |

### Locks and other objects (`cases_lock.c`)

| Case | Kind | Hardware | Ours |
|---|---|---|---|
| `lock.cs_contention` (6 threads, -2 to +2, with recursion) | invariant | ok | same |
| `lock.cs_recursion` (try-enter from another thread at each depth) | exact | `held3=0 held2=0 held1=0 held0=1` | same |
| `lock.cs_order` (waiters -1, +1, 0 in that order) | exact | `axyz`: by arrival | same |
| `lock.mutant_calls` | exact | release by a non-owner `0xc0000046`; previous counts -1, 0 | same |
| `lock.mutant_abandoned` | exact | wait returns `0x80` (abandoned) | same |
| `lock.semaphore` (limit 2) | exact | past the limit `0xc0000047`, count kept | same |
| `lock.inversion` (low holds, high waits, middle spins 300 ticks) | exact | the holder does not run during the spin | same |
| `lock.read_write` | invariant | ok | **FAIL**: 7967 overlaps |
| `lock.critical_region_suspend` | exact | `ewal` | **`eawl`** |
| `lock.tls_churn` (compiler thread-locals, three waves of 8 threads) | invariant | ok | same |

### Interrupt level, DPCs and interrupts (`cases_irq.c`)

The title connects its own routine to the GPU's vertical blank (vector from
`HalGetInterruptVector(3)`), as nxdk's video library does. Trace letters:
`a`/`b` the caller before/after lowering, `d` or `1`-`3` DPCs, `i` the
interrupt routine.

| Case | Kind | Hardware | Ours |
|---|---|---|---|
| `irq.connect` | exact | vector 51, IRQL 23 | same |
| `irq.vblank_rate` | measured | 60 a 1000 ticks | 60 |
| `irq.irql_readback` | exact | 0 at PASSIVE, 2 raised and in a DPC, 23 in the routine | same |
| `irq.dpc_from_passive` | exact | `da` | same |
| `irq.dpc_from_dispatch`, `dpc_from_dpc`, `dpc_from_isr`, `dpc_order` | exact | `adb`, `12b`, `id`, `123` | same |
| `irq.dpc_twice_and_removed` | exact | inserts 1, 0, one run; removes 1, 0, no run | same |
| `irq.timer_oneshot`, `timer_cancel` | exact | set 0, 1, one run; cancel 1, none after | same |
| `irq.timer_cancel_race` | invariant | ok | same |
| `irq.timer_periodic` (10 ms) | measured | 46 runs in 500 ticks | 49 |
| `irq.chain` (routine, DPC, event, thread, 120 vblanks) | invariant | ok, 120 each | same |
| `irq.spin_for_isr` (no kernel call in the loop) | exact | ends | same |
| `irq.cli_sti`, `synchronize_execution`, `pushfd_cli_popfd` | invariant | ok | same |
| `irq.dispatch_list` (a thread at DISPATCH and a timer DPC) | invariant | ok | same |
| `irq.isr_list` (lock-free push at DISPATCH, the routine empties) | invariant | ok | same |
| `irq.interrupt_flag` (IF read with `pushfd`) | exact | 1, 0, 0, 1 | same |
| `irq.after_popfd` | exact | a vblank afterwards | same |
| `irq.raise_masks` (100 ticks raised to the routine's level, then one below) | exact | none at its own level, one at the lower, some one below | same |
| `irq.clock_in_isr` (the tick count inside a 5 ms routine) | exact | moves at least 3 ticks | same |
| `irq.dpc_after_isr` (queued inside the routine) | exact | `ird`, the DPC at 2 | same |
| `irq.dpc_from_device_level` (queued raised to 23, lowered to 2, then 0) | exact | `abdc` | same |

### Device waits, blocking calls and APCs (`cases_io.c`)

A thread at +1 spins, stalls or reads while a thread at the base counts;
`lower_ran` says whether the counter moved.

| Case | Kind | Hardware | Ours |
|---|---|---|---|
| `io.spin_on_vblank_word` (KickOff's shape, 30 vblanks) | exact, measured | `lower_ran=no`, 499 ticks | no, 496 |
| `io.stall_processor` (300 x `KeStallExecutionProcessor(1000)`) | exact, measured | no, 301 ticks | no, 301 |
| `io.counter_busy_wait` (300 x 1 ms on the performance counter) | exact, measured | no, 301 ticks | no, 301 |
| `io.kick_flush` (1000 x D3D's KickOff: set NV2A 0x100410 bit 16, poll until it clears) | exact, measured | no; 4 ticks; no timeouts; longest 5 us | no; **0 ticks**; none; 5 us |
| `io.read_plain` (8 MB in 64 KB `ReadFile`s) | exact, measured | `lower_ran=yes`, 421 ticks | yes, **9** |
| `io.read_plain.data` | invariant | ok | same |
| `io.read_with_event` | exact | status 0, 65536 bytes, event set | same |
| `io.read_with_apc` (4 reads with a completion routine) | exact | all 4 routines run inside `NtReadFile`, before any wait; the alertable waits time out (`0x102`) | same |
| `io.apc_alertable_wait` | exact | the wait returns `0xc0` (`STATUS_USER_APC`); `rwa` | **returns 0; `aw`: the routine never runs** |
| `io.apc_plain_wait` | exact | `aw` | same |
| `io.apc_running` | exact | `awrs` | **`aws`** |
| `io.sleep_1ms` | measured | 200 ticks per 100 | 191 (the host's timer) |
| `io.sleep_0` | measured | 2 ticks per 10,000 | 2 |

### Boosts (`cases_boost.c`)

File I/O gives a boost of 1. Up to v10 the main thread's result lines were
such I/O, and the boost they left decided `wake.resume.above` and
`wake.create.above` (the `caller_noboost` cases give `atb` once the
caller's boost is gone). Since v11 the caller starts these cases at 8.

| Case | Kind | Hardware | Ours |
|---|---|---|---|
| `boost.after_wait` (a fresh thread's priority after each wait, base 8) | exact | a sleep 8, a thread's end 8, a resume 8, `KeSetEvent` increment 0 8 and 2 10, Win32 `SetEvent` 9 | same |
| `boost.decay`, `decay_shared` (a boost of 4, alone and with a thread at the base ready) | exact | 12, 11, 10, 9, 8 | same |
| `boost.decay.ticks` | measured | 14, 34, 54, 74: the first step 14 ticks after the wake, then every 20 | 15, 34, 54, 75 |
| `boost.decay_shared.ticks` | measured | 14, 34, 54, 91 | 15, 35, 54, 91 |
| `boost.resume.above` | exact | `atb`, caller 8 on base 8 | same |
| `boost.create.above` (lowering the base keeps a boost) | exact | `atb`, caller 7 on base 7 (no boost to keep) | same |
| `boost.resume.above.caller_noboost`, `create.above.caller_noboost` | exact | `atb` | same |
| `boost.dpc_set.level.inc1` | exact | `abtc`: the waiter at 9 runs at the lower | same |
| `boost.dpc_set.level.inc1.waiter_noboost`, `inc0` | exact | `abct`, caller 8 | same |
| `boost.set.level.inc0` | exact | `abt`, caller 8 | same |
| `boost.set.level.inc2` (from PASSIVE_LEVEL) | exact | `atb`: the waiter at 10 runs before the caller at 8 | same |
| `boost.set.level.inc2.waiter_noboost` | exact | `abt`, caller 8 | same |
| `boost.after_io` (a fresh thread after each kind of output) | exact | main 8; `WriteFile`, flush and `ReadFile` 9; `DbgPrint` and the screen 8 | same |

### The main thread's priority (`cases_prio.c`, v10)

Probes written for the eight cases where, up to v10, only the main
thread's priority differed. They run last. Each value is read into memory
first and printed afterwards. Before each call the thread spins until its
Priority is back at its base (`cleared`, my limit 300 ticks); `drop` is
the ticks until the boost the call gave wears off. Since v11 `prio.line.*`
reads a buffered line, which is no I/O.

What they showed, on the console and here alike: a write, a flush, a read
and the writes of a result line boost the main thread by 1; `DbgPrint`,
the screen, a join and sleeps do not. The boost wears off at the
quantum's end while the thread spins alone (console 7-17 ticks, ours
10-17). A base change moves Priority with it, a boost kept on top (12 on
8, 11 on 7, 14 on 10). The console charges a write and a flush 20 quantum
units and a read 10; the runtime does not keep `Quantum` in the guest
thread object. Opening the results file boosts the console's main thread
(`prio.main.opened` 9) and not ours.

| Case | Kind | Reads |
|---|---|---|
| `prio.main.entry`, `opened`, `begun`, `at_prio` | exact | the main thread's Priority, BasePriority, PriorityDecrement, DisableBoost and Saturation at entry, after the results file opens, after the begin line, and when these cases start |
| `prio.call.{write,flush,read,dbgprint,screen,line,join,sleep0,sleep1}` | exact | Priority before and after one call by the main thread; `line` is what a result line does, aimed at a probe file |
| the same, `.ticks` | measured | the call's ticks, `drop`, and the Quantum before and after |
| `prio.line.before`, `prio.line.after`, `.after.ticks` | exact, measured | the same around a real result line |
| `prio.base.main_boosted`, `main_plain` | exact | Priority/BasePriority after a write, then with the base lowered by one and set back; again once the boost has worn off |
| `prio.base.fresh_boosted` | exact | a fresh thread woken with increment 4 moves its own base: down one, back, up two, back |

## Findings

Found against expectations from the NT rules, before the hardware
reference existed.

**Open:**

| Finding | Cases |
|---|---|
| The read-write lock calls (`ExAcquireReadWriteLockShared`, `...Exclusive`, `ExReleaseReadWriteLock`) are stubs that return at once. A real one must also give up the CPU while it waits, a `kernel_cpu.c` change, so it is left for the user's word. | `lock.read_write` |
| `KeEnterCriticalRegion` and `KeLeaveCriticalRegion` are no-ops, so a suspend stops the thread inside the region; the hardware defers it to the region's end. | `lock.critical_region_suspend` |
| `NtQueueApcThread` and `KeInsertQueueApc` are stubs that return success; a queued routine never runs. | `io.apc_*` |
| A read's completion routine runs inside `NtReadFile`, before the caller waits. The hardware does the same, so it is not a difference; the runtime's deferred mode (`xbox_SetDeferredIoApc`) is off for this title. | `io.read_with_apc` |
| D3D's KickOff is short on the console with the GPU idle: the flush bit clears within 5 us, 1000 KickOffs take 4 ticks, and the thread below the spinner does not run meanwhile. A title's long spins on that bit here come from the flip hold, which leaves it set until the vblank. What the bit does while the console's GPU sits at a FLIP_STALL is not measured. | `io.kick_flush` |

**Settled:**

| Finding | Cases | Settled by |
|---|---|---|
| A higher-priority waiter did not preempt the thread that woke it (`abt`) | `wake.*.above` | now `atb`, as on the hardware, but for the boost cases above |
| Lowering yourself below a ready thread did not yield (`mnb`) | `who.lower_self` | now `mbn`, as on the hardware |
| Resuming lower threads let one run before the caller (`mcnb`) | `who.prio_on_suspended` | now `mncb`, as on the hardware |
| A zero-timeout wait gave the CPU to a same-priority thread (`atb`) | `wake.zero_timeout` | now `abt`, as on the hardware |
| Priority was not mirrored into the guest KTHREAD: `Priority`, `BasePriority` and `DisableBoost` read 0 | `who.priority_readback` | now as on the hardware |
| A running lower thread kept running while suspended: the suspend gave the CPU to its own target | `suspend.running_lower` | fixed in 847b2963 |
| No priority inheritance | `lock.inversion` | the hardware has none either |
| Spins, stalls and busy waits on the performance counter keep the CPU from a ready lower thread | `io.spin_on_vblank_word`, `io.stall_processor`, `io.counter_busy_wait` | the hardware does the same |
| An intermittent start stall: one worker of four never finished its first chunk (`one-6`, `-8`, `-12`, `-15`). The scheduler found a thread by its host handle's value; the title closes its watchdog's handle while that thread lives, and a worker whose new handle got the same value had its resume land on the watchdog. | `atomic.*` | fixed in 847b2963: threads are found by id |
| `popfd` did not restore the interrupt flag, so after `pushfd; cli; ...; popfd` no routine ran again | `irq.pushfd_cli_popfd`, `irq.after_popfd` | fixed in 1fd988b6 |
| The vertical blank started only at the first `KeSetTimer` (the title worked around it until v8), and `KeGetCurrentIrql` always returned 0 | `irq.*` | fixed in 626d08bb |
| A DPC queued at PASSIVE_LEVEL ran after the caller's next step (`ad`) | `irq.dpc_from_passive` | `da` since stage 4 |
| `KeTickCount` was `GetTickCount()`, which moves in 15-16 ms steps; on the console it moves at least three ticks in a 5 ms routine, and every case that times itself reads this clock (`boost.decay.ticks` read 16, 31, 47, 62 or 78) | `irq.clock_in_isr` | 1 ms steps since 626d08bb |
| `NtSignalAndWaitForSingleObjectEx` returned success without signalling, so the case hung | `wake.signal_and_wait` | implemented in 2e3e91c9 |
| `lock cmpxchg8b`, and `lock bts`/`btr` with a register bit, lifted to `RECOMP_UNIMPL`, a no-op | `atomic.lock.cmpxchg8b`, `atomic.lock.bts_btr` | lifted atomically since 8d5b98a2 |
| Not the same from run to run: `who.prio_on_waiting` (`mncb`, then `mnbc`) and `wake.signal_then_wait` (0, then `0x102`) in `one-10` and `one-12` | | both match the hardware in `one-35`; for what still varies, see above |

## Lifting notes

- **Jump tables:** clang dispatches a `switch` with
  `mov reg, [table + i*4]; jmp reg`. The translator lifts that as an
  indirect call and cannot resolve the case labels, so the title is built
  with `-fno-jump-tables`. A translator gap, left as it is: MSVC-built
  titles use `jmp [table + i*4]`.
- **Hand-written routines** are reached only through pointers and have no
  `push ebp` prologue: the lifting project seeds them by their common entry
  sequence (its `tools/asm_seeds.py`).
- **Instructions nxdk reaches:**

  | Instruction | Why | Lifted |
  |---|---|---|
  | `rdmsr` | reads the CPU multiplier to time the TSC | a no-op, so nxdk keeps its default frequency |
  | `rep bsf` | the `tzcnt` encoding, which the Pentium III runs as `bsf` | unimplemented, so nxdk's `FlsAlloc` (and `TlsAlloc` over it) returns a bad index and asserts: the TLS case uses compiler thread-locals instead |
  | `cli; hlt` | after a failed assert | the lifting project names the assert at the `hlt` and ends the run |

- **`DbgPrint`** writes only within the runtime's kernel log budget (200
  calls), so the recompiled run's record is `results.txt`.
- **`E:`** The title always makes its own `E:` link: the runtime reported
  `E:` as mounted with no link behind it, and the bare `E:\...` path then
  went to the host's own E: drive.

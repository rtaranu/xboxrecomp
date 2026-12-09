# One Guest CPU

> Part of the [Documentation Index](../INDEX.md)

> **Status:** stages 0 to 6 and 8 are done on branch `one-cpu` (local, not
> integrated); 7 is a plan. The one guest CPU is the only threading model:
> `RECOMP_CPU` and the switches it replaced are gone (stage 8). The text
> below the stages keeps the plan's words where they record what was
> decided and measured.

## The problem

The Xbox has one CPU. Titles and XDK libraries lean on that without saying
so, and the runtime runs each guest thread, each DPC and each interrupt
routine on whatever host thread and core is at hand. What the console gave
for free:

| | The console's guarantee | What breaks without it |
|---|---|---|
| 1 | One instruction is atomic: nothing runs between the read and the write of `inc [mem]` or `xchg [mem], reg` | lost updates in counters and flags |
| 2 | One thread runs at a time; another takes over only at a blocking call, the quantum's end, or when a higher-priority thread wakes | a worker's plain stores seen half done; two threads in one pool |
| 3 | A higher priority excludes: while a priority-15 thread is ready, nothing lower runs | locks built on "raise my priority" (CRI's) exclude nothing |
| 4 | At DISPATCH_LEVEL no thread switch and no DPC; an interrupt routine runs to its end with the interrupted code frozen | lock-free lists shared with a routine (D3D's patch list, DirectSound's voice lists) |
| 5 | A woken higher-priority thread runs before the waker's next instruction; suspend and resume are exact | lost wake-ups, a resume that lands before the suspend |

Each has been met by its own switch, for one pair of actors:

| Switch | Orders | Leaves open |
|---|---|---|
| `RECOMP_DISPATCH_GATE` (`kernel_hal.c`) | routines, DPCs and raised threads against each other | threads at PASSIVE_LEVEL beside all of them |
| `RECOMP_IRQ_EXCLUSIVE` (branch `fable`) | PASSIVE threads against routines and DPCs, by stopping the world | thread against thread; raised against PASSIVE threads |
| `RECOMP_GUEST_LOCK` (`kernel_guest_cpu.c`) | guest threads against each other, round robin | routines never take it; no priorities |
| `RECOMP_GUEST_CPUS` | pins guest threads to one core | narrows windows, closes none |

Three mechanisms with ordering rules between them (the gate holder never
parks, a DPC never takes the guest CPU, no hand-over at DISPATCH), and three
gaps outside all of them:

- `xchg [mem], reg` lifts to a plain load and store; `lock inc`, `dec`, `add`,
  `or` and `bts` lift to `RECOMP_UNIMPL`. Only `xadd` and `cmpxchg` are atomic.
- Priorities map to host priorities (`KeSetBasePriorityThread`) or to nothing
  (`KeSetPriorityThread`, `KeBoostPriorityThread`), so guarantee 3 is absent.
- `NtSuspendThread` is the host's `SuspendThread`, which stops a thread
  anywhere, inside the runtime's own locks included, and the thread bridge
  ignores `CreateSuspended`.

## Stage 0: what serialising would cost

A sampling profile of each title in play (`hostprof.py` in static-cling),
counting per thread the samples in generated code outside kernel calls and
waits: the time that would share one CPU.

| Title, part | Guest code, all threads | of it, spinning | of it, work | Two threads at once |
|---|---|---|---|---|
| Burnout 3, movies | 1.01 of a core | 0.54 | 0.47 | 1% of samples |
| Burnout 3, race | 0.69 | 0.41 | 0.28 | 1% |
| Halo, cutscene | 0.36 | 0.13 | 0.23 | 0% |
| Halo, gameplay | 0.28 | 0.08 | 0.20 | 0% |
| DOAX, movie | 1.47 | 1.00 | 0.47 | 45% |
| DOAX, match | 2.02 | 1.68 | 0.34 | 98% |

Earlier, Fable in its first village: the main thread about 19% of a core in
guest code, the workers 1 to 4%.

- **The work fits.** 0.2 to 0.5 of a core in every part measured.
- **The spinning is of two kinds.** D3D's KickOff sets the GPU's flush bit
  and loops until the GPU thread clears it; the paced GPU thread takes
  milliseconds where the hardware took microseconds. And DOAX's CRI
  middleware has a thread that only spins, created suspended on the console
  and running from the start here.
- **A round-robin lock would be wrong.** With `RECOMP_GUEST_LOCK` as it
  is, DOAX's spinner would take every other turn from the decoder. The
  scheduler needs priorities and real suspension, not only mutual exclusion.

## What the console's scheduler does

Read from a retail kernel (1.0.4627.1) running one title in xemu, through
its GDB stub: the processor block and every thread object, sampled with
the guest halted, then breakpoints on `KeSetEvent` and `KeResumeThread`
(150 calls). Structure layouts from nxdk's `xboxkrnl.h`. xemu runs the
kernel's own code, so the decisions are the console's; nothing here is a
wall-clock time.

Read directly:

- The clock ticks every millisecond (`KeTimeIncrement` 10,000).
- A title's process has base priority 8 and a thread quantum of 60 units.
  Threads sit at fixed priorities around the base: that title's ran at 6,
  8, 9 and 10, and a thread that asked for the highest ran at 15.
- Six of its seven threads have priority boosts disabled, and in every
  sample each thread's priority equalled its base priority.
- A suspended thread waits with the reason "suspended" and a suspend count
  of one; that title resumes and suspends one thread about 1,500 times a
  second.

Seen at the breakpoints:

- A woken thread is charged 10 quantum units. When that empties the
  quantum it is refilled to 60; with boosts disabled the priority does not
  change.
- A woken or resumed thread of lower priority than the running one becomes
  ready and does not run before the call returns (146 of 146).
- An event set at DISPATCH_LEVEL for a waiter of higher priority puts the
  waiter in standby as the processor's next thread; the caller goes on
  until the IRQL drops (3 of 3).

Inferred there, and since measured:

- A tick costs the running thread 3 units, so a quantum is 20 ms: every
  quantum read from a running thread was a multiple of 3.

Read from a run of the kernel_threads title (`conformance/kernel_threads`, below) on
the same kernel in xemu, 2026-12-06:

- Spinning threads of one priority take turns of 20 ticks, in a fixed order.
- A thread woken above the caller from PASSIVE_LEVEL (an event set or
  pulsed, a semaphore, a mutant, a critical section) runs before the
  caller's next instruction. Woken at the caller's priority or below, it
  does not.
- A thread that lowers its own priority below a ready thread loses the CPU
  inside the call.
- `NtYieldExecution` gives the CPU to a ready thread of lower priority; a
  sleep of zero does not.
- A wait with a zero timeout keeps the CPU.
- Nothing is done about priority inversion: a middle thread that spins
  keeps a lower lock holder off the CPU while a higher thread waits for
  the lock.
- A thread with boosts allowed, woken by `KeSetEvent` with an increment of
  2, runs at its base priority plus 2.
- A thread resumed or created one priority above the caller did not run
  before the caller's next step, while one resumed two above did. The
  title's v6 run (its `boost.*` cases) showed why: the caller carried a
  boost of 1 from earlier waits; with its boosts disabled and worn off,
  the thread one above ran first.
- Boosts, from the same run: a wake's increment raises a thread that
  allows boosts to its base plus the increment (Win32 `SetEvent` 1, a
  `KeSetEvent` its argument; a sleep, a thread's end and a resume 0). A
  boost wears off one step at each quantum's end. Lowering the base keeps
  the boost on top of it. An equal waiter boosted by 1 runs first when the
  IRQL drops; disabled or with increment 0 it does not.

## Design

One object, the guest CPU, owned by at most one host thread at a time. Only
its owner runs guest code. It replaces the gate, the guest lock and the stop
bit; its state is what the console's processor had:

- the owner, and each guest thread's state: running, ready, waiting,
  suspended;
- the IRQL, a field and no longer a lock;
- the pending interrupt lines and the DPC queue;
- the ready threads by priority.

### Threads

A guest thread stays a host thread. It runs guest code only while it owns
the CPU.

- **Kernel calls.** A call that does not block keeps the CPU: on the console
  nothing of equal or lower priority ran during it either. A call that can
  block (the waits, sleeps, file I/O, a self-suspend: the list
  `kernel_guest_cpu.c` already has) gives the CPU up for its length. A
  bridge that blocks without being on the list is caught: past a few
  milliseconds in a host call the owner is named in the log and the CPU is
  taken from it, so a missing entry costs latency and a log line, never a
  hang.
- **Priorities.** The thread's Xbox priority, kept by the runtime: the
  process base of 8 plus what the title asked for. The highest ready
  priority runs; equal priorities take turns by a 20 ms quantum, charged
  as the console charges it. A thread that becomes ready above the owner
  takes the CPU at the owner's next safe point below DISPATCH_LEVEL.
  Boosts as the kernel_threads title's console run showed them: a wake's increment
  over the base, one step off at each quantum's end.
- **Suspend and resume** are a count in the thread's state. A suspended
  thread is never handed the CPU; nobody is stopped in host code.
  `CreateSuspended` starts the count at one.
- **Safe points**, where the owner can hand over or take an interrupt: a
  loop back edge (code lifted with `--back-edge-yield`, one relaxed load of
  the word `RECOMP_BACK_EDGE` already reads), a kernel call's entry and
  return, a lower of the IRQL. The word is the existing
  `g_xbox_guest_cpu_preempt`, so generated code and `recomp_types.h` do not
  change.

### Interrupts and DPCs

Device models keep their own host threads: the GPU, the APU and the USB
controller ran beside the CPU on the console too.

- A device thread never runs a routine beside the owner. It posts the line
  and raises the attention word; the owner runs the routine at its next
  safe point, on a worker stack, as the gate's posted interrupts do now.
- With the CPU idle (every guest thread waiting), the poster takes the CPU
  without waiting, runs the routine and the DPCs it queued, and lets go.
- DPCs drain on the owner when the IRQL drops below DISPATCH_LEVEL, before
  any thread switch.
- A raise to DISPATCH_LEVEL takes no lock. It defers thread switches and
  DPCs until the lower; a raise to a device level also masks the lines at
  or below it.
- `cli` and `sti` lift to the interrupts-off pair, no longer to an
  unimplemented site.

Guarantees 2 to 5 then hold by construction, and guarantee 1 holds between
guest threads, routines and DPCs because only the owner runs guest code.

### Waits on a device

A guest loop that polls a device (KickOff's flush bit) holds the CPU while
it spins, as on the console, but for far longer here. On the console the
spin is short: the kernel_threads title's `io.kick_flush` (v9) saw the flush bit
clear within 53 us, 1000 KickOffs in 1 tick, and the thread below the
spinner did not run meanwhile. Here the flip hold keeps the bit set until
the vblank, and DOAX's main thread spun at KickOff for 7.9 s of every 10
while a lower thread waited up to 30 s. Answering the bit during the hold
only moved the spin to D3D's wait for pushbuffer room (8.5 s of 10), so the
wait cannot be moved into a blocking kernel call: both are guest loops
with no call in them.

As built (stage 5):

- **The translator finds poll loops.** One block that jumps back to its own
  start and only reads memory, does register arithmetic and compares: no
  store, call, `lock` or segment override, and the registers forming the
  address it reads unchanged inside. Its back edge is
  `RECOMP_POLL_EDGE(va, address)`. DOAX has 43.
- **A short list says which polls are device waits**: registers where our
  model is the slow party (`xbox_DevicePollName`): the PFB flush bit, and
  `DMA_GET` while a flip is held. Every other poll keeps strict priority,
  as the console showed for `io.spin_on_vblank_word`,
  `io.stall_processor` and `io.counter_busy_wait`: a title may poll a
  register for long on the console (the raster position), or poll inside a
  region it guards by raising its priority. The list grows only when a
  second title shows the need. Each poll loop is logged once with the
  address it reads and whether it is a device wait.
- **Under `one`, a device wait with a thread ready gives the CPU to the best
  ready thread, lower ones included**, until the device model's next change
  (`xbox_CpuDeviceEvent`: the flush bit cleared, `DMA_GET` moved) or 1 ms,
  and the owner takes it back by priority at that thread's next back edge
  or kernel call. Never raised, with interrupts off or holding the idle
  CPU. The `[CPU]` line counts device waits.
- **DOAX under `one`:** the longest CPU wait after boot fell from 30 s to
  18-25 ms, at 60 fps in game; about 110 device waits a second, 90-97 ms of
  them. Its wait for pushbuffer room (0x001EA158) reads a RAM copy of the
  read position (0x83E74000), not `DMA_GET`, so it is not on the list; it
  no longer shows among the spins with a thread ready.

### What a game adds

The toolkit gives the guarantees; a game repository states its exceptions.

| A game says | With | When |
|---|---|---|
| this host code blocks or runs long | `xbox_GuestHostCallEnter` / `Leave` | an override that sleeps, waits or loops outside generated code |
| this code runs with interrupts off | `xbox_GuestInterruptsOff` / `On` (what `cli` and `sti` lift to; branch `fable` has its own, see stage 4) | a hand-written replacement for a `cli` region |
| this loop waits on a device | an entry in the device-register list, toolkit-wide (no per-game list yet) | a device the model answers slowly that a second title polls |
| this thread or function may run beside the CPU | an off-CPU mark | only when a profile shows a title needs a second core; none of the measured ones does, so it is not built until one does |

Replacements written for one race (DOAX's CRI lock, Fable's first patch-list
handler) should become unnecessary. Each is retired only after its title
has been played without it.

### Not atomicity by lock prefix

Making every memory read-modify-write a locked host instruction would cover
guarantee 1 in parallel mode. It is not part of this design: one title's
generated code has about 18,500 plain add and subtract sites on memory
alone (a pattern count), and guarantee 1 follows from the single owner. `xchg` on memory and the
`lock`-prefixed forms are fixed on their own (stage 1) because they are
wrong in any mode; `cmpxchg8b` and `lock bts`/`btr`/`btc` with the bit in a
register followed once the kernel_threads title reached them (all in 8d5b98a2).

## Stages

Each stage is its own commits on a branch from `integration^`. Until
stage 8 the switch `RECOMP_CPU=one` was off by default until a title's play
session and an A/B at a fixed spot said otherwise, and `RECOMP_CPU=parallel`
was the old behaviour, kept until every title had moved.

1. **Fixes that are right in any mode.** The thread bridge honours
   `CreateSuspended`. `xchg` on memory and `lock`-prefixed arithmetic lift
   atomically. `cli` and `sti` lift to the interrupts-off pair. Games regen
   with `--back-edge-yield` (one full rebuild each; no measurable cost in
   the one title regenerated with it so far).
2. **The scheduler as plain logic.** One file with no threads in it:
   events in (ready, block, quantum, raise, lower, post, suspend, resume),
   decisions out (who owns the CPU, what runs next). Tested by feeding it
   event lists. No behaviour change.
3. **Threads on the CPU.** Ownership, blocking calls, priorities, quantum,
   suspend and resume. Routines and DPCs still go through the gate.
   Measured: frame rate and frame times against `parallel`, switches a
   second, the longest wait for the CPU, time ready threads spend behind
   device spins.
   Built in `kernel_cpu.c`, behind the `xbox_GuestCpu*` entry points the
   guest lock already had. A guest thread that signals an object waits for
   the threads it woke to come back from their host waits (at most 2 ms),
   so a higher one runs before the signaller goes on; a wait that does not
   block keeps the CPU. What it does not do yet: the quantum drains only
   while another thread is ready; a thread woken by a device thread, by a
   thread's end or out of a wait for all of several objects is ready when
   its host wait returns, not at the instruction that woke it; a boost
   reaches only the threads that came back from their host waits within
   the signaller's 2 ms; a routine a guest thread runs inside a kernel call
   for over 3 ms can lose the CPU under it. A game's hand-written code that blocks
   on the host outside a kernel call must say so
   (`xbox_GuestHostCallEnter` / `Leave`), or the thread it waits for never
   runs. The `[CPU]` log lines, every 600 vblanks, carry the measurements.
4. **Interrupts and DPCs on the CPU.** IRQL as CPU state, lines posted to
   the owner, idle delivery. The gate, the stop bit and DPCs-on-raise do
   nothing under `one`.
   Built in `kernel_cpu.c` on the scheduler's stage 2 model. The holder's
   level (every change goes through `irql_publish`) and its interrupt flag
   are the CPU's. A device model's `xbox_IrqPost` goes to the CPU: on an
   idle CPU the posting thread holds it and runs the routine, and the DPCs
   it queued; otherwise the owner runs it at its next safe point where the
   line's level is above the CPU's and IF is set, nesting by level. DPCs,
   timers' included, run where the level drops below DISPATCH_LEVEL: a
   DPC queued at PASSIVE_LEVEL before the queuing call returns. A device
   model's thread holding an idle CPU runs no DPC (one may wait on that
   thread); the timer thread takes the held CPU over for them.
   Right in both modes and done with it: `HalGetInterruptVector` gives the
   console's vector and IRQL (0x30 plus the bus level, 26 minus it; seen
   for level 3, assumed for the rest), routines run at their connect IRQL,
   `KeGetCurrentIrql` returns the level, the vblank starts at
   `KeConnectInterrupt`, and IF lives in the EFLAGS image: `cli`, `sti` and
   a `popfd` that changes it go through `xbox_GuestInterruptsOff` / `On`.
   Limits: every change of level takes the CPU's lock; a routine waits for
   the owner's next safe point as before (a loop without back-edge checks
   holds it off); a wake from a DPC on an idle holder carries no boost and
   no settle. To reconcile with branch `fable` at integration: its
   interrupts-off pair counts (`t_ints_off++`) and marks the thread for `RECOMP_IRQ_EXCLUSIVE`,
   and its lifter leaves `cli`/`sti` to `recomp_unimpl` (Fable's
   `fable_cli` lock). Here the pair is IF, one bit, and the lifter calls it,
   so after integration Fable's VM-code `cli`/`sti` reach the pair directly
   and bypass `fable_cli`; the `.cli` mark becomes "IF clear" under
   `parallel` with exclusivity, and does nothing under `one`. Retiring
   `fable_cli` needs a Fable play session.
5. **Device waits.** Built: poll loops found by the translator, a short
   list of slow device registers, and under `one` a device wait that lets
   lower threads run (see "Waits on a device").
6. **Titles move one at a time.** The default in a game's `main.c` after a
   played session; its one-off replacements retired after another.
   Done for all ten titles (2026-12-06), each on a game branch `one-cpu`
   that pins `one-cpu` and lifts with `--back-edge-yield` (static-cling
   c54264e), the default set after the user played it:

   | Title | Played | Frame rate | Longest CPU wait after boot | Game-side change |
   |---|---|---|---|---|
   | Fable | 33 min | 29-30, as with `RECOMP_IRQ_EXCLUSIVE` | 3.5 ms median, 82 max | `RECOMP_IRQ_EXCLUSIVE` and the `fable_cli` lock gone: `cli`/`sti` are IF |
   | DOAX | 4 min (and 10 min of my own, movies looping) | 60; movies 30 | 18-25 ms | CRI lock and about 130 overrides gone |
   | Halo | 7 min, a10, a30, a50 | 30 | under 20 ms | the throttle's host sleep gives the CPU up (`xbox_GuestHostCallEnter` / `Leave`) |
   | OutRun 2 | 8 min | 60 | 22-38 ms | none |
   | Burnout 3 | 11 min, races | 60 | under 3 ms | none |
   | MechAssault | a mission end and the restart | 30 (the game's interval 2) | 21 ms | none |
   | Splinter Cell | two level loads | 60 | 1-5 ms | none |
   | Burnout 1 | 9 min | 60 | 1-6 ms | none |
   | Burnout 2 | 5 min | 60 | under 2 ms | none |
   | Burnout Revenge | 3 min, menus and a race | 60; movies 30 | 8-15 ms | none |

   In every session `[IRQ]` counted no routine forced beside a thread and
   none ungated, and nothing crashed or froze. Each title's dips sat at
   loads with threads waiting well under a frame for the CPU. Three races
   the titles had worked around went with it: OutRun 2's CVM stream worker,
   which suspends itself on a busy read with nobody left to resume it, hung
   1 boot in 4-8 with threads in parallel and in 0 of 20 boots under `one`
   (the same exe with `parallel` hung at its first try); DOAX's CRI lock (a
   priority raise and a spinner) excludes as written; Fable's patch list
   (`tests/cpu_one`, case `patch_list`). Seen and not caused by it:
   OutRun 2's half-second hitch at a race start, the same with `parallel`.
   Fable runs on toolkit branch `fable-onecpu` (`one-cpu` plus four of the
   `fable` branch's commits, not `irq-exclusive`); the rest on `one-cpu`.
   The game branches and these toolkit branches are local, not pushed.
7. **Tools for real game bugs.** A log of every switch (who, where, why),
   and a seeded mode that switches at random safe points, so a schedule
   that breaks a title can be found and run again.
8. **Removal.** Done 2026-12-06 (user's call: one model, fewer paths to
   maintain), commit 2fa8b6ec. The history before the squash is local tag
   `one-cpu-unsquashed`.
   Local tag `one-cpu-two-models` (33a965aa) is the last tree with both
   models. Gone:
   - `RECOMP_CPU` (set, it prints one line and is ignored) and every
     `parallel` path;
   - `RECOMP_GUEST_CPUS`, and `RECOMP_GUEST_LOCK` with `_QUANTUM` and
     `_CPU_TRACE`;
   - `RECOMP_DISPATCH_GATE`, `RECOMP_DPC_ON_RAISE` and
     `RECOMP_IRQ_SAFE_POINTS`, `_FORCE`, `_MS`;
   - the APU and OHCI models' hold-offs on a raised IRQL and their direct
     ISR calls.

   The tests of those went with them (`kernel_guest_cpu`, `guest_cpu`,
   `irq_progress`, `irq_safe_points`). `dpc_order` now tests posting and
   DPC order on the one CPU. `kernel_create_suspended` and
   `kernel_thread_stack_cap` give the CPU up in their host sleeps, as a
   game's host waits must. `RECOMP_CS_MODE` (`single` and `guest`) and
   `RECOMP_WORKERS=inline` went after it (user's call): a critical section
   is always a host lock of its own, and a worker always its own thread.
   `kernel_cs_tryenter` tests that one mode. The ~50 Hz vblank tick went
   too (user's call): `RECOMP_VBLANK` is off (`0`, unset) or the 60 Hz
   schedule (any other value).
   Games drop their `RECOMP_CPU` default, and static-cling its
   `RECOMP_DISPATCH_GATE` one, on their `one-cpu` branches.

## Tests

Atomic and deterministic, one process each, as the suite requires.

- The scheduler's logic (stage 2): priority order, round robin, a wake
  above the owner, no switch at DISPATCH_LEVEL, a masked line, suspend
  counts, a resume that precedes the suspend.
- Each known race reduced to a test that fails under `parallel` and passes
  under `one`: D3D's patch list (`tests/cpu_one`, case `patch_list`; on
  branch `fable`, `tests/irq_exclusive`),
  DirectSound's voice list against its DPC, a priority-raise lock with a
  spinner, a worker that polls and then suspends itself, a counter two
  threads bump with `inc [mem]`.
- Since stage 8 those are plain regression tests of the only model; the
  gate and guest-lock tests are gone with the gate and the lock.

## The kernel_threads title

One homebrew XBE made with nxdk (an open toolchain, no XDK code), which is
ours to commit and to run anywhere. The same XBE runs on the console's own
kernel (xemu, or hardware) and through the recompiler (under `one` and,
until stage 8, `parallel`). The host tests above check the runtime's logic with stand-in
guest code; this checks lifted guest code against the real kernel's
answers, which no host test can.

**Built in part (2026-12-06).** The source is `conformance/kernel_threads/`; its
README has the build and run commands, every case's result under `one`,
the last `parallel` numbers, and the findings. Written: the atomics, who runs, wakes,
suspend and resume, locks, interrupt level / DPCs / the vertical blank,
and device waits / blocking calls / APCs. Not written yet: thread
lifecycle, the all-at-once case, and from the tables below the kernel's
interlocked exports, the 64-bit torn write, the wake-cost measurement and
an interrupt routine's own level. It has not run on the console's kernel,
so no exact or measured line has a reference yet. The recompiled runs come
from a local lifting project laid out as a game (Pressure Cooker, not in
this repository). The tables below are the plan; where a case differs from
its row, the README says how.

### How a case reports

Each case prints one line, and the three runs are compared line by line.
No case depends on wall-clock time.

| Kind | The line holds | Compared |
|---|---|---|
| exact | an ordered trace of who ran (a sequence number taken at each step) | must equal the console's |
| invariant | a total or a check of shared data after N rounds | must equal the value the code computes for itself |
| measured | a count in clock ticks (a turn's length, a wake's delay) | within a range around the console's |

A watchdog thread at the highest priority prints each case's progress once
a second, so a hang names its case and a starved thread shows as a counter
that stopped. Expected results come from the console run (since
2026-12-08 a real Xbox, `console-hw-5101.txt`; before, xemu), not from this
document: where the rules read so far say what should happen the table
says so, and elsewhere the console run is the answer.

### One instruction is atomic (guarantee 1)

Written in assembly, so the instruction forms are the ones titles have and
not what nxdk's compiler happens to pick.

| Case | Checks |
|---|---|
| threads of one priority bump a shared word with `inc`, `dec`, `add`, `sub`, `or`, `and`, `xor`, `bts`, `btr` on memory, no lock | exact totals |
| the same with the `lock` prefix, `xchg` on memory, `xadd`, `cmpxchg`, `cmpxchg8b` | exact totals; a hand-made spin lock on `xchg` excludes |
| the same words bumped by a thread and a DPC, and by a thread and an interrupt routine | exact totals |
| the kernel's interlocked exports (increment, decrement, exchange, compare-exchange, add, the list push and pop) | exact totals, no lost or doubled list entry |
| a 64-bit counter written as two 32-bit stores by one thread and read by another | counted, not required: it tears on the console too at a quantum's end; shows the rate under each mode |

### Who runs (guarantees 2 and 3)

| Case | Checks |
|---|---|
| a low-priority thread counts while a higher one spins with no kernel call | the low count stays 0 for the whole spin |
| a lock made of "raise my priority, touch the data, lower it" (the CRI middleware's kind), with contenders and one thread that only spins | the data's invariant; nobody is inside with another |
| a thread lowers its own priority below a ready thread | exact: the other runs before the call returns |
| a thread raises a ready thread above itself | exact: it runs before the call returns |
| a priority set on a waiting thread and on a suspended thread | exact: order at the wake |
| `KeSetBasePriorityThread`, `KeSetPriorityThread`, `KeBoostPriorityThread`, and the Win32 calls over them, read back | the priority the kernel reports after each |
| two and three spinning threads of one priority | measured: each turn's length in ticks (20 ms inferred), the order of the turns |
| a thread woken many times in one quantum | measured: what each wake costs it (10 units read) |
| a yield and a sleep of zero with a thread ready above, level with and below | exact: who runs next |
| a thread with boosts allowed woken from a wait | the priority it runs at and for how long (an open question above) |

### Wakes (guarantee 5)

For each way of making a thread ready, a waiter above, level with and below
the caller, from PASSIVE_LEVEL and from DISPATCH_LEVEL.

| Case | Checks |
|---|---|
| set event (auto and manual reset), pulse event, release semaphore, release mutant, leave critical section, resume thread, create thread, a timer expiring, a thread ending with a waiter on its handle | exact: whether the woken thread runs before the caller's next step (below: never, read; above from DISPATCH: at the lower, read; above from PASSIVE: an open question) |
| several waiters on one object | exact: which wakes first, by priority or by arrival |
| wait for any and wait for all of several objects | exact: the index returned, the objects consumed |
| signal one object and wait on another in one call | exact: no step of another thread between the two |
| a wait with a zero timeout, and one with a timeout that expires | exact for zero (the caller keeps the CPU); measured for the timeout |
| an event set before the wait begins, and set between a thread's check and its wait | the wake is not lost |

### Suspend and resume

| Case | Checks |
|---|---|
| counts: suspend twice, resume three times; the value each call returns | exact |
| resume before the suspend it was meant for | exact |
| a thread created suspended | it runs no instruction before its resume |
| suspend of a running lower thread, of a ready thread, of a waiting thread whose wait ends while it is suspended, of oneself | exact: when each runs again |
| a worker that polls a flag and suspends itself, resumed by a feeder thousands of times a second (one title does this 1,500 times a second) | every item handled, none twice, no stall |
| a thread suspended while it owns a critical section or a mutant | the other waiters stay blocked and go on after the resume |

### Locks and other objects

| Case | Checks |
|---|---|
| critical section: contention among many threads at mixed priorities, recursion, try-enter, the order waiters get it | invariant, and exact for the order |
| mutant: recursion, release by a thread that does not own it, the owner ending while it holds it | the status each call returns |
| semaphore: counts to the limit and past it | the status and the count returned |
| a lower thread holds a lock a higher one wants while a middle one spins | whether the holder ever runs: what the console does about inversion |
| `KeRaiseIrqlToDpcLevel` and `KfLowerIrql` used as a lock around a list a DPC also walks (the XDK libraries' kind) | the list's invariant |
| `cli` and `sti`, and `pushfd` / `cli` / `popfd` nested, around data an interrupt routine also writes | the invariant; the flag restored as it was |
| `KeSynchronizeExecution` against the routine it names | the invariant |
| the kernel's read-write lock and critical region calls | invariant: readers together, a writer alone |
| thread-local slots under churn | each thread reads back its own values |

### Interrupt level, DPCs and interrupts (guarantee 4)

The interrupt is a real one: the GPU's vertical blank, connected with
`KeConnectInterrupt` as nxdk's own graphics library does.

| Case | Checks |
|---|---|
| a higher thread made ready while the caller is at DISPATCH_LEVEL | exact: it runs at the lower and not before (read) |
| a DPC queued from PASSIVE_LEVEL, from DISPATCH_LEVEL, from a DPC and from an interrupt routine | exact: where it runs against the caller's next step; first in, first out |
| a DPC queued twice before it runs; removed before it runs | the value each call returns, one run or none |
| a one-shot and a periodic timer with a DPC; a cancel that races its expiry | counts, and no run after a cancel that returned "was queued" |
| routine, then DPC, then event, then thread, once per vertical blank | every counter equal at the end; the thread never ahead of its DPC |
| a list shared lock-free by a thread at DISPATCH_LEVEL and an interrupt routine (D3D's patch list is this) | the list's invariant |
| a loop with no kernel call that waits for a word the routine sets | it ends: the routine is delivered at a back edge |
| an interrupt routine's own level: a second line raised while the first runs | exact: nesting by level |

### Waits on a device, and blocking calls

| Case | Checks |
|---|---|
| a thread spins on a word a device-driven routine sets each frame while lower threads are ready (KickOff's shape) | measured: how long the lower threads wait behind the spin, against the console |
| `KeStallExecutionProcessor` and a busy wait on the performance counter with a thread ready | measured: the same |
| file reads and writes, synchronous, and overlapped with an event, with a completion routine in an alertable wait | other threads run for the length of the call; each completion arrives once |
| APCs: queued to a thread in an alertable wait, in a plain wait, and running | exact: when the routine runs |
| a sleep of 1 ms in a loop, and of 0 | measured: ticks per round |

### Thread lifecycle

| Case | Checks |
|---|---|
| create and end threads in a loop, well past the scheduler's table size in total | no slot leaks; every handle wait returns |
| a thread ends as the CPU's owner, at raised priority, with a suspend pending | the next thread runs |
| a thread ends inside a critical section | what the waiters get |
| coroutines that switch stacks on one thread (written by hand if nxdk has no fiber calls) | each resumes where it left; an open question above |

### All at once

The last case runs every piece above together for some minutes: a seeded
generator picks actions (create, set priority, suspend, wake, raise, queue
a DPC, block in a read), and each piece keeps checking its own invariant.
It is the case meant for stage 7's random switching: the same seed, a
different schedule, the same expected lines.

### What it does not cover

- XDK library code. D3D's KickOff and DirectSound's voice lists are in
  titles only; the cases here copy their shape, not their code.
- Code as MSVC wrote it. nxdk builds with another compiler, so only the
  assembly cases pin an instruction form.
- A title's own timing. A title is still played before its default
  changes.

The first run through the recompiler will also list kernel calls the
runtime does not have yet; each is added or the case is marked as waiting
for it.

## Risks

- **A long host call that holds the CPU.** The catch above bounds it; the
  log names the ordinal or the hook to mark.
- **A loop with no back edge.** Hand-written C in a game repository never
  reaches a safe point. An interrupt waits until it does, and after a
  second the log names the thread that holds the CPU (`[CPU] thread ...
  has been ready for 1 s`). Nothing runs beside it.
- **Interrupt latency.** A routine waits for the owner's next back edge or
  kernel call. Under `RECOMP_IRQ_EXCLUSIVE` one title measured 0.2 to 0.5
  microseconds on average and 101 at the longest.
- **A title that needs more than one core.** None measured; the off-CPU
  mark is the answer if one turns up.
- **Timing that changes.** Threads that ran side by side now take turns,
  so a title can reach states it did not reach before in either direction.
  Each title is played before its default changes.
- **Two models in the tree:** gone with stage 8.

## Open questions

- Boosts: the scheduler models what the xemu runs showed (stage 3; the
  hardware run differs in eight cases, see the kernel_threads title's README;
  `kernel_sched.c`). Not observed, and assumed from NT: the increments of a
  semaphore, a mutant, a critical section release and `NtPulseEvent` (1),
  that a wait with increment 0 leaves a boost alone, and that a boost loses
  a step when a wake's charge empties the quantum. Read (v7): file reads,
  writes and flushes boost the caller by 1, which is where a thread that
  writes files carries its boost from. Not matched: at which step such a
  boost has worn off, which depends on where the thread is in its quantum
  (the kernel_threads title's README). Not known: which threads each title leaves
  boosts on for.
- Whether the idle-time delivery should stay on the posting device thread
  or move to one interrupt thread, so that no device thread ever runs guest
  code.
- Whether trapped device accesses that wait (a serviced MMIO fault that
  sleeps for an acknowledgement) give the CPU up for the wait.
- Fibers: a title's coroutines share their host thread's state, as under
  `RECOMP_IRQ_EXCLUSIVE`. DOAX's fibers played under `one` (stage 6) with
  no problem seen; nothing tests them directly.

## Not chosen

- **Finishing the three mechanisms** (interrupt exclusivity for raised
  threads too, on by default, plus region marks in games). Faster in
  principle, but thread-against-thread races still have to be found one at
  a time, and stage 0 found no title that uses the parallelism it keeps.
- **One host thread with guest threads as fibers.** Fully deterministic,
  but every register is a thread-local variable and a switch would copy
  them all, and blocking kernel calls would need their own host threads
  anyway.
- **Pinning to one host core.** The host still preempts between any two
  instructions.

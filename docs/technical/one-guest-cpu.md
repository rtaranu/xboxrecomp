# One Guest CPU

> Part of the [Documentation Index](../INDEX.md)

Every guest thread, DPC and interrupt routine runs on one virtual CPU, as
on the console. Only the host thread that owns the CPU runs guest code.
This is the toolkit's only threading model. The code is
`src/kernel/kernel_cpu.c` (the CPU), `kernel_sched.c` (the scheduler's
decisions, no threads) and `kernel_guest_cpu.c` (blocking calls, poll
loops).

## Why

Titles and XDK libraries rely on the console's single CPU without saying
so. What it guarantees, and what breaks without it:

| | The console's guarantee | What breaks without it |
|---|---|---|
| 1 | One instruction is atomic: nothing runs between the read and the write of `inc [mem]` or `xchg [mem], reg` | lost updates in counters and flags |
| 2 | One thread runs at a time; another takes over only at a blocking call, the quantum's end, or when a higher-priority thread wakes | a worker's plain stores seen half done; two threads in one pool |
| 3 | A higher priority excludes: while a priority-15 thread is ready, nothing lower runs | locks built on "raise my priority" (CRI's) exclude nothing |
| 4 | At DISPATCH_LEVEL no thread switch and no DPC; an interrupt routine runs to its end with the interrupted code frozen | lock-free lists shared with a routine (D3D's patch list, DirectSound's voice lists) |
| 5 | A woken higher-priority thread runs before the waker's next instruction; suspend and resume are exact | lost wake-ups, a resume that lands before the suspend |

One CPU is enough: a profile of Burnout 3, Halo and DOAX in play found 0.2
to 0.5 of a core of real work in guest code. The rest was spinning, mostly
D3D's KickOff waiting for the GPU thread, which "Waits on a device"
handles.

## How it works

The guest CPU is one object, owned by at most one host thread at a time.
Its state is what the console's processor had:

- the owner, and each guest thread's state: running, ready, waiting,
  suspended;
- the IRQL and the interrupt flag (IF);
- the pending interrupt lines and the DPC queue;
- the ready threads by priority.

### Threads

A guest thread is a host thread that runs guest code only while it owns
the CPU.

- **Kernel calls.** A call that does not block keeps the CPU, as on the
  console; so does a wait that is satisfied at once or has a zero timeout.
  A call that can block (waits, sleeps, file I/O, a self-suspend: the list
  in `kernel_guest_cpu.c`) gives the CPU up for its length. A blocking
  bridge missing from the list is caught: after 3 ms in one kernel call
  (`CPU_TAKE_MS`) the owner is named in the log and the CPU is taken from
  it, so a missing entry costs latency and a log line, never a hang.
- **Priorities.** Each thread's Xbox priority, kept by the runtime: the
  process base of 8 plus what the title asked for. The highest ready
  priority runs; equal priorities take turns by a 20 ms quantum. A thread
  that becomes ready above the owner takes the CPU at the owner's next safe
  point below DISPATCH_LEVEL.
- **Boosts.** A wake's increment raises a thread that allows boosts above
  its base; the boost wears off one step at each quantum's end.
- **Wakes.** A guest thread that signals an object waits (at most 2 ms,
  `RECOMP_CPU_SETTLE_MS`) for the threads it woke to come back from their
  host waits, so a higher one runs before the signaller goes on.
- **Suspend and resume** are a count in the thread's state. A suspended
  thread is never handed the CPU, and nobody is stopped in host code.
  `CreateSuspended` starts the count at one.
- **Safe points**, where the owner can hand over or take an interrupt: a
  loop back edge (code lifted with `--back-edge-yield`: one relaxed load of
  `g_xbox_guest_cpu_preempt`), a kernel call's entry and return, a lower
  of the IRQL, and an `sti`.

### Interrupts and DPCs

Device models keep their own host threads, as the GPU, the APU and the USB
controller ran beside the CPU on the console.

- A device model's `xbox_IrqPost` never runs a routine beside the owner. It
  posts the line; the owner runs the routine at its next safe point where
  the line's level is above the CPU's and IF is set, on a worker stack,
  nesting by level.
- On an idle CPU (every guest thread waiting) the posting thread takes the
  CPU, runs the routine and the DPCs it queued, and lets go. A device
  thread holding the idle CPU runs no DPC (one may wait on that thread);
  the timer thread takes the held CPU over for them.
- DPCs, timers' included, run where the level drops below DISPATCH_LEVEL,
  before any thread switch. A DPC queued at PASSIVE_LEVEL runs before the
  queuing call returns.
- A raise to DISPATCH_LEVEL takes no lock: it defers thread switches and
  DPCs until the lower. A raise to a device level also masks the lines at
  or below it. Every change of level goes through `irql_publish`.
- IF lives in the guest's EFLAGS image. `cli`, `sti`, and a `popfd` that
  changes IF, go through `xbox_GuestInterruptsOff` / `On`.
- `HalGetInterruptVector` gives the console's vector and IRQL: 0x30 plus
  the bus level, and 26 minus it (seen for level 3, assumed for the rest).
  Routines run at their connect IRQL, and the vblank starts at
  `KeConnectInterrupt`.

Guarantees 2 to 5 hold by construction, and guarantee 1 holds between guest
threads, routines and DPCs because only the owner runs guest code. `xchg`
on memory and the `lock`-prefixed forms (`cmpxchg8b` and `lock
bts`/`btr`/`btc` with a register bit included) also lift to atomic host
instructions.

### Waits on a device

A guest loop that polls a device holds the CPU while it spins, as on the
console. On the console such a spin is short: the kernel_threads title's
`io.kick_flush` sees D3D's flush bit clear within 5 us. Here a device model
may answer late (the flip hold keeps the flush bit set until the vblank),
and a spinner above a ready thread would starve it for that long.

- **The translator finds poll loops:** one block that jumps back to its own
  start and only reads memory, does register arithmetic and compares (no
  store, call, `lock` or segment override), with the registers that form
  the address it reads unchanged inside. Its back edge is
  `RECOMP_POLL_EDGE(va, address)`.
- **A short list says which polls are device waits** (`xbox_DevicePollName`):
  registers where our model is the slow party, the PFB flush bit and
  `DMA_GET` while a flip is held. Every other poll keeps strict priority, as
  on the console (`io.spin_on_vblank_word`, `io.stall_processor`,
  `io.counter_busy_wait`): a title may poll for long on the console (the
  raster position), or inside a region it guards by raising its priority.
  Each poll loop is logged once, with its address and whether it is a
  device wait.
- **A device wait with a thread ready gives the CPU to the best ready
  thread, lower ones included,** until the device model's next change
  (`xbox_CpuDeviceEvent`: the flush bit cleared, `DMA_GET` moved) or 1 ms.
  The owner takes it back by priority at that thread's next back edge or
  kernel call. Never when raised, with interrupts off, or while holding the
  idle CPU.

A wait that reads a RAM copy of a register (DOAX's wait for pushbuffer
room reads a copy of the read position) is not a device wait and keeps
strict priority.

### The console behaviour it copies

Most rules come from the kernel_threads title on a real Xbox (kernel
1.0.5101.1); the Source column names the case. Four come from reading a
retail kernel's own structures and breakpoints while it ran a commercial
title (1.0.4627.1, through an emulator's debugger), which no title case
measures.

| Rule | Source |
|---|---|
| The clock ticks every millisecond (`KeTimeIncrement` 10,000). | kernel read |
| A title's process has base priority 8 and a quantum of 60 units; a tick costs the running thread 3, and a wake charges the woken thread 10. An emptied quantum is refilled to 60. | kernel read |
| Threads sit at fixed priorities around the base; in the title read, six of seven had boosts disabled. | kernel read |
| An event set at DISPATCH_LEVEL for a higher waiter puts the waiter in standby as the next thread. | kernel read |
| Spinning threads of one priority take turns of 20 ticks (20 ms), in a fixed order. | `who.turns_two`, `turns_three` |
| A thread woken at or below the caller's priority becomes ready and does not run before the call returns. | `wake.*.level`, `wake.*.below` |
| A thread woken or resumed above the caller from PASSIVE_LEVEL (an event set or pulsed, a semaphore, a mutant, a critical section, a resume, a new thread) runs before the caller's next instruction. "Above" is against the caller's current priority, its boost included. | `wake.*.above`, `boost.*.above` and their `caller_noboost` |
| Woken above the caller at DISPATCH_LEVEL, it runs when the IRQL drops, before the caller goes on. | `wake.dpc_*.above` |
| An event set at DISPATCH_LEVEL with increment 1 puts a level waiter that allows boosts first when the IRQL drops; with its boosts disabled, or increment 0, it does not. | `boost.dpc_set.level.*` |
| A thread that lowers its own priority below a ready thread loses the CPU inside the call. | `who.lower_self` |
| `NtYieldExecution` gives the CPU to a ready thread of lower priority; a sleep of zero does not. | `who.yield_below`, `who.sleep0_below` |
| A wait with a zero timeout keeps the CPU. | `wake.zero_timeout` |
| Nothing is done about priority inversion. | `lock.inversion` |
| A wake's increment raises a thread that allows boosts to its base plus the increment: Win32 `SetEvent` 1, `KeSetEvent` its argument; a sleep, a thread's end and a resume 0. File reads, writes and flushes boost the caller by 1. | `boost.after_wait`, `boost.after_io` |
| A boost wears off one step at each quantum's end, the first 14 ticks after the wake; a base change keeps it on top. | `boost.decay`, `prio.base.*` |

The title's README lists every case and where the runtime still differs
from the hardware.

## Known limits

| Limit | Effect | Where to look |
|---|---|---|
| The quantum drains only while another thread is ready or the owner carries a boost; a wait charges it 10 units where the console charges a file write or flush 20. `Quantum` is not kept in the guest thread object. | `prio.call.*.ticks` | `kernel_cpu.c` |
| A thread woken by a device thread, by a thread's end, or out of a wait for all of several objects is ready when its host wait returns, not at the instruction that woke it. At a thread's end, a waiter above every ready thread has the idle CPU kept for it, up to the 2 ms limit (`[CPU]` counts these holds and the ones in vain); a wait for all of several objects gets no hold. | latency | `kernel_cpu.c` |
| A boost reaches only the threads that came back from their host waits within the signaller's 2 ms; a wake from a DPC on an idle holder carries no boost. | | `kernel_cpu.c` |
| A signal whose waiter does not wake (a lost pulse, a wait that timed out at that moment) costs the signaller the full 2 ms. | latency | `kernel_cpu.c` |
| Opening or creating a file does not boost the caller; on the console something in opening the title's results file boosts it by 1 (which call is not known yet). | `prio.main.opened`, `begun` | `kernel_cpu.c` (`io_boosts`) |
| A routine a guest thread runs inside a kernel call for over 3 ms can lose the CPU under it. | | `kernel_cpu.c` |
| Every change of level takes the CPU's lock. | cost only | `kernel_hal.c` |
| A routine waits for the owner's next safe point. A loop with no back edge (hand-written C in a game) holds it off; after a second the log names the thread (`[CPU] thread ... has been ready for 1 s`). | interrupt latency | the game's code |
| A long host call holds the CPU until the catch takes it (3 ms). | latency; the log names the ordinal or hook to mark | `kernel_guest_cpu.c` (the list), `kernel_cpu.c` (the catch) |
| The read-write lock calls are stubs; a real one must give up the CPU while it waits. | `lock.read_write` | `kernel_bridge.c`, `kernel_cpu.c` |
| `KeEnterCriticalRegion` / `KeLeaveCriticalRegion` are no-ops, so a suspend stops a thread inside the region. | `lock.critical_region_suspend` | `kernel_bridge.c` |
| `NtQueueApcThread` and `KeInsertQueueApc` are stubs: a queued routine never runs. A file read's completion routine does run, inside the read as on the console. | `io.apc_alertable_wait`, `io.apc_running` | `kernel_bridge.c` |
| Fibers share their host thread's state. DOAX's played without a problem seen; nothing tests them. | | |

## Writing game code

The toolkit gives the guarantees; a game repository states its exceptions.

| A game says | With | When |
|---|---|---|
| this host code blocks or runs long | `xbox_GuestHostCallEnter` / `Leave` | an override that sleeps, waits or loops outside generated code. Without it the thread it waits for never runs. |
| this code runs with interrupts off | `xbox_GuestInterruptsOff` / `On` (what `cli` and `sti` lift to) | a hand-written replacement for a `cli` region |
| this loop waits on a device | an entry in the toolkit-wide device-register list | a device the model answers slowly that a second title polls |
| this thread may run beside the CPU | an off-CPU mark (not built) | only if a profile shows a title needs a second core; none measured does |

Games lift with `--back-edge-yield` (static-cling's `BACK_EDGE_YIELD`).
Current game-side changes: Halo's frame throttle gives the CPU up in its
host sleep. Race workarounds the one CPU made unnecessary, and which are
gone: DOAX's CRI lock and about 130 overrides, Fable's `fable_cli` lock and
`RECOMP_IRQ_EXCLUSIVE`. It also fixed a race no title had worked around:
OutRun 2's CVM stream worker suspends itself on a busy read, and with
threads in parallel it was sometimes left with nobody to resume it (1 boot
in 4-8 hung). A new workaround of that kind should not be needed;
if one seems to be, look for a missing guarantee first.

The `[CPU]` log line, every 600 vblanks, gives switches a second, the
longest wait for the CPU, the time ready threads spent behind device spins,
and the count of device waits.

## Testing

- **Host tests,** atomic and deterministic, one process each:
  `tests/kernel_sched` (the scheduler's logic: priority order, round robin,
  a wake above the owner, no switch at DISPATCH_LEVEL, a masked line,
  suspend counts, a resume before its suspend), `tests/cpu_one` (the CPU
  itself: wakes below and above, suspend, unlocked increments from four
  threads, the quantum, an owner stuck in a host call losing the CPU, a
  routine inside a blocking call, a spinner suspended, early and stale
  thread handles, a device poll, D3D's patch list), `dpc_order`,
  `kernel_cs_tryenter`, `kernel_create_suspended`,
  `kernel_thread_stack_cap`.
- **The kernel_threads title** checks lifted guest code against the real
  kernel, which no host test can. Its cases also cover the other races
  titles have: a priority-raise lock with a spinner
  (`who.raise_priority_lock`) and a lock-free list shared with an interrupt
  routine (`irq.isr_list`).

### The kernel_threads title

One homebrew XBE made with nxdk (no XDK code), in
`conformance/kernel_threads/`. The same XBE runs on the console and
through the recompiler, and `compare.py` compares the runs line by line.
The reference is a real Xbox (`console-hw-v11.txt`); the runtime matches
it in 162 of the 168 scheduling cases and 17 of the 28 `prio.*` probes.
Since v11 the title keeps its result lines in memory until the end:
writing them as it went boosted the main thread, and on the console
drawing a line took long enough to wear that boost off, so cases depended
on the CPU's speed. The README has the build and run commands, every
case's result, and the open findings. The recompiled runs come from
Pressure Cooker, a local lifting project laid out as a game.

| Kind | The line holds | Compared |
|---|---|---|
| exact | an ordered trace of who ran | must equal the console's |
| invariant | a total or a check of shared data after N rounds | must equal the value the code computes for itself |
| measured | a count in clock ticks | within a range around the console's |

No case depends on wall-clock time. A watchdog thread at the highest
priority prints each case's progress once a second, so a hang names its
case.

| Group | Guarantee | Source | Exact | Measured | Invariant |
|---|---|---|---|---|---|
| Atomics, in assembly so the instruction forms are the ones titles have | 1 | `cases_atomic.c`, `atomic_ops.s` | | | 20 |
| Who runs | 2, 3 | `cases_who.c` | 10 | 2 | 2 |
| Wakes, the waiter above, level with and below, from PASSIVE_LEVEL and DISPATCH_LEVEL | 5 | `cases_wake.c` | 51 | 1 | |
| Suspend and resume | 5 | `cases_suspend.c` | 9 | | 1 |
| Locks and other objects | 2 to 4 | `cases_lock.c` | 7 | | 3 |
| Interrupt level, DPCs and interrupts, on the GPU's real vertical blank | 4 | `cases_irq.c` | 17 | 2 | 7 |
| Device waits, blocking calls and APCs | 2, 3 | `cases_io.c` | 11 | 8 | 1 |
| Boosts | 3, 5 | `cases_boost.c` | 14 | 2 | |
| The main thread's own priority around each call (probes) | 3, 5 | `cases_prio.c` | 18 | 10 | |
| **All** | | | **137** | **25** | **34** |

It does not cover XDK library code (the cases copy the shape of KickOff and
DirectSound's lists, not their code), code as MSVC writes it (only the
assembly cases pin an instruction form), or a title's own timing.

## Missing features and open questions

**Not built:**

- **A switch log and a seeded scheduler:** a log of every switch (who,
  where, why), and a mode that switches at random safe points, so a
  schedule that breaks a title can be found and replayed.
- **Cases not written yet:**

  | Case | Checks |
  |---|---|
  | the kernel's interlocked exports (increment, decrement, exchange, compare-exchange, add, the list push and pop) | exact totals, no lost or doubled list entry |
  | a 64-bit counter written as two 32-bit stores and read by another thread | counted, not required: it tears on the console too |
  | a thread woken many times in one quantum | measured: what each wake costs it (10 units read) |
  | a second interrupt line raised while a routine runs | exact: nesting by level |
  | create and end threads in a loop, past the scheduler's table size | no slot leaks; every handle wait returns |
  | a thread ends as the CPU's owner, at raised priority, with a suspend pending | the next thread runs |
  | a thread ends inside a critical section | what the waiters get |
  | coroutines that switch stacks on one thread | each resumes where it left |
  | all at once: a seeded generator picks actions for some minutes | each piece keeps its invariant; with the seeded scheduler, the same seed gives the same lines |

**Open questions:**

- **Boosts not observed,** assumed from NT: the increments of a semaphore, a
  mutant, a critical section release and `NtPulseEvent` (1); that a wait
  with increment 0 leaves a boost alone; that a boost loses a step when a
  wake's charge empties the quantum. Not known: which threads each title
  leaves boosts on for.
- Whether delivery on an idle CPU should move from the posting device
  thread to one interrupt thread, so that no device thread runs guest code.
- Whether trapped device accesses that wait (a serviced MMIO fault that
  sleeps for an acknowledgement) should give the CPU up for the wait.

## Decisions

| Not chosen | Why |
|---|---|
| Threads in parallel, with one switch per pair of actors (`RECOMP_DISPATCH_GATE`, `RECOMP_IRQ_EXCLUSIVE`, `RECOMP_GUEST_LOCK`, `RECOMP_GUEST_CPUS`), the design before this one | each ordered one pair and left the others open, they needed ordering rules between them, and thread-against-thread races had to be found one at a time. No title measured uses the parallelism. |
| A round-robin guest lock | DOAX's spinner would take every other turn from its decoder: titles need priorities and real suspension, not only mutual exclusion |
| Atomicity by lock prefix on every read-modify-write | one title has about 18,500 plain add and subtract sites on memory; guarantee 1 follows from the single owner |
| One host thread, with guest threads as fibers | every register becomes a thread-local a switch must copy, and blocking kernel calls would need their own host threads anyway |
| Pinning to one host core | the host still preempts between any two instructions |

## Removed switches

`RECOMP_CPU`, if set, prints one line and is ignored.

| Removed | Now |
|---|---|
| `RECOMP_CPU` (`one`, `parallel`) | always one CPU |
| `RECOMP_GUEST_CPUS`; `RECOMP_GUEST_LOCK` with `_QUANTUM` and `_CPU_TRACE` | the CPU's scheduler |
| `RECOMP_DISPATCH_GATE`, `RECOMP_DPC_ON_RAISE`; `RECOMP_IRQ_SAFE_POINTS` with `_FORCE` and `_MS`; `RECOMP_IRQ_EXCLUSIVE` (branch `fable`) | interrupts and DPCs on the CPU |
| `RECOMP_CS_MODE` (`single`, `guest`) | a critical section is always a host lock of its own |
| `RECOMP_WORKERS=inline` | a worker is always its own thread |
| the ~50 Hz vblank tick | `RECOMP_VBLANK` is off (`0`, unset) or the 60 Hz schedule |

## History

Built in stages on a branch from `integration^` and integrated on
2026-12-07, after each of the ten titles was played on it. Earlier
versions of this document record the stages, the per-title play results
and the measurements. Local tag `one-cpu-unsquashed` keeps the history
before the squash; `one-cpu-two-models` (33a965aa) is the last tree with
both models.

# Interrupt Exclusivity

> Part of the [Documentation Index](../INDEX.md)

> **Status:** stages 0-2 built behind `RECOMP_IRQ_EXCLUSIVE=1`, off by
> default. One title runs with it on. The page describes what the runtime
> guarantees, the gap that title fell into, and the staged design that
> closes it, measured at each stage.

## The guarantee titles rely on

The Xbox has one CPU. While an interrupt service routine or a DPC runs,
every thread is frozen at some instruction boundary, and no thread runs
until the routine returns. XDK code builds lock-free protocols on that:
a thread publishes with a plain store or a `cmpxchg` (no `lock` prefix),
and the routine reads and clears with two plain moves, knowing nothing can
fall between them.

The runtime runs guest threads on several host cores at once, and delivers
interrupts and DPCs on whatever host thread notices them (the timer thread,
a device model's thread, the dispatch-gate holder). Each of those is
correctly translated code; the gap is in the execution model.

## What the runtime already does

| Mechanism | Switch | What it orders | What it does not |
|---|---|---|---|
| The one-CPU dispatch gate (`kernel_hal.c`) | `RECOMP_DISPATCH_GATE=1` | ISRs, DPCs and threads raised to `DISPATCH_LEVEL` against each other; a busy gate posts the ISR to its holder's next safe point | guest threads at `PASSIVE_LEVEL`: they run beside every ISR and DPC |
| The guest CPU (`kernel_guest_cpu.c`) | `RECOMP_GUEST_LOCK=1` | guest threads against each other: one runs guest code at a time, handing over at kernel calls and, in code lifted with `--back-edge-yield`, at loop back edges | ISRs and DPCs: they never take it themselves (a guest thread spinning on a DPC's result would deadlock); a `KeSynchronizeExecution` routine they call does |
| Safe points | with the gate | a posted ISR runs on the gate holder at a kernel call or the gate's release | — |

So the one ordering nothing provides is the one the console gives for free:
**an ISR or a DPC against a guest thread at PASSIVE_LEVEL.**

## The case that found it

Fable's D3D (XDK 5849) keeps a patch list of recorded push buffers whose
jump-back must be rewritten once the GPU is past them. `RunPushBuffer`, on
the main thread at PASSIVE, appends a record with
`cmpxchg [last + 4], new` from 0 and, when that succeeds, plants no
interrupt: the pending one will find the new record. The graphics
interrupt's handler reads the link and then writes `0xFFFFFFFF` over it.
With the handler on the timer thread and the main thread running beside
it, the `cmpxchg` fell between the two moves: the record was neither
patched nor given an interrupt of its own, a buffer replayed with a stale
jump-back, and eight and a half minutes in the game waited for ever on a
fence.

The title worked around it at first by replacing the handler with one that
uses an atomic exchange. That fixes one function in one game, after a
freeze that took minutes to appear. Any title, and any XDK library, can
carry the same pattern, so the runtime should give back the guarantee.

## Design: stop the guest threads for each routine

Keep guest threads parallel with each other, as today, and stop all of them
while an ISR or DPC runs, the way a garbage collector stops threads at
safe points.

### Where a guest thread can stop

Only at instruction boundaries the console's interrupt could also have
landed on, and only outside the runtime's own host locks:

- **a kernel call.** The thunk dispatch already brackets every call
  (`xbox_GuestCpuRelease` / `xbox_GuestCpuAcquire`). A thread inside a
  kernel call counts as stopped: it runs host code only. On the way back
  into guest code it waits while a stop is in force.
- **a loop back edge**, in code lifted with `--back-edge-yield`.
  `RECOMP_BACK_EDGE` already loads `g_xbox_guest_cpu_preempt`; the stop
  request becomes another bit in that word, so the check costs nothing new
  when neither is set.
- **a thread's end**, and while it has not started.
- **host code that guest code calls directly**, outside a kernel call: a
  renderer's Direct3D hooks, a title's override that blocks.
  `xbox_GuestHostCallEnter` / `Leave` (declared in `recomp_types.h`, with
  `XBOX_HAVE_GUEST_HOST_CALL` for code that also builds against older
  toolkits) count it as outside, as a kernel call is. Stage 0 found such
  hooks were more than half of the main thread's "running" time in one
  title.

Guest code in a vectored exception handler (a title's emulated page
faults) parks at its back edges like any other guest code; a handler that
takes a title's lock says so with the interrupts-off pair below.

### The protocol

Per guest thread, one word: 0 while it runs guest code, non-zero while it
is outside (its kernel-call depth; a large value once it has ended) or
parked. The runner scans the words; there is no separate count.

To run a routine (an ISR delivery, a DPC drain, a posted ISR on the gate
holder), the runner, once it holds the dispatch gate:

1. counts a stop in force and sets the stop bit;
2. waits until no other thread's word is 0 or "entering" (below);
3. runs the routine, and the routines nested in it (DPCs drained at its
   lower, posted ISRs at its safe points);
4. counts its stop out and, the last one out, clears the bit and wakes the
   parked threads.

A thread at a back edge that sees the bit makes its word non-zero, spins
about 4,000 pauses (most routines are shorter), then sleeps on a condition
variable until no stop is in force. A thread whose word goes back to 0 (a
kernel call's return, a bridge-run routine's entry, a host call's end, its
start) stores "entering" (`GUEST_ENTERING`) and then looks at the stops
in force, both as full barriers, as the runner raises its stop and then
looks at the words: either the runner sees the thread entering and waits,
or the thread sees the stop and steps back out until it is over. Only then
does it store 0. The count of routines with a thread beside them takes
only 0: a thread that steps back out never ran guest code.

### Who must not be stopped

- **The gate holder, at DISPATCH or above.** It already runs posted ISRs
  itself, and on the console nothing preempts it but an ISR. The routine
  runs on it, and the others stop.
- **A thread running a routine.** Its word is non-zero for the length, so
  another runner does not wait for it either.
- **A thread with interrupts off.** The console takes no interrupt between
  `cli` and `sti`. The toolkit has no generic `cli`; the pair
  `xbox_GuestInterruptsOff` / `On` lets a title's replacement for one say
  so. That thread does not park, the runner waits for it, and the `On` is
  a safe point. With the switch on, a gate holder with interrupts off also
  runs no posted ISR at its safe points. A host call made with interrupts
  off (a `cli` that waits on the title's own lock) leaves the thread
  running, so a routine delivered meanwhile waits for the `sti`: counted
  outside, the routine would start and the thread come back from the call
  to run beside it. The `[IRQ] exclusive, waits for a thread with
  interrupts off` line says how long those waits are and how many reach
  `RECOMP_IRQ_EXCLUSIVE_MS`.
- **Host threads that model hardware** (the software GPU, the APU frame
  thread, OHCI): the hardware runs beside interrupts on the console too.

### What can go wrong

- **A spin with no back edge.** Hand-written C in a game repository
  (`recomp_manual.c` overrides) or a host loop that polls guest memory
  outside a kernel call never parks, and the runner waits. After
  `RECOMP_IRQ_EXCLUSIVE_MS` (20 by default) it names the thread (the first
  20 times) and runs the routine beside it, which is the behaviour without
  the switch. The `[IRQ] exclusive` summary counts these as "gave up".
- **Code lifted without `--back-edge-yield`.** Every guest loop is then a
  spin with no back edge. Exclusivity requires the flag. Nothing checks it
  at boot yet; the summary's "parked at back edges" stays at 0 without it.
- **A stopped thread holding a lock a routine needs.** A thread parks only
  in guest code, and guest code holds no runtime lock there but the guest
  CPU (`RECOMP_GUEST_LOCK=1`). A routine can take that one: a DPC that
  drains on a guest thread and calls `KeSynchronizeExecution`. So a thread
  that parks while it holds the CPU, wherever it parks (a back edge, the
  end of a host call), lets it go, as at a kernel call, and takes it back
  while it still counts as outside, before it looks at the stop again. A
  title's own host lock taken around guest code is the other exception, and
  must say interrupts off.
- **A thread that crashed.** One sitting in the crash handler never stops
  again, so every later routine waits the full `RECOMP_IRQ_EXCLUSIVE_MS`
  for it, and the crash is followed by "reached no safe point" lines that
  name it. Read a crash log from its first anomaly.
- **Fibers.** A title's coroutines on host fibers share their host
  thread's word, which is what is wanted: one host thread is one guest
  thread's CPU time.
- **Latency.** A routine waits for the slowest running thread's next back
  edge, normally well under a microsecond and bounded by the longest
  straight-line block plus any call into the runtime that is not a kernel
  call. The wait is measured and logged past a threshold.

## Stages

Each stage is its own commit, with the switch off until a stage's
measurement says otherwise.

### 0. Measure, change nothing

- How often a routine starts while another guest thread is running guest
  code: the window this design closes. Kept per line, and for DPC drains.
- Raises to `DISPATCH_LEVEL` per second by guest threads (stage 3's cost).
- The cost of `--back-edge-yield` with every switch off: one title
  regenerated with it, frame rate and frame time against a build without
  it at the same spot, from unlogged runs.

**Results** (Fable standing in its first village, scripted, muted; the
`[IRQ] routines` line and a host profiler):

- About 1,100 ISRs and 1,100 DPCs a second there, 350 to 700 of each in
  the menus. Nearly every ISR queues a DPC.
- 60 to 75% of them start or end with another guest thread running. Almost
  all of that is the main thread; workers account for 1 to 4%. At most
  three threads run beside one routine.
- The main thread "running" is guest code (about 19% of a core) and host
  code that guest code called without a kernel call: the renderer's hooks
  in front of each Direct3D function (about 26%).
- DISPATCH crossings: about 6,900 a second, so about 3,400 raises, 115 a
  frame at 30 fps.
- `--back-edge-yield` (22,067 checked edges): no measurable cost. The main
  thread used 46 and 49% of a core with it, 47 to 49% without, 30 fps in
  all four alternating runs.

What this changes:

- **Host calls from guest code** are a third kind of place, beside kernel
  calls and back edges. A stop cannot wait for one: a renderer hook runs
  for milliseconds with no back edge. They are counted as outside guest
  code, as kernel calls are. On the console that code was D3D's own guest
  code, so an ISR could not land in it, but neither does the ISR here reach
  the renderer's host state. They can still share guest memory the hook
  reads; that gap is named, not closed.
- **Stage 3 is expensive.** Stopping the other threads at each raise would
  be about 3,400 stops a second on top of the routines' 2,200.

### 1. Per-thread state and the stop bit, no stopping

The per-thread word, kept at kernel calls, thread start and end, and back
edges, and a counter of routines that started with another thread running.
Stage 0 already keeps the word as a kernel-call depth, with the counter.
The rest of stage 1 lands with stage 2, since nothing can check a park
without a stop: the stop bit (`XBOX_BACK_EDGE_STOP`, beside the guest
CPU's `XBOX_BACK_EDGE_QUANTUM`, each side clearing only its own), a parked
thread as a non-zero word, a thread published outside at its start, and
the host-call pair.

### 2. Stop the guest threads for ISRs and DPCs

`RECOMP_IRQ_EXCLUSIVE=1`: the protocol above, for every ISR delivery and
DPC drain under the gate. Requires the gate on and code lifted with
`--back-edge-yield`.

- `tests/irq_exclusive` reduces the D3D protocol to its race: a thread
  appends records with a `cmpxchg` from 0 while a delivered ISR reads the
  link and marks it with two plain stores. Without the switch 135 to 265
  records are lost per run (about 510,000 chained, four runs); with it,
  none of about 750,000. It also checks that a thread with interrupts off
  holds a routine off until its `sti`, that a thread with no safe point is
  waited for `RECOMP_IRQ_EXCLUSIVE_MS`, then run beside, and, with
  `RECOMP_GUEST_LOCK=1`, that a DPC taking the guest CPU ends whether the
  CPU's holder parks at a back edge or at the end of a host call (the
  second hung before every park let the CPU go). The existing gate, DPC
  and guest-CPU tests pass unchanged.
- Fable, scripted into the village and standing (the stage 0 spot), the
  same exe with the switch off and on, alternated twice, profiled at 50 s
  for 10 s:

  | | off | on |
  |---|---|---|
  | frames | 30.1 / 30.1 fps | 30.0 / 29.9 fps |
  | frame time, median / 90th | 38.1-37.0 / 44.2-41.8 ms | 37.2-37.2 / 42.2-41.8 ms |
  | main thread, of one core | 47% / 49% | 50% / 52% |

  About 2,200 stops a second; half find a thread to wait for, for 0.2-0.5
  us on average and 101 us at the longest; none gave up. Threads parked
  about 560 times a second at back edges and 980 on their way into guest
  code; about 190 a second slept. Routines with a guest thread running
  beside them fell from 60-75% to about 1.2%, nearly all one thread.
  A trace of how each sighted thread had gone into guest code (kept on a
  fork, not here) put almost all of it at a routine's start, and found two
  causes:
  - a thread on its way back into guest code stored 0 before it looked for
    a stop, so for that moment the count took it for running, though it
    then stepped back out. The "entering" word above fixes the count; a
    test thread that only makes kernel calls was seen beside 457,385
    routines in 18.4 million, and now none;
  - the title's `cli` that waits on its own lock, bracketed as a host
    call, was counted outside, so a routine started and the thread came
    back from the call to run beside it (59 in 1.6 million). A host call
    with interrupts off now leaves the thread running.
- With both, Fable in play for 6 h 45 min: 79.4 million routines, none with
  a thread beside, none gave up, the longest stop wait 2.2 ms. 595 routines
  waited for a thread with interrupts off, 21 us at the longest.
- In play, with the switch on and the title's replacement handler removed
  (D3D's own two moves back): a 25-minute session with no freeze and every
  stop in time (it then crashed on an unrelated translator bug), an
  18-minute session with none, and the title has run that way since.

### 3. Threads raised to DISPATCH_LEVEL

On the console a raised thread is not preempted either, and titles raise to
keep other threads out, not only DPCs. Whether to stop PASSIVE threads at
every raise depends on stage 0's raise rate: at a few hundred a frame
(D3D and DirectSound raise often) it may cost more than it saves. Off unless
a title needs it.

### 4. On by default

Once more titles have run with the switch on, it could become the default
wherever the gate is on, with `--back-edge-yield` in the regen of those
titles.

## Not chosen

- **The guest CPU with interrupts on its holder** (`RECOMP_GUEST_LOCK=1`,
  posting every ISR and DPC to the thread holding the guest CPU). It is the
  full console model and closes thread-against-thread races too, but it
  serializes every guest thread (an early version cost one title's attract
  mode 32 flips a second against 28.5; the current one is unmeasured on a
  title with many workers). It stays the switch for a title whose threads
  race each other; stage 1's thread state is what it would build on.
- **Patching each protocol in each title**, as Fable first did. It works
  only for the race already found, after a freeze that took minutes to
  appear.
- **Pinning guest threads to one host core** (`RECOMP_GUEST_CPUS`). The host
  still preempts a thread between any two instructions, and the threads that
  deliver interrupts are not among the pinned ones, so it narrows the window
  without closing it.

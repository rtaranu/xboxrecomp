# NV2A Vulkan back end: when to submit

Status: parts 1 and 2 built behind switches, on by default (a 25 us quiet
time, a 2 ms age; 0 turns either off), and measured on Halo, Burnout 3,
DOAX, Splinter Cell, Fable and MechAssault (see Results); parts 3 and 4 not
built.
Follows [NV2A Vulkan sync](nv2a-vulkan-sync.md) section 5, whose rule for
reports ("`GET_REPORT` submits what is recorded") this replaces.

## The problem

A title asks the GPU visibility questions: "how many pixels of what I just
drew passed?" (`GET_REPORT`, D3D's visibility tests). The NV2A answers each in
memory as its in-order walk reaches it. The Vulkan back end cannot: the draws
the question is about are recorded in a command buffer that has not been
submitted, so the card has not drawn them.

Today the executor, each time its walk catches up with PUT after a segment
that took a report, asks the back end to submit (`nv2a_pb_exec_idle`, the
back end's `idle`), in case the title is now polling for the answer. The cost
is per segment with a report, not per amount of work:

- each submit ends the render pass, ends both command buffers, calls
  `vkQueueSubmit` (driver and kernel time) and begins again;
- a frame slot holds 16 submits (`FRAME_SUBMITS`); past that, `flush()` waits
  for the card to finish an older slot;
- while the executor is inside any of this it answers no kickoff, so D3D's
  KickOff, which spins on the PFB flush bit, spins.

### Measured: Halo, a heavy cutscene

ETW and `RECOMP_NV2A_VK_STATS`, toolkit f65bf579, one machine, 2026-12-03.
Values are per frame, averaged over the heavy windows (800+ draws).

| | Today | Experiment (below) |
|---|---|---|
| draws / reports | 1012 / 644 | 1037 / 672 |
| early submits | 604 | 1 |
| flushes (wait for an older slot) | 39.8 | 0 |
| executor waiting on the card | 7.7 ms | 0 ms |
| GPU time | 19.8 ms | 8.6 ms |
| frame rate (title's 30 fps cap) | dips to 18.4 | 30.0 throughout |

ETW, today's build: the title thread was on the CPU the whole capture and 72%
of it was KickOff's spin; the executor's most frequent single place while the
title spun was the early submit (at least 18% of those samples; many
driver-side stacks did not resolve). Halo's ordinary scenes take 30 to 90
reports a frame and hold 30 fps. The other titles' report counts have not
been measured.

GPU time halved as well: fewer, larger submits and render passes cost the card
less, not only the CPU.

### The experiment

`RECOMP_NV2A_REPORT_WAIT_US=<us>` (toolkit branch `exp/report-wait-us`,
d380cb9b, local): the back end is told of a taken report only after the walk
has had nothing new for that long; 0 or unset is today's behaviour. The table
above is 200 us, one off/on pair. Flares and glows looked the same to the
person playing; no picture was compared.

What it shows: Halo does not wait for an answer in the segment that asks; it
reads it later. What it does not settle:

- the 200 us is a guess: too short and pauses between segments submit again,
  too long and a title that does wait loses that much per question;
- a title that never pauses gets its answers only at the flip: no bound on
  lateness short of the frame;
- it changes when the back end submits for reports only; the back end still
  submits only when forced (a report, the flip, a full buffer).

## How the NV2A does it

The GPU walks the pushbuffer continuously and in order. A report is written
when the walk reaches it, which is after the draws before it, by
construction. Asking costs the title a few words in the pushbuffer and costs
the GPU nothing extra. The title learns the answer by reading memory, and
D3D marks an unanswered slot so it can tell.

The kickoff is a handshake: D3D sets PFB `0x100410` bit 16 to have the memory
controller flush CPU writes, spins until the bit clears (microseconds on the
console), then writes PUT. The executor stands in for the memory controller
and clears the bit between commands and on each idle pass.

## Design

Four parts, each its own commit and each with its own switch until measured on
the titles below.

### 1. Submit on a rhythm

Submit what is recorded when it is old enough or large enough, whichever comes
first, whatever it holds:

- **age:** about 1 ms since the first command recorded into it;
- **size:** about N draws (to be measured; a few hundred).

This is the closest Vulkan equivalent of a GPU that is always walking: the
card starts on a frame early instead of at its flip, and every answer is
bounded to about the age limit. The cost is bounded by time, not by the
number of questions: at 30 fps about 30 submits a frame at most, against 604
in the table.

Checked at the same places reports are today: when the walk catches up, and
between batches.

Open: whether more submits per frame cost GPU time again (the table shows the
reverse effect: 604 to 1 halved it). The age and size defaults come from a
sweep on the heavy scene and on a title with many draws and no reports.

### 2. Submit when the title goes quiet with an answer owed

The experiment's rule, kept: an answer is owed and the walk has had nothing new
for a short time, so the title is probably polling. With part 1 bounding
lateness, this only has to make waiting titles fast, and its threshold can be
short (tens of microseconds). It replaces the per-segment submit.

### 3. Answer the kickoff before anything slow

Clear the PFB flush bit around every slow call the executor makes: submits,
waits for the card (`frame_wait`, readbacks' `back_wait`), the submit lock it
shares with the present, pipeline creation. Nothing changes for the title: the
commands it announced are already in memory. (`vkWaitSemaphores` is on the
answer thread, which the title never waits for.)

Clearing before a call answers only a kickoff already pending; one that
arrives during the call still spins until it returns. So: clear before and
after a call that cannot be interrupted (submit, pipeline creation), and turn
the waits for the card into short timed waits with a clear between each, so
no kickoff waits longer than one slice. Never while a flip is held: that
withheld ack is how the title feels the console's flip stall.

First, counters: per kind of slow call, how many, how long, and how often a
kickoff was pending when it returned. They say which calls matter, before any
change.

### 4. Frame slots do not force waits

A full slot (16 submits) waits for the card to finish an older slot before
reusing it. Recycle command buffers per submit from a pool, so a busy frame
waits only when the card is truly behind (the frames-in-flight limit), not
because a fixed array filled.

### Not chosen, kept for later

**Trap the title's read of an unanswered slot.** The precise signal: protect
the page of each pending report (as `touch` protects surfaces, sync section 4)
and submit on the fault. No guessing, but a fault per poll, report slots that
may share pages with other data, and the "system calls do not trap" caveat.
Only if parts 1 and 2 are shown not to be enough for some title.

**Answer on the CPU.** Count pixels with the CPU rasteriser for questions
only. Correct answers without a submit, at the cost of rasterising twice;
rejected.

**Hook D3D's visibility functions.** Tied to library versions; the toolkit
does not hook D3D.

## Measurement

Each part as an A/B with its switch, two pairs at least, routes replayed to
the spot, on a quiet machine (`debug-performance.md`):

| Title | Why |
|---|---|
| Halo, the heavy cutscene and a normal level | the case above |
| Burnout 3 | culls its world with reports: a late answer shows as missing geometry or pop-in |
| a title with many draws and no reports | part 1's cost alone |
| Fable, MechAssault, DOAX, Splinter Cell | no regression |

Per run: frame rate, the stats line (draws, reports, submits, flushes, GPU
time), and for Burnout 3 frame dumps of the same spot compared with today's.

## Tests

Through the executor, without a title (`tests/nv2a_vk`):

- a report asked and polled at once is answered within part 2's threshold;
- a report never polled is answered within part 1's age;
- a title that keeps submitting while one answer is owed: answered within the
  age, no hang;
- the PFB bit is clear before a submit starts (part 3);
- more than 16 submits in a frame without a wait while the card is idle (part
  4).

## Risks

| Risk | Found by | Then |
|---|---|---|
| More submits per frame cost GPU time | the sweep, GPU time | a larger age, or size only |
| A title polls in a tight loop with work still flowing | part 2 never fires; answers at the age | shorter age for that case, or the trap |
| Burnout 3's culling shows late answers | its frame dumps | shorter age |
| The driver's submit cost differs widely between vendors | measured on one machine only | defaults per vendor, or a setting |

## Results

Halo, the heavy cutscene, one run each, per frame over the windows with 800+
draws (2026-12-03). Slow calls are the counters of the stats line: a call
"spun on" returned with the kickoff pending.

| | Today | Part 2, 50 us | Parts 1 and 2, 1 ms age |
|---|---|---|---|
| lowest frame rate | 18.3 | 29.9 | 29.5 |
| submits (early, rhythm) | 649 (608, 0) | 2.1 (1, 0) | 9.3 (1, 7.1) |
| ms in submits, share spun on | 9.31, 99.6% | 0.06, 9% | 0.15, 50% |
| waits for the card, ms | 41, 7.6 | 1, 0 | 1, 0 |
| GPU time | 19.9 ms | 8.7 ms | 9.3 ms |
| frames where the rhythm hit its slots | | | 1% |

- Part 3 measured first: today every submit and every wait for the card
  returned with the kickoff pending, up to 17 ms of a 33 ms frame. With part
  2 almost nothing is left for part 3 to answer, in this title.
- Part 2 at 50 us does what the experiment's 200 us did.
- The rhythm costs about 7 submits and 0.7 ms of GPU time a frame here; the
  person playing saw no difference in flares or glows.

Burnout 3, racing, one run each (about 950 draws a frame): it takes no
reports there, so it is the case of many draws and none. With both parts on
(50 us, 1 ms) it made 5.3 submits a frame instead of 1 (0.12 ms), GPU time
4.4 ms against 4.7, and held 60 fps; its one slower window was the title's
own slow motion after a crash, at 30 fps.

DOAX (about 400 draws a frame, 1200 at most) and Splinter Cell (about 255),
one run each with both parts off and on: neither takes reports. The rhythm
added 2.7 and 4.5 submits a frame (0.03 and 0.09 ms), never hit its slots,
and GPU time moved by under 0.4 ms (3.2 to 3.5, 5.0 to 4.9). Frame rates
were the same: Splinter Cell 60 throughout, DOAX 60 with the same slower
windows near the start in both runs.

Fable and MechAssault, one run each with both parts off and on, take no
reports either. MechAssault: 3.3 rhythm submits a frame (0.09 ms), 60 fps
in both runs; the two runs played different stretches (530 and 400 draws a
frame), so GPU time is not compared. Fable, in game at 60 fps with about
1,880 draws a frame: 12 submits a frame instead of 1 (0.25 ms against
0.06), GPU time 5.55 ms against 5.78, the same frame rates. It draws
throughout its frame, so a 1 ms age fills the rhythm's slots: it stopped
at 11 rhythm submits in 45% of frames, and the rest of those frames went
at the flip. For a title with no reports that costs nothing; one that took
reports this way would get those answers at the flip, not within the age.

### Halo, the defaults

The heavy cutscene again, replayed from a timed route so every run reaches
the same scene, one run per line in the order they ran (2026-12-03). Per
frame over the windows with 800+ draws after the heavy part starts; frame
rate from the `[GPU]` lines over the same stretch (the title caps it at 30).

| Run | Quiet | Age | Frame rate, lowest / mean | Early | Flushes | GPU ms | Rhythm submits | Rhythm hit its slots |
|---|---|---|---|---|---|---|---|---|
| 4 | off | off | 18.3 / 27.8 | 607 | 40 | 19.8 | | |
| 5 | 10 us | off | 29.9 / 30.0 | 1.3 | 0 | 8.66 | | |
| 6 | 25 us | off | 29.9 / 30.0 | 1.1 | 0 | 8.73 | | |
| 7 | 50 us | off | 29.2 / 29.9 | 1.05 | 0 | 8.89 | | |
| 8 | 100 us | off | 29.9 / 30.0 | 1.04 | 0 | 9.21 | | |
| 10 | 5 us | off | 29.9 / 30.0 | 1.94 | 0 | 8.59 | | |
| 11 | 2 us | off | 29.7 / 30.0 | 4.20 | 0 | 9.24 | | |
| 12 | off | off | 18.6 / 28.0 | 605 | 40 | 19.8 | | |
| 13 | 25 us | off | 29.9 / 30.0 | 1.07 | 0 | 9.06 | | |
| 14 | 25 us | 0.5 ms | 29.9 / 30.0 | 1.32 | 0 | 9.49 | 9.7 | 81% of windows |
| 15 | 25 us | 1 ms | 29.6 / 29.9 | 1.21 | 0 | 9.37 | 7.1 | 4% |
| 16 | 25 us | 2 ms | 29.9 / 30.0 | 1.15 | 0 | 9.14 | 3.6 | 0.1% |

- Two off/on pairs (4/6, 12/13) agree, and the two runs with both off
  (4, 12) agree with each other: the machine did not drift.
- Every quiet time from 2 to 100 us removes the slowdown. Below 5 us the
  early submits start to climb (4.2 a frame at 2 us): the title's own gaps
  between commands begin to count as quiet. Above 25 us nothing more is
  gained, and a title that waits would wait longer. 200 and 500 us were not
  run.
- The age changes nothing in this title, which waits for its answers (part 2
  answers them). Below 2 ms it runs into the slots: at 0.5 ms it stopped for
  the frame in 81% of windows. Until part 4 pools them, 2 ms is the shortest
  age that leaves the slots alone here.
- Pictures every 10 s after the heavy part starts, compared run against run
  (both off against 25 us, and 2 us against 25 us, and 25 us against each
  age): the same picture at every moment. The differences are edges of
  moving things and one camera cut, as large between two runs with the
  switch on as between off and on: the runs drift by a few frames, the
  pictures do not change.

Defaults chosen (2026-12-03): quiet 25 us, age 2 ms, size off. `0` turns
either off.

Still to measure: a title that waits for its answers in a normal level (Halo
gameplay, from a route), and the defaults on the other titles.

## Decisions (2026-12-03)

1. The four parts as above, in the order 3, then 1 and 2 together, then 4.
2. The experiment stays on its branch; nothing goes on `integration` until
   this design is built and measured.
3. Upstream is decided after a tested solution exists.
4. Defaults: part 2's quiet time 25 us, part 1's age 2 ms, its size off
   (from the Halo sweep above).

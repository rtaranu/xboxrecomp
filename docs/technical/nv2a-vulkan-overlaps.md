# Vulkan Rasteriser: One Rule for Overlapping Surfaces

> Part of the [Documentation Index](../INDEX.md)

> **Status: built, 2026-11-30, in one change rather than by the stages below;
> see [As built](#as-built).** Proposed 2026-11-29. Follows
> [Surfaces, Textures and Waiting](nv2a-vulkan-sync.md), section 2, whose last
> row ("anything else: copied back and decoded") this is about.

## As built

What differs from the design below:

- **Stage 0 was not done first.** M1 and M2 became the counts by cause and by
  reason that `RECOMP_NV2A_VK_STATS` lists at exit (`back_by`, `refused_by`).
  M4 (the pass against an image copy), M6 (CPU pixels in owners) and M7 (play
  sessions) were not measured.
- **Both short cuts stay**, as M4 was not measured: sampling a surface's own
  image, and `vkCmdCopyImage` for a texture part that is exactly one surface.
- **Kinds.** `place.frag` takes values as they are, signed, 24-bit depths and
  float depths. `depths.frag` is left for a depth buffer sampled as colours,
  as decision 4 says; `texture_signed`, `texture_depths` and
  `texture_compose` are gone.
- **Surfaces.** `surface_current` runs `surface_place`: guest memory's
  changes, then each newer owner through the pass, oldest first. `tile_of`,
  `tile_copy`, `surface_tiles`, `surface_newest`, `surface_gather` and
  `surface_grow` are gone; `rearrange` is the pass between two surfaces at one
  address. A surface widened over a lower record of fewer rows takes that
  record as an owner: growing it under stamp 0 had put older owners over newer
  pixels (found by the random test with offsets).
- **Check.** `RECOMP_NV2A_VK_CHECK=1`, at the title's own size: before each
  pass the bytes are built as the long way gives them (guest memory, then the
  owners oldest first, keeping pixels the title wrote), and after it the
  target is read back and compared.

Results, against the build before, with `never`:

| | Before | After |
|---|---|---|
| captures at 0 surfaces back and 0 waits | 42 of 43 | 43 of 43 |
| the HUD frame: back, waits a pass | 3, 1.3 | 0, 0 |
| the HUD frame, best pass, 1x and 4x with 8 samples | 16.9 ms, 21.9 ms | 10.9 ms, 16.2 ms |
| pictures, 1x and 4x with 8 samples | | the same bytes for all 43 |
| with `always`, against the references | same | same |
| the check, every capture at 1x | | 0 different (39 captures have passes, 4 none) |
| refusals in the suite | | none |

At 4x the GPU's time is within noise of before on the captures timed, and
0.9 ms more on the HUD frame, for the work the round trip did on the CPU. The
night-vision frames' best pass is about 0.5 ms longer at 4x with the same GPU
time; not explained.

`tests/nv2a_vk` has `test_drawn_offset` (an offset that is no tile, failing
before), and the random test places shapes at offsets of 256 bytes and compares
every operation through `nv2a_vk_peek` with the check on; 0 different over
about 28,000 passes.

Not checked: tiled memory regions, compressed depths and surfaces drawn twice
as wide for anti-aliasing (the risks below); any title outside the suite.

## The problem

The console has one memory, so a title may draw into some bytes and then use
those bytes in any other shape: as a texture, as part of a larger surface, as
several smaller ones. The rasteriser keeps each drawn surface as its own image
on the card. When a later use does not match an earlier one, the pixels have to
get from one image to another.

Section 2 of the sync design lists the matches the card handles itself. Every
other one goes the long way: wait for the GPU, copy the surfaces to guest
memory, decode on the CPU, upload. That is always right and always slow. The
wait is the larger part of it.

Since 6a each new title has shown matches the list did not have, and each got
a rule of its own:

| Found in | The match | Rule added |
|---|---|---|
| step 6a's frame | same bytes, linear and swizzled | `same_memory`, `rearrange` |
| a title's glow | mip levels drawn one by one, then a larger surface over them | `tile_of`, `surface_tiles` |
| the same, later | the larger surface sampled, the levels drawn again | `surface_newest`, `surface_gather` |
| night vision in one title | a tile sampled while its neighbour is drawn into | a branch in `surface_gather` |
| a distortion map in another | drawn levels sampled as signed numbers | `texture_signed`, a mode of `depths.frag` |
| the same title's HUD | a new target over three surfaces, one at an offset that is no tile | none yet |

Each rule is a pair hard-coded in the bookkeeping: *how two surfaces lie over
each other*, and *what the newer use is*. The rules are in seven places
(`surface_current`, `surface_tiles`, `surface_newest`, `surface_gather`,
`source_find`, `texture_compose`, `texture_signed`), each with its own
conditions for refusing. A title that needs another pair needs another rule,
and most of the bugs found while adding them were in how the rules meet, not in
any one.

## What was measured

43 captured frames of four titles, replayed with `never`, at the title's own
size, before the last three rules and with them:

| Captures | Surfaces back a pass | Waits a pass |
|---|---|---|
| 33 of three titles | 0 now (before: not recorded) | 0 |
| 5 with night vision | 0.4, now 0 | 0.6, now 0 |
| 4 of the fourth title | 3 to 6, now 0 | 1.2 to 2.2, now 0 |
| its HUD frame | 8, now 3 | 3.2, now 1.2 |

What one such round trip costs, by the GPU's clock at four times the size: a
wait of 3.2 ms in the middle of the frame and 2.8 ms of copying, against 0.4 ms
more GPU work once the card does it.

What this does **not** say:

- Why each copy happened was read from temporary prints, which were not kept.
  There is no count by cause.
- The suite is four titles, at spots chosen for other reasons. Two more titles
  on this stack have no captures, and no title has been played through with a
  count running. One capture still copies back, so the suite can show that a
  general rule covers the cases already found, not that it covers the next
  title's.
- What a pass through a shader costs against a plain image copy is not
  measured.

## Measure first

Nothing in the design below is built before these. Each decides something.

| | Measurement | How | Decides |
|---|---|---|---|
| M1 | **Every round trip by cause.** For each call of `store_range`: who asked (a texture, a surface about to be used, a 2D copy, the executor reading vertices or a palette, a batch the CPU draws, eviction), the shape wanted, and each surface copied back with how it lies over that shape | a log line behind `RECOMP_NV2A_VK_STATS`, summed at exit; over the suite, then in play | Whether the pass below is the right tool at all: it helps textures and surfaces only. A title whose copies are 2D copies or CPU reads needs something else first |
| M2 | **How the shapes relate**, from M1: same pixel size and whole pixels apart; same size, other format; other pixel size or a fraction of a pixel apart | the same log | Whether reading bits as another pixel size is built, or refused. Expected: never seen |
| M3 | **How many owners** one request has, most and usual | the same log | One draw per owner (simple), or one draw reading several |
| M4 | **The pass against an image copy**, GPU time, at 64x64, 256x256 and 640x480, at one and four times the size | a test with the card's timestamps, on the existing `rearrange.frag` | Whether `vkCmdCopyImage` stays as a short cut. If the pass is within noise, everything goes through it and the short cut is deleted |
| M5 | **What the wait is of a round trip**, title by title | `gpu wait` and `copying back` in the stats, already there | The budget: if waiting is most of it, as in the one case measured, any pass on the card wins and its own cost matters little |
| M6 | **CPU pixels in overlapped surfaces:** how often a surface that is an owner has pixels the title wrote since | a counter beside `surface_patch` | Whether refreshing each owner from guest memory before the pass (as `surface_tiles` does) is enough, or the title's pixels need their own place in the order |
| M7 | **The other titles.** A play session of each with M1's count on | the user plays; the list at exit | The order of the value kinds, and whether there is a seventh match nobody has seen |

M1 to M3 and M5 need one log line and one replay of the suite. M4 needs a small
test. M6 is one counter. M7 needs each title to run on this back end, which not
all of them are known to do yet.

**If M1 surprises.** The design assumes most round trips are a texture or a
surface over other surfaces. Should a title's be mostly 2D copies (`blit`, done
in guest memory today) or reads by the executor, this document is the wrong
next step for that title and says so here before any code.

## Design

### 1. One invariant

Kept from today, stated once:

> A surface with stamp *t* held the right pixels for **all** of its bytes at
> *t*. Of two surfaces newer than guest memory over the same byte, the one with
> the later stamp is right.

It holds because a surface is brought up to date *before* it is drawn into, so
a draw never leaves old pixels beside new ones under one stamp. Everything
below follows from it, and the bug fixed in `store_range`'s closure was a
breach of it.

### 2. One question

`owners(va, bytes)`: the surfaces newer than guest memory that meet the range,
oldest first. With 64 records this is a scan, as now, not a new structure. It
replaces the five loops that each ask a narrower form of it.

### 3. One pass

`place.frag`, grown from `rearrange.frag`, which already turns a pixel into its
number in one layout and that number into a pixel of another. Added: the two
surfaces need not start at the same address or have the same size.

For each pixel of the target:

1. **Address.** Its byte offset in the target's layout (rows of a pitch, or
   swizzled), plus the target's address.
2. **Owner's pixel.** That address in the owner's layout. Outside the owner, or
   in the padding of its rows: the pixel is left as it is (`discard`).
3. **Value.** The owner's texel as the target has it: as it is; through a view
   of another format of the same size (as 6a's views); or decoded (signed
   channels, depths), with the arithmetic of the CPU decoder.

Larger images keep their detail: the place inside a title's pixel carries over,
as in `rearrange.frag`. One draw per owner, oldest first, so newer pixels win
(M3 may change that to one draw).

`depths.frag`'s modes become the value step's kinds. A new kind is an entry
there and a line in the format table, not a rule in the bookkeeping.

### 4. Two users

**A surface about to be used** (`surface_current`):

- bring guest memory's changes in, as now;
- for each owner with a later stamp: the pass, from it;
- the surface takes the latest stamp;
- when it is about to be drawn into, an owner wholly inside it is no longer
  newer than anything and is forgotten, as `surface_tiles` does. An owner that
  sticks out stays, for its other bytes, and is older.

That one routine is `surface_tiles`, `surface_newest`, `surface_gather` and the
`same_memory` branch.

**A texture's part** (a face's level): the same pass, into the texture's
image, from every owner over the part's bytes. `source_find`'s conditions (one
surface, exact or a rectangle of the same pitch) become its short cut.

### 5. Short cuts

Where the result is the same without the pass, and M4 says it is worth
keeping:

| Short cut | When |
|---|---|
| sample the surface's own image | the texture is exactly one surface, not being drawn into |
| `vkCmdCopyImage` | one owner, the same layout, whole pixels apart |

They are chosen inside the two users, after `owners()`, and never refuse: a
case that fits none takes the pass.

### 6. Refusing, with a reason

The pass refuses, and guest memory is used as now, when:

- the pixel sizes differ, or the addresses are a fraction of a pixel apart
  (unless M2 says to build it);
- the value kind has no entry (palettes, DXT, YUV, and whatever M1 turns up);
- the card cannot draw into the target's format;
- the texture has a border or depth slices;
- the owner is a depth buffer under colours, which keeps today's rules.

Each refusal is counted by reason with both shapes, and listed at exit with
`RECOMP_NV2A_VK_STATS`: M1's log, kept. A title's next problem then arrives
with its diagnosis, and the fix is an entry in step 3 of the pass.

### 7. Checking against guest memory

`RECOMP_NV2A_VK_CHECK=1`, at the title's own size only: after each pass the
target is read back and compared with what the long way gives (the owners'
pixels written into a copy of those bytes, oldest first, and read in the
target's shape). A difference is logged with both shapes. Slow, for tests and
captures.

At larger sizes there is nothing exact to compare with; pictures are compared
with the build before.

## What it replaces

| Today | Then |
|---|---|
| `same_memory` rebinding, `rearrange` | the pass with equal addresses |
| `tile_of`, `tile_copy`, `surface_tiles` | the pass, or the image copy short cut |
| `surface_newest`, `surface_gather` and its three cases | section 4's routine |
| `source_find`'s rectangle and other-layout cases, the copy in `texture_compose` | the pass into a texture's part |
| `texture_signed`, `texture_depths` and their modes | value kinds |
| the closure in `store_range` | stays, for reads by the CPU; simpler, as nothing else calls it for surfaces the card could have combined |
| the HUD frame's round trip | the pass: three owners, one of them at an offset that is no tile |

About 300 lines of rules go; the pass, `owners()` and the routine come to
fewer (an estimate, from reading, not from writing it).

What stays as it is: reads by the title's CPU and the three modes; 2D copies;
vertices and palettes in a drawn surface; batches the CPU draws; the merging of
pixels the title writes; depth buffers and their textures.

## Proof

The cases found so far are the proof that the one rule does what the six did.
Each already has a test that fails without its rule:

| Case | Test | Must stay |
|---|---|---|
| linear and swizzled, same bytes | 6a's rebinding tests | no wait |
| levels, then a larger surface | `test_drawn_chain` | 0 back |
| a newer surface left on the card | `test_drawn_newer_stays` | 0 back |
| a tile sampled beside one drawn into | `test_drawn_sibling` | 0 back |
| signed channels | `test_drawn_signed` | same texels as through memory |
| an offset that is no tile | new, failing first | 0 back |

And over all of it:

- the random test (12,000 operations, byte for byte against the way through
  memory), with shapes that overlap at offsets added where it lacks them;
- the 43 captures the same as their references with `always`, and with
  `never` at the title's own size against the build before;
- the check of section 7 silent over every capture;
- the suite's count: every capture at 0 surfaces back and 0 waits;
- at four times the size, pictures against the build before, and GPU time no
  worse by the stats.

## Order of work

Each stage lands on its own and stops for review.

| | What | Done when |
|---|---|---|
| 0 | M1 to M6: the log, the counter, the timing test. No change in what is drawn | the tables above have numbers; this document is corrected by them |
| 1 | `owners()` and the reasons for refusing, under today's rules | captures and tests unchanged; the exit list names the HUD frame's case |
| 2 | The pass, same pixel size, values as they are; section 4's routine for surfaces | the surface tests above; the old surface rules deleted |
| 3 | The pass for texture parts; the check | the HUD frame at 0; the check silent |
| 4 | Value kinds: signed, depths | `texture_signed` and `texture_depths` deleted; same texels |
| 5 | Measure; M7 in play | the suite's table again, and each title's exit list |

Stage 0 can change the rest. Stage 2 is where the risk is.

## Risks

| Risk | Found by | Then |
|---|---|---|
| Round trips are mostly not surfaces over surfaces | M1 | another design first, for that cause |
| The pass costs more than the image copy it replaces | M4 | the short cut stays |
| Stage 2 rewrites the code where the bugs were | the tests of each case, the random test, the check | it lands whole or not at all; the old rules stay until it passes |
| Detail lost at larger sizes where a pixel maps to part of another | stage 2's pictures | refuse those; they need M2's case anyway |
| Tiled memory regions and compressed depths change where a byte is | reading how copying back handles them, before stage 2 | not checked yet |
| Surfaces the title draws at twice the width for anti-aliasing | the same | not checked yet |
| A title writes pixels itself into an owner | M6 | a place in the order for guest memory's pixels |

## To decide

1. Stage 0 first, and nothing else until its numbers are in.
2. Whether the short cuts are kept is M4's answer, not a choice now.
3. Reading bits as another pixel size is refused unless M2 shows a title doing it.
4. Depth buffers under colours keep today's rules.

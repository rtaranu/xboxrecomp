# Splitting huge generated functions

Status: implemented as `--split-functions N` (`tools/recomp/function_split.py`,
tests in `test_function_split.py`), off by default. Measured on Fable
(2026-12-01), first with a scratch post-processor, then with this pass.

## The problem

MSVC's optimiser takes time that grows much faster than a function's size.
One generated function costs more than whole files of small ones:

| Fable function | Lines of C | Fully optimised compile |
|---|---|---|
| `sub_00609F4D` | 5,339 | 49 s (the other 1,010 functions in its file: about 1 s) |
| `sub_005AF37B` | 39,227 | not finished after 100+ CPU minutes |

MSVC's default answer is to skip optimisation for functions above an
internal size limit (somewhere between 2,200 and 3,400 lines of our
output). Those compile fast and run slowly: in `sub_00070F60` (5,933
lines, about 5% of Fable's game thread) every guest register access costs
about nine instructions (`_tls_index`, `gs:[58h]`, `imul`, `add`, load),
and the function is 3.5 times the size of its optimised form.
`XR_OPTIMIZE_HUGE` (`/d2OptimizeHugeFunctions`) lifts the limit, and the
build then takes hours.

Writing less C does not help by itself. Stripping the dead flag stores
(65% of them) saved 12% of compile time with identical machine code: MSVC
removes them early and cheaply. The size that matters is that of each
function after that cleanup.

## The change

The translator emits a function above a size threshold as chunks: static
functions of a few hundred lines each, plus a dispatcher under the
original name. Every function stays `void sub_X(void)`, so callers, the
dispatch table and manual overrides do not change.

```c
struct sub_X_st { uint32_t next; uint32_t ebp; int _cf; /* every local */ };
static RECOMP_NOINLINE void sub_X_c0(struct sub_X_st *_s);
static RECOMP_NOINLINE void sub_X_c1(struct sub_X_st *_s);
void sub_X(void)
{
    /* the prologue the translator emits today, unchanged */
    struct sub_X_st _st = { 0x10000u, ebp, _cf };
    while (_st.next) {
        switch (_st.next >> 16) {
        case 1u: sub_X_c0(&_st); break;
        case 2u: sub_X_c1(&_st); break;
        default: return;
        }
    }
}

static RECOMP_NOINLINE void sub_X_c1(struct sub_X_st *_s)
{
    uint32_t ebp = _s->ebp; int _cf = _s->_cf;        /* locals in */
    uint32_t _entry = _s->next;
    _s->next = 0;
    switch (_entry) {
    case 0x20000u: goto loc_00609F80;
    case 0x20001u: goto loc_00609FC2;
    default: return;
    }
    ...
    /* a jump to a label in another chunk */
    if (CMP_EQ(_fa, _fb)) { _s->ebp = ebp; _s->_cf = _cf; _s->next = 0x10000u; return; }
    ...
    return;                                            /* guest ret: next == 0 */
}
```

An entry ID is the chunk number (from 1) in the high 16 bits and the
label's index within the chunk below, so the dispatcher's switch is a jump
table however many chunks there are.

- **Locals.** Everything the prologue declares (`ebp`, `_flags`, `_fa`,
  `_fb`, `_fas`, `_fbs`, `_fca`, `_fcb`, `_cf`, the `_jf_` edge flags)
  moves into the struct. Each chunk copies them into locals on entry and
  back on a transfer, so inside a chunk they are registers again. Guest
  registers are globals already and need nothing.
- **Returns.** A chunk clears `next` on entry, so a bare `return;` in the
  body ends the guest function with no rewriting, and so does any future
  macro that returns. No runtime macro returns today.
- **Entries.** Each chunk's first label, and every label a jump from
  another chunk reaches, gets an entry ID. A mid-function entry variant
  (`_entry_into`, "entered at 0x...") is the same dispatcher started at
  that label's ID.
- **No inlining.** Chunks are `noinline` (`__declspec(noinline)` /
  `__attribute__((noinline))` as `RECOMP_NOINLINE` in `recomp_types.h`).
  Otherwise the optimiser may inline them back into the dispatcher and
  rebuild the huge function it was given them to avoid.
- **FPU macros.** `FP_STACK_MACROS` is emitted once before the chunks and
  `FP_STACK_UNDEFS` after the last.

### Where to cut

The scratch test cut at the first label after every 500 lines. The pass
reads the jumps from the C itself (every `goto` to a label of the function)
and does better:

1. **Size.** A chunk aims at about 500 lines (about 200 guest
   instructions); a function is split when it is over about 1,000.
   Measured: 4 chunks of 1,500 lines took 4.9 s, 11 of 500 took 1.3 s for
   the same function.
2. **Never inside a loop when avoidable.** A back edge that crosses a cut
   pays the transfer on every iteration. Among the candidate labels near
   the target size, prefer one that no back edge spans (the translator
   already finds back edges for `RECOMP_BACK_EDGE`).
3. **Fewest crossing edges.** Among those, the label that the fewest
   forward edges cross. The cut chosen within half a chunk of the target
   minimises `1000 x spanning back edges + 4 x spanning forward edges
   + 2 if not at a label + 8 x distance from the target / chunk size`.
4. **Straight-line code.** A single huge basic block (Fable's
   `sub_00605570`, 2,350 lines, one label) is cut between top-level
   statements, with a synthetic label, never inside a `do { } while (0)`
   or other braces.
5. **Spans that must not be cut:** between an `_icall_esp` save and its
   `RECOMP_ICALL_SAFE` (the save is a block-scoped declaration), inside
   any brace block, and between an `if (...) { }` line and the `else { }`
   line after it (the lifter writes its string ops' direction-flag test
   that way).

### Why a cut is exact, and what leaves a function whole

Every allowed cut is equally safe. The state code after a cut can depend on
is guest state (globals, which no cut touches), the prologue's
function-scope locals (carried in the struct) and block-scoped temporaries
(cuts fall only between top-level statements, so none spans one). The C
compiler checks the rest: a missed local, label or brace does not compile.

What can make a cut unsafe belongs to the whole function, not to a
position, so the pass checks it once and leaves the function whole:

- **A `setjmp` other than the C++ EH arm.** The `jmp_buf` holds the host
  frame of the code that armed it; a chunk returns long before a later
  chunk's call throws, and the `longjmp` would land in a dead frame.
- **A C++ EH arm inside a block.**

The C++ EH arm itself (`_arm_cxx_eh`, `if (setjmp(*recomp_cxx_eh_arm(esp)))
{ catch }`) is moved to the dispatcher, whose frame lives as long as the
guest function. In its place the chunk stores its locals and returns an arm
ID; the dispatcher calls `setjmp` and resumes the chunk at a label placed
after the arm. A throw from any chunk lands in the dispatcher, which runs
the catch on the locals in `_st`: `ebp = g_seh_ebp` becomes `_st.ebp = ...`,
a catch continuation's `goto loc_X` becomes `_st.next = <loc_X's entry>`, a
tail continuation and a lost catch return as before. Locals a chunk changed
since its last transfer are lost by the throw; after a `longjmp` C leaves
them indeterminate in the whole function too, and the catch sets the one it
uses (`ebp`).
- **A local's address** used other than as a call argument (`RC_ROT(...,
  &_cf, ...)` is fine: the pointer dies with the statement). A cast before
  `&` counts as unsafe.
- **A declaration at function level** in the body, or a prologue
  declaration the pass does not parse.

Each is counted in the generation summary (`left whole: ...`).

## Fable census (threshold 1,000 lines, 500-line chunks)

| | Count |
|---|---|
| Functions over 1,000 lines | 731 |
| Split | 727 (1 C++ EH, 3 single-block functions the scratch tool could not cut) |
| Chunks | 3,567 |
| Jumps that cross a chunk (static sites) | 17,760, plus one fallthrough per cut |

## Measured (MSVC 14.44, the build's flags)

With this pass (threshold 1,000): 736 functions split into 3,704 chunks,
1 left whole (C++ EH), 11,305 jumps between chunks (the scratch tool's
fixed cuts had 17,760). All 38 files compile in 8 min 5 s at the normal
setting, 16 at a time, every chunk optimised; a 45 s headless boot of the
linked exe ran clean.

Scratch splitter:

| | Whole | Split |
|---|---|---|
| `sub_00609F4D`, fully optimised | 49.1 s | 1.3 s |
| `sub_00609F4D`, normal build | 0.96 s, not optimised (1,053 KB) | 1.3 s, optimised (304 KB) |
| `recomp_0031.c`, fully optimised | 56.8 s | 5.4 s |
| `recomp_0028.c`, fully optimised | 100+ CPU min, killed | 17.3 s |
| All 38 files, fully optimised, 16 at a time, low priority | over an hour, killed on `recomp_0028.c` | 7 min 39 s, no errors |

For scale: a normal build today (huge functions left unoptimised) takes
about 4 minutes. The timings cover compiling the generated files only, not
the link or the rest of the project.

The optimised whole function is 271 KB; split, 304 KB. The extra 12% is
the copying of locals at chunk edges.

## Every game (2026-12-02)

Seven games, translator at 79a07d8c plus this pass, threshold 1,000. For each one:
the generated files only, 16 at a time, low priority, each game's Release flags,
with and without `/d2OptimizeHugeFunctions` ("huge"). Wall time; a cell was
stopped at 60 minutes. Every split exe boots headless like the whole one
(same log message kinds, same frame rate).

| Game | Split | Whole | Split, huge | Whole, huge |
|---|---|---|---|---|
| Splinter Cell | 1:55 | 2:25 | 1:53 | 6:37 |
| Halo | 1:14 | 1:24 | 1:13 | 2:13 |
| DOAX | 1:15 | 2:36 | 1:15 | 4:36 |
| MechAssault | 13:34 | 13:43 | 14:02 | 14:08 |
| Burnout 3 | 1:19 | 7:09 | 1:20 | 21:28 |
| Burnout 2 | 2:15 | 2:29 | 2:13 | over 60 min |
| Fable | 6:56 | 10:25 | 6:58 | over 60 min |

- Split, the huge flag costs nothing: no function is over its limit.
  Whole, it is what makes builds slow: Splinter Cell's `sub_00041320`
  (11,276 lines) takes 5.6 min alone, Burnout 3's `sub_00137F50` (7,558
  lines) 19 min, Fable's `sub_002793F6` (23,117 lines) 44 min before the
  stop.
- Without the flag, whole builds are still slower: functions just under the
  limit are optimised slowly (Burnout 3's `sub_00132D10`, 2,454 lines,
  7 min; split, the whole game takes 1:19).
- MechAssault did not gain at first: its slowest function, `sub_000F6B60` (3,081
  lines, 12.4 min), calls `setjmp`, so it was left whole, as were
  `sub_000DA690` and `sub_000F8F20` (about 9 min each with the flag).
  Since the arm moved to the dispatcher (above, 2026-12-02) they split
  too: MechAssault 89 functions split, none left whole, and the file
  holding `sub_000F6B60` compiles in 10 s (12.4 min whole).
- What is left after splitting is functions under 1,000 lines that are
  slow to optimise (Splinter Cell's `sub_001AA890`, 954 lines, about 60 s;
  Fable's `sub_0010D480`, 929 lines, 150 s). A lower threshold would catch
  them; not measured.
- Generated objects are 2-30% smaller split (Fable 291 → 203 MB), because
  the unoptimised huge functions are gone.

## Runtime cost

A transfer is: store the locals, return, the dispatcher's compare chain,
a direct call, load the locals, a switch. About 15-25
instructions, against the nine per register access an unoptimised huge
function pays today. Code that stays inside one chunk pays nothing.
Hot loops are the risk, which is what cut placement rule 2 is for.

Fable's game thread today, for comparison: `sub_00070F60` (5,933 lines,
about 5% of the thread) is unoptimised and would be split;
`sub_00074200` (2,226 lines, about 10%) is optimised today and would be
split too. Both need a before and after profile at the same spot.

## Option and rollout

- One generation option, `--split-functions N` (lines of C; 0 = off):
  functions over N lines become chunks of about N/2. Default off until
  verified, then on. Independent of every other option.
  `XR_OPTIMIZE_HUGE` becomes unnecessary for split output and stays as it
  is.
- The function's header comment says it was split and into how many
  chunks; the generation summary reports totals and anything left whole.
- Chunk symbols (`sub_X_c3`) show up in profiles and crash stacks under
  the guest function's name.

## Plan

1. Translator: emit chunks for functions over the threshold, with the cut
   rules above; `RECOMP_NOINLINE` in `recomp_types.h`. Unit tests in
   `tools/recomp/test_function_split.py`: entries and returns, cross-chunk
   jumps both ways, switch tables whose arms are in other chunks, locals
   carried across, C++ EH arms in the dispatcher (a real longjmp from each chunk), mid-function entry variants,
   straight-line cuts.
2. Fable: regen with the option, full build time (normal and
   `XR_OPTIMIZE_HUGE`), exe size, headless boot, then a play test and ETW
   of the game thread at the town spot against the current exe.
3. The other titles (Splinter Cell, DOAX, MechAssault, Halo, Burnout 3,
   Burnout 2): regen, build, boot.
4. Default on; upstream candidate (ask first).

## Not in scope

Thread-local guest registers (about a third of the instructions in
Fable's optimised hot functions) and `volatile` guest memory are a
separate translator question: keeping registers in locals inside a
function. Splitting makes that easier, since smaller functions keep
locals in host registers.

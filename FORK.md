# This fork

[sp00nznet/xboxrecomp](https://github.com/sp00nznet/xboxrecomp) with the
changes its recompiled games need. Since 2026-12-10 it no longer follows
upstream's releases: `integration` stands on upstream v0.18.0, takes later
upstream commits one at a time, by choice, and keeps its own versions of
what upstream merged from it. This file is fork-only and never goes
upstream.

## Branches

| Branch | What it is |
|---|---|
| `main` | Upstream's `main`, unchanged. Nothing is committed here; it only fast-forwards. It is where picks are read from; `integration` is no longer rebased onto it. |
| `integration` | Upstream v0.18.0 (37b61d58), then the upstream commits picked since (below), then ours. The games pin commits on it (`TOOLKIT_COMMIT`), below this file's commit. Rebuilt 2026-12-10 this way: tip before, tag `integration-2026-12-10`; the same tree squashed, tag `integration-2026-12-10-squashed`. Rebuilt 2026-11-28 from v0.18.0 before that (tag `integration-2026-11-28`). |
| `pr/<name>` | One upstream pull request each, cut from `main`, often with a test the integration commit lacks. Rebased and force-pushed freely. |
| `integration-<date or version>` (tags) | The integration branch's tip before each rewrite, so a game pinned to an older commit can still fetch it. |

## Working rules

- New work starts on `integration` (or a topic branch on `integration^`),
  where the games can test it. One concern per commit, so it cherry-picks
  cleanly onto a `pr/<name>` branch from `main`.
- Upstream is not merged as a whole. Each later upstream commit is read
  on its own, and one worth having is cherry-picked with `-x` onto
  `integration^` (or ported by hand when it does not apply, saying so in
  its message), with this file replayed on top. The picked list below
  records it. `tools/fork/rebuild-integration.sh`, which rebased onto
  `main`, is retired.
- Before force-pushing a rewritten branch, push its tag: older pins must
  stay reachable on GitHub.
- Run `tools/fork/test-all.py` from a developer prompt once before each
  push of this branch, not after every commit (about 90 seconds, in
  parallel; `pip install pytest-xdist` for pytest's share): every
  test project and pytest, not only the two the root build covers. A renderer or kernel call a test does not
  stub breaks only that test's link, and nothing else notices.
- Games pin `integration^`, the last commit before this file, never this
  file's commit: it is amended and replayed on top at every change, so its
  hash never lasts. Moving this file then needs no tag and no re-pin.
- Keep the tables below current: a row per commit, updated when a PR
  opens, merges or closes. A commit of ours that upstream merges keeps its
  row: this branch keeps its own version.

## Picked from upstream

On v0.18.0, picked 2026-12-10 from v0.19.0 with `git cherry-pick -x` (each
message names its upstream commit), in upstream's order.

| Commit | Upstream | PR | Change |
|---|---|---|---|
| 5c468071 | 9a7f1fd8 | #356 | apu: user-interactive QoS for the frame thread on macOS |
| e9a734c4 | 7b0dec4b | #356 | apu/sdl2: keep the device paused until the queue holds the low mark |
| 9441d3b3 | 875a825c | #387 | apu: queue front-end methods while it is trapped on an idle voice |
| f98191c0 | f6bd4aae | #387 | apu: cut a self-linked idle voice out of its list |
| a48096d0 | 25af649c | #387 | tests/apu_vp: front-end queue while trapped; self-linked idle voice |
| f0ed62e5 | fcf1dbb2 | #387 | apu: a method between the resume and the drain runs the queue first |
| 1f8336a7 | d7e46343 | #355 | nv2a: clamp interpolated depth to the zeta range |
| 02ff35b7 | 016ce712 | #355 | nv2a: clamp interpolated depth to the triangle's own range, not the zeta range |
| 0b3f3c1f | 0c1b2264 | #347 | translator: a switch table's padding does not cut its function short |
| 96b0983d | d19ff3fe | #397 | fix(recomp): keep reading a switch table past a null slot |
| 7c5902ca | e9122255 | #348 | lifter: narrow div/idiv, cwd, register xadd, and CF after rol/ror |
| b9123566 | a3505484 | #350 | lifter: lift pminub, pmaxub, pmulhuw and maskmovq on mm registers |
| f87f2d6f | 7709481b | #348 | conformance: drop #348's second recomp_unimpl |
| 9632c1ef | b4271776 | #348 | lifter: 32-bit div/idiv read the divisor once |
| eba25230 | 451a8847 | #353 | lifter: lift fninit, fnstenv/fldenv, fxsave/fxrstor and fxtract |
| e430b076 | 2271aabc | #345 | tools: link -lm after sources, and catch math macros that expand to builtins |
| 06c176f0 | 8d315f85 | #345 | tools: drop -l flags when clang targets the MSVC ABI |
| b2cc3838 | c5a3256c | #349 | conformance: run the snippet phase on a Linux host with gcc -m32 |
| 657b8247 | dc94e85d | #352 | templates: optional --toml path that emits a game.toml |
| 187aa348 | 48ac37f6 | #352 | tools/new_game: a quoted name stays valid TOML; bad arguments leave no copy |

Ours, made with the picks (they sit among them, before the table below):

| Commit | Change | Status |
|---|---|---|
| 4624b7cf | nv2a: clamp interpolated depth to the triangle's own range (016ce712's code) | upstream's code, from its merge b98867d6: the picked 016ce712 carries only its test |
| c793e14e | nv2a: the CPU rasteriser culls past the clip limits, or clamps to them | not sent (as a real Xbox does: `conformance/depth_title` v9 on the `depth-title` branch; tests/nv2a_clip_limits) |

Left out of v0.19.0, on purpose:

- #344 (XAudio2 6 x 512 buffers) and its comment d325a04c: every game's
  audio 21 ms later, for a crackle measured on one game in upstream's own
  presenter, before v0.18.0's per-frame pacing. Crackle here gets a fix in
  the pacer.
- #354 (CPU combiner fast paths): the games draw with the Vulkan renderer.
- #388 (vblank-ack checks, Ke shadow scans): speed only, not measured on
  these games, and it conflicts with the one guest CPU (203c3e0f).
- #383 `RECOMP_MUTE` and 825b0996: `RECOMP_AUDIO_MUTE` does it.
- #384 (F-key presses between frames): conflicts with the overlay menu.
- #389 (pad movies) and 8dfb06b2: pad scripts and routes do it.
- #351 (cmpxchg8b): b2599f84 lifts it, with xchg and the lock forms.
- Our own PRs as upstream merged them: ours are kept (status "merged in
  v0.19.0" below). Upstream's follow-ups to them: 0f3c1af9 and c57f570b
  ported by hand (8e00eb40, ee580359); 58cd0263 is moot, its mode is gone
  (d9cc71f8); b31a4eb7 stubs a test (nv2a_near_clip) not carried here.
- The release and credits commits (e71693bb, 246eab09).

## Status of each commit

Ours on top of the picks, 2026-12-10, oldest first. "Merged in v0.19.0"
was taken upstream and stays here as our own commit (upstream's copy may
differ and is not picked); "closed" was turned down; "not sent" is meant
for upstream but has no PR; "fork-only" stays here. "Applies to `main`
alone" was checked 2026-11-30 against v0.18.0. Squashed 2026-12-10: a
commit that folds in others names them, with their old hashes, in its
message (tag `integration-2026-12-10`). Not listed: this file's commit.

| Commit | Change | Status |
|---|---|---|
| 551933b1 | pb_exec: transform inline and immediate batches in fixed-function mode | merged in v0.19.0 (#359, `pr/pb-exec-inline-ffp`) |
| 76f958d7 | nv2a: the CPU rasteriser reads AY8 textures | merged in v0.19.0 (#360, `pr/nv2a-ay8`) |
| b7e48d80 | vsh: a position written in part has 1 for its w | merged in v0.19.0 (#361, `pr/vsh-position-w`) |
| c06b1f97 | nv2a: emission and ambient from the vertex's colours | merged in v0.19.0 (#362, `pr/ffp-color-material`) |
| 39d300b8 | nv2a: texture matrices in the fixed function | merged in v0.19.0 (#363, `pr/ffp-texture-matrix`) |
| 6a321ff2 | nv2a: reflection, normal and sphere map coordinates in the fixed function | merged in v0.19.0 (#364, `pr/ffp-texgen`) |
| b60942f7 | pb_exec: the verbose switch is read once, not for every draw | merged in v0.19.0 (#365, `pr/pb-exec-runs`) |
| 257ca3cf | pb_exec: indices and inline vertices taken in runs | merged in v0.19.0 (#365, `pr/pb-exec-runs`) |
| 389f00d1 | kernel: read-only opens use the host cache despite no-buffering | merged in v0.19.0 (#366, `pr/read-only-host-cache`) |
| 8eea3316 | apu: only a trap writes FEDECMETH/FEDECPARAM | merged in v0.19.0 (#367, `pr/apu-fedec-trap-only`) |
| db32c3a4 | nv2a: the pushbuffer scan stops at the end of the window | merged in v0.19.0 (#368, `pr/pb-scan-window-end`) |
| 8fed7259 | nv2a: follow the ring's JUMP when the pushbuffer wraps | merged in v0.19.0 (#369, `pr/pb-scan-wrap-jump`) |
| feef0570 | nv2a: a batch below the threads' threshold counts one worker on Windows too | merged in v0.19.0 (#371, `pr/raster-last-workers`) |
| 7c30a96d | nv2a: the fixed function divides by w as D3D's programs do | merged in v0.19.0 (#372, `pr/ffp-position-rcc`) |
| 74512db0 | nv2a: the CPU rasteriser samples depth textures with the shadow compare | merged in v0.19.0 (#373, `pr/cpu-shadow-map`) |
| 4c6b6b53 | nv2a: a depth buffer read as a colour texture gives its depth words | merged in v0.19.0 (#374, `pr/depth-as-color`) |
| 27859f8a | nv2a: the CPU rasteriser applies polygon offset to filled triangles | merged in v0.19.0 (#375, `pr/cpu-poly-offset`) |
| 56cd08fd | nv2a: the CPU rasteriser interpolates colours and fog in perspective | merged in v0.19.0 (#376, `pr/persp-color`) |
| d96f3e07 | nv2a: trap software methods to the title's graphics interrupt | merged in v0.19.0 (#377, `pr/pgraph-trap`) |
| f4c6f5a5 | nv2a: a trap's wait answers the PFB flush as it appears | merged in v0.19.0 (#377, `pr/pgraph-trap`) |
| 2e3b2689 | kernel: room for 32 live worker stacks, not 8 | merged in v0.19.0 (#378, `pr/thread-stacks`) |
| fbf7fa73 | kernel: stop with a message when a worker gets no stack | merged in v0.19.0 (#378, `pr/thread-stacks`) |
| 3c3ff188 | kernel: RtlTryEnterCriticalSection takes the lock Enter and Leave use | merged in v0.19.0 (#379, `pr/cs-tryenter`; its guest-bytes half left here with that mode, d9cc71f8) |
| 26a0c42b | kernel: RECOMP_CS_WATCH traces one lock in either mode | merged in v0.19.0 (#379, `pr/cs-tryenter`; here only the host-lock mode is left, d9cc71f8) |
| a2eb4e0c | tests: the segment test takes the executor's runs | not sent (after #365 and #368, whose code it tests) |
| 0113aab7 | kernel: relaunch the process when the title launches its own XBE | not sent (applies to `main` alone) |
| 80ef0880 | nv2a: keep the pattern object's colour register in both walks | not sent (needs an earlier commit) |
| 406f5d3d | nv2a: the software GPU runs 2D image blits | not sent (needs an earlier commit) |
| 50fbd066 | kernel: D3D's software method 5 wakes its far-fence wait | not sent (check against #377 first) |
| 531208bc | nv2a: keep the colour clear value in PGRAPH 0x40186C | not sent (needs an earlier commit) |
| 35452891 | kernel: an event the title sets itself is an event | not sent (needs 50fbd066) |
| 13c662e6 | kernel: guest-bytes critical sections do not lose a wakeup | merged in v0.19.0 (#382); its code went with the guest-bytes mode, d9cc71f8 |
| 40094429 | kernel: RECOMP_VIDEO adds letterbox, 720p and 1080i to the dashboard's video flags | not sent (applies to `main` alone) |
| 8a026c10 | C++ exceptions: dispatch MSVC throws to their catch blocks | not sent (announce first, likely behind a switch) |
| 1a50e66a | kernel: memory model 2, in a file of its own (not called yet) | not sent (memory model 2: `pr/mem-model2`, to propose as opt-in) |
| ef206ae6 | kernel: RECOMP_MEM_MODEL=2 turns on memory model 2 | not sent (memory model 2) |
| 39501023 | tests: memory model 2 beside the classic model | not sent (memory model 2) |
| 038dadf6 | kernel: memory model 2 fills the contiguous window from the top | not sent (memory model 2) |
| 202e8dc1 | kernel: count the RAM the console would be using | not sent (memory model 2) |
| 37303df5 | kernel: under memory model 2, MmQueryStatistics reports the RAM really left | not sent (memory model 2) |
| 245b73f7 | docs: memory model 2, its design, the branch and what was played | not sent (memory model 2) |
| f22da833 | kernel: memory model 2 is the default on Windows | fork-only (memory model 2 on by default; the PR keeps it opt-in) |
| d36e7248 | kernel: [MEM] reports the most a title holds at once against the console's RAM | not sent (memory model 2) |
| 077431a9 | nv2a: back ends can take batches before transform | not sent (Vulkan renderer: talk on #306/#346 first) |
| a3a2d58b | nv2a: a batch back end may answer visibility tests | not sent (Vulkan renderer) |
| c4666f33 | nv2a: a clear hands the register file to a batch back end | not sent (Vulkan renderer) |
| d2b701dc | nv2a: a batch back end can ask for a fixed-function batch's positions | not sent (Vulkan renderer) |
| 7799b854 | vsh: colours of a back face and the point size | not sent (Vulkan renderer) |
| 51748e3f | nv2a: a batch back end is told when contiguous memory is freed | not sent (Vulkan renderer) |
| 76ca8633 | fb_present: let a host renderer present to the window | not sent (Vulkan renderer) |
| 2d3631b7 | fb_present: a window for a renderer that presents to it | not sent (Vulkan renderer) |
| a6975c8c | kernel: whether the title's display mode is a widescreen one | not sent (Vulkan renderer) |
| 19bc7b94 | nv2a: the vblank a paced flip is due on | not sent (frame pacing; applies to `main` alone) |
| 27a8d7b7 | nv2a: a back end may show its picture without guest memory | not sent (Vulkan renderer) |
| ab0aec1c | kernel: page protection over the contiguous window | not sent (Vulkan renderer) |
| 6d591c79 | kernel: the dashboard's widescreen setting, for a host that keeps its own | not sent (Vulkan renderer) |
| a265aea3 | nv2a: a Vulkan rasteriser for the pushbuffer executor | not sent (Vulkan renderer) |
| 96d0e9dc | nv2a_vk: run 2D image blits | not sent (Vulkan renderer) |
| 7cbf6720 | nv2a: capture a frame's commands and replay them offline | not sent (Vulkan renderer: frame capture) |
| 5b62741f | nv2a-replay: draw a captured frame on Vulkan | not sent (Vulkan renderer: frame capture) |
| 3cd4f77f | nv2a_capture: write the DMA map as it is learnt, flush each frame | not sent (Vulkan renderer: frame capture) |
| 8caa0e0c | nv2a_capture: the start after a relaunch, and 2D copies | not sent (Vulkan renderer: frame capture) |
| c753f541 | nv2a_capture: save a depth buffer's memory when first drawn into | not sent (Vulkan renderer: frame capture) |
| a9872364 | nv2a_vk: pictures to the window with Vulkan | not sent (Vulkan renderer) |
| 4a423348 | nv2a_vk: copy pictures back never, always or when the title looks | not sent (Vulkan renderer) |
| 39ee301d | nv2a: where a frame's time goes (RECOMP_PERF_LOG) | not sent (profiling; needs an earlier commit) |
| 77220914 | input: an overlay on the window can hold the keyboard and mouse | not sent (Vulkan renderer) |
| c07e2cf3 | video: xbox_FramebufferWindowFullscreen, to switch borderless fullscreen from a host renderer | not sent (Vulkan renderer) |
| 83691689 | nv2a_vk: a performance panel (F10), a settings menu (F1) and nv2a.ini | not sent (Vulkan renderer) |
| f0aae86e | tools: rebuild-integration.sh rebases the fork's branch onto upstream main | fork-only (retired 2026-12-10: the branch no longer rebases onto upstream) |
| 9885f88f | apu: the trace never makes the audio wait on stderr | closed (#370, `pr/apu-trace-buffered`; to resubmit after a MechAssault retest started with `cmd /c`) |
| 0ace1078 | xaudio2: RECOMP_AUDIO_MUTE=1 silences the output | fork-only (debug) |
| 0cf88886 | apu: RECOMP_APU_SSL_TICK=0, no sample-limit interrupt | fork-only (debug) |
| fef57723 | apu: RECOMP_APU_SSL_LOG times a stream voice's segment lists | fork-only (debug) |
| 0a797d91 | apu: count the sequencer holds that run out (RECOMP_APU_SEQ_HOLD_US) | fork-only (debug) |
| 1dae6d73 | apu: count the races between a title's methods and the frame thread | fork-only (debug) |
| 67f07e05 | apu: RECOMP_APU_AUDIT lists the voices periodically | fork-only (debug) |
| bdd2035b | apu: mcpx_apu_vp_dump, every listed voice with its last voice command | fork-only (debug) |
| c9f87539 | usb: part-throw sticks in pad scripts | fork-only (debug) |
| a1aa4bbd | kernel: the per-read [READ] line only under RECOMP_LOG_READS=1 | fork-only (debug logging) |
| 83348373 | kernel: KeBugCheck logs its call site and the stack above it | not sent (applies to `main` alone) |
| 2d1d0a2a | usb: report an OHCI ISR that runs 50 ms or longer | fork-only (debug) |
| e4936600 | nv2a: the DMA walk logs when it gives up and skips to PUT | fork-only (debug logging) |
| d8fcda5e | nv2a_vk: nv2a_vk_textures_written, for texels the title writes mid-frame | not sent (Vulkan renderer) |
| 303bd260 | kernel: RECOMP_ETH_LINK=0 reports no Ethernet link | merged in v0.19.0 (#381, `pr/eth-link`) |
| cbec0db8 | kernel: the extended VMA range goes from the placeholder window straight to guest_vmem | not sent (needs an earlier commit) |
| 4836cc80 | kernel: start the Vulkan renderer once every guest range is mapped | not sent (Vulkan renderer) |
| 32a7e9d8 | kernel: a frame capture can be asked for by a call and take one frame in K | not sent (Vulkan renderer: frame capture) |
| d69316d4 | nv2a_vk: F8 captures a frame, and the menu sets what a capture covers | not sent (Vulkan renderer: frame capture) |
| d1a95f00 | nv2a_vk: visibility answers keep up with a thousand queries a frame | not sent (Vulkan renderer) |
| 8fbff631 | kernel: fixed-function vertices are skinned (SET_SKIN_MODE) | not sent (fixed function, after #359-#364) |
| e60e433d | kernel: fixed-function vertices carry a fog distance (SET_FOG_GEN_MODE) | not sent (fixed function, after #359-#364) |
| eec46680 | kernel: a vertex an index list names again is transformed once | not sent (fixed function, after #359-#364) |
| 8890b8ba | nv2a_vk: fixed-function vertices are transformed on the GPU | not sent (Vulkan renderer) |
| a017863d | kernel: the CPU rasteriser keeps a stencil | not sent (CPU rasteriser, after #372-#376) |
| 4d61bbe2 | kernel, nv2a_vk: a fixed-function vertex near w = 0 is clipped, not dropped | not sent (its kernel half, with 77a84af0; the rest goes with the Vulkan renderer) |
| c657a9a4 | nv2a_vk, nv2a_replay: show the width drawn, not the pitch's padding | not sent (Vulkan renderer) |
| f35a080c | kernel: count the pushbuffer inventory only when it is printed | fork-only (debug logging) |
| 224c5858 | nv2a: nv2a_pb_flip_count, the title's flips so far | fork-only |
| bc652e0e | nv2a_vk, kernel: frame capture switches on and off in the menu | not sent (Vulkan renderer: frame capture) |
| 810591c0 | kernel, nv2a_vk: a capture's frame count is the frames it saves | not sent (Vulkan renderer: frame capture) |
| 06516acd | nv2a_replay: read the shown picture in the format it was drawn in | not sent (Vulkan renderer: frame capture) |
| 0ab7dbc4 | nv2a_pb_exec: the CPU rasteriser keeps a 16-bit surface's own format | not sent (CPU rasteriser; conflicts with #346) |
| 57d3de69 | nv2a_pb_exec: snap positions to 1/16 pixel, top-left fill rule | not sent (CPU rasteriser; applies to `main` alone) |
| 77a84af0 | nv2a_pb_exec: a near-plane clip keeps a far corner's weight | merged in v0.19.0 (#394, `pr/near-clip-weight`, with a new test, tests/nv2a_near_clip) |
| eca61470 | tests/nv2a_vk: run only the tests named on the command line | not sent (Vulkan renderer) |
| 166f75ce | nv2a_vk: one pass places overlapping surfaces on the card | not sent (Vulkan renderer) |
| 1de028ec | docs: one rule for overlapping surfaces, design and results | not sent (Vulkan renderer) |
| 308ba6e9 | nv2a: RECOMP_FLIP_INTERVAL forces the vblanks a flip is held for | not sent (frame pacing, after 19bc7b94) |
| ff5b012d | nv2a_vk: frame rate in the settings menu's Debug tab | not sent (Vulkan renderer) |
| 611c8674 | kernel: a read on an asynchronous file leaves its position alone | merged in v0.19.0 (#393, `pr/async-read-position`, rebased onto main as 1e2fc3a1) |
| 02d0d3ce | nv2a: no log line every 200 draws | fork-only (debug logging) |
| 5f5c3878 | nv2a_vk: a new surface's shadow starts as zeros | not sent (Vulkan renderer) |
| efa97a55 | nv2a_vk: no freed range is forgotten | not sent (Vulkan renderer) |
| 5024c791 | nv2a_vk: a state's own pipeline shades as the one for any state | not sent (Vulkan renderer) |
| d8c6ba91 | nv2a_pb_scan: the DMA walk samples the flip hold's vblank | not sent (changes pacing under `RECOMP_PB_WALK=dma` with `RECOMP_FLIP_PACING`; played in Burnout 3) |
| 0e206ff8 | nv2a_pb_exec: inline arrays size short attributes as they are read | fork-only (no game or capture sends such a batch: 0 in 139 local captures, 8 games) |
| d40b2857 | nv2a_pb_exec: a flip presents the frame buffer its swap named | not sent (no capture has a frame where it changes the picture) |
| eedfe6ed | nv2a_pb_exec: say when a batch is cut at the executor's limits | not sent |
| ab68a8eb | fb_present: the window takes the exe's icon | fork-only |
| e6d87a06 | nv2a: the DMA walk stops at a held flip | not sent (`RECOMP_FLIP_STOP=0` turns it off; played in Burnout 3, fixes the paired frames) |
| 19e2d918 | nv2a_vk: with touch copy-back, textures are compared again after a touch | not sent (only with `RECOMP_NV2A_VK_COPYBACK=touch`; for Fable's character build, not played yet) |
| 4a608e2e | kernel: answer the kickoff's PFB flush at every command | not sent (`RECOMP_KICK_ANSWER=0` turns it off; measured in Fable: the title's wasted KickOff spin 3.8 to 0.8 ms a frame) |
| 2e12b24d | kernel: decode PGRAPH trap-page writes instead of stepping them | not sent (with `RECOMP_PGRAPH_TRAP=1` only; `RECOMP_PGRAPH_DECODE=0` turns it off; measured in Fable: interrupt thread CPU down 63%, the title parked 2.4 to 0.6 ms a frame) |
| 1858d96d | recomp: --split-functions emits huge functions as chunks | merged in v0.19.0 (#392, `pr/split-functions`, which also has 6c7d7239's fixes; without the EH part, 8b40d1ed; ten-game compile table in the doc) |
| 8b40d1ed | recomp: --split-functions splits C++ EH functions, arm in the dispatcher | not sent (left out of #392: needs 8a026c10, fork-only; played in Splinter Cell and MechAssault) |
| 63bf048d | nv2a_vk: make the window's swap chain when the window opens | not sent (Vulkan renderer; played in MechAssault: smooth intro movies) |
| 6c7d7239 | recomp: --split-functions never cuts between an if and its else | merged in v0.19.0 (#392, with 1858d96d) |
| fc56e5aa | tests/nv2a_vk: stub xbox_FramebufferWindowOnOpen | not sent (with 63bf048d) |
| 4f0e2a3e | nv2a_vk: tidy the window's open on its own thread (6db0b0b2) | not sent (with 63bf048d; draw and present tests pass) |
| 9b7de193 | nv2a_vk: stop the window's GDI drawing before the present thread starts | not sent (Vulkan renderer; replaced by 2a514ffc) |
| 719ccaf4 | tests/nv2a_vk: wait for the swap chain made after the window opens | not sent (with 63bf048d) |
| c418e44e | nv2a_replay: stub the window and input hooks the renderer now calls | not sent (with 63bf048d and 83691689; replay links again) |
| 71ea1080 | tests: stub xbox_Nv2aAckKickoff in the pushbuffer walk and segment tests | not sent (with 4a608e2e) |
| 747c7b13 | tools/fork: test-all.py builds and runs every test project and pytest | fork-only |
| 0f223f26 | nv2a_vk: the widescreen setting is on unless chosen off | not sent (Vulkan renderer; played in Burnout 3: 16:9) |
| b8f7812e | nv2a_vk: RECOMP_NV2A_VK_PANEL_MS, how often the panel is summed and redrawn | not sent (Vulkan renderer) |
| 59d47a30 | tests/nv2a_vk: each draw test on its own, deterministic, side by side | not sent (Vulkan renderer) |
| 813b31f4 | tests/kernel_wait_log: each run writes a stderr file of its own | merged in v0.19.0 (#386, `pr/parallel-safe-tests`) |
| b166d988 | tools/recomp: compiled test fixtures keep their objects to themselves | merged in v0.19.0 (#386, `pr/parallel-safe-tests`) |
| 1e5b8961 | tools/conformance: split the MSVC listing into functions once | merged in v0.19.0 (#385, `pr/listing-procs`; fpdiff 45.7 s to 9.6 s, same bytes for all 1475 cases) |
| ba4dfd2f | tools/fork: test-all.py runs projects, their tests and pytest in parallel | fork-only |
| f2b43264 | tools/fork: test-all.py runs the timed tests alone, after the rest | fork-only |
| 924ac76f | disasm: build each section's bytes once | merged in v0.19.0 (#390, `pr/disasm-tail-probe-caches`; Fable disasm 754 to 315 s, same output) |
| 32dc2333 | recomp: decode each function once | merged in v0.19.0 (#391, `pr/recomp-decode-once`; recomp 17% faster, same output) |
| 53cdab5f | nv2a_vk: with no depth buffer, cut at SET_CLIP_MAX, not the format's largest depth | not sent (Vulkan renderer; brings back a title's character shadows) |
| dca8e62f | nv2a_replay: --mem writes guest memory after the replay | not sent (Vulkan renderer) |
| 1d7c546e | tests/guest_cpu: three checks test the lock's choice, not the host's timing | merged in v0.19.0 (#395); its checks went with the code the one guest CPU removed (f66ff59c) |
| e542d6a0 | nv2a_vk: RECOMP_NV2A_VK_SHOT, a picture of the window on request | not sent (Vulkan renderer) |
| e11ff460 | nv2a_vk: count the executor's slow calls in the stats line | not sent (Vulkan renderer) |
| 3b4dfa34 | nv2a: when the back end submits, a quiet time for reports and a rhythm | not sent (Vulkan renderer) |
| af5416a2 | nv2a_vk: several samples for a depth buffer a title also anti-aliases | not sent (Vulkan renderer) |
| ce8e2a10 | nv2a_vk: a depth buffer over a surface's pixels takes them as its depths | not sent (Vulkan renderer) |
| 811ad381 | nv2a_vk: exact depth, an opt-in switch for surfaces a few depth steps apart | not sent (Vulkan renderer; needs shaderFloat64 and fragment shader barycentrics) |
| b0a4ef8c | apu: an audio smoke test, marks and their signatures | not sent (upstream candidate; found Burnout Revenge's DSP reset loop) |
| 3a89f8da | nv2a_vk: the audio smoke test's Audio tab, and Pause to mark | not sent (Vulkan renderer) |
| 3613ebeb | tests/nv2a_vk: the held-flip check only counts when it looked within DUE_MS | not sent (Vulkan renderer) |
| e393c11d | nv2a_replay: --bmp-full writes the shown surface at the drawing scale | not sent (Vulkan renderer) |
| 3f9b0816 | nv2a_vk: drawn larger, flat pictures one texel to a pixel sampled as at 1x | not sent (Vulkan renderer) |
| 783e2283 | kernel: a new thread's TIB starts at its own IRQL, not the main thread's | merged in v0.19.0 (#396, `pr/tib-irql`, rebased onto main as a0e0462a with tests/kernel_thread_tib; MechAssault's KeBugCheck 0xA at a mission-end save, 0 in 4 mission ends after) |
| 796786b2 | kernel, nv2a_replay: a capture's address table by page | not sent (Vulkan renderer: frame capture; OutRun 2 slowed down while capturing, gone after) |
| ced364e0 | nv2a_vk: the F1 menu in three tabs, Basic, Advanced and Audio | not sent (Vulkan renderer) |
| d11cd92c | kernel: a thread made with CreateSuspended waits for its first resume | not sent |
| b2599f84 | recomp: xchg with memory, lock-prefixed forms and cmpxchg8b lift atomically | not sent (changes what every title lifts at its next regen) |
| a2305de6 | kernel, recomp: cli, sti and IF in EFLAGS hold interrupt routines and DPCs off | not sent |
| e3306ad4 | kernel: KeGetCurrentThread returns the calling thread's object | not sent |
| ddc459db | kernel: a thread's TLS block is exactly TlsDataSize below its top | not sent |
| 22d48790 | kernel: NtSignalAndWaitForSingleObjectEx, and release counts as the console's | not sent |
| 2a514ffc | nv2a_vk: the window draws the framebuffer itself until the first picture | not sent (Vulkan renderer; replaces 9b7de193) |
| 81532c05 | kernel: interrupt vectors, levels and the tick count as the console gives them | not sent |
| 543b5978 | kernel: the guest CPU's scheduler as plain logic (kernel_sched.c) | fork-only (the one guest CPU) |
| e17d563d | kernel: guest threads, interrupts and DPCs on one guest CPU (RECOMP_CPU=one) | fork-only (the one guest CPU) |
| 203c3e0f | kernel, recomp: one guest CPU, device waits at poll loops | fork-only (the one guest CPU) |
| f66ff59c | kernel: one guest CPU is the only model | fork-only (the one guest CPU; removes the DISPATCH gate and RECOMP_CPU) |
| d9cc71f8 | rtl: every critical section is a host lock of its own (RECOMP_CS_MODE removed) | fork-only (the one guest CPU) |
| 1f200f29 | kernel: a worker is always its own thread (RECOMP_WORKERS removed) | fork-only (the one guest CPU) |
| 7b86fd3d | kernel: vblanks are off or the 60 Hz schedule (the ~50 Hz tick removed) | fork-only (the one guest CPU) |
| fe6b6747 | conformance: the one-guest-CPU stress title, with its console reference (v9) | fork-only (the one guest CPU) |
| c34287c3 | docs: one guest CPU, design and as built | fork-only (the one guest CPU) |
| 47ff9c0e | test-all: vblank_ack runs alone after the parallel batch | fork-only |
| ff89ae2f | test-all: run nv2a_vk's tests once untimed before its ctest | fork-only |
| f7debf23 | test-all: nv2a_vk's tests four at a time | fork-only |
| f9315480 | nv2a_replay: --frames writes every frame shown, in one pass | not sent (Vulkan renderer: frame capture; supersedes `replay-every`) |
| d6a966d7 | conformance: the stress title's reference is a real Xbox (kernel 5101) | fork-only (the one guest CPU) |
| 6efe4395 | conformance: the stress-test title is now kernel_threads | fork-only (the one guest CPU) |
| bb10c829 | docs: the one-guest-CPU docs are for maintainers; the hardware is the only reference | fork-only (the one guest CPU) |
| 37bb2beb | nv2a_replay: one file a part, --full for the pictures, an option table | not sent (Vulkan renderer: frame capture; `--full` replaces `--bmp-full`) |
| 24d3f394 | nv2a_vk: fog factor per pixel, ABS modes on the distance | not sent (Vulkan renderer; as measured on a console) |
| 350c74b4 | nv2a_vk: exact depth adds a polygon offset as the console does | not sent (Vulkan renderer; as measured on a console) |
| f0e47e52 | nv2a_vk: name the pipeline key's bits; a function picks the shaders | not sent (Vulkan renderer; no change in output) |
| d92b7916 | nv2a_vk: texture_place in parts: checks, the image, each part | not sent (Vulkan renderer; no change in output) |
| 4cdc1f85 | nv2a_vk: draw in steps: vertices, primitives, depth, key, stream | not sent (Vulkan renderer; no change in output) |
| 0823bf19 | conformance: kernel_threads v11, results at the end, and its console reference | fork-only (the one guest CPU) |
| 4753eb51 | kernel: a thread's end keeps the idle CPU for a higher waiter | fork-only (the one guest CPU) |
| 8e00eb40 | nv2a: #374's depth-texture check resolves each buffer's address once | merged in v0.19.0 as upstream's follow-up to #374 (0f3c1af9), ported by hand; also covers our stencil lookup |
| ee580359 | kernel: #393's position save goes through the kernel's own file calls | merged in v0.19.0 as upstream's follow-up to #393 (c57f570b), ported by hand; fixes the POSIX build |
| 60668fbc | usb: rumble trace line gives the host time in ms | not sent |
| cc43ce9a | input: console-like rumble mapping, off by default | not sent (the starts measured on original pads; tests/input_rumble_map) |
| bba66b04 | nv2a_vk: Rumble tab in the F1 menu | not sent (Vulkan renderer's menu) |
| cb0fc165 | kernel: AvSendTVEncoderOption's option 2 is closed captions, not a mode set | not sent (found by reading; the rest of the option table still differs from nxdk's and Cxbx-Reloaded's list) |
| 1de94a5c | kernel: the vblank rate of the display mode | not sent (60/1.001 Hz in 480i and 480p, 60 Hz in 720p and 1080i, as measured on a console; `RECOMP_VBLANK_HZ`; tests/vblank_rate) |
| 7a8931a5 | kernel: vblanks on time to the microsecond | not sent (the timer thread polls the clock before each vblank, `RECOMP_VBLANK_SPIN_US`; tests/host_timer_until) |
| 90219eff | nv2a_perf: the pace's target is whole vblanks at the rate in use | not sent (tests/nv2a_perf; the panel is the Vulkan renderer's) |
| 61aec2f5 | kernel: a vblank the timer thread's work ran over is raised at once | not sent (the wait is older than the three above) |
| 78389ea0 | test-all: kernel_tick_count runs alone with the timed tests | fork-only |
| 89f11f7c | test-all: build everything, then test within one count of slots | fork-only |
| a3038c56 | test-all: no warm-up pass for nv2a_vk | fork-only (drops ff89ae2f's pass; 4c686a4f warms only stale pipeline files) |
| d32db506 | test-all: time every test, and the machine beside it | fork-only |
| deffbb18 | tests/nv2a_vk: 120 s per test | not sent (Vulkan renderer's tests) |
| 76c020f1 | test-all: a run with a failure or a slow test keeps its logs | fork-only |
| 3990c866 | test-all: samplers end with the run, the ctest limit kills its tests | fork-only |
| 47ff7176 | kernel: a signal's waiters are found before the host signal | fork-only (the one guest CPU; tests/cpu_one) |
| 5eb05d3b | tests/cpu_one: the stale-handle case retries until Windows reuses the value | fork-only (the one guest CPU) |
| dc3c5345 | nv2a_vk tests: each keeps its compiled pipelines in a file of its own | not sent (Vulkan renderer; adds `nv2a_vk_pipeline_cache_flush`) |
| 4c686a4f | test-all: run tests with a stale pipeline file once, untimed, first | fork-only |
| f7c98d35 | kernel: a signal's settle counts only the threads it woke | fork-only (the one guest CPU) |
| 6df710a7 | nv2a: the display palette, PRMDIO's DAC, is modelled and trapped | not sent (a title's gamma ramp; Splinter Cell's brightness and contrast, with `RECOMP_PGRAPH_TRAP=1`) |
| 6c7815c2 | nv2a_vk: the window shows the picture through the display palette | not sent (Vulkan renderer's present; a compute pass, only once a title sets a palette; tests/nv2a_vk's present test) |
| dbcc3dd4 | kernel: KeInterruptTime and KeSystemTime are data exports | not sent (upstream candidate; found by the local kernel lab title, an nxdk XBE that reads both) |
| 57246ebe | kernel: the clocks count from the kernel's start, in 1 ms steps, from one reading | not sent (changes every title's clocks: propose apart from dbcc3dd4. Overlaps upstream PR #184's cd40d14b, apexJCL's `guest_time.c`, whose real mode keeps the host's epoch and GetTickCount64; port into its xbox_GuestInterruptTime/TickCount if that lands. Gaps noted in comments: the variables move once per ack pass; the performance counter runs at the host's rate, the console's is 3.375 MHz) |
| 13ab687e | runtime: flush-to-zero set by LDMXCSR or FXRSTOR reaches the host's MXCSR | not sent (upstream candidate; found by the local kernel lab title v7, which measured FTZ on the console. Changes the translator: titles need a regen. Rounding control stays guest-only, as noted in the comment) |
| 4847f0f3 | docs: memory model 2 against the console's measured memory manager | not sent (memory model 2; from the local kernel lab title v8's console reference) |
| 3663722e | kernel: NtCreateFile reports created, opened or overwritten | not sent (upstream candidate; this and the next six follow the local kernel lab title v9's console reference, `docs/technical/file-calls.md`. Win32 backend only: the POSIX backend is unchanged) |
| bd95c2b1 | kernel: file calls return the console's error codes | not sent (upstream candidate; Win32 backend only) |
| df8571e0 | kernel: a file call that fails at once leaves its status block alone | not sent (upstream candidate; tests/kernel_io_apc and kernel_directory changed to the console's answer) |
| bca8bda4 | kernel: files opened as folders and folders as files fail as on the console | not sent (upstream candidate; Win32 backend only) |
| 0c391fea | kernel: directory scans end, miss and overflow as on the console | not sent (upstream candidate; Win32 backend only. Listing order stays the host's) |
| 0249f450 | kernel: an asynchronous read with no offset fails at once | not sent (upstream candidate; under `RECOMP_ASYNC_IO`) |
| aad1060a | kernel: deleting folders and shared files as on the console | not sent (upstream candidate; Win32 backend only. A file deleted while open cannot be reopened here, as it can on the console) |
| 5b013c1c | docs: what the console's file calls answer, and what is left | not sent (with the seven above) |

## Work in flight

Branches not merged into this one.

| Branch | Where | What |
|---|---|---|
| `fable` | local only; Fable's `xboxrecomp-fable` worktree, Fable pins its tip | this branch at ee580359 (moved 2026-12-10; old tips tagged `fable-2026-12-10` on 1785cd3a, `fable-2026-12-09-d` on 087f52e1, `fable-2026-12-09-c` on beeb9c6c, `fable-2026-12-09-b` on 83be7ed8, `fable-2026-12-09` on 3eecaed8, `fable-2026-12-07` on 016a7c78) plus 4 commits Fable needs: control-register moves as unimplemented sites, two extended-VMA buffer fixes and the `jt-table-holes` fix. The one guest CPU replaced its `irq-exclusive` commits (`pr/irq-exclusive`, parked 2026-11-28) |
| `jt-table-holes` | local only | switch tables read past zero slots between arms (test `tools/recomp/test_jump_table_holes.py`). Changes what every title lifts at its next regen. Upstream's #347 and #397, picked here (0b3f3c1f, 96b0983d), cover some of it; compare before proposing |
| `nv2a-ack-thread` | fork | the ack thread sleeps between kickoffs (`RECOMP_ACK_SLEEP`) |
| `nv2a-vk-upstream` | fork | the Vulkan renderer rebuilt on upstream v0.18.0, interface changes first and the renderer as new files. Not proposed: the present interface needs upstream's answer on #306, and #346 is a competing hardware renderer |

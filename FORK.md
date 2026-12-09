# This fork

[sp00nznet/xboxrecomp](https://github.com/sp00nznet/xboxrecomp) with the
changes its recompiled games need, kept on top of upstream until upstream
takes them. This file is fork-only and never goes upstream.

## Branches

| Branch | What it is |
|---|---|
| `main` | Upstream's `main`, unchanged. Nothing is committed here; it only fast-forwards. |
| `integration` | `main` plus every change not upstream yet. The games pin commits on it (`TOOLKIT_COMMIT`), below this file's commit. Rebuilt 2026-11-28 from upstream v0.18.0: the open PRs' commits first, then the rest picked one by one; the tip before that is the tag `integration-2026-11-28`. |
| `pr/<name>` | One upstream pull request each, cut from `main`, often with a test the integration commit lacks. Rebased and force-pushed freely. |
| `integration-<date or version>` (tags) | The integration branch's tip before each rebuild, so a game pinned to an older commit can still fetch it. |

## Working rules

- New work starts on `integration` (or a topic branch on `integration^`),
  where the games can test it. One concern per commit, so it cherry-picks
  cleanly onto a `pr/<name>` branch from `main`.
- When upstream merges anything, rebuild the branch with
  `tools/fork/rebuild-integration.sh`: it fast-forwards `main`, tags the old
  tip, rebases onto `main` (dropping what upstream took) and prints the
  `range-diff` to review and the push commands. It never pushes.
- Before force-pushing the rebuilt branch, push its tag: older pins must
  stay reachable on GitHub.
- Run `tools/fork/test-all.py` from a developer prompt once before each
  push of this branch, not after every commit (about 90 seconds, in
  parallel; `pip install pytest-xdist` for pytest's share): every
  test project and pytest, not only the two the root build covers. A renderer or kernel call a test does not
  stub breaks only that test's link, and nothing else notices.
- Games pin `integration^`, the last commit before this file, never this
  file's commit: it is amended and replayed on top at every change, so its
  hash never lasts. Moving this file then needs no tag and no re-pin.
- Keep the table below current: a row per commit, updated when a PR opens,
  merges or closes. A commit upstream took leaves the table at the next
  rebuild.

## Status of each commit

Against upstream `main` 37b61d5 (v0.18.0), 2026-11-30, oldest first. "In
PR" is open on upstream; "not sent" is meant for upstream but has no PR
yet; "fork-only" stays here. "Applies to `main` alone" was checked
2026-11-30: the commit applies and builds on `main` by itself and merges
with every open PR touching its files, except #209, #222 and #231, which
already conflict with `main`. Not listed: the commit adding this file.
The rows from 8b0db93a on (the one guest CPU) were added 2026-12-07 and
not checked against `main` alone. That series removed the code of three
earlier rows, dropped from the table: aaeb977e (guest-bytes critical
sections, #382), 51b3b1e3 (tests/guest_cpu, #395) and 26842c2a (replaced
by 677516d3).

| Commit | Change | Status |
|---|---|---|
| 25baa740 | pb_exec: transform inline and immediate batches in fixed-function mode | in PR (#359, `pr/pb-exec-inline-ffp`) |
| 289df70a | nv2a: the CPU rasteriser reads AY8 textures | in PR (#360, `pr/nv2a-ay8`) |
| d465960b | vsh: a position written in part has 1 for its w | in PR (#361, `pr/vsh-position-w`) |
| c6e12866 | nv2a: emission and ambient from the vertex's colours | in PR (#362, `pr/ffp-color-material`) |
| 399951a2 | nv2a: texture matrices in the fixed function | in PR (#363, `pr/ffp-texture-matrix`) |
| 1186ff26 | nv2a: reflection, normal and sphere map coordinates in the fixed function | in PR (#364, `pr/ffp-texgen`) |
| 5ef16fe1 | pb_exec: the verbose switch is read once, not for every draw | in PR (#365, `pr/pb-exec-runs`) |
| 4c221c88 | pb_exec: indices and inline vertices taken in runs | in PR (#365, `pr/pb-exec-runs`) |
| 72bf2e1d | kernel: read-only opens use the host cache despite no-buffering | in PR (#366, `pr/read-only-host-cache`) |
| b109032c | apu: only a trap writes FEDECMETH/FEDECPARAM | in PR (#367, `pr/apu-fedec-trap-only`) |
| d1f3d13f | nv2a: the pushbuffer scan stops at the end of the window | in PR (#368, `pr/pb-scan-window-end`) |
| 4f750d9c | nv2a: follow the ring's JUMP when the pushbuffer wraps | in PR (#369, `pr/pb-scan-wrap-jump`) |
| 7af5f7d4 | nv2a: a batch below the threads' threshold counts one worker on Windows too | in PR (#371, `pr/raster-last-workers`) |
| b26e9e7e | nv2a: the fixed function divides by w as D3D's programs do | in PR (#372, `pr/ffp-position-rcc`) |
| 42669569 | nv2a: the CPU rasteriser samples depth textures with the shadow compare | in PR (#373, `pr/cpu-shadow-map`) |
| 94960e0a | nv2a: a depth buffer read as a colour texture gives its depth words | in PR (#374, `pr/depth-as-color`) |
| 9e695af9 | nv2a: the CPU rasteriser applies polygon offset to filled triangles | in PR (#375, `pr/cpu-poly-offset`) |
| eb03ce95 | nv2a: the CPU rasteriser interpolates colours and fog in perspective | in PR (#376, `pr/persp-color`) |
| ee185ba2 | nv2a: trap software methods to the title's graphics interrupt | in PR (#377, `pr/pgraph-trap`) |
| 08b33c48 | nv2a: a trap's wait answers the PFB flush as it appears | in PR (#377, `pr/pgraph-trap`) |
| 3d024c4c | kernel: room for 32 live worker stacks, not 8 | in PR (#378, `pr/thread-stacks`) |
| d4e82337 | kernel: stop with a message when a worker gets no stack | in PR (#378, `pr/thread-stacks`) |
| 60d8e0f1 | kernel: RtlTryEnterCriticalSection takes the lock Enter and Leave use | in PR (#379, `pr/cs-tryenter`; its guest-bytes half left here with that mode, ffd9e8bf) |
| 87be60d4 | kernel: RECOMP_CS_WATCH traces one lock in either mode | in PR (#379, `pr/cs-tryenter`; here only the host-lock mode is left, ffd9e8bf) |
| addeaf1a | tests: the segment test takes the executor's runs | not sent (after #365 and #368, whose code it tests) |
| 56e9f9e5 | kernel: relaunch the process when the title launches its own XBE | not sent (one PR with 3b5e990b; applies to `main` alone) |
| 3b5e990b | kernel: persisted contiguous memory survives the self-relaunch | not sent (with 56e9f9e5) |
| fc9dfbb9 | nv2a: keep the pattern object's colour register in both walks | not sent (needs an earlier commit) |
| 8161008c | nv2a: the software GPU runs 2D image blits | not sent (needs an earlier commit) |
| 7472a1b5 | kernel: D3D's software method 5 wakes its far-fence wait | not sent (check against #377 first) |
| e0defe30 | nv2a: keep the colour clear value in PGRAPH 0x40186C | not sent (needs an earlier commit) |
| 72f935ee | kernel: an event the title sets itself is an event | not sent (needs 7472a1b5) |
| 7e5d8272 | kernel: RECOMP_VIDEO adds letterbox, 720p and 1080i to the dashboard's video flags | not sent (one PR with d96dd42f; applies to `main` alone) |
| d96dd42f | kernel: AV capabilities carry the dashboard's video flags | not sent (with 7e5d8272) |
| cd194c7e | C++ exceptions: dispatch MSVC throws to their catch blocks | not sent (announce first, likely behind a switch) |
| 256aa741 | kernel: memory model 2, in a file of its own (not called yet) | not sent (memory model 2: `pr/mem-model2`, to propose as opt-in) |
| d42ba969 | kernel: RECOMP_MEM_MODEL=2 turns on memory model 2 | not sent (memory model 2) |
| f57f252e | tests: memory model 2 beside the classic model | not sent (memory model 2) |
| f616207f | kernel: memory model 2 fills the contiguous window from the top | not sent (memory model 2) |
| bd997362 | kernel: memory model 2 ignores RECOMP_CONTIG_AVOID_IMAGE when filling from the top | not sent (memory model 2) |
| a2b79f51 | kernel: count the RAM the console would be using | not sent (memory model 2) |
| dabb6a50 | kernel: under memory model 2, MmQueryStatistics reports the RAM really left | not sent (memory model 2) |
| c36fcfcf | docs: memory model 2, its design, the branch and what was played | not sent (memory model 2) |
| f45a1adb | kernel: memory model 2 is the default on Windows | fork-only (memory model 2 on by default; the PR keeps it opt-in) |
| 28f339b1 | kernel: [MEM] reports the most a title holds at once against the console's RAM | not sent (memory model 2) |
| 37a11156 | nv2a: back ends can take batches before transform | not sent (Vulkan renderer: talk on #306/#346 first) |
| 6e4d576e | nv2a: a batch back end may answer visibility tests | not sent (Vulkan renderer) |
| e89d3c95 | nv2a: a clear hands the register file to a batch back end | not sent (Vulkan renderer) |
| 37c6e647 | nv2a: a batch back end can ask for a fixed-function batch's positions | not sent (Vulkan renderer) |
| 12cfe20e | vsh: colours of a back face and the point size | not sent (Vulkan renderer) |
| 8b5e4505 | nv2a: a batch back end is told when contiguous memory is freed | not sent (Vulkan renderer) |
| 46913cd1 | fb_present: let a host renderer present to the window | not sent (Vulkan renderer) |
| c46e2df9 | fb_present: a window for a renderer that presents to it | not sent (Vulkan renderer) |
| 4d15fe3e | kernel: whether the title's display mode is a widescreen one | not sent (Vulkan renderer) |
| 35f02dcf | nv2a: the vblank a paced flip is due on | not sent (frame pacing; applies to `main` alone) |
| a27a91af | nv2a: a back end may show its picture without guest memory | not sent (Vulkan renderer) |
| fb1fe481 | kernel: page protection over the contiguous window | not sent (Vulkan renderer) |
| cf6bdcdf | kernel: the dashboard's widescreen setting, for a host that keeps its own | not sent (Vulkan renderer) |
| 68069ed1 | nv2a: a Vulkan rasteriser for the pushbuffer executor | not sent (Vulkan renderer) |
| 585bca6b | nv2a_vk: run 2D image blits | not sent (Vulkan renderer) |
| bf5c6fc6 | nv2a: capture a frame's commands and replay them offline | not sent (Vulkan renderer: frame capture) |
| 6816f990 | nv2a-replay: draw a captured frame on Vulkan | not sent (Vulkan renderer: frame capture) |
| 2cd7725a | nv2a_capture: write the DMA map as it is learnt, flush each frame | not sent (Vulkan renderer: frame capture) |
| ad1b20fe | nv2a_capture: the start after a relaunch, and 2D copies | not sent (Vulkan renderer: frame capture) |
| db17179a | nv2a_capture: save a depth buffer's memory when first drawn into | not sent (Vulkan renderer: frame capture) |
| 83e03fb8 | nv2a_vk: pictures to the window with Vulkan | not sent (Vulkan renderer) |
| 957d9df1 | nv2a_vk: copy pictures back never, always or when the title looks | not sent (Vulkan renderer) |
| e5891362 | nv2a: where a frame's time goes (RECOMP_PERF_LOG) | not sent (profiling; needs an earlier commit) |
| a8a89ad1 | input: an overlay on the window can hold the keyboard and mouse | not sent (Vulkan renderer) |
| 2cbf3520 | video: xbox_FramebufferWindowFullscreen, to switch borderless fullscreen from a host renderer | not sent (Vulkan renderer) |
| 52730dd6 | nv2a_vk: a performance panel (F10), a settings menu (F1) and nv2a.ini | not sent (Vulkan renderer) |
| 7b2a37bf | tools: rebuild-integration.sh rebases the fork's branch onto upstream main | fork-only |
| 05591a90 | apu: the trace never makes the audio wait on stderr | closed (#370, `pr/apu-trace-buffered`; to resubmit after a MechAssault retest started with `cmd /c`) |
| 14cdc7f4 | xaudio2: RECOMP_AUDIO_MUTE=1 silences the output | fork-only (debug) |
| ec141c98 | apu: RECOMP_APU_SSL_TICK=0, no sample-limit interrupt | fork-only (debug) |
| 494eacf6 | apu: RECOMP_APU_SSL_LOG times a stream voice's segment lists | fork-only (debug) |
| 38eaab3c | apu: count the sequencer holds that run out (RECOMP_APU_SEQ_HOLD_US) | fork-only (debug) |
| eef998a9 | apu: count the races between a title's methods and the frame thread | fork-only (debug) |
| f1815870 | apu: RECOMP_APU_AUDIT lists the voices periodically | fork-only (debug) |
| 7523434d | apu: mcpx_apu_vp_dump, every listed voice with its last voice command | fork-only (debug) |
| b3c9c884 | usb: part-throw sticks in pad scripts | fork-only (debug) |
| 6e477405 | kernel: the per-read [READ] line only under RECOMP_LOG_READS=1 | fork-only (debug logging) |
| 6aaa1be4 | kernel: KeBugCheck logs its call site and the stack above it | not sent (one PR with 2069d03c; applies to `main` alone) |
| 2069d03c | kernel: a bug check reports the thread's IRQL and every raised thread | not sent (with 6aaa1be4; its gate fields went with the DISPATCH gate, 2fa8b6ec) |
| 15bfc13a | usb: report an OHCI ISR that runs 50 ms or longer | fork-only (debug) |
| bb583c42 | nv2a: the DMA walk logs when it gives up and skips to PUT | fork-only (debug logging) |
| 56c6ab7c | nv2a_vk: nv2a_vk_textures_written, for texels the title writes mid-frame | not sent (Vulkan renderer) |
| 53af34a3 | kernel: RECOMP_ETH_LINK=0 reports no Ethernet link | in PR (#381, `pr/eth-link`) |
| 5141b52f | kernel: the extended VMA range goes from the placeholder window straight to guest_vmem | not sent (needs an earlier commit) |
| c6344066 | kernel: start the Vulkan renderer once every guest range is mapped | not sent (Vulkan renderer) |
| 9a25a1b1 | kernel: a frame capture can be asked for by a call and take one frame in K | not sent (Vulkan renderer: frame capture) |
| 11aaac3c | nv2a_vk: F8 captures a frame, and the menu sets what a capture covers | not sent (Vulkan renderer: frame capture) |
| 083fc2b5 | nv2a_vk: visibility answers keep up with a thousand queries a frame | not sent (Vulkan renderer) |
| 81e4de1f | kernel: fixed-function vertices are skinned (SET_SKIN_MODE) | not sent (fixed function, after #359-#364) |
| 3cdfdeed | kernel: fixed-function vertices carry a fog distance (SET_FOG_GEN_MODE) | not sent (fixed function, after #359-#364) |
| c5af71ff | kernel: a vertex an index list names again is transformed once | not sent (fixed function, after #359-#364) |
| cc861a06 | nv2a_vk: fixed-function vertices are transformed on the GPU | not sent (Vulkan renderer) |
| 108b5187 | kernel: the CPU rasteriser keeps a stencil | not sent (CPU rasteriser, after #372-#376) |
| 60ac04b7 | kernel, nv2a_vk: a fixed-function vertex near w = 0 is clipped, not dropped | not sent (its kernel half, with 3594f356; the rest goes with the Vulkan renderer) |
| 44f55645 | nv2a_vk, nv2a_replay: show the width drawn, not the pitch's padding | not sent (Vulkan renderer) |
| 485a7cab | kernel: count the pushbuffer inventory only when it is printed | fork-only (debug logging) |
| d4d9f3b1 | nv2a: nv2a_pb_flip_count, the title's flips so far | fork-only |
| 66b197d0 | nv2a_vk, kernel: frame capture switches on and off in the menu | not sent (Vulkan renderer: frame capture) |
| 25915022 | kernel, nv2a_vk: a capture's frame count is the frames it saves | not sent (Vulkan renderer: frame capture) |
| 1bb977af | nv2a_replay: read the shown picture in the format it was drawn in | not sent (Vulkan renderer: frame capture) |
| 0eb42264 | nv2a_pb_exec: the CPU rasteriser keeps a 16-bit surface's own format | not sent (CPU rasteriser; one PR with dba68b3d; conflicts with #346) |
| dba68b3d | video: the window shows an X1R5G5B5 picture as one | not sent (with 0eb42264) |
| 460e66a6 | nv2a_pb_exec: snap positions to 1/16 pixel, top-left fill rule | not sent (CPU rasteriser; one PR with cd5b9743; applies to `main` alone) |
| cd5b9743 | nv2a: the CPU rasteriser's edge functions are computed in doubles | not sent (with 460e66a6; `pr/cpu-edge-double` prepared) |
| 3594f356 | nv2a_pb_exec: a near-plane clip keeps a far corner's weight | in PR (#394, `pr/near-clip-weight`, with a new test, tests/nv2a_near_clip) |
| 2a574da5 | tests/nv2a_vk: run only the tests named on the command line | not sent (Vulkan renderer) |
| 0900b3ef | nv2a_vk: one pass places overlapping surfaces on the card | not sent (Vulkan renderer) |
| 4dda4ac1 | docs: one rule for overlapping surfaces, design and results | not sent (Vulkan renderer) |
| 37149471 | nv2a: RECOMP_FLIP_INTERVAL forces the vblanks a flip is held for | not sent (frame pacing, after 35f02dcf) |
| a7adf633 | nv2a_vk: frame rate in the settings menu's Debug tab | not sent (Vulkan renderer) |
| 2c96a322 | kernel: a read on an asynchronous file leaves its position alone | in PR (#393, `pr/async-read-position`, rebased onto main as 1e2fc3a1) |
| 1bb22b0c | nv2a: no log line every 200 draws | fork-only (debug logging) |
| 9ca4d1b8 | nv2a_vk: a new surface's shadow starts as zeros | not sent (Vulkan renderer) |
| 737a1eda | nv2a_vk: no freed range is forgotten | not sent (Vulkan renderer) |
| a20c41c6 | nv2a_vk: a state's own pipeline shades as the one for any state | not sent (Vulkan renderer) |
| a4e72be3 | nv2a_pb_scan: the DMA walk samples the flip hold's vblank | not sent (changes pacing under `RECOMP_PB_WALK=dma` with `RECOMP_FLIP_PACING`; played in Burnout 3) |
| 17e63421 | nv2a_pb_exec: inline arrays size short attributes as they are read | fork-only (no game or capture sends such a batch: 0 in 139 local captures, 8 games) |
| e9eba3b4 | nv2a_pb_exec: a flip presents the frame buffer its swap named | not sent (no capture has a frame where it changes the picture) |
| ef1434a9 | nv2a_pb_exec: say when a batch is cut at the executor's limits | not sent |
| 70ed68f6 | tests: the DMA walk samples the flip hold's vblank once a walk | not sent (with a4e72be3) |
| 0e56aaaf | fb_present: the window takes the exe's icon | fork-only |
| 0e0e8279 | nv2a: the DMA walk stops at a held flip | not sent (`RECOMP_FLIP_STOP=0` turns it off; played in Burnout 3, fixes the paired frames) |
| 79a07d8c | tests: the DMA walk stops at a held flip and goes on from it | not sent (with 0e0e8279) |
| a4c74cbc | nv2a_vk: with touch copy-back, textures are compared again after a touch | not sent (only with `RECOMP_NV2A_VK_COPYBACK=touch`; for Fable's character build, not played yet) |
| cbce3349 | kernel: answer the kickoff's PFB flush at every command | not sent (`RECOMP_KICK_ANSWER=0` turns it off; measured in Fable: the title's wasted KickOff spin 3.8 to 0.8 ms a frame) |
| 70a413a3 | kernel: decode PGRAPH trap-page writes instead of stepping them | not sent (with `RECOMP_PGRAPH_TRAP=1` only; `RECOMP_PGRAPH_DECODE=0` turns it off; measured in Fable: interrupt thread CPU down 63%, the title parked 2.4 to 0.6 ms a frame) |
| 2f359f15 | recomp: --split-functions emits huge functions as chunks | in PR (#392, `pr/split-functions`, squashed with 38cce2ae, ff16eeb5, d57363ec, d367062c and 03526186; without the EH part, 046ff509; ten-game compile table in the doc) |
| 38cce2ae | recomp: --split-functions summary names each reason once | in PR (#392, with 2f359f15) |
| ff16eeb5 | docs: function splitting measured on every game | in PR (#392, with 2f359f15; the doc now has the ten-game upstream table) |
| 046ff509 | recomp: --split-functions splits C++ EH functions, arm in the dispatcher | not sent (left out of #392: needs cd194c7e, fork-only; played in Splinter Cell and MechAssault) |
| f1134c30 | recomp: --split-functions 1000 by default | fork-only; undone by 328843c5, drop both at the next rebuild |
| 6db0b0b2 | nv2a_vk: make the window's swap chain when the window opens | not sent (Vulkan renderer; played in MechAssault: smooth intro movies) |
| d57363ec | recomp: --split-functions never cuts between an if and its else | in PR (#392, with 2f359f15) |
| d367062c | recomp: --split-functions 1 to 3 no longer loops for ever | in PR (#392, with 2f359f15) |
| 03526186 | recomp: type hints on the function splitter, clean under mypy --strict | in PR (#392, with 2f359f15) |
| a8122c61 | tests/nv2a_vk: stub xbox_FramebufferWindowOnOpen | not sent (with 6db0b0b2) |
| 2ee9d574 | nv2a_vk: tidy the window's open on its own thread (6db0b0b2) | not sent (with 6db0b0b2; draw and present tests pass) |
| 4d135e17 | tests/nv2a_vk: wait for the swap chain made after the window opens | not sent (with 6db0b0b2) |
| 328843c5 | recomp: --split-functions off by default again | fork-only (undoes f1134c30; static-cling's regen.sh passes 1000) |
| ae36174c | nv2a_replay: stub the window and input hooks the renderer now calls | not sent (with 6db0b0b2 and 52730dd6; replay links again) |
| 8070c53e | tests: stub xbox_Nv2aAckKickoff in the pushbuffer walk and segment tests | not sent (with cbce3349) |
| 6c21fb98 | tools/fork: test-all.py builds and runs every test project and pytest | fork-only |
| 83493616 | nv2a_vk: the widescreen setting is on unless chosen off | not sent (Vulkan renderer; played in Burnout 3: 16:9) |
| 0833fdf4 | nv2a_vk: RECOMP_NV2A_VK_PANEL_MS, how often the panel is summed and redrawn | not sent (Vulkan renderer) |
| f595b425 | tests/nv2a_vk: each draw test on its own, deterministic, side by side | not sent (Vulkan renderer) |
| 03b7c49f | tests/kernel_wait_log: each run writes a stderr file of its own | in PR (#386, `pr/parallel-safe-tests`) |
| 5240cbf8 | tools/recomp: compiled test fixtures keep their objects to themselves | in PR (#386, `pr/parallel-safe-tests`) |
| 2fc6c986 | tools/conformance: split the MSVC listing into functions once | in PR (#385, `pr/listing-procs`; fpdiff 45.7 s to 9.6 s, same bytes for all 1475 cases) |
| cabbcf14 | tools/fork: test-all.py runs projects, their tests and pytest in parallel | fork-only |
| cd8827ba | tools/fork: test-all.py runs the timed tests alone, after the rest | fork-only |
| c0629a8f | disasm: build each section's bytes once | in PR (#390, `pr/disasm-tail-probe-caches`, squashed with d7fdf4dc and 7ee921d5; Fable disasm 754 to 315 s, same output) |
| d7fdf4dc | disasm: test proven tail entries without copying every function start | in PR (#390, with c0629a8f) |
| 7ee921d5 | disasm: block_tail_jump remembers its answers and skips operand detail | in PR (#390, with c0629a8f) |
| f65bf579 | recomp: decode each function once | in PR (#391, `pr/recomp-decode-once`; recomp 17% faster, same output) |
| 60b0a403 | nv2a_vk: with no depth buffer, cut at SET_CLIP_MAX, not the format's largest depth | not sent (Vulkan renderer; brings back a title's character shadows) |
| 20632c41 | nv2a_replay: --mem writes guest memory after the replay | not sent (Vulkan renderer) |
| 301d12a2 | nv2a_vk: RECOMP_NV2A_VK_SHOT, a picture of the window on request | not sent (Vulkan renderer) |
| 8c8914f3 | nv2a_vk: count the executor's slow calls in the stats line | not sent (Vulkan renderer) |
| 00606e86 | nv2a: when the back end submits, a quiet time for reports and a rhythm | not sent (Vulkan renderer) |
| b5da8165 | nv2a_vk: several samples for a depth buffer a title also anti-aliases | not sent (Vulkan renderer) |
| 5830e9be | nv2a_vk: a depth buffer over a surface's pixels takes them as its depths | not sent (Vulkan renderer) |
| 4cc9668f | nv2a_vk: exact depth, an opt-in switch for surfaces a few depth steps apart | not sent (Vulkan renderer; needs shaderFloat64 and fragment shader barycentrics) |
| 7148c3af | apu: an audio smoke test, marks and their signatures | not sent (upstream candidate; found Burnout Revenge's DSP reset loop) |
| 47acd9ce | nv2a_vk: the audio smoke test's Audio tab, and Pause to mark | not sent (Vulkan renderer) |
| 05ea5bd2 | tests/nv2a_vk: the held-flip check only counts when it looked within DUE_MS | not sent (Vulkan renderer) |
| 7eb6b1c9 | nv2a_replay: --bmp-full writes the shown surface at the drawing scale | not sent (Vulkan renderer) |
| 208bf21b | nv2a_vk: drawn larger, flat pictures one texel to a pixel sampled as at 1x | not sent (Vulkan renderer) |
| 8e459925 | nv2a_vk: Sharp 2D in nv2a.ini and the F1 menu's Rendering tab | not sent (Vulkan renderer) |
| 016a7c78 | kernel: a new thread's TIB starts at its own IRQL, not the main thread's | in PR (#396, `pr/tib-irql`, rebased onto main as a0e0462a with tests/kernel_thread_tib; MechAssault's KeBugCheck 0xA at a mission-end save, 0 in 4 mission ends after) |
| 38f07143 | kernel, nv2a_replay: a capture's address table by page | not sent (Vulkan renderer: frame capture; OutRun 2 slowed down while capturing, gone after) |
| 572bf4ec | nv2a_vk: the F1 menu in three tabs, Basic, Advanced and Audio | not sent (Vulkan renderer) |
| 8b0db93a | kernel: a thread made with CreateSuspended waits for its first resume | not sent |
| 8d5b98a2 | recomp: xchg with memory, lock-prefixed forms and cmpxchg8b lift atomically | not sent (changes what every title lifts at its next regen) |
| 1fd988b6 | kernel, recomp: cli, sti and IF in EFLAGS hold interrupt routines and DPCs off | not sent |
| 3ab440bc | kernel: KeGetCurrentThread returns the calling thread's object | not sent |
| 68467bbf | kernel: a thread's TLS block is exactly TlsDataSize below its top | not sent |
| 2e3e91c9 | kernel: NtSignalAndWaitForSingleObjectEx, and release counts as the console's | not sent |
| 677516d3 | nv2a_vk: the window draws the framebuffer itself until the first picture | not sent (Vulkan renderer; replaces 26842c2a) |
| 626d08bb | kernel: interrupt vectors, levels and the tick count as the console gives them | not sent |
| 49f88d03 | kernel: the guest CPU's scheduler as plain logic (kernel_sched.c) | fork-only (the one guest CPU) |
| 847b2963 | kernel: guest threads, interrupts and DPCs on one guest CPU (RECOMP_CPU=one) | fork-only (the one guest CPU) |
| 8cd1aa24 | kernel, recomp: one guest CPU, device waits at poll loops | fork-only (the one guest CPU) |
| 2fa8b6ec | kernel: one guest CPU is the only model | fork-only (the one guest CPU; removes the DISPATCH gate and RECOMP_CPU) |
| ffd9e8bf | rtl: every critical section is a host lock of its own (RECOMP_CS_MODE removed) | fork-only (the one guest CPU) |
| f4a47bb0 | kernel: a worker is always its own thread (RECOMP_WORKERS removed) | fork-only (the one guest CPU) |
| 185907d6 | kernel: vblanks are off or the 60 Hz schedule (the ~50 Hz tick removed) | fork-only (the one guest CPU) |
| 8416d355 | conformance: the one-guest-CPU stress title, with its console reference (v9) | fork-only (the one guest CPU) |
| 746ef8fa | docs: one guest CPU, design and as built | fork-only (the one guest CPU) |
| 3eecaed8 | test-all: vblank_ack runs alone after the parallel batch | fork-only |
| 14af33e8 | test-all: run nv2a_vk's tests once untimed before its ctest | fork-only |
| 19f34f20 | test-all: nv2a_vk's tests four at a time | fork-only |
| 3f667080 | nv2a_replay: --frames writes every frame shown, in one pass | not sent (Vulkan renderer: frame capture; supersedes `replay-every`) |
| 86206f69 | nv2a_replay: --skip leaves draws out, --watch says which draws made a region | not sent (Vulkan renderer: frame capture) |
| de847b81 | nv2a_replay: --help says what each option does | not sent (Vulkan renderer: frame capture) |
| db4428ad | docs: nv2a-replay, capturing, building and every option | not sent (Vulkan renderer: frame capture) |
| 4a9cb2c4 | conformance: the stress title's reference is a real Xbox (kernel 5101) | fork-only (the one guest CPU) |
| ee041f8f | conformance: the stress-test title is now kernel_threads | fork-only (the one guest CPU) |
| 6286820c | docs: the one-guest-CPU docs are for maintainers; the hardware is the only reference | fork-only (the one guest CPU) |
| 27b6ce42 | nv2a-replay: --frames-full, every frame at the drawing scale | not sent (Vulkan renderer: frame capture; the option became `--frames P --full` in 624d80e7) |
| 721f546d | nv2a_replay: one file a part | not sent (Vulkan renderer: frame capture) |
| babb1e0f | nv2a_replay: one function saves the shown frame | not sent (Vulkan renderer: frame capture) |
| 624d80e7 | nv2a_replay: --full for the pictures, all from the last pass | not sent (Vulkan renderer: frame capture; replaces `--bmp-full` and `--frames-full`) |
| c42085c1 | nv2a_replay: an option table that says what is wrong | not sent (Vulkan renderer: frame capture) |
| 96a61ee7 | docs: nv2a-replay's --full, the last pass, and its parts | not sent (Vulkan renderer: frame capture) |
| 83be7ed8 | nv2a_replay: no leak when a picture cannot be opened; --watch inside 4096 | not sent (Vulkan renderer: frame capture; found by clang-tidy) |
| d313fd7d | nv2a_vk: fog factor per pixel, ABS modes on the distance | not sent (Vulkan renderer; as measured on a console) |
| beeb9c6c | nv2a_vk: exact depth adds a polygon offset as the console does | not sent (Vulkan renderer; as measured on a console) |
| 0076e4a5 | nv2a_vk: name the pipeline key's bits; a function picks the shaders | not sent (Vulkan renderer; no change in output) |
| 2e16e2c5 | nv2a_vk: texture_place in parts: checks, the image, each part | not sent (Vulkan renderer; no change in output) |
| 087f52e1 | nv2a_vk: draw in steps: vertices, primitives, depth, key, stream | not sent (Vulkan renderer; no change in output) |
| 23e292b9 | conformance: kernel_threads v10 reads the main thread's own priority | fork-only (the one guest CPU) |
| 4979243c | conformance: kernel_threads reboots to the dashboard 5 s after its end line | fork-only (the one guest CPU) |
| de45a74d | conformance: kernel_threads v11 writes its results only at the end | fork-only (the one guest CPU) |
| 32d3c4d9 | conformance: kernel_threads numbers its results files, one per run | fork-only (the one guest CPU) |
| b40c5ea9 | conformance: kernel_threads' reference is the v11 console run | fork-only (the one guest CPU) |
| 1785cd3a | kernel: a thread's end keeps the idle CPU for a higher waiter | fork-only (the one guest CPU) |

## Work in flight

Branches not merged into this one.

| Branch | Where | What |
|---|---|---|
| `fable` | local only; Fable's `xboxrecomp-fable` worktree, Fable pins its tip | this branch at 1785cd3a (moved 2026-12-09; old tips tagged `fable-2026-12-09-d` on 087f52e1, `fable-2026-12-09-c` on beeb9c6c, `fable-2026-12-09-b` on 83be7ed8, `fable-2026-12-09` on 3eecaed8, `fable-2026-12-07` on 016a7c78) plus 4 commits Fable needs: control-register moves as unimplemented sites, two extended-VMA buffer fixes and the `jt-table-holes` fix. The one guest CPU replaced its `irq-exclusive` commits (`pr/irq-exclusive`, parked 2026-11-28) |
| `jt-table-holes` | local only | switch tables read past zero slots between arms (test `tools/recomp/test_jump_table_holes.py`). Changes what every title lifts at its next regen. Upstream candidate, not proposed; compare with upstream #347 first |
| `nv2a-ack-thread` | fork | the ack thread sleeps between kickoffs (`RECOMP_ACK_SLEEP`) |
| `nv2a-vk-upstream` | fork | the Vulkan renderer rebuilt on upstream v0.18.0, interface changes first and the renderer as new files. Not proposed: the present interface needs upstream's answer on #306, and #346 is a competing hardware renderer |

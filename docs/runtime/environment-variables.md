# Environment Variables

> Every `RECOMP_*` switch the runtime and tools read, what it does, and what it defaults to.
>
> **Read this when:** a title needs a bring-up switch, a log is asking you to set one, or you want to know what a variable you found in a script does.
>
> Part of the [Documentation Index](../INDEX.md)

Almost everything here is **off by default**. A switch that changes behaviour is a per-title opt-in: set it for the title that needs it and leave it unset for the rest, so one title's fix never moves another's output. Debug switches only print or dump; they never change what the title does.

How to read the tables:

- **Default** is what happens with the variable unset. "off" means the variable has to be present (or non-zero, where the entry says so). "on" means it is active until you set `0`.
- **Where** is the source file that reads it, so the code is one search away.
- Values are text. A flag is "set" when the variable exists, unless the entry says `1` or non-zero is required.

## Bring-up and diagnostics

Start here when a title does not run. See [Step 6: Iterative Debugging](../pipeline/06-debugging.md) for the workflow these belong to.

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_WATCHDOG_SECS=N` | off | Dumps registers, PUT/GET and the guest stack when the title stops making progress for N seconds. | `xbox_memory_layout.c` |
| `RECOMP_WATCH=<va>` | off | Names the guest code that writes a value at an address (a callback slot, a "ready" flag). Wrap the address in `[` `]` to watch the word it points to. | `xbox_memory_layout.c` |
| `RECOMP_WATCH_LEN` | off | Length in bytes of the watched range. | `xbox_memory_layout.c` |
| `RECOMP_WAIT_LOG=1` | off | One `[WAIT]` line for each single-object wait that timed out or lasted 500 ms or more. | `kernel_sync.c` |
| `RECOMP_LOG_READS=1` | off | One `[READ]` line per file read: offset, length and the first bytes delivered. | `kernel_bridge.c` |
| `RECOMP_WATCH_DEPTH` | 14 | Frames printed per watch hit; identical consecutive return addresses are folded. | `xbox_memory_layout.c` |
| `RECOMP_WATCH_RAW` | off | Also prints the raw stack frame, to see which object the writer was working on. | `xbox_memory_layout.c` |
| `RECOMP_KERNEL_WATCH=<va>` | off | Reports a guest address whenever a kernel bridge call changes it. | `kernel_bridge.c` |
| `RECOMP_KERNEL_WATCH_ALL` | off | With the above: prints every sample, so a value that was already wrong at the first call shows. | `kernel_bridge.c` |
| `RECOMP_KERNEL_LOG_BUDGET=N` | 200 | Number of kernel-call log lines kept before the log goes quiet. | `kernel_bridge.c` |
| `RECOMP_IRQL_TRACE` | off | Prints the first IRQL transitions; a lower from a level the raise did not set is a calling-convention bug. | `kernel_hal.c` |
| `RECOMP_UNIMPL_TRAP=1` | off | Stops at the first untranslated instruction that is actually reached, instead of logging it. | `templates/new-game/src/recomp_manual.c` |
| `RECOMP_STUB_LOG=1` | off | Prints each unresolved stub the first time it runs, with return address and `esp`. Read by the generated stubs file. | `tools/recomp/translator.py` |
| `RECOMP_TRACE_BUDGET=N` | 400000 | Lines of the call trace kept; a larger file is better than a hole. | `recomp_trace.c` |
| `RECOMP_TRACE_PROFILE=N` | 20000000 | Prints the call profile every N calls (and at exit). | `recomp_trace.c` |
| `RECOMP_TRACE_ARGS=N` | off | Adds N stack arguments to each trace line. | `recomp_trace.c` |
| `RECOMP_TRACE_DEREF` | off | Follows pointer arguments one level in the trace. | `recomp_trace.c` |
| `RECOMP_CS_TRACE_CRT[=all]` | off | Traces critical-section activity (CRT sections only, or all). | `kernel_rtl.c` |
| `RECOMP_CS_WATCH=<va>` | off | Traces one critical section by address. | `kernel_rtl.c` |
| `RECOMP_POKE=va[:val][,...]` | off | Holds guest globals at a value. A bring-up probe, not a fix. | `xbox_memory_layout.c` |
| `RECOMP_PEEK=<va>[,...]` | off | Prints guest words at each report, both as a number and as a pointer. | `nv2a_pb_exec.c` |
| `RECOMP_PEEK_CHAIN` | off | Follows a pointer chain level by level and says where a null breaks it. | `nv2a_pb_exec.c` |
| `RECOMP_TRAP_NULL` | off | Protects the null page so a null dereference faults. | `xbox_memory_layout.c` |
| `RECOMP_FORCE_RETURN` | off | Turns on the early return of functions generated with `--force-return`; without it they behave normally. | `xbox_memory_layout.c` |
| `RECOMP_MISSING_FILES` | list | `0` turns the missing-file report off, `all` lists every miss, otherwise the default report. | `kernel_missing.c` |
| `RECOMP_MISSING_FILES_LIST=<path>` | off | Writes the missing-file list to that path on exit. | `kernel_missing.c` |
| `RECOMP_CMDLINE=<text>` | off | Command line handed to the title, as a launcher would (`+map intro`). | `kernel_bridge.c` |

## Memory and kernel

Opt-ins that change how the kernel layer behaves. Each fixes a class of titles; none is a default. See [Xbox Kernel Replacement](../technical/kernel-replacement.md) and [Memory Layout Reproduction](../technical/memory-layout.md).

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_SAVE_DIR=<dir>` | off | Root for the title's `UDATA`, `TDATA` and cache folders; created if missing. Absolute. Saves left in the game folder are then not used. | `kernel_path.c` |
| `RECOMP_MEM_MODEL=1` or `=2` | `2` on Windows, `1` elsewhere | `2` is memory model 2, `1` the classic model. Model 2: the heap and the stacks move above RAM and every kind of guest memory gets physical numbers of its own, so the device models no longer guess which page a number means. Implies `RECOMP_HEAP_RECLAIM` and turns the RAM mirrors off (`RECOMP_MIRRORS=1` keeps them). See `docs/technical/memory-experiment.md`. | `xbox_mem2.c` |
| `RECOMP_HEAP_RECLAIM` | off | Gives freed guest heap back. | `xbox_memory_layout.c` |
| `RECOMP_HEAP_SPLIT=0` | on | Hands a freed heap block over whole on reuse instead of splitting one with 64 KB or more to spare. | `xbox_memory_layout.c` |
| `RECOMP_PHYS_RAM_ALIAS=0` | on | `MmGetPhysicalAddress` names a heap page below 64 MB by its own address again, instead of its alias in the first RAM mirror. | `xbox_memory_layout.c` |
| `RECOMP_EXT_VMA` | off | Extended virtual-memory areas above the mirrors. | `guest_vmem.c`, `xbox_memory_layout.c` |
| `RECOMP_CONTIG_AVOID_IMAGE=1` | off | Keeps contiguous allocations out of the image range. Ignored under memory model 2 unless `RECOMP_CONTIG_TOP_DOWN=0`. | `xbox_memory_layout.c` |
| `RECOMP_WIN_PLACEHOLDER` | off | Reserves the guest window with placeholders on Windows hosts where fixed bases are taken. | `xbox_memory_layout.c` |
| `RECOMP_TITLE_KEVENTS=1` | off | Host events for every event a title builds inline instead of through `KeInitializeEvent`. Without it, only those the title sets with `KeSetEvent` (and the D3D wake event) get one. | `kernel_bridge.c` |
| `RECOMP_CPU` | gone | Guest threads always take turns on one guest CPU (`docs/technical/one-guest-cpu.md`); `parallel` and the guest lock (`RECOMP_GUEST_LOCK`, `_QUANTUM`, `_CPU_TRACE`, `RECOMP_GUEST_CPUS`) are gone. Set, it prints one line and is ignored. | `kernel_cpu.c` |
| `RECOMP_CPU_SETTLE_MS=N` | 2 | Milliseconds a guest thread that signals an object waits for the threads it woke to come back from their host waits, so a higher one runs before it goes on. | `kernel_cpu.c` |
| `RECOMP_CPU_DUMP=1` | off | Every 5 s, prints each guest thread's state on the guest CPU. | `kernel_cpu.c` |
| `RECOMP_CS_MODE` | gone | Every critical section is a host lock of its own; `single` (one lock for all) and `guest` (the guest's own bytes, #260) are gone with the one guest CPU. Set, it does nothing. | `kernel_rtl.c` |
| `RECOMP_WORKERS` | gone | `inline` ran a title's worker threads on their caller, to tell a concurrency bug from the rest; threads take turns on the one guest CPU now. Set, it does nothing. | `kernel_bridge.c` |
| `RECOMP_ASYNC_IO` | off | Reports a read on an asynchronous handle as still in flight, and fails one with no offset at once, as the console does (`docs/technical/file-calls.md`). The data is read synchronously either way. | `kernel_bridge.c` |
| `RECOMP_CPUID_NO_SIMD` | off | Hides SIMD from `cpuid`. | `kernel_hal.c` |
| `RECOMP_AC97_READY=1` | off | Reports the AC'97 codec ready and routes the APU aperture to the emulated APU. | `xbox_memory_layout.c`, `templates/new-game/src/main.c` |
| `RECOMP_DSP_ACK=va[,...]` | off | Guest addresses to acknowledge as the DSP's doorbell. | `xbox_memory_layout.c` |
| `RECOMP_ETH_LINK=0` | link up | `PhyGetLinkState` reports no cable. With a link and no network card model, a title that waits for DHCP at boot sits through its timeouts. | `kernel_xbox.c` |

## Graphics: pushbuffer executor

The executor is itself opt-in: set `RECOMP_PB_EXEC=1` to execute the pushbuffer. See [Pushbuffer Executor](../technical/pushbuffer-executor.md).

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_PB_EXEC` | off | Executes the title's pushbuffer. | `nv2a_pb_scan.c`, `xbox_memory_layout.c` |
| `RECOMP_PB_SCAN` | off | Read-only survey of the pushbuffer; ranks what is not implemented. | `nv2a_pb_scan.c`, `xbox_memory_layout.c` |
| `RECOMP_PB_WALK=dma` | off | Walks the pushbuffer as the DMA engine does, which delivers D3D's software-method interrupt. | `nv2a_pb_scan.c` |
| `RECOMP_NV2A_TRACE` | off | Shows whether `DMA_PUT` moves at all. | `xbox_memory_layout.c` |
| `RECOMP_PB_REPORT_MS=N` | 10000 | Milliseconds between `[GPU]` reports (minimum 100). | `xbox_memory_layout.c` |
| `RECOMP_PB_EXEC_VERBOSE` | off | Per-batch trace. | `nv2a_pb_exec.c` |
| `RECOMP_PB_UNHANDLED_ALL` | top 10 | Lists every method the executor does not model, not only the top ten. | `nv2a_pb_exec.c` |
| `RECOMP_VBLANK[=paced]` | no vblanks | Raises vblanks at the display mode's rate, as measured on a console: 60/1.001 Hz in 480i and 480p, 60 Hz in 720p and 1080i (and, unmeasured, the 50 Hz and VGA modes). `0` or empty is off; any other value is on (the ~50 Hz tick `1` once selected is gone). | `kernel_bridge.c` |
| `RECOMP_VBLANK_SPIN_US=N` | 750 | With `RECOMP_VBLANK`: the timer thread polls the clock for the last N microseconds before each vblank (0 to 5000), so the vblank lands within microseconds of its time; `0` is the plain sleep, up to the host timer's step late (0.5 ms on Windows). Any other value is refused with a `[NV2A]` line and 750 is used. | `kernel_bridge.c`, `vblank_rate.c` |
| `RECOMP_VBLANK_HZ=N` | the mode's | With the above: the vblank rate, 10 to 240 Hz to three decimals, whatever the display mode. For A/B runs. | `vblank_rate.c` |
| `RECOMP_FLIP_PACING[=edge]` | off | Holds each flip to the vblank count. | `nv2a_pb_exec.c` |
| `RECOMP_FLIP_INTERVAL=0-3` | 0 | With the above: every flip is held for so many vblanks (1, 2, 3: 60, 30, 20 fps) instead of what the title asks for; `0` as asked. A title that counts frames for its game time then runs fast or slow. Also the Vulkan renderer's F1 menu (Debug, Frame rate), saved in `nv2a.ini` as `flip_interval`. | `nv2a_pb_exec.c` |
| `RECOMP_PGRAPH_TRAP=1` | off | Traps D3D's software methods (a `NO_OPERATION` with a value) to the title's own graphics interrupt handler, as the GPU does, and holds the pushbuffer until the handler acknowledges (100 ms at most). D3D8 3925 flips this way, so its `Present` never returns without it. Windows only. | `nv2a_pb_exec.c`, `xbox_memory_layout.c`, `kernel_bridge.c` |
| `RECOMP_TRAP_SPIN=0` | on | With the above: waits for the acknowledgement in 2 ms steps instead of polling, and answers D3D's PFB flush only once per step. | `xbox_memory_layout.c` |
| `RECOMP_FFP_FLIP_NORMALS` | off | Lights the side of a fixed-function mesh that faces the viewer. Not hardware behaviour. | `nv2a_pb_exec.c` |
| `RECOMP_CLIP_NEAR_Z` | on | `0` turns off the near-plane clip. | `nv2a_pb_exec.c` |
| `RECOMP_SWIZZLED_RT` | on | `0` stops rendering into swizzled render targets. | `nv2a_pb_exec.c` |
| `RECOMP_NO_COMBINERS` | off | Skips the register combiners. | `nv2a_pb_exec.c` |
| `RECOMP_NO_VSH` | off | Skips vertex programs. | `nv2a_pb_exec.c` |
| `RECOMP_RASTER_THREADS=N` | auto | Worker threads for the software rasteriser, on Windows and POSIX. | `nv2a_pb_exec.c` |
| `RECOMP_TEX_BILINEAR=1` | off | CPU rasteriser blends the four nearest texels instead of taking the nearest. | `nv2a_pb_exec.c` |
| `RECOMP_TEX_ANISO=8\|16` | off | Anisotropic filtering on the CPU rasteriser; implies `RECOMP_TEX_BILINEAR`. Slower. | `nv2a_pb_exec.c` |
| `RECOMP_STRIP_ALT_WINDING` | off | Odd triangles of a strip keep the strip's winding, as on hardware. | `nv2a_pb_exec.c` |
| `RECOMP_PB_CONST_FAST=0` | on | Sends every `SET_TRANSFORM_CONSTANT` word through the general dispatcher. | `nv2a_pb_exec.c` |
| `RECOMP_RASTER_TEST` | off | Bring-up aid: draws a magenta triangle after every clear, to prove the rasteriser and presenter work. | `nv2a_pb_exec.c` |
| `RECOMP_FFP_TRACE` | off | Matrix and first vertices of the first fixed-function batches. | `nv2a_pb_exec.c` |
| `RECOMP_VSH_TRACE=N` | 0 | Prints N vertex-program batches. | `nv2a_pb_exec.c` |
| `RECOMP_VSH_DUMP` | off | Vertex-program constant traffic. | `nv2a_vsh_interp.c` |
| `RECOMP_FRAME_TRACE` | off | Traces one frame in detail. | `nv2a_pb_exec.c` |
| `RECOMP_FRAME_TRACE_METHODS` | off | With the above: every method of the traced frame, less the bulk uploads. | `nv2a_pb_exec.c` |
| `RECOMP_TEX_STATE` | off | Texture state per report. | `nv2a_pb_exec.c` |
| `RECOMP_TEX_DUMP=<prefix>` | off | Writes each distinct texture as a BMP, first use only. | `nv2a_pb_exec.c` |
| `RECOMP_TEX_DUMP_EVERY=N` | 0 | Dumps every Nth texture bind instead. | `nv2a_pb_exec.c` |
| `RECOMP_FB_DUMP=<prefix>` | off | Writes the draw surface as a BMP at each report. | `nv2a_pb_exec.c`, `fb_present.c` |
| `RECOMP_FB_DUMP_FLIPS` | off | `1` dumps every flip; any other value names a file whose existence turns dumping on. | `nv2a_pb_exec.c` |
| `RECOMP_NV2A_VK=1` | off | Draws on Vulkan instead of the CPU rasteriser, in a build with `XBOXRECOMP_NV2A_VK` ([design](../technical/nv2a-vulkan.md)). Needs `RECOMP_PB_EXEC=1`. Windows. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_STATS=1` | off | With the above: what a frame took, every 60 flips. Times every draw, which costs about 0.2 ms a frame of 1,300. Also lists why surfaces went to guest memory and why overlapping ones were not combined on the card. | `nv2a_vk.c` |
| `RECOMP_NV2A_REPORT_QUIET_US=<us>` | 25 | With the above: a visibility answer the title asked for goes to the card once the pushbuffer has had nothing new for this long (the title is probably waiting for it), not each time the walk catches up. `0`: each time, as before ([why](../technical/nv2a-vulkan-submits.md)). | `nv2a_pb_exec.c` |
| `RECOMP_NV2A_SUBMIT_AGE_US=<us>` | 2000 | With the above: what is recorded goes to the card once it is this old, so the card starts early and no answer waits much longer. `0`: only at the flip and for answers. | `nv2a_vk.c` |
| `RECOMP_NV2A_SUBMIT_DRAWS=N` | off | With the above: also once it holds N draws. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_CHECK=1` | off | With the above: each pass that places overlapping surfaces on the card is compared with the way through guest memory, at scale 1 only, and the first difference logged ([design](../technical/nv2a-vulkan-overlaps.md)). Waits for the GPU at each pass: for tests and replays. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_COPYBACK=always\|touch\|never` | never | With the above: when what the GPU drew reaches guest memory, for a title whose CPU reads its own pictures. `always`: at each flip. `touch`: when the title's CPU looks (page protection; elsewhere than Windows it is `always`). `never`: only where the toolkit needs it. While frame capture is on (`RECOMP_FRAME_CAPTURE`, or the menu), the default is `always`. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_SCALE=1-4\|fit` | 1 | With the above: the GPU draws pictures so many times as wide and high; `fit`, as many as fill the window, up to 4. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_AA=off\|msaa2\|msaa4\|msaa8\|ssaa2\|ssaa4\|ssaa8` | off | With the above: samples of a pixel, where the title draws with a depth buffer as large as a picture ([which](../technical/nv2a-vulkan.md#step-8-so-far)); with `ssaa` each of them is shaded. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_ALPHA_TEST_AA=pixel\|soft\|sharp\|sample` | sharp | With the above: an alpha test without blending, as cut-out leaves and fences have. `pixel`: one for a pixel, as on the console. `soft`: alpha says how many samples are covered. `sharp`: the edge is a pixel wide. `sample`: one for each sample. With `ssaa` too. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_SHADER_COMPILE=off\|async\|sync` | async | With the above: pipelines with the title's state compiled in, many times as fast on the GPU ([why](../technical/nv2a-vulkan.md#shaders)). `async`: compiled by other threads; pipelines that read the state draw until then. `sync`: each compiled before its first draw, to compare. `off`: none. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_ANISO=title\|2\|4\|8\|16` | title | With the above: at least this anisotropy, for textures with mip levels that the title filters. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_EXACT_DEPTH=off\|on` | off | With the above: depth worked out in double in the vertex program and interpolated exactly in the fragment shader, for surfaces a few depth steps apart that flicker through each other with the GPU's float depth. Triangles without a polygon offset or a w-buffer; costs GPU time; needs doubles and fragment shader barycentrics. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_ASPECT=auto\|4:3\|16:9\|stretch` | auto | With the above: the picture's aspect ratio in the window. `auto`: 16:9 when the title sets a widescreen display mode, else 4:3. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_SETTINGS=<path>` | `nv2a.ini` beside the executable | With the above: where what is chosen in the window (F1 menu, F10, F11) is kept. `0`: nowhere, and none is read, for scripted runs ([what is kept](../technical/nv2a-vulkan.md#settings)). | `nv2a_vk_settings.c` |
| `RECOMP_NV2A_VK_PIPELINE_CACHE=<path>` | `nv2a.cache` beside the executable | With the above: where compiled pipelines are kept. `0`: nowhere, as with `RECOMP_NV2A_VK_SETTINGS=0` when this is not set. | `nv2a_vk_pipeline_cache.c` |
| `RECOMP_NV2A_VK_PRESENT_DUMP=<prefix>` | off | With the above: every 120th picture, as the window gets it, to `<prefix>NNNN.bmp`. | `nv2a_vk_present.c` |
| `RECOMP_NV2A_VK_SHOT=<file>` | off | With the above: each line appended to the file is a path, and the next picture the window gets is written there as a BMP, to every path asked for since the last (the last one shown again if the title has drawn none for 100 ms). The file appears once it is whole; a thread of its own writes it. Nothing is read back until a line comes; lines from before the process started are skipped. Lines are appended only, each a path under 260 characters; shots still being written at exit are lost. For tools that drive a run. | `nv2a_vk_present.c` |
| `RECOMP_NV2A_VK_FIXED=0` | on | With the above: fixed-function vertices (transform, skinning, lighting, texture coordinates, fog) on the CPU, as the executor transforms them, instead of on the GPU, to compare with. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_FRAMES_IN_FLIGHT=1-3` | 2 | With `touch` or `never`: frames recorded while the GPU works on earlier ones. | `nv2a_vk.c` |
| `RECOMP_NV2A_VK_VALIDATE=1` | off | With the above: asks for the Vulkan validation layer, where one is installed. | `nv2a_vk.c` |
| `RECOMP_FRAME_CAPTURE=<path>` | off | Frame capture on from the start: while `<path>.go` exists at a flip, or after F8 in the Vulkan renderer's window, saves the next frame's commands and the memory they read to `<path>-<n>.nvcap`, for [`nv2a-replay`](../technical/nv2a-replay.md). The renderer's menu (Debug, Frame capture) switches it on and off while the game runs, with `capture` beside the executable as `<path>` when this is not set. Game data. | `nv2a_capture.c` |
| `RECOMP_FRAME_CAPTURE_FRAMES=N` | 1 | Frames a capture saves, in one file; with `RECOMP_FRAME_CAPTURE_EVERY=K` they are over (N - 1) * K + 1 of the title's frames. The renderer's menu (Debug) sets it too. | `nv2a_capture.c` |
| `RECOMP_FRAME_CAPTURE_EVERY=K` | 1 | The frames saved are one in every K of the title's (10 one in every 30: 9 seconds at 30 fps); each after a gap starts with the state again. The renderer's menu sets it too. | `nv2a_capture.c` |
| `RECOMP_NV2A_VK_PANEL=off\|line\|graph\|full` | off | Starts with the performance panel off, as a line, with the frame graph, or with all graphs; F10 changes it. With `RECOMP_NV2A_VK`, on Windows, in a build with `XBOXRECOMP_IMGUI` ([what it shows](../technical/nv2a-vulkan.md#the-panel)). | `nv2a_vk_panel.cpp` |
| `RECOMP_NV2A_VK_PANEL_MS=<ms>` | 500 | How often the panel sums its numbers and is drawn again with no new picture. The draw test sets 20, so it does not wait on it. | `nv2a_vk_panel.cpp` |
| `RECOMP_PERF_LOG=<s>` | off | A `[PERF]` line every s seconds: where the frames' time went ([what it says](../technical/nv2a-vulkan.md#where-a-frames-time-goes)). Any rasteriser. | `nv2a_perf.c` |
| `RECOMP_FIND_NAN` | off | Scans for NaN matrices at every report. | `nv2a_pb_exec.c` |
| `RECOMP_FIND_QUAD` | off | Scans once for quad vertices. | `nv2a_pb_exec.c` |

## Video output

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_FB_WINDOW` | off | Opens a window showing the frame buffer. | `fb_present.c`, `fb_present_sdl.c` |
| `RECOMP_FB_VA=<va>` | follows the draw surface | Pins the window to one guest address. | `fb_present.c` |
| `RECOMP_FB_WINDOW_DUMP_EVERY=N` | 0 | With `RECOMP_FB_DUMP`: dumps what the window shows every N frames. Not once Vulkan has the window (`RECOMP_NV2A_VK_PRESENT_DUMP`). | `fb_present.c` |
| `RECOMP_WINDOW_SCALE=1..8` | 2 | Client-area scale. | `fb_present.c`, `fb_present_sdl.c` |
| `RECOMP_FULLSCREEN` | off | Starts fullscreen (Win32 and SDL presenters). | `fb_present.c`, `fb_present_sdl.c` |
| `RECOMP_HEADLESS` | off | No window and a dummy audio driver. | `fb_present_sdl.c`, `apu_sdl2.c` |
| `RECOMP_CLOSE_KEEPS_RUNNING=1` | off | Closing the window only closes it instead of exiting the process. | `fb_present.c` |
| `RECOMP_D3D_PRESENT` | off | Presents through a D3D11 swap chain. | `gpu_present.c` |
| `RECOMP_PRESENT_VSYNC` | on | `0` turns vsync off. In the Vulkan window also `fifo` (the default), `mailbox`, `adaptive` or `immediate` ([which](../technical/nv2a-vulkan.md#the-window)). | `gpu_present.c`, `fb_present_sdl.c`, `nv2a_vk_present.c` |
| `RECOMP_PRESENT_FILTER` | default | Sampler filter for the D3D11 and Vulkan presents. | `gpu_present.c`, `nv2a_vk_present.c` |
| `RECOMP_VIDEO_WIDESCREEN=1` | off | Advertises the widescreen EEPROM flag to the title. This does not resize the host window or renderer output. | `kernel_xbox.c` |
| `RECOMP_VIDEO_480P=1` | off | Advertises the 480p EEPROM flag to the title. This does not change host presentation by itself. | `kernel_xbox.c` |
| `RECOMP_VIDEO=<letters>` | off | Adds dashboard video flags: `w` widescreen, `l` letterbox, `p` 480p, `h` 720p, `i` 1080i. Like the two above, the title only reads them. Either variable set (`RECOMP_VIDEO=0` too) overrides the Vulkan renderer's widescreen setting, which is on by default. | `kernel_xbox.c` |
| `RECOMP_FMV_HOST` | off | Plays a movie through the host player when the title asks to. A substitute for the title's own output. | `kernel_bridge.c` |
| `RECOMP_FMV_DUMP=<prefix>` | off | Writes two frames of a movie as BMP evidence. | `video_pump.c` |

## Audio

See the [APU](../../src/apu/README.md) and [DirectSound](../../src/audio/README.md) module references.

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_APU_TRACE` | off | Voice statistics and host playback accounting, written by a logger thread so the audio never waits on stderr. | `apu_core.c`, `apu_vp.c` |
| `RECOMP_APU_TRACE_REGS` | off | A line for every APU register access. Thousands a second: slows the title's audio interrupt. | `apu_core.c`, `apu_mmio_hook.c` |
| `RECOMP_AUDIO_HOST` | off | Host playback accounting without the rest of the trace. | `apu_core.c` |
| `RECOMP_APU_RING` | off | Ring monitor: finds a streaming writer that falls behind the play cursor. | `apu_vp.c` |
| `RECOMP_APU_SOLO=<voice>` | off | Mutes every other voice, to find where a sound comes from. | `apu_core.c` |
| `RECOMP_APU_VOICE_DUMP=<voice\|all>` | off | Dumps voices as raw PCM to `RECOMP_APU_VOICE_DUMP_FILE`. | `apu_vp.c` |
| `RECOMP_APU_RACE_DUMP=1` | off | The race counters always run: a title's voice method landing while the frame thread works on that voice, and the interrupt line out of step with the status register. The first of each kind logs an `[APU-RACE]` line, and the totals follow every 5 s while they change, with the count of voice starts and how long `VOICE_ON` leaves a voice listed and not yet active. This adds a voice dump to each first. | `apu_vp.c`, `apu_core.c` |
| `RECOMP_APU_RACE_WIDEN=<us>` | off | Holds those races' windows open, to reproduce one and to prove a fix: `VOICE_ON` waits that long (at most 5000) between listing its voice and making it active, and the frame thread 1 us before each write-back. Changes timing on purpose. | `apu_vp.c` |
| `RECOMP_APU_SSL_ADVANCE` | off | `1`: a stream voice goes on through an empty segment list to the other one, and does not replay a list it has played (xemu does both). DirectSound refills the list that finished, so under xemu's rule one late packet put its lists out of step for the rest of the stream. | `apu_vp.c` |
| `RECOMP_APU_PACE_FRAMES` | on | The frame thread paces each 32-sample voice-processor frame (0.67 ms apart, as the hardware runs them), with the device queue setting the rate. `0`: one 256-sample period at a time, with the eight frames back to back, so a title waiting for a voice to stop (DirectSound's StopEx, then GetStatus) waits up to a period for the next bunch. | `apu_core.c` |
| `RECOMP_APU_SSL_LOG=<voice\|all>` | off | A timed `[SSL]` line per stream-voice event (segment list written, list finished, voice dry and back, pause) and per interrupt delivery: a title's refills against what the voice plays. | `apu_vp.c`, `apu_core.c` |
| `RECOMP_APU_SEQ_HOLD_US=<us>` | 5000 | How long the frame thread waits, making no frame, for a title that stopped the sequencer with voices playing to start it again. Past that the frames go out silent, a hole in the sound each time: `[APU-SEQ]` counts the holds that ran out. A longer hold trades the holes for device underruns. | `apu_core.c` |
| `RECOMP_APU_SSL_TICK` | on | The sequencer's sample-limit interrupt (ISTS bit 3), raised each time the sample count reaches the title's limit. `0`: never raised. An early DirectSound (Halo, XDK 3911) answers it by setting the whole APU up again with a 10 ms stall, 23 times a second; a later one (XDK 5849) needs it to finish initialising. | `apu_core.c` |
| `RECOMP_AUDIO_WAV=<path>` | off | Records exactly what the device is given. | `apu_core.c` |
| `RECOMP_AUDIO_WAV_SECS=N` | unlimited | Caps the recording. | `apu_core.c` |
| `RECOMP_AUDIO_STATS` | on | The audio smoke test (`apu_stats.h`): a counter per thing that can make the sound pop or break up, grouped by where the cause lies (host device, APU timing, the title held up, stream supply, the output signal), for the renderer's Audio panel. The frame thread only counts and copies its period; the waveform checks run on a below-normal thread. `0` turns it off, for A/B runs. | `apu_stats.c` |
| `RECOMP_AUDIO_STATS_LOG=<s>` | off | An `[AUDIO-STATS]` line of the totals every s seconds, through the buffered trace. | `apu_stats.c` |
| `RECOMP_AUDIO_EVENTS=<file>` | off | Every smoke-test event as it is counted, in run seconds, written by the analysis thread: the same record a mark gives, for headless runs. | `apu_stats.c` |
| `RECOMP_AUDIO_MARK_DIR=<dir>` | `runs/audio-marks` | Where a mark (`xbox_AudioMark`, Pause in the renderer) saves the last 10 s of sound, the events of the minute before, the voices mixed in the last second and pad 0's presses as a `RECOMP_PAD_SCRIPT`. | `apu_stats.c` |
| `RECOMP_AUDIO_MARK_AT=<s>[,<s>...]` | off | Marks at those run seconds, as if Pause were pressed: a scripted run saves the sound, events and voices where a signature was seen. | `apu_stats.c` |
| `RECOMP_APU_HRTF` | on | `0` turns HRTF for 3D voices off. | `apu_vp.c` |
| `RECOMP_APU_MIXDOWN_ALL` | on | `0` limits the mixdown. | `apu_dsp.c` |
| `RECOMP_APU_DSP_ACK` | auto | DSP doorbell acknowledgement: `auto` derives it, `0`/`off` disables, or a list of addresses. | `apu_dsp.c` |
| `RECOMP_AUDIO_BUF_COUNT`, `RECOMP_AUDIO_BUF_SAMPLES` | built-in | Device buffer count and size. | `apu_sdl2.c`, `apu_xaudio2.c` |

## Input

See [xbox_input](../../src/input/README.md).

| Variable | Default | What it does | Where |
|---|---|---|---|
| `RECOMP_KEYBOARD` | off | Keyboard acts as a controller. | `keyboard.c`, `usb_gamepad.c` |
| `RECOMP_MKB` | off | Keyboard-and-mouse layer; tuned by `RECOMP_MKB_SENS`, `_DZ`, `_ACC`, `_FULL`, `_INVERT_Y`, `_SWAP_STICKS` or an `RECOMP_MKB_INI` file. | `mkb_input.c` |
| `RECOMP_KEY_TRACE` | off | Prints the first 40 key-downs. | `keyboard_sdl.c`, `fb_present.c` |
| `RECOMP_INPUT_DIAG` | off | Reports whether the input chain is wired. | `usb_gamepad.c` |
| `RECOMP_RUMBLE` | on | `0` turns rumble off. | `ohci.c` |
| `RECOMP_USB` | off | Enables the USB controller model. | `ohci.c` |
| `RECOMP_USB_PADS=1..4` | 1 | Number of pads plugged. | `ohci.c` |
| `RECOMP_USB_PORT=0..3` | 2 with four ports | Root port the pad appears on. | `ohci.c` |
| `RECOMP_USB_HC`, `RECOMP_USB_NDP` | model default | Host-controller selection and port count. | `ohci.c` |
| `RECOMP_USB_TRACE`, `RECOMP_USB_STATS` | off | Controller trace; completions every 5 s. | `ohci.c` |
| `RECOMP_PAD_LIVE=<file>`, `RECOMP_PAD_SCRIPT`, `RECOMP_PAD_PRESS` | off | Test input: a file read live, a script, or a periodic press. | `usb_gamepad.c` |

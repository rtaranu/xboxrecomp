/*
 * Draws a captured frame again, offline, with the executor's own code
 * (RECOMP_FRAME_CAPTURE, src/kernel/nv2a_capture.c). How to use it:
 * docs/technical/nv2a-replay.md, or --help. The parts: replay.h.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nv2a_capture.h"
#if defined(XBOXRECOMP_NV2A_VK)
#include "nv2a_vk.h"
#endif
#include "nv2a_perf.h"
#include "replay.h"

static const char *s_frames;            /* --frames: where each shown frame goes */
static int s_frames_full;               /* --frames-full: at the drawing scale */
static int s_passes;                    /* passes done */

static void frame_start(uint32_t frame) { watch_frame(frame, s_passes); }
static void frame_shown(uint32_t frame)
{
    (void)frame;
    watch_shown();
    if (s_frames)
        picture_frame(s_frames, s_frames_full);
}
static const PlayHooks s_play = { frame_start, frame_shown, watch_after };

/* The executor's capture hooks: the targets of draws and clears, for the
 * pictures and --watch. Installed only when one is asked for, so timings are
 * as before. */
static void hook_word(uint32_t subch, uint32_t method, uint32_t param)
{
    (void)subch; (void)method; (void)param;
}
static void hook_resolved(uint32_t offset, uint32_t va) { (void)offset; (void)va; }
static void hook_batch(const Nv2aRawBatch *b)
{
    picture_target(b->target);
    watch_before(b->target, b->regs[0x0304 / 4] & 1 ? 3 : 1);  /* SET_BLEND_ENABLE */
}
static void hook_clear(const Nv2aTarget *t)
{
    picture_target(t);
    watch_before(t, 2);
}
static void hook_flip(void) {}
static int  hook_saving(void) { return 0; }
static const Nv2aCaptureHooks s_hooks = {
    hook_word, hook_resolved, hook_batch, hook_clear, hook_flip, NULL, hook_saving
};

#define USAGE \
    "usage: nv2a-replay <file.nvcap> [--mode draw|vulkan|transform|walk] [--repeat N]\n" \
    "                   [--bmp out.bmp] [--bmp-full out.bmp] [--raw out.bin] [--expect in.bin]\n" \
    "                   [--mem <hex va> <bytes> out.bin] [--frames prefix] [--frames-full prefix]\n" \
    "                   [--skip frame:first[-last],...]\n" \
    "                   [--watch x,y,w,h[,hex va] --watch-frames n,...]\n"
#define HELP USAGE \
    "\nDraws a captured frame's commands again (docs/technical/nv2a-replay.md).\n\n" \
    "  --mode M            walk: commands only; transform: and vertices on the CPU;\n" \
    "                      draw: the CPU rasteriser (default); vulkan: the Vulkan one\n" \
    "  --repeat N          N passes, for timing; read the mean (all but the first two)\n" \
    "  --bmp F             the frame shown by the last flip, from guest memory\n" \
    "  --bmp-full F        the same at the drawing scale, from the card (vulkan)\n" \
    "  --raw F             that frame's pixels, raw; --expect F fails if one differs\n" \
    "  --mem VA BYTES F    guest memory at VA (hex) after the last pass\n" \
    "  --frames P          every frame shown, as P0000.bmp, P0001.bmp, ... (folder must exist)\n" \
    "  --frames-full P     the same at the drawing scale, from the card (vulkan)\n" \
    "  --skip F:A[-B],...  leave out draws A to B of frame F ('*': every frame); 64 at most\n" \
    "  --watch X,Y,W,H[,VA] --watch-frames N,...\n" \
    "                      which draws made each pixel of that region, in those frames\n" \
    "                      (16 at most), for the pixels that differ from the first\n\n" \
    "Frames count flips from 0, draws SET_BEGIN_END from 0 in each frame.\n" \
    "Exit: 0 done, 1 nothing shown or a pixel differs, 2 bad arguments or file,\n" \
    "77 no Vulkan. Build it from the toolkit the game was built with.\n"

#if defined(XBOXRECOMP_NV2A_VK)
/* What the renderer did, a pass on average; why surfaces went back, in all. */
static void vulkan_stats(int repeat)
{
    Nv2aVkStats st;
    int i;

    nv2a_vk_stats(&st);
    printf("vulkan: a pass: %.1f waits, %.1f surfaces back, %.1f touches\n",
           (double)st.flushes / repeat, (double)st.readbacks / repeat,
           (double)st.touches / repeat);
    printf("vulkan: a pass: %.1f copied on the card, %.1f placed, %.1f resolved,"
           " %.1f spread, %.1f surfaces up, %.1f textures up; gpu %.2f ms\n",
           (double)st.card_copies / repeat, (double)st.rearranged / repeat,
           (double)st.resolved / repeat, (double)st.spread / repeat,
           (double)st.surface_uploads / repeat, (double)st.texture_uploads / repeat,
           st.gpu_ms / repeat);
    for (i = 0; i < NV2A_VK_BACK_CAUSES; i++)
        if (st.back_by[i])
            printf("vulkan: back, %s: %u\n", nv2a_vk_back_name((unsigned)i), st.back_by[i]);
    for (i = 0; i < NV2A_VK_REFUSALS; i++)
        if (st.refused_by[i])
            printf("vulkan: refused, %s: %u\n", nv2a_vk_refusal_name((unsigned)i),
                   st.refused_by[i]);
    if (st.checked)                     /* RECOMP_NV2A_VK_CHECK */
        printf("vulkan: checked %u passes, %u not as through guest memory\n", st.checked,
               st.check_differ);
}
#endif

int main(int argc, char **argv)
{
    const char *path = NULL, *mode = "draw", *bmp = NULL, *raw = NULL, *expect = NULL;
    const char *mem_out = NULL, *bmp_full = NULL;
    uint32_t mem_va = 0, mem_bytes = 0;
    int repeat = 1, i, status = 0;
    uint32_t words = 0, w, h, format, bytes;
    uint8_t *full = NULL;               /* --bmp-full's picture */
    uint32_t full_w = 0, full_h = 0, full_bytes = 0, scale = 1;
    double best = 0.0, sum = 0.0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            fputs(HELP, stdout);
            return 0;
        }
        if (!strcmp(argv[i], "--mode") && i + 1 < argc) mode = argv[++i];
        else if (!strcmp(argv[i], "--repeat") && i + 1 < argc) repeat = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--bmp") && i + 1 < argc) bmp = argv[++i];
        else if (!strcmp(argv[i], "--bmp-full") && i + 1 < argc) bmp_full = argv[++i];
        else if (!strcmp(argv[i], "--raw") && i + 1 < argc) raw = argv[++i];
        else if (!strcmp(argv[i], "--expect") && i + 1 < argc) expect = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) s_frames = argv[++i];
        else if (!strcmp(argv[i], "--frames-full") && i + 1 < argc) {
            s_frames = argv[++i];
            s_frames_full = 1;
        }
        else if (!strcmp(argv[i], "--skip") && i + 1 < argc) {
            if (!play_skip(argv[++i]))
                path = "";
        }
        else if (!strcmp(argv[i], "--watch") && i + 1 < argc) {
            if (!watch_region_arg(argv[++i]))
                path = "";
        }
        else if (!strcmp(argv[i], "--watch-frames") && i + 1 < argc) {
            if (!watch_frames_arg(argv[++i]))
                path = "";
        }
        else if (!strcmp(argv[i], "--mem") && i + 3 < argc) {
            mem_va = (uint32_t)strtoul(argv[i + 1], NULL, 16);
            mem_bytes = (uint32_t)strtoul(argv[i + 2], NULL, 0);
            mem_out = argv[i + 3];
            i += 3;
        }
        else if (!path) path = argv[i];
        else path = "";
    }
    if (!path || !*path || (strcmp(mode, "draw") && strcmp(mode, "transform")
                            && strcmp(mode, "vulkan") && strcmp(mode, "walk"))
        || !watch_on() != !watch_frames_given()) {
        fputs(USAGE "nv2a-replay --help: what each option does\n", stderr);
        return 2;
    }
    if (!replay_memory_init() || !capture_load(path)) {
        fprintf(stderr, "cannot read %s\n", path);
        return 2;
    }
    if (!strcmp(mode, "vulkan")) {
#if defined(XBOXRECOMP_NV2A_VK)
        if (!nv2a_vk_init())
            return 77;                  /* no Vulkan here: a skipped test */
        g_vulkan = 1;
#else
        fprintf(stderr, "built without XBOXRECOMP_NV2A_VK\n");
        return 77;
#endif
    } else if (strcmp(mode, "draw")) {
        play_take_batches(!strcmp(mode, "transform"));
    }
    if (bmp_full && strcmp(mode, "vulkan")) {
        fprintf(stderr, "--bmp-full needs --mode vulkan\n");
        return 2;
    }
    if (bmp || bmp_full || raw || expect || s_frames || watch_on())
        nv2a_pb_exec_set_capture(&s_hooks);
    nv2a_perf_phase(NV2A_PERF_WORK);    /* RECOMP_PERF_LOG: there is no title */
    for (i = 0; i < repeat; i++) {
        double ms = play(&s_play, &words);
        s_passes++;
        printf("%s pass %d: %.2f ms\n", mode, i + 1, ms);
        if (i == 0 || ms < best)
            best = ms;
        if (i > 1)
            sum += ms;
    }
#if defined(XBOXRECOMP_NV2A_VK)
    if (g_vulkan) {
        double from = now_ms();

        nv2a_vk_wait();
        sum += now_ms() - from;
        vulkan_stats(repeat);
        if (bmp_full && g_shown_va)
            full = nv2a_vk_read_scaled(g_shown_va, &full_w, &full_h, &full_bytes, &scale);
        nv2a_vk_store();                /* for picture_row() */
    }
#endif
    printf("%s: best %.2f ms, ", mode, best);
    if (repeat > 2)
        printf("mean %.2f ms, ", sum / (repeat - 2));
    printf("%u words, %u flips", words, g_flips);
    if (g_batches)
        printf(", %u batches, %u vertices", g_batches, g_vertices);
    printf("\n");
    if (watch_on())
        watch_report();
    if (mem_out) {
        FILE *f = fopen(mem_out, "wb");

        if (!f || fwrite(g_mem + mem_va, mem_bytes, 1, f) != 1)
            status = 1;
        if (f)
            fclose(f);
    }
    format = picture_size(&w, &h, &bytes);
    if (bmp || bmp_full || raw || expect)
        printf("shown 0x%08X, %u bytes a row, %u x %u, colour format %u (%u bytes a pixel)\n",
               g_shown_va, g_shown_pitch, w, h, format, bytes);
    if ((bmp || bmp_full || raw || expect) && (!g_shown_va || !h)) {
        fprintf(stderr, "nothing was shown\n");
        return 1;
    }
    if (bmp && !picture_write_bmp(bmp, w, h, format, picture_row(0), g_shown_pitch))
        status = 1;
    if (bmp_full) {                     /* the same part of it, at the drawing scale */
        if (!full || full_bytes != bytes) {
            fprintf(stderr, "--bmp-full: the shown surface is not on the card\n");
            status = 1;
        } else {
            uint32_t fw = w * scale < full_w ? w * scale : full_w;
            uint32_t fh = h * scale < full_h ? h * scale : full_h;

            printf("full size %u x %u, scale %u\n", fw, fh, scale);
            if (!picture_write_bmp(bmp_full, fw, fh, format, full, (size_t)full_w * full_bytes))
                status = 1;
        }
        free(full);
    }
    if (raw) {
        FILE *f = fopen(raw, "wb");
        uint32_t y;

        for (y = 0; y < h; y++)
            if (!f || fwrite(picture_row(y), g_shown_pitch, 1, f) != 1)
                status = 1;
        if (f)
            fclose(f);
    }
    if (expect) {
        FILE *f = fopen(expect, "rb");
        size_t n = (size_t)g_shown_pitch * h, k, bad = 0;
        uint8_t *want = (uint8_t *)malloc(n);

        if (!f || !want || fread(want, 1, n, f) != n) {
            fprintf(stderr, "cannot read %s\n", expect);
            return 2;
        }
        fclose(f);
        for (k = 0; k + bytes <= n; k += bytes)
            bad += memcmp(want + k, picture_row((uint32_t)(k / g_shown_pitch))
                          + k % g_shown_pitch, bytes) != 0;
        printf("%zu pixels differ\n", bad);
        status |= bad != 0;
    }
    return status;
}

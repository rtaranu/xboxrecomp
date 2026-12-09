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
static int s_full;                      /* --full: pictures at the drawing scale */
static int s_last;                      /* in the last pass: pictures and --watch */
static int s_failed;                    /* a frame's picture could not be saved */

static void frame_start(uint32_t frame) { watch_frame(frame, !s_last); }
static void frame_shown(uint32_t frame)
{
    watch_shown();
    if (s_frames && s_last && !picture_frame(s_frames, frame, s_full))
        s_failed = 1;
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

/* ---- the options -------------------------------------------------------- */

typedef struct {
    const char *path, *mode, *bmp, *raw, *expect, *mem_out;
    uint32_t mem_va, mem_bytes;
    int repeat;
} Options;

static const char *const kModes[] = { "draw", "vulkan", "transform", "walk", NULL };

/* Each takes its values, or says on stderr what is wrong with them. */
static int take_mode(Options *o, char **v)
{
    int i;

    for (i = 0; kModes[i]; i++)
        if (!strcmp(v[0], kModes[i])) {
            o->mode = kModes[i];
            return 1;
        }
    fprintf(stderr, "--mode: draw, vulkan, transform or walk, not %s\n", v[0]);
    return 0;
}

static int take_repeat(Options *o, char **v)
{
    char *end;
    long n = strtol(v[0], &end, 10);

    if (end == v[0] || *end || n < 1 || n > 100000) {
        fprintf(stderr, "--repeat: a number of passes from 1, not %s\n", v[0]);
        return 0;
    }
    o->repeat = (int)n;
    return 1;
}

static int take_bmp(Options *o, char **v) { o->bmp = v[0]; return 1; }
static int take_frames(Options *o, char **v) { (void)o; s_frames = v[0]; return 1; }
static int take_full(Options *o, char **v) { (void)o; (void)v; s_full = 1; return 1; }
static int take_raw(Options *o, char **v) { o->raw = v[0]; return 1; }
static int take_expect(Options *o, char **v) { o->expect = v[0]; return 1; }

static int take_mem(Options *o, char **v)
{
    char *end_va, *end_bytes;
    unsigned long va = strtoul(v[0], &end_va, 16), bytes = strtoul(v[1], &end_bytes, 0);

    if (end_va == v[0] || *end_va || end_bytes == v[1] || *end_bytes || !bytes
        || va > 0xFFFFFFFFul || bytes > 0x100000000ull - va) {
        fprintf(stderr, "--mem: a hex address and a byte count inside 4 GB, not %s %s\n",
                v[0], v[1]);
        return 0;
    }
    o->mem_va = (uint32_t)va;
    o->mem_bytes = (uint32_t)bytes;
    o->mem_out = v[2];
    return 1;
}

static int take_skip(Options *o, char **v)
{
    (void)o;
    if (play_skip(v[0]))
        return 1;
    fprintf(stderr, "--skip: frame:first[-last],... (64 at most), not %s\n", v[0]);
    return 0;
}

static int take_watch(Options *o, char **v)
{
    (void)o;
    if (watch_region_arg(v[0]))
        return 1;
    fprintf(stderr, "--watch: x,y,w,h or x,y,w,h,hex va, inside 4096 x 4096, not %s\n", v[0]);
    return 0;
}

static int take_watch_frames(Options *o, char **v)
{
    (void)o;
    if (watch_frames_arg(v[0]))
        return 1;
    fprintf(stderr, "--watch-frames: frame numbers, n,... (16 at most), not %s\n", v[0]);
    return 0;
}

static const struct {
    const char *name;
    int values;
    int (*take)(Options *o, char **v);
    const char *spelt, *help;           /* for --help */
} kOptions[] = {
    { "--mode", 1, take_mode, "M",
      "walk: commands only; transform: and vertices on the\n"
      "CPU; draw: the CPU rasteriser (default); vulkan: the\n"
      "Vulkan one" },
    { "--repeat", 1, take_repeat, "N",
      "N passes, for timing; read the mean (all but the\n"
      "first two)" },
    { "--bmp", 1, take_bmp, "F", "the frame shown by the last flip, from guest memory" },
    { "--frames", 1, take_frames, "P",
      "every frame shown, as P0000.bmp, P0001.bmp, ...\n"
      "(the folder must exist)" },
    { "--full", 0, take_full, "",
      "--bmp's and --frames' pictures at the drawing scale,\n"
      "from the card (vulkan)" },
    { "--raw", 1, take_raw, "F", "the last frame's pixels from guest memory, raw" },
    { "--expect", 1, take_expect, "F", "fails if a pixel differs from that --raw file" },
    { "--mem", 3, take_mem, "VA BYTES F", "guest memory at VA (hex) after the last pass" },
    { "--skip", 1, take_skip, "F:A[-B],...",
      "leave out draws A to B of frame F ('*': every\n"
      "frame); 64 at most" },
    { "--watch", 1, take_watch, "X,Y,W,H[,VA]",
      "which draws made each pixel of that region, for the\n"
      "pixels that end otherwise than in the first of the\n"
      "--watch-frames; of the surface shown, or the one at\n"
      "VA (hex)" },
    { "--watch-frames", 1, take_watch_frames, "N,...", "the frames to --watch, 16 at most" },
};
#define OPTIONS (sizeof kOptions / sizeof kOptions[0])

static void help(void)
{
    size_t i;

    puts("usage: nv2a-replay <file.nvcap> [options]\n\n"
         "Draws a captured frame's commands again (docs/technical/nv2a-replay.md).\n");
    for (i = 0; i < OPTIONS; i++) {
        const char *h = kOptions[i].help;
        int col = printf("  %s %s", kOptions[i].name, kOptions[i].spelt);

        while (*h) {                    /* each line of it in the second column */
            const char *nl = strchr(h, '\n');
            int n = nl ? (int)(nl - h) : (int)strlen(h);

            printf("%*s%.*s\n", col < 24 ? 24 - col : 1, "", n, h);
            col = 0;
            h += n + (nl != NULL);
        }
    }
    puts("\nFrames count flips from 0, draws SET_BEGIN_END from 0 in each frame. Pictures\n"
         "and --watch come from the last pass, and slow it down: read times without them.\n"
         "Exit: 0 done, 1 nothing shown, a picture not saved or a pixel differs, 2 bad\n"
         "arguments or file, 77 no Vulkan.\n"
         "Build it from the toolkit the game was built with.");
}

/* 0 and a reason on stderr if they are not options that go together. */
static int parse(int argc, char **argv, Options *o)
{
    int i;
    size_t k;

    o->mode = "draw";
    o->repeat = 1;
    for (i = 1; i < argc; i++) {
        if (argv[i][0] != '-' || !argv[i][1]) {
            if (o->path) {
                fprintf(stderr, "one capture file: %s or %s\n", o->path, argv[i]);
                return 0;
            }
            o->path = argv[i];
            continue;
        }
        for (k = 0; k < OPTIONS && strcmp(argv[i], kOptions[k].name); k++)
            ;
        if (k == OPTIONS) {
            fprintf(stderr, "no option %s\n", argv[i]);
            return 0;
        }
        if (argc - 1 - i < kOptions[k].values) {
            fprintf(stderr, "%s %s: not enough values\n", argv[i], kOptions[k].spelt);
            return 0;
        }
        if (!kOptions[k].take(o, argv + i + 1))
            return 0;
        i += kOptions[k].values;
    }
    if (!o->path) {
        fprintf(stderr, "no capture file\n");
        return 0;
    }
    if (watch_on() != watch_frames_given()) {
        fprintf(stderr, "--watch and --watch-frames go together\n");
        return 0;
    }
    if (s_full && strcmp(o->mode, "vulkan")) {
        fprintf(stderr, "--full needs --mode vulkan\n");
        return 0;
    }
    if (s_full && !o->bmp && !s_frames) {
        fprintf(stderr, "--full is for the pictures of --bmp and --frames\n");
        return 0;
    }
    return 1;
}

/* ---- after the passes --------------------------------------------------- */

static int write_mem(const Options *o)
{
    FILE *f = fopen(o->mem_out, "wb");
    int ok = f && fwrite(g_mem + o->mem_va, o->mem_bytes, 1, f) == 1;

    if (f)
        fclose(f);
    if (!ok)
        fprintf(stderr, "cannot write %s\n", o->mem_out);
    return ok;
}

/* The last frame shown, from guest memory: rows whole, padding too. */
static int write_raw(const char *path, uint32_t h)
{
    FILE *f = fopen(path, "wb");
    uint32_t y;
    int ok = f != NULL;

    for (y = 0; ok && y < h; y++)
        ok = fwrite(picture_row(y), g_shown_pitch, 1, f) == 1;
    if (f)
        fclose(f);
    if (!ok)
        fprintf(stderr, "cannot write %s\n", path);
    return ok;
}

/* 0 the same, 1 a pixel differs, 2 the file cannot be read. */
static int expect_raw(const char *path, uint32_t h, uint32_t bytes)
{
    FILE *f = fopen(path, "rb");
    size_t n = (size_t)g_shown_pitch * h, k, bad = 0;
    uint8_t *want = (uint8_t *)malloc(n ? n : 1);

    if (!f || !want || fread(want, 1, n, f) != n) {
        fprintf(stderr, "cannot read %s\n", path);
        if (f)
            fclose(f);
        free(want);
        return 2;
    }
    fclose(f);
    for (k = 0; k + bytes <= n; k += bytes)
        bad += memcmp(want + k, picture_row((uint32_t)(k / g_shown_pitch))
                      + k % g_shown_pitch, bytes) != 0;
    free(want);
    printf("%zu pixels differ\n", bad);
    return bad != 0;
}

int main(int argc, char **argv)
{
    Options o = { 0 };
    int i, status = 0;
    uint32_t words = 0, w, h, format, bytes;
    double best = 0.0, sum = 0.0;

    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            help();
            return 0;
        }
    if (!parse(argc, argv, &o)) {
        fputs("nv2a-replay --help: what each option does\n", stderr);
        return 2;
    }
    if (!replay_memory_init() || !capture_load(o.path)) {
        fprintf(stderr, "cannot read %s\n", o.path);
        return 2;
    }
    if (!strcmp(o.mode, "vulkan")) {
#if defined(XBOXRECOMP_NV2A_VK)
        if (!nv2a_vk_init())
            return 77;                  /* no Vulkan here: a skipped test */
        g_vulkan = 1;
#else
        fprintf(stderr, "built without XBOXRECOMP_NV2A_VK\n");
        return 77;
#endif
    } else if (strcmp(o.mode, "draw")) {
        play_take_batches(!strcmp(o.mode, "transform"));
    }
    if (o.bmp || o.raw || o.expect || s_frames || watch_on())
        nv2a_pb_exec_set_capture(&s_hooks);
    nv2a_perf_phase(NV2A_PERF_WORK);    /* RECOMP_PERF_LOG: there is no title */
    for (i = 0; i < o.repeat; i++) {
        double ms;

        s_last = i == o.repeat - 1;
        ms = play(&s_play, &words);
        printf("%s pass %d: %.2f ms\n", o.mode, i + 1, ms);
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
        vulkan_stats(o.repeat);
        nv2a_vk_store();                /* for picture_row() */
    }
#endif
    printf("%s: best %.2f ms, ", o.mode, best);
    if (o.repeat > 2)
        printf("mean %.2f ms, ", sum / (o.repeat - 2));
    printf("%u words, %u flips", words, g_flips);
    if (g_batches)
        printf(", %u batches, %u vertices", g_batches, g_vertices);
    printf("\n");
    if (watch_on())
        watch_report();
    if (o.mem_out && !write_mem(&o))
        status = 1;
    status |= s_failed;
    if (!o.bmp && !o.raw && !o.expect)
        return status;
    format = picture_size(&w, &h, &bytes);
    printf("shown 0x%08X, %u bytes a row, %u x %u, colour format %u (%u bytes a pixel)\n",
           g_shown_va, g_shown_pitch, w, h, format, bytes);
    if (!g_shown_va || !h) {
        fprintf(stderr, "nothing was shown\n");
        return 1;
    }
    if (o.bmp) {
        int got = picture_save(o.bmp, s_full);

        if (s_full && got == PICTURE_SAVED) {
            uint32_t fw, fh, scale;

            picture_card_size(&fw, &fh, &scale);
            printf("full size %u x %u, scale %u\n", fw, fh, scale);
        }
        status |= !picture_said(o.bmp, got);
    }
    if (o.raw && !write_raw(o.raw, h))
        status = 1;
    if (o.expect) {
        int differ = expect_raw(o.expect, h, bytes);

        if (differ == 2)
            return 2;
        status |= differ;
    }
    return status;
}

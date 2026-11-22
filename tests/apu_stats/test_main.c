/* apu_stats: the output detectors find a hole, a click and clipping, and
 * stay quiet on clean sound and on a loud noisy attack; the event ring
 * keeps order, caps a flood and survives overwrite; RECOMP_AUDIO_STATS=0
 * counts nothing; a mark saves the sound, the events and the pad input. */
#include "apu_stats.h"

#if defined(_WIN32)
#include <windows.h>
#endif
#include <math.h>
#include <stdio.h>
#include <string.h>

#define P 256                        /* frames per period, as the APU's */

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

static double phase;
static unsigned rng = 12345;

static int noise(void) { rng = rng * 1103515245u + 12345u; return (int)((rng >> 16) & 0x7FFF) - 16384; }

/* a quiet 440 Hz sine, amplitude amp */
static void sine(int16_t *s, int n, int amp)
{
    for (int i = 0; i < n; i++) {
        int16_t v = (int16_t)(sin(phase) * amp);
        s[i * 2] = s[i * 2 + 1] = v;
        phase += 2 * 3.14159265358979 * 440 / 48000;
    }
}

static void feed(int16_t *s, int periods_after)
{
    apu_stats_period(s, P);
    for (int k = 0; k < periods_after; k++) {
        int16_t t[P * 2];
        sine(t, P, 4000);
        apu_stats_period(t, P);
    }
}

/* the checks run on the analysis thread; run them now, then count */
static uint32_t delta(int kind, uint32_t *last)
{
    apu_stats_analyse_now();
    uint32_t t = xbox_AudioStatTotal(kind), d = t - last[kind];
    last[kind] = t;
    return d;
}

static int test_detectors(void)
{
    int16_t s[P * 2];
    uint32_t last[APU_ST_KINDS] = { 0 };
    int k;

    /* clean sine: nothing */
    for (k = 0; k < 40; k++) { sine(s, P, 4000); apu_stats_period(s, P); }
    CHECK(delta(APU_ST_CLICK, last) == 0, "clean sine clicked");
    CHECK(delta(APU_ST_HOLE, last) == 0, "clean sine holed");
    CHECK(delta(APU_ST_CLIP, last) == 0, "clean sine clipped");

    /* a 64-frame hole of digital zero mid-sound */
    sine(s, P, 4000);
    for (k = 100; k < 164; k++) s[k * 2] = s[k * 2 + 1] = 0;
    /* keep the edges loud enough to count */
    s[99 * 2] = s[99 * 2 + 1] = 3000;
    s[164 * 2] = s[164 * 2 + 1] = 3000;
    feed(s, 2);
    CHECK(delta(APU_ST_HOLE, last) == 1, "hole not found");

    /* a fade to silence and a long pause: no hole */
    for (k = 0; k < 40; k++) { memset(s, 0, sizeof(s)); apu_stats_period(s, P); }
    sine(s, P, 4000);
    feed(s, 2);
    CHECK(delta(APU_ST_HOLE, last) == 0, "a pause counted as a hole");

    /* one sample jumping 20000 in the quiet sine: a click */
    delta(APU_ST_CLICK, last);
    sine(s, P, 2000);
    s[128 * 2] = 22000;
    feed(s, 2);
    CHECK(delta(APU_ST_CLICK, last) >= 1, "click not found");

    /* a loud noise burst over several periods (a gunshot): no click */
    for (k = 0; k < 4; k++) { sine(s, P, 2000); apu_stats_period(s, P); }
    delta(APU_ST_CLICK, last);
    for (k = 0; k < 6; k++) {
        for (int i = 0; i < P; i++) { int v = noise(); s[i * 2] = (int16_t)v; s[i * 2 + 1] = (int16_t)(v / 2); }
        apu_stats_period(s, P);
    }
    for (k = 0; k < 4; k++) { sine(s, P, 2000); apu_stats_period(s, P); }
    {
        uint32_t c = delta(APU_ST_CLICK, last);
        /* the burst's own edges may count once each; its body must not */
        CHECK(c <= 2, "noise burst gave %u clicks", c);
    }

    /* a step of 3000 where one 32-sample frame meets the next: an edge; the
     * same step inside a frame: not one (nor a click: under its floor) */
    for (k = 0; k < 4; k++) { sine(s, P, 2000); apu_stats_period(s, P); }
    delta(APU_ST_EDGE, last);
    delta(APU_ST_CLICK, last);
    sine(s, P, 2000);
    for (int i = 96; i < 200; i++) { s[i * 2] += 3000; s[i * 2 + 1] += 3000; }   /* back down mid-frame */
    feed(s, 2);
    CHECK(delta(APU_ST_EDGE, last) == 1, "frame-edge step not found");
    for (k = 0; k < 4; k++) { sine(s, P, 2000); apu_stats_period(s, P); }
    delta(APU_ST_EDGE, last);
    sine(s, P, 2000);
    for (int i = 100; i < 200; i++) { s[i * 2] += 3000; s[i * 2 + 1] += 3000; }
    feed(s, 2);
    CHECK(delta(APU_ST_EDGE, last) == 0, "mid-frame step counted as an edge");
    CHECK(delta(APU_ST_CLICK, last) == 0, "a 3000 step counted as a click");

    /* event text */
    {
        XboxAudioEvent e = { 0, APU_ST_STARVED, APU_ST_VOICE_VALUE(65, 30) };
        char t[160];
        xbox_AudioEventText(&e, t, sizeof(t));
        CHECK(!strcmp(t, "voice 65, dry 20.0 ms"), "text: %s", t);
        e.kind = APU_ST_REPLAY;
        e.value = APU_ST_VOICE_VALUE(3, 1);
        xbox_AudioEventText(&e, t, sizeof(t));
        CHECK(!strcmp(t, "voice 3, list B"), "text: %s", t);
        e.kind = APU_ST_SLOW_READ;
        e.value = APU_ST_SREAD_VALUE(212, 64);
        xbox_AudioEventText(&e, t, sizeof(t));
        CHECK(!strcmp(t, "212 ms, 64 KB"), "text: %s", t);
        e.kind = APU_ST_GAP;
        e.value = 25500;
        xbox_AudioEventText(&e, t, sizeof(t));
        CHECK(!strcmp(t, "25.5 ms"), "text: %s", t);
        e.kind = APU_ST_HOLE;
        e.value = 96;
        xbox_AudioEventText(&e, t, sizeof(t));
        CHECK(!strcmp(t, "2.0 ms of zero"), "text: %s", t);
        for (int k2 = 0; k2 < APU_ST_KINDS; k2++)
            CHECK(xbox_AudioStatCategory(k2) >= 0 && xbox_AudioStatCategory(k2) < APU_CAT_COUNT
                  && *xbox_AudioStatName(k2) && *xbox_AudioStatHint(k2), "kind %d incomplete", k2);
        for (int c2 = 0; c2 < APU_CAT_COUNT; c2++)
            CHECK(*xbox_AudioCategoryName(c2) && *xbox_AudioCategoryHint(c2), "category %d incomplete", c2);
    }

    /* full-scale samples: clipping */
    sine(s, P, 4000);
    s[10 * 2] = 32767; s[11 * 2] = -32768;
    feed(s, 2);
    CHECK(delta(APU_ST_CLIP, last) == 1, "clip not counted");

    /* clipped only at the bottom, as the DSP mixdown does it (-32767) */
    sine(s, P, 4000);
    s[10 * 2] = -32767; s[10 * 2 + 1] = -32767;
    feed(s, 2);
    CHECK(delta(APU_ST_CLIP, last) == 1, "mixdown's negative clip not counted");
    return 0;
}

static int test_ring(void)
{
    XboxAudioEvent ev[64];
    uint32_t cur = 0;
    int n, i;
    int64_t t0 = xbox_AudioNowUs();

    /* order and values */
    for (i = 0; i < 5; i++)
        apu_stats_event(APU_ST_GAP, 1000 + i, t0 + i);
    n = xbox_AudioEvents(ev, 64, &cur);
    CHECK(n == 5, "read %d events, want 5", n);
    for (i = 0; i < n; i++)
        CHECK(ev[i].kind == APU_ST_GAP && ev[i].value == 1000 + i, "event %d wrong", i);
    CHECK(xbox_AudioEvents(ev, 64, &cur) == 0, "cursor did not advance");

    /* a flood in one second: all counted, 20 kept */
    {
        uint32_t before = xbox_AudioStatTotal(APU_ST_CLIP);
        int64_t t = (t0 / 1000000 + 10) * 1000000;
        for (i = 0; i < 100; i++)
            apu_stats_event(APU_ST_CLIP, i, t + i);
        CHECK(xbox_AudioStatTotal(APU_ST_CLIP) - before == 100, "flood not all counted");
        n = xbox_AudioEvents(ev, 64, &cur);
        CHECK(n == 20, "flood kept %d, want 20", n);
    }

    /* overwrite: a reader far behind gets the newest ring's worth, in order */
    {
        static XboxAudioEvent big[8192];
        uint32_t c2 = cur;
        for (i = 0; i < 6000; i++)
            apu_stats_event(APU_ST_MARK, i, ((t0 / 1000000) + 100 + i) * 1000000);
        n = xbox_AudioEvents(big, 8192, &c2);
        CHECK(n == 4096, "behind reader got %d, want 4096", n);
        CHECK(n && big[n - 1].value == 5999, "last value %d", n ? big[n - 1].value : -1);
        for (i = 1; i < n; i++)
            if (big[i].value != big[i - 1].value + 1) { CHECK(0, "out of order at %d", i); break; }
    }
    return 0;
}

static int test_off(void)
{
    int16_t s[P * 2];
    XboxAudioEvent ev[4];
    uint32_t cur = 0;

    CHECK(!apu_stats_on(), "RECOMP_AUDIO_STATS=0 not seen");
    apu_stats_event(APU_ST_UNDERRUN, 0, 0);
    memset(s, 0x7f, sizeof(s));
    apu_stats_period(s, P);
    CHECK(xbox_AudioStatTotal(APU_ST_UNDERRUN) == 0, "counted while off");
    CHECK(xbox_AudioEvents(ev, 4, &cur) == 0, "ring written while off");
    return 0;
}

/* a mark writes a WAV of what was played (here 2 s) and the event list */
static int test_mark(const char *dir)
{
    int16_t s[P * 2];
    char path[600];
    FILE *f = NULL;
    long size = 0;
    int k;

    for (k = 0; k < 375; k++) { sine(s, P, 4000); apu_stats_period(s, P); }   /* 2 s */
    apu_stats_event(APU_ST_UNDERRUN, 0, 0);
#if defined(_WIN32)
    apu_stats_input(0, 0x01, 0);           /* A down */
    Sleep(200);
    apu_stats_input(0x10, 0, 0);           /* A up, Start down */
    Sleep(50);
    apu_stats_input(0, 0, 0);
#endif
    xbox_AudioMark();
    /* the save runs on its own thread: wait for the txt, written last */
    for (k = 0; k < 200; k++) {
#if defined(_WIN32)
        WIN32_FIND_DATAA fd;
        HANDLE h;
        snprintf(path, sizeof(path), "%s/mark-*.txt", dir);
        h = FindFirstFileA(path, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            FindClose(h);
            Sleep(50);
            snprintf(path, sizeof(path), "%s/%.*s.wav", dir,
                     (int)(strlen(fd.cFileName) - 4), fd.cFileName);
            f = fopen(path, "rb");
            break;
        }
        Sleep(10);
#else
        break;
#endif
    }
    CHECK(f != NULL, "no mark files in %s", dir);
#if defined(_WIN32)
    if (f) {
        /* the txt: the underrun, the sections, A then Start as a pad script */
        static char txt[65536];
        FILE *tf;
        size_t got;
        snprintf(path + strlen(path) - 4, 5, ".txt");
        tf = fopen(path, "rb");
        got = tf ? fread(txt, 1, sizeof(txt) - 1, tf) : 0;
        if (tf) fclose(tf);
        txt[got] = 0;
        CHECK(strstr(txt, " underrun ") != NULL, "no underrun in the mark: %s", txt);
        CHECK(strstr(txt, "[voices]") && strstr(txt, "[totals]"), "sections missing");
        char *in = strstr(txt, "[input]");
        CHECK(in && strstr(in, ":a:") && strstr(in, ":start:"), "input missing: %s", in ? in : "");
        snprintf(path + strlen(path) - 4, 5, ".wav");
    }
#endif
    if (f) {
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        fclose(f);
        CHECK(size == 44 + 375 * P * 4, "wav is %ld bytes, want %d", size, 44 + 375 * P * 4);
    }
    CHECK(xbox_AudioStatTotal(APU_ST_MARK) == 1, "mark not counted");
    return 0;
}

/* With the record full (11 s played), a mark keeps clear of the frames the
 * frame thread may be writing: 10 s less REC_GUARD (0.1 s) in apu_stats.c. */
static int test_mark_full(const char *dir)
{
    int16_t s[P * 2];
    char path[600];
    long size = -1;
    int k;

#if defined(_WIN32)
    {   /* an earlier run's files would be found first */
        WIN32_FIND_DATAA fd;
        HANDLE h;
        snprintf(path, sizeof(path), "%s/mark-*", dir);
        if ((h = FindFirstFileA(path, &fd)) != INVALID_HANDLE_VALUE) {
            do {
                snprintf(path, sizeof(path), "%s/%s", dir, fd.cFileName);
                DeleteFileA(path);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
#endif
    for (k = 0; k < 2063; k++) { sine(s, P, 4000); apu_stats_period(s, P); }   /* 11 s */
    xbox_AudioMark();
    for (k = 0; k < 200 && size < 0; k++) {
#if defined(_WIN32)
        WIN32_FIND_DATAA fd;
        HANDLE h;
        snprintf(path, sizeof(path), "%s/mark-*.txt", dir);
        h = FindFirstFileA(path, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            FILE *f;
            FindClose(h);
            snprintf(path, sizeof(path), "%s/%.*s.wav", dir,
                     (int)(strlen(fd.cFileName) - 4), fd.cFileName);
            if ((f = fopen(path, "rb"))) {
                fseek(f, 0, SEEK_END);
                size = ftell(f);
                fclose(f);
            }
        }
        Sleep(10);
#else
        break;
#endif
    }
    CHECK(size == 44 + (480000 - 4800) * 4, "wav is %ld bytes, want %d", size,
          44 + (480000 - 4800) * 4);
    return 0;
}

/* a recorded WAV (44-byte header, 48 kHz stereo) through the detectors, a
 * period at a time; each event's time from the file's end. A tool, not a
 * test: no WAV of game sound lives in the repository. */
static int run_wav(const char *path)
{
    static int16_t buf[48000 * 600][2];
    FILE *f = fopen(path, "rb");
    long n, k;
    int kinds[] = { APU_ST_EDGE, APU_ST_CLICK, APU_ST_HOLE, APU_ST_CLIP };

    if (!f) { printf("cannot open %s\n", path); return 1; }
    fseek(f, 44, SEEK_SET);
    n = (long)fread(buf, 4, sizeof(buf) / 4, f);
    fclose(f);
    n -= n % P;
    for (k = 0; k < n; k += P) {
        uint32_t before[4];
        for (int j = 0; j < 4; j++) before[j] = xbox_AudioStatTotal(kinds[j]);
        apu_stats_period(buf[k], P);
        apu_stats_analyse_now();
        for (int j = 0; j < 4; j++)
            if (xbox_AudioStatTotal(kinds[j]) != before[j])
                /* judged a period late: the event is in the period before */
                printf("  %-10s period ending %7.3f s\n", xbox_AudioStatName(kinds[j]),
                       (k - n) / 48000.0);
    }
    printf("%s: %.1f s, edge=%u click=%u hole=%u clip=%u\n", path, n / 48000.0,
           xbox_AudioStatTotal(APU_ST_EDGE), xbox_AudioStatTotal(APU_ST_CLICK),
           xbox_AudioStatTotal(APU_ST_HOLE), xbox_AudioStatTotal(APU_ST_CLIP));
    return 0;
}

/* What the smoke test costs: the frame thread's copy of a period, and the
 * analysis thread's checks of it, in ns per 256-frame period (the APU hands
 * over 187.5 a second). A tool, not a test: timings vary by machine. */
static int bench(void)
{
    static int16_t s[P * 2];
    const int n = 200000;
    int64_t t0, t1, t2;
    int k;

    sine(s, P, 4000);
    t0 = xbox_AudioNowUs();
    for (k = 0; k < n; k++) {
        apu_stats_period(s, P);
        if ((k & 511) == 511) {            /* keep the analysis from skipping */
            t1 = xbox_AudioNowUs();
            apu_stats_analyse_now();
            t0 += xbox_AudioNowUs() - t1;
        }
    }
    t1 = xbox_AudioNowUs();
    /* the checks, a batch at a time: the analysis thread sleeps 10 ms between
     * passes, so it rarely takes a batch first */
    t2 = 0;
    for (k = 0; k < 300; k++) {
        int64_t a;
        int j;
        for (j = 0; j < 32; j++) apu_stats_period(s, P);
        a = xbox_AudioNowUs();
        apu_stats_analyse_now();
        t2 += xbox_AudioNowUs() - a;
    }
    printf("frame thread, copy of a period: %.0f ns (%.1f us per second of sound)\n",
           (t1 - t0) * 1000.0 / n, (t1 - t0) * 187.5 / n);
    printf("analysis thread, checks of a period: %.0f ns (%.1f us per second of sound)\n",
           t2 * 1000.0 / 9600, t2 * 187.5 / 9600);
    return 0;
}

int main(int argc, char **argv)
{
    const char *t = argc > 1 ? argv[1] : "";
    if (!strcmp(t, "detectors")) test_detectors();
    else if (!strcmp(t, "ring")) test_ring();
    else if (!strcmp(t, "off")) test_off();
    else if (!strcmp(t, "mark") && argc > 2) test_mark(argv[2]);
    else if (!strcmp(t, "mark_full") && argc > 2) test_mark_full(argv[2]);
    else if (!strcmp(t, "wav") && argc > 2) return run_wav(argv[2]);
    else if (!strcmp(t, "bench")) return bench();
    else { printf("usage: apu_stats_test detectors|ring|off\n"); return 2; }
    printf("%s: %s\n", t, fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}

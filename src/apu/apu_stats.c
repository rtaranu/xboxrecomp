/* Audio smoke test (apu_stats.h). Self-contained, so a test can compile it
 * alone. */
#include "apu_stats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
typedef volatile LONG st_atomic;
#define ST_INC(p)      ((uint32_t)InterlockedIncrement((p)))
#define ST_LOAD(p)     ((uint32_t)InterlockedCompareExchange((p), 0, 0))
#define ST_STORE(p, v) InterlockedExchange((p), (LONG)(v))
#define ST_CAS(p, o, n) (InterlockedCompareExchange((p), (LONG)(n), (LONG)(o)) == (LONG)(o))
static SRWLOCK s_an_lock = SRWLOCK_INIT;
#define AN_LOCK()   AcquireSRWLockExclusive(&s_an_lock)
#define AN_UNLOCK() ReleaseSRWLockExclusive(&s_an_lock)
static int64_t st_now_us(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)(c.QuadPart / f.QuadPart) * 1000000LL +
           (int64_t)(c.QuadPart % f.QuadPart) * 1000000LL / f.QuadPart;
}
static void st_sleep_ms(int ms) { Sleep((DWORD)ms); }
#else
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
typedef volatile uint32_t st_atomic;
#define ST_INC(p)      (__atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST))
#define ST_LOAD(p)     (__atomic_load_n((p), __ATOMIC_SEQ_CST))
#define ST_STORE(p, v) (__atomic_store_n((p), (uint32_t)(v), __ATOMIC_SEQ_CST))
static int st_cas(st_atomic *p, uint32_t o, uint32_t n)
{
    return __atomic_compare_exchange_n(p, &o, n, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
#define ST_CAS(p, o, n) st_cas((p), (o), (n))
static pthread_mutex_t s_an_lock = PTHREAD_MUTEX_INITIALIZER;
#define AN_LOCK()   pthread_mutex_lock(&s_an_lock)
#define AN_UNLOCK() pthread_mutex_unlock(&s_an_lock)
static int64_t st_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}
static void st_sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }
#endif

#define RATE 48000

static const struct { const char *name, *hint; int cat; } s_kind[APU_ST_KINDS] = {
    { "underrun", "The audio device ran out of sound to play: a gap or a click.", APU_CAT_HOST },
    { "refused", "The device queue was full, so a whole device buffer was thrown away: a hard cut.", APU_CAT_HOST },
    { "stall", "The device stopped taking sound for 200 ms; the host clock paces the APU and periods are dropped.", APU_CAT_HOST },
    { "frame gap", "The APU frame thread produced nothing for over 20 ms.", APU_CAT_TIMING },
    { "trap", "The title's sound code held the APU front end stopped for over 20 ms.", APU_CAT_TIMING },
    { "seq stop", "The title stopped the sequencer longer than the hold, so frames went out silent.", APU_CAT_TIMING },
    { "slow read", "A file read took 5 ms or more on the host. Reads run on the title's thread, so a sound whose data is still loading starts late.", APU_CAT_TITLE },
    { "dpc stall", "The title busy-waited 1 ms or more (KeStallExecutionProcessor), often on its timer thread.", APU_CAT_TITLE },
    { "starved", "A stream voice ran out of segments and the title refilled it later: the title's feeder was late.", APU_CAT_STREAM },
    { "replay", "A stream voice went on to a segment list it had already played and the title had not rewritten (RECOMP_APU_SSL_ADVANCE=0).", APU_CAT_STREAM },
    { "hole", "A run of exact silence cut into sound in the output.", APU_CAT_SIGNAL },
    { "click", "An isolated jump in the output waveform, much sharper than the sound around it (a loud attack can count).", APU_CAT_SIGNAL },
    { "frame edge", "A sharp jump exactly where one 32-sample APU frame meets the next: the APU's doing, not the title's sound.", APU_CAT_SIGNAL },
    { "clip", "Output samples at full scale: the mix is clipping.", APU_CAT_SIGNAL },
    { "mark", "You marked this moment.", APU_CAT_MARK },
};

static const struct { const char *name, *hint; } s_cat[APU_CAT_COUNT] = {
    { "Host device",
      "The host's audio device: underruns, refused buffers, a stalled device. "
      "Next: RECOMP_AUDIO_HOST=1 (host playback accounting), the device buffers "
      "(RECOMP_AUDIO_BUF_COUNT, RECOMP_AUDIO_BUF_SAMPLES), another program holding the device." },
    { "APU timing",
      "The APU frame thread: gaps, the front end held by the title's sound code, a stopped sequencer. "
      "Next: RECOMP_APU_TRACE=1 ([APU-IRQ] lines), then RECOMP_APU_TRACE_REGS around one gap." },
    { "Title held up",
      "The title's threads: slow file reads, long busy-waits. A sound whose data or command comes late starts late. "
      "Next: RECOMP_LOG_READS=1 around the moment, or the stalling caller in a debugger." },
    { "Stream supply",
      "Stream voices: one ran dry and was refilled late (the title's feeder), or replayed a list. "
      "Next: RECOMP_APU_SSL_LOG=<voice> on the voice the event names." },
    { "Output signal",
      "What reached the device: holes, clicks, jumps on the APU's frame edges, clipping. With every row above clean "
      "the cause is inside the mix: the mark's voice list for candidates, then RECOMP_APU_SOLO=<voice> and "
      "RECOMP_APU_VOICE_DUMP=<voice>." },
    { "Marks", "Moments you marked with Pause." },
};

/* ---- switch ---- */

static int s_on = -1;
static int64_t s_t0;                    /* run time 0, for the files */

/* run time 0: the process's start on Windows (its creation time set against
 * the same clock now), else the first call */
static int64_t st_start_us(void)
{
    int64_t now = st_now_us();
#if defined(_WIN32)
    FILETIME c, x, k, u, sys;
    if (GetProcessTimes(GetCurrentProcess(), &c, &x, &k, &u)) {
        int64_t created, wall, age;
        GetSystemTimePreciseAsFileTime(&sys);
        created = (int64_t)((uint64_t)c.dwHighDateTime << 32 | c.dwLowDateTime);
        wall = (int64_t)((uint64_t)sys.dwHighDateTime << 32 | sys.dwLowDateTime);
        age = (wall - created) / 10;           /* 100 ns units to us */
        if (age >= 0)
            return now - age;
    }
#endif
    return now;
}

int apu_stats_on(void)
{
    if (s_on < 0) {
        const char *e = getenv("RECOMP_AUDIO_STATS");
        s_t0 = st_start_us();
        s_on = !(e && *e == '0');
    }
    return s_on;
}

static double st_run_s(int64_t t_us) { return (t_us - s_t0) / 1e6; }

/* ---- totals and the event ring ---- */

/* A writer takes an index, clears the slot's seq, fills it and publishes
 * seq = index + 1; a reader keeps a slot only if seq read before and after
 * the copy is the index it wanted. */
#define ST_RING 4096                       /* power of two */
/* more than this many events of one kind in one second still count, but
 * stay out of the ring, so a flood cannot wipe the history */
#define ST_RING_PER_SEC 20

static st_atomic s_total[APU_ST_KINDS];
static st_atomic s_head;
static struct {
    st_atomic seq;
    XboxAudioEvent e;
} s_ring[ST_RING];
static st_atomic s_lim_sec[APU_ST_KINDS], s_lim_n[APU_ST_KINDS];

static void st_push(int kind, int32_t value, int64_t t_us)
{
    uint32_t sec = (uint32_t)(t_us / 1000000);
    uint32_t i, at;

    if (ST_LOAD(&s_lim_sec[kind]) != sec) {
        ST_STORE(&s_lim_sec[kind], sec);
        ST_STORE(&s_lim_n[kind], 0);
    }
    if (ST_INC(&s_lim_n[kind]) > ST_RING_PER_SEC)
        return;
    i = ST_INC(&s_head) - 1;
    at = i & (ST_RING - 1);
    ST_STORE(&s_ring[at].seq, 0);
    s_ring[at].e.t_us = t_us;
    s_ring[at].e.kind = kind;
    s_ring[at].e.value = value;
    ST_STORE(&s_ring[at].seq, i + 1);
}

void apu_stats_event(int kind, int32_t value, int64_t t_us)
{
    if (!apu_stats_on() || kind < 0 || kind >= APU_ST_KINDS)
        return;
    ST_INC(&s_total[kind]);
    st_push(kind, value, t_us ? t_us : st_now_us());
}

/* ---- device queue (frame thread) ---- */

static int64_t s_q_sec = -1;
static int s_q_cur;
static st_atomic s_q_min = -1;             /* none yet */
static st_atomic s_q_high;

void apu_stats_queue(int queued, int high, int64_t now_us)
{
    int64_t sec = now_us / 1000000;

    if (!apu_stats_on())
        return;
    if (sec != s_q_sec) {
        if (s_q_sec >= 0)
            ST_STORE(&s_q_min, (uint32_t)s_q_cur);
        s_q_sec = sec;
        s_q_cur = queued;
        ST_STORE(&s_q_high, (uint32_t)high);
    } else if (queued < s_q_cur) {
        s_q_cur = queued;
    }
}

/* ---- the output, recorded (frame thread) ---- */

/* The last REC_FRAMES of output. s_rec_pos counts frames written and is
 * published after the copy; s_rec_t_us is the host time of that write. */
#define REC_FRAMES (RATE * 10)
/* a mark's copy keeps this far from the frames being written: a period */
#define REC_GUARD  (RATE / 10)
static int16_t s_rec[REC_FRAMES][2];
static st_atomic s_rec_pos;
static volatile int64_t s_rec_t_us;
static st_atomic s_thread_started;

static void st_start_thread(void);

void apu_stats_period(const int16_t *s, int frames)
{
    uint32_t pos;
    int at, n;

    if (!apu_stats_on() || frames <= 0)
        return;
    if (!ST_LOAD(&s_thread_started))
        st_start_thread();
    pos = ST_LOAD(&s_rec_pos);
    if (frames > REC_FRAMES) {
        s += (frames - REC_FRAMES) * 2;
        pos += frames - REC_FRAMES;
        frames = REC_FRAMES;
    }
    at = (int)(pos % REC_FRAMES);
    n = REC_FRAMES - at < frames ? REC_FRAMES - at : frames;
    memcpy(s_rec[at], s, (size_t)n * 4);
    if (n < frames)
        memcpy(s_rec[0], s + n * 2, (size_t)(frames - n) * 4);
    s_rec_t_us = st_now_us();
    ST_STORE(&s_rec_pos, pos + frames);
}

/* ---- the waveform checks (analysis thread, under s_an_lock) ---- */

/* A click is a second difference (x[i+1] - 2x[i] + x[i-1]) at least
 * CLICK_MIN and CLICK_RATIO times the mean one of the chunk before, its own
 * and the one after, so it is judged a chunk late. Noise and a loud attack
 * raise the means around them; a step in a quiet signal does not.
 * A frame edge is the same at the first two samples of an APU frame, with
 * a lower floor: sound has no reason to follow the 32-sample frames, and
 * the APU's own faults (a replayed segment, a dropped frame) do.
 * A hole: HOLE_MIN..HOLE_MAX frames of exact zero on both channels, with
 * sound of at least HOLE_EDGE on both sides; a fade ends near zero and
 * longer silence is a pause, so neither counts. */
#define CLICK_MIN   8000
#define CLICK_RATIO 10
#define EDGE_MIN    1000
#define EDGE_RATIO  30
#define EDGE_FRAME  32
#define HOLE_MIN    16
#define HOLE_MAX    4800
#define HOLE_EDGE   512
#define ST_CHUNK    256

static struct {
    uint32_t pos;              /* frames analysed */
    int      have;             /* chunks seen, up to 2 */
    int      x1[2], x2[2];     /* the last two samples */
    int32_t  pd2[ST_CHUNK][2]; /* the last chunk's second differences */
    int      pn;
    uint32_t ppos;             /* where the last chunk started */
    int64_t  pmean, ppmean;
    int      zrun, edge;
} s_w;

static int st_abs(int v) { return v < 0 ? -v : v; }

/* host time of frame `pos`, from the latest write's time */
static int64_t st_pos_time(uint32_t pos, uint32_t head, int64_t head_t)
{
    return head_t - (int64_t)(int32_t)(head - pos) * 1000000 / RATE;
}

static void st_event_at(int kind, int32_t value, uint32_t pos, uint32_t head, int64_t head_t)
{
    apu_stats_event(kind, value, st_pos_time(pos, head, head_t));
}

static void st_chunk(uint32_t pos, int n, uint32_t head, int64_t head_t)
{
    int32_t d2[ST_CHUNK][2];
    int64_t sum = 0, cur, ref;
    int clip = 0, i, c;

    for (i = 0; i < n; i++) {
        const int16_t *s = s_rec[(pos + i) % REC_FRAMES];
        int amp = 0;
        for (c = 0; c < 2; c++) {
            int x = s[c];
            d2[i][c] = s_w.have ? x - 2 * s_w.x1[c] + s_w.x2[c] : 0;
            sum += st_abs(d2[i][c]);
            s_w.x2[c] = s_w.x1[c];
            s_w.x1[c] = x;
            /* the DSP mixdown scales a clamped +-1 by 32767: its floor
             * is -32767, the mixer's -32768 */
            if (x >= 32767 || x <= -32767)
                clip++;
            if (st_abs(x) > amp)
                amp = st_abs(x);
        }
        if (s[0] == 0 && s[1] == 0) {
            s_w.zrun++;
        } else {
            if (s_w.zrun >= HOLE_MIN && s_w.zrun <= HOLE_MAX &&
                    s_w.edge >= HOLE_EDGE && amp >= HOLE_EDGE)
                st_event_at(APU_ST_HOLE, s_w.zrun, pos + i - s_w.zrun, head, head_t);
            s_w.zrun = 0;
            s_w.edge = amp;
        }
    }
    if (s_w.zrun > HOLE_MAX)
        s_w.edge = 0;                      /* a pause, not a hole */
    if (clip)
        st_event_at(APU_ST_CLIP, clip, pos, head, head_t);

    cur = sum / (n * 2);
    if (s_w.have >= 2 && s_w.pn) {
        int worst = 0, edge = 0, worst_i = 0, edge_i = 0;
        ref = s_w.pmean;
        if (s_w.ppmean > ref) ref = s_w.ppmean;
        if (cur > ref) ref = cur;
        for (i = 0; i < s_w.pn; i++)
            for (c = 0; c < 2; c++) {
                int a = st_abs(s_w.pd2[i][c]);
                if (a >= CLICK_MIN && a > CLICK_RATIO * ref && a > worst) {
                    worst = a;
                    worst_i = i;
                }
                if ((s_w.ppos + i) % EDGE_FRAME < 2 && a >= EDGE_MIN &&
                        a > EDGE_RATIO * ref && a > edge) {
                    edge = a;
                    edge_i = i;
                }
            }
        if (worst)
            st_event_at(APU_ST_CLICK, worst, s_w.ppos + worst_i, head, head_t);
        if (edge)
            st_event_at(APU_ST_EDGE, edge, s_w.ppos + edge_i, head, head_t);
    }
    memcpy(s_w.pd2, d2, (size_t)n * sizeof(d2[0]));
    s_w.pn = n;
    s_w.ppos = pos;
    s_w.ppmean = s_w.pmean;
    s_w.pmean = cur;
    if (s_w.have < 2)
        s_w.have++;
}

/* Everything recorded since the last pass. Behind by more than half the
 * record, it skips ahead: the checks may miss a stretch, the sound never
 * waits for them. Frame-edge positions count from the first period, which
 * starts on a frame. */
static void st_analyse(void)
{
    uint32_t head = ST_LOAD(&s_rec_pos);
    int64_t head_t = s_rec_t_us;

    if (head - s_w.pos > REC_FRAMES / 2) {
        s_w.pos = head - (head - s_w.pos) % EDGE_FRAME;
        s_w.have = 0;
        s_w.zrun = 0;
        s_w.edge = 0;
    }
    while (head - s_w.pos >= ST_CHUNK) {
        st_chunk(s_w.pos, ST_CHUNK, head, head_t);
        s_w.pos += ST_CHUNK;
    }
}

/* ---- the event file (analysis thread) ---- */

static FILE *s_ev_file;
static uint32_t s_ev_cursor;

static void st_events_out(int flush)
{
    XboxAudioEvent ev[64];
    char text[128];
    int n, i;

    while ((n = xbox_AudioEvents(ev, 64, &s_ev_cursor)) > 0)
        for (i = 0; i < n; i++) {
            xbox_AudioEventText(&ev[i], text, sizeof(text));
            fprintf(s_ev_file, "%10.3f %-10s %s\n", st_run_s(ev[i].t_us),
                    xbox_AudioStatName(ev[i].kind), text);
        }
    if (flush)
        fflush(s_ev_file);
}

/* ---- the analysis thread ---- */

#if defined(_WIN32)
static DWORD WINAPI st_thread(LPVOID arg)
#else
static void *st_thread(void *arg)
#endif
{
    int64_t flushed = 0;
    /* RECOMP_AUDIO_MARK_AT=<s>[,<s>...]: marks at those run seconds, as if
     * the user had pressed Pause: a scripted run saves the sound where a
     * signature was seen. */
    const char *at = getenv("RECOMP_AUDIO_MARK_AT");
    (void)arg;
    for (;;) {
        int64_t now;
        st_sleep_ms(10);
        AN_LOCK();
        st_analyse();
        now = st_now_us();
        if (s_ev_file) {
            st_events_out(now - flushed >= 1000000);
            if (now - flushed >= 1000000)
                flushed = now;
        }
        AN_UNLOCK();
        if (at && *at && st_run_s(now) >= atof(at)) {
            xbox_AudioMark();
            at = strchr(at, ',');
            at = at ? at + 1 : NULL;
        }
    }
    return 0;
}

/* RECOMP_AUDIO_EVENTS=<file>: every event, as it is counted, in run
 * seconds; written and flushed (once a second) by the analysis thread. */
static void st_start_thread(void)
{
    const char *path;

    if (!ST_CAS(&s_thread_started, 0, 1))
        return;
    path = getenv("RECOMP_AUDIO_EVENTS");
    if (path && *path) {
        s_ev_file = fopen(path, "w");
        if (s_ev_file)
            fprintf(s_ev_file, "# audio events: run seconds, kind, value\n");
    }
#if defined(_WIN32)
    {
        HANDLE t = CreateThread(NULL, 0, st_thread, NULL, 0, NULL);
        if (t) {
            SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
            CloseHandle(t);
        }
    }
#else
    {
        pthread_t t;
        if (pthread_create(&t, NULL, st_thread, NULL) == 0)
            pthread_detach(t);
    }
#endif
}

/* ---- the pad input (the title's input thread) ---- */

#define IN_RING 1024
static struct { int64_t t_us; uint32_t bits; } s_in[IN_RING];
static st_atomic s_in_head;
static uint32_t s_in_last;

void apu_stats_input(uint8_t digital, uint8_t analog, uint8_t stick)
{
    uint32_t bits = (uint32_t)digital | (uint32_t)analog << 8 | (uint32_t)stick << 16;
    uint32_t i;

    if (!apu_stats_on() || bits == s_in_last)
        return;
    s_in_last = bits;
    i = ST_LOAD(&s_in_head);
    s_in[i % IN_RING].t_us = st_now_us();
    s_in[i % IN_RING].bits = bits;
    ST_STORE(&s_in_head, i + 1);
}

/* report bits as RECOMP_PAD_SCRIPT names them (usb_gamepad.c) */
static const char *const s_btn[24] = {
    "up", "down", "left", "right", "start", "back", "lthumb", "rthumb",
    "a", "b", "x", "y", "black", "white", "lt", "rt",
    "lleft", "lright", "lup", "ldown", "rleft", "rright", "rup", "rdown",
};

/* The presses from `from_us` to `to_us` as a RECOMP_PAD_SCRIPT list, in ms
 * from from_us; a press held past to_us ends there. */
static void st_input_script(FILE *f, int64_t from_us, int64_t to_us)
{
    uint32_t head = ST_LOAD(&s_in_head), i = head > IN_RING ? head - IN_RING : 0;
    int64_t down[24];
    uint32_t state = 0;
    int b, n = 0;

    for (b = 0; b < 24; b++)
        down[b] = -1;
    for (; i <= head; i++) {
        int64_t t = i < head ? s_in[i % IN_RING].t_us : to_us;
        uint32_t bits = i < head ? s_in[i % IN_RING].bits : 0;
        if (t > to_us) { t = to_us; bits = 0; }
        for (b = 0; b < 24; b++) {
            uint32_t m = 1u << b;
            if ((bits & m) && !(state & m)) {
                down[b] = t;
            } else if (!(bits & m) && (state & m) && down[b] >= 0) {
                int64_t s = down[b] < from_us ? from_us : down[b];
                if (t > from_us)
                    fprintf(f, "%s%lld:%s:%lld", n++ ? "," : "",
                            (long long)((s - from_us) / 1000), s_btn[b],
                            (long long)((t - s) / 1000));
                down[b] = -1;
            }
        }
        state = bits;
        if (t >= to_us)
            break;
    }
    fprintf(f, "\n");
}

/* ---- the voice snapshot ---- */

static ApuStatsVoiceFn s_voice_fn;

void apu_stats_voice_fn(ApuStatsVoiceFn fn) { s_voice_fn = fn; }

/* ---- the log line ---- */

static int s_log_s = -1;

int apu_stats_log_on(void)
{
    if (s_log_s < 0) {
        const char *e = getenv("RECOMP_AUDIO_STATS_LOG");
        s_log_s = e && *e ? atoi(e) : 0;
        if (s_log_s < 0 || !apu_stats_on())
            s_log_s = 0;
    }
    return s_log_s;
}

/* Every RECOMP_AUDIO_STATS_LOG seconds: the totals that are not zero and
 * the queue's low point. The caller sends it through the buffered trace. */
int apu_stats_log_line(char *buf, int size, int64_t now_us)
{
    static int64_t next_us;
    int n, k;

    if (!apu_stats_log_on() || now_us < next_us)
        return 0;
    if (!next_us) {
        next_us = now_us + (int64_t)s_log_s * 1000000;
        return 0;
    }
    next_us = now_us + (int64_t)s_log_s * 1000000;
    n = snprintf(buf, size, "[AUDIO-STATS] t=%.1f", st_run_s(now_us));
    for (k = 0; k < APU_ST_KINDS && n < size; k++) {
        uint32_t t = ST_LOAD(&s_total[k]);
        if (t)
            n += snprintf(buf + n, size - n, " %s=%u", s_kind[k].name, t);
    }
    if (n < size)
        n += snprintf(buf + n, size - n, " qmin=%d qhigh=%d\n",
                      xbox_AudioQueueMin(), xbox_AudioQueueHigh());
    return n < size ? n : size - 1;
}

/* ---- read side ---- */

int64_t xbox_AudioNowUs(void) { return st_now_us(); }
int xbox_AudioStatKinds(void) { return APU_ST_KINDS; }
int xbox_AudioCategories(void) { return APU_CAT_COUNT; }

const char *xbox_AudioStatName(int kind)
{
    return kind >= 0 && kind < APU_ST_KINDS ? s_kind[kind].name : "";
}

const char *xbox_AudioStatHint(int kind)
{
    return kind >= 0 && kind < APU_ST_KINDS ? s_kind[kind].hint : "";
}

int xbox_AudioStatCategory(int kind)
{
    return kind >= 0 && kind < APU_ST_KINDS ? s_kind[kind].cat : -1;
}

const char *xbox_AudioCategoryName(int cat)
{
    return cat >= 0 && cat < APU_CAT_COUNT ? s_cat[cat].name : "";
}

const char *xbox_AudioCategoryHint(int cat)
{
    return cat >= 0 && cat < APU_CAT_COUNT ? s_cat[cat].hint : "";
}

uint32_t xbox_AudioStatTotal(int kind)
{
    return kind >= 0 && kind < APU_ST_KINDS ? ST_LOAD(&s_total[kind]) : 0;
}

int xbox_AudioQueueMin(void) { return (int)ST_LOAD(&s_q_min); }
int xbox_AudioQueueHigh(void) { return (int)ST_LOAD(&s_q_high); }

int xbox_AudioEvents(XboxAudioEvent *out, int max, uint32_t *cursor)
{
    uint32_t head = ST_LOAD(&s_head), i = *cursor;
    int n = 0;

    if (head - i > ST_RING)
        i = head - ST_RING;
    for (; i != head && n < max; i++) {
        uint32_t at = i & (ST_RING - 1);
        uint32_t seq = ST_LOAD(&s_ring[at].seq);
        XboxAudioEvent e;
        if (seq != i + 1) {
            if (ST_LOAD(&s_head) - i < ST_RING)
                break;                     /* not published yet: next time */
            continue;                      /* overwritten */
        }
        e = s_ring[at].e;
        if (ST_LOAD(&s_ring[at].seq) != seq)
            continue;
        out[n++] = e;
    }
    *cursor = i;
    return n;
}

int xbox_AudioEventText(const XboxAudioEvent *e, char *buf, int size)
{
    unsigned v = (unsigned)e->value;
    int n;

    switch (e->kind) {
    case APU_ST_GAP: case APU_ST_TRAP: case APU_ST_DPC_STALL:
        n = snprintf(buf, size, "%.1f ms", e->value / 1000.0);
        break;
    case APU_ST_SLOW_READ:
        n = snprintf(buf, size, "%u ms, %u KB", v & 0xFFFF, (v >> 16) & 0x7FFF);
        break;
    case APU_ST_STARVED:
        n = snprintf(buf, size, "voice %u, dry %.1f ms", v & 0xFF,
                     (v >> 8) * 32.0 * 1000 / RATE);
        break;
    case APU_ST_REPLAY:
        n = snprintf(buf, size, "voice %u, list %c", v & 0xFF, 'A' + ((v >> 8) & 1));
        break;
    case APU_ST_HOLE:
        n = snprintf(buf, size, "%.1f ms of zero", e->value * 1000.0 / RATE);
        break;
    case APU_ST_CLICK: case APU_ST_EDGE:
        n = snprintf(buf, size, "jump %d", e->value);
        break;
    case APU_ST_CLIP:
        n = snprintf(buf, size, "%d samples", e->value);
        break;
    default:
        n = size > 0 ? (buf[0] = 0, 0) : 0;
        break;
    }
    return n < 0 ? 0 : n < size ? n : size - 1;
}

/* ---- marks ---- */

/* A mark saves, to RECOMP_AUDIO_MARK_DIR (default runs/audio-marks), from a
 * thread of its own: mark-<time>.wav, the last 10 s (less REC_GUARD) of output ending at the
 * mark, and mark-<time>.txt, the events of the minute before, the totals,
 * the voices and the pad input as a RECOMP_PAD_SCRIPT list. The caller (the
 * renderer's key poll) only takes the position. One save at a time; a mark
 * during a save is counted, not saved. */
static st_atomic s_mark_busy;
static struct {
    uint32_t pos;
    int64_t  t_us;
} s_mark;

static void st_mkdirs(char *path)
{
    char *p;
    for (p = path; ; p++) {
        if (*p && *p != '/' && *p != '\\')
            continue;
        char c = *p;
        *p = 0;
#if defined(_WIN32)
        CreateDirectoryA(path, NULL);
#else
        mkdir(path, 0755);
#endif
        *p = c;
        if (!c)
            break;
    }
}

static void st_put32(unsigned char *b, uint32_t v)
{
    b[0] = (unsigned char)v; b[1] = (unsigned char)(v >> 8);
    b[2] = (unsigned char)(v >> 16); b[3] = (unsigned char)(v >> 24);
}

static void st_save_mark(void)
{
    static XboxAudioEvent ev[ST_RING];
    static char voices[32768];
    const char *dir = getenv("RECOMP_AUDIO_MARK_DIR");
    char path[600], name[64], base[520], text[128];
    uint32_t have = s_mark.pos < REC_FRAMES ? s_mark.pos : REC_FRAMES;
    uint32_t cur = 0, k;
    int16_t (*pcm)[2] = malloc((size_t)have * 4 + 4);
    unsigned char h[44];
    FILE *f;
    int n, i;
    time_t now = time(NULL);
    struct tm tmv;

    uint32_t skip = 0;

    /* The sound first: the frame thread goes on writing over the oldest of
     * it. Then drop what it reached during the copy, with REC_GUARD for a
     * period it was still writing. */
    if (pcm) {
        int64_t lost;
        for (k = 0; k < have; k++) {
            uint32_t src = (s_mark.pos - have + k) % REC_FRAMES;
            pcm[k][0] = s_rec[src][0];
            pcm[k][1] = s_rec[src][1];
        }
        lost = (int64_t)(uint32_t)(ST_LOAD(&s_rec_pos) - s_mark.pos) + REC_GUARD
             - (int64_t)(REC_FRAMES - have);
        if (lost > 0)
            skip = lost < (int64_t)have ? (uint32_t)lost : have;
    }

    /* then the waveform checks up to the mark */
    AN_LOCK();
    st_analyse();
    AN_UNLOCK();
    n = xbox_AudioEvents(ev, ST_RING, &cur);

#if defined(_WIN32)
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    strftime(name, sizeof(name), "mark-%Y%m%d-%H%M%S", &tmv);
    snprintf(base, sizeof(base), "%s", dir && *dir ? dir : "runs/audio-marks");
    st_mkdirs(base);

    have -= skip;
    snprintf(path, sizeof(path), "%s/%s.wav", base, name);
    if (pcm && (f = fopen(path, "wb"))) {
        memcpy(h, "RIFF", 4); st_put32(h + 4, 36 + have * 4);
        memcpy(h + 8, "WAVEfmt ", 8); st_put32(h + 16, 16);
        h[20] = 1; h[21] = 0; h[22] = 2; h[23] = 0;           /* PCM, stereo */
        st_put32(h + 24, RATE); st_put32(h + 28, RATE * 4);
        h[32] = 4; h[33] = 0; h[34] = 16; h[35] = 0;
        memcpy(h + 36, "data", 4); st_put32(h + 40, have * 4);
        fwrite(h, 1, 44, f);
        fwrite(pcm + skip, 4, have, f);        /* little-endian hosts */
        fclose(f);
    }
    free(pcm);

    snprintf(path, sizeof(path), "%s/%s.txt", base, name);
    f = fopen(path, "w");
    if (f) {
        fprintf(f, "# audio mark at run %.3f s; the WAV (%.2f s) ends at the mark\n",
                st_run_s(s_mark.t_us), have / (double)RATE);
        fprintf(f, "[events] seconds before (-) the mark, kind, value\n");
        for (i = 0; i < n; i++) {
            double rel = (ev[i].t_us - s_mark.t_us) / 1e6;
            if (rel < -60 || rel > 0.5 || (ev[i].kind == APU_ST_MARK && rel > -0.01))
                continue;
            xbox_AudioEventText(&ev[i], text, sizeof(text));
            fprintf(f, "%9.3f %-10s %s\n", rel, xbox_AudioStatName(ev[i].kind), text);
        }
        fprintf(f, "[totals]");
        for (i = 0; i < APU_ST_KINDS; i++)
            fprintf(f, " %s=%u", xbox_AudioStatName(i), xbox_AudioStatTotal(i));
        fprintf(f, " qmin=%d qhigh=%d\n", xbox_AudioQueueMin(), xbox_AudioQueueHigh());
        fprintf(f, "[voices] mixed in the last second, at the mark\n");
        if (s_voice_fn && s_voice_fn(voices, sizeof(voices)) > 0)
            fputs(voices, f);
        fprintf(f, "[input] pad 0 in the minute before the mark, as RECOMP_PAD_SCRIPT: ms from"
                   " run %.3f s (60 s before the mark)\n", st_run_s(s_mark.t_us) - 60);
        st_input_script(f, s_mark.t_us - 60000000, s_mark.t_us);
        fclose(f);
    }
    fprintf(stderr, "[AUDIO] mark saved: %s/%s.wav and .txt\n", base, name);
}

#if defined(_WIN32)
static DWORD WINAPI st_mark_thread(LPVOID arg)
#else
static void *st_mark_thread(void *arg)
#endif
{
    (void)arg;
    st_save_mark();
    ST_STORE(&s_mark_busy, 0);
    return 0;
}

void xbox_AudioMark(void)
{
    if (!apu_stats_on())
        return;
    apu_stats_event(APU_ST_MARK, 0, 0);
    if (!ST_CAS(&s_mark_busy, 0, 1))
        return;
    s_mark.pos = ST_LOAD(&s_rec_pos);
    s_mark.t_us = st_now_us();
#if defined(_WIN32)
    {
        HANDLE t = CreateThread(NULL, 0, st_mark_thread, NULL, 0, NULL);
        if (t) {
            SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
            CloseHandle(t);
        } else {
            ST_STORE(&s_mark_busy, 0);
        }
    }
#else
    {
        pthread_t t;
        if (pthread_create(&t, NULL, st_mark_thread, NULL) == 0)
            pthread_detach(t);
        else
            ST_STORE(&s_mark_busy, 0);
    }
#endif
}

/* For tests: run the waveform checks on everything recorded so far. */
void apu_stats_analyse_now(void)
{
    AN_LOCK();
    st_analyse();
    AN_UNLOCK();
}

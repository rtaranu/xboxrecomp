/* Audio smoke test: one counter per thing that can make the sound pop or
 * break up, grouped by where the cause would lie, plus a ring of the rare
 * events with their host time, marks that save what was heard, and a
 * snapshot of the voices and the pad input at each mark.
 *
 * It must not cause what it looks for. Writers on the APU frame thread
 * only add to a counter, note each voice's peak (a compare per sample it
 * already holds) or copy the period they just made; the waveform
 * checks, the event file and the mark files run on threads of their own
 * at below-normal priority, which can fall behind but never hold the
 * sound. RECOMP_AUDIO_STATS=0 turns it all off, for A/B runs. */
#ifndef APU_STATS_H
#define APU_STATS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Where a cause would lie. The panel shows one verdict row per category;
 * names and next steps come from xbox_AudioCategoryName/Hint. */
enum {
    APU_CAT_HOST,       /* the host audio device */
    APU_CAT_TIMING,     /* the APU frame thread */
    APU_CAT_TITLE,      /* the title's own threads held up */
    APU_CAT_STREAM,     /* a stream voice's data */
    APU_CAT_SIGNAL,     /* what reached the device: the symptom itself */
    APU_CAT_MARK,       /* the user's marks */
    APU_CAT_COUNT
};

/* Kinds. Add new ones at the end: the panel reads names, hints and
 * categories from the toolkit. */
enum {
    APU_ST_UNDERRUN,    /* the device queue ran dry */
    APU_ST_REFUSED,     /* queue full: a device buffer was thrown away */
    APU_ST_STALL,       /* device stopped consuming; periods dropped */
    APU_ST_GAP,         /* no APU frame for over 20 ms; value: us */
    APU_ST_TRAP,        /* front end trapped for over 20 ms; value: us */
    APU_ST_SEQ,         /* sequencer stop outlasted the hold: silent frames */
    APU_ST_SLOW_READ,   /* a file read took 5 ms or more; APU_ST_SREAD_VALUE */
    APU_ST_DPC_STALL,   /* KeStallExecutionProcessor of 1 ms or more; us */
    APU_ST_STARVED,     /* a stream voice ran dry and was refilled later;
                           APU_ST_VOICE_VALUE(voice, frames dry) */
    APU_ST_REPLAY,      /* a stream voice went on to a list it had already
                           played; APU_ST_VOICE_VALUE(voice, list) */
    APU_ST_HOLE,        /* digital zero cutting into sound; value: samples */
    APU_ST_CLICK,       /* an isolated jump in the output; value: jump */
    APU_ST_EDGE,        /* a jump where one 32-sample APU frame meets the
                           next; value: jump */
    APU_ST_CLIP,        /* output samples at full scale; value: samples */
    APU_ST_MARK,        /* the user marked a moment (xbox_AudioMark) */
    APU_ST_KINDS
};

/* a slow read: ms (capped at 65535) and KB (capped at 32767) */
#define APU_ST_SREAD_VALUE(ms, kb) \
    ((int32_t)(((unsigned)(ms) & 0xFFFF) | (((unsigned)(kb) & 0x7FFF) << 16)))
/* a voice and a number (frames, a list) */
#define APU_ST_VOICE_VALUE(v, n) \
    ((int32_t)(((unsigned)(v) & 0xFF) | (((unsigned)(n) & 0xFFFFFF) << 8)))

/* An event as the panel reads it. Layout is fixed (16 bytes). */
typedef struct XboxAudioEvent {
    int64_t t_us;       /* host clock, xbox_AudioNowUs */
    int32_t kind;
    int32_t value;
} XboxAudioEvent;

/* ---- toolkit side ---- */
int  apu_stats_on(void);
/* t_us 0: now */
void apu_stats_event(int kind, int32_t value, int64_t t_us);
/* the device queue in samples (and the pacing's high mark), read where a
 * period starts; frame thread only */
void apu_stats_queue(int queued, int high, int64_t now_us);
/* the output period exactly as handed to the device (stereo, n frames):
 * copied, nothing more; the checks run on the analysis thread.
 * Frame thread only. */
void apu_stats_period(const int16_t *samples, int frames);
/* the pad's state when it changes (usb_gamepad.c): digital byte, the
 * analog buttons pressed (bit n: report byte 4 + n) and the sticks past
 * half throw (1 L-left 2 L-right 4 L-up 8 L-down, then the right's) */
void apu_stats_input(uint8_t digital, uint8_t analog, uint8_t stick);
/* The voice snapshot a mark saves: the APU writes text about its voices
 * into buf (at most size bytes) and returns the length. Called from the
 * mark thread, without the APU's locks. */
typedef int (*ApuStatsVoiceFn)(char *buf, int size);
void apu_stats_voice_fn(ApuStatsVoiceFn fn);
/* RECOMP_AUDIO_STATS_LOG=<s>: a line every s seconds into buf when one is
 * due (returns its length, else 0); frame thread only. */
int  apu_stats_log_on(void);
int  apu_stats_log_line(char *buf, int size, int64_t now_us);
/* run the waveform checks on everything recorded so far (tests) */
void apu_stats_analyse_now(void);

/* ---- read side (the renderer's panel) ---- */
int64_t     xbox_AudioNowUs(void);
int         xbox_AudioStatKinds(void);
const char *xbox_AudioStatName(int kind);
const char *xbox_AudioStatHint(int kind);
int         xbox_AudioStatCategory(int kind);
uint32_t    xbox_AudioStatTotal(int kind);
int         xbox_AudioCategories(void);
const char *xbox_AudioCategoryName(int cat);
/* what the category covers and what to run next when it fired */
const char *xbox_AudioCategoryHint(int cat);
/* the lowest device queue (samples) in the last whole second; -1 none yet */
int         xbox_AudioQueueMin(void);
int         xbox_AudioQueueHigh(void);
/* events after *cursor (0 the first time), oldest first, at most max;
 * advances *cursor. Events the ring overwrote are skipped. */
int         xbox_AudioEvents(XboxAudioEvent *out, int max, uint32_t *cursor);
/* a MARK event now; saves the last 10 s of sound, the events, the voices
 * and the pad input (RECOMP_AUDIO_MARK_DIR, default runs/audio-marks) */
void        xbox_AudioMark(void);
/* an event's value in words; returns the length */
int         xbox_AudioEventText(const XboxAudioEvent *e, char *buf, int size);

#ifdef __cplusplus
}
#endif

#endif /* APU_STATS_H */

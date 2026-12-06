/*
 * Saving what the GPU was asked to do, to draw it again offline.
 *
 * The executor calls these hooks as it goes, whoever draws (its own
 * rasteriser or a back end). The one user is nv2a_capture.c
 * (RECOMP_FRAME_CAPTURE), which writes a frame's
 * commands and the guest memory they read to a file; tools/nv2a_replay reads
 * it. The file holds the title's own data and is never to be distributed.
 *
 * Everything runs on the executor's thread.
 */
#ifndef NV2A_CAPTURE_H
#define NV2A_CAPTURE_H

#include <stddef.h>
#include <stdint.h>
#include "nv2a_backend_batch.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* A command, before it is executed. */
    void (*word)(uint32_t subch, uint32_t method, uint32_t param);
    /* A DMA offset and the guest address it was taken to mean. */
    void (*resolved)(uint32_t offset, uint32_t va);
    /* A batch at its END, before anything draws it. With inline data the
     * attributes are the title's registers, not the batch's layout. */
    void (*batch)(const Nv2aRawBatch *b);
    /* A clear, before it is carried out. */
    void (*clear)(const Nv2aTarget *t);
    /* A FLIP_STALL, after it was executed. */
    void (*flip)(void);
    /* Guest memory a command other than a draw is about to read (a 2D copy's
     * source). */
    void (*read)(uint32_t va, uint32_t bytes);
    /* Whether this frame is being saved. When not, words that set no state
     * (indices, inline vertices, vertex program constants) need not be
     * passed. */
    int (*saving)(void);
} Nv2aCaptureHooks;

/* NULL: no hooks. Before the title submits work. */
void nv2a_pb_exec_set_capture(const Nv2aCaptureHooks *hooks);

/* Installs the hooks, which follow the title's state from the start; capture
 * is on if RECOMP_FRAME_CAPTURE is set, and then with <path>.boot there,
 * captures from the first command on (the frames after a self-relaunch). */
void nv2a_capture_init(void);

/* For the renderer's key and menu; any thread. Whether capture is on, and
 * switching it (a capture under way runs to its end); the files' path, before
 * "-<n>.nvcap"; a capture from the next flip, as <path>.go asks; what the
 * next one saves (`frames` frames, one in every `every`); and the last file,
 * with whether it is still being written. */
int  nv2a_capture_on(void);
void nv2a_capture_switch(int on);
const char *nv2a_capture_path(void);
void nv2a_capture_request(void);
void nv2a_capture_span(int frames, int every);
int  nv2a_capture_frames(void);
int  nv2a_capture_every(void);
int  nv2a_capture_last(char *name, size_t bytes);

/* The file: these 8 bytes, then records, each a type word and its payload
 * (32-bit little-endian words). */
#define NV2A_CAPTURE_MAGIC "NVCAP01"
enum {
    NV2A_CAPTURE_WORD = 1,      /* subchannel, method, parameter */
    NV2A_CAPTURE_MEM,           /* guest address, bytes, then the bytes */
    NV2A_CAPTURE_RESOLVE,       /* DMA offset, guest address */
    NV2A_CAPTURE_STATE_END,     /* what came before set up the state the
                                 * frame starts from */
    NV2A_CAPTURE_REGS,          /* NV2A register offset, bytes, then the bytes:
                                 * the object table (RAMHT's register, RAMIN),
                                 * which subchannels and DMA objects are
                                 * looked up in */
    NV2A_CAPTURE_STATE_BEGIN,   /* frames were left out: up to the next
                                 * STATE_END, the state the next one starts from */
    NV2A_CAPTURE_PAGE           /* DMA offset of a 4 KB page, guest address of
                                 * its first byte: every offset in the page
                                 * not given a RESOLVE of its own */
};

#ifdef __cplusplus
}
#endif
#endif /* NV2A_CAPTURE_H */

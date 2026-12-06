/*
 * While capture is on (RECOMP_FRAME_CAPTURE=<path> at the start, or
 * nv2a_capture_switch(), the renderer's menu): while <path>.go exists at a
 * flip, or after nv2a_capture_request() (the renderer's key), the frame that
 * follows is written to <path>-<n>.nvcap and <path>.go is removed. Switched on
 * from the menu, <path> is "capture" beside the executable. The hooks are in
 * from the start either way: a capture opens with the state the title has set
 * since boot, so that is followed all along.
 *
 * RECOMP_FRAME_CAPTURE_FRAMES=<n> saves n frames in one file, and
 * RECOMP_FRAME_CAPTURE_EVERY=<k> takes one in every k: n frames over
 * (n - 1) * k + 1 of the title's, so 10 one in every 30 is 9 seconds of a
 * 30 fps title. The commands between are not saved, so each frame taken
 * after a gap starts with the state again (a STATE_BEGIN record).
 *
 * A frame starts from state earlier frames left, so the file opens with it:
 * the last value of every method the title has sent, the vertex program and
 * the constants. Guest memory is saved when a batch is about to read it,
 * because a title fills vertex buffers while the frame runs; a range is
 * written again only when its bytes changed.
 *
 * Memory the captured frames themselves draw into is left to the replay.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_capture.h"
#include "xbox_memory_layout.h"
#include "../d3d/d3d8_swizzle.h"

#if defined(_WIN32)
#include <windows.h>
#endif

#define REGS (0x2000 / 4)

static char     s_path[1024];
static volatile int s_on;               /* F8 and <path>.go capture */
static volatile int s_cover = 1, s_every = 1;   /* for the next capture: saved, step */
static int      s_frames, s_step;       /* of the one under way: all it runs over, step */
static int      s_at;                   /* frames of it gone by */
static int      s_left;                 /* this frame is saved */
static volatile long s_asked;
static FILE    *s_file;
static unsigned s_count;
static char     s_name[2][1024];        /* the last file, for the menu */
static volatile int s_named = -1, s_busy;

static uint32_t s_val[REGS];
static uint8_t  s_set[REGS];
static float    s_attr_now[16][4];
static int      s_attr_known;

/* What each DMA offset seen since boot resolved to, by 4 KB page: offsets
 * resolve a page at a time, so a page's first answer holds for all of it, and
 * an offset that disagrees is kept on its own. Found by indexing, never
 * searched; leaves of 4 MB are made when first needed. */
#define PAGE_BITS 12u
#define LEAF_BITS 10u
typedef struct {
    uint32_t va[1u << PAGE_BITS];       /* offsets the page's address is wrong for */
    uint8_t  set[1u << PAGE_BITS];
} Exceptions;
typedef struct {
    uint32_t va;                        /* of the page's first byte */
    uint32_t known;
    Exceptions *own;
} Page;
static Page *s_leaf[1u << (32u - PAGE_BITS - LEAF_BITS)];

/* Ranges written to the file, with the hash of what was written. */
#define RANGES 65536u
static struct { uint32_t va, bytes; uint64_t hash; } s_range[RANGES];
static uint32_t s_ranges;

/* What the capture has drawn into or cleared so far. */
static struct { uint32_t va, end; } s_target[256];
static uint32_t s_targets;

/* Depth buffers whose memory the capture has saved. */
static struct { uint32_t va; uint64_t bytes; } s_zeta[64];
static uint32_t s_zetas;

static uint8_t *s_buf;
static uint32_t s_buf_bytes;

static void put(uint32_t v) { fwrite(&v, 4, 1, s_file); }

static void put_word(uint32_t method, uint32_t param)
{
    put(NV2A_CAPTURE_WORD);
    put(0);
    put(method);
    put(param);
}

static void put_float(uint32_t method, float f)
{
    uint32_t v;
    memcpy(&v, &f, 4);
    put_word(method, v);
}

/* Copy guest memory; pages the runtime has not mapped read as zero. */
static void guest_read(uint32_t va, uint8_t *out, uint32_t bytes)
{
    const uint8_t *src = (const uint8_t *)xbox_GetMemoryOffset() + va;
#if defined(_WIN32)
    SIZE_T got;
    if (ReadProcessMemory(GetCurrentProcess(), src, out, bytes, &got)
        && got == bytes)
        return;
    while (bytes) {
        uint32_t n = 4096u - ((uint32_t)(uintptr_t)src & 4095u);
        if (n > bytes)
            n = bytes;
        if (!ReadProcessMemory(GetCurrentProcess(), src, out, n, &got) || got != n)
            memset(out, 0, n);
        src += n;
        out += n;
        bytes -= n;
    }
#else
    memcpy(out, src, bytes);
#endif
}

static uint64_t hash_bytes(const uint8_t *p, uint32_t n)
{
    uint64_t h = 1469598103934665603ull, v;

    for (; n >= 8; p += 8, n -= 8) {
        memcpy(&v, p, 8);
        h = (h ^ v) * 1099511628211ull;
        h ^= h >> 29;
    }
    while (n--)
        h = (h ^ *p++) * 1099511628211ull;
    return h;
}

static void save_range(uint32_t va, uint64_t bytes)
{
    uint64_t h;
    uint32_t slot;

    if (!va || !bytes || bytes > 0x4000000u || va + bytes > 0x100000000ull)
        return;
    if (bytes > s_buf_bytes) {
        uint8_t *n = (uint8_t *)realloc(s_buf, (size_t)bytes);
        if (!n)
            return;
        s_buf = n;
        s_buf_bytes = (uint32_t)bytes;
    }
    guest_read(va, s_buf, (uint32_t)bytes);
    h = hash_bytes(s_buf, (uint32_t)bytes);
    for (slot = (va * 2654435761u + (uint32_t)bytes) & (RANGES - 1); ;
         slot = (slot + 1) & (RANGES - 1)) {
        if (!s_range[slot].bytes) {
            if (s_ranges < RANGES / 2) {
                s_ranges++;
                s_range[slot].va = va;
                s_range[slot].bytes = (uint32_t)bytes;
                s_range[slot].hash = h;
            }
            break;
        }
        if (s_range[slot].va == va && s_range[slot].bytes == bytes) {
            if (s_range[slot].hash == h)
                return;
            s_range[slot].hash = h;
            break;
        }
    }
    put(NV2A_CAPTURE_MEM);
    put(va);
    put((uint32_t)bytes);
    fwrite(s_buf, 1, (size_t)bytes, s_file);
}

/* The object table: RAMHT's register and RAMIN, where the executor looks up
 * a subchannel's class and a DMA object's memory. Written again only when it
 * changed. */
extern volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset);
#define RAMHT_REG   0x002210u
#define RAMIN_AT    0x700000u
#define RAMIN_BYTES 0x100000u
static uint64_t s_objects_hash;

static void put_regs(uint32_t offset, const void *p, uint32_t bytes)
{
    put(NV2A_CAPTURE_REGS);
    put(offset);
    put(bytes);
    fwrite(p, 1, bytes, s_file);
}

static void save_objects(void)
{
    volatile uint32_t *reg = xbox_Nv2aRegPtr(RAMHT_REG);
    volatile uint32_t *ramin = xbox_Nv2aRegPtr(RAMIN_AT);
    uint32_t ht;
    uint64_t h;

    if (!reg || !ramin || !xbox_Nv2aRegPtr(RAMIN_AT + RAMIN_BYTES - 4))
        return;
    ht = *reg;
    h = hash_bytes((const uint8_t *)ramin, RAMIN_BYTES) ^ ht;
    if (h == s_objects_hash)
        return;
    s_objects_hash = h;
    put_regs(RAMHT_REG, &ht, 4);
    put_regs(RAMIN_AT, (const void *)ramin, RAMIN_BYTES);
}

/* The class of the object `handle`, looked up as the executor does; 0 if none. */
static uint32_t class_of(uint32_t handle)
{
    volatile uint32_t *reg = xbox_Nv2aRegPtr(RAMHT_REG), *e, *o;
    uint32_t base, size, i;

    if (!reg)
        return 0;
    base = RAMIN_AT + (((*reg >> 4) & 0x1Fu) << 12);
    size = 0x1000u << ((*reg >> 16) & 3u);
    for (i = 0; i < size; i += 8) {
        e = xbox_Nv2aRegPtr(base + i);
        if (!e || !xbox_Nv2aRegPtr(base + i + 4))
            return 0;
        if (e[0] == handle && (e[1] & 0x80000000u)) {
            o = xbox_Nv2aRegPtr(RAMIN_AT + ((e[1] & 0xFFFFu) << 4));
            return o ? *o & 0xFFFu : 0;
        }
    }
    return 0;
}

static void note_target(const Nv2aTarget *t)
{
    uint32_t i, va = t->color_va;
    uint32_t end = va + t->color_pitch * (t->clip_y + t->clip_h);

    if (!va || end <= va)
        return;
    for (i = 0; i < s_targets; i++)
        if (s_target[i].va == va) {
            if (end > s_target[i].end)
                s_target[i].end = end;
            return;
        }
    if (s_targets < sizeof s_target / sizeof s_target[0]) {
        s_target[s_targets].va = va;
        s_target[s_targets++].end = end;
    }
}

static int drawn_into(uint32_t va)
{
    uint32_t i;

    for (i = 0; i < s_targets; i++)
        if (va >= s_target[i].va && va < s_target[i].end)
            return 1;
    return 0;
}

/* An upper bound on what a texture occupies: reading too much only makes the
 * file larger. */
static uint64_t texture_bytes(const Nv2aBatchTexture *t, uint32_t format_word)
{
    uint32_t block = d3d8_format_dxt_block_bytes(t->t.color);
    uint32_t w = t->t.width, h = t->t.height, level;
    uint32_t depth = 1u << ((format_word >> 28) & 0xF);
    uint32_t bpp;
    uint64_t sum = 0;

    if (!block && !d3d8_format_is_swizzled(t->t.color))
        return (uint64_t)t->t.pitch * h;
    if (((format_word >> 4) & 0xF) != 3)           /* not a volume */
        depth = 1;
    switch (t->t.color) {
    case 0x00: case 0x01: case 0x0B: case 0x19: bpp = 1; break;
    case 0x02: case 0x03: case 0x04: case 0x05:
    case 0x1A: case 0x27: case 0x28: case 0x29: bpp = 2; break;
    default: bpp = 4; break;
    }
    for (level = 0; level == 0 || level < t->t.levels; level++) {
        sum += (uint64_t)depth * (block ? (uint64_t)((w + 3) / 4) * ((h + 3) / 4) * block
                                        : (uint64_t)w * h * bpp);
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
        depth = depth > 1 ? depth / 2 : 1;
    }
    return t->cube ? ((sum + 127) & ~127ull) * 6 : sum;
}

static uint32_t attr_bytes(const Nv2aBatchAttr *a)
{
    switch (a->type) {
    case 0: case 6: return 4;
    case 1: case 5: return 2 * a->size;
    case 4:         return a->size;
    default:        return 4 * a->size;
    }
}

/* A depth buffer's memory as it was when the capture first drew or cleared
 * into it. A host renderer keeps depths apart from that memory and may later
 * sample it as the title left it; saved only when first read, a replay would
 * take it for something written after the depths. */
static void save_zeta(const Nv2aTarget *t)
{
    uint32_t i, va = t->zeta_va, rows = t->clip_y + t->clip_h;
    uint64_t row = t->zeta_pitch, bytes;

    if (!va || drawn_into(va))
        return;
    if (!row) {                                 /* swizzled: by its size */
        if (((t->format >> 8) & 0xF) != 2
            || ((t->format >> 16) & 0xFF) > 12 || ((t->format >> 24) & 0xFF) > 12)
            return;
        row = (1ull << ((t->format >> 16) & 0xFF)) * (((t->format >> 4) & 0xF) == 1 ? 2 : 4);
        rows = 1u << ((t->format >> 24) & 0xFF);
    }
    bytes = row * rows;
    for (i = 0; i < s_zetas && s_zeta[i].va != va; i++)
        ;
    if (i < s_zetas && s_zeta[i].bytes >= bytes)
        return;                                 /* no more of it than before */
    if (i == s_zetas && s_zetas < sizeof s_zeta / sizeof s_zeta[0])
        s_zeta[s_zetas++].va = va;
    if (i < s_zetas)
        s_zeta[i].bytes = bytes;
    save_range(va, bytes);
}

static void on_batch(const Nv2aRawBatch *b)
{
    uint32_t i, lo = 0xFFFFFFFFu, hi = 0;

    for (i = 0; i < 16; i++)
        memcpy(s_attr_now[i], b->attrs[i].current, sizeof s_attr_now[i]);
    s_attr_known = 1;
    if (!s_left)
        return;
    save_zeta(b->target);
    if (!b->inline_data && b->index_count) {
        for (i = 0; i < b->index_count; i++) {
            if (b->indices[i] < lo) lo = b->indices[i];
            if (b->indices[i] > hi) hi = b->indices[i];
        }
        for (i = 0; i < 16; i++) {
            const Nv2aBatchAttr *a = &b->attrs[i];
            if (a->size && a->stride && a->offset)
                save_range(a->offset + lo * a->stride,
                           (uint64_t)(hi - lo) * a->stride + attr_bytes(a));
        }
    }
    for (i = 0; i < 4; i++) {
        const Nv2aBatchTexture *t = &b->textures[i];
        if (!t->valid)
            continue;
        if (!drawn_into(t->t.offset))
            save_range(t->t.offset, texture_bytes(t, b->regs[(0x1B04 + 0x40 * i) / 4]));
        if (t->t.color == 0x0B && t->palette)
            save_range(t->palette, 256 * 4);
    }
    note_target(b->target);
}

static void on_clear(const Nv2aTarget *t)
{
    if (s_left) {
        save_zeta(t);
        note_target(t);
    }
}

static void on_read(uint32_t va, uint32_t bytes)
{
    if (s_left && !drawn_into(va))
        save_range(va, bytes);
}

/* A command is written once it has been carried out: the memory its batch
 * reads is saved meanwhile and has to come first in the file. */
static uint32_t s_pending[3];
static int s_is_pending;

static void flush_word(void)
{
    if (s_is_pending) {
        put(NV2A_CAPTURE_WORD);
        fwrite(s_pending, 4, 3, s_file);
    }
    s_is_pending = 0;
}

/* The other subchannels' objects and state below 0x400 (the 2D classes'). */
#define SUB_REGS (0x400 / 4)
static uint32_t s_sub_val[8][SUB_REGS], s_sub_class[8];
static uint8_t  s_sub_set[8][SUB_REGS];

static void on_word(uint32_t subch, uint32_t method, uint32_t param)
{
    if (subch == 0) {
        s_val[(method & 0x1FFCu) / 4] = param;
        s_set[(method & 0x1FFCu) / 4] = 1;
    } else if (subch < 8 && method < 0x400) {
        s_sub_val[subch][method / 4] = param;
        s_sub_set[subch][method / 4] = 1;
        if (method == 0)
            s_sub_class[subch] = class_of(param);
    }
    if (s_left) {
        flush_word();
        if (method == 0 || (method >= 0x0180 && method < 0x0200))  /* object, DMA objects */
            save_objects();
        s_pending[0] = subch;
        s_pending[1] = method;
        s_pending[2] = param;
        s_is_pending = 1;
    }
}

static void put_resolve(uint32_t offset, uint32_t va)
{
    put(NV2A_CAPTURE_RESOLVE);
    put(offset);
    put(va);
}

static void put_page(uint32_t offset, uint32_t va)
{
    put(NV2A_CAPTURE_PAGE);
    put(offset);
    put(va);
}

static Page *page_of(uint32_t offset)
{
    uint32_t top = offset >> (PAGE_BITS + LEAF_BITS);

    if (!s_leaf[top]) {
        s_leaf[top] = (Page *)calloc(1u << LEAF_BITS, sizeof(Page));
        if (!s_leaf[top]) {
            static int said;
            if (!said++)
                fprintf(stderr, "[CAPTURE] out of memory for the address table: a "
                        "capture may miss addresses set before it\n");
            return NULL;
        }
    }
    return &s_leaf[top][(offset >> PAGE_BITS) & ((1u << LEAF_BITS) - 1)];
}

/* Written as they come, not at the end: a title that relaunches itself or
 * exits mid-capture never reaches finish(), and without them the replay
 * reads every vertex and texture from the wrong place. */
static void on_resolved(uint32_t offset, uint32_t va)
{
    uint32_t in = offset & ((1u << PAGE_BITS) - 1);
    Page *p = page_of(offset);

    if (!p)
        return;
    if (!p->known) {
        p->known = 1;
        p->va = va - in;
        if (s_left)
            put_page(offset - in, p->va);
        return;
    }
    if (va == p->va + in) {
        if (p->own && p->own->set[in]) {        /* back to the page's own */
            p->own->set[in] = 0;
            if (s_left)
                put_resolve(offset, va);
        }
        return;
    }
    if (!p->own) {
        p->own = (Exceptions *)calloc(1, sizeof *p->own);
        if (!p->own)
            return;
    }
    if (p->own->set[in] && p->own->va[in] == va)
        return;
    p->own->set[in] = 1;
    p->own->va[in] = va;
    if (s_left)
        put_resolve(offset, va);
}

/* Every page and exception known, for a capture's opening state. */
static void put_resolves(void)
{
    uint32_t top, i, in;

    for (top = 0; top < sizeof s_leaf / sizeof s_leaf[0]; top++)
        for (i = 0; s_leaf[top] && i < (1u << LEAF_BITS); i++) {
            const Page *p = &s_leaf[top][i];
            uint32_t offset = (top << LEAF_BITS | i) << PAGE_BITS;

            if (!p->known)
                continue;
            put_page(offset, p->va);
            for (in = 0; p->own && in < (1u << PAGE_BITS); in++)
                if (p->own->set[in])
                    put_resolve(offset + in, p->own->va[in]);
        }
}

/* Methods that act, or whose last value alone means nothing: not part of the
 * state a frame starts from. */
static int is_action(uint32_t m)
{
    return m < 0x0120                                   /* object, NOP, waits */
        || (m >= 0x012C && m <= 0x0130)                 /* flip */
        || (m >= 0x0B00 && m < 0x0C00)                  /* program, constants */
        || (m >= 0x1500 && m < 0x1540)                  /* immediate vertices */
        || m == 0x17C8 || m == 0x17D0                   /* report */
        || (m >= 0x17FC && m < 0x1820)                  /* begin/end, arrays */
        || (m >= 0x1880 && m < 0x1B00)                  /* vertex data */
        || m == 0x1D70 || m == 0x1D94                   /* semaphore, clear */
        || m == 0x1E9C || m == 0x1EA4;                  /* load pointers */
}

static void save_state(void)
{
    uint32_t start, rev, i, k;
    const uint32_t (*program)[4] = nv2a_vsh_program_memory(&start, &rev);
    const float (*constants)[4] = nv2a_vsh_constants(&rev);
    int pass;

    /* The texture formats go last: for a swizzled texture they set the size,
     * which the image rectangle would overwrite. */
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < REGS; i++) {
            uint32_t m = i * 4;
            int format = m >= 0x1B00 && m < 0x1C00 && (m & 0x3F) == 0x04;
            if (s_set[i] && !is_action(m) && format == pass)
                put_word(m, s_val[i]);
        }
    put_word(0x1E9C, 0);
    for (i = 0; i < NV2A_VSH_SLOTS; i++)
        for (k = 0; k < 4; k++)
            put_word(0x0B00 + 4 * k, program[i][k]);
    put_word(0x1EA4, 0);
    for (i = 0; i < NV2A_VSH_CONSTANTS; i++)
        for (k = 0; k < 4; k++)
            put_float(0x0B80 + 4 * k, constants[i][k]);
    put_resolves();
    if (s_set[0x1E9C / 4])
        put_word(0x1E9C, s_val[0x1E9C / 4]);
    if (s_set[0x1EA4 / 4])
        put_word(0x1EA4, s_val[0x1EA4 / 4]);
    /* Attribute 0 is the position: writing it would emit a vertex. */
    for (i = 1; s_attr_known && i < 16; i++)
        for (k = 0; k < 4; k++)
            put_float(0x1A00 + 16 * i + 4 * k, s_attr_now[i][k]);
    /* The 2D objects, bound long before: each subchannel's object, then its
     * state; not the blit's SIZE, which copies. */
    for (k = 1; k < 8; k++) {
        if (!s_sub_set[k][0])
            continue;
        for (i = 0; i < SUB_REGS; i++) {
            uint32_t m = i * 4;
            if (!s_sub_set[k][i] || (m && m < 0x180) || (s_sub_class[k] == 0x9F && m == 0x308))
                continue;
            put(NV2A_CAPTURE_WORD);
            put(k);
            put(m);
            put(s_sub_val[k][i]);
        }
    }
    put(NV2A_CAPTURE_STATE_END);
}

static void finish(void)
{
    long bytes;

    flush_word();
    bytes = ftell(s_file);
    fclose(s_file);
    s_file = NULL;
    s_left = 0;
    s_busy = 0;
    fprintf(stderr, "[CAPTURE] %s-%u.nvcap: %ld bytes, %u ranges\n",
            s_path, s_count - 1, bytes, s_ranges);
}

/* A frame after a gap. The replay's memory holds what its own frames drew,
 * so what they drew into is saved again when read; and the state as it is. */
static void resume(void)
{
    uint32_t i, k;

    for (i = 0; i < RANGES; i++)
        for (k = 0; s_range[i].bytes && k < s_targets; k++)
            if (s_range[i].va < s_target[k].end
                && s_range[i].va + (uint64_t)s_range[i].bytes > s_target[k].va) {
                s_range[i].hash = ~s_range[i].hash;
                break;
            }
    s_targets = s_zetas = 0;
    put(NV2A_CAPTURE_STATE_BEGIN);
    save_objects();
    save_state();
    s_left = 1;
}

static int taken(const char *what);
static void start(void);

static int asked(void)
{
#if defined(_WIN32)
    return InterlockedExchange((volatile LONG *)&s_asked, 0) != 0;
#else
    return __atomic_exchange_n(&s_asked, 0, __ATOMIC_SEQ_CST) != 0;
#endif
}

static void on_flip(void)
{
    int go;

    if (s_file) {
        if (++s_at >= s_frames) {
            finish();
            return;
        }
        if (s_at % s_step == 0) {
            if (!s_left)
                resume();
        } else if (s_left) {
            flush_word();
            s_left = 0;
        }
        fflush(s_file);         /* a capture cut short keeps its whole frames */
        return;
    }
    if (!s_on) {
        asked();                /* a key pressed while off is not kept */
        return;
    }
    go = taken("go");
    if (asked() || go)
        start();
}

/* <path>.<what> exists, and is removed. */
static int taken(const char *what)
{
    char name[1024];
    FILE *f;

    snprintf(name, sizeof name, "%s.%s", s_path, what);
    f = fopen(name, "rb");
    if (!f)
        return 0;
    fclose(f);
    remove(name);
    return 1;
}

/* Into the first <path>-<n>.nvcap not there yet: a relaunched title counts
 * from 0 again and would write over its parent's. */
static void start(void)
{
    char name[1024];
    FILE *old;

    for (;; s_count++) {
        snprintf(name, sizeof name, "%s-%u.nvcap", s_path, s_count);
        old = fopen(name, "rb");
        if (!old || s_count >= 9999)
            break;
        fclose(old);
    }
    if (old)
        fclose(old);
    s_file = fopen(name, "wb");
    if (!s_file) {
        fprintf(stderr, "[CAPTURE] cannot write %s\n", name);
        return;
    }
    setvbuf(s_file, NULL, _IOFBF, 4u << 20);
    s_count++;
    memset(s_range, 0, sizeof s_range);
    s_ranges = s_targets = s_zetas = 0;
    s_objects_hash = 0;
    fwrite(NV2A_CAPTURE_MAGIC, 8, 1, s_file);
    save_objects();
    save_state();
    s_frames = (s_cover - 1) * s_every + 1;     /* to the last one saved */
    s_step = s_every;
    s_at = 0;
    s_left = 1;
    snprintf(s_name[s_named == 1 ? 0 : 1], sizeof s_name[0], "%s", name);
    s_named = s_named == 1 ? 0 : 1;     /* the other one: the menu may be reading this */
    s_busy = 1;
    fprintf(stderr, "[CAPTURE] %s: %d frame(s), one in every %d, over %d\n",
            name, s_cover, s_step, s_frames);
}

static int saving(void) { return s_left; }

/* "capture" beside the executable, or in the current folder. */
static void path_default(void)
{
    snprintf(s_path, sizeof s_path, "capture");
#if defined(_WIN32)
    {
        char exe[1024];
        DWORD n = GetModuleFileNameA(NULL, exe, sizeof exe);
        char *end;

        if (n && n < sizeof exe) {
            exe[n] = 0;
            end = strrchr(exe, '\\');
            if (end) {
                end[1] = 0;
                snprintf(s_path, sizeof s_path, "%scapture", exe);
            }
        }
    }
#endif
}

void nv2a_capture_init(void)
{
    static const Nv2aCaptureHooks hooks = {
        on_word, on_resolved, on_batch, on_clear, on_flip, on_read, saving
    };
    const char *n = getenv("RECOMP_FRAME_CAPTURE_FRAMES");
    const char *k = getenv("RECOMP_FRAME_CAPTURE_EVERY");
    const char *e = getenv("RECOMP_FRAME_CAPTURE");

    nv2a_capture_span(n ? atoi(n) : 1, k ? atoi(k) : 1);
    nv2a_pb_exec_set_capture(&hooks);
    if (!e || !*e || strlen(e) >= sizeof s_path) {
        path_default();
        return;
    }
    strcpy(s_path, e);
    s_on = 1;
    fprintf(stderr, "[CAPTURE] on: the renderer's key or %s.go captures %d frame(s), one in"
            " every %d; %s.boot before a relaunch captures the next start\n",
            s_path, s_cover, s_every, s_path);
    if (taken("boot"))
        start();
}

int nv2a_capture_on(void) { return s_on; }

void nv2a_capture_switch(int on)
{
    if (!on == !s_on)
        return;
    s_on = on != 0;
    fprintf(stderr, "[CAPTURE] %s: %s-<n>.nvcap\n", on ? "on" : "off", s_path);
}

const char *nv2a_capture_path(void) { return s_path; }

void nv2a_capture_request(void) { s_asked = 1; }

void nv2a_capture_span(int frames, int every)
{
    s_cover = frames > 0 ? frames : 1;
    s_every = every > 0 ? every : 1;
}

int nv2a_capture_frames(void) { return s_cover; }
int nv2a_capture_every(void)  { return s_every; }

int nv2a_capture_last(char *name, size_t bytes)
{
    int i = s_named;

    if (bytes)
        snprintf(name, bytes, "%s", i >= 0 ? s_name[i] : "");
    return s_busy;
}

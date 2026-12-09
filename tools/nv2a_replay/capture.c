/*
 * The capture file (src/kernel/nv2a_capture.h): read whole, its records
 * walked in place, and the DMA offsets it resolved, by offset.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nv2a_capture.h"
#include "replay.h"

static uint8_t *s_file;
static size_t s_size;

typedef struct { uint32_t offset, va; } Resolved;
static Resolved *s_res, *s_page;        /* each sorted by offset */
static uint32_t s_res_count, s_page_count;

uint32_t capture_u32(size_t at)
{
    uint32_t v;
    memcpy(&v, s_file + at, 4);
    return v;
}

const uint8_t *capture_at(size_t at) { return s_file + at; }

uint32_t capture_record(size_t at, size_t *next)
{
    uint32_t type;

    if (at + 4 > s_size)
        return 0;
    type = capture_u32(at);
    switch (type) {
    case NV2A_CAPTURE_WORD:      *next = at + 16; break;
    case NV2A_CAPTURE_RESOLVE:
    case NV2A_CAPTURE_PAGE:      *next = at + 12; break;
    case NV2A_CAPTURE_STATE_END:
    case NV2A_CAPTURE_STATE_BEGIN: *next = at + 4; break;
    case NV2A_CAPTURE_MEM:
    case NV2A_CAPTURE_REGS:
        if (at + 12 > s_size)
            return 0;
        *next = at + 12 + (size_t)capture_u32(at + 8);
        break;
    default:
        fprintf(stderr, "bad record %u at %zu\n", type, at);
        return 0;
    }
    return *next <= s_size ? type : 0;
}

static int by_offset(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

int capture_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t at, next;
    uint32_t type;
    long size;

    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    s_file = (uint8_t *)malloc(size > 0 ? (size_t)size : 1);
    s_size = s_file && size > 0 ? fread(s_file, 1, (size_t)size, f) : 0;
    fclose(f);
    if (s_size < CAPTURE_FIRST || memcmp(s_file, NV2A_CAPTURE_MAGIC, 8) != 0)
        return 0;
    for (at = CAPTURE_FIRST; (type = capture_record(at, &next)) != 0; at = next) {
        s_res_count += type == NV2A_CAPTURE_RESOLVE;
        s_page_count += type == NV2A_CAPTURE_PAGE;
    }
    s_res = malloc((s_res_count + 1) * sizeof *s_res);
    s_page = malloc((s_page_count + 1) * sizeof *s_page);
    if (!s_res || !s_page)
        return 0;
    s_res_count = s_page_count = 0;
    for (at = CAPTURE_FIRST; (type = capture_record(at, &next)) != 0; at = next) {
        Resolved *to = type == NV2A_CAPTURE_RESOLVE ? &s_res[s_res_count++]
                     : type == NV2A_CAPTURE_PAGE ? &s_page[s_page_count++] : NULL;
        if (to) {
            to->offset = capture_u32(at + 4);
            to->va = capture_u32(at + 8);
        }
    }
    qsort(s_res, s_res_count, sizeof *s_res, by_offset);
    qsort(s_page, s_page_count, sizeof *s_page, by_offset);
    return 1;
}

static int find(const Resolved *in, uint32_t n, uint32_t offset, uint32_t *va)
{
    uint32_t lo = 0, hi = n;

    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (in[mid].offset == offset) {
            *va = in[mid].va;
            return 1;
        }
        if (in[mid].offset < offset)
            lo = mid + 1;
        else
            hi = mid;
    }
    return 0;
}

/* Its own record, or its page's. */
int capture_resolve(uint32_t pa, uint32_t *va)
{
    if (find(s_res, s_res_count, pa, va))
        return 1;
    if (!find(s_page, s_page_count, pa & ~0xFFFu, va))
        return 0;
    *va += pa & 0xFFFu;
    return 1;
}

uint32_t capture_run(size_t at, uint32_t method, uint32_t *p, uint32_t most, size_t *next)
{
    uint32_t n = 0;

    while (n < most && at + 16 <= s_size && capture_u32(at) == NV2A_CAPTURE_WORD
           && capture_u32(at + 4) == 0 && capture_u32(at + 8) == method) {
        p[n++] = capture_u32(at + 12);
        at += 16;
    }
    *next = at;
    return n;
}

uint32_t capture_largest_clip(uint32_t method)
{
    size_t at, next;
    uint32_t type, n, most = 0;

    for (at = CAPTURE_FIRST; (type = capture_record(at, &next)) != 0; at = next)
        if (type == NV2A_CAPTURE_WORD && capture_u32(at + 4) == 0
            && capture_u32(at + 8) == method) {
            n = (capture_u32(at + 12) & 0xFFFF) + (capture_u32(at + 12) >> 16);
            if (n > most)
                most = n;
        }
    return most;
}

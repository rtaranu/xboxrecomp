/*
 * The surface shown by the last flip: its size and colour format, from the
 * draws and clears into it, and its pictures as BMPs.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(XBOXRECOMP_NV2A_VK)
#include "nv2a_vk.h"
#endif
#include "replay.h"

/* The colour format of each surface drawn or cleared into, by its address:
 * what the shown one's pixels are read as. */
static struct { uint32_t va, format, w, h; } s_drawn[64];
static uint32_t s_drawn_n;

/* Its format, and the widest and highest clip sent for it: its size. */
void picture_target(const Nv2aTarget *t)
{
    uint32_t i, n = sizeof s_drawn / sizeof s_drawn[0], w, h;

    if (!t || !t->color_va)
        return;
    w = t->clip_x + t->clip_w;          /* in memory's pixels, as the rows are */
    h = t->clip_y + t->clip_h;
    for (i = 0; i < s_drawn_n && i < n && s_drawn[i].va != t->color_va; i++)
        ;
    if (i == s_drawn_n || i == n) {
        i = s_drawn_n++ % n;
        s_drawn[i].va = t->color_va;
        s_drawn[i].w = s_drawn[i].h = 0;
    }
    s_drawn[i].format = t->format & 0xF;
    if (w > s_drawn[i].w)
        s_drawn[i].w = w;
    if (h > s_drawn[i].h)
        s_drawn[i].h = h;
}

/* The shown surface's colour format, SET_SURFACE_FORMAT's field: 1-2
 * X1R5G5B5, 3 R5G6B5, 4-8 32-bit (X8R8G8B8, X1A7R8G8B8, A8R8G8B8), 9 B8,
 * 10 G8B8; and its size. 0: never drawn into here, taken as 32-bit. */
static uint32_t shown_format(uint32_t *w, uint32_t *h)
{
    uint32_t i, n = sizeof s_drawn / sizeof s_drawn[0];

    for (i = 0; i < s_drawn_n && i < n; i++)
        if (s_drawn[i].va == g_shown_va) {
            *w = s_drawn[i].w;
            *h = s_drawn[i].h;
            return s_drawn[i].format;
        }
    *w = *h = 0;
    return 0;
}

static uint32_t format_bytes(uint32_t format)
{
    switch (format) {
    case 1: case 2: case 3: case 10: return 2;
    case 9:                          return 1;
    default:                         return 4;
    }
}

/* Its size is not part of a present: when it was not drawn here, the largest
 * clip sent says it; a row can be longer than the picture. */
uint32_t picture_size(uint32_t *w, uint32_t *h, uint32_t *bytes)
{
    static uint32_t clip_w, clip_h;
    uint32_t format = shown_format(w, h);

    *bytes = format_bytes(format);
    if (!*h || !*w) {
        if (!clip_h) {
            clip_h = capture_largest_clip(0x0204);
            clip_w = capture_largest_clip(0x0200);
        }
        if (!*h)
            *h = clip_h;
        if (!*w)
            *w = clip_w;
    }
    if (!*w || *w > g_shown_pitch / *bytes)
        *w = g_shown_pitch / *bytes;
    return format;
}

const uint8_t *picture_row(uint32_t y)
{
    return g_mem + g_shown_va + (size_t)y * g_shown_pitch;
}

static uint8_t bits_up(uint32_t v, int bits)
{
    return (uint8_t)(bits == 5 ? (v << 3) | (v >> 2) : (v << 2) | (v >> 4));
}

/* Pixel x of a row as blue, green, red. */
static void pixel_bgr(const uint8_t *row, uint32_t x, uint32_t format, uint8_t *bgr)
{
    uint32_t v;

    switch (format) {
    case 1: case 2:
        v = row[2 * x] | (uint32_t)row[2 * x + 1] << 8;
        bgr[0] = bits_up(v & 0x1F, 5);
        bgr[1] = bits_up((v >> 5) & 0x1F, 5);
        bgr[2] = bits_up((v >> 10) & 0x1F, 5);
        break;
    case 3:
        v = row[2 * x] | (uint32_t)row[2 * x + 1] << 8;
        bgr[0] = bits_up(v & 0x1F, 5);
        bgr[1] = bits_up((v >> 5) & 0x3F, 6);
        bgr[2] = bits_up((v >> 11) & 0x1F, 5);
        break;
    case 9:                                     /* one channel: as grey */
        bgr[0] = bgr[1] = bgr[2] = row[x];
        break;
    case 10:
        bgr[0] = row[2 * x];
        bgr[1] = row[2 * x + 1];
        bgr[2] = 0;
        break;
    default:
        memcpy(bgr, row + 4 * x, 3);
        break;
    }
}

/* Rows of pixels in `format`, `pitch` bytes apart from `base`, as a BMP. */
int picture_write_bmp(const char *path, uint32_t w, uint32_t h, uint32_t format,
                      const uint8_t *base, size_t pitch)
{
    uint8_t head[54] = { 'B', 'M' };
    uint32_t row = (w * 3 + 3) & ~3u, size = 54 + row * h, v, x, y;
    uint8_t *line = (uint8_t *)calloc(1, row);
    FILE *f = fopen(path, "wb");

    if (!f || !line) {
        if (f)
            fclose(f);
        free(line);
        return 0;
    }
    memcpy(head + 2, &size, 4);
    v = 54;  memcpy(head + 10, &v, 4);
    v = 40;  memcpy(head + 14, &v, 4);
    memcpy(head + 18, &w, 4);
    memcpy(head + 22, &h, 4);
    head[26] = 1;
    head[28] = 24;
    fwrite(head, 1, sizeof head, f);
    for (y = h; y-- > 0; ) {
        for (x = 0; x < w; x++)
            pixel_bgr(base + (size_t)y * pitch, x, format, line + 3 * x);
        fwrite(line, 1, row, f);
    }
    free(line);
    return fclose(f) == 0;
}

/* The scale and size of the last picture saved from the card. */
static uint32_t s_card_w, s_card_h, s_card_scale;

void picture_card_size(uint32_t *w, uint32_t *h, uint32_t *scale)
{
    *w = s_card_w;
    *h = s_card_h;
    *scale = s_card_scale;
}

int picture_save(const char *path, int full)
{
    uint32_t w, h, bytes, format = picture_size(&w, &h, &bytes);

    if (!g_shown_va || !h)
        return PICTURE_NONE;
    if (full) {                         /* the same part of it, at the drawing scale */
#if defined(XBOXRECOMP_NV2A_VK)
        uint32_t cw, ch, cb, scale;
        uint8_t *card = g_vulkan ? nv2a_vk_read_scaled(g_shown_va, &cw, &ch, &cb, &scale)
                                 : NULL;
        int ok;

        if (!card || cb != bytes) {
            free(card);
            return PICTURE_NOT_ON_CARD;
        }
        s_card_w = w * scale < cw ? w * scale : cw;
        s_card_h = h * scale < ch ? h * scale : ch;
        s_card_scale = scale;
        ok = picture_write_bmp(path, s_card_w, s_card_h, format, card, (size_t)cw * cb);
        free(card);
        return ok ? PICTURE_SAVED : PICTURE_NOT_WRITTEN;
#else
        return PICTURE_NOT_ON_CARD;
#endif
    }
    return picture_write_bmp(path, w, h, format, picture_row(0), g_shown_pitch)
           ? PICTURE_SAVED : PICTURE_NOT_WRITTEN;
}

int picture_said(const char *path, int got)
{
    if (got == PICTURE_NOT_ON_CARD)
        fprintf(stderr, "%s: the shown surface is not on the card\n", path);
    else if (got == PICTURE_NOT_WRITTEN)
        fprintf(stderr, "cannot write %s\n", path);
    return got == PICTURE_SAVED;
}

int picture_frame(const char *prefix, uint32_t frame, int full)
{
    char name[1024];
    int got;

#if defined(XBOXRECOMP_NV2A_VK)
    if (g_vulkan)
        nv2a_vk_store();
#endif
    snprintf(name, sizeof name, "%s%04u.bmp", prefix, frame);
    got = picture_save(name, full);
    return got == PICTURE_NONE || picture_said(name, got);    /* a flip with nothing drawn */
}

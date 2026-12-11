/*
 * The Vulkan rasteriser for the pushbuffer executor: a batch back end
 * (../kernel/nv2a_backend_batch.h). Design: docs/technical/nv2a-vulkan.md.
 */
#ifndef NV2A_VK_H
#define NV2A_VK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bring Vulkan up and register with the executor. Call before the title
 * submits work. 0: this host cannot (said on stderr); the CPU draws. */
int nv2a_vk_init(void);

/* The same, when RECOMP_NV2A_VK=1 asks for it and the host can show the
 * pictures. */
void nv2a_vk_init_from_env(void);

/* Nonzero: vertex programs run on the CPU, to compare with. For tests. */
void nv2a_vk_cpu_vertices(int on);

/* Nonzero: what the GPU drew is sampled by way of guest memory, to compare with.
 * Slow. For tests. */
void nv2a_vk_textures_via_ram(int on);

/* The title wrote texels in the middle of a frame (a glyph cache): the next
 * draws compare their textures with memory again, not only once a frame.
 * Any thread. */
void nv2a_vk_textures_written(void);

/* When what the GPU drew reaches guest memory, for the title's CPU to see.
 * NEVER, the default: only where the toolkit itself needs it. For a title that
 * reads its own pictures, ALWAYS: at each flip, which waits for the GPU; or TOUCH:
 * when it looks (guest_guard.h; where pages cannot be guarded, ALWAYS). A title
 * project may call this for its default before the executor starts;
 * RECOMP_NV2A_VK_COPYBACK=always|touch|never wins. */
typedef enum {
    NV2A_VK_COPYBACK_ALWAYS = 0, NV2A_VK_COPYBACK_NEVER, NV2A_VK_COPYBACK_TOUCH
} Nv2aVkCopyback;
void nv2a_vk_copyback(Nv2aVkCopyback mode);

/* Frame capture on: ALWAYS, so what it saves of drawn surfaces is what was
 * drawn; off: the mode from before. Any thread. */
void nv2a_vk_capture_copyback(int on);

/* How many pixels wide and high the GPU draws one of the title's, 1 to
 * NV2A_VK_SCALES, or NV2A_VK_SCALE_FIT: the fewest that fill the picture in the
 * window, once that has kept its size for a while (RECOMP_NV2A_VK_SCALE, a
 * number or `fit`). Any thread, any time: from the next flip on. */
#define NV2A_VK_SCALES 4
#define NV2A_VK_SCALE_FIT 0
void nv2a_vk_scale(int scale);
int nv2a_vk_scale_is(void);

/* The least anisotropy, 2 to 16, of textures with mip levels that the title
 * filters; 1 is the title's own (RECOMP_NV2A_VK_ANISO=title|2|4|8|16). Any
 * thread, any time. */
#define NV2A_VK_ANISOTROPY 16
void nv2a_vk_anisotropy(int most);
int nv2a_vk_anisotropy_is(void);

/* Depth worked out in double in the vertex program and interpolated exactly in
 * the fragment shader, for surfaces a few depth steps apart that the GPU's float
 * steps would swap (RECOMP_NV2A_VK_EXACT_DEPTH=off|on). Triangles without a
 * polygon offset or a w-buffer only; slower, and it needs a card with doubles
 * and fragment shader barycentrics (_can). Off by default. Any thread, any
 * time: from the next batch on. */
void nv2a_vk_exact_depth(int on);
int nv2a_vk_exact_depth_is(void);
int nv2a_vk_exact_depth_can(void);

/* Drawn at 2x or more: a flat picture with its texels one to the title's pixel
 * (text, a HUD icon) sampled at the centre of the title's pixel, so it looks as
 * at 1x; a linear filter between texels would take in a font's next glyph
 * (RECOMP_NV2A_VK_SHARP_2D=on|off). On by default. Any thread, any time: from
 * the next batch on. */
void nv2a_vk_sharp_2d(int on);
int nv2a_vk_sharp_2d_is(void);

/* Samples of a pixel where the title draws with a depth buffer as large as a
 * picture, 1, 2, 4 or 8, or what the card has below that; what it draws without
 * depths keeps its pixels. And whether the fragment's program runs for each of them
 * (supersampling) where the card can. RECOMP_NV2A_VK_AA=off, msaa2, msaa4, msaa8, or
 * ssaa2, ssaa4, ssaa8 for both. Any thread, any time: from the next flip and the
 * next batch on. */
#define NV2A_VK_SAMPLES 8
void nv2a_vk_samples(int n);
int nv2a_vk_samples_is(void);
void nv2a_vk_shade_samples(int on);
int nv2a_vk_shade_samples_is(void);

/* An alpha test there, without blending, as cut-out leaves and fences have edges
 * of their own (RECOMP_NV2A_VK_ALPHA_TEST_AA=pixel|soft|sharp|sample). PIXEL: one for a
 * pixel, as the console's. SOFT: alpha says how many samples are covered. SHARP,
 * the default: as many as the pixel's part of the edge. SAMPLE: one for each, or
 * SHARP where the card cannot. With supersampling too: SOFT and SHARP then go by each
 * sample's own alpha, and PIXEL shades a cut-out once for a pixel. Any thread, any
 * time: from the next batch on. */
typedef enum {
    NV2A_VK_ALPHA_TEST_AA_PIXEL = 0, NV2A_VK_ALPHA_TEST_AA_SOFT, NV2A_VK_ALPHA_TEST_AA_SHARP,
    NV2A_VK_ALPHA_TEST_AA_SAMPLE,
    NV2A_VK_ALPHA_TEST_AA_MODES
} Nv2aVkAlphaTestAa;
void nv2a_vk_alpha_test_aa(Nv2aVkAlphaTestAa how);
Nv2aVkAlphaTestAa nv2a_vk_alpha_test_aa_is(void);

/* Whether the fragment's program becomes a pipeline of its own for each of the
 * title's states: many times as fast for the card, slow to compile. ASYNC, the
 * default: other threads compile them, and until one is there a pipeline that reads
 * the state draws the same. SYNC: each before its first draw, to compare with.
 * RECOMP_NV2A_VK_SHADER_COMPILE=off|async|sync. Any thread, any time: from the next
 * batch on. */
typedef enum {
    NV2A_VK_COMPILE_OFF = 0, NV2A_VK_COMPILE_ASYNC, NV2A_VK_COMPILE_SYNC,
    NV2A_VK_COMPILE_MODES
} Nv2aVkShaderCompile;
void nv2a_vk_shader_compile(Nv2aVkShaderCompile how);

/* The picture's aspect ratio in the window. AUTO: 16:9 when the title set a
 * widescreen mode, its movies too, as on the console; else 4:3. STRETCH: the
 * window's. Any thread, any time; RECOMP_NV2A_VK_ASPECT=auto|4:3|16:9|stretch. */
typedef enum {
    NV2A_VK_ASPECT_AUTO = 0, NV2A_VK_ASPECT_4_3, NV2A_VK_ASPECT_16_9, NV2A_VK_ASPECT_STRETCH,
    NV2A_VK_ASPECTS
} Nv2aVkAspect;
void nv2a_vk_aspect(Nv2aVkAspect aspect);
Nv2aVkAspect nv2a_vk_aspect_is(void);

/* Waits until everything drawn is done and every picture handed over: for
 * tools, on the executor's thread. */
void nv2a_vk_wait(void);

/* Everything drawn, into guest memory. On the executor's thread. */
void nv2a_vk_store(void);

/* The pipeline cache's file written now, not after the compiler's quiet
 * spell: for a process that ends sooner. */
void nv2a_vk_pipeline_cache_flush(void);

/* Guest memory's [va, va + bytes) as the title would read it now, into `out`:
 * the pixels of the surfaces newer than it over it, oldest first. Nothing else
 * changes; it waits for the GPU. For tests. Returns how many surfaces there were. */
uint32_t nv2a_vk_peek(uint32_t va, uint32_t bytes, uint8_t *out);

/* The newest surface at va as drawn, before any scaling down: w x h pixels
 * (its size times the drawing scale), `bytes` each, laid out as guest memory
 * has them but in plain rows. malloc'd; NULL if there is none. For tools, on
 * the executor's thread; it waits for the GPU. */
uint8_t *nv2a_vk_read_scaled(uint32_t va, uint32_t *w, uint32_t *h, uint32_t *bytes,
                             uint32_t *scale);

/* The card, and the title's size of the last picture shown and how many times as
 * wide and high it was drawn; 0: none yet. For the menu; any thread. */
const char *nv2a_vk_card(void);
uint32_t nv2a_vk_picture(uint32_t *w, uint32_t *h);

/* Why surfaces went to guest memory (Nv2aVkStats.back_by). */
enum {
    NV2A_VK_BACK_TEXTURE,       /* for a texture the card could not make */
    NV2A_VK_BACK_SURFACE,       /* for a surface about to be used, likewise */
    NV2A_VK_BACK_BLIT,          /* for a 2D copy */
    NV2A_VK_BACK_READ,          /* read by the executor or the title's CPU */
    NV2A_VK_BACK_CPU_DRAW,      /* a batch drawn on the CPU */
    NV2A_VK_BACK_EVICT,         /* its record taken for another surface */
    NV2A_VK_BACK_SHOW,          /* the picture shown, or a flip */
    NV2A_VK_BACK_STORE,         /* asked for: nv2a_vk_store() */
    NV2A_VK_BACK_CAUSES
};

/* Why the card did not combine overlapping surfaces itself (Nv2aVkStats.refused_by). */
enum {
    NV2A_VK_REFUSED_SIZE,       /* pixels of other sizes */
    NV2A_VK_REFUSED_FRACTION,   /* a fraction of a pixel apart */
    NV2A_VK_REFUSED_ROWS,       /* rows not a whole number of pixels */
    NV2A_VK_REFUSED_FORMAT,     /* the card cannot draw the target's format */
    NV2A_VK_REFUSED_KIND,       /* a texture's texels of no kind the card makes */
    NV2A_VK_REFUSED_SHAPE,      /* a texture with a border or depth slices */
    NV2A_VK_REFUSED_COVER,      /* a converted texture part not all drawn */
    NV2A_VK_REFUSED_VIEW,       /* no view of a surface to read */
    NV2A_VK_REFUSALS
};

/* Slow calls the executor's thread makes (Nv2aVkStats.slow). */
enum {
    NV2A_VK_SLOW_LOCK,          /* the queue, shared with the present */
    NV2A_VK_SLOW_SUBMIT,        /* vkQueueSubmit */
    NV2A_VK_SLOW_WAIT,          /* for the card to finish a frame */
    NV2A_VK_SLOW_PIPELINE,      /* a pipeline made while drawing */
    NV2A_VK_SLOW_KINDS
};

/* Their names, for lists. */
const char *nv2a_vk_back_name(unsigned cause);
const char *nv2a_vk_refusal_name(unsigned reason);

/* Totals since the start, for tools. */
typedef struct {
    unsigned draws, vertices, refused;
    unsigned programs;          /* draws whose vertices the GPU transformed */
    unsigned specialized_draws; /* draws with a pipeline of their state's own */
    unsigned specialized_pipelines;     /* such pipelines, */
    unsigned specialized_due;   /* and those still to compile */
    unsigned long long vertex_bytes;    /* copied for those */
    unsigned flushes;           /* submit and wait for the GPU */
    unsigned touches;           /* by the title's CPU, of guarded pages */
    unsigned reports;           /* visibility tests taken */
    unsigned early;             /* submissions before the flip, for their sake */
    unsigned rhythm_age, rhythm_draws;  /* submissions on the rhythm, by which limit */
    unsigned rhythm_capped;     /* frames whose slots for the rhythm ran out */
    unsigned readbacks;         /* surfaces copied to guest memory */
    unsigned mid_frame;         /* of those, before a flip asked for it */
    unsigned back_by[NV2A_VK_BACK_CAUSES];      /* of readbacks, why */
    unsigned refused_by[NV2A_VK_REFUSALS];      /* times, why */
    unsigned surface_uploads, texture_uploads;
    unsigned sampled;           /* stages that sampled a drawn surface on the card */
    unsigned card_copies;       /* surfaces' pixels copied there as they are, */
    unsigned rearranged;        /* or placed by the pass (place.frag) */
    unsigned checked, check_differ;     /* RECOMP_NV2A_VK_CHECK: passes compared with
                                         * the way through guest memory, and not the same */
    unsigned resolved, spread;  /* from several samples to one, and back */
    unsigned long long texture_bytes, hashed_bytes;
    double wait_ms, readback_ms;
    /* Only timed with RECOMP_NV2A_VK_STATS: */
    double transform_ms, texture_ms;
    double vertex_ms;           /* copying vertices, programs and constants */
    double gpu_ms;              /* busy, by its own clock; 0 if it has none */
    double frame_wait_ms;       /* of wait_ms, for the GPU to finish an earlier frame */
    /* Slow calls on the executor's thread (NV2A_VK_SLOW_*): how many, how
     * long, and how many returned with a D3D kickoff pending (it spun). */
    unsigned slow[NV2A_VK_SLOW_KINDS], slow_kicked[NV2A_VK_SLOW_KINDS];
    double slow_ms[NV2A_VK_SLOW_KINDS];
} Nv2aVkStats;
void nv2a_vk_stats(Nv2aVkStats *out);

#ifdef __cplusplus
}
#endif

#endif

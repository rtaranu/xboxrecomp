/* Settings kept in a file (nv2a_vk_settings.h). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel.h"
#include "../video/video_player.h"
#include "nv2a_vk.h"
#include "nv2a_vk_present.h"
#include "nv2a_vk_settings.h"
#include "nv2a_capture.h"
#include "nv2a_backend.h"
#if defined(_WIN32) && defined(XBOXRECOMP_IMGUI)
#include "nv2a_vk_panel.h"
#endif

static int s_wide = 1;                  /* the console's setting, at the start: on */

static int  scale_is(void)       { return nv2a_vk_scale_is(); }
static void scale_set(int v)     { nv2a_vk_scale(v); }
static int  aspect_is(void)      { return (int)nv2a_vk_aspect_is(); }
static void aspect_set(int v)    { nv2a_vk_aspect((Nv2aVkAspect)v); }
static int  wide_is(void)        { return s_wide; }
static void wide_set(int v)      { s_wide = v; }
static int  full_is(void)        { return xbox_FramebufferWindowFullscreen(-1) != 0; }
static void full_set(int v)      { xbox_FramebufferWindowFullscreen(v); }

static int log2_of(int n)
{
    int v = 0;

    while (n > 1 << v)
        v++;
    return v;
}

static int aa_is(void)
{
    int n = log2_of(nv2a_vk_samples_is());

    return n && nv2a_vk_shade_samples_is() ? n + 3 : n;
}

static void aa_set(int v)
{
    nv2a_vk_samples(1 << (v > 3 ? v - 3 : v));
    nv2a_vk_shade_samples(v > 3);
}

static int  alpha_test_aa_is(void) { return (int)nv2a_vk_alpha_test_aa_is(); }
static void alpha_test_aa_set(int v) { nv2a_vk_alpha_test_aa((Nv2aVkAlphaTestAa)v); }
static int  filter_is(void)      { return !nv2a_vk_present_filter_is(); }
static void filter_set(int v)    { nv2a_vk_present_filter(!v); }
static int  aniso_is(void)       { return log2_of(nv2a_vk_anisotropy_is()); }
static void aniso_set(int v)     { nv2a_vk_anisotropy(1 << v); }
static int  exact_depth_is(void)  { return nv2a_vk_exact_depth_is(); }
static void exact_depth_set(int v) { nv2a_vk_exact_depth(v); }
static int  sharp_2d_is(void)    { return nv2a_vk_sharp_2d_is(); }
static void sharp_2d_set(int v)  { nv2a_vk_sharp_2d(v); }
static int  interval_is(void)    { return (int)nv2a_pb_flip_interval(); }
static void interval_set(int v)  { nv2a_pb_flip_interval_set((unsigned)v); }

#if defined(_WIN32) && defined(XBOXRECOMP_IMGUI)
static int  panel_is(void)       { return nv2a_vk_panel_mode(); }
static void panel_set(int v)     { nv2a_vk_panel_set(v); }
#else
static int  panel_is(void)       { return 0; }
static void panel_set(int v)     { (void)v; }
#endif

static const char *const kCaptureFrames[] = { "1", "10", "30", "60", "120", "240", "480", NULL };
static const char *const kCaptureEvery[] = { "1", "2", "5", "10", "30", "60", NULL };

/* The value's place in the list; one set otherwise (RECOMP_FRAME_CAPTURE_FRAMES)
 * shows as the largest below it. */
static int listed(const char *const *values, int n)
{
    int i = 0;

    while (values[i + 1] && atoi(values[i + 1]) <= n)
        i++;
    return i;
}

static int  capture_frames_is(void) { return listed(kCaptureFrames, nv2a_capture_frames()); }
static void capture_frames_set(int v)
{
    nv2a_capture_span(atoi(kCaptureFrames[v]), nv2a_capture_every());
}
static int  capture_every_is(void) { return listed(kCaptureEvery, nv2a_capture_every()); }
static void capture_every_set(int v)
{
    nv2a_capture_span(nv2a_capture_frames(), atoi(kCaptureEvery[v]));
}

static const char *const kScale[] = { "fit", "1", "2", "3", "4", NULL };
static const char *const kAa[] = { "off", "msaa2", "msaa4", "msaa8", "ssaa2", "ssaa4", "ssaa8",
                                   NULL };
static const char *const kAlphaTestAa[] = { "pixel", "soft", "sharp", "sample", NULL };
static const char *const kAniso[] = { "title", "2", "4", "8", "16", NULL };
static const char *const kAspect[] = { "auto", "4:3", "16:9", "stretch", NULL };
static const char *const kOff[]   = { "off", "on", NULL };
static const char *const kFilter[] = { "point", "linear", NULL };
static const char *const kVsync[] = { "mailbox", "fifo", "adaptive", "immediate", NULL };
static const char *const kPanel[] = { "off", "line", "graph", "full", NULL };
static const char *const kInterval[] = { "0", "1", "2", "3", NULL };

static const struct {
    const char *name, *env[2];
    const char *const *values;
    int  (*is)(void);
    void (*set)(int value);
} k[NV2A_VK_SETTINGS] = {
    { "scale", { "RECOMP_NV2A_VK_SCALE" }, kScale, scale_is, scale_set },
    { "antialiasing", { "RECOMP_NV2A_VK_AA" }, kAa, aa_is, aa_set },
    { "alpha_test_aa", { "RECOMP_NV2A_VK_ALPHA_TEST_AA" }, kAlphaTestAa, alpha_test_aa_is,
      alpha_test_aa_set },
    { "anisotropy", { "RECOMP_NV2A_VK_ANISO" }, kAniso, aniso_is, aniso_set },
    { "aspect", { "RECOMP_NV2A_VK_ASPECT" }, kAspect, aspect_is, aspect_set },
    { "widescreen", { "RECOMP_VIDEO_WIDESCREEN", "RECOMP_VIDEO" }, kOff, wide_is, wide_set },
    { "filter", { "RECOMP_PRESENT_FILTER" }, kFilter, filter_is, filter_set },
    { "vsync", { "RECOMP_PRESENT_VSYNC" }, kVsync, nv2a_vk_present_vsync_is,
      nv2a_vk_present_vsync },
    { "fullscreen", { "RECOMP_FULLSCREEN" }, kOff, full_is, full_set },
    { "panel", { "RECOMP_NV2A_VK_PANEL" }, kPanel, panel_is, panel_set },
    { "capture_frames", { "RECOMP_FRAME_CAPTURE_FRAMES" }, kCaptureFrames, capture_frames_is,
      capture_frames_set },
    { "capture_every", { "RECOMP_FRAME_CAPTURE_EVERY" }, kCaptureEvery, capture_every_is,
      capture_every_set },
    { "flip_interval", { "RECOMP_FLIP_INTERVAL" }, kInterval, interval_is, interval_set },
    { "exact_depth", { "RECOMP_NV2A_VK_EXACT_DEPTH" }, kOff, exact_depth_is,
      exact_depth_set },
    { "sharp_2d", { "RECOMP_NV2A_VK_SHARP_2D" }, kOff, sharp_2d_is, sharp_2d_set } };

static SRWLOCK s_lock = SRWLOCK_INIT;
static char s_path[1024];
static int s_saved[NV2A_VK_SETTINGS];   /* the file's value, and one more; 0: none */
static int s_full, s_panel, s_windowed; /* as last seen */
static int s_start[NV2A_VK_SETTINGS];   /* before the first file was read */
static int s_started;

static int valid(int which) { return which >= 0 && which < NV2A_VK_SETTINGS; }

const char *nv2a_vk_setting_name(int which) { return valid(which) ? k[which].name : NULL; }

const char *nv2a_vk_setting_value(int which, int value)
{
    int i;

    if (!valid(which) || value < 0)
        return NULL;
    for (i = 0; k[which].values[i]; i++)
        if (i == value)
            return k[which].values[i];
    return NULL;
}

int nv2a_vk_setting_is(int which) { return valid(which) ? k[which].is() : 0; }

const char *nv2a_vk_setting_forced(int which)
{
    int i;

    for (i = 0; valid(which) && i < 2 && k[which].env[i]; i++) {
        const char *e = getenv(k[which].env[i]);

        if (e && *e)
            return k[which].env[i];
    }
    return NULL;
}

/* With the lock. Whole, or the old one. */
static void save(void)
{
    char part[1040];
    FILE *f;
    int i, ok;

    if (!s_path[0])
        return;
    snprintf(part, sizeof part, "%s.new", s_path);
    f = fopen(part, "wb");
    if (!f) {
        static int said;

        if (!said++)
            fprintf(stderr, "[NV2A-VK] settings not saved: cannot write %s\n", part);
        return;
    }
    fprintf(f, "# The renderer's settings, written when one changes in the game.\n"
               "# Their environment variables win over them.\n");
    for (i = 0; i < NV2A_VK_SETTINGS; i++)
        if (s_saved[i])
            fprintf(f, "%s=%s\n", k[i].name, k[i].values[s_saved[i] - 1]);
    ok = !ferror(f);
    ok = !fclose(f) && ok;
#if defined(_WIN32)
    if (!ok || !MoveFileExA(part, s_path, MOVEFILE_REPLACE_EXISTING))
#else
    if (!ok || rename(part, s_path))
#endif
        remove(part);
}

static void keep(int which, int value)
{
    AcquireSRWLockExclusive(&s_lock);
    if (s_saved[which] != value + 1) {
        s_saved[which] = value + 1;
        save();
    }
    ReleaseSRWLockExclusive(&s_lock);
}

void nv2a_vk_setting_choose(int which, int value)
{
    if (!nv2a_vk_setting_value(which, value))
        return;
    k[which].set(value);
    keep(which, value);
}

void nv2a_vk_setting_default(int which)
{
    if (!valid(which))
        return;
    k[which].set(s_start[which]);
    if (which == NV2A_VK_SET_PANEL)
        s_panel = panel_is();           /* or the poll saves it again */
    if (which == NV2A_VK_SET_FULLSCREEN)
        s_full = full_is();
    AcquireSRWLockExclusive(&s_lock);
    if (s_saved[which]) {
        s_saved[which] = 0;
        save();
    }
    ReleaseSRWLockExclusive(&s_lock);
}

static void line_read(char *line)
{
    char *value = strchr(line, '=');
    int i, v;

    line[strcspn(line, "\r\n")] = 0;
    if (line[0] == '#' || !value)
        return;
    *value++ = 0;
    for (i = 0; i < NV2A_VK_SETTINGS; i++)
        for (v = 0; strcmp(line, k[i].name) == 0 && k[i].values[v]; v++)
            if (strcmp(value, k[i].values[v]) == 0)
                s_saved[i] = v + 1;
}

void nv2a_vk_settings_load_from(const char *path)
{
    char line[256];
    FILE *f;
    int i;

    AcquireSRWLockExclusive(&s_lock);
    memset(s_saved, 0, sizeof s_saved);
    s_wide = 1;                         /* widescreen unless chosen off */
    if (!path || strlen(path) >= sizeof s_path)
        path = "";
    strcpy(s_path, path);
    f = s_path[0] ? fopen(s_path, "rb") : NULL;
    if (f) {
        while (fgets(line, sizeof line, f))
            line_read(line);
        fclose(f);
    }
    ReleaseSRWLockExclusive(&s_lock);
    for (i = 0; !s_started && i < NV2A_VK_SETTINGS; i++)
        s_start[i] = k[i].is();
    s_started = 1;
    for (i = 0; i < NV2A_VK_SETTINGS; i++)
        if (s_saved[i] && i != NV2A_VK_SET_FULLSCREEN && !nv2a_vk_setting_forced(i))
            k[i].set(s_saved[i] - 1);
    if (!nv2a_vk_setting_forced(NV2A_VK_SET_WIDESCREEN))
        xbox_SetVideoWidescreen(s_wide);
    s_full = full_is();
    s_panel = panel_is();
    s_windowed = 0;
}

void nv2a_vk_settings_load(void)
{
    const char *e = getenv("RECOMP_NV2A_VK_SETTINGS");
    char path[1024] = "nv2a.ini";

    if (e && strcmp(e, "0") == 0)
        path[0] = 0;
    else if (e && *e)
        snprintf(path, sizeof path, "%s", e);
#if defined(_WIN32)
    else {
        char *end;
        DWORD n = GetModuleFileNameA(NULL, path, sizeof path - sizeof "nv2a.ini");

        path[n < sizeof path ? n : 0] = 0;
        end = strrchr(path, '\\');
        strcpy(end ? end + 1 : path, "nv2a.ini");
    }
#endif
    nv2a_vk_settings_load_from(path);
}

void nv2a_vk_settings_window(void)
{
    if (s_saved[NV2A_VK_SET_FULLSCREEN] && !nv2a_vk_setting_forced(NV2A_VK_SET_FULLSCREEN))
        full_set(s_saved[NV2A_VK_SET_FULLSCREEN] - 1);
    s_full = full_is();
    s_windowed = 1;
}

void nv2a_vk_settings_poll(void)
{
    int full = full_is(), panel = panel_is();

    if (!s_windowed)
        return;
    if (full != s_full)
        keep(NV2A_VK_SET_FULLSCREEN, full);
    if (panel != s_panel)
        keep(NV2A_VK_SET_PANEL, panel);
    s_full = full;
    s_panel = panel;
}

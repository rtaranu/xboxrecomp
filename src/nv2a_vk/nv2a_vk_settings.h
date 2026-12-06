/*
 * What a player can choose, kept in nv2a.ini beside the executable
 * (RECOMP_NV2A_VK_SETTINGS=<path>, or 0 for none). A setting's environment variable wins
 * over the file; what is chosen while the title runs wins over both, and is
 * saved. Any thread.
 */
#ifndef NV2A_VK_SETTINGS_H
#define NV2A_VK_SETTINGS_H

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NV2A_VK_SET_SCALE = 0, NV2A_VK_SET_AA, NV2A_VK_SET_ALPHA_TEST_AA, NV2A_VK_SET_ANISO,
    NV2A_VK_SET_ASPECT, NV2A_VK_SET_WIDESCREEN, NV2A_VK_SET_FILTER, NV2A_VK_SET_VSYNC,
    NV2A_VK_SET_FULLSCREEN, NV2A_VK_SET_PANEL, NV2A_VK_SET_CAPTURE_FRAMES,
    NV2A_VK_SET_CAPTURE_EVERY, NV2A_VK_SET_FLIP_INTERVAL,
    NV2A_VK_SET_EXACT_DEPTH, NV2A_VK_SET_SHARP_2D,
    NV2A_VK_SETTINGS
};

/* Reads and applies it: RECOMP_NV2A_VK_SETTINGS's file, or this one. Once the
 * rasteriser is up, before the title asks for its video settings. */
void nv2a_vk_settings_load(void);
void nv2a_vk_settings_load_from(const char *path);

/* A setting's values are numbered; NULL past the last. */
const char *nv2a_vk_setting_name(int which);
const char *nv2a_vk_setting_value(int which, int value);
int  nv2a_vk_setting_is(int which);
void nv2a_vk_setting_choose(int which, int value);
/* Back to what it was before the file was read (built in, or its environment
 * variable), and out of the file. */
void nv2a_vk_setting_default(int which);
/* Its environment variable, if that is set: it wins at the next start too. */
const char *nv2a_vk_setting_forced(int which);

/* The window opened; then now and then: what its own keys change is saved. */
void nv2a_vk_settings_window(void);
void nv2a_vk_settings_poll(void);

#ifdef __cplusplus
}
#endif
#endif

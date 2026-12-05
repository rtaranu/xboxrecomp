/*
 * The audio smoke test (src/apu/apu_stats.h) in the menu: its Audio tab, and
 * Pause to mark a glitch. Built with XBOXRECOMP_IMGUI. A program without the
 * APU (the replay tool, the draw test) gets an empty tab.
 */
#ifndef NV2A_VK_AUDIO_H
#define NV2A_VK_AUDIO_H

#ifdef __cplusplus
extern "C" {
#endif

/* The window's thread: Pause marks the last 10 s (xbox_AudioMark). */
void nv2a_vk_audio_mark(void);
/* Nonzero while the note that a mark was saved is shown. */
int  nv2a_vk_audio_notice(void);
/* The panel's thread, in its Dear ImGui frame: the note, and the menu's tab. */
void nv2a_vk_audio_notice_draw(void);
void nv2a_vk_audio_tab(void);

#ifdef __cplusplus
}
#endif
#endif

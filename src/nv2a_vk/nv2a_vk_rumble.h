/*
 * The menu's Rumble tab: the console-like rumble mapping
 * (src/input/rumble_map.h). Built with XBOXRECOMP_IMGUI. A program without
 * the input layer (the replay tool) gets an empty tab.
 */
#ifndef NV2A_VK_RUMBLE_H
#define NV2A_VK_RUMBLE_H

#ifdef __cplusplus
extern "C" {
#endif

/* The panel's thread, in its Dear ImGui frame. */
void nv2a_vk_rumble_tab(void);
/* The menu has closed: a pad test still on ends, so the game's rumble
 * comes back. */
void nv2a_vk_rumble_closed(void);

#ifdef __cplusplus
}
#endif
#endif

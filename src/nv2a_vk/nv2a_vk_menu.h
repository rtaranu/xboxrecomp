/*
 * The settings (nv2a_vk_settings.h) as a menu over the picture: F1. While it is
 * open the keyboard and the mouse are its own; pads still go to the title. Built
 * with XBOXRECOMP_IMGUI, and drawn where the performance panel is.
 */
#ifndef NV2A_VK_MENU_H
#define NV2A_VK_MENU_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int  nv2a_vk_menu_open(void);
/* The window's thread. */
void nv2a_vk_menu_show(int on);
/* A window message; nonzero, it is the menu's. */
int  nv2a_vk_menu_message(unsigned message, uintptr_t w, intptr_t l);
/* While it is open, on the panel's thread (nv2a_vk_panel.h), in its context:
 * before Dear ImGui's new frame, and in it. */
void nv2a_vk_menu_input(void);
void nv2a_vk_menu_draw(void);

#ifdef __cplusplus
}
#endif
#endif

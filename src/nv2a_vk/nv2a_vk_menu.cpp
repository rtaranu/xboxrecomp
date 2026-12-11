// The settings menu (nv2a_vk_menu.h). Messages come on the window's thread and
// are taken on the one that draws, which has the ImGui context.
#include "nv2a_vk_menu.h"
#include "nv2a_vk.h"
#include "nv2a_vk_settings.h"
#include "nv2a_capture.h"
#include "nv2a_vk_audio.h"
#include "nv2a_vk_rumble.h"
#include "imgui.h"
#include <cmath>
#include <windows.h>
#include <atomic>
#include <cfloat>
#include <cstdio>
#include <cstring>

extern "C" void xbox_InputSetOverlay(int on);
extern "C" void xbox_InputKeysClear(void);
extern "C" int nv2a_pb_exec_flip_pacing(void);

namespace {

struct Event { unsigned message; WPARAM w; int x, y; };

std::atomic<bool> s_open;
SRWLOCK s_lock = SRWLOCK_INIT;
Event s_events[256];
unsigned s_count;

ImGuiKey key(WPARAM vk)
{
    switch (vk) {
    case VK_UP:     return ImGuiKey_UpArrow;
    case VK_DOWN:   return ImGuiKey_DownArrow;
    case VK_LEFT:   return ImGuiKey_LeftArrow;
    case VK_RIGHT:  return ImGuiKey_RightArrow;
    case VK_RETURN: return ImGuiKey_Enter;
    case VK_SPACE:  return ImGuiKey_Space;
    case VK_TAB:    return ImGuiKey_Tab;
    case VK_PRIOR:  return ImGuiKey_PageUp;
    case VK_NEXT:   return ImGuiKey_PageDown;
    case VK_HOME:   return ImGuiKey_Home;
    case VK_END:    return ImGuiKey_End;
    default:        return ImGuiKey_None;
    }
}

int button(unsigned message)
{
    return message == WM_LBUTTONDOWN || message == WM_LBUTTONUP ? 0
         : message == WM_RBUTTONDOWN || message == WM_RBUTTONUP ? 1 : 2;
}

struct Text {
    const char *label, *tip;
    const char *values[7];      // as a player reads them; none: the file's words
};

const Text kText[NV2A_VK_SETTINGS] = {
    { "Internal resolution",
      "How many times as wide and high as the game's own its pictures are drawn.",
      { "Fit the window", "1x", "2x", "3x", "4x" } },
    { "Antialiasing",
      "Of the game's 3D scenes.\n"
      "MSAA: several samples of each pixel, for smooth edges.\n"
      "SSAA: each of them shaded too, for smooth and sharp textures; much slower.",
      { "Off", "MSAA 2x", "MSAA 4x", "MSAA 8x", "SSAA 2x", "SSAA 4x", "SSAA 8x" } },
    { "Cut-out edges",
      "Of leaves, fences and wires cut out of a texture, with MSAA or SSAA.\n"
      "Per pixel: the game's test once for a pixel, as on the console.\n"
      "Alpha to coverage, soft: as many samples as alpha says, so as faint as the texture.\n"
      "Alpha to coverage, sharp: an edge a pixel wide, where the game's test has it.\n"
      "Per sample: the game's test for each sample.",
      { "Per pixel (as the console)", "Alpha to coverage, soft", "Alpha to coverage, sharp",
        "Per sample" } },
    { "Anisotropic filtering",
      "Keeps textures sharp at a slant. Off: as the game asks for.",
      { "Off", "2x", "4x", "8x", "16x" } },
    { "Aspect ratio",
      "Auto: 16:9 when the game set a widescreen mode, else 4:3.",
      { "Auto", "4:3", "16:9", "Stretched" } },
    { "Widescreen",
      "The console's widescreen setting, for games that offer it. From the next start.", {} },
    { "Scaling to the window",
      "How a picture that is not the window's size is fitted to it.",
      { "Nearest", "Linear" } },
    { "Vsync",
      "Mailbox: no tearing, and the display never holds the game up.\n"
      "Fifo: no tearing, and each picture has a refresh of its own. The most even.\n"
      "Adaptive: as fifo, but a late picture is shown at once and may tear.\n"
      "Off: at once, and may tear.",
      { "Mailbox", "Fifo", "Adaptive", "Off" } },
    { "Fullscreen", "F11 or Alt+Enter.", {} },
    { "Performance panel", "F10 goes round them.", { "Off", "Line", "Frame graph", "All graphs" } },
    { "Capture saves",
      "How many frames F8 saves, from the next flip on, into one file for nv2a-replay.",
      { "1 frame", "10 frames", "30 frames", "60 frames", "120 frames", "240 frames",
        "480 frames" } },
    { "One in every",
      "The gap between the frames saved: 10 frames one in every 30 is 9 seconds of a game "
      "at 30 fps. Each one after a gap starts with the state again.",
      { "Frame", "2nd frame", "5th frame", "10th frame", "30th frame", "60th frame" } },
    { "Frame rate",
      "Each frame is shown for this many screen refreshes, whatever the game asks the "
      "console for: 60 fps runs a game that asks for 30 at up to 60, 30 fps one that asks "
      "for 60 at up to 30. A game that times itself by counting frames then runs fast or "
      "slow.\nOnly with flip pacing (RECOMP_FLIP_PACING).",
      { "As the game asks", "60 fps", "30 fps", "20 fps" } },
    { "Exact depth",
      "Works out depth in double precision, for surfaces so close together that the "
      "graphics card's own precision makes them flicker through each other. Costs GPU time."
      "\nOnly on cards with double precision and fragment shader barycentrics.",
      { "Off", "On" } },
    { "Sharp 2D",
      "At a scale of 2 or more, text, icons and menus drawn one texel to a game pixel look "
      "as at 1x, only larger: sharp, without the faint lines a smoothed edge takes in from "
      "what lies next to it in the game's picture (another letter, another icon).",
      { "Off", "On" } } };

const char *label(int which, int value)
{
    const char *t = kText[which].values[0] ? kText[which].values[value] : nullptr;

    return t ? t : nv2a_vk_setting_value(which, value);
}

// Of what was drawn last, under the mouse or chosen with the keyboard.
void tip(int which, const char *forced)
{
    if (!ImGui::BeginItemTooltip())
        return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
    ImGui::TextUnformatted(kText[which].tip);
    if (forced)
        ImGui::TextDisabled("* %s is set, and wins at the next start.", forced);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

const char *named(int which, const char *forced, char (&t)[64])
{
    snprintf(t, sizeof t, "%s%s", kText[which].label, forced ? " *" : "");
    return t;
}

// Values the menu does not offer; the file and the environment still take them.
bool offered(int which, int value)
{
    if (which == NV2A_VK_SET_SCALE)
        return value != 0;                      // fit the window
    if (which == NV2A_VK_SET_AA)
        return value != 1 && value != 4;        // MSAA 2x, SSAA 2x
    return true;
}

// A row of two(): what it is on the left, what it can be in the rest.
void choice(int which, bool first = false)
{
    const char *forced = nv2a_vk_setting_forced(which);
    int is = nv2a_vk_setting_is(which), v;
    char t[64];

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(named(which, forced, t));
    tip(which, forced);
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::PushID(which);
    bool list = ImGui::BeginCombo("##list", label(which, is));
    if (first && !list)
        ImGui::SetItemDefaultFocus();           // for the keyboard
    if (list) {
        for (v = 0; nv2a_vk_setting_value(which, v); v++) {
            if (!offered(which, v))
                continue;
            if (ImGui::Selectable(label(which, v), v == is))
                nv2a_vk_setting_choose(which, v);
            if (v == is)
                ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    } else {
        tip(which, forced);
    }
    ImGui::PopID();
}

void box(int which)
{
    const char *forced = nv2a_vk_setting_forced(which);
    bool on = nv2a_vk_setting_is(which) != 0;
    char t[64];

    ImGui::TableNextColumn();
    if (ImGui::Checkbox(named(which, forced, t), &on))
        nv2a_vk_setting_choose(which, on);
    tip(which, forced);
}

bool two(const char *name, float left)
{
    if (!ImGui::BeginTable(name, 2))
        return false;
    if (left > 0.0f) {
        ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthFixed, left);
        ImGui::TableSetupColumn("is", ImGuiTableColumnFlags_WidthStretch);
    }
    return true;
}

bool alpha_test_aa_used(void)
{
    return nv2a_vk_samples_is() > 1;
}

void status(void)
{
    static const char *const makers[] = { "NVIDIA GeForce ", "AMD Radeon " };
    const char *card = nv2a_vk_card();
    uint32_t w, h, n = nv2a_vk_picture(&w, &h);
    char t[64] = "";

    for (const char *m : makers)
        if (strncmp(card, m, strlen(m)) == 0)
            card += strlen(m);
    if (n > 1)
        snprintf(t, sizeof t, " | %ux%u drawn at %ux%u", w, h, w * n, h * n);
    else if (n)
        snprintf(t, sizeof t, " | %ux%u", w, h);
    ImGui::TextDisabled("%s%s", card, t);
}

// Not kept in the settings file: on, it slows the game (copy-back always).
void capture_switch(void)
{
    bool on = nv2a_capture_on() != 0;

    if (ImGui::Checkbox("Frame capture", &on)) {
        nv2a_capture_switch(on);
        nv2a_vk_capture_copyback(on);
    }
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
        ImGui::TextUnformatted(
            "On: F8 saves frames for nv2a-replay, from the next one, into\n");
        ImGui::TextDisabled("%s-<n>.nvcap", nv2a_capture_path());
        ImGui::TextUnformatted(
            "What the GPU draws is copied back to the game's memory at each flip while it "
            "is on, which is slower; a picture drawn before it was switched on, and not "
            "since, is not in the capture. Game data: never share the files.\n"
            "Not kept for the next start.");
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void capture_status(void)
{
    char name[1024];
    const char *base;
    int busy;

    if (!nv2a_capture_on()) {
        ImGui::TextDisabled("F8 captures once Frame capture is on.");
        return;
    }
    busy = nv2a_capture_last(name, sizeof name);
    base = std::strrchr(name, '\\');
    if (!base || std::strrchr(name, '/') > base)
        base = std::strrchr(name, '/');
    base = base ? base + 1 : name;
    if (busy) {
        ImGui::TextDisabled("Capturing into %s", base);
        return;
    }
    {
        int n = nv2a_capture_frames(), k = nv2a_capture_every(), over = (n - 1) * k + 1;

        ImGui::TextDisabled("F8: %d frame%s over %d (%.1f s at 30 fps, %.1f s at 60)", n,
                            n == 1 ? "" : "s", over, over / 30.0, over / 60.0);
    }
    if (*name)
        ImGui::TextDisabled("Last: %s", base);
}

// A tab's settings for its Defaults button; fullscreen stays as it is.
const int kBasic[] = { NV2A_VK_SET_SCALE, NV2A_VK_SET_AA, NV2A_VK_SET_ALPHA_TEST_AA,
                       NV2A_VK_SET_ANISO, NV2A_VK_SET_VSYNC, NV2A_VK_SET_ASPECT,
                       NV2A_VK_SET_WIDESCREEN, -1 };
const int kAdvanced[] = { NV2A_VK_SET_FILTER, NV2A_VK_SET_SHARP_2D, NV2A_VK_SET_EXACT_DEPTH,
                          NV2A_VK_SET_FLIP_INTERVAL, NV2A_VK_SET_PANEL, NV2A_VK_SET_CAPTURE_FRAMES,
                          NV2A_VK_SET_CAPTURE_EVERY, -1 };

void defaults(const int *which)
{
    ImGui::Spacing();
    if (ImGui::Button("Defaults"))
        for (; *which >= 0; which++)
            nv2a_vk_setting_default(*which);
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
        ImGui::TextUnformatted("This tab's settings as they are with no nv2a.ini; an "
                               "environment variable still wins. Fullscreen stays.");
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void window(void)
{
    const ImGuiViewport *view = ImGui::GetMainViewport();
    float em = ImGui::GetFontSize(), left = em * 11.0f, wide = em * 32.0f;
    bool open = true;

    if (wide > view->Size.x - em)
        wide = view->Size.x - em;
    ImGui::SetNextWindowPos(ImVec2(em, em), ImGuiCond_Once);
    ImGui::SetNextWindowSize(ImVec2(wide, 0.0f));       // as high as what is in it
    ImGui::SetNextWindowBgAlpha(0.9f);
    if (ImGui::Begin("Settings (F1)###settings", &open,
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse)) {
        status();
        if (ImGui::BeginTabBar("tabs")) {
            if (ImGui::BeginTabItem("Basic")) {
                if (two("rows", left)) {
                    choice(NV2A_VK_SET_SCALE, true);
                    choice(NV2A_VK_SET_AA);
                    if (alpha_test_aa_used())
                        choice(NV2A_VK_SET_ALPHA_TEST_AA);
                    choice(NV2A_VK_SET_ANISO);
                    choice(NV2A_VK_SET_VSYNC);
                    choice(NV2A_VK_SET_ASPECT);
                    ImGui::EndTable();
                }
                if (two("boxes", 0.0f)) {
                    box(NV2A_VK_SET_FULLSCREEN);
                    box(NV2A_VK_SET_WIDESCREEN);
                    ImGui::EndTable();
                }
                defaults(kBasic);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Advanced")) {
                if (two("rows", left)) {
                    choice(NV2A_VK_SET_FILTER, true);
                    choice(NV2A_VK_SET_SHARP_2D);
                    if (nv2a_vk_exact_depth_can())
                        choice(NV2A_VK_SET_EXACT_DEPTH);
                    if (nv2a_pb_exec_flip_pacing())
                        choice(NV2A_VK_SET_FLIP_INTERVAL);
                    choice(NV2A_VK_SET_PANEL);
                    ImGui::EndTable();
                }
                ImGui::Separator();
                capture_switch();
                if (nv2a_capture_on() && two("capture", left)) {
                    choice(NV2A_VK_SET_CAPTURE_FRAMES);
                    choice(NV2A_VK_SET_CAPTURE_EVERY);
                    ImGui::EndTable();
                }
                capture_status();
                defaults(kAdvanced);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Audio")) {
                nv2a_vk_audio_tab();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Rumble")) {
                nv2a_vk_rumble_tab();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        if (ImGui::IsWindowAppearing())
            ImGui::SetNavCursorVisible(true);
    }
    ImGui::End();
    if (!open)
        nv2a_vk_menu_show(0);
}

// The panel's text times this, and what is around it.
const float kLarger = 1.25f;

void padding(ImGuiStyleVar var, const ImVec2 &is)
{
    ImGui::PushStyleVar(var, ImVec2(std::round(is.x * kLarger), std::round(is.y * kLarger)));
}

}  // namespace

void nv2a_vk_menu_input(void)
{
    ImGuiIO &io = ImGui::GetIO();
    Event e[256];
    unsigned n, i;

    AcquireSRWLockExclusive(&s_lock);
    n = s_count;
    for (i = 0; i < n; i++)
        e[i] = s_events[i];
    s_count = 0;
    ReleaseSRWLockExclusive(&s_lock);
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    for (i = 0; i < n; i++) {
        switch (e[i].message) {
        case WM_KEYDOWN:
        case WM_KEYUP:
            if (key(e[i].w) != ImGuiKey_None)
                io.AddKeyEvent(key(e[i].w), e[i].message == WM_KEYDOWN);
            break;
        case WM_MOUSEWHEEL:
            io.AddMouseWheelEvent(0.0f, float(GET_WHEEL_DELTA_WPARAM(e[i].w)) / WHEEL_DELTA);
            break;
        case WM_KILLFOCUS:
            io.ClearInputKeys();
            io.ClearInputMouse();
            break;
        default:
            io.AddMousePosEvent(float(e[i].x), float(e[i].y));
            if (e[i].message != WM_MOUSEMOVE)
                io.AddMouseButtonEvent(button(e[i].message), e[i].message == WM_LBUTTONDOWN
                                       || e[i].message == WM_RBUTTONDOWN
                                       || e[i].message == WM_MBUTTONDOWN);
            break;
        }
    }
}

void nv2a_vk_menu_draw(void)
{
    const ImGuiStyle &style = ImGui::GetStyle();

    ImGui::PushFont(nullptr, std::round(style.FontSizeBase * kLarger));
    padding(ImGuiStyleVar_WindowPadding, style.WindowPadding);
    padding(ImGuiStyleVar_FramePadding, style.FramePadding);
    padding(ImGuiStyleVar_ItemSpacing, style.ItemSpacing);
    padding(ImGuiStyleVar_ItemInnerSpacing, style.ItemInnerSpacing);
    padding(ImGuiStyleVar_CellPadding, style.CellPadding);
    window();
    ImGui::PopStyleVar(5);
    ImGui::PopFont();
}

int nv2a_vk_menu_open(void) { return s_open; }

void nv2a_vk_menu_show(int on)
{
    if (s_open.exchange(on != 0) == (on != 0))
        return;
    xbox_InputSetOverlay(on);
    if (!on) {
        nv2a_vk_rumble_closed();
        return;
    }
    xbox_InputKeysClear();
    AcquireSRWLockExclusive(&s_lock);
    s_count = 0;
    s_events[s_count++] = { WM_KILLFOCUS, 0, 0, 0 };    // nothing is held
    ReleaseSRWLockExclusive(&s_lock);
}

int nv2a_vk_menu_message(unsigned message, uintptr_t w, intptr_t l)
{
    Event e = { message, WPARAM(w), int(short(LOWORD(l))), int(short(HIWORD(l))) };

    if (!s_open)
        return 0;
    switch (message) {
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) {
            nv2a_vk_menu_show(0);
            return 1;
        }
        break;
    case WM_KEYUP: case WM_MOUSEMOVE: case WM_MOUSEWHEEL: case WM_KILLFOCUS:
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP:
        break;
    default:
        return 0;
    }
    AcquireSRWLockExclusive(&s_lock);
    if (message == WM_MOUSEMOVE && s_count && s_events[s_count - 1].message == WM_MOUSEMOVE)
        s_count--;
    if (s_count < 256)
        s_events[s_count++] = e;
    ReleaseSRWLockExclusive(&s_lock);
    return message != WM_KILLFOCUS;
}

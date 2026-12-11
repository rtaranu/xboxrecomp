/*
 * The Rumble tab: the console-like rumble mapping (src/input/rumble_map.h),
 * changed live. Nothing is saved; the tab shows the environment variables
 * that give the same settings.
 */
#include "nv2a_vk_rumble.h"
#include "imgui.h"
#include <cmath>
#include <cstdio>

/* src/input/rumble_map.h */
extern "C" {
int   xbox_RumbleMapPresent(void);
int   xbox_RumbleMapOn(void);
void  xbox_RumbleMapSetOn(int on);
float xbox_RumbleMapStart(int motor);
void  xbox_RumbleMapSetStart(int motor, float percent);
float xbox_RumbleMapCurve(void);
void  xbox_RumbleMapSetCurve(float k);
void  xbox_RumbleMapDefaults(void);
void  xbox_RumbleMapLast(int motor, unsigned *in, unsigned *sent);
void  xbox_RumbleMapTry(int on, float large, float small);
}

/* Without the input layer linked in (the replay tool), an empty tab. */
#define NONE(ret, name, args, value) \
    extern "C" ret name##_none args { return value; } \
    __pragma(comment(linker, "/alternatename:" #name "=" #name "_none"))
#define NONE_V(name, args) \
    extern "C" void name##_none args {} \
    __pragma(comment(linker, "/alternatename:" #name "=" #name "_none"))
NONE(int, xbox_RumbleMapPresent, (void), 0)
NONE(int, xbox_RumbleMapOn, (void), 0)
NONE_V(xbox_RumbleMapSetOn, (int))
NONE(float, xbox_RumbleMapStart, (int), 0.0f)
NONE_V(xbox_RumbleMapSetStart, (int, float))
NONE(float, xbox_RumbleMapCurve, (void), 1.0f)
NONE_V(xbox_RumbleMapSetCurve, (float))
NONE_V(xbox_RumbleMapDefaults, (void))
NONE_V(xbox_RumbleMapLast, (int, unsigned *, unsigned *))
NONE_V(xbox_RumbleMapTry, (int, float, float))

namespace {

const char *const kMotor[2] = { "Large motor", "Small motor" };
const char *const kEnv[2] = { "RECOMP_RUMBLE_MAP_LARGE", "RECOMP_RUMBLE_MAP_SMALL" };

bool s_try;
float s_try_pct[2];

void tip(const char *text)
{
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

float item_width(void) { return ImGui::GetFontSize() * 16.0f; }

/* The large motor's curve over game values 0-50 %, for the plot. */
float curve_at(void *, int i)
{
    float start = xbox_RumbleMapStart(0), p = (float)i * 0.5f;
    if (p >= start || start <= 0.0f)
        return p;
    return start * powf(p / start, xbox_RumbleMapCurve());
}

/* Each section returns true when a setting changed. */

bool section_on(void)
{
    bool on = xbox_RumbleMapOn() != 0, changed = ImGui::Checkbox("Original Xbox feel", &on);

    if (changed)
        xbox_RumbleMapSetOn(on);
    tip("Weak rumble becomes a faint hum or a short tickle, as on an original Xbox pad, "
        "instead of a steady shake. Rumble from the original pad's start point up is "
        "unchanged. RECOMP_RUMBLE_MAP=1 turns it on at start.");
    for (int m = 0; m < 2; m++) {
        unsigned in, sent;
        xbox_RumbleMapLast(m, &in, &sent);
        ImGui::TextDisabled("%s  %s %5.1f %%  ->  pad %5.1f %%", m ? "Small" : "Large",
                            s_try ? "test" : "game", (float)in / 655.35f, (float)sent / 655.35f);
    }
    tip("Changes here apply from the game's next rumble.");
    return changed;
}

bool section_original_pad(void)
{
    bool changed = false;

    ImGui::SeparatorText("Original Xbox pad");
    for (int m = 0; m < 2; m++) {
        float v = xbox_RumbleMapStart(m);
        char label[48];
        snprintf(label, sizeof label, "%s starts at", kMotor[m]);
        ImGui::SetNextItemWidth(item_width());
        if (ImGui::SliderFloat(label, &v, 0.0f, 50.0f, "%.0f %%")) {
            xbox_RumbleMapSetStart(m, v);
            changed = true;
        }
        tip("Below this, an original pad's motor does not turn; it only hums. "
            "Game rumble below it is bent down by the curve.");
    }
    return changed;
}

bool section_your_pad(void)
{
    float k = xbox_RumbleMapCurve();
    bool changed;

    ImGui::SeparatorText("Your pad");
    ImGui::SetNextItemWidth(item_width());
    changed = ImGui::SliderFloat("Curve", &k, 1.0f, 8.0f, "%.1f");
    if (changed)
        xbox_RumbleMapSetCurve(k);
    tip("How hard weak rumble is bent down: 1 leaves it as the game sends it, higher "
        "is fainter. About 3.5 for an Xbox One or PS4 pad and newer, about 2 for a pad "
        "slow to start, such as a wired Xbox 360 pad.");
    ImGui::PlotLines("##curve", curve_at, nullptr, 101, 0, "large motor, game 0-50 %",
                     0.0f, 50.0f, ImVec2(item_width(), ImGui::GetFontSize() * 5.0f));
    return changed;
}

bool section_test(void)
{
    bool changed;

    ImGui::SeparatorText("Test on pad 1");
    changed = ImGui::Checkbox("Play these instead of the game", &s_try);
    tip("While on, pad 1 plays these values through the curve instead of the game's. "
        "Turning it off, or closing the menu, stops the pad until the game's next rumble.");
    if (!s_try)
        return changed;
    for (int m = 0; m < 2; m++) {
        ImGui::PushID(10 + m);
        ImGui::SetNextItemWidth(item_width());
        changed |= ImGui::SliderFloat(m ? "Small" : "Large", &s_try_pct[m], 0.0f, 100.0f,
                                      "%.1f %%");
        ImGui::PopID();
    }
    return changed;
}

bool section_launch(void)
{
    int on = xbox_RumbleMapOn() != 0;
    bool reset;

    if (!ImGui::CollapsingHeader("Launch settings (not saved)"))
        return false;
    ImGui::TextDisabled("RECOMP_RUMBLE_MAP=%d", on);
    ImGui::TextDisabled("RECOMP_RUMBLE_CURVE=%.1f", xbox_RumbleMapCurve());
    for (int m = 0; m < 2; m++)
        ImGui::TextDisabled("%s=%.0f", kEnv[m], xbox_RumbleMapStart(m));
    if (ImGui::Button("Copy for PowerShell")) {
        char all[320];
        snprintf(all, sizeof all,
                 "$env:RECOMP_RUMBLE_MAP=\"%d\"; $env:RECOMP_RUMBLE_CURVE=\"%.1f\"; "
                 "$env:%s=\"%.0f\"; $env:%s=\"%.0f\"",
                 on, xbox_RumbleMapCurve(),
                 kEnv[0], xbox_RumbleMapStart(0), kEnv[1], xbox_RumbleMapStart(1));
        ImGui::SetClipboardText(all);
    }
    tip("Copies these as PowerShell lines to set before the game starts.");
    ImGui::SameLine();
    reset = ImGui::Button("Reset");
    if (reset)
        xbox_RumbleMapDefaults();
    tip("Starts back to 30 % and 20 %, curve back to 3.5.");
    return reset;
}

}  // namespace

void nv2a_vk_rumble_tab(void)
{
    bool changed;

    if (!xbox_RumbleMapPresent()) {
        ImGui::TextDisabled("No pad output in this program.");
        return;
    }
    changed = section_on();
    changed |= section_original_pad();
    changed |= section_your_pad();
    changed |= section_test();
    changed |= section_launch();
    /* Only the test sends from here; the game's rumble picks up a change
     * with its next value. */
    if (changed)
        xbox_RumbleMapTry(s_try, s_try_pct[0], s_try_pct[1]);
}

void nv2a_vk_rumble_closed(void)
{
    if (!s_try)
        return;
    s_try = false;
    xbox_RumbleMapTry(0, 0.0f, 0.0f);
}

/*
 * The audio smoke test's Audio tab (nv2a_vk_audio.h). It only reads: totals,
 * the device queue and the event ring, through the xbox_Audio* calls; the
 * events it keeps are copied on the panel's thread while it is drawn.
 */
#include "nv2a_vk_audio.h"
#include "imgui.h"
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstdio>

/* src/apu/apu_stats.h, the read side */
extern "C" {
struct XboxAudioEvent { int64_t t_us; int32_t kind; int32_t value; };
int64_t     xbox_AudioNowUs(void);
int         xbox_AudioStatKinds(void);
const char *xbox_AudioStatName(int kind);
const char *xbox_AudioStatHint(int kind);
int         xbox_AudioStatCategory(int kind);
uint32_t    xbox_AudioStatTotal(int kind);
int         xbox_AudioCategories(void);
const char *xbox_AudioCategoryName(int cat);
const char *xbox_AudioCategoryHint(int cat);
int         xbox_AudioQueueMin(void);
int         xbox_AudioQueueHigh(void);
int         xbox_AudioEvents(XboxAudioEvent *out, int max, uint32_t *cursor);
void        xbox_AudioMark(void);
int         xbox_AudioEventText(const XboxAudioEvent *e, char *buf, int size);
}

/* Without the APU linked in, these stand in: no kinds, no events. */
#define NONE(ret, name, args, value) \
    extern "C" ret name##_none args { return value; } \
    __pragma(comment(linker, "/alternatename:" #name "=" #name "_none"))
NONE(int64_t, xbox_AudioNowUs, (void), 0)
NONE(int, xbox_AudioStatKinds, (void), 0)
NONE(const char *, xbox_AudioStatName, (int), "")
NONE(const char *, xbox_AudioStatHint, (int), "")
NONE(int, xbox_AudioStatCategory, (int), 0)
NONE(uint32_t, xbox_AudioStatTotal, (int), 0)
NONE(int, xbox_AudioCategories, (void), 0)
NONE(const char *, xbox_AudioCategoryName, (int), "")
NONE(const char *, xbox_AudioCategoryHint, (int), "")
NONE(int, xbox_AudioQueueMin, (void), -1)
NONE(int, xbox_AudioQueueHigh, (void), 0)
NONE(int, xbox_AudioEvents, (XboxAudioEvent *, int, uint32_t *), 0)
NONE(int, xbox_AudioEventText, (const XboxAudioEvent *, char *buf, int size),
     (size > 0 ? (buf[0] = 0) : 0))
extern "C" void xbox_AudioMark_none(void) {}
#pragma comment(linker, "/alternatename:xbox_AudioMark=xbox_AudioMark_none")
#undef NONE

namespace {

/* apu_stats.h's categories, by number */
enum { CAT_SIGNAL = 4, CAT_MARK = 5, CATS = 6 };

const ImVec4 kClean(0.45f, 0.85f, 0.45f, 1.0f);
const ImVec4 kCause(1.0f, 0.75f, 0.3f, 1.0f);
const ImVec4 kHeard(1.0f, 0.45f, 0.4f, 1.0f);

std::atomic<uint64_t> s_marked_at;              // GetTickCount64 of the last Pause
std::atomic<unsigned> s_marks;

/* The events read so far, the last HISTORY of them (panel thread). */
const unsigned HISTORY = 8192;
XboxAudioEvent s_ev[HISTORY];
unsigned s_n;                                   // read in all; s_ev[i % HISTORY]
uint32_t s_cursor;
int s_window;                                   // 0 the last minute, 1 the last mark, 2 the run

void pull(void)
{
    XboxAudioEvent got[256];
    int n;

    while ((n = xbox_AudioEvents(got, 256, &s_cursor)) > 0)
        for (int i = 0; i < n; i++)
            s_ev[s_n++ % HISTORY] = got[i];
}

const XboxAudioEvent &ev(unsigned i) { return s_ev[i % HISTORY]; }
unsigned first(void) { return s_n > HISTORY ? s_n - HISTORY : 0; }

/* the last mark's time, 0 none */
int64_t last_mark(void)
{
    for (unsigned i = s_n; i-- > first();)
        if (xbox_AudioStatCategory(ev(i).kind) == CAT_MARK)
            return ev(i).t_us;
    return 0;
}

/* The span the tab looks at: [from, to]; false, nothing to look at. */
bool span(int64_t now, int64_t *from, int64_t *to)
{
    int64_t m;

    switch (s_window) {
    case 0:
        *from = now - 60000000;
        *to = now;
        return true;
    case 1:
        if (!(m = last_mark()))
            return false;
        *from = m - 10000000;                   // what the mark's WAV holds
        *to = m + 1000000;
        return true;
    default:
        *from = s_n ? ev(first()).t_us : now;
        *to = now;
        return true;
    }
}

void tip(const char *text)
{
    if (*text && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)
        && ImGui::BeginTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

/* One row per category: clean, or how often it fired in the span. */
void verdict(int64_t from, int64_t to, bool whole)
{
    unsigned count[CATS] = {};
    int kinds = xbox_AudioStatKinds(), cats = xbox_AudioCategories();

    if (whole) {
        for (int k = 0; k < kinds; k++) {
            int c = xbox_AudioStatCategory(k);
            if (c >= 0 && c < CATS)
                count[c] += xbox_AudioStatTotal(k);
        }
    } else {
        for (unsigned i = first(); i < s_n; i++) {
            int c = xbox_AudioStatCategory(ev(i).kind);
            if (ev(i).t_us >= from && ev(i).t_us <= to && c >= 0 && c < CATS)
                count[c]++;
        }
    }
    if (!ImGui::BeginTable("verdict", 2, ImGuiTableFlags_SizingFixedFit))
        return;
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 11.0f);
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
    for (int c = 0; c < cats && c < CATS; c++) {
        if (c == CAT_MARK)
            continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(xbox_AudioCategoryName(c));
        tip(xbox_AudioCategoryHint(c));
        ImGui::TableNextColumn();
        if (!count[c])
            ImGui::TextColored(kClean, "clean");
        else
            ImGui::TextColored(c == CAT_SIGNAL ? kHeard : kCause, "%u event%s", count[c],
                               count[c] == 1 ? "" : "s");
        tip(xbox_AudioCategoryHint(c));
    }
    ImGui::EndTable();
}

/* A row per category, a tick per event, over [from, to]. */
void timeline(int64_t from, int64_t to)
{
    float em = ImGui::GetFontSize(), row = em * 0.9f, label = em * 7.0f;
    float wide = ImGui::GetContentRegionAvail().x - label;
    int cats = xbox_AudioCategories();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 at = ImGui::GetCursorScreenPos();
    ImU32 line = ImGui::GetColorU32(ImGuiCol_Separator), text = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    double per = to > from ? wide / double(to - from) : 0.0;

    if (cats > CATS)
        cats = CATS;
    if (wide < em * 4.0f || !cats)
        return;
    ImGui::Dummy(ImVec2(label + wide, row * cats + em));
    for (int c = 0; c < cats; c++) {
        float y = at.y + row * c;
        dl->AddText(ImGui::GetFont(), em * 0.75f, ImVec2(at.x, y), text, xbox_AudioCategoryName(c));
        dl->AddLine(ImVec2(at.x + label, y + row * 0.5f), ImVec2(at.x + label + wide, y + row * 0.5f),
                    line);
    }
    for (unsigned i = first(); i < s_n; i++) {
        const XboxAudioEvent &e = ev(i);
        int c = xbox_AudioStatCategory(e.kind);
        if (e.t_us < from || e.t_us > to || c < 0 || c >= cats)
            continue;
        float x = at.x + label + float((e.t_us - from) * per), y = at.y + row * c;
        ImVec4 col = c == CAT_MARK ? ImVec4(0.6f, 0.75f, 1.0f, 1.0f) : c == CAT_SIGNAL ? kHeard : kCause;
        dl->AddRectFilled(ImVec2(x - 1.0f, y + 1.0f), ImVec2(x + 1.0f, y + row - 1.0f),
                          ImGui::GetColorU32(col));
    }
    char ends[32];
    snprintf(ends, sizeof ends, "%.0f s", (to - from) / 1e6);
    dl->AddText(ImGui::GetFont(), em * 0.75f, ImVec2(at.x + label, at.y + row * cats), text, ends);
    dl->AddText(ImGui::GetFont(), em * 0.75f,
                ImVec2(at.x + label + wide - ImGui::CalcTextSize("now").x * 0.75f, at.y + row * cats),
                text, s_window == 1 ? "mark +1 s" : "now");
}

/* The latest events in the span, newest first. */
void latest(int64_t from, int64_t to, int64_t now)
{
    const int SHOWN = 10;
    int shown = 0;

    if (!ImGui::BeginTable("latest", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
        return;
    ImGui::TableSetupColumn("ago", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 4.0f);
    ImGui::TableSetupColumn("kind", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 6.5f);
    ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthStretch);
    for (unsigned i = s_n; i-- > first() && shown < SHOWN;) {
        const XboxAudioEvent &e = ev(i);
        char what[160];
        if (e.t_us < from || e.t_us > to)
            continue;
        shown++;
        xbox_AudioEventText(&e, what, sizeof what);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("%.1f s", (now - e.t_us) / 1e6);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(xbox_AudioStatName(e.kind));
        tip(xbox_AudioStatHint(e.kind));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(what);
    }
    ImGui::EndTable();
    if (!shown)
        ImGui::TextDisabled("No events.");
}

/* Every kind with its total since the start. */
void kinds(void)
{
    int n = xbox_AudioStatKinds();

    if (!ImGui::BeginTable("kinds", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
        return;
    ImGui::TableSetupColumn("kind", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 7.0f);
    ImGui::TableSetupColumn("where", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 11.0f);
    ImGui::TableSetupColumn("total", ImGuiTableColumnFlags_WidthStretch);
    for (int k = 0; k < n; k++) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(xbox_AudioStatName(k));
        tip(xbox_AudioStatHint(k));
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", xbox_AudioCategoryName(xbox_AudioStatCategory(k)));
        ImGui::TableNextColumn();
        ImGui::Text("%u", xbox_AudioStatTotal(k));
    }
    ImGui::EndTable();
}

} // namespace

void nv2a_vk_audio_mark(void)
{
    xbox_AudioMark();
    s_marks++;
    s_marked_at = GetTickCount64();
}

int nv2a_vk_audio_notice(void)
{
    uint64_t at = s_marked_at;
    return at && GetTickCount64() - at < 3000;
}

void nv2a_vk_audio_notice_draw(void)
{
    const ImGuiViewport *view = ImGui::GetMainViewport();
    float em = ImGui::GetFontSize();

    if (!nv2a_vk_audio_notice())
        return;
    ImGui::SetNextWindowPos(ImVec2(view->Size.x - em, em), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.8f);
    if (ImGui::Begin("###audio-mark", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs
                     | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing
                     | ImGuiWindowFlags_NoNav))
        ImGui::Text("Audio mark %u: the last 10 s saved", s_marks.load());
    ImGui::End();
}

void nv2a_vk_audio_tab(void)
{
    static const char *const kWindows[3] = { "Last minute", "Around the last mark", "Since start" };
    int64_t now = xbox_AudioNowUs(), from, to;

    if (!xbox_AudioStatKinds()) {
        ImGui::TextDisabled("No audio in this program, or RECOMP_AUDIO_STATS=0.");
        return;
    }
    pull();
    if (ImGui::Button("Mark now (Pause)"))
        nv2a_vk_audio_mark();
    tip("Saves the last 10 s of sound, the events, the voices and the pad input to "
        "RECOMP_AUDIO_MARK_DIR (runs/audio-marks). Press Pause in the game just after a glitch.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.0f);
    ImGui::Combo("##window", &s_window, kWindows, 3);
    if (!span(now, &from, &to)) {
        ImGui::TextDisabled("No mark yet.");
        return;
    }
    verdict(from, to, s_window == 2);
    {
        int lo = xbox_AudioQueueMin(), hi = xbox_AudioQueueHigh();
        if (lo < 0)
            ImGui::TextDisabled("Device queue: nothing played yet");
        else
            ImGui::TextDisabled("Device queue: lowest %d samples in the last second, high %d", lo, hi);
    }
    ImGui::Separator();
    timeline(from, to);
    ImGui::Separator();
    latest(from, to, now);
    if (ImGui::CollapsingHeader("Every kind, since start"))
        kinds();
}

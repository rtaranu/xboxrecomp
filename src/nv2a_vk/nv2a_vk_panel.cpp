// The performance panel (nv2a_vk_panel.h). A panel at the top right, each graph a
// frame to a pixel, the newest at the right:
//   frame       the renderer's CPU work and the GPU's, which overlap in time;
//               the line is the time most pictures take, a tick at the top a
//               hitch: of the pictures in the window, where those are timed,
//               else of the renderer's frames
//   work        the CPU's, by what it was for
//   first use   what should happen once and not in a frame
//   waits       what the renderer waited for
#include "nv2a_vk_panel.h"
#include "nv2a_vk_menu.h"
#include "nv2a_vk_audio.h"
#include "../kernel/nv2a_perf.h"
#include "imgui.h"
#include "backends/imgui_impl_vulkan.h"
#include <windows.h>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" void nv2a_vk_present_lock(int always);
extern "C" void nv2a_vk_present_unlock(int always);

namespace {

// Told apart, beside each other in a graph, by readers with any colour vision;
// for a surface as dark as kGround.
const ImU32 kBlue = IM_COL32(0x39, 0x87, 0xe5, 255), kOrange = IM_COL32(0xd9, 0x59, 0x26, 255);
const ImU32 kAqua = IM_COL32(0x19, 0x9e, 0x70, 255), kYellow = IM_COL32(0xc9, 0x85, 0x00, 255);
const ImU32 kViolet = IM_COL32(0x90, 0x85, 0xe9, 255), kMagenta = IM_COL32(0xd5, 0x51, 0x81, 255);
const ImU32 kGround = IM_COL32(0x14, 0x14, 0x14, 225), kInk = IM_COL32(0xf0, 0xf0, 0xf0, 255);
const ImU32 kDim = IM_COL32(0xa0, 0xa0, 0xa0, 255), kLine = IM_COL32(255, 255, 255, 80);

std::atomic<int> s_mode{ -1 };
std::atomic<bool> s_fresh;          // the numbers are another mode's
ImGuiContext *s_ctx;
Nv2aPerfFrame s_f[NV2A_PERF_KEPT];
uint32_t s_n;
Nv2aPerfStats s_now, s_ten;         // over two seconds and ten, for twice a second
Nv2aPerfFrame s_worst;              // the most first-use work of the ten
ULONGLONG s_summed;
LARGE_INTEGER s_last;

void set_mode(int mode)
{
    s_mode = mode;
    s_fresh = true;
    nv2a_perf_set(mode != NV2A_VK_PANEL_OFF);
}

float once(const Nv2aPerfFrame &f)
{
    return f.phase[NV2A_PERF_PIPELINES] + f.phase[NV2A_PERF_NEW_TEXTURES];
}

float cpu(const Nv2aPerfFrame &f)
{
    return f.phase[NV2A_PERF_WORK] + once(f) + f.phase[NV2A_PERF_BACK];
}

double cpu(const Nv2aPerfStats &s)
{
    return s.phase[NV2A_PERF_WORK] + s.phase[NV2A_PERF_PIPELINES]
         + s.phase[NV2A_PERF_NEW_TEXTURES] + s.phase[NV2A_PERF_BACK];
}

void read()
{
    ULONGLONG now = GetTickCount64();

    if (s_fresh.exchange(false))
        s_summed = 0;
    s_n = nv2a_perf_frames(s_f, NV2A_PERF_KEPT);
    if (s_summed && now - s_summed < nv2a_vk_panel_ms())
        return;
    nv2a_perf_sum(s_f, s_n, 2000.0, &s_now);
    nv2a_perf_sum(s_f, s_n, 10000.0, &s_ten);
    if (!s_now.frames)
        return;
    s_summed = now;
    s_worst = Nv2aPerfFrame();
    for (uint32_t i = s_n - s_ten.frames; i < s_n; i++)
        if (once(s_f[i]) > once(s_worst))
            s_worst = s_f[i];
}

// Between pictures: those in the window, if the presenter says.
Nv2aPerfPace pace()
{
    const Nv2aPerfStats &s = s_now;

    if (s.shown.n)
        return s.shown;
    Nv2aPerfPace p = { s.frames, s.avg, s.lo, s.hi, s.jitter, s.target, s.hitches };
    return p;
}

// What keeps frames from coming faster. A held flip has time to spare.
const char *limit()
{
    const double *p = s_now.phase;

    if (p[NV2A_PERF_HOLD] > s_now.avg * 0.05)  return "pacing";
    if (p[NV2A_PERF_GPU] > s_now.avg * 0.1)    return "GPU";
    if (p[NV2A_PERF_TITLE] > s_now.avg * 0.1)  return "title";
    return "renderer";
}

struct Series {
    const char *name;
    ImU32 color;
    double ms;                          // written beside the name
};

typedef void (*Values)(const Nv2aPerfFrame &f, float out[4]);

struct Panel {
    ImDrawList *dl;
    float em, x, y, w;

    float width(const char *t) const { return ImGui::CalcTextSize(t).x; }

    void text(float at, ImU32 color, const char *t) const
    {
        dl->AddText(ImVec2(std::round(at), std::round(y)), color, t);
    }

    void right(ImU32 color, const char *t) const { text(x + w - width(t), color, t); }

    void key(const Series *s, int n)    // two to a row
    {
        float square = std::round(em * 0.55f);

        for (int k = 0; k < n; k++) {
            float left = std::round(x + (k & 1 ? w / 2.0f : 0.0f));
            float top = std::round(y + (em - square) / 2.0f);
            char t[40];

            snprintf(t, sizeof t, "%s %.2f", s[k].name, s[k].ms);
            dl->AddRectFilled(ImVec2(left, top), ImVec2(left + square, top + square), s[k].color);
            text(left + square + em * 0.3f, kInk, t);
            if ((k & 1) || k == n - 1)
                y += em * 1.25f;
        }
        y += em * 0.3f;
    }

    // Up to `top` ms high; a bar that is higher fills it.
    void graph(const char *name, const char *note, const Series *s, int n, Values values,
               double top, double target)
    {
        char t[16];
        float h = std::round(em * 4.5f), x0 = std::round(x), y0, left;
        uint32_t bars = uint32_t(w), count;

        text(x, kInk, name);
        right(kDim, note);
        y += em * 1.25f;
        y0 = std::round(y);
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + float(bars), y0 + h), IM_COL32(0, 0, 0, 120));
        count = s_n < bars ? s_n : bars;
        left = x0 + float(bars - count);
        for (uint32_t i = 0; i < count; i++) {
            const Nv2aPerfFrame &f = s_f[s_n - count + i];
            float v[4] = {}, sum = 0.0f, base = y0 + h, high = 0.0f, scale, at = left + float(i);

            values(f, v);
            for (int k = 0; k < n; k++)
                sum += v[k];
            scale = h / float(sum > top ? sum : top);
            for (int k = 0; k < n; k++) {
                float from = base - std::round(high * scale), to;

                high += v[k];
                to = base - std::round(high * scale);
                if (to < from)
                    dl->AddRectFilled(ImVec2(at, to), ImVec2(at + 1.0f, from), s[k].color);
            }
            if (target > 0.0 && (s_now.shown.n ? f.shown : f.ms) >= target * 1.5)
                dl->AddRectFilled(ImVec2(at - 1.0f, y0), ImVec2(at + 1.0f, y0 + 4.0f), kInk);
        }
        if (target > 0.0 && target < top) {
            float line = std::round(y0 + h - float(target / top) * h);

            dl->AddRectFilled(ImVec2(x0, line), ImVec2(x0 + float(bars), line + 1.0f), kLine);
        }
        snprintf(t, sizeof t, "%.0f ms", top);
        dl->AddText(ImVec2(x0 + em * 0.3f, y0 + em * 0.1f), kDim, t);
        y += h + em * 0.35f;
        key(s, n);
    }
};

void frame_values(const Nv2aPerfFrame &f, float out[4])
{
    out[0] = cpu(f);
    out[1] = f.gpu > 0.0f ? f.gpu : 0.0f;
}

void work_values(const Nv2aPerfFrame &f, float out[4])
{
    float all = 0.0f;

    for (int k = 0; k < NV2A_PERF_PARTS; k++)
        all += float(f.part[k]);
    for (int k = 0; k < NV2A_PERF_PARTS; k++)
        out[k] = all > 0.0f ? f.phase[NV2A_PERF_WORK] * float(f.part[k]) / all : 0.0f;
    if (!(all > 0.0f))                  // too short to be seen
        out[NV2A_PERF_COMMANDS] = f.phase[NV2A_PERF_WORK];
}

void once_values(const Nv2aPerfFrame &f, float out[4])
{
    out[0] = f.phase[NV2A_PERF_PIPELINES];
    out[1] = f.phase[NV2A_PERF_NEW_TEXTURES];
}

void wait_values(const Nv2aPerfFrame &f, float out[4])
{
    out[0] = f.phase[NV2A_PERF_TITLE];
    out[1] = f.phase[NV2A_PERF_HOLD];
    out[2] = f.phase[NV2A_PERF_GPU];
    out[3] = f.phase[NV2A_PERF_BACK];
}

void graphs(Panel &p, int mode)
{
    const Nv2aPerfStats &s = s_now;
    const Nv2aPerfPace at = pace();
    const double vblank = nv2a_perf_vblank_ms();
    const double frame = at.target > vblank ? at.target : vblank;
    char t[96];
    Series a[2] = { { "CPU", kBlue, cpu(s) }, { "GPU", kOrange, s.gpu } };

    snprintf(t, sizeof t, "%.1f fps  %.2f ms", 1000.0 / at.avg, at.avg);
    p.text(p.x, kInk, t);
    snprintf(t, sizeof t, "limit: %s", limit());
    p.right(kInk, t);
    p.y += p.em * 1.25f;
    snprintf(t, sizeof t, "%.1f to %.1f ms  jitter %.1f", at.lo, at.hi, at.jitter);
    p.text(p.x, kDim, t);
    if (s.skipped)
        snprintf(t, sizeof t, "hitches %u +%u", at.hitches, s.skipped);
    else
        snprintf(t, sizeof t, "hitches %u", at.hitches);
    p.right(at.hitches || s.skipped ? kInk : kDim, t);
    p.y += p.em * 1.7f;

    p.graph("FRAME", s.gpu_frames ? "" : "no GPU time", a, 2, frame_values, frame * 2.0, at.target);
    if (mode < NV2A_VK_PANEL_FULL)
        return;

    Series work[4] = { { "commands", kAqua, s.part[NV2A_PERF_COMMANDS] },
                       { "draws", kYellow, s.part[NV2A_PERF_DRAWS] },
                       { "vertices", kViolet, s.part[NV2A_PERF_VERTICES] },
                       { "textures", kMagenta, s.part[NV2A_PERF_TEXTURES] } };
    snprintf(t, sizeof t, "%.2f ms", s.phase[NV2A_PERF_WORK]);
    p.graph("WORK", t, work, 4, work_values, frame, 0.0);

    Series first[2] = { { "pipelines", kYellow, s_worst.phase[NV2A_PERF_PIPELINES] },
                        { "textures", kMagenta, s_worst.phase[NV2A_PERF_NEW_TEXTURES] } };
    if (s_ten.once_frames)
        snprintf(t, sizeof t, "worst of 10 s, %u over 1 ms", s_ten.once_frames);
    else
        snprintf(t, sizeof t, "worst of 10 s");
    p.graph("FIRST USE", t, first, 2, once_values, frame, 0.0);

    Series wait[4] = { { "title", kYellow, s.phase[NV2A_PERF_TITLE] },
                       { "hold", kViolet, s.phase[NV2A_PERF_HOLD] },
                       { "GPU", kOrange, s.phase[NV2A_PERF_GPU] },
                       { "copy", kAqua, s.phase[NV2A_PERF_BACK] } };
    snprintf(t, sizeof t, "%.2f ms", wait[0].ms + wait[1].ms + wait[2].ms + wait[3].ms);
    p.graph("WAITS", t, wait, 4, wait_values, frame * 2.0, 0.0);
}

// Windows' own, else ImGui's.
void font()
{
    char path[MAX_PATH + 24];
    UINT n = GetWindowsDirectoryA(path, MAX_PATH);

    if (!n || n >= MAX_PATH)
        return;
    strcpy(path + n, "/Fonts/segoeui.ttf");
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES)
        ImGui::GetIO().Fonts->AddFontFromFileTTF(path);
}

void panel(float w, int mode)
{
    char t[128];
    Panel p;
    float pad, high, wide;
    ImDrawListSplitter split;

    p.dl = ImGui::GetForegroundDrawList();
    p.em = ImGui::GetFontSize();
    pad = std::round(p.em * 0.6f);
    p.w = std::round(p.em * 24.0f);
    if (!s_now.frames) {
        snprintf(t, sizeof t, "measuring");
    } else if (mode == NV2A_VK_PANEL_LINE) {
        const Nv2aPerfPace at = pace();

        snprintf(t, sizeof t, "%.1f fps  %.2f ms  CPU %.2f  GPU %.2f  jitter %.1f  limit: %s",
                 1000.0 / at.avg, at.avg, cpu(s_now), s_now.gpu, at.jitter, limit());
    } else {
        t[0] = 0;
    }
    if (t[0])
        p.w = std::round(p.width(t));
    wide = p.w + 2.0f * pad;
    p.x = std::round(w - wide - pad) + pad;
    p.y = 2.0f * pad;
    split.Split(p.dl, 2);               // the ground goes under what decides its height
    split.SetCurrentChannel(p.dl, 1);
    if (t[0]) {
        p.text(p.x, kInk, t);
        p.y += p.em;
    } else {
        graphs(p, mode);
        p.y -= p.em * 0.4f;
    }
    high = p.y + pad;
    split.SetCurrentChannel(p.dl, 0);
    p.dl->AddRectFilled(ImVec2(p.x - pad, pad), ImVec2(p.x + p.w + pad, high), kGround, 4.0f);
    split.Merge(p.dl);
}

PFN_vkVoidFunction entry(const char *name, void *instance)
{
    return vkGetInstanceProcAddr(static_cast<VkInstance>(instance), name);
}

bool start(const Nv2aVkPanel &p)
{
    ImGui_ImplVulkan_InitInfo info = {};
    VkPipelineRenderingCreateInfo &r = info.PipelineInfoMain.PipelineRenderingCreateInfo;

    if (!ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, entry, p.instance))
        return false;
    info.ApiVersion = VK_API_VERSION_1_3;
    info.Instance = p.instance;
    info.PhysicalDevice = p.phys;
    info.Device = p.dev;
    info.QueueFamily = p.family;
    info.Queue = p.queue;
    info.DescriptorPoolSize = 2 * IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
    info.MinImageCount = 2;
    info.ImageCount = p.in_flight > 2 ? p.in_flight : 2;
    info.UseDynamicRendering = true;
    r.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    r.colorAttachmentCount = 1;
    r.pColorAttachmentFormats = &p.format;
    return ImGui_ImplVulkan_Init(&info);
}

void draw(ImDrawData *data, VkCommandBuffer cmd)
{
    bool glyphs = false;

    for (const ImTextureData *tex : *data->Textures)
        glyphs |= tex->Status != ImTextureStatus_OK;
    if (glyphs)                         // it submits
        nv2a_vk_present_lock(1);
    ImGui_ImplVulkan_RenderDrawData(data, cmd);
    if (glyphs)
        nv2a_vk_present_unlock(1);
}

}  // namespace

unsigned nv2a_vk_panel_ms(void)
{
    static unsigned ms;

    if (!ms) {
        const char *e = getenv("RECOMP_NV2A_VK_PANEL_MS");

        ms = e && atoi(e) > 0 ? (unsigned)atoi(e) : 500u;
    }
    return ms;
}

int nv2a_vk_panel_mode(void)
{
    if (s_mode < 0) {
        static const char *const names[NV2A_VK_PANEL_MODES] = { "off", "line", "graph", "full" };
        const char *e = getenv("RECOMP_NV2A_VK_PANEL");
        int mode = 0, unset = -1;

        while (e && *e && mode < NV2A_VK_PANEL_MODES && strcmp(e, names[mode]))
            mode++;
        if (mode == NV2A_VK_PANEL_MODES) {
            fprintf(stderr, "[NV2A-VK] no panel %s: off, line, graph or full\n", e);
            mode = NV2A_VK_PANEL_OFF;
        }
        if (s_mode.compare_exchange_strong(unset, mode))
            set_mode(mode);
    }
    return s_mode;
}

void nv2a_vk_panel_set(int mode)
{
    if (mode >= NV2A_VK_PANEL_OFF && mode < NV2A_VK_PANEL_MODES && mode != nv2a_vk_panel_mode())
        set_mode(mode);
}

void nv2a_vk_panel_next(void) { set_mode((nv2a_vk_panel_mode() + 1) % NV2A_VK_PANEL_MODES); }

void nv2a_vk_panel_draw(const Nv2aVkPanel *p, VkCommandBuffer cmd, uint32_t w, uint32_t h)
{
    ImGuiContext *was = ImGui::GetCurrentContext();     // a title's renderer may have its own
    int mode = nv2a_vk_panel_mode(), menu = nv2a_vk_menu_open();
    int notice = nv2a_vk_audio_notice();
    LARGE_INTEGER now, hz;
    float size;

    if ((mode == NV2A_VK_PANEL_OFF && !menu && !notice) || !w || !h)
        return;
    if (!s_ctx) {
        s_ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(s_ctx);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().LogFilename = nullptr;
        font();
        if (!start(*p)) {
            fprintf(stderr, "  [PERF] the panel cannot be drawn\n");
            ImGui::DestroyContext(s_ctx);
            s_ctx = nullptr;
            ImGui::SetCurrentContext(was);
            if (mode != NV2A_VK_PANEL_OFF)
                set_mode(NV2A_VK_PANEL_OFF);
            return;
        }
    }
    ImGui::SetCurrentContext(s_ctx);
    if (mode != NV2A_VK_PANEL_OFF)
        read();
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&now);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(w), float(h));
    io.DeltaTime = float(double(now.QuadPart - s_last.QuadPart) / double(hz.QuadPart));
    if (!s_last.QuadPart || !(io.DeltaTime > 0.0f))
        io.DeltaTime = 1.0f / 60.0f;
    s_last = now;
    size = std::round(float(h) / 100.0f);       // the same in a window and on a whole screen
    ImGui::GetStyle().FontSizeBase = size < 14.0f ? 14.0f : size > 24.0f ? 24.0f : size;
    ImGui_ImplVulkan_NewFrame();
    if (menu)
        nv2a_vk_menu_input();
    ImGui::NewFrame();
    if (menu)
        nv2a_vk_menu_draw();
    if (mode != NV2A_VK_PANEL_OFF)
        panel(float(w), mode);
    if (notice)
        nv2a_vk_audio_notice_draw();
    ImGui::Render();
    draw(ImGui::GetDrawData(), cmd);
    ImGui::SetCurrentContext(was);
}

void nv2a_vk_panel_stop(void)
{
    ImGuiContext *was = ImGui::GetCurrentContext();

    if (!s_ctx)
        return;
    ImGui::SetCurrentContext(s_ctx);
    ImGui_ImplVulkan_Shutdown();
    ImGui::DestroyContext(s_ctx);
    ImGui::SetCurrentContext(was == s_ctx ? nullptr : was);
    s_ctx = nullptr;
}

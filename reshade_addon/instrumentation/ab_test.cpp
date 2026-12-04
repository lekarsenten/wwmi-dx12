#include <imgui.h>
#include "ab_test.h"
#include "../addon/addon.h"
#include "../core/utils.h"
#include "../core/log.h"
#include "../ui/overlay.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <share.h>
#include <string>
#include <vector>

namespace AbTest {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int kBlockFrames = 15;
constexpr int kBlocks = 4;
constexpr bool kOrder[kBlocks] = { true, false, false, true };
constexpr auto kEvery = std::chrono::seconds(30);
constexpr double kHitch = 3.0; // a frame over this many times its block's median is left out, with its work

struct Option {
    AbMeter::Test meter;
    std::string label;
    bool* value;
};

struct Frame {
    double ms;
    double work_ms;
};

struct Side {
    double frame_ms = 0;
    double work_ms = 0;
    int frames = 0;
};

struct Running {
    unsigned n = 0;
    double mean = 0;
    double m2 = 0;
    void Add(double x)
    {
        ++n;
        const double d = x - mean;
        mean += d / n;
        m2 += d * (x - mean);
    }
    double StdErr() const { return n > 1 ? std::sqrt(m2 / (n - 1) / n) : 0.0; }
};

std::vector<Option> g_options;
bool g_enabled = false;
int g_selected = 0;
int g_running_for = -1; // the option the running statistics belong to
int g_block = -1; // -1: between cycles
int g_frame_in_block = 0;
bool g_saved = false;
std::vector<Frame> g_frames[kBlocks];
Clock::time_point g_last_frame{};
Clock::time_point g_next_cycle{};
Running g_fps_diff;
Running g_work_diff;
std::string g_last_line = "no cycle yet";
std::wstring g_file; // <data_dir>\logs\abtest_<when B24 was switched on>.txt; empty while B24 is off
std::string g_pending; // this cycle's lines, appended to the file when the cycle ends

void Note(const std::string& line)
{
    g_pending += "[" + TextStamp() + "] " + line + "\r\n";
}

void NameFile()
{
    const std::wstring dir = g_addon.LogsDir();
    if (dir.empty()) return;
    g_file = dir + L"\\abtest_" + FileStamp() + L".txt";
}

void Flush()
{
    if (g_pending.empty()) return;
    if (g_file.empty()) NameFile();
    if (g_file.empty()) return;
    if (FILE* f = _wfsopen(g_file.c_str(), L"ab", _SH_DENYNO)) {
        std::fwrite(g_pending.data(), 1, g_pending.size(), f);
        std::fclose(f);
    }
    g_pending.clear();
}

void NoteBlocks()
{
    for (int k = 0; k < kBlocks; ++k) {
        std::string ms;
        for (const Frame& f : g_frames[k]) {
            char b[40];
            std::snprintf(b, sizeof b, " %.2f/%.3f", f.ms, f.work_ms);
            ms += b;
        }
        Note(std::string("  block ") + std::to_string(k + 1) + (kOrder[k] ? " on " : " off") + ", frame ms/work ms:" + ms);
    }
}

Side SideOf(int a, int b)
{
    Side s;
    for (int k : { a, b }) {
        std::vector<double> ms;
        for (const Frame& f : g_frames[k]) ms.push_back(f.ms);
        if (ms.empty()) continue;
        std::nth_element(ms.begin(), ms.begin() + ms.size() / 2, ms.end());
        const double cut = ms[ms.size() / 2] * kHitch;
        for (const Frame& f : g_frames[k]) {
            if (f.ms > cut) continue;
            s.frame_ms += f.ms;
            s.work_ms += f.work_ms;
            ++s.frames;
        }
    }
    if (s.frames) {
        s.frame_ms /= s.frames;
        s.work_ms /= s.frames;
    }
    return s;
}

void StopCycle(Clock::time_point now, const char* why = nullptr)
{
    if (why && g_block >= 0) {
        Note(std::string("cycle cancelled: ") + why);
        Flush();
    }
    if (g_block >= 0 && g_running_for >= 0 && g_running_for < (int)g_options.size())
        *g_options[g_running_for].value = g_saved;
    AbMeter::g_active.store(AbMeter::kNone, std::memory_order_relaxed);
    g_block = -1;
    g_next_cycle = now + kEvery;
}

void FinishCycle(Clock::time_point now)
{
    const Option& o = g_options[g_running_for];
    const Side on = SideOf(0, 3);
    const Side off = SideOf(1, 2);
    StopCycle(now);
    NoteBlocks();
    if (!on.frames || !off.frames || on.frame_ms <= 0 || off.frame_ms <= 0) {
        Note("cycle left out: no frames kept on one side");
        Flush();
        return;
    }
    const double fps_on = 1000.0 / on.frame_ms;
    const double fps_off = 1000.0 / off.frame_ms;
    g_fps_diff.Add(fps_on - fps_off);
    g_work_diff.Add(on.work_ms - off.work_ms);
    char line[512];
    if (o.meter != AbMeter::kNone)
        std::snprintf(line, sizeof line,
            "%s, cycle %u: on %.1f FPS, work %.3f ms | off %.1f FPS, work %.3f ms | over %u cycles, on minus off: "
            "%+.2f FPS +-%.2f, work %+.3f ms +-%.3f a frame",
            o.label.c_str(), g_fps_diff.n, fps_on, on.work_ms, fps_off, off.work_ms, g_fps_diff.n, g_fps_diff.mean,
            g_fps_diff.StdErr(), g_work_diff.mean, g_work_diff.StdErr());
    else
        std::snprintf(line, sizeof line,
            "%s, cycle %u: on %.1f FPS | off %.1f FPS | over %u cycles, on minus off: %+.2f FPS +-%.2f",
            o.label.c_str(), g_fps_diff.n, fps_on, fps_off, g_fps_diff.n, g_fps_diff.mean, g_fps_diff.StdErr());
    g_last_line = line;
    logger::write("ABTEST %s", line);
    Note(line);
    Flush();
}

} // namespace

void Register(AbMeter::Test meter, const char* label, bool* option)
{
    for (const Option& o : g_options)
        if (o.value == option) return;
    g_options.push_back({ meter, label, option });
}

void OnFrame(bool paused)
{
    const Clock::time_point now = Clock::now();
    const double frame_ms = g_last_frame.time_since_epoch().count()
        ? std::chrono::duration<double, std::milli>(now - g_last_frame).count()
        : 0.0;
    g_last_frame = now;
    const double work_ms = AbMeter::g_ns.exchange(0, std::memory_order_relaxed) / 1e6;
    const bool wanted = g_enabled && g_selected >= 0 && g_selected < (int)g_options.size();
    if (g_block >= 0) {
        if (!wanted || paused || g_selected != g_running_for) {
            StopCycle(now, !g_enabled ? "B24 switched off" : paused ? "a Num5 report started" : "another option picked");
            if (!g_enabled) g_file.clear();
            return;
        }
        if (g_frame_in_block > 0) g_frames[g_block].push_back({ frame_ms, work_ms });
        if (++g_frame_in_block < kBlockFrames) return;
        if (++g_block == kBlocks) {
            FinishCycle(now);
            return;
        }
        *g_options[g_running_for].value = kOrder[g_block];
        g_frame_in_block = 0;
        return;
    }
    if (!g_enabled) {
        g_file.clear();
        g_pending.clear();
    }
    if (!wanted || paused || now < g_next_cycle) return;
    if (g_running_for != g_selected || g_file.empty()) {
        g_fps_diff = {};
        g_work_diff = {};
        g_last_line = "no cycle yet";
        g_running_for = g_selected;
        if (g_file.empty()) NameFile();
        const Option& n = g_options[g_running_for];
        Note("option: " + n.label + (n.meter != AbMeter::kNone ? " (FPS and metered work)" : " (FPS)") +
            "; every 30 s 4 blocks of 15 frames, on, off, off, on; a block's first frame and frames over 3x its "
            "median left out; totals start here");
    }
    Option& o = g_options[g_running_for];
    g_saved = *o.value;
    for (auto& b : g_frames) b.clear();
    g_block = 0;
    g_frame_in_block = 0;
    *o.value = kOrder[0];
    AbMeter::g_active.store(o.meter, std::memory_order_relaxed);
}

void DrawControls(const char* id)
{
    NCheckbox(id, "Every 30 s, A/B the option below for 4 x 15 frames (on, off, off, on) and report the difference",
        &g_enabled);
    for (int i = 0; i < (int)g_options.size(); ++i)
        if (ImGui::Selectable(g_options[i].label.c_str(), g_selected == i)) g_selected = i;
    ImGui::TextWrapped("%s", g_last_line.c_str());
}

} // namespace AbTest

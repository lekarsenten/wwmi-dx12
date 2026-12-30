// overlay.cpp -- see overlay.h. The frame, the MASTER section, the id-carrying controls and the dock.
#include <imgui.h>
#include "overlay.h"
#include "panel_registry.h"
#include "../instrumentation/diag_gate.h"
#include "../addon/addon.h"
#include "../addon/settings.h"
#include "../mods/mod_registry.h"
#include "../present/present_toggles.h"
#include "../textures/tex_toggles.h"
#include "../build_stamp.h"
#include "../textures/tex_place.h"
#include "../textures/tex_lod.h" // TexLodCache::SetResemblance (A13), SetCache (A14)
#include "../textures/tex_crawl.h" // the gallery crawl (A15)
#include "../textures/tex_ref_take.h" // the reference take (A21)
#include "../textures/tex_gc.h" // the video memory reading under A19
#include "../hooks/stamp_ledger.h" // SetAddonDisabled (A1)
#include "../migoto/port_toggles.h" // g_buffers_in_vram
#include "../shapekeys/sk_toggles.h" // g_sk_toggles.game_batches (A22)
#include "../migoto/port_api.h"
#include "../core/utils.h"
#include "../core/log.h"
#include "../instrumentation/watchdogs.h" // DredArmed (A2)
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
#include "../mods/mod_set.h"
#include "../draw/draw_sectex.h"
#include "../rabbitfx/weather_follow.h"

using namespace reshade::api;

OverlayPanel g_overlay;

static void IdLabel(char* buf, size_t n, const char* id, const char* label)
{
    static std::unordered_map<std::string, std::string> s_seen; // id -> first label that claimed it
    static std::set<std::string> s_reported;
    auto it = s_seen.find(id);
    if (it == s_seen.end())
        s_seen.emplace(id, label ? label : "");
    else if (it->second != (label ? label : "") && s_reported.insert(id).second)
        logger::write("OVERLAY WARNING: duplicate control id '%s' -- \"%s\" and \"%s\". "
                      "Referring to it by id is now ambiguous.",
            id, it->second.c_str(), label ? label : "");
    snprintf(buf, n, "%s. %s", id, label);
}
bool NCheckbox(const char* id, const char* label, bool* v)
{
    char buf[352];
    IdLabel(buf, sizeof(buf), id, label);
    ImGui::BeginGroup();
    ImGui::PushID(id);
    bool changed = ImGui::Checkbox("##v", v);
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(buf);
    ImGui::PopTextWrapPos();
    if (ImGui::IsItemClicked()) {
        *v = !*v;
        changed = true;
    }
    ImGui::PopID();
    ImGui::EndGroup();
    return changed;
}
bool NButton(const char* id, const char* label)
{
    char buf[352];
    IdLabel(buf, sizeof(buf), id, label);
    ImGui::BeginGroup();
    const bool pressed = ImGui::Button(id);
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(label);
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    return pressed;
}
bool NSliderInt(const char* id, const char* label, int* v, int lo, int hi, const char* fmt, bool label_inside)
{
    char buf[352];
    IdLabel(buf, sizeof(buf), id, label);
    std::string inside;
    if (label_inside) {
        for (const char* c = buf; *c; ++c) inside += (*c == '%') ? std::string("%%") : std::string(1, *c);
        inside += ": ";
        inside += fmt;
    }
    ImGui::BeginGroup();
    if (!label_inside) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(buf);
        ImGui::PopTextWrapPos();
    }
    ImGui::PushID(id);
    const bool changed = ImGui::SliderInt("##v", v, lo, hi, label_inside ? inside.c_str() : fmt);
    ImGui::PopID();
    ImGui::EndGroup();
    return changed;
}
bool NSliderFloat(const char* id, const char* label, float* v, float lo, float hi, const char* fmt)
{
    char buf[352];
    IdLabel(buf, sizeof(buf), id, label);
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(buf);
    ImGui::PopTextWrapPos();
    ImGui::PushID(id);
    const bool changed = ImGui::SliderFloat("##v", v, lo, hi, fmt);
    ImGui::PopID();
    ImGui::EndGroup();
    return changed;
}
void NHint(const char* text)
{
    if (!ImGui::BeginItemTooltip()) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}
bool NInputInt(const char* id, const char* label, int* v)
{
    char buf[352];
    IdLabel(buf, sizeof(buf), id, label);
    return ImGui::InputInt(buf, v);
}
bool NInputText(const char* id, const char* label, char* v, size_t n, ImGuiInputTextFlags f)
{
    char buf[352];
    IdLabel(buf, sizeof(buf), id, label);
    return ImGui::InputText(buf, v, n, f);
}

struct OverlayWrapScope {
    OverlayWrapScope() { ImGui::PushTextWrapPos(0.0f); }
    ~OverlayWrapScope() { ImGui::PopTextWrapPos(); }
};

static const char kRtBlockedText[] = "Ray tracing is not supported: mods are off.\n"
                                     "Turn ray tracing off in the game's graphics settings and restart.";

static const char kFaultedText[] = "The addon hit an error: mods are off until restart.\n"
                                   "Please report it with wwmi_dx12_crash.log from the game's Win64 folder.";

const char* OverlayPanel::StoppedText()
{
    return g_addon.faulted ? kFaultedText : kRtBlockedText;
}

namespace {

constexpr ImGuiID kPanelSplitNode = 0x57570D01;
constexpr ImGuiID kPanelNode = 0x57570D02;
constexpr const char* kPanelWindow = "WWMI-DX12###wwmi-dx12-panel";
constexpr const char* kPanelSettings = "[Window][###wwmi-dx12-panel]";

std::vector<std::string> ConfigLines(const char* section, const char* key)
{
    size_t size = 0;
    if (!reshade::get_config_value(nullptr, section, key, nullptr, &size) || size < 2) return {};
    std::string value(size, '\0');
    if (!reshade::get_config_value(nullptr, section, key, value.data(), &size)) return {};
    value.resize(size < value.size() ? size : value.size());
    std::vector<std::string> out;
    for (size_t at = 0; at < value.size();) {
        size_t end = value.find('\0', at);
        if (end == std::string::npos) end = value.size();
        if (end > at) out.emplace_back(value, at, end - at);
        at = end + 1;
    }
    return out;
}

void SetConfigLines(const char* section, const char* key, const std::vector<std::string>& lines)
{
    std::string joined;
    for (const std::string& l : lines) {
        joined += l;
        joined += '\0';
    }
    reshade::set_config_value(nullptr, section, key, joined.c_str(), joined.size());
}

struct DockLine {
    size_t index = 0;
    unsigned id = 0;
    unsigned parent = 0;
    int w = 0;
    int h = 0;
    bool central = false;
    bool split_x = false;

    bool Read(const std::string& s, size_t i)
    {
        const char* p = s.c_str();
        while (*p == ' ') ++p;
        if (strncmp(p, "DockNode", 8) != 0 && strncmp(p, "DockSpace", 9) != 0) return false;
        index = i;
        if (const char* f = strstr(p, " ID=0x")) sscanf_s(f, " ID=0x%X", &id);
        if (const char* f = strstr(p, "Parent=0x")) sscanf_s(f, "Parent=0x%X", &parent);
        if (const char* f = strstr(p, "SizeRef=")) sscanf_s(f, "SizeRef=%d,%d", &w, &h);
        central = strstr(p, "CentralNode=1") != nullptr;
        split_x = strstr(p, "Split=X") != nullptr;
        return id != 0;
    }
};

const DockLine* FindDock(const std::vector<DockLine>& nodes, unsigned id)
{
    for (const DockLine& d : nodes)
        if (d.id == id) return &d;
    return nullptr;
}

std::string ReplaceField(std::string line, const char* field, const std::string& value)
{
    const size_t at = line.find(field);
    if (at == std::string::npos) return line;
    size_t end = line.find(' ', at);
    if (end == std::string::npos) end = line.size();
    return line.replace(at, end - at, std::string(field) + value);
}

unsigned WindowDockNode(const std::vector<std::string>& windows, const char* header)
{
    unsigned node = 0;
    for (size_t i = 0; i < windows.size(); ++i) {
        if (windows[i] != header) continue;
        for (size_t j = i + 1; j < windows.size() && windows[j].rfind("[Window][", 0) != 0; ++j)
            sscanf_s(windows[j].c_str(), "DockId=0x%X", &node);
    }
    return node;
}

void PointPanelAt(std::vector<std::string>& windows, unsigned node)
{
    char dock[48];
    std::snprintf(dock, sizeof dock, "DockId=0x%08X,0", node);
    for (size_t i = 0; i < windows.size(); ++i) {
        if (windows[i] != kPanelSettings) continue;
        size_t j = i + 1;
        for (; j < windows.size() && windows[j].rfind("[Window][", 0) != 0; ++j)
            if (windows[j].rfind("DockId=", 0) == 0) {
                windows[j] = dock;
                return;
            }
        windows.insert(windows.begin() + j, dock);
        return;
    }
    windows.push_back(kPanelSettings);
    windows.push_back("Collapsed=0");
    windows.push_back(dock);
}

const char* SplitBesideReShade(std::vector<std::string>& docking, unsigned home_node)
{
    if (docking.empty() || docking[0] != "[Docking][Data]") return "no saved docking";
    std::vector<DockLine> nodes;
    for (size_t i = 0; i < docking.size(); ++i) {
        DockLine d;
        if (d.Read(docking[i], i)) nodes.push_back(d);
    }
    if (FindDock(nodes, kPanelNode)) return nullptr;
    const DockLine* home = FindDock(nodes, home_node);
    const DockLine* central = nullptr;
    for (const DockLine& d : nodes)
        if (d.central) central = &d;
    if (!home || !central || !central->parent || home->parent != central->parent)
        return "ReShade's tabs are not beside the free area";
    const DockLine* split = FindDock(nodes, central->parent);
    if (!split || !split->split_x) return "ReShade's tabs are not left or right of the free area";
    const int panel_w = home->w;
    const int rest_w = central->w - panel_w;
    if (panel_w < 100 || rest_w < 200) return "the free area is too narrow";
    std::string rest =
        ReplaceField(docking[central->index], "SizeRef=", std::to_string(rest_w) + "," + std::to_string(central->h));
    char parent[16];
    std::snprintf(parent, sizeof parent, "0x%08X", kPanelSplitNode);
    rest = ReplaceField(rest, "Parent=", parent);
    char outer[160];
    std::snprintf(outer, sizeof outer, "  DockNode  ID=0x%08X Parent=0x%08X SizeRef=%d,%d Split=X", kPanelSplitNode,
        central->parent, central->w, central->h);
    char panel[160];
    std::snprintf(panel, sizeof panel, "    DockNode  ID=0x%08X Parent=0x%08X SizeRef=%d,%d", kPanelNode,
        kPanelSplitNode, panel_w, central->h);
    const bool reshade_left = home->index < central->index;
    std::vector<std::string> out(docking.begin(), docking.begin() + central->index);
    out.push_back(outer);
    out.push_back(reshade_left ? rest : std::string(panel));
    out.push_back(reshade_left ? std::string(panel) : rest);
    out.insert(out.end(), docking.begin() + central->index + 1, docking.end());
    docking.swap(out);
    return nullptr;
}

} // namespace

void OverlayPanel::DockOnce()
{
    int docked = 0;
    if (reshade::get_config_value(nullptr, "wwmi-dx12", "PanelDocked", docked) && docked) return;
    std::vector<std::string> windows = ConfigLines("OVERLAY", "Window");
    std::vector<std::string> docking = ConfigLines("OVERLAY", "Docking");
    const unsigned home_node = WindowDockNode(windows, "[Window][###home]");
    const char* why = home_node ? SplitBesideReShade(docking, home_node) : "ReShade's window is not docked";
    if (why) {
        logger::write(
            "PANELDOCK: the addon's window is not docked (%s) -- it opens on the right, placed by hand", why);
        return;
    }
    PointPanelAt(windows, kPanelNode);
    SetConfigLines("OVERLAY", "Docking", docking);
    SetConfigLines("OVERLAY", "Window", windows);
    reshade::set_config_value(nullptr, "wwmi-dx12", "PanelDocked", 1);
    logger::write(
        "PANELDOCK: the addon's window docked on the side of the free area away from ReShade's tabs -- once; "
        "a later move is kept");
}

void OverlayPanel::DrawPanel(effect_runtime* runtime)
{
    if (!open_.load(std::memory_order_relaxed)) return;
    const ImGuiIO& io = ImGui::GetIO();
    const float w = io.DisplaySize.x * 0.27f;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - w - 8.f, 8.f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(w, io.DisplaySize.y - 16.f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(kPanelWindow)) Draw(runtime);
    ImGui::End();
}

void DockOverlayPanelOnce()
{
    g_overlay.DockOnce();
}

bool OnOverlayOpen(effect_runtime*, bool open, input_source)
{
    g_overlay.SetOpen(open);
    return false;
}

void DrawOverlayPanel(effect_runtime* runtime)
{
    ModSetRef set_ref;
    g_overlay.DrawPanel(runtime);
}

void DrawStoppedNotice(effect_runtime*)
{
    ImGui::TextColored({ 1, 0.4f, 0.4f, 1 }, "wwmi-dx12: %s", OverlayPanel::StoppedText());
}

void OverlayPanel::Draw(effect_runtime*)
{
    OverlayWrapScope wrap_every_line;
    ImGui::Text("wwmi-dx12 %s (build %s)", WWMI_VERSION, WWMI_BUILD_SHA);
#ifdef WWMI_DEBUG
    ImGui::TextDisabled("Compiled: %s %s", __DATE__, __TIME__);

    {
        if (g_frame_id == live_frame_) {
            if (live_stalls_ < 1000) ++live_stalls_;
        } else {
            live_stalls_ = 0;
        }
        live_frame_ = g_frame_id;
        const bool live = (live_stalls_ < 30); // ~30 overlay frames with no present tick = not just paused
        ImGui::TextColored(live ? ImVec4{ 0.6f, 1, 0.6f, 1 } : ImVec4{ 1, 0.4f, 0.4f, 1 },
            "on_present frame: %u %s | log level: %d%s", g_frame_id,
            live ? "(live)" : "(STALLED -- present hook not running)", logger::g_level,
            logger::g_level == 0 ? "  <- silent by design; tick A2 to log" : "");
    }
#endif

    ImGui::Separator();
    if (g_addon.rt_blocked || g_addon.faulted) {
        ImGui::TextColored({ 1, 0.4f, 0.4f, 1 }, "%s", StoppedText());
        return;
    }
    if (!DrawMaster()) return;
    for (const PanelEntry& p : kOverlayPanels) p.draw();
}

bool OverlayPanel::DrawMaster()
{
#ifdef WWMI_DEBUG
    ImGui::TextColored({ 1, 1, 0.6f, 1 }, "*** MASTER ***");
#endif
    ImGui::TextDisabled("Hover over a setting for more about it, where available.");
    // Master bypass: every hot handler early-outs, for an A/B against a vanilla game with the addon loaded.
    {
        bool dis = g_addon.disabled.load();
        if (NCheckbox("A1", "Disable addon (F6)", &dis)) SetAddonDisabled(dis);
        if (dis) {
            ImGui::TextColored({ 1, 0.4f, 0.4f, 1 }, "Addon off: no mods.");
            return false;
        }
    }

    {
        static const char* const kDebugSteps[] = { "Off", "On", "On, with GPU crash details" };
        if (NSliderInt("A2", "Debug log", &g_settings.debug, 0, 2, kDebugSteps[g_settings.debug])) {
            g_settings.debug = (std::clamp)(g_settings.debug, 0, 2);
            SetDiagnostics(g_settings.LogOn());
            g_settings.Save(L"debug", g_settings.debug);
        }
        NHint("Writes wwmi_dx12_addon.log, for bug reports. GPU crash details say where the GPU stopped; they cost "
              "some performance.");
        ImGui::PushTextWrapPos(0.0f);
        if (g_settings.GpuCrashDetails() != g_watchdogs.DredArmed())
            ImGui::TextDisabled(g_settings.GpuCrashDetails() ? "  GPU crash details start with the next game start."
                                                             : "  GPU crash details stay on until the game restarts.");
        ImGui::PopTextWrapPos();
    }
    if (NCheckbox("A4", "Decensor", &g_settings.decensor)) g_settings.Save(L"decensor", g_settings.decensor);
    if (NCheckbox("A5", "Hide UID, coordinates and time", &g_settings.hide_uid))
        g_settings.Save(L"hide_uid", g_settings.hide_uid);
    if (NCheckbox("A6", "Hide character outlines", &g_settings.hide_char_outlines))
        g_settings.Save(L"hide_char_outlines", g_settings.hide_char_outlines);
    {
        bool lookalike = g_settings.texlod_resemblance;
        if (NCheckbox("A13", "Match textures by look", &lookalike)) {
            g_tex_lod.SetResemblance(lookalike);
            g_tex_place.LookAlikesSwitched(lookalike);
            g_settings.Save(L"lod_resemblance", lookalike);
        }
        NHint("A game texture that looks like a mod's gets it.");
    }
    {
        bool cache = g_settings.texlod_cache;
        if (NCheckbox("A14", "Texture match cache", &cache)) {
            g_tex_lod.SetCache(cache);
            g_settings.Save(L"lod_cache", cache);
        }
        NHint("Mod textures on the game's distant copies.");
    }
    if (NCheckbox("A12", "Load mod textures and shaders in the background", &g_settings.background_loading))
        g_settings.Save(L"tex_background", g_settings.background_loading);
    NHint("On: no stutter when a mod appears; its textures and changed shaders show a moment later.\n"
          "Off: they show from the first frame, with a short pause while they load.");
    if (NSliderInt("A19", "Mod texture budget", &g_settings.tex_mod_budget, 0, kTexBudgetSteps - 1,
            TexBudgetName(g_settings.tex_mod_budget)))
        g_settings.Save(L"tex_budget", g_settings.tex_mod_budget);
    NHint("Balanced: when video memory runs short, mod textures off screen get smaller, least used first, "
          "and the vanilla share (A25) stays free.\n"
          "Mods first: the same, without the vanilla share.\n"
          "A size: also caps each mod. Original: textures never change.");
    ImGui::PushTextWrapPos(0.0f);
    if (g_settings.tex_mod_budget == kTexBudgetBalanced) {
        if (NSliderInt("A25", "Vanilla share of video memory", &g_settings.tex_game_share, kTexGameShareMin,
                kTexGameShareMax, "%d%%", true))
            g_settings.Save(L"tex_game_share", g_settings.tex_game_share);
        NHint("Kept free for the game's own textures and buffers.");
    }
    {
        const TexGc::Reading& r = g_tex_gc.Now();
        if (r.valid) {
            std::string budget_line;
            std::string parts_line;
            TexGc::Lines(r, budget_line, parts_line);
            ImGui::Text("  VRAM, GiB: %s", budget_line.c_str());
            ImGui::Text("    %s", parts_line.c_str());
#ifdef WWMI_DEBUG
            const SectionTexturePublisher::SweptTotal swept = g_section_textures.CarrySweptTotal();
            ImGui::Text("  Game textures released: %llu (%.2f GiB)", (unsigned long long)swept.textures,
                swept.bytes / kGiB);
#endif
            if (g_tex_gc.Tight())
                ImGui::TextColored({ 1, 1, 0, 1 },
                    TexCollects(g_settings.tex_mod_budget)
                        ? "  Video memory short: mod textures off screen go first."
                        : "  Video memory short: Balanced (A19) would free mod textures off screen.");
        }
    }
    ImGui::PopTextWrapPos();
    if (NCheckbox("A20", "Mod textures follow the game's distance sizes (experimental)", &g_settings.tex_distance))
        g_settings.Save(L"tex_distance", g_settings.tex_distance);
    NHint("Mod textures go a size down when the game's do, further from the camera. Saves video memory. Needs "
          "Balanced, Mods first or a size on A19.");
    if (NCheckbox("A16", "Mod buffers in video memory", &MigotoPort::g_buffers_in_vram))
        g_settings.Save(L"buffers_in_vram", MigotoPort::g_buffers_in_vram);
    NHint("Off: system memory, for cards short on video memory; slower with large mods. Takes effect at the next "
          "launch.");
#ifdef WWMI_DEBUG
    if (NCheckbox("A22", "DX11 shape keys: use this game's batch sizes", &g_sk_toggles.game_batches))
        g_settings.Save(L"shapekey_game_batches", g_sk_toggles.game_batches);
    NHint("On: faces of DX11 mods move as on DX11. Off: the ini's numbers.");
#endif
    if (NCheckbox("A23", "dHash texture filters (WWMI 1.2.2)", &g_tex_toggles.dhash_filters))
        g_settings.Save(L"texture_filters", g_tex_toggles.dhash_filters);
    NHint("On: mods that pick game textures by dHash get them, as on DX11.");
    if (NCheckbox("A24", "Background work at low priority", &g_settings.workers_low_priority))
        g_settings.Save(L"workers_low_priority", g_settings.workers_low_priority);
    NHint("On: fewer stutters when new enemies or effects appear; shader patches and texture matches arrive a little "
          "later.");
    ImGui::Text("Active mods: %d", Mods().DiscoveredCount());
    {
        const bool clear = NButton("A11", "Clear caches at next launch");
        NHint("The shader and texture match caches.");
        if (clear && !g_settings.ini_path.empty()) {
            g_settings.Save(L"clear_cache", true);
            clear_requested_ = true;
        }
        if (clear_requested_) ImGui::TextColored({ 1, 1, 0, 1 }, "Caches clear at the next launch.");
    }
    ImGui::SeparatorText("Beta features");
    ImGui::Indent();
    if (NCheckbox("A48", "Local character lighting", &g_settings.char_lights))
        g_settings.Save(L"char_lights", g_settings.char_lights);
    NHint("Lamps, lanterns and fires light characters as they light the scenery around them; the game leaves "
          "characters out. Ray tracing is not needed.");
    if (g_settings.char_lights) {
        ImGui::Indent();
        if (NSliderInt("A49", "Local lighting brightness", &g_settings.char_lights_strength, 0, kCharLightsStrengthMax,
                "%d%%", true))
            g_settings.Save(L"char_lights_strength", g_settings.char_lights_strength);
        ImGui::Unindent();
    }
    ImGui::SeparatorText("Others");
    if (NCheckbox("A27", "Matcap mods follow rain and water", &g_settings.match_weather))
        g_settings.Save(L"match_weather", g_settings.match_weather);
    NHint("Matcap mods (oil, wet looks) show in rain and in water, and fade out after.");
    if (g_settings.match_weather) {
        ImGui::Indent();
        if (NSliderInt("A28", "Weather transition", &g_settings.weather_transition_s, kWeatherTransitionMin,
                kWeatherTransitionMax, "%d s", true))
            g_settings.Save(L"weather_transition", g_settings.weather_transition_s);
        NHint("How long the look takes to come with rain and to go after rain or water.");
#ifdef WWMI_DEBUG
        static const char* const kCause[] = { "off", "no matcap mod drawn yet", "water seen", "rain on a character",
            "no rain on a character, no water" };
        ImGui::Text("  Now: %s; look at %d%%; last shader %016llx; drop batches %.2f", kCause[(int)g_weather.Now()],
            (int)(g_weather.Wet() * 100.f + 0.5f), (unsigned long long)g_weather.LastShader(),
            g_weather.DropGroups());
#endif
        ImGui::Unindent();
    }
    if (NCheckbox("A29", "Mods that change game shaders (ShaderRegex)", &g_settings.shader_regex)) {
        g_settings.Save(L"shader_regex", g_settings.shader_regex);
        PortApi::EnableShaderRegex(g_settings.shader_regex);
    }
    NHint("In progress: turn it on at your own risk. Applies mods that change the game's own shaders. "
          "Can cost some FPS.");
    ImGui::Unindent();
    ImGui::Separator();
    if (NCheckbox("A26", "Take back wrong texture matches named by the addon's update", &g_settings.seed_retractions))
        g_settings.Save(L"seed_retractions", g_settings.seed_retractions);
    NHint("Off: at the next game start the texture match cache goes back to how it was before they were taken back.");
#ifdef WWMI_DEBUG
    {
        bool crawl = g_tex_crawl.On();
        if (NCheckbox("A15",
                "Gallery crawl: record every character texture's mips and where each character draw binds it, and take a texture-match reference of each new texture character draws read or a mod section names (A21 without the button); saved 10 s after the last new texture (at least once a minute), when switched off and at exit",
                &crawl))
            g_tex_crawl.Set(crawl);
    }
    if (NButton("A21",
            "Take texture-match references of what is on screen: every texture character draws read and every drawn "
            "texture a mod section names, kept for the seed (open a new character in the gallery or in battle, or a "
            "UI screen, first)"))
        g_tex_ref_take.Arm();
    {
        const std::string last = g_tex_ref_take.Last();
        if (!last.empty()) ImGui::TextWrapped("%s", last.c_str());
    }
    NCheckbox("A9", "Skip the engine tick: no [Present] lists, no present pass (perf A/B only -- mods stop updating)",
        &g_present_toggles.skip_engine_tick);
    if (NButton(
            "A10", "Verbose log for 600 frames: every line, no rate limit, per-frame telemetry, shader patch dumps"))
        VerboseArm(600);
    if (logger::unlimited()) ImGui::TextColored({ 1, 1, 0, 1 }, "verbose log ON");
#endif
    if (NButton("B1", "Reload mods (F10)")) {
        PortApi::RequestReload();
        logger::write("B1: reload requested -- the inis are parsed again at the next frame boundary");
    }
    return true;
}

// draw/char_lights.cpp -- see char_lights.h.
#include "char_lights.h"
#include "root_cbs.h"
#include "../addon/addon.h"
#include "../core/fnv.h"
#include "../core/log.h"
#include "../hooks/command_list_registry.h"
#include "../hooks/pipeline_registry.h"
#include "../instrumentation/diag_gate.h"
#include "../instrumentation/removal_pin.h"
#include "../mods/game_cb_reader.h"
#include "../rabbitfx/pso_variant.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace reshade::api;

namespace {
constexpr uint32_t kRowBytes = 16;
constexpr uint32_t kFullScreen = 6; // indices, at most: the sun has the lamp's shaders too, and is not for characters
constexpr uint32_t kRingBytes = 1071423;
constexpr float kStrength =
    0.3334f; // A49 at 100%; 1: as bright as on the scenery, the game's own sun on characters is near 0.3

// Of the copy of the view constants at `va` with the brightness in `row`.
uint64_t CopyKey(uint64_t va, uint32_t row)
{
    return va ^ (row * 0xA798E13A72E29055ULL);
}

void Skipped(const char* why)
{
    if (DiagOnce("CHARLIGHTS-SKIP", (int)Fnv1a32Str(why)))
        logger::report("CHARLIGHTS: lamps skip the characters: %s (frame %u)", why, g_frame_id);
}

// The view constants the pixel shader reads. No res: a dispatch took their place in the list of buffers since.
RootCbvBind BoundView(command_list* cmd_list, uint32_t bytes)
{
    const CmdRootArgs& root = g_command_lists.GfxRoot(cmd_list);
    RootCbvBind view{};
    for (size_t p = 0; p < std::size(root.kind) && !view.va; ++p)
        if (root.kind[p] == CmdRootArgs::kCbv && DeclaredCbBytes(cmd_list, 'p', root.value[p]) == bytes)
            view.va = root.value[p];
    for (const RootCbvBind& cb : g_command_lists.Cbv(cmd_list).binds)
        if (view.va && cb.res && cb.va == view.va) view.res = cb.res;
    return view;
}
}

// The view constants in a copy that also says how bright lamps are on characters. One a frame does for all its draws.
uint64_t CharLights::ViewWith(const RootCbvBind& view, const LampVariant& lamp)
{
    std::lock_guard l(mutex_);
    std::erase_if(copies_, [](const Copy& c) { return c.frame != g_frame_id; });
    const uint64_t key = CopyKey(view.va, lamp.row);
    for (const Copy& c : copies_)
        if (c.key == key) return c.ours;
    if (!view.res) return 0;
    std::vector<uint8_t> rows(lamp.view_bytes);
    if (g_game_cbs.Snapshot(view.res, view.va, rows.data(), lamp.view_bytes) != lamp.view_bytes) return 0;
    const float strength = kStrength * (float)g_settings.char_lights_strength / 100.f;
    std::memcpy(rows.data() + (size_t)lamp.row * kRowBytes, &strength, sizeof strength);
    uint64_t va = 0;
    if (!ring_.Ensure(g_addon.d3d12_device, kRingBytes)) return 0;
    uint8_t* const to = ring_.TakeSlots((lamp.view_bytes + CbRing::kSlot - 1) / CbRing::kSlot, &va);
    if (!to) return 0;
    std::memcpy(to, rows.data(), rows.size());
    copies_.push_back({ key, va, g_frame_id });
    return va;
}

bool CharLights::DrawWith(command_list* cmd_list, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
    int32_t vertex_offset, uint32_t first_instance)
{
    const uint64_t pso = g_command_lists.Gfx(cmd_list).gfx_pso;
    const LampRead lamps = g_pipelines.PsLamps(pso);
    if (lamps == LampRead::None || (lamps == LampRead::One && index_count <= kFullScreen)) return false;
    if (g_addon.disabled || g_addon.faulted || g_command_lists.Bypassed(cmd_list)) return false;
    const LampVariant lamp = g_pso_variants.Lamps(cmd_list->get_device(), pso);
    if (!lamp.pso) return false;
    const RootCbvBind view = BoundView(cmd_list, lamp.view_bytes);
    const uint64_t ours = view.va ? ViewWith(view, lamp) : 0;
    if (!ours) {
        Skipped(view.va ? "the view constants cannot be read" : "the view constants are not where they were");
        return false;
    }
    auto* const cl = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    cl->SetPipelineState(lamp.pso);
    {
        const RootCbSwap swapped(cmd_list, cl, { view.va, ours });
        cl->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
    }
    cl->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(g_command_lists.Gfx(cmd_list).gfx_restore()));
    RemovalPin::Ours(cl, "char-lights");
    const bool one_lamp = lamps == LampRead::One;
    if ((one_lamp ? one_lamp_draws_ : small_draws_)++ == 0)
        logger::report("CHARLIGHTS: first draw %s, frame %u",
            one_lamp ? "of a single lamp that lights characters" : "of the small lamps that light characters",
            g_frame_id);
    last_frame_.store(g_frame_id, std::memory_order_relaxed);
    return true;
}

#ifdef WWMI_DEBUG
std::string CharLights::Command(const std::vector<std::string>& args)
{
    if (args.size() == 1 && (args[0] == "on" || args[0] == "off"))
        g_settings.char_lights = args[0] == "on";
    else if (args.size() == 2 && args[0] == "brightness")
        g_settings.char_lights_strength =
            std::clamp((int)std::strtol(args[1].c_str(), nullptr, 10), 0, kCharLightsStrengthMax);
    else if (!args.empty())
        return "ERR lamps | lamps on|off | lamps brightness <percent>";
    char line[200];
    std::snprintf(line, sizeof line,
        "%s; brightness %d%%; frame %u: draws of the small lamps %u, of single lamps %u, last in frame %u",
        g_settings.char_lights ? "on" : "off", g_settings.char_lights_strength, g_frame_id, small_draws_.load(),
        one_lamp_draws_.load(), last_frame_.load());
    return line;
}
#endif

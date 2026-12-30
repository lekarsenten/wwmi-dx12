// The draw path: every indexed draw the game issues, and the mod geometry we put in its place.
// See draw_hook.h.
#include "../addon_common.h"
#include "draw_hook.h"
#include "char_lights.h"
#include "../mods/character_recognition.h"
#include "../mods/component_table.h"
#include "../mods/game_cb_reader.h"
#include "draw_context.h"
#include "draw_parts.h"
#include "draw_sectex.h"
#include "../instrumentation/hot_path.h"
#include <optional>
#include "draw_toggles.h"
#include "../addon/addon.h"
#include "../instrumentation/shader_capture.h"
#include "../instrumentation/opacity_watch.h" // g_cb_rows
#include "../present/frame_sync.h"
#include "../migoto/frame_analysis_driver.h"
#include "../migoto/port_api.h"
#include "../hooks/cmd_bind_hooks.h"
#include "../hooks/command_list_registry.h"
#include "../hooks/compute_restore.h"
#include "../migoto/dx12_bridge.h" // g_touched_compute_root
#include "../hooks/pipeline_registry.h"
#include "../hud/outline_hide.h"
#include "../addon/settings.h"
#include "../mods/mod_set.h"
#include <algorithm>
#include <memory>
#include <mutex>

DrawToggles g_draw_toggles;
DrawStats g_draw_stats;

thread_local uint8_t t_x23_claimed = 0;
thread_local uint8_t t_x23_shadow = 0;
thread_local uint8_t t_x23_cast = 0;
thread_local uint8_t t_x23_hidden = 0;
thread_local uint32_t t_x23_injected = 0;
thread_local uint8_t t_x23_merges = 0;

bool HideOutlineDraw(command_list* cmd_list)
{
    const bool drop = g_settings.hide_char_outlines && !g_addon.disabled && !g_addon.faulted &&
        g_pipelines.IsOutline(g_command_lists.Gfx(cmd_list).gfx_pso);
#ifdef WWMI_DEBUG
    if (drop) ++g_outline_hide.dropped;
#endif
    return drop;
}

#ifdef WWMI_DEBUG
namespace {
std::mutex s_hide_vs_mtx;
std::vector<std::unique_ptr<const std::vector<uint64_t>>> s_hide_vs_kept;
std::atomic<const std::vector<uint64_t>*> s_hide_vs{ nullptr };
std::atomic<uint64_t> s_hide_vs_dropped{ 0 };
}

uint64_t DrawVsOrPso(command_list* cmd_list)
{
    uint64_t vs_hash = 0;
    cmd_list->get_private_data(s_iid_vs_hash, &vs_hash);
    return vs_hash ? vs_hash : g_command_lists.Gfx(cmd_list).gfx_pso;
}

bool HideVsSetDraw(command_list* cmd_list)
{
    const std::vector<uint64_t>* set = s_hide_vs.load(std::memory_order_acquire);
    if (!set) return false;
    const uint64_t id = DrawVsOrPso(cmd_list);
    if (!id || !std::binary_search(set->begin(), set->end(), id)) return false;
    s_hide_vs_dropped.fetch_add(1, std::memory_order_relaxed);
    return true;
}

std::string HideVsSetCommand(const std::vector<std::string>& args)
{
    std::lock_guard l(s_hide_vs_mtx);
    const std::vector<uint64_t>* now = s_hide_vs.load(std::memory_order_acquire);
    if (args.empty())
        return "hiding " + std::to_string(now ? now->size() : 0) + " vertex shaders, " +
            std::to_string(s_hide_vs_dropped.load()) + " game draws dropped since the last hidevs";
    if (args.size() == 1 && args[0] == "off") {
        s_hide_vs.store(nullptr, std::memory_order_release);
        logger::write("HIDEVS off (%llu game draws dropped)", (unsigned long long)s_hide_vs_dropped.load());
        s_hide_vs_dropped.store(0);
        return "off";
    }
    auto set = std::make_unique<std::vector<uint64_t>>();
    for (const std::string& a : args) {
        char* end = nullptr;
        const uint64_t h = _strtoui64(a.c_str(), &end, 16);
        if (!h || !end || *end) return "ERR not a vertex shader hash: " + a;
        set->push_back(h);
    }
    std::sort(set->begin(), set->end());
    set->erase(std::unique(set->begin(), set->end()), set->end());
    const uint64_t dropped = s_hide_vs_dropped.exchange(0);
    s_hide_vs.store(set.get(), std::memory_order_release);
    std::string list;
    for (uint64_t h : *set) {
        char b[20];
        std::snprintf(b, sizeof b, " %016llx", (unsigned long long)h);
        list += b;
    }
    logger::write("HIDEVS %zu vertex shaders (%llu game draws dropped under the previous set):%s", set->size(),
        (unsigned long long)dropped, list.c_str());
    const size_t n = set->size();
    s_hide_vs_kept.push_back(std::move(set));
    return "hiding " + std::to_string(n) + " vertex shaders";
}
#endif

// The game's compute bindings, put back as the hook returns if our work on this draw replaced them.
class GameComputeScope {
public:
    GameComputeScope(command_list* cmd_list, ID3D12GraphicsCommandList* cl)
        : cmd_list_(cmd_list),
          cl_(cl)
    {
        MigotoPort::g_touched_compute_root = false;
        MigotoPort::g_touched_compute_tables = false;
    }
    ~GameComputeScope()
    {
        if (!MigotoPort::g_touched_compute_root && !MigotoPort::g_touched_compute_tables) return;
        CmdBlock* const b = g_command_lists.Block(cmd_list_);
        if (!b) return;
        if (MigotoPort::g_touched_compute_root)
            RestoreGameComputeRoot(*b, cl_);
        else
            RestoreGameComputeTables(*b, cl_);
    }
    GameComputeScope(const GameComputeScope&) = delete;
    GameComputeScope& operator=(const GameComputeScope&) = delete;

private:
    command_list* cmd_list_;
    ID3D12GraphicsCommandList* cl_;
};

bool on_draw_indexed_body(command_list* cmd_list, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
    int32_t vertex_offset, uint32_t first_instance)
{
    PROF(PROF_DrawIndexed);
    if (g_addon.disabled || g_addon.faulted || !g_addon.is_dx12) return false;
    MigotoPort::FrameAnalysisDrawScope fa_scope;
    uint64_t vs_hash = 0;
    cmd_list->get_private_data(s_iid_vs_hash, &vs_hash);
    if (!vs_hash) {
        g_tex_draw_watch.NoteUnknown(cmd_list, index_count);
        return false;
    }
    if (g_draw_toggles.hide_vs_hash && vs_hash == g_draw_toggles.hide_vs_hash) {
        t_x23_hidden = 1;
        return true;
    }

    auto* d3d12_cl = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    if (!d3d12_cl) return false;
    const GameComputeScope game_compute(cmd_list, d3d12_cl);
    PortApi::NextDrawCall();
    const CmdRT draw_rt = g_command_lists.Rt(cmd_list); // stable for this draw: only the game's bind hook writes it
    DrawContext ctx{ DrawArgs{ cmd_list, d3d12_cl, index_count, instance_count, first_index, vertex_offset,
                         first_instance, vs_hash, draw_rt },
        BoneRoots{ cmd_list } };
    const DrawArgs& args = ctx.args;

    if (g_debug) g_shader_capture.DiffNote(cmd_list, vs_hash, index_count);
    g_section_textures.NoteMeshPlaces(args, ctx.mesh);
    g_section_textures.NoteRefTextures(args);
    g_section_textures.NoteNamedRefTextures(cmd_list);
    g_section_textures.CarryPsReads(args);
    g_tex_draw_watch.Note(args);
    g_cb_rows.NoteDraw(cmd_list);

    if (index_count >= 256 && logger::enabled(3)) { // feeds only the SEEDHB trace line
        uint64_t hbvb0 = 0;
        {
            hbvb0 = g_command_lists.Gfx(cmd_list).vb[0].va;
        }
        if (hbvb0) g_recognition.NoteHeartbeatDraw(hbvb0);
    }

    if (Comps().Loaded()) {
        const int hit = Comps().SlotOf(first_index, index_count);
        if (hit >= 0 && Comps().At(hit).hide) {
            t_x23_hidden = 1;
            return true;
        }
    }

    std::optional<PortApi::EngineScope> override_hold;
    struct PostAfterDraw {
        ~PostAfterDraw() { PortApi::RunPendingPost(); }
    } post_after_draw;
    if (RunDrawShaderOverrides(args, override_hold)) return true;
    if (RunSmallMeshOverrides(args)) return true;

    if (const std::optional<bool> r = ClaimDraw(ctx)) return *r;
    MergedComp*& mc = ctx.claim.mc;

    if (g_debug) DrawProbesClaim(ctx);

    PROF(PROF_DI_Inject);
    ProfScope _di_prologue(PROF_DI_Prologue);

    LodPinNote(ctx);

    if (g_debug) DrawProbesPasses(ctx);

    RecogniseShadowPass(ctx);
    if (g_draw_toggles.skip_no_bone13 && mc && (g_game_cbs.BoneRootMask(cmd_list) & 0x2000u) == 0) mc = nullptr;

    if (mc) {
        HotPath::NoteClaimed();
        t_x23_claimed = 1; // X23: mc survived every gate above
        g_frames.claim_last_list.store((const void*)cmd_list->get_native(), std::memory_order_relaxed);
        if (g_debug) g_frames.claim_thread.store((uint32_t)GetCurrentThreadId(), std::memory_order_relaxed);
    }

    if (g_debug) {
        DrawProbeVb6Reader(ctx);
        DrawProbeOffLeak(ctx);
    }

    if (g_draw_toggles.hide_unclaimed_char && !mc && index_count >= 2000) {
        uint64_t vb0 = 0;
        {
            vb0 = g_command_lists.Gfx(cmd_list).vb[0].va;
        }
        if (g_recognition.InSkinBand(vb0)) return true;
    }

    if (g_debug) DrawDiagIndexed(ctx);

    // Prologue ends HERE: everything above ran for all 1035 draws, everything below is claimed-draw work.
    _di_prologue.End();
    StampClaimedTextures(ctx);

    return InjectClaimedDraw(ctx);
}

bool DrawGameVariant(command_list* cmd_list, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
    int32_t vertex_offset, uint32_t first_instance)
{
    return g_char_lights.Draw(cmd_list, index_count, instance_count, first_index, vertex_offset, first_instance);
}

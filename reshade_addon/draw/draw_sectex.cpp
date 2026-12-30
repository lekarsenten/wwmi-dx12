// draw_sectex.cpp -- see draw_sectex.h.
#include "../addon_common.h"
#include "draw_sectex.h"
#include "draw_hook.h" // DrawVsOrPso
#include "draw_toggles.h"
#include "../core/utils.h"
#include "../core/d3d12_size.h"
#include "../mods/character_recognition.h"
#include "../mods/ib_hash.h"
#include "../mods/mod_registry.h"
#include "../hooks/cmd_bind_hooks.h"
#include "../hooks/descriptor_shadow.h"
#include "../hooks/pipeline_registry.h"
#include "../hooks/resource_tracker.h"
#include "../instrumentation/profiler.h"
#include "../instrumentation/diag_arms.h"
#include "../migoto/port_api.h"
#include "../textures/tex_identity.h"
#include "../textures/tex_select.h"
#include "../textures/tex_crawl.h"
#include "../textures/tex_lod.h"
#include "../textures/tex_look.h"
#include "../textures/tex_ref_take.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <tuple>
#include <utility>
#include "../mods/mod_set.h"

using namespace reshade::api;

SectionTexturePublisher g_section_textures;

struct PsTexture {
    unsigned reg = 0;
    bool read = false;
    TableStart ts;
    uint32_t offset = 0;
    ResInfo ri;
};

// Each pixel-shader SRV register of the bound layout that the pipeline reads (with `unread`, the rest too) and
// `want(reg)` accepts, resolved to the resource behind it. False when the layout has no register map.
template <typename Want, typename Fn>
static bool ForEachPsTexture(command_list* cmd_list, bool unread, const DxilSrvRegs& ps_regs, Want&& want, Fn&& fn)
{
    const uint64_t layh = g_command_lists.GfxLayout(cmd_list);
    RegBind t_ps[kSectionTexRegs];
    if (!g_layouts.WithRegMap(layh, [&](const LayoutRegMap& m) { m.t_ps.CopyTo(t_ps, kSectionTexRegs); })) return false;
    device* dev = cmd_list->get_device();
    const auto& root = g_command_lists.Gfx(cmd_list).root;
    for (unsigned r = 0; r < kSectionTexRegs; ++r) {
        const RegBind& b = t_ps[r];
        if (b.param == 0xFF || b.param >= 64 || !b.is_table) continue;
        PsTexture t;
        t.reg = r;
        t.read = ps_regs.reads(r);
        if ((!t.read && !unread) || !want(r)) continue;
        t.ts = TableStartOf(dev, root[b.param].table);
        if (!t.ts) continue;
        t.offset = b.offset;
        if (!g_descriptors.Find({ t.ts.heap, t.ts.base + b.offset }, t.ri) || !g_resources.ViewedLive(t.ri)) continue;
        fn(t);
    }
    return true;
}

void SectionTexturePublisher::CarryPsReads(const DrawArgs& da)
{
    command_list* const cmd_list = da.cmd_list;
    CmdState& gs = g_command_lists.Gfx(cmd_list);
    if (!g_recognition.InSkinBand(gs.vb[0].va)) return;
    PROF(PROF_DI_PsCarry);
    const uint64_t layh = g_command_lists.GfxLayout(cmd_list);
    if (!layh) return;
    PsCarry& pc = gs.ps_carry;
    const uint64_t gen = g_command_lists.Gen(cmd_list);
    if (pc.layout != layh || pc.layout_gen != gen) {
        const bool mapped = g_layouts.WithRegMap(layh, [&](const LayoutRegMap& m) {
            for (unsigned r = 0; r < kSectionTexRegs; ++r) {
                const RegBind b = m.t_ps[r];
                pc.param[r] = b.param < 64 && b.is_table ? b.param : 0xFF;
                pc.offset[r] = b.offset;
            }
            pc.layout = layh;
            pc.layout_gen = gen;
        });
        if (!mapped) return;
    }
    const uint64_t reads = g_pipelines.PsReadMask(gs.gfx_pso);
    for (unsigned r = 0; r < kSectionTexRegs; ++r)
        if (((reads >> r) & 1u) && pc.param[r] != 0xFF)
            pc.slot[r] = PsCarry::Slot{ gs.root[pc.param[r]].table, pc.offset[r], gen };
}

bool SectionTexturePublisher::CarryKey::operator<(const CarryKey& o) const
{
    return std::tie(dm, comp, ps, reg) < std::tie(o.dm, o.comp, o.ps, o.reg);
}

struct SectionTexturePublisher::CarryMemo::PerSet : SetState {
    std::map<CarryKey, CarriedTexture> map;
    std::unordered_map<ID3D12Resource*, ULONG> refs; // the map's entries naming each resource
    ~PerSet() override
    {
        for (auto& kv : map) kv.second.res->Release();
    }
    void Ref(ID3D12Resource* res)
    {
        res->AddRef();
        ++refs[res];
    }
    void Unref(ID3D12Resource* res)
    {
        const auto it = refs.find(res);
        if (it != refs.end() && --it->second == 0) refs.erase(it);
        res->Release();
    }
    bool GameReleased(ID3D12Resource* res) const
    {
        const auto it = refs.find(res);
        res->AddRef();
        return res->Release() <= (it != refs.end() ? it->second : 0);
    }
};

void SectionTexturePublisher::CarryMemo::Remember(const CarryKey& k, ID3D12Resource* res, uint32_t hash, unsigned fmt)
{
    std::lock_guard l(mutex_);
    PerSet& ps = CurrentSet().State<PerSet>();
    CarriedTexture& e = ps.map[k];
    if (e.res != res) {
        ps.Ref(res);
        if (e.res) ps.Unref(e.res);
        e.res = res;
    }
    e.hash = hash;
    e.fmt = fmt;
    e.frame = g_frame_id;
    e.used_ms = GetTickCount64();
}

SectionTexturePublisher::CarryMemo::Recalled SectionTexturePublisher::CarryMemo::Recall(
    const CarryKey& k, CarriedTexture& out)
{
    std::lock_guard l(mutex_);
    PerSet& ps = CurrentSet().State<PerSet>();
    auto it = ps.map.find(k);
    if (it == ps.map.end()) return Recalled::None;
    if (ps.GameReleased(it->second.res)) {
        out = it->second;
        out.res = nullptr;
        ps.Unref(it->second.res);
        ps.map.erase(it);
        return Recalled::Released;
    }
    it->second.used_ms = GetTickCount64();
    out = it->second;
    out.res->AddRef();
    return Recalled::Kept;
}

SectionTexturePublisher::Held SectionTexturePublisher::CarryMemo::Count()
{
    std::lock_guard l(mutex_);
    Held h;
    for (const auto& [res, ours] : CurrentSet().State<PerSet>().refs) {
        const uint64_t bytes = D3D12AllocationBytes(res);
        res->AddRef();
        const ULONG total = res->Release();
        ++h.textures;
        h.bytes += bytes;
        if (total <= ours) {
            ++h.alone;
            h.alone_bytes += bytes;
        }
    }
    return h;
}

SectionTexturePublisher::Held SectionTexturePublisher::CarryHeld()
{
    return carry_memo_.Count();
}

SectionTexturePublisher::Swept SectionTexturePublisher::CarryMemo::Sweep(uint64_t now_ms)
{
    std::lock_guard l(mutex_);
    PerSet& ps = CurrentSet().State<PerSet>();
    std::unordered_map<ID3D12Resource*, bool> released;
    for (const auto& kv : ps.refs) released[kv.first] = ps.GameReleased(kv.first);
    Swept s;
    for (auto it = ps.map.begin(); it != ps.map.end();) {
        ID3D12Resource* const res = it->second.res;
        const uint64_t used_ms = it->second.used_ms;
        const uint64_t idle = now_ms > used_ms ? now_ms - used_ms : 0;
        if (!released[res] || idle < kCarryIdleMs) {
            ++it;
            continue;
        }
        if (ps.refs[res] == 1) {
            s.bytes += D3D12AllocationBytes(res);
            ++s.textures;
        }
        ps.Unref(res);
        it = ps.map.erase(it);
    }
    return s;
}

SectionTexturePublisher::SweptTotal SectionTexturePublisher::CarrySweptTotal() const
{
    return { carry_total_textures_.load(std::memory_order_relaxed), carry_total_bytes_.load(std::memory_order_relaxed) };
}

void SectionTexturePublisher::SweepCarry()
{
    const uint64_t now = GetTickCount64();
    if (now - carry_sweep_ms_ < kCarrySweepMs) return;
    carry_sweep_ms_ = now;
    const Swept s = carry_memo_.Sweep(now);
    carry_total_textures_.fetch_add(s.textures, std::memory_order_relaxed);
    carry_total_bytes_.fetch_add(s.bytes, std::memory_order_relaxed);
    carry_swept_.textures += s.textures;
    carry_swept_.bytes += s.bytes;
    const uint64_t refused = carry_refused_.load(std::memory_order_relaxed);
    if (g_debug && refused != carry_refused_logged_ && now - carry_refused_log_ms_ >= kCarryLogMs) {
        carry_refused_log_ms_ = now;
        logger::write("SECTEX-CARRY-REFUSED: %llu carried game textures not bound this session, the game had "
                      "released them (+%llu)",
            (unsigned long long)refused, (unsigned long long)(refused - carry_refused_logged_));
        carry_refused_logged_ = refused;
    }
    if (!carry_swept_.textures || now - carry_log_ms_ < kCarryLogMs) return;
    carry_log_ms_ = now;
    logger::write("SECTEX-CARRY-SWEEP: let go of %u game textures (%.1f MiB) the game had released",
        carry_swept_.textures, carry_swept_.bytes / kMiB);
    carry_swept_ = {};
}

uint16_t SectionTexturePublisher::PublishCarried(
    command_list* cmd_list, int dm, int comp, const DxilSrvRegs& ps_regs, uint16_t pushed, uint64_t ps_hash)
{
    const PsCarry& pc = g_command_lists.Gfx(cmd_list).ps_carry;
    const uint64_t gen = g_command_lists.Gen(cmd_list);
    device* dev = cmd_list->get_device();
    uint16_t carried = 0;
    for (unsigned r = 0; r < kSectionTexRegs; ++r) {
        if (ps_regs.reads(r) || ((pushed >> r) & 1u)) continue;
        const CarryKey key{ dm, comp, ps_hash, r };
        const PsCarry::Slot& s = pc.slot[r];
        const TableStart ts = s.table.handle && s.gen == gen ? TableStartOf(dev, s.table) : TableStart{};
        ResInfo ri;
        const bool listed = ts && g_descriptors.Find({ ts.heap, ts.base + s.offset }, ri) && g_resources.ViewedLive(ri);
        CarriedTexture ct;
        if (listed) {
            const uint32_t resident = g_tex_identity.HashOf(reinterpret_cast<uint64_t>(ri.res));
            const uint32_t hash =
                !resident || PortApi::TextureHashHasSections(resident) ? resident : g_tex_select.LodTargetOf(resident);
            ct.res = ri.res;
            ct.hash = hash && PortApi::TextureHashHasSections(hash) ? hash : resident;
            ct.fmt =
                ri.view_handle ? (unsigned)dev->get_resource_view_desc(resource_view{ ri.view_handle }).format : 0u;
            carry_memo_.Remember(key, ct.res, ct.hash, ct.fmt);
        }
        const CarryMemo::Recalled rc = listed ? CarryMemo::Recalled::None : carry_memo_.Recall(key, ct);
        const bool recalled = rc == CarryMemo::Recalled::Kept;
        const bool refused = rc == CarryMemo::Recalled::Released;
        if (refused) carry_refused_.fetch_add(1, std::memory_order_relaxed);
        if (listed || recalled) {
            PortApi::PushGameTexture('p', r, ct.res, ct.hash, ct.fmt);
            carried |= (uint16_t)(1u << r);
        }
        if (recalled) ct.res->Release();
        const unsigned src = listed ? 1u : recalled ? 2u : refused ? 3u : 0u;
        if (g_debug &&
            DiagChanged("SECTEX-CARRY",
                (int)(((unsigned)CompKey(dm, comp) * 16u + r) ^ (unsigned)(ps_hash * 0x71BA06FDB0877701ull >> 40)),
                (unsigned long long)ct.hash << 32 | ct.fmt << 2 | src))
            logger::write("SECTEX-CARRY f=%u mod=%d comp=%d ps-t%u ps=%016llx does not read it: %s%u -- %08x fmt=%u",
                g_frame_id, dm, comp, r, (unsigned long long)ps_hash,
                listed         ? "the list's last character draw that read it, frame "
                    : recalled ? "nothing on this list; remembered from frame "
                    : refused  ? "nothing on this list; NOT carried, the game released the one remembered from frame "
                               : "nothing on this list, nothing remembered, frame ",
                recalled || refused ? ct.frame : g_frame_id, ct.hash, ct.fmt);
    }
    return carried;
}

uint16_t SectionTexturePublisher::Publish(command_list* cmd_list, int dm, int comp, uint32_t rtv_count)
{
    const DxilSrvRegs ps_regs = g_pipelines.SrvRegs(g_command_lists.Gfx(cmd_list).gfx_pso, 'p');
    uint16_t pushed = 0;
    uint64_t ps_hash = 0;
    cmd_list->get_private_data(s_iid_ps_hash, &ps_hash);
    const uint64_t pass = TexLookPlaceOf(Mods().At(dm).wcl_ns.c_str(), comp, ps_hash);
    device* dev = cmd_list->get_device();
    ForEachPsTexture(
        cmd_list, g_debug, ps_regs, [](unsigned) { return true; },
        [&](const PsTexture& t) {
            const unsigned r = t.reg;
            const bool read = t.read;
            const TableStart& ts = t.ts;
            const ResInfo& ri = t.ri;
            const uint32_t resident = g_tex_identity.HashOf(reinterpret_cast<uint64_t>(ri.res));
            if (read && ps_regs.parsed && resident) {
                const uint32_t to = g_tex_look.AtPlace(pass, r, resident,
                    PortApi::TextureHashHasSections(resident) ? resident : g_tex_lod.Known(resident));
                if (to != 0) g_tex_look.LinkAtPlace(resident, to, (uint32_t)ri.res->GetDesc().Format);
            }
            const uint32_t hash =
                !resident || PortApi::TextureHashHasSections(resident) ? resident : g_tex_select.LodTargetOf(resident);
            const bool known = hash && PortApi::TextureHashHasSections(hash);
            if (!known && !read) return;
            if (read) {
                const unsigned fmt = ri.view_handle
                    ? (unsigned)dev->get_resource_view_desc(resource_view{ ri.view_handle }).format
                    : 0u;
                PortApi::PushGameTexture('p', r, ri.res, known ? hash : resident, fmt);
                pushed |= (uint16_t)(1u << r);
            }
            if (!known) return;
            if (g_debug) {
                bool appeared;
                {
                    std::lock_guard l(sectex_mutex_);
                    uint32_t& last = sectex_last_[(uint64_t)hash | (read ? 0ull : 1ull << 32)];
                    appeared = !last || g_frame_id - last > kSectexGap;
                    last = g_frame_id;
                }
                if (appeared || g_diag_arms.sectex_watch.load(std::memory_order_relaxed) > 0) {
                    char lod[24] = "";
                    if (hash != resident) sprintf_s(lod, " (its mip %08x)", resident);
                    logger::write(
                        "SECTEX f=%u mod=%d comp=%d ps-t%u rtv=%u: %08x%s res=%p at %llx+%u, written %u frame(s) "
                        "ago (src %u), ps=%016llx %s -- %s",
                        g_frame_id, dm, comp, r, rtv_count, hash, lod, (void*)ri.res, (unsigned long long)ts.heap,
                        ts.base + t.offset, g_frame_id - ri.wrote_frame, (unsigned)ri.wrote_src,
                        (unsigned long long)ps_hash,
                        !read                ? "does NOT read it: not published"
                            : ps_regs.parsed ? "reads it"
                                             : "(no PSV) published",
                        appeared ? "first sighting in 30+ frames" : "watch: a mod switched itself back on");
                }
            }
        });
    pushed |= PublishCarried(cmd_list, dm, comp, ps_regs, pushed, ps_hash);
    return pushed;
}

#ifdef WWMI_DEBUG
void SectionTexturePublisher::NoteRefTextures(const DrawArgs& da)
{
    if (!g_tex_ref_take.Watching()) return;
    command_list* const cmd_list = da.cmd_list;
    if (!SkinnedDraw(g_command_lists.Gfx(cmd_list))) return;
    ForEachPsTexture(
        cmd_list, false, g_pipelines.SrvRegs(g_command_lists.Gfx(cmd_list).gfx_pso, 'p'), [](unsigned) { return true; },
        [](const PsTexture& t) { g_tex_ref_take.Note(t.ri.res); });
}

void SectionTexturePublisher::NoteNamedRefTextures(command_list* cmd_list)
{
    if (!g_tex_ref_take.Watching()) return;
    ForEachPsTexture(
        cmd_list, false, g_pipelines.SrvRegs(g_command_lists.Gfx(cmd_list).gfx_pso, 'p'), [](unsigned) { return true; },
        [](const PsTexture& t) { g_tex_ref_take.NoteNamed(t.ri.res); });
}

TexDrawWatch g_tex_draw_watch;

bool TexDrawWatch::Key::operator<(const Key& o) const
{
    return std::tie(ps, vs, reg, hash, kind) < std::tie(o.ps, o.vs, o.reg, o.hash, o.kind);
}

void TexDrawWatch::Note(const DrawArgs& da)
{
    Record(da.cmd_list, da.vs_hash, da.index_count, DrawKind::Indexed);
}

void TexDrawWatch::NoteUnknown(command_list* cmd_list, uint32_t index_count)
{
    NoteBound(cmd_list, index_count, DrawKind::Indexed);
}

void TexDrawWatch::NoteNonIndexed(command_list* cmd_list, uint32_t vertex_count)
{
    NoteBound(cmd_list, vertex_count, DrawKind::NonIndexed);
}

void TexDrawWatch::NoteIndirect(command_list* cmd_list, uint32_t max_commands)
{
    NoteBound(cmd_list, max_commands, DrawKind::Indirect);
}

void TexDrawWatch::NoteBound(command_list* cmd_list, uint32_t count, DrawKind kind)
{
    if (!on_.load(std::memory_order_relaxed)) return;
    Record(cmd_list, DrawVsOrPso(cmd_list), count, kind);
}

void TexDrawWatch::Record(command_list* cmd_list, uint64_t vs_hash, uint32_t count, DrawKind kind)
{
    if (!on_.load(std::memory_order_relaxed)) return;
    uint32_t want = 0;
    {
        std::lock_guard l(mutex_);
        if (last_frame_ && g_frame_id > last_frame_) {
            on_.store(false, std::memory_order_relaxed);
            return;
        }
        want = hash_;
    }
    uint64_t ps = 0;
    cmd_list->get_private_data(s_iid_ps_hash, &ps);
    std::vector<std::pair<Key, Seen>> hits;
    ForEachPsTexture(
        cmd_list, false, g_pipelines.SrvRegs(g_command_lists.Gfx(cmd_list).gfx_pso, 'p'), [](unsigned) { return true; },
        [&](const PsTexture& t) {
            const uint64_t res = reinterpret_cast<uint64_t>(t.ri.res);
            const uint32_t hash = g_tex_identity.HashOf(res);
            if (want && hash != want) return;
            Seen s;
            s.draws = 1;
            s.count = count;
            TexInfo ti{};
            if (g_tex_identity.DimsOf(res, &ti)) {
                s.width = ti.width;
                s.height = ti.height;
                s.format = ti.format;
            }
            hits.push_back({ Key{ ps, vs_hash, t.reg, hash, kind }, s });
        });
    if (hits.empty() && !want) {
        Seen s;
        s.draws = 1;
        s.count = count;
        hits.push_back({ Key{ ps, vs_hash, kNoTexture, 0, kind }, s });
    }
    if (hits.empty()) return;
    std::lock_guard l(mutex_);
    if (!on_.load(std::memory_order_relaxed) || hash_ != want) return;
    for (const auto& [k, s] : hits) {
        Seen& d = seen_[k];
        if (d.draws)
            ++d.draws;
        else
            d = s;
        if (d.frames.empty() || d.frames.back().second + 1 < g_frame_id)
            d.frames.emplace_back(g_frame_id, g_frame_id);
        else if (d.frames.back().second < g_frame_id)
            d.frames.back().second = g_frame_id;
    }
}

std::string TexDrawWatch::Command(const std::vector<std::string>& args)
{
    std::lock_guard l(mutex_);
    if (args.size() == 1 && args[0] == "off") {
        on_.store(false);
        return "stopped; " + std::to_string(seen_.size()) + " finding(s) kept";
    }
    if (args.size() == 1) {
        const bool all = args[0] == "all";
        uint32_t hash = 0;
        if (!all) {
            char* end = nullptr;
            hash = (uint32_t)std::strtoul(args[0].c_str(), &end, 16);
            if (!end || *end || !hash) return "ERR not a texture hash: " + args[0];
        }
        hash_ = hash;
        last_frame_ = all ? g_frame_id + 1 : 0;
        seen_.clear();
        on_.store(true);
        logger::write("PIPE: texdraws %s", args[0].c_str());
        return all ? "recording every draw and its ps-t0..t8 for about two frames"
                   : "watching draws for texture " + args[0] + " at ps-t0..t8";
    }
    std::string out;
    for (const auto& [k, s] : seen_) {
        char b[192];
        const std::string reg = k.reg == kNoTexture ? "-" : std::to_string(k.reg);
        const char* const unit = k.kind == DrawKind::Indexed ? "indices"
            : k.kind == DrawKind::NonIndexed                 ? "vertices"
                                                             : "commands";
        std::snprintf(b, sizeof b,
            "ps=%016llx vs=%016llx t%s tex=%08x %ux%u fmt=%u draws=%u %s=%u frames=", (unsigned long long)k.ps,
            (unsigned long long)k.vs, reg.c_str(), k.hash, s.width, s.height, s.format, s.draws, unit, s.count);
        out += b;
        for (size_t i = 0; i < s.frames.size(); ++i) {
            std::snprintf(b, sizeof b, i ? ",%u-%u" : "%u-%u", s.frames[i].first, s.frames[i].second);
            out += b;
        }
        out += "\n";
    }
    if (seen_.empty())
        out = hash_ ? "nothing yet (a texture under 256x256 has no hash: try texdraws all)\n" : "nothing\n";
    out += on_.load() ? "(still recording)" : "(stopped)";
    return out;
}
#endif

namespace {

struct PlacelessDraw {
    uint64_t ib_va = 0;
    uint64_t vb_va = 0;
    uint64_t pso = 0;
    uint32_t first_index = 0;
    uint32_t index_count = 0;
    uint32_t frame = 0;

    bool Same(const PlacelessDraw& o) const
    {
        return ib_va == o.ib_va && vb_va == o.vb_va && pso == o.pso && first_index == o.first_index &&
               index_count == o.index_count;
    }
};

constexpr uint32_t kPlacelessFrames = 32;

PlacelessDraw& PlacelessSlot(const PlacelessDraw& d)
{
    thread_local PlacelessDraw t_placeless[256];
    uint64_t h = d.ib_va ^ (d.vb_va * 0xf80a99d607e94f9dull) ^ (d.pso >> 4) ^ d.first_index ^
                 ((uint64_t)d.index_count << 32);
    h ^= h >> 29;
    return t_placeless[h & 255];
}

} // namespace

void SectionTexturePublisher::NoteMeshPlaces(const DrawArgs& da, DrawMesh& mesh)
{
    const bool crawl = g_tex_crawl.On();
    if (!crawl && !g_tex_look.HasMeshPlaces()) return;
    command_list* const cmd_list = da.cmd_list;
    PlacelessDraw draw;
    {
        const auto& st = g_command_lists.Gfx(cmd_list);
        if (!SkinnedDraw(st)) return;
        draw.pso = st.gfx_pso;
    }
    const DrawMesh& bound = mesh.Bound(cmd_list);
    if (!bound.Complete()) return;
    draw.ib_va = bound.ib_va;
    draw.vb_va = bound.vb_va;
    draw.first_index = da.first_index;
    draw.index_count = da.index_count;
    PlacelessDraw& memo = PlacelessSlot(draw);
    if (!crawl && memo.Same(draw) && g_frame_id - memo.frame < kPlacelessFrames) return;
    const MeshHashes& seen = mesh.Hashes(da);
    if (!seen.Best() || (crawl && seen.counted && !seen.whole)) return;
    uint64_t ps_hash = 0;
    cmd_list->get_private_data(s_iid_ps_hash, &ps_hash);
    const auto pass_of = [&](uint32_t h) { return TexLookMeshPassOf(h, da.first_index, da.index_count, ps_hash); };
    const auto has_places = [&](uint32_t h) { return g_tex_look.MeshMask(pass_of(h), kSectionTexRegs) != 0; };
    const uint32_t named = crawl ? seen.Best() : seen.Named(has_places); // older files name the drawn hash
    const uint64_t pass = pass_of(named);
    const uint32_t mask = crawl ? ~0u : named ? g_tex_look.MeshMask(pass, kSectionTexRegs) : 0u;
    if (!mask) {
        draw.frame = g_frame_id;
        memo = draw;
        return;
    }
    const DxilSrvRegs ps_regs = g_pipelines.SrvRegs(g_command_lists.Gfx(cmd_list).gfx_pso, 'p');
    ForEachPsTexture(
        cmd_list, false, ps_regs, [&](unsigned r) { return ((mask >> r) & 1u) != 0; },
        [&](const PsTexture& t) {
            const uint32_t resident = g_tex_identity.HashOf(reinterpret_cast<uint64_t>(t.ri.res));
            if (!resident) return;
            const uint64_t place = TexLookSlotOf(pass, t.reg);
            if (crawl) {
                g_tex_crawl.Note(place, resident);
                return;
            }
            const uint32_t to = g_tex_look.AtMeshPlace(
                place, resident, PortApi::TextureHashHasSections(resident) ? resident : g_tex_lod.Known(resident));
            if (to != 0) g_tex_look.LinkAtPlace(resident, to, (uint32_t)t.ri.res->GetDesc().Format);
        });
}

// draw_skel_copies.cpp -- see draw_skel_copies.h.
#include "../addon_common.h"
#include "draw_skel_copies.h"
#include "draw_context.h"
#include "draw_toggles.h"
#include "../mods/game_cb_reader.h"
#include "../mods/mod_registry.h"
#include "../mods/port_section.h" // LogBudget
#include "../migoto/port_api.h"
#include <algorithm>
#include <map>
#include <utility>
#ifdef WWMI_DEBUG
#include "../migoto/dx12_bridge.h" // DumpDir
#include "../core/utils.h"
#include <cstdio>
#include <cwctype>
#endif
#include "../mods/mod_set.h"

SkeletonCopyTracker g_skel_copies;

struct SkeletonCopyTracker::PerSet : SetState {
    std::vector<SkelCopyMod> mods;
    std::map<std::pair<int, int>, CompBoneCb> comp_bone; // by mod, component
};

struct BoneCbAt {
    ID3D12Resource* res = nullptr;
    uint64_t va = 0;
    ID3D12Resource* obj_res = nullptr; // vs-cb2
    uint64_t obj_va = 0;
};

static bool SkelWhereOf(const void* ctx, float pos[3])
{
    const BoneCbAt& at = *static_cast<const BoneCbAt*>(ctx);
    if (!at.obj_res || !at.obj_va) return false;
    float m[16] = {};
    if (g_game_cbs.Snapshot(at.obj_res, at.obj_va, reinterpret_cast<uint8_t*>(m), sizeof m, true) < sizeof m)
        return false;
    std::copy(m + 12, m + 15, pos);
    return true;
}

static SkelBones SkelBonesOf(const void* ctx)
{
    const BoneCbAt& at = *static_cast<const BoneCbAt*>(ctx);
    SkelBones b;
    if (!at.res || !at.va) return b;
    float m[kSkelMatchBones * 12] = {};
    const uint32_t got = g_game_cbs.Snapshot(at.res, at.va, reinterpret_cast<uint8_t*>(m), sizeof m, true);
    b.n = got / 48;
    for (unsigned i = 0; i < b.n; ++i) {
        b.t[i * 3] = m[i * 12 + 3];
        b.t[i * 3 + 1] = m[i * 12 + 7];
        b.t[i * 3 + 2] = m[i * 12 + 11];
    }
    return b;
}

#ifdef WWMI_DEBUG
static std::string CompList(const std::vector<SkelCopyFrames::CompDraws>& comps, bool SkelCopyFrames::CompDraws::*pass)
{
    std::string s;
    for (size_t c = 0; c < comps.size(); ++c)
        if (comps[c].*pass) s += (s.empty() ? "" : ",") + std::to_string(c);
    return s.empty() ? "-" : s;
}
#endif

unsigned SkeletonCopyTracker::CopySlot(reshade::api::command_list* cl, int dm, int comp, ID3D12Resource* b4_res,
    uint64_t b4_va, uint8_t palettes, bool shadow, uint64_t vs_hash, bool* first_sight, unsigned* src)
{
    *first_sight = false;
    *src = 0;
    if ((!g_draw_toggles.skel_copies && !g_draw_toggles.skel_copies_one) || dm < 0 || comp < 0) return 0;
    const RootCbvBind obj = ObjectCbOf(cl);
    const uint64_t key = obj.va;
    if (!key) return 0;
    std::lock_guard l(mutex_);
    std::vector<SkelCopyMod>& mods = CurrentSet().State<PerSet>().mods;
    if (mods.size() <= (size_t)dm) mods.resize((size_t)dm + 1);
    SkelCopyMod& m = mods[dm];
    SkelCopyFrames& f = m.frames;
    if (!m.noted) {
        m.noted = true;
        *first_sight = true;
    }
    if (f.Off()) return 0;
    if (f.Frame() != g_frame_id) {
#ifdef WWMI_DEBUG
        if (ProbeArmed() && (f.Current().size() >= 2 || f.PrevKeys().size() >= 2))
            for (const SkelCopyFrames::Seen& e : f.Current())
                logger::report("SKCOPY-FRAME f=%u mod=%d skeleton #%u vs-cb2=%llx (+%zu joined) drew %s, shadow %s",
                    f.Frame(), dm, e.slot, (unsigned long long)e.key, e.keys.size(),
                    CompList(e.comps, &SkelCopyFrames::CompDraws::color).c_str(),
                    CompList(e.comps, &SkelCopyFrames::CompDraws::shadow).c_str());
#endif
        SkelFrameEnd end;
        f.Begin(g_frame_id, end);
        if (end.went_off)
            logger::write(
                "SKCOPIES mod=%d f=%u: for %u frames, %zu vs-cb2 addresses drew components no two of them share -- "
                "vs-cb2 does not tell this character's copies apart; they share one skeleton until the next load",
                dm, g_frame_id, end.oversplit, end.active);
        if (end.one_started && LogBudget("SKCOPIES-ONE", Mods().At(dm).wcl_ns, 16))
            logger::write("SKCOPIES-ONE mod=%d f=%u: a copy drawn without a known vertex shader was placed farther "
                          "than %.0f from every skeleton -- every copy reads the main copy's skeleton for %u frames",
                dm, g_frame_id, SkelCopyFrames::kLostRms, SkelCopyFrames::kOneFrames);
        if (f.Off()) return 0;
    }
#ifdef WWMI_DEBUG
    if (rec_until_ && g_frame_id >= rec_from_ && g_frame_id < rec_until_) {
        const std::wstring& ns = Mods().At(dm).wcl_ns;
        const auto hit = std::search(ns.begin(), ns.end(), rec_mod_.begin(), rec_mod_.end(),
            [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); });
        if (hit != ns.end()) {
            SkelCopyRecord& r = rec_.emplace_back();
            r.frame = g_frame_id;
            r.dm = dm;
            r.comp = comp;
            r.shadow = shadow ? 1 : 0;
            r.palettes = palettes | kSkelPalettesRecorded;
            r.key = key;
            r.b4_va = b4_va;
            r.vs = vs_hash;
            if (b4_res && b4_va)
                r.bone_bytes = g_game_cbs.Snapshot(b4_res, b4_va, reinterpret_cast<uint8_t*>(r.bone), sizeof r.bone, true);
            if (obj.res) r.cb2_bytes = g_game_cbs.Snapshot(obj.res, key, r.cb2, sizeof r.cb2, true);
        }
    }
#endif
    const BoneCbAt at{ b4_res, b4_va, obj.res, obj.va };
    const SkelCopyPick p = f.Assign(
        { key, b4_va, comp, shadow, vs_hash, SkelWhereOf, palettes }, SkelBonesOf, &at,
        g_draw_toggles.skel_copies_one);
    if (p.joined) {
        if (DiagOnce("SKCOPIES-JOINED", dm))
            logger::write(
                "SKCOPIES mod=%d comp=%d f=%u: vs-cb2 %llx is drawn with bone CB %llx, already drawn this frame "
                "under vs-cb2 %llx -- the same copy, on its skeleton #%u",
                dm, comp, g_frame_id, (unsigned long long)key, (unsigned long long)b4_va,
                (unsigned long long)p.joined_key, p.slot);
        if (ProbeArmed())
            logger::report(
                "SKCOPY f=%u mod=%d comp=%d vs-cb2=%llx cb4=%llx%s -> skeleton #%u (its bone CB was drawn under "
                "vs-cb2 %llx)",
                g_frame_id, dm, comp, (unsigned long long)key, (unsigned long long)b4_va, shadow ? " shadow" : "",
                p.slot, (unsigned long long)p.joined_key);
    }
    if (p.placed) {
        if (p.was != ~0u && p.was != p.slot && g_debug && LogBudget("SKCOPIES-MOVED", Mods().At(dm).wcl_ns, 64))
            logger::write(
                "SKCOPIES-MOVED mod=%d comp=%d f=%u: vs-cb2 %llx drew on skeleton #%u last frame, now on #%u (%s, rms %.3f)",
                dm, comp, g_frame_id, (unsigned long long)key, p.was, p.slot, p.why, p.rms);
        if (p.was == ~0u && p.prev_keys >= 2 && DiagOnce("SKCOPIES-NEWKEY", dm))
            logger::write(
                "SKCOPIES mod=%d comp=%d f=%u: vs-cb2 %llx was not drawn last frame -- with copies on screen, "
                "its address is new each frame, so only bones tell the copies apart",
                dm, comp, g_frame_id, (unsigned long long)key);
        if (p.slot && DiagOnce("SKCOPIES-SECOND", dm))
            logger::write(
                "SKCOPIES mod=%d comp=%d f=%u: another copy of this character (vs-cb2 %llx) -- it merges and draws "
                "with its own skeleton #%u",
                dm, comp, g_frame_id, (unsigned long long)key, p.slot);
        if (ProbeArmed())
            logger::report("SKCOPY f=%u mod=%d comp=%d vs-cb2=%llx cb4=%llx%s -> skeleton #%u (%s, rms %.3f)",
                g_frame_id, dm, comp, (unsigned long long)key, (unsigned long long)b4_va, shadow ? " shadow" : "",
                p.slot, p.why, p.rms);
    }
    if (p.one && p.placed && ProbeArmed())
        logger::report("SKCOPY f=%u mod=%d comp=%d vs-cb2=%llx one skeleton: %s (to the main copy %.3f)", g_frame_id,
            dm, comp, (unsigned long long)key, p.main ? "it holds the main copy's skeleton" : "it reads the main copy's skeleton",
            p.main_rms);
    if (!p.fresh && p.src != p.slot && ProbeArmed())
        logger::report("SKCOPY f=%u mod=%d comp=%d skeleton #%u was not merged last frame -- it reads #%u, the nearest "
                       "that was",
            g_frame_id, dm, comp, p.slot, p.src);
    if (p.shared_cb && DiagOnce("SKCOPIES-SHARED", dm))
        logger::write(
            "SKCOPIES mod=%d comp=%d f=%u: vs-cb2 %llx is drawn with two bone CBs (%llx, %llx) -- copies under "
            "one per-object address share one skeleton",
            dm, comp, g_frame_id, (unsigned long long)key, (unsigned long long)p.shared_cb, (unsigned long long)b4_va);
    *src = p.src;
    return p.slot;
}

#ifdef WWMI_DEBUG
std::string SkeletonCopyTracker::RecordCommand(const std::vector<std::string>& args)
{
    if (args.size() == 1 && args[0] == "off") {
        std::lock_guard l(mutex_);
        rec_until_ = 0;
        std::vector<SkelCopyRecord>().swap(rec_);
        return "skrec off";
    }
    if (args.size() == 2) {
        char* end = nullptr;
        const unsigned long frames = std::strtoul(args[0].c_str(), &end, 10);
        if (!end || *end || !frames) return "ERR not a frame count: " + args[0];
        std::lock_guard l(mutex_);
        std::vector<SkelCopyRecord>().swap(rec_);
        rec_mod_ = Wide(args[1]);
        rec_from_ = g_frame_id + 1;
        rec_until_ = rec_from_ + (uint32_t)frames;
        logger::write("PIPE: skrec f=%u..%u, mods whose namespace contains '%s'", rec_from_, rec_until_, args[1].c_str());
        return "recording f=" + std::to_string(rec_from_) + ".." + std::to_string(rec_until_) + " (B20 or B27 on)";
    }
    if (!args.empty()) return "ERR skrec <frames> <mod> | skrec | skrec off";
    std::vector<SkelCopyRecord> rows;
    uint32_t from = 0;
    uint32_t until = 0;
    {
        std::lock_guard l(mutex_);
        if (!rec_until_) return "no recording";
        if (g_frame_id < rec_until_)
            return "recording until f=" + std::to_string(rec_until_) + ", now f=" + std::to_string(g_frame_id) + ", " +
                std::to_string(rec_.size()) + " draws so far";
        rows.swap(rec_);
        from = rec_from_;
        until = rec_until_;
        rec_until_ = 0;
    }
    const std::wstring dir = MigotoPort::DumpDir() + L"\\pipe";
    CreateDirectoryW(MigotoPort::DumpDir().c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    wchar_t path[MAX_PATH];
    swprintf_s(path, L"%s\\skrec_f%u.bin", dir.c_str(), from);
    FILE* f = nullptr;
    _wfopen_s(&f, path, L"wb");
    if (!f) return "ERR cannot write " + Utf8(path);
    const uint32_t row_bytes = (uint32_t)sizeof(SkelCopyRecord);
    std::fwrite(kSkelRecordMagic, 1, sizeof kSkelRecordMagic, f);
    std::fwrite(&row_bytes, sizeof row_bytes, 1, f);
    const size_t wrote = rows.empty() ? 0 : std::fwrite(rows.data(), sizeof(SkelCopyRecord), rows.size(), f);
    std::fclose(f);
    logger::write("PIPE: skrec f=%u..%u -> %zu draws -> %S", from, until, wrote, path);
    return Utf8(path) + " (" + std::to_string(wrote) + " draws, f=" + std::to_string(from) + ".." +
        std::to_string(until) + ")";
}
#endif

void SkeletonCopyTracker::NoteComponentBone(int dm, int comp, uint64_t va)
{
    std::lock_guard<std::mutex> l(comp_bone_mutex_);
    CurrentSet().State<PerSet>().comp_bone[{ dm, comp }] = { va, g_frame_id };
}

uint64_t SkeletonCopyTracker::ComponentBone(int dm, int comp)
{
    std::lock_guard<std::mutex> l(comp_bone_mutex_);
    const std::map<std::pair<int, int>, CompBoneCb>& comp_bone = CurrentSet().State<PerSet>().comp_bone;
    const auto it = comp_bone.find({ dm, comp });
    if (it != comp_bone.end() && (uint32_t)(g_frame_id - it->second.frame) <= 2u) return it->second.va;
    return 0;
}

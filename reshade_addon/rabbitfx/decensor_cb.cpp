#include "decensor_cb.h"
#include "../addon/addon.h"
#include "../core/frame_clock.h"
#include "../core/log.h"
#include "../instrumentation/diag_gate.h"
#include "../mods/game_cb_reader.h"
#include <algorithm>
#include <cstring>
#include <mutex>

DecensorCbs g_decensor_cbs;

void DecensorCbs::NoteShader(uint64_t ps_hash, const std::vector<RfxOpacitySite>& sites)
{
    std::vector<Move> moves;
    for (const RfxOpacitySite& s : sites)
        if (s.a.reg != 0xFF && s.a.reg == s.b.reg)
            moves.push_back({ s.a.reg, s.a.row * 4u + (s.a.comp & 3u), s.b.row * 4u + (s.b.comp & 3u) });
    if (moves.empty()) return;
    std::unique_lock l(mutex_);
    moves_[ps_hash] = std::move(moves);
}

bool DecensorCbs::Unveil(uint64_t ps_hash, unsigned reg, uint32_t bytes, ID3D12Resource** res, uint64_t* va)
{
    std::shared_lock l(mutex_);
    const auto it = moves_.find(ps_hash);
    if (it == moves_.end()) return false;
    uint32_t need = 0;
    unsigned count = 0;
    for (const Move& m : it->second)
        if (m.reg == reg) {
            need = (std::max)({ need, m.to + 1, m.from + 1 });
            ++count;
        }
    if (!need) return false;
    const int key = (int)(uint32_t)(ps_hash ^ (ps_hash >> 32)) * 16 + (int)reg;
    if (need * 4 > bytes || !ring_.Ensure(g_addon.d3d12_device, kRingBytes)) {
        if (DiagOnce("DECENSOR-CB-SHORT", key))
            logger::write("DECENSOR-CB ps=%016llx ps-cb%u: NOT copied -- %s", (unsigned long long)ps_hash, reg,
                need * 4 > bytes ? "the shader declares the buffer shorter than its fade rows" : "no ring");
        return false;
    }
    const uint32_t slots = (bytes + CbRing::kSlot - 1) / CbRing::kSlot;
    uint64_t copy_va = 0;
    ID3D12Resource* copy_res = nullptr;
    uint8_t* const p = ring_.TakeSlots(slots, &copy_va, &copy_res);
    if (!p) return false;
    const uint32_t got = g_game_cbs.Snapshot(*res, *va, p, bytes);
    if (got < need * 4) {
        if (DiagOnce("DECENSOR-CB-UNREAD", key))
            logger::write("DECENSOR-CB ps=%016llx ps-cb%u: NOT copied -- the game's buffer read back %u of %u bytes",
                (unsigned long long)ps_hash, reg, got, need * 4);
        return false;
    }
    memset(p + got, 0, slots * CbRing::kSlot - got);
    float* const f = reinterpret_cast<float*>(p);
    for (const Move& m : it->second)
        if (m.reg == reg) f[m.to] = f[m.from];
    if (DiagOnce("DECENSOR-CB", key))
        logger::write("DECENSOR-CB f=%u ps=%016llx ps-cb%u: the sections read a copy, %u fixed opacity site(s) "
                      "as the decensored shader reads them",
            g_frame_id, (unsigned long long)ps_hash, reg, count);
    *res = copy_res;
    *va = copy_va;
    return true;
}

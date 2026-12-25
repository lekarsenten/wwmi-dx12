// skel_copy_match.cpp -- see skel_copy_match.h.
#include "skel_copy_match.h"
#include <algorithm>
#include <cmath>

double SkelBonesRms(const SkelBones& a, const SkelBones& b)
{
    const unsigned n = a.n < b.n ? a.n : b.n;
    double d = 0;
    unsigned used = 0;
    for (unsigned i = 0; i < n; ++i) {
        double bone = 0;
        for (unsigned k = i * 3; k < i * 3 + 3; ++k) bone += (double)(a.t[k] - b.t[k]) * (a.t[k] - b.t[k]);
        if (!std::isfinite(bone)) continue;
        d += bone;
        ++used;
    }
    if (!used) return -1.0;
    return std::sqrt(d / used);
}

bool SkelCopyFrames::Begin(uint32_t frame, SkelFrameEnd& end)
{
    if (started_ && frame == frame_) return false;
    const bool closed = started_;
    if (started_) Roll(end);
    started_ = true;
    frame_ = frame;
    return closed;
}

void SkelCopyFrames::Roll(SkelFrameEnd& end)
{
    std::vector<uint8_t> motion;
    std::vector<std::vector<SkelBones>> step;
    for (size_t i = 0; i < cur_.size(); ++i) {
        const Seen& e = cur_[i];
        if (motion.size() <= e.slot) motion.resize(e.slot + 1, kMotionUnknown);
        if (step.size() <= e.slot) step.resize(e.slot + 1);
        step[e.slot].resize(e.cb4.size());
        double worst = -1;
        for (size_t c = 0; c < e.cb4.size(); ++c) {
            if (!e.cb4[c].va || !WonClaim(i, c)) continue;
            const SkelBones& before = prev_bones_[e.cb4[c].claim][c];
            const SkelBones& now = e.cb4[c].bones;
            const double r = SkelBonesRms(now, before);
            worst = r > worst ? r : worst;
            if (!before.n || before.n != now.n) continue;
            SkelBones& s = step[e.slot][c];
            s.n = now.n;
            for (unsigned k = 0; k < now.n * 3; ++k) s.t[k] = now.t[k] - before.t[k];
        }
        motion[e.slot] = worst < 0 ? kMotionUnknown : worst < kStillRms ? kMotionStill : kMotionMoving;
    }
    prev_motion_.swap(motion);
    prev_step_.swap(step);
    prev_slots_.clear();
    prev_bones_.clear();
    size_t comps = 0;
    size_t active = 0;
    for (const Seen& e : cur_) {
        prev_slots_.push_back(e.slot);
        if (last_vss_.size() <= e.slot) last_vss_.resize(e.slot + 1);
        last_vss_[e.slot] = e.vss;
        if (last_merged_.size() <= e.slot) last_merged_.resize(e.slot + 1);
        last_merged_[e.slot] = e.comps;
        if (last_pos_.size() <= e.slot) last_pos_.resize(e.slot + 1);
        if (e.has_pos) {
            std::copy(e.pos, e.pos + 3, last_pos_[e.slot].pos);
            last_pos_[e.slot].has = true;
        }
        comps = e.cb4.size() > comps ? e.cb4.size() : comps;
        for (const Cb& cb : e.cb4)
            if (cb.va) {
                ++active;
                break;
            }
    }
    size_t most = 0;
    for (size_t c = 0; c < comps; ++c) {
        size_t n = 0;
        for (const Seen& e : cur_)
            if (c < e.cb4.size() && e.cb4[c].va) ++n;
        most = n > most ? n : most;
    }
    oversplit_ = (most && active > most) ? oversplit_ + 1 : 0;
    if (oversplit_ >= kOversplitFrames) {
        off_ = true;
        end.went_off = true;
        end.oversplit = oversplit_;
        end.active = active;
    }
    unsigned top = 0;
    for (const Seen& e : cur_) top = e.slot > top ? e.slot : top;
    if (!cur_.empty()) prev_bones_.assign(top + 1, std::vector<SkelBones>());
    for (const Seen& e : cur_) {
        std::vector<SkelBones>& pb = prev_bones_[e.slot];
        pb.resize(e.cb4.size());
        for (size_t c = 0; c < e.cb4.size(); ++c)
            if (e.cb4[c].va) pb[c] = e.cb4[c].bones;
    }
    prev_keys_.clear();
    for (const Seen& e : cur_) {
        prev_keys_.emplace_back(e.key, e.slot);
        for (const uint64_t k : e.keys) prev_keys_.emplace_back(k, e.slot);
    }
    size_t most_passes = 0;
    bool main_seen = false;
    for (const Seen& e : cur_) {
        most_passes = e.vss.size() > most_passes ? e.vss.size() : most_passes;
        for (const uint64_t v : e.vss)
            main_seen = main_seen || std::find(main_vss_.begin(), main_vss_.end(), v) != main_vss_.end();
    }
    main_held_ = held_frames_ < kHeldFrames && !main_vss_.empty() && !main_seen;
    held_frames_ = main_held_ ? held_frames_ + 1 : 0;
    if (!main_held_) {
        main_vss_.clear();
        for (const Seen& e : cur_)
            if (e.vss.size() == most_passes && most_passes > 1) {
                main_vss_ = e.vss;
                break;
            }
    }
    const size_t none = cur_.size();
    std::vector<size_t> main(comps, none);
    for (size_t c = 0; c < comps && !main_held_; ++c) {
        double nearest = -1;
        for (size_t i = 0; i < cur_.size(); ++i) {
            if (c >= cur_[i].cb4.size() || !cur_[i].cb4[c].va) continue;
            const double r = MainRms(cur_[i].cb4[c].bones, (int)c);
            const size_t best = main[c] == none ? 0 : cur_[main[c]].vss.size();
            if (main[c] == none || cur_[i].vss.size() > best ||
                (cur_[i].vss.size() == best && r >= 0 && (nearest < 0 || r < nearest))) {
                nearest = r;
                main[c] = i;
            }
        }
    }
    if (main_bones_.size() < comps) main_bones_.resize(comps);
    if (main_step_.size() < comps) main_step_.resize(comps);
    if (main_slots_.size() < comps) main_slots_.resize(comps, ~0u);
    for (size_t c = 0; c < main_slots_.size() && !main_held_; ++c) {
        if (c >= comps || main[c] == none) {
            main_slots_[c] = ~0u;
            continue;
        }
        const SkelBones& now = cur_[main[c]].cb4[c].bones;
        SkelBones moved;
        if (main_bones_[c].n == now.n) {
            moved.n = now.n;
            for (unsigned k = 0; k < now.n * 3; ++k) moved.t[k] = now.t[k] - main_bones_[c].t[k];
        }
        main_bones_[c] = now;
        main_step_[c] = moved;
        main_slots_[c] = cur_[main[c]].slot;
    }
    end.one_started = one_started_;
    one_started_ = false;
    if (!lost_now_ && one_left_) --one_left_;
    lost_now_ = false;
    cur_.clear();
}

bool SkelCopyFrames::Predicted(unsigned slot, int comp, SkelBones& out) const
{
    if (comp < 0 || slot >= prev_bones_.size() || (size_t)comp >= prev_bones_[slot].size()) return false;
    out = prev_bones_[slot][comp];
    if (!out.n) return false;
    if (slot < prev_step_.size() && (size_t)comp < prev_step_[slot].size()) {
        const SkelBones& s = prev_step_[slot][comp];
        if (s.n == out.n)
            for (unsigned k = 0; k < out.n * 3; ++k) out.t[k] += s.t[k];
    }
    return true;
}

unsigned SkelCopyFrames::Nearest(const SkelBones& b, int comp, double* rms) const
{
    unsigned at = ~0u;
    *rms = -1;
    for (unsigned k : prev_slots_) {
        SkelBones ahead;
        if (!Predicted(k, comp, ahead)) continue;
        const double r = SkelBonesRms(b, ahead);
        if (r >= 0 && (*rms < 0 || r < *rms)) {
            *rms = r;
            at = k;
        }
    }
    return at;
}

double SkelCopyFrames::MainRms(const SkelBones& b, int comp) const
{
    if (comp < 0 || (size_t)comp >= main_bones_.size() || !main_bones_[comp].n) return -1;
    SkelBones ahead = main_bones_[comp];
    if ((size_t)comp < main_step_.size() && main_step_[comp].n == ahead.n)
        for (unsigned k = 0; k < ahead.n * 3; ++k) ahead.t[k] += main_step_[comp].t[k];
    return SkelBonesRms(b, ahead);
}

bool SkelCopyFrames::WonClaim(size_t seen, size_t comp) const
{
    const Cb& mine = cur_[seen].cb4[comp];
    if (mine.claim == ~0u || mine.claim >= prev_bones_.size() || comp >= prev_bones_[mine.claim].size()) return false;
    for (size_t j = 0; j < cur_.size(); ++j) {
        if (j == seen || comp >= cur_[j].cb4.size()) continue;
        const Cb& o = cur_[j].cb4[comp];
        if (!o.va || o.claim != mine.claim) continue;
        if (o.claim_rms < mine.claim_rms || (o.claim_rms == mine.claim_rms && j < seen)) return false;
    }
    return true;
}

unsigned SkelCopyFrames::PrevSlotOf(uint64_t key) const
{
    unsigned s = ~0u;
    for (const auto& pk : prev_keys_)
        if (pk.first == key) s = pk.second;
    return s;
}

SkelCopyPick SkelCopyFrames::Assign(const SkelCopyDraw& d, BonesFn bones, const void* ctx, bool force_one)
{
    SkelCopyPick p;
    p.prev_keys = prev_keys_.size();
    SkelBones mine;
    bool have_mine = false;
    auto read = [&]() -> const SkelBones& {
        if (!have_mine) {
            mine = bones(ctx);
            have_mine = true;
        }
        return mine;
    };
    size_t at = cur_.size();
    if (d.b4_va)
        for (size_t i = 0; i < cur_.size(); ++i) {
            Seen& o = cur_[i];
            if (std::find(o.cb4_drawn.begin(), o.cb4_drawn.end(), d.b4_va) == o.cb4_drawn.end()) continue;
            at = i;
            if (o.key != d.key && std::find(o.keys.begin(), o.keys.end(), d.key) == o.keys.end()) {
                o.keys.push_back(d.key);
                p.joined = true;
                p.joined_key = o.key;
            }
            break;
        }
    for (size_t i = 0; at == cur_.size() && i < cur_.size(); ++i)
        if (cur_[i].key == d.key) at = i;
    for (size_t i = 0; at == cur_.size() && i < cur_.size(); ++i)
        if (std::find(cur_[i].keys.begin(), cur_[i].keys.end(), d.key) != cur_[i].keys.end()) at = i;
    auto drew_vs = [&](unsigned k) {
        return k < last_vss_.size() && std::find(last_vss_[k].begin(), last_vss_[k].end(), d.vs) != last_vss_[k].end();
    };
    bool vs_known = false;
    for (unsigned k = 0; k < last_vss_.size(); ++k) vs_known = vs_known || (d.vs && drew_vs(k));
    auto same_shaders = [&](unsigned k) { return !vs_known || drew_vs(k); };
    p.was = PrevSlotOf(d.key);
    if (p.was != ~0u && !same_shaders(p.was)) p.was = ~0u;
    if (at == cur_.size() && p.was != ~0u)
        for (size_t i = 0; i < cur_.size(); ++i)
            if (cur_[i].slot == p.was && PrevSlotOf(cur_[i].key) == p.was) {
                at = i;
                cur_[i].keys.push_back(d.key);
                break;
            }
    if (at == cur_.size()) {
        std::vector<char> taken;
        for (const Seen& e : cur_) {
            if (taken.size() <= e.slot) taken.resize(e.slot + 1, 0);
            taken[e.slot] = 1;
        }
        const bool one = force_one || one_left_;
        const bool main_vs = d.vs && std::find(main_vss_.begin(), main_vss_.end(), d.vs) != main_vss_.end();
        auto free_slot = [&](unsigned k) {
            if ((one || (!main_vs && !main_vss_.empty())) &&
                std::find(main_slots_.begin(), main_slots_.end(), k) != main_slots_.end())
                return false;
            return k >= taken.size() || !taken[k];
        };
        auto still = [&](unsigned k) { return k < prev_motion_.size() && prev_motion_[k] == kMotionStill; };
        unsigned slot = ~0u;
        double best = -1;
        bool bones_ruled_out = false;
        const char* why = "a new copy";
        if (p.was != ~0u && free_slot(p.was)) {
            slot = p.was;
            why = "its skeleton of last frame";
        }
        float here[3] = {};
        const bool have_here = d.where && d.where(ctx, here);
        auto apart = [&](unsigned k) {
            if (!have_here || k >= last_pos_.size() || !last_pos_[k].has) return 0.0;
            double s = 0;
            for (int i = 0; i < 3; ++i) s += (here[i] - last_pos_[k].pos[i]) * (here[i] - last_pos_[k].pos[i]);
            return std::sqrt(s);
        };
        if (slot == ~0u && !prev_bones_.empty() && d.b4_va) {
            double best_score = -1;
            for (unsigned k : prev_slots_) {
                SkelBones ahead;
                if (!free_slot(k) || !same_shaders(k) || !Predicted(k, d.comp, ahead)) continue;
                const double r = SkelBonesRms(read(), ahead);
                if (r < 0) continue;
                if (still(k) && r >= kStillRms) {
                    bones_ruled_out = true;
                    continue;
                }
                const double score = r + kApartWeight * apart(k);
                if (best_score < 0 || score < best_score) {
                    best_score = score;
                    best = r;
                    slot = k;
                }
            }
            if (slot != ~0u)
                why = best < kStillRms ? "the same pose as last frame"
                                       : "nearest to last frame's bones moved on by their last step, still copies left out";
            if (slot != ~0u && d.vs && !vs_known && best > kLostRms) {
                slot = ~0u;
                bones_ruled_out = true;
            }
        }
        if (slot == ~0u && !bones_ruled_out)
            for (unsigned k : prev_slots_)
                if (free_slot(k) && same_shaders(k)) {
                    slot = k;
                    why = "the copy of last frame";
                    break;
                }
        if (slot == ~0u && vs_known)
            for (unsigned k = 0; k < last_vss_.size(); ++k)
                if (free_slot(k) && drew_vs(k)) {
                    slot = k;
                    why = "the skeleton that last drew its shader";
                    break;
                }
        if (slot == ~0u) {
            auto drawn_last = [&](unsigned k) {
                return std::find(prev_slots_.begin(), prev_slots_.end(), k) != prev_slots_.end();
            };
            slot = 0;
            while (!free_slot(slot) || drawn_last(slot)) ++slot;
        }
        cur_.push_back(Seen{});
        cur_.back().key = d.key;
        cur_.back().slot = slot;
        std::copy(here, here + 3, cur_.back().pos);
        cur_.back().has_pos = have_here;
        at = cur_.size() - 1;
        p.placed = true;
        p.why = why;
        p.rms = best;
        if (best > kLostRms && !d.vs) {
            lost_now_ = true;
            one_started_ = one_started_ || !one_left_;
            one_left_ = kOneFrames;
        }
    }
    if (p.placed && d.b4_va) p.main_rms = MainRms(read(), d.comp);
    Seen& e = cur_[at];
    p.slot = e.slot;
    p.fresh = std::find(prev_slots_.begin(), prev_slots_.end(), e.slot) != prev_slots_.end();
    p.src = p.fresh ? e.slot : 0;
    if (!p.fresh && d.b4_va) {
        double r = -1;
        const unsigned k = Nearest(read(), d.comp, &r);
        if (k != ~0u) p.src = k;
    }
    if (d.comp >= 0) {
        if (e.comps.size() <= (size_t)d.comp) e.comps.resize((size_t)d.comp + 1);
        CompDraws& c = e.comps[d.comp];
        if (!c.Any()) {
            c.no_cb3 = !(d.palettes & 1);
            c.no_cb4 = !(d.palettes & 2);
        }
        (d.shadow ? c.shadow : c.color) = true;
    }
    if (d.vs && std::find(e.vss.begin(), e.vss.end(), d.vs) == e.vss.end()) e.vss.push_back(d.vs);
    if (d.b4_va && std::find(e.cb4_drawn.begin(), e.cb4_drawn.end(), d.b4_va) == e.cb4_drawn.end())
        e.cb4_drawn.push_back(d.b4_va);
    if (!d.shadow && d.b4_va && d.comp >= 0) {
        if (e.cb4.size() <= (size_t)d.comp) e.cb4.resize((size_t)d.comp + 1);
        if (!e.cb4[d.comp].va) {
            Cb& cb = e.cb4[d.comp];
            cb.va = d.b4_va;
            cb.bones = read();
            cb.claim = Nearest(cb.bones, d.comp, &cb.claim_rms);
        } else if (e.cb4[d.comp].va != d.b4_va) {
            p.shared_cb = e.cb4[d.comp].va;
        }
    }
    const unsigned main_slot = (d.comp >= 0 && (size_t)d.comp < main_slots_.size()) ? main_slots_[d.comp] : ~0u;
    const bool main_ok = main_slot != ~0u &&
        (std::find(prev_slots_.begin(), prev_slots_.end(), main_slot) != prev_slots_.end()) != main_held_;
    CompDraws last;
    if (p.fresh && d.comp >= 0 && e.slot < last_merged_.size() && (size_t)d.comp < last_merged_[e.slot].size())
        last = last_merged_[e.slot][d.comp];
    const bool merged = last.Any();
    const bool no_bones = (d.palettes & 2) ? last.no_cb4 : (d.palettes & 1) ? last.no_cb3 : false;
    if (main_ok && (force_one || one_left_ || !merged || no_bones)) {
        p.one = true;
        p.main = e.slot == main_slot;
        p.src = main_slot;
    }
    return p;
}

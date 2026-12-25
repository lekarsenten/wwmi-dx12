#pragma once
// Which copy of a character a draw belongs to, frame by frame (B20), without D3D: draw_skel_copies.cpp feeds it each
// draw's per-object CB, bone CB and bones; tools/skel_copy_check runs it on made-up frames.
#include <cstdint>
#include <utility>
#include <vector>

constexpr unsigned kSkelMatchBones = 32;
struct SkelBones {
    unsigned n = 0;
    float t[kSkelMatchBones * 3] = {};
};
double SkelBonesRms(const SkelBones& a, const SkelBones& b); // -1 = no bones to compare

struct SkelCopyDraw {
    uint64_t key = 0;   // the draw's per-object CB (vs-cb2) address
    uint64_t b4_va = 0; // the CB holding its bone palette (vs-cb4, or vs-cb3 for some shaders), 0 = none
    int comp = 0;
    bool shadow = false;
    uint64_t vs = 0; // its vertex shader: the body is drawn by every pass, copies of it by few
    // Where the game puts it (vs-cb2 row 3), read from the Assign context only when it is placed; null = unknown.
    bool (*where)(const void* ctx, float pos[3]) = nullptr;
    // Bit 0: its vs-cb3 holds a bone palette, bit 1: its vs-cb4; both when not known. It skins with vs-cb4 when that
    // holds one (vs-cb3 is then last frame's bones), else with vs-cb3.
    uint8_t palettes = 3;
};

// One draw as the matcher got it, in draw order: K7 `skrec` writes them, skel_copy_check replays them. SKREC2:
// `bone` from the CB holding the palette; SKREC1 (the same rows): always from vs-cb4.
constexpr char kSkelRecordMagic[8] = { 'S', 'K', 'R', 'E', 'C', '2', 0, 0 };
constexpr char kSkelRecordMagicCb4[8] = { 'S', 'K', 'R', 'E', 'C', '1', 0, 0 };
constexpr uint16_t kSkelPalettesRecorded = 0x8000;
struct SkelCopyRecord {
    uint32_t frame = 0;
    int32_t dm = 0;
    int32_t comp = 0;
    uint16_t shadow = 0;
    uint16_t palettes = 0; // SkelCopyDraw::palettes | kSkelPalettesRecorded; 0 in older recordings
    uint64_t key = 0;
    uint64_t b4_va = 0;
    uint64_t vs = 0;
    uint32_t bone_bytes = 0; // read of `bone`, 3x4 rows
    uint32_t cb2_bytes = 0;  // read of `cb2`
    float bone[kSkelMatchBones * 12] = {};
    uint8_t cb2[1024] = {};
};

struct SkelCopyPick {
    unsigned slot = 0;
    bool fresh = false;  // the slot was drawn in the mod's previous drawn frame, so its merged skeleton is from then
    unsigned src = 0;    // the skeleton the draw reads: its slot when fresh, else the nearest one merged last frame
    bool placed = false; // the first draw of this copy this frame
    bool joined = false; // placed by a bone CB already drawn this frame under another vs-cb2
    uint64_t joined_key = 0;
    unsigned was = ~0u; // the slot this vs-cb2 drew on last frame
    const char* why = "";
    double rms = -1;
    size_t prev_keys = 0;   // vs-cb2 addresses drawn last frame
    uint64_t shared_cb = 0; // another bone CB this copy already drew this component with, this frame
    bool one = false;       // it reads the main copy's skeleton of last frame (src) and still merges its own: B27,
                            // the bones-only fallback, or a copy whose skeleton did not merge this component last frame
    bool main = false;      // with `one`: this draw's copy holds the main pose of its component
    double main_rms = -1;   // placed: its distance to the main pose's predicted bones, -1 = not compared
};

struct SkelFrameEnd {
    bool went_off = false;
    bool one_started = false; // the bones stopped telling apart copies no shader tells apart: one skeleton for a while
    unsigned oversplit = 0;
    size_t active = 0;
};

class SkelCopyFrames {
public:
    using BonesFn = SkelBones (*)(const void* ctx);
    struct Cb {
        uint64_t va = 0;
        SkelBones bones; // read at the draw: by the next frame the game may have released the CB
        unsigned claim = ~0u; // last frame's skeleton nearest to these bones, whoever holds it now
        double claim_rms = -1;
    };
    // What a copy drew of one component in a frame.
    struct CompDraws {
        bool color = false;
        bool shadow = false;
        // Its first draw, the one the mod merges, had no bones in vs-cb3 / vs-cb4.
        bool no_cb3 = false;
        bool no_cb4 = false;

        bool Any() const { return color || shadow; }
    };
    struct Seen {
        uint64_t key = 0;
        unsigned slot = 0;
        std::vector<Cb> cb4; // by component
        std::vector<uint64_t> keys;
        std::vector<uint64_t> cb4_drawn;
        std::vector<CompDraws> comps; // by component
        std::vector<uint64_t> vss; // vertex shaders drawn with this frame, joined vs-cb2 addresses included
        float pos[3] = {};         // where its first draw was put
        bool has_pos = false;
    };
    struct Place {
        float pos[3] = {};
        bool has = false;
    };

    // Starts `frame` when it is not the current one; true = the previous frame was closed.
    bool Begin(uint32_t frame, SkelFrameEnd& end);
    // force_one: one skeleton whatever the bones say, as DX11 draws it, always merged by the same copy.
    SkelCopyPick Assign(const SkelCopyDraw& d, BonesFn bones, const void* ctx, bool force_one = false);
    bool Off() const { return off_; }
    uint32_t Frame() const { return frame_; }
    const std::vector<Seen>& Current() const { return cur_; }
    const std::vector<std::pair<uint64_t, unsigned>>& PrevKeys() const { return prev_keys_; }

    static constexpr unsigned kOversplitFrames = 3;
    static constexpr double kStillRms = 0.001;
    static constexpr double kApartWeight = 10; // placement: 1 apart in place counts as 10 in bones
    static constexpr uint8_t kMotionUnknown = 0;
    static constexpr uint8_t kMotionMoving = 1;
    static constexpr uint8_t kMotionStill = 2; // the same bones as the frame before
    static constexpr unsigned kHeldFrames = 120; // drawn frames the main copy may be away before another takes over
    static constexpr double kLostRms = 200;      // a copy placed this far from every skeleton: the bones cannot follow
    static constexpr unsigned kOneFrames = 240;  // frames of one skeleton after the bones last could not follow

private:
    void Roll(SkelFrameEnd& end);
    unsigned PrevSlotOf(uint64_t key) const;
    bool Predicted(unsigned slot, int comp, SkelBones& out) const; // last frame's bones moved on by their last step
    unsigned Nearest(const SkelBones& b, int comp, double* rms) const; // over last frame's skeletons, ~0u = none
    bool WonClaim(size_t seen, size_t comp) const;
    double MainRms(const SkelBones& b, int comp) const; // to the main copy's predicted bones, -1 = none to compare

    uint32_t frame_ = 0;
    bool started_ = false;
    bool off_ = false;
    unsigned oversplit_ = 0;
    std::vector<Seen> cur_;
    std::vector<unsigned> prev_slots_;
    std::vector<std::vector<SkelBones>> prev_bones_; // by skeleton, then component
    std::vector<std::vector<SkelBones>> prev_step_;  // the same, how far they moved from the frame before
    std::vector<uint8_t> prev_motion_; // by skeleton: what its bones did between the last two drawn frames
    std::vector<std::pair<uint64_t, unsigned>> prev_keys_; // last frame's vs-cb2 -> skeleton, joined ones included
    std::vector<SkelBones> main_bones_;  // the main pose by component, as last drawn
    std::vector<SkelBones> main_step_;   // how far they moved from the frame before
    // By skeleton: the vertex shaders it was drawn with, the last frame it was drawn. A copy whose first draw's shader
    // one of them drew goes on one of those: the nearest bones among those drawn last frame, else the first free.
    std::vector<std::vector<uint64_t>> last_vss_;
    // By skeleton, then component: what it merged the last frame it was drawn. Merged from a register holding no bones,
    // the skeleton made of that register has none.
    std::vector<std::vector<CompDraws>> last_merged_;
    // By skeleton: where its copy was put the last frame it was drawn. Copies with the same shaders whose bones move
    // (afterimages, 300 apart) are told apart by it: placement weighs bones plus this distance.
    std::vector<Place> last_pos_;
    bool lost_now_ = false; // this frame placed a copy drawn without a known shader the bones could not follow
    unsigned one_left_ = 0;
    bool one_started_ = false; // one_left_ went from 0 this frame
    // By component: the skeleton last frame's main copy merged it into: the copy drawn with the most vertex shaders
    // (the body: every pass), between equals the one nearest the main pose moved on by its step; ~0u = not drawn.
    std::vector<unsigned> main_slots_;
    // The vertex shaders of the main copy, the last frame it was drawn: a copy whose first draw has none of them (a
    // portrait, an overlay) is not placed on the main skeletons.
    std::vector<uint64_t> main_vss_;
    bool main_held_ = false; // no copy last frame drew with any of them: the main copy was off screen, its skeletons
                             // stay the main ones and every copy reads them
    unsigned held_frames_ = 0;
};

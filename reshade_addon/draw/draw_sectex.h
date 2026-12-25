#pragma once
// The textures a component section sees: the game's at the draw's ps-tN published to their engine for the
// section's `ps-tN` reads, the ones the list carried from its last character draw, and where a game character
// draw binds each texture (for the crawl and the look-alike seed).
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <d3d12.h>
#include <reshade.hpp>
#include "draw_context.h"
#include "../hooks/dxil_psv.h" // DxilSrvRegs
#include "../instrumentation/diag_gate.h"

class SectionTexturePublisher {
public:
    // Which textures a character draw read at ps-t0..t8, kept per list as DX11 keeps its slots.
    void CarryPsReads(const DrawArgs& da);
    // Where a game character draw binds each texture: recorded while crawling, linked from a seed.
    void NoteMeshPlaces(const DrawArgs& da, DrawMesh& mesh);
    // A21: the textures a game character draw reads, while a reference take collects them.
    WWMI_DEBUG_FN void NoteRefTextures(const DrawArgs& da) WWMI_DEBUG_BODY();
    // A21: the textures any draw reads that a section names, indexed or not.
    WWMI_DEBUG_FN void NoteNamedRefTextures(reshade::api::command_list* cmd_list) WWMI_DEBUG_BODY();
    // The draw's textures published for the section; the registers pushed, as a mask.
    uint16_t Publish(reshade::api::command_list* cmd_list, int dm, int comp, uint32_t rtv_count);

    // The game's textures the carry memo of the current mod set references.
    struct Held {
        unsigned textures = 0;
        uint64_t bytes = 0;
        unsigned alone = 0; // the game released them: only the memo keeps them
        uint64_t alone_bytes = 0;
    };
    Held CarryHeld();
    // Once a second: lets go of carried textures the game has released and no carry has used for a while.
    void SweepCarry();
    struct SweptTotal {
        uint64_t textures = 0;
        uint64_t bytes = 0;
    };
    SweptTotal CarrySweptTotal() const;

private:
    struct Swept {
        unsigned textures = 0;
        uint64_t bytes = 0;
    };
    static constexpr uint64_t kCarryIdleMs = 60000; // unused this long after the game released it
    static constexpr uint64_t kCarrySweepMs = 1000;
    static constexpr uint64_t kCarryLogMs = 30000;
    struct CarryKey {
        int dm = 0;
        int comp = 0;
        uint64_t ps = 0;
        unsigned reg = 0;
        bool operator<(const CarryKey& o) const;
    };
    struct CarriedTexture {
        ID3D12Resource* res = nullptr;
        uint32_t hash = 0;
        unsigned fmt = 0;
        uint32_t frame = 0;
        uint64_t used_ms = 0; // last Remember or Recall
    };
    // What the list carry last published for one component's pass and register, referenced; one the game has
    // released is not carried again.
    class CarryMemo {
    public:
        enum class Recalled {
            None,
            Kept, // out holds a reference the caller releases
            Released, // the game had released it: forgotten, out names it without a reference
        };
        void Remember(const CarryKey& k, ID3D12Resource* res, uint32_t hash, unsigned fmt);
        Recalled Recall(const CarryKey& k, CarriedTexture& out);
        Held Count();
        Swept Sweep(uint64_t now_ms);

    private:
        struct PerSet;
        std::mutex mutex_;
    };
    static constexpr uint32_t kSectexGap = 30; // frames unseen before a texture's next sighting is logged again
    uint16_t PublishCarried(reshade::api::command_list* cmd_list, int dm, int comp, const DxilSrvRegs& ps_regs,
        uint16_t pushed, uint64_t ps_hash);

    std::mutex sectex_mutex_;
    std::unordered_map<uint64_t, uint32_t> sectex_last_; // hash | unread << 32 -> last frame a section saw it
    CarryMemo carry_memo_;
    uint64_t carry_sweep_ms_ = 0;
    uint64_t carry_log_ms_ = 0;
    Swept carry_swept_;
    std::atomic<uint64_t> carry_total_textures_{ 0 };
    std::atomic<uint64_t> carry_total_bytes_{ 0 };
    std::atomic<uint64_t> carry_refused_{ 0 };
    uint64_t carry_refused_logged_ = 0;
    uint64_t carry_refused_log_ms_ = 0;
};
extern SectionTexturePublisher g_section_textures;

// Debug pipe `texdraws`: the textures draws read at ps-t0..t8 -- indexed, not indexed or indirect -- watched by
// texture hash, or every draw for about two frames.
class TexDrawWatch {
public:
    WWMI_DEBUG_FN void Note(const DrawArgs& da) WWMI_DEBUG_BODY();
    // An indexed draw whose vertex shader we never saw: `vs=` is then the pipeline's handle.
    WWMI_DEBUG_FN void NoteUnknown(reshade::api::command_list* cmd_list, uint32_t index_count) WWMI_DEBUG_BODY();
    WWMI_DEBUG_FN void NoteNonIndexed(reshade::api::command_list* cmd_list, uint32_t vertex_count) WWMI_DEBUG_BODY();
    WWMI_DEBUG_FN void NoteIndirect(reshade::api::command_list* cmd_list, uint32_t max_commands) WWMI_DEBUG_BODY();
    // texdraws <hash> | all: starts watching; off: stops; nothing: what was found.
    WWMI_DEBUG_FN std::string Command(const std::vector<std::string>& args) WWMI_DEBUG_BODY(return {};);

private:
    enum class DrawKind : uint8_t { Indexed, NonIndexed, Indirect };
    static constexpr unsigned kNoTexture = ~0u;
    struct Key {
        uint64_t ps = 0;
        uint64_t vs = 0;
        unsigned reg = 0; // kNoTexture: the draw read none
        uint32_t hash = 0;
        DrawKind kind = DrawKind::Indexed;
        bool operator<(const Key& o) const;
    };
    struct Seen {
        uint32_t draws = 0;
        uint32_t count = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t format = 0;
        std::vector<std::pair<uint32_t, uint32_t>> frames; // the runs of consecutive frames it was drawn in
    };
    void NoteBound(reshade::api::command_list* cmd_list, uint32_t count, DrawKind kind);
    void Record(reshade::api::command_list* cmd_list, uint64_t vs_hash, uint32_t count, DrawKind kind);
    std::mutex mutex_;
    std::atomic<bool> on_{ false };
    uint32_t hash_ = 0; // 0 = every texture
    uint32_t last_frame_ = 0; // every texture: recorded through this frame
    std::map<Key, Seen> seen_;
};
WWMI_DEBUG_VAR TexDrawWatch g_tex_draw_watch;

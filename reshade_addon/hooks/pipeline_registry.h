#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <reshade.hpp>
#include "dxil_psv.h"
#include "../core/handle_table.h"

// What the two creation hooks cost since the last take: calls and the time spent in them, all threads summed.
struct PipelineHookStats {
    uint64_t created;
    uint64_t again; // of those, pipelines already on record: the game was handed a living one
    uint64_t created_us;
    uint64_t created_max_us;
    uint64_t destroyed;
    uint64_t destroyed_us;
};

// The constant buffers a shader declares in space 0 and their sizes.
struct CbSizes {
    struct One {
        uint32_t reg = 0;
        uint32_t bytes = 0;
        bool operator==(const One&) const = default;
    };
    std::vector<One> all; // by register
    uint32_t operator[](uint32_t reg) const // 0 = not declared
    {
        for (const One& o : all)
            if (o.reg == reg) return o.bytes;
        return 0;
    }
    void Set(uint32_t reg, uint32_t bytes)
    {
        auto at = all.begin();
        while (at != all.end() && at->reg < reg) ++at;
        if (at != all.end() && at->reg == reg)
            at->bytes = bytes;
        else
            all.insert(at, { reg, bytes });
    }
    bool operator==(const CbSizes&) const = default;
};

// What a pixel shader reads of the scenery's lamps, by the types of its constants.
enum class LampRead : uint8_t { None, All, One };

// Every PSO the game made, by handle: its shader hashes, what its shaders read, and the variants
// of it the add-on builds (decensor, UID cut). The handle table is lock-free for the bind hook's path.
class PipelineRegistry {
public:
    // The shader hashes of a PSO (vs or cs, ps, gs; 0 = none), read without a lock -- the bind hook's path.
    bool BoundHashes(uint64_t pso, uint64_t* vs_or_cs, uint64_t* ps, uint64_t* gs); // true: a compute pipeline
    // The PSO's decensor-only variant, lock-free; 0 = none (yet), or its pixel shader has not drawn a character.
    // The first ask queues the build.
    uint64_t DecensorVariant(reshade::api::device* dev, uint64_t pso);
    void SetDecensorVariant(uint64_t pso, uint64_t variant);
    // A character draw (a mod's, or any skinned one) runs on `pso`: its pixel shader is one DecensorVariant answers
    // for, from now on.
    void NoteCharacterDraw(uint64_t pso);
    // Its input layout reads vertex stream 6, a character mesh's; lock-free.
    bool ReadsStream6(uint64_t pso);
    // Its input layout takes bone indices per vertex: a skinned mesh, with or without shape keys; lock-free.
    bool Skinned(uint64_t pso);
    // It draws a character's outline (OutlineHide), lock-free; SetOutline marks it, when its pixel shader is still
    // `ps_hash`.
    bool IsOutline(uint64_t pso);
    void SetOutline(uint64_t pso, uint64_t ps_hash);
    // A6: the pipeline bound in an outline pipeline's place (OutlineHide::QueueStandIn), lock-free; 0 = none (yet),
    // or it could not be built. The first ask queues the build.
    uint64_t OutlineStandIn(reshade::api::device* dev, uint64_t pso);
    void SetOutlineStandIn(uint64_t pso, uint64_t stand_in);
    // The PSO's UID-cut variant for a back buffer of `target` (UidHide::Target), lock-free; 0 = none (yet), or the
    // PSO does not draw UI text. The first ask for a target queues the build.
    uint64_t UidVariant(reshade::api::device* dev, uint64_t pso, uint32_t target);
    void SetUidVariant(uint64_t pso, uint32_t target, uint64_t variant);
    // The ps-tN its pixel shader may read, bit r for t0..t63 (DxilSrvRegs::reads), lock-free; all set when unknown.
    uint64_t PsReadMask(uint64_t pso);
    // A copy of the set for `pso` / stage ('p' or 'v'), lock-free; an unparsed default when unknown.
    DxilSrvRegs SrvRegs(uint64_t pso, char stage);
    bool VsCbufferBytes(uint64_t pso, unsigned reg, uint32_t& bytes);
    bool PsCbufferBytes(uint64_t pso, unsigned reg, uint32_t& bytes);
    // All of a stage's ('v' or 'p') at once; null when its shader could not be read. Never freed.
    const CbSizes* Cbuffers(uint64_t pso, char stage);
    LampRead PsLamps(uint64_t pso); // lock-free
    PipelineHookStats TakeStats();

    // The creation hooks' work: the PSO's shaders registered and read, its record made; and unmade. A pipeline the
    // add-on builds in the place of `stand_in_for` is registered under that pipeline's vertex shader hash.
    void Register(reshade::api::device* device, reshade::api::pipeline_layout layout, uint32_t subobject_count,
        const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline, uint64_t stand_in_for = 0);
    void Forget(reshade::api::device* device, reshade::api::pipeline pipeline);

private:
    // What a PSO's shaders read, fixed at creation. Records are shared by every PSO with the same facts and never
    // freed, so a reader holding one never races a destroy.
    struct Facts {
        DxilSrvRegs ps_srv;
        DxilSrvRegs vs_srv;
        CbSizes vs_cb;
        CbSizes ps_cb;
        LampRead ps_lamps = LampRead::None;
        bool ps_srv_ok = false;
        bool vs_srv_ok = false;
        bool vs_cb_ok = false;
        bool ps_cb_ok = false;
        bool operator==(const Facts& o) const;
        uint64_t Hash() const;
    };
    struct Slot {
        std::atomic<uint64_t> vc{ 0 };
        std::atomic<uint64_t> ps{ 0 };
        std::atomic<uint64_t> gs{ 0 };
        std::atomic<bool> compute{ false }; // vc is a compute shader's
        std::atomic<uint64_t> dc{ 0 }; // 0 = not asked, 1 = asked / none, else the decensor variant
        std::atomic<uint64_t> psr{ ~0ull }; // PsReadMask
        std::atomic<bool> text{ false }; // its PS draws UI text
        std::atomic<uint64_t> uc{ 0 }; // as dc, the UID-cut variant for the back buffer size ucz
        std::atomic<uint32_t> ucz{ 0 };
        std::atomic<bool> chr{ false }; // its PS was seen on a character draw, as of character-shader generation chrg
        std::atomic<uint32_t> chrg{ 0 };
        std::atomic<bool> vb6{ false }; // its input layout reads vertex stream 6
        std::atomic<bool> bones{ false }; // its input layout takes bone indices per vertex
        std::atomic<bool> outline{ false }; // it draws a character's outline
        std::atomic<uint64_t> stand_in{ 0 }; // as dc, the pipeline bound in an outline pipeline's place
        std::atomic<const Facts*> facts{ nullptr };
        std::atomic<bool> known{ false }; // the record is complete and its pipeline alive: set last, cleared by Forget
    };
    bool CharacterPs(Slot* s, uint64_t ps);
    void MarkCharacterPs(Slot* s, const char* why);
    const Facts* FactsOf(uint64_t pso);
    const Facts* Intern(const Facts& f);

    HandleTable<Slot> slots_; // by pipeline handle; the runtime recycles handles
    std::mutex char_ps_mutex_;
    std::unordered_set<uint64_t> char_ps_; // under char_ps_mutex_
    std::atomic<uint32_t> char_ps_gen_{ 0 };
    std::mutex facts_mutex_; // guards facts_
    std::unordered_map<uint64_t, std::vector<std::unique_ptr<Facts>>> facts_; // by Facts::Hash
    std::mutex il_seen_mutex_;
    std::atomic<uint64_t> init_n_{ 0 };
    std::atomic<uint64_t> again_n_{ 0 };
    std::atomic<uint64_t> init_us_{ 0 };
    std::atomic<uint64_t> init_max_us_{ 0 };
    std::atomic<uint64_t> destroy_n_{ 0 };
    std::atomic<uint64_t> destroy_us_{ 0 };
};
extern PipelineRegistry g_pipelines;

bool on_create_pipeline(reshade::api::device*, reshade::api::pipeline_layout, uint32_t subobject_count,
    const reshade::api::pipeline_subobject* subobjects);
void on_init_pipeline(reshade::api::device* device, reshade::api::pipeline_layout layout, uint32_t subobject_count,
    const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline);
void on_destroy_pipeline(reshade::api::device* device, reshade::api::pipeline pipeline);

#pragma once
// Two copies of one character on screen draw with two skeletons (B20): which copy a component draw belongs to,
// told apart by its per-object CB and, when that address is new, by its bones (skel_copy_match.cpp).
#include "skel_copy_match.h"
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <d3d12.h>
#include <reshade.hpp>

class SkeletonCopyTracker {
public:
    // The skeleton slot this component draw merges into; *src: the slot whose merged skeleton it reads;
    // first_sight: the mod's first draw since the load.
    unsigned CopySlot(reshade::api::command_list* cl, int dm, int comp, ID3D12Resource* b4_res, uint64_t b4_va,
        uint8_t palettes, bool shadow, uint64_t vs_hash, bool* first_sight, unsigned* src);
    // The component's bone CB at its colour pass this frame; what its shadow draw binds in place of the inherited one.
    void NoteComponentBone(int dm, int comp, uint64_t va);
    uint64_t ComponentBone(int dm, int comp); // noted within the last two frames, else 0
#ifdef WWMI_DEBUG
    // K7 skrec: <frames> <mod> records what the matcher gets for mods whose namespace contains <mod>; no words: saves
    // a finished recording to the dump folder's pipe\; off drops it.
    std::string RecordCommand(const std::vector<std::string>& args);
#endif

private:
    struct CompBoneCb {
        uint64_t va = 0;
        uint32_t frame = 0;
    };
    struct SkelCopyMod {
        bool noted = false;
        SkelCopyFrames frames;
    };
    struct PerSet;

    std::mutex comp_bone_mutex_;
    std::mutex mutex_; // PerSet::mods, and the recording
#ifdef WWMI_DEBUG
    std::wstring rec_mod_;
    uint32_t rec_from_ = 0;
    uint32_t rec_until_ = 0; // 0 = no recording
    std::vector<SkelCopyRecord> rec_;
#endif
};
extern SkeletonCopyTracker g_skel_copies;

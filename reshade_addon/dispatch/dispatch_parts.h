#pragma once
// The dispatch path's parts, called in order by on_dispatch (dispatch_hook.cpp).
#include "../addon_common.h"
#include "../hooks/command_list_registry.h"
#include "../shapekeys/shapekey_chain.h" // SkU0Ident
#include "../instrumentation/diag_gate.h"
#ifdef WWMI_DEBUG
#include <array>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#endif

struct DispatchArgs {
    reshade::api::command_list* cmd_list;
    uint64_t cs_hash;
    uint32_t group_count_x;
    uint32_t group_count_y;
    uint32_t group_count_z;
};
struct DispatchVerdict {
    bool skip = false;
    unsigned sections_fired = 0;
};

void DispatchDiagShapekey(const DispatchArgs& da); // dispatch_diag.cpp
void DispatchDiagMorph(const DispatchArgs& da); // dispatch_diag.cpp
DispatchVerdict RunDispatchOverrides(const DispatchArgs& da, SkU0Ident& ck); // dispatch_overrides.cpp
WWMI_DEBUG_FN void DispatchCapture(const DispatchArgs& da, const SkU0Ident& ck, bool skip_dispatch,
    unsigned md_sections_fired) WWMI_DEBUG_BODY(); // dispatch_capture.cpp
void DispatchDiagSkinProbe(const DispatchArgs& da, const CmdState& state); // dispatch_diag.cpp
void LearnSkinCache(const DispatchArgs& da, const CmdState& state); // skin_cache_learn.cpp
void DispatchDiagSkinBlueprint(const DispatchArgs& da, const CmdState& state); // dispatch_diag.cpp
void DispatchDiagStalker(const DispatchArgs& da, const CmdState& state); // dispatch_diag.cpp

bool on_dispatch(
    reshade::api::command_list* cmd_list, uint32_t group_count_x, uint32_t group_count_y, uint32_t group_count_z);

#ifdef WWMI_DEBUG
// Debug pipe `csruns`: the compute shaders the game ran in about two frames, and every ExecuteIndirect since start by
// the kind of pipeline bound last. dispatch_diag.cpp.
class DispatchWatch {
public:
    void NoteDirect(reshade::api::command_list* cmd_list, uint32_t groups);
    void NoteIndirect(reshade::api::command_list* cmd_list);
    // csruns all: starts recording; nothing: what was found.
    std::string Command(const std::vector<std::string>& args);

private:
    struct Runs {
        uint32_t direct = 0;
        uint32_t indirect = 0;
        uint32_t groups = 0; // the most one direct run had
    };
    void Record(reshade::api::command_list* cmd_list, uint32_t groups, bool indirect);
    std::mutex mutex_;
    std::atomic<bool> on_{ false };
    uint32_t last_frame_ = 0;
    std::map<uint64_t, Runs> runs_; // by shader hash, or by the pipeline's handle when its code was never seen
    std::array<std::atomic<uint64_t>, 4> indirect_{}; // by CmdState::Bound
};
extern DispatchWatch g_dispatch_watch;
#endif

// regex_patch.h -- OURS. Code-changing [ShaderRegex*] groups on DX12: each pixel shader the loaded groups patch
// (PortApi::ShaderRegexPlan) is translated into DXIL (regex_dxil.h) on a worker thread, kept on disk, and looked up
// by the port's draws over the game's pipeline. A shader one of its groups cannot be translated for is not patched.
#pragma once
#include "pso_clone.h"
#include "regex_dxil.h"
#include "../core/worker_thread.h"
#include "../migoto/port_api.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

class RegexPatchStore {
public:
    // `patches`: one shader's, in order, for the parse `serial`.
    void Queue(uint64_t ps_hash, CodeBlob code, std::vector<PortApi::ShaderRegexPatch> patches, unsigned serial);
    // The patched pixel shader, or empty while pending, failed or not planned; `srvs` the t registers it added,
    // `code_hash` tells its code apart. `decensor`: the same decensored too (A4), built when first asked for; empty when it
    // cannot be, so that the decensored shader without the patch is drawn.
    CodeBlob Patched(uint64_t ps_hash, bool decensor, std::vector<RegexDxilSrv>* srvs, uint64_t* code_hash);
    // A patch is planned for this shader in the current parse, built or not.
    bool Planned(uint64_t ps_hash);
    void Forget(); // a new parse: every result and queued job goes
    void Stop();
    std::string Report(); // per group: shaders planned, patched, failed, the first failure

private:
    struct Job {
        uint64_t hash = 0;
        CodeBlob code;
        std::vector<PortApi::ShaderRegexPatch> patches; // empty: `code` is patched already, to be decensored
        std::vector<RegexDxilSrv> srvs; // ...with these registers
        unsigned serial = 0;
    };
    struct Result {
        CodeBlob code; // empty: failed
        uint64_t code_hash = 0;
        std::vector<RegexDxilSrv> srvs;
        bool decensor_asked = false;
        CodeBlob decensored; // empty: not built, or it cannot be
        uint64_t decensored_hash = 0;
    };
    struct GroupStats {
        unsigned planned = 0;
        unsigned patched = 0;
        unsigned cached = 0;
        unsigned failed = 0;
        std::string first_failure;
    };
    void Run();
    void Build(Job& job);
    void Decensor(Job& job);

    std::mutex mutex_; // everything below
    std::condition_variable wake_;
    std::deque<Job> queue_;
    std::unordered_map<uint64_t, Result> results_;
    std::unordered_map<uint64_t, unsigned> planned_; // hash -> serial
    std::map<std::wstring, GroupStats> stats_;
    unsigned serial_ = 0;
    bool stop_ = false;
    WorkerThread thread_;
};
extern RegexPatchStore g_regex_patch;

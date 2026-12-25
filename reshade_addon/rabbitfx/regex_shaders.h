// regex_shaders.h -- OURS. Mods' [ShaderRegex*] groups on DX12: every game shader's DX11 view (regex_view), matched
// against the loaded groups off the draw path, the matches linked through PortApi::ShaderRegexSelect; the pixel
// shaders code-changing groups patch go to the translator (regex_patch.h).
#pragma once
#include "pso_clone.h"
#include "../core/worker_thread.h"
#include "../migoto/port_api.h"
#include "../migoto/regex_body.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class RegexShaders {
public:
    // From pipeline creation: the bytecode is queued while the mods are unparsed or a group wants it, and kept queued
    // while A29 is off, so that it can be turned on in play.
    void Offer(uint64_t hash, char stage, const void* code, size_t size);
    void Stop();

private:
    struct Pending {
        uint64_t hash = 0;
        char stage = 0;
        CodeBlob code;
    };
    struct Kept {
        char stage = 0;
        std::string view;
        RegexBody body;
        CodeBlob code; // pixel shaders: what a code-changing group patches
    };
    void Run();
    bool MatchAll(unsigned serial);
    bool Plan(const std::vector<PortApi::ShaderRegexInput>& batch, unsigned serial);
    void Forget();

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Pending> queue_;
    std::unordered_set<uint64_t> offered_;
    bool stop_ = false;
    WorkerThread thread_;
    std::unordered_map<uint64_t, Kept> views_; // worker thread only
    unsigned matched_serial_ = 0;              // worker thread only
    unsigned failed_ = 0;                      // worker thread only
};
extern RegexShaders g_regex_shaders;

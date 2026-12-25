// regex_shaders.cpp -- see regex_shaders.h.
#include "regex_shaders.h"
#include "pso_clone.h"
#include "regex_patch.h"
#include "regex_view.h"
#include "rfx_dxil.h"
#include "../addon/addon.h"
#include "../addon/settings.h" // FollowWorkerPriority
#include "../core/log.h"
#include "../migoto/port_api.h"
#include "../mods/shader_alias.h"

#include <windows.h>
#include <chrono>

RegexShaders g_regex_shaders;

namespace {
constexpr size_t kBatch = 64;

uint64_t PartnerOf(uint64_t hash)
{
    const uint64_t dx11 = AliasShaderHashAlways(hash);
    return dx11 == hash ? 0 : dx11;
}
}

void RegexShaders::Offer(uint64_t hash, char stage, const void* code, size_t size)
{
    if (!hash || !code || !size) return;
    if (PortApi::ShaderRegexWanted(nullptr) == PortApi::ShaderRegexState::No) return;
    {
        std::lock_guard<std::mutex> l(mutex_);
        if (stop_ || !offered_.insert(hash).second) return;
    }
    CodeBlob kept = g_shader_code.Pooled(code, size);
    std::lock_guard<std::mutex> l(mutex_);
    if (stop_) return;
    Pending p;
    p.hash = hash;
    p.stage = stage;
    p.code = std::move(kept);
    queue_.push_back(std::move(p));
    if (!thread_.t.joinable()) thread_.t = std::thread([this] { Run(); });
    wake_.notify_one();
}

void RegexShaders::Stop()
{
    {
        std::lock_guard<std::mutex> l(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (thread_.t.joinable()) thread_.t.join();
}

void RegexShaders::Forget()
{
    std::lock_guard<std::mutex> l(mutex_);
    queue_.clear();
    offered_.clear();
    views_.clear();
    matched_serial_ = 0;
    g_regex_patch.Forget();
}

bool RegexShaders::Plan(const std::vector<PortApi::ShaderRegexInput>& batch, unsigned serial)
{
    std::vector<PortApi::ShaderRegexPatch> plan;
    if (!PortApi::ShaderRegexPlan(batch.data(), batch.size(), serial, plan)) return false;
    for (size_t i = 0; i < plan.size();) {
        const uint64_t hash = plan[i].hash;
        std::vector<PortApi::ShaderRegexPatch> one;
        for (; i < plan.size() && plan[i].hash == hash; ++i) one.push_back(std::move(plan[i]));
        const auto it = views_.find(hash);
        if (it != views_.end()) g_regex_patch.Queue(hash, it->second.code, std::move(one), serial);
    }
    return true;
}

bool RegexShaders::MatchAll(unsigned serial)
{
    g_regex_patch.Forget();
    std::vector<PortApi::ShaderRegexInput> batch;
    batch.reserve(kBatch);
    for (const auto& [hash, kept] : views_) {
        batch.push_back({ hash, kept.stage, &kept.view, &kept.body, PartnerOf(hash) });
        if (batch.size() == kBatch) {
            if (!PortApi::ShaderRegexSelect(batch.data(), batch.size(), serial) || !Plan(batch, serial)) return false;
            batch.clear();
        }
    }
    return batch.empty() || (PortApi::ShaderRegexSelect(batch.data(), batch.size(), serial) && Plan(batch, serial));
}

void RegexShaders::Run()
{
    bool dxc_ok = false;
    bool dxc_tried = false;
    bool forgot = false;
    bool held = false;
    for (;;) {
        {
            std::unique_lock<std::mutex> l(mutex_);
            wake_.wait_for(l, std::chrono::seconds(2), [this, held] { return stop_ || (!held && !queue_.empty()); });
            if (stop_) return;
        }
        FollowWorkerPriority();
        unsigned serial = 0;
        const PortApi::ShaderRegexState state = PortApi::ShaderRegexWanted(&serial);
        held = state == PortApi::ShaderRegexState::Unknown || state == PortApi::ShaderRegexState::Off;
        if (held) continue;
        if (state == PortApi::ShaderRegexState::No) {
            if (!forgot && !views_.empty())
                logger::write("SHADERREGEX-DX12: no group selects shaders after this parse; %zu views dropped. "
                              "Shaders created before a parse that loads one are not matched until a restart",
                    views_.size());
            Forget();
            forgot = true;
            continue;
        }
        forgot = false;
        if (!dxc_tried) {
            dxc_tried = true;
            std::string why;
            dxc_ok = RfxDxilInit((g_addon.cso_dir + L"\\dxc").c_str(), why);
            if (!dxc_ok) logger::write("SHADERREGEX-DX12: dxcompiler unavailable (%s); no group is applied", why.c_str());
        }
        if (!dxc_ok) {
            std::lock_guard<std::mutex> l(mutex_);
            queue_.clear();
            continue;
        }
        if (serial != matched_serial_) {
            if (!MatchAll(serial)) continue;
            matched_serial_ = serial;
        }
        std::vector<Pending> work;
        {
            std::lock_guard<std::mutex> l(mutex_);
            while (!queue_.empty() && work.size() < kBatch) {
                work.push_back(std::move(queue_.front()));
                queue_.pop_front();
            }
        }
        std::vector<PortApi::ShaderRegexInput> batch;
        for (Pending& p : work) {
            std::string text;
            std::string why;
            RegexView v;
            if (!RfxDxilDisassemble(p.code->data(), p.code->size(), text, why) || !RegexViewBuild(text, v, why)) {
                if (failed_++ == 0)
                    logger::write("SHADERREGEX-DX12: no view of %cs %016llx: %s (first failure)", p.stage,
                        (unsigned long long)p.hash, why.c_str());
                continue;
            }
            Kept& k = views_[p.hash];
            k.stage = p.stage;
            k.view = std::move(v.text);
            k.body = std::move(v.body);
            if (p.stage == 'p') k.code = std::move(p.code);
            batch.push_back({ p.hash, p.stage, &k.view, &k.body, PartnerOf(p.hash) });
        }
        if (!batch.empty() &&
            (!PortApi::ShaderRegexSelect(batch.data(), batch.size(), serial) || !Plan(batch, serial)))
            matched_serial_ = 0;
    }
}

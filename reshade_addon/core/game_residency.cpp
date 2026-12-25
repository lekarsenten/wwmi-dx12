#include "game_residency.h"
#include "gpu_progress.h"
#include "log.h"
#include <chrono>
#include <utility>
#include <vector>

GameResidency g_game_residency;

bool GameResidency::Keep(ID3D12Device* dev, ID3D12Resource* res)
{
    if (!dev || !res) return false;
    std::lock_guard lock(mutex_);
    const auto [it, fresh] = kept_.try_emplace(res);
    if (fresh) {
#ifdef WWMI_DEBUG
        const auto t0 = std::chrono::steady_clock::now();
#endif
        ID3D12Pageable* const one = res;
        const HRESULT hr = dev->MakeResident(1, &one);
#ifdef WWMI_DEBUG
        if (const double ms = logger::ms_since(t0); ms >= 0.2)
            logger::write("RESIDENCY: %p (%llu B wide) took %.1f ms to be brought in -- likely out of video memory",
                (void*)res, (unsigned long long)res->GetDesc().Width, ms);
#endif
        if (FAILED(hr)) {
            kept_.erase(it);
            logger::write("RESIDENCY: a resource of the game's could not be brought into video memory (%08lX)",
                (unsigned long)hr);
            return false;
        }
        it->second.res = res;
    }
    it->second.stamp = GpuStamp();
    return true;
}

void GameResidency::Sweep(ID3D12Device* dev)
{
    if (!dev) return;
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> passed; // released past the lock: the last reference may go
    {
        std::lock_guard lock(mutex_);
        for (auto it = kept_.begin(); it != kept_.end();) {
            if (!GpuPassed(it->second.stamp)) {
                ++it;
                continue;
            }
            passed.push_back(std::move(it->second.res));
            it = kept_.erase(it);
        }
    }
    for (const auto& res : passed) {
        ID3D12Pageable* const one = res.Get();
        dev->Evict(1, &one);
    }
}

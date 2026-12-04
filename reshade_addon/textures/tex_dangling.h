#pragma once
// DANGLING (debug builds): a slot a modded draw's pixel shader reads still points at a texture that has been
// destroyed -- the game's, or a mod texture the texture manager let go of. What it shows then is whatever now lives
// in that memory.
#include <d3d12.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

class TexDangling {
public:
    void Gone(ID3D12Resource* res, bool mod);
    void Check(int mod, int comp, uint64_t ps, uint64_t heap, uint32_t slot, int param, uint32_t reg, ID3D12Resource* bound);
    bool Any() const { return any_.load(std::memory_order_acquire); }

private:
    struct Death {
        uint32_t frame = 0;
        bool mod = false;
        uint32_t serial = 0;
    };
    static constexpr uint32_t kBuckets = 1u << 16;
    static uint32_t BucketOf(const ID3D12Resource* res);
    bool Alive(ID3D12Resource* res) const;
    bool Cleared(ID3D12Resource* res, uint32_t deaths, Death* d);
    std::mutex mutex_;
    std::unordered_map<ID3D12Resource*, Death> gone_;
    std::unordered_set<uint64_t> logged_;
    uint32_t serial_ = 0;
    std::unique_ptr<std::atomic<uint32_t>[]> deaths_{ new std::atomic<uint32_t>[kBuckets]() };
    std::atomic<bool> any_{ false };
};
extern TexDangling g_tex_dangling;

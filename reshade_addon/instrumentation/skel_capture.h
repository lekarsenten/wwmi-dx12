#pragma once
// Debug pipe `skelcap`: what a mod's draws really read, frame by frame -- the finished skeletons behind vs-cb4 and
// vs-cb3 as the GPU has them, the game's own bones the draw came with, and samples of its positions.
#include <d3d12.h>
#include <wrl.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "../core/frame_clock.h"
#include "diag_gate.h"

struct SkelCaptureDraw {
    uint32_t frame = 0;
    int32_t dm = 0;
    int32_t comp = 0;
    uint32_t section = 0; // draws of one section run share it
    uint32_t first = 0;
    uint32_t count = 0;
    uint64_t vs = 0;
    uint64_t list = 0;
    uint64_t vb_va[5] = {};
    uint64_t root_va[2] = {}; // what the draw's vs-cb4 and vs-cb3 roots point at
    int32_t skeleton[2] = { -1, -1 }; // blobs: vs-cb4, vs-cb3; -1: the game's own memory
    int32_t game[2] = { -1, -1 }; // blobs: the game's vs-cb4, vs-cb3
    int32_t positions = -1; // blob: kSlices slices of vb0
    uint32_t pad = 0;
};

class SkelCapture {
public:
    static constexpr UINT64 kSlices = 64;
    static constexpr UINT64 kSliceBytes = 512;
    struct Game {
        ID3D12Resource* res = nullptr;
        uint64_t va = 0;
    };

    bool On() const
    {
        const uint32_t until = until_.load(std::memory_order_acquire);
        return until && g_frame_id >= from_ && g_frame_id < until;
    }
    // Engine: a skeleton is being copied for a root CBV on this list; src is a copy source right now.
    WWMI_DEBUG_FN void NoteCopy(ID3D12GraphicsCommandList* cl, ID3D12Resource* src, UINT64 at, UINT bytes,
        D3D12_GPU_VIRTUAL_ADDRESS va) WWMI_DEBUG_BODY();
    WWMI_DEBUG_FN void NoteRoot(UINT slot, D3D12_GPU_VIRTUAL_ADDRESS va) WWMI_DEBUG_BODY();
    WWMI_DEBUG_FN void NoteDraw(ID3D12GraphicsCommandList* cl, const void* section, const std::wstring& ns,
        SkelCaptureDraw d, const Game& cb4, const Game& cb3) WWMI_DEBUG_BODY();
    // skelcap <frames> <mod> | skelcap (saves it once done) | skelcap off
    WWMI_DEBUG_FN std::string Command(const std::vector<std::string>& args) WWMI_DEBUG_BODY(return {};);

private:
    struct Page {
        Microsoft::WRL::ComPtr<ID3D12Resource> buf;
        const uint8_t* cpu = nullptr;
        UINT64 size = 0;
        UINT64 used = 0;
    };
    struct Blob {
        int32_t page = -1; // -1: in cpu_
        uint32_t bytes = 0;
        uint64_t at = 0;
    };

    int32_t TakeGpu(ID3D12Device* dev, UINT64 bytes, Page** page, UINT64* at);
    int32_t TakeGame(const Game& g);
    int32_t TakePositions(ID3D12GraphicsCommandList* cl, ID3D12Device* dev);
    void Clear();
    std::string Save();

    std::atomic<uint32_t> until_{ 0 };
    uint32_t from_ = 0;
    std::mutex mutex_;
    std::wstring mod_;
    std::vector<Page> pages_;
    std::vector<uint8_t> cpu_;
    std::vector<Blob> blobs_;
    std::vector<SkelCaptureDraw> draws_;
    std::unordered_map<uint64_t, int32_t> by_va_; // a root's address -> the newest skeleton copied for it
    std::unordered_map<uint64_t, int32_t> game_by_va_; // this frame's
    uint32_t game_frame_ = 0;
    const void* last_section_ = nullptr;
    uint32_t sections_ = 0;
    int32_t last_positions_ = -1;
    uint64_t stamp_ = 0; // GpuStamp() at the last copy
};
WWMI_DEBUG_VAR SkelCapture g_skel_capture;

#pragma once
// The game's residency manager moves its buffers and textures out of video memory between uses by its own command
// lists, and knows nothing of a list we submit. What such a list reads of the game's is kept in from before the submit
// until the GPU has passed it.
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <d3d12.h>
#include <wrl/client.h>

class GameResidency {
public:
    // `res` must be alive. False: it could not be brought in, and the list must not read it.
    bool Keep(ID3D12Device* dev, ID3D12Resource* res);
    void Sweep(ID3D12Device* dev); // once a frame: lets go of what the GPU has passed

private:
    struct Kept {
        Microsoft::WRL::ComPtr<ID3D12Resource> res;
        uint64_t stamp = 0; // GpuStamp() at its last Keep
    };
    std::mutex mutex_;
    std::unordered_map<ID3D12Resource*, Kept> kept_; // under mutex_
};
extern GameResidency g_game_residency;

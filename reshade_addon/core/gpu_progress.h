#pragma once
#include <d3d12.h>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>

class RecordingBuffers {
public:
    ~RecordingBuffers();
    using Resources = std::unordered_map<ID3D12Resource*, Microsoft::WRL::ComPtr<ID3D12Resource>>;

    void Hold(ID3D12Resource* resource);
    void HoldCopy(ID3D12Resource* destination, ID3D12Resource* source);
    const Resources& Held() const { return held_; }
    void Include(const RecordingBuffers& bundle);
    void Executed(ID3D12CommandQueue* queue);
    void Retire();

private:
    Resources held_;
    std::mutex submit_mutex_;
    std::vector<Microsoft::WRL::ComPtr<ID3D12CommandQueue>> queues_;
};

bool DrainRecordingBuffers(uint32_t timeout_ms);
void GpuProgressTick(ID3D12Device* dev, ID3D12CommandQueue* const* queues, unsigned n);
// The last value signalled on every fenced queue; work submitted after it is covered by the next one.
uint64_t GpuSignalled();
bool GpuFencesQueue(const ID3D12CommandQueue* queue);
uint64_t GpuStamp();
bool GpuPassed(uint64_t stamp);

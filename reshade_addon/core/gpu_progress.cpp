#include "gpu_progress.h"
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace {
struct QueueFence {
    ID3D12CommandQueue* queue;
    ID3D12Fence* fence;
};
std::mutex g_mtx;
std::vector<QueueFence> g_fences;
std::atomic<uint64_t> g_signalled{ 0 };
std::atomic<uint64_t> g_done{ 0 };

using BufferRefs = std::shared_ptr<RecordingBuffers::Resources>;
struct BufferBatch {
    uint64_t value;
    std::vector<BufferRefs> recordings;
};
struct BufferQueue {
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    uint64_t next = 1;
    std::vector<BufferRefs> pending;
    std::deque<BufferBatch> submitted;
};
std::unordered_map<ID3D12CommandQueue*, BufferQueue> g_buffer_queues;

void PollBuffers(ID3D12Device* dev, std::vector<BufferBatch>& completed, std::vector<BufferQueue>& idle)
{
    for (auto it = g_buffer_queues.begin(); it != g_buffer_queues.end();) {
        auto& entry = it->second;
        if (!entry.fence && FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&entry.fence)))) {
            ++it;
            continue;
        }
        if (!entry.pending.empty()) {
            const uint64_t value = entry.next++;
            if (SUCCEEDED(entry.queue->Signal(entry.fence.Get(), value)))
                entry.submitted.push_back({ value, std::move(entry.pending) });
        }
        const uint64_t done = entry.fence->GetCompletedValue();
        while (done != UINT64_MAX && !entry.submitted.empty() && entry.submitted.front().value <= done) {
            completed.push_back(std::move(entry.submitted.front()));
            entry.submitted.pop_front();
        }
        if (entry.pending.empty() && entry.submitted.empty()) {
            idle.push_back(std::move(entry));
            it = g_buffer_queues.erase(it);
        } else {
            ++it;
        }
    }
}
} // namespace

void RecordingBuffers::Hold(ID3D12Resource* resource)
{
    if (resource) held_.try_emplace(resource, resource);
}

void RecordingBuffers::Include(const RecordingBuffers& bundle)
{
    for (const auto& entry : bundle.held_) Hold(entry.first);
}

void RecordingBuffers::Executed(ID3D12CommandQueue* queue)
{
    if (!queue || held_.empty()) return;
    std::lock_guard lock(submit_mutex_);
    for (const auto& prior : queues_)
        if (prior.Get() == queue) return;
    queues_.emplace_back(queue);
}

void RecordingBuffers::Retire()
{
    if (queues_.empty()) {
        held_.clear();
        return;
    }
    auto resources = std::make_shared<Resources>();
    resources->swap(held_);
    {
        std::lock_guard lock(g_mtx);
        for (const auto& queue : queues_) {
            auto& entry = g_buffer_queues[queue.Get()];
            if (!entry.queue) entry.queue = queue;
            entry.pending.push_back(resources);
        }
    }
    queues_.clear();
}

void GpuProgressTick(ID3D12Device* dev, ID3D12CommandQueue* const* queues, unsigned n)
{
    if (!dev) return;
    std::vector<BufferBatch> completed;
    std::vector<BufferQueue> idle;
    std::lock_guard<std::mutex> l(g_mtx);
    PollBuffers(dev, completed, idle);
    for (unsigned i = 0; i < n; ++i) {
        ID3D12CommandQueue* q = queues[i];
        if (!q) continue;
        bool known = false;
        for (const QueueFence& f : g_fences) known |= (f.queue == q);
        if (known) continue;
        ID3D12Fence* f = nullptr;
        if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&f)))) continue;
        q->AddRef();
        g_fences.push_back({ q, f });
    }
    if (g_fences.empty()) return;
    const uint64_t v = g_signalled.load(std::memory_order_relaxed) + 1;
    bool all = true;
    for (const QueueFence& f : g_fences) all &= SUCCEEDED(f.queue->Signal(f.fence, v));
    if (all) g_signalled.store(v, std::memory_order_release);
    uint64_t done = UINT64_MAX;
    for (const QueueFence& f : g_fences) {
        const uint64_t c = f.fence->GetCompletedValue();
        if (c < done) done = c;
    }
    g_done.store(done, std::memory_order_release);
}

uint64_t GpuSignalled()
{
    return g_signalled.load(std::memory_order_acquire);
}

bool GpuFencesQueue(const ID3D12CommandQueue* queue)
{
    std::lock_guard<std::mutex> l(g_mtx);
    for (const QueueFence& f : g_fences)
        if (f.queue == queue) return true;
    return false;
}

uint64_t GpuStamp()
{
    return g_signalled.load(std::memory_order_acquire) + 2;
}

bool GpuPassed(uint64_t stamp)
{
    return g_done.load(std::memory_order_acquire) >= stamp;
}

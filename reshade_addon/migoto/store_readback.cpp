// `store` on DX12. See store_readback.h.
#include "store_readback.h"
#include "command_observer.h"
#include "dx12_bridge.h"
#include "dx12_pipeline.h"
#include "dx12_wrap.h"
#include "port_api_internal.h"
#include "../core/d3d12_buffer.h"
#include "../core/gpu_progress.h"
#include "../core/log.h"
#include "../instrumentation/removal_pin.h"
#include <algorithm>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace MigotoPort {

StoreReadback g_store_readback;
thread_local StoreReadback::Key StoreReadback::t_asked_;
thread_local std::vector<uint8_t> StoreReadback::t_value_;

namespace {
constexpr uint32_t kPageBytes = 64u * 1024;
constexpr uint64_t kLostMs = 9713;

bool WritesMarks(ID3D12Device* dev, D3D12_COMMAND_LIST_TYPE type)
{
    static const D3D12_COMMAND_LIST_SUPPORT_FLAGS types = [dev] {
        D3D12_FEATURE_DATA_D3D12_OPTIONS3 o{};
        if (FAILED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &o, sizeof o)))
            o.WriteBufferImmediateSupportFlags = D3D12_COMMAND_LIST_SUPPORT_FLAG_NONE;
        if (!(o.WriteBufferImmediateSupportFlags & D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT))
            logger::write("STORE: the graphics driver has no WriteBufferImmediate -- every `store` gives 0");
        return o.WriteBufferImmediateSupportFlags;
    }();
    return (types & (1 << type)) != 0;
}
} // namespace

ID3D11Buffer* StoreReadback::Token()
{
    if (ID3D11Buffer* t = token_.load(std::memory_order_acquire)) return t;
    std::lock_guard l(mutex_);
    if (!token_.load(std::memory_order_relaxed)) token_.store(new WrapBuffer(), std::memory_order_release);
    return token_.load(std::memory_order_relaxed);
}

void StoreReadback::ForgetOnReload()
{
    if (generation_ == PortApi::g_generation) return;
    generation_ = PortApi::g_generation;
    for (auto& [key, e] : entries_) orphans_.insert(orphans_.end(), e.shots.begin(), e.shots.end());
    entries_.clear();
}

bool StoreReadback::Take(ID3D12Device* dev, uint32_t data, Slot& out)
{
    std::vector<Slot>& spare = spare_[data];
    if (!spare.empty()) {
        out = spare.back();
        spare.pop_back();
        return true;
    }
    const uint32_t need = data + sizeof(uint32_t);
    if (pages_.empty() || pages_.back().size - pages_.back().used < need) {
        Page p;
        p.size = (std::max)(kPageBytes, need);
        void* cpu = nullptr;
        if (FAILED(CreateD3D12Buffer(dev, D3D12_HEAP_TYPE_READBACK, p.size, D3D12_RESOURCE_STATE_COPY_DEST, &p.buf)) ||
            FAILED(p.buf->Map(0, nullptr, &cpu)) || !cpu)
            return false;
        p.cpu = (const uint8_t*)cpu;
        pages_.push_back(std::move(p));
    }
    Page& p = pages_.back();
    out.buf = p.buf.Get();
    out.cpu = p.cpu + p.used;
    out.va = p.buf->GetGPUVirtualAddress() + p.used;
    out.off = p.used;
    out.data = data;
    p.used += need;
    return true;
}

void StoreReadback::Record(ID3D11Resource* src, const D3D11_BOX* box)
{
    t_asked_ = {};
    WrapResource* const s = AsWrapResource(src);
    const wchar_t* const command = g_command_observer.CurrentIniLine();
    if (!s || !command || !box || box->right <= box->left) return;
    t_asked_ = { command, src, box->left, box->right - box->left };

    const Dx12Bridge& b = GetDx12Bridge();
    if (g_present_redraw || !b.cl || !b.device || !s->dx12 || s->dim != D3D11_RESOURCE_DIMENSION_BUFFER) return;
    const uint64_t from = s->WindowOffset() + box->left;
    if (from + t_asked_.bytes > s->dx12->GetDesc().Width) return;
    ComPtr<ID3D12GraphicsCommandList2> marks;
    if (!WritesMarks(b.device, b.cl->GetType()) || FAILED(b.cl->QueryInterface(IID_PPV_ARGS(&marks)))) return;

    Shot shot;
    {
        std::lock_guard l(mutex_);
        ForgetOnReload();
        if (!Take(b.device, (t_asked_.bytes + 3u) & ~3u, shot.slot)) return;
        shot.mark = next_mark_++;
    }
    FlushPendingUploads(b.cl);
    TransitionResource(b.cl, src, D3D12_RESOURCE_STATE_COPY_SOURCE);
    b.cl->CopyBufferRegion(shot.slot.buf, shot.slot.off, s->dx12, from, t_asked_.bytes);
    const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER mark = { shot.slot.va + shot.slot.data, shot.mark };
    const D3D12_WRITEBUFFERIMMEDIATE_MODE after_all = D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;
    marks->WriteBufferImmediate(1, &mark, &after_all);
    RemovalPin::Ours(b.cl, "port-store");
    shot.recorded = GpuStamp();
    shot.recorded_ms = GetTickCount64();
    std::lock_guard l(mutex_);
    Entry& e = entries_[t_asked_];
    if (e.line.empty()) e.line = command;
    e.shots.push_back(shot);
    in_flight_.fetch_add(1, std::memory_order_relaxed);
}

HRESULT StoreReadback::Read(D3D11_MAPPED_SUBRESOURCE* out)
{
    if (!out || !t_asked_.bytes) return E_FAIL;
    std::lock_guard l(mutex_);
    ForgetOnReload();
    const auto it = entries_.find(t_asked_);
    if (it == entries_.end() || it->second.value.empty()) return E_FAIL;
    t_value_ = it->second.value;
    out->pData = t_value_.data();
    out->RowPitch = (UINT)t_value_.size();
    out->DepthPitch = (UINT)t_value_.size();
    return S_OK;
}

// The mark says the copy ran; a fence signalled after it was seen says that both are complete in memory.
StoreReadback::Fate StoreReadback::Look(Shot& s)
{
    if (s.slot.Mark() == s.mark) {
        if (!s.seen) s.seen = GpuStamp();
        return GpuPassed(s.seen) ? Fate::Arrived : Fate::Waiting;
    }
    return GpuPassed(s.recorded) && GetTickCount64() - s.recorded_ms >= kLostMs ? Fate::Lost : Fate::Waiting;
}

void StoreReadback::Tick()
{
    if (!in_flight_.load(std::memory_order_relaxed)) return;
    std::lock_guard l(mutex_);
    ForgetOnReload();
    const auto done = [&](const Shot& s) {
        spare_[s.slot.data].push_back(s.slot);
        in_flight_.fetch_sub(1, std::memory_order_relaxed);
    };
    std::erase_if(orphans_, [&](Shot& s) {
        if (Look(s) == Fate::Waiting) return false;
        done(s);
        return true;
    });
    for (auto& [key, e] : entries_) {
        const bool first = e.value.empty();
        const std::vector<uint8_t> before = e.value;
        std::erase_if(e.shots, [&](Shot& s) {
            const Fate fate = Look(s);
            if (fate == Fate::Waiting) return false;
            if (fate == Fate::Arrived && (e.value.empty() || (int32_t)(s.mark - e.value_mark) > 0)) {
                e.value.assign(s.slot.cpu, s.slot.cpu + key.bytes);
                e.value_mark = s.mark;
            }
            done(s);
            return true;
        });
        if (e.value == before) continue;
        float f = 0;
        memcpy(&f, e.value.data(), (std::min)(sizeof f, e.value.size()));
        if (first)
            logger::write(
                "STORE '%ls': its first value has arrived, %g (%u bytes at %u)", e.line.c_str(), f, key.bytes, key.at);
        else
            logger::info("STORE '%ls': now %g", e.line.c_str(), f);
    }
}

} // namespace MigotoPort

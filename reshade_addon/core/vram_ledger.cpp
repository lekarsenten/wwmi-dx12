#include "vram_ledger.h"
#include "d3d12_size.h"
#include <atomic>

namespace {
constexpr GUID kTokenGuid = { 0x6a1c3f52, 0x8e0b, 0x4d7a, { 0x9b, 0x14, 0x2e, 0x5f, 0x7c, 0x0d, 0x9a, 0x31 } };

std::atomic<uint64_t> g_video[(int)VramKind::Count];
std::atomic<uint64_t> g_system;

std::atomic<uint64_t>& Counter(VramKind kind, bool video)
{
    return video ? g_video[(int)kind] : g_system;
}

class Token final : public IUnknown {
public:
    Token(VramKind kind, bool video, uint64_t bytes) : kind_(kind), video_(video), bytes_(bytes)
    {
        Counter(kind_, video_).fetch_add(bytes_, std::memory_order_relaxed);
    }
    ~Token() { Counter(kind_, video_).fetch_sub(bytes_, std::memory_order_relaxed); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown)) {
            *out = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1, std::memory_order_relaxed) + 1; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG left = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (!left) delete this;
        return left;
    }

private:
    std::atomic<ULONG> refs_{ 1 };
    VramKind kind_;
    bool video_;
    uint64_t bytes_;
};

bool InVideoMemory(const D3D12_HEAP_PROPERTIES& hp)
{
    switch (hp.Type) {
    case D3D12_HEAP_TYPE_DEFAULT:
        return true;
    case D3D12_HEAP_TYPE_CUSTOM:
        return hp.MemoryPoolPreference == D3D12_MEMORY_POOL_L1;
    default:
        return false;
    }
}

void Attach(ID3D12Object* obj, VramKind kind, bool video, uint64_t bytes)
{
    if (!bytes) return;
    Token* t = new Token(kind, video, bytes);
    obj->SetPrivateDataInterface(kTokenGuid, t);
    t->Release();
}
} // namespace

namespace VramLedger {
void Track(ID3D12Resource* res, VramKind kind)
{
    if (!res) return;
    D3D12_HEAP_PROPERTIES hp{};
    D3D12_HEAP_FLAGS flags{};
    if (FAILED(res->GetHeapProperties(&hp, &flags))) return;
    Attach(res, kind, InVideoMemory(hp), D3D12AllocationBytes(res));
}

void Track(ID3D12Heap* heap, VramKind kind)
{
    if (!heap) return;
    const D3D12_HEAP_DESC d = heap->GetDesc();
    Attach(heap, kind, InVideoMemory(d.Properties), d.SizeInBytes);
}

Totals Now()
{
    Totals t;
    for (int k = 0; k < (int)VramKind::Count; ++k) {
        t.video[k] = g_video[k].load(std::memory_order_relaxed);
        t.video_all += t.video[k];
    }
    t.system = g_system.load(std::memory_order_relaxed);
    return t;
}

const char* Name(VramKind kind)
{
    switch (kind) {
    case VramKind::ModTexture:
        return "mod textures";
    case VramKind::ModBuffer:
        return "mod buffers";
    case VramKind::EnlargedGameBuffer:
        return "enlarged game buffers";
    case VramKind::ConstantCopy:
        return "constant buffer copies";
    default:
        return "other";
    }
}
} // namespace VramLedger

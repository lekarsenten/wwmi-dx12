#pragma once
// `store = $var, Resource, index` reads a buffer back at once. On DX12 the list it runs on is not submitted yet, so each
// read is recorded as a copy and the command gets the newest one of its own that the GPU has finished, frames later.
#include <d3d11_1.h>
#include <d3d12.h>
#include <wrl.h>
#include <atomic>
#include <compare>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace MigotoPort {

class StoreReadback {
public:
    // What GetReadbackBuffer hands a store: it has no memory, its copy and its Map are Record and Read.
    ID3D11Buffer* Token();
    bool IsToken(const ID3D11Resource* r) const { return r && r == token_.load(std::memory_order_acquire); }
    void Record(ID3D11Resource* src, const D3D11_BOX* box);
    HRESULT Read(D3D11_MAPPED_SUBRESOURCE* out); // E_FAIL while nothing of this read has arrived
    void Tick(); // once a frame, behind GpuProgressTick

private:
    struct Key {
        const wchar_t* command = nullptr; // the command's own ini line, by address
        const ID3D11Resource* src = nullptr;
        uint32_t at = 0;
        uint32_t bytes = 0;
        auto operator<=>(const Key&) const = default;
    };
    struct Slot {
        ID3D12Resource* buf = nullptr;
        const uint8_t* cpu = nullptr;
        D3D12_GPU_VIRTUAL_ADDRESS va = 0;
        uint32_t off = 0;
        uint32_t data = 0; // bytes of data; the mark lies behind them
        uint32_t Mark() const { return *reinterpret_cast<const volatile uint32_t*>(cpu + data); }
    };
    struct Shot {
        Slot slot;
        uint32_t mark = 0; // the GPU writes it behind the copy: a list that never ran leaves another number there
        uint64_t recorded = 0; // GpuStamp()
        uint64_t recorded_ms = 0;
        uint64_t seen = 0; // GpuStamp() when the mark was first there
    };
    struct Entry {
        std::wstring line;
        std::vector<Shot> shots;
        std::vector<uint8_t> value;
        uint32_t value_mark = 0;
    };
    struct Page {
        Microsoft::WRL::ComPtr<ID3D12Resource> buf;
        const uint8_t* cpu = nullptr;
        uint32_t size = 0;
        uint32_t used = 0;
    };
    enum class Fate { Waiting, Arrived, Lost };

    static Fate Look(Shot& s);
    bool Take(ID3D12Device* dev, uint32_t data, Slot& out);
    void ForgetOnReload();

    std::atomic<ID3D11Buffer*> token_{ nullptr };
    std::atomic<uint32_t> in_flight_{ 0 };
    std::mutex mutex_;
    std::map<Key, Entry> entries_;
    std::vector<Shot> orphans_; // of the inis before the last reload: only their memory is waited for
    std::vector<Page> pages_;
    std::map<uint32_t, std::vector<Slot>> spare_; // by bytes of data
    uint32_t next_mark_ = 0x501C1BA3u;
    unsigned generation_ = 0;
    static thread_local Key t_asked_;
    static thread_local std::vector<uint8_t> t_value_;
};
extern StoreReadback g_store_readback;

} // namespace MigotoPort

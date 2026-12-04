#include "tex_dangling.h"
#include "tex_identity.h"
#include "mod_texture_store.h"
#include "../hooks/descriptor_shadow.h"
#include "../core/frame_clock.h"
#include "../core/log.h"

TexDangling g_tex_dangling;

namespace {
struct ClearedRes {
    const ID3D12Resource* res = nullptr;
    uint32_t deaths = 0;
};

ClearedRes& ClearedSlot(const ID3D12Resource* res)
{
    thread_local ClearedRes t_cleared[1024];
    const uint64_t a = reinterpret_cast<uint64_t>(res);
    return t_cleared[((a >> 6) ^ (a >> 18)) & 1023];
}
} // namespace

uint32_t TexDangling::BucketOf(const ID3D12Resource* res)
{
    const uint64_t a = reinterpret_cast<uint64_t>(res) * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(a >> 48) & (kBuckets - 1);
}

void TexDangling::Gone(ID3D12Resource* res, bool mod)
{
    if (!res) return;
    std::lock_guard l(mutex_);
    gone_[res] = Death{ g_frame_id, mod, ++serial_ };
    deaths_[BucketOf(res)].fetch_add(1, std::memory_order_release);
    any_.store(true, std::memory_order_release);
}

bool TexDangling::Alive(ID3D12Resource* res) const
{
    TexInfo ti{};
    return g_mod_textures.IndexOf(res) >= 0 || g_tex_identity.DimsOf(reinterpret_cast<uint64_t>(res), &ti);
}

bool TexDangling::Cleared(ID3D12Resource* res, uint32_t deaths, Death* d)
{
    ClearedRes& c = ClearedSlot(res);
    if (c.res == res && c.deaths == deaths) return true;
    {
        std::lock_guard l(mutex_);
        const auto it = gone_.find(res);
        if (it == gone_.end()) {
            c = ClearedRes{ res, deaths };
            return true;
        }
        *d = it->second;
    }
    if (!Alive(res)) return false;
    if (d->mod) return true;
    std::lock_guard l(mutex_);
    const auto it = gone_.find(res);
    if (it != gone_.end() && it->second.serial == d->serial) gone_.erase(it);
    c = ClearedRes{ res, deaths };
    return true;
}

void TexDangling::Check(
    int mod, int comp, uint64_t ps, uint64_t heap, uint32_t slot, int param, uint32_t reg, ID3D12Resource* bound)
{
    if (!any_.load(std::memory_order_acquire) || !bound) return;
    ID3D12Resource* swapped = nullptr;
    uint32_t wrote_frame = 0;
    uint8_t wrote_src = 0;
    if (!g_descriptors.StampIn({ heap, slot }, &swapped, &wrote_frame, &wrote_src)) return;
    ID3D12Resource* const seen[2] = { swapped, bound };
    for (int k = 0; k < 2; ++k) {
        ID3D12Resource* const res = seen[k];
        if (!res) continue;
        Death d;
        if (Cleared(res, deaths_[BucketOf(res)].load(std::memory_order_acquire), &d)) continue;
        {
            const uint64_t key = (heap * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)slot << 20) ^ reinterpret_cast<uint64_t>(res);
            std::lock_guard l(mutex_);
            if (!logged_.insert(key).second) continue;
        }
        logger::write("DANGLING f=%u mod=%d comp=%d ps=%016llx param %d t%u heap=%llx slot=%u: the slot's %s %p is a %s "
                      "destroyed at frame %u (%u frames ago); the slot was last written at frame %u (source %u: 1 update, "
                      "2 copy, 3 view created)",
            g_frame_id, mod, comp, (unsigned long long)ps, param, reg, (unsigned long long)heap, slot,
            k == 0 ? "stamped mod texture" : "game resource", (void*)res, d.mod ? "mod texture" : "game texture",
            d.frame, g_frame_id - d.frame, wrote_frame, (unsigned)wrote_src);
    }
}

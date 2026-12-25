// hooks/compute_restore.cpp -- see compute_restore.h.
#include "compute_restore.h"
#ifdef WWMI_DEBUG
#include "../core/frame_clock.h"
#include "../core/log.h"
#include "cmd_bind_hooks.h"
#include <atomic>
#include <bit>
#endif

namespace {
// A table whose heap the game has left since is gone: the game sets it again before it reads it.
bool InGameHeap(const CmdHeaps& heaps, uint64_t table)
{
    for (const HeapBind& hb : heaps)
        if (hb.fresh && table >= hb.lo && table < hb.hi) return true;
    return false;
}
#ifdef WWMI_DEBUG
std::atomic<uint32_t> s_restores{ 0 };
std::atomic<uint32_t> s_kept{ 0 };
#endif
}

void RestoreGameComputeTables(const CmdBlock& b, ID3D12GraphicsCommandList* cl)
{
    const CmdRootArgs& g = b.cmp_root;
    if (!g.layout) return;
    for (UINT p = 0; p < std::size(g.kind); ++p)
        if (g.kind[p] == CmdRootArgs::kTable && InGameHeap(b.heaps, g.value[p]))
            cl->SetComputeRootDescriptorTable(p, D3D12_GPU_DESCRIPTOR_HANDLE{ g.value[p] });
}

void RestoreGameComputeRoot(CmdBlock& b, ID3D12GraphicsCommandList* cl)
{
    const CmdRootArgs& g = b.cmp_root;
    if (!g.layout) return;
    cl->SetComputeRootSignature(reinterpret_cast<ID3D12RootSignature*>(g.layout));
    RestoreGameComputeTables(b, cl);
    for (UINT p = 0; p < std::size(g.kind); ++p) {
        if (!g.value[p]) continue;
        switch (g.kind[p]) {
        case CmdRootArgs::kCbv: cl->SetComputeRootConstantBufferView(p, g.value[p]); break;
        case CmdRootArgs::kSrv: cl->SetComputeRootShaderResourceView(p, g.value[p]); break;
        case CmdRootArgs::kUav: cl->SetComputeRootUnorderedAccessView(p, g.value[p]); break;
        case CmdRootArgs::kTable:
        case CmdRootArgs::kNone: break;
        }
    }
    for (uint32_t i = 0; i < g.constant_count; ++i)
        cl->SetComputeRoot32BitConstant(g.constants[i].param, g.constants[i].value, g.constants[i].offset);
#ifdef WWMI_DEBUG
    b.cmp_put_back = true;
    s_restores.fetch_add(1, std::memory_order_relaxed);
#endif
}

#ifdef WWMI_DEBUG
void NoteGameCompute(reshade::api::command_list* cmd_list, const char* how)
{
    CmdBlock* const b = g_command_lists.Block(cmd_list);
    if (!b || !b->cmp_put_back) return;
    b->cmp_put_back = false;
    const uint32_t n = s_kept.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!std::has_single_bit(n)) return;
    uint64_t cs = 0;
    cmd_list->get_private_data(s_iid_cs_hash, &cs);
    logger::report("CMPKEPT %u of %u restore(s), f=%u: the game's %s (cs=%016llx) used the compute bindings it had set "
                   "before a dispatch of ours on the same list",
        n, s_restores.load(std::memory_order_relaxed), g_frame_id, how, (unsigned long long)cs);
}
#endif

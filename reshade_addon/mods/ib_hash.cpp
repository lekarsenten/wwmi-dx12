// ib_hash.cpp -- see ib_hash.h. GPU crc32c of the char VB prefix (in-place SRV read, 1024 slice CRCs read
// back and combined here) + CPU desc chain = 3dmigoto's ini `hash=`. Bounded: one dispatch per distinct
// (res,offset,byteLen), cached.
#include "ib_hash.h"
#include "wwmi_runtime.h" // WwmiReadFile / WwmiMakeBuffer
#include "../migoto/port_api.h"
#include "../instrumentation/diag_gate.h"
#include "../addon/addon.h"
#include "mods_toggles.h"
#include "../instrumentation/gpu_timer.h"
#include "../hooks/resource_tracker.h" // ResourceTracker::StateOf: the state the game's barriers left a buffer in
#include "../migoto/dx12_bridge.h" // kResStateUnknown
#include "../core/log.h"
#include "../core/d3d12_barrier.h"
#include "../core/frame_clock.h"
#include "../core/game_residency.h"
#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <tuple>
#include <wrl.h>
#include <vector>
#include <mutex>
#include <shared_mutex>
#include <unordered_set>
#include <atomic>

ModsToggles g_mods_toggles;

using Microsoft::WRL::ComPtr;

namespace {
std::shared_mutex g_mtx; // shared for the per-draw cache read, exclusive for every change
bool g_ready = false;
bool g_failed = false;
std::atomic<bool> g_ready_fast{ false }; // g_ready, readable without g_mtx
ComPtr<ID3D12RootSignature> g_rs;
ComPtr<ID3D12PipelineState> g_pso;
ComPtr<ID3D12Resource> g_out; // DEFAULT UAV
ComPtr<ID3D12Resource> g_rb; // READBACK
ID3D12Fence* g_fence = nullptr; // the present pass's fence and the value that completes the recorded list
UINT64 g_fv = 0;

// What a kept hash answers for. A mesh drawn part by part has a take that widens with its draws (neither field set:
// Lookup's grow, LookupSmall); a mod that declares the mesh's index extent has its own take over exactly that extent;
// a mesh whose vertex count a draw told has one over all of them.
struct MeshKey {
    uint64_t vb_va = 0;
    uint32_t declared_bytes = 0;
    uint32_t vertices = 0;
    bool operator==(const MeshKey& o) const { return Tied() == o.Tied(); }
    bool operator<(const MeshKey& o) const { return Tied() < o.Tied(); }
    int Turn() const { return declared_bytes ? 0 : vertices ? 1 : 2; } // of the queued: a claim waits for the first kind

private:
    std::tuple<uint64_t, uint32_t, uint32_t> Tied() const { return { vb_va, declared_bytes, vertices }; }
};
struct Job {
    ID3D12Resource* ib;
    ID3D12Resource* vb;
    uint32_t ib_off;
    uint32_t ib_bytes;
    uint32_t idx_size;
    uint32_t vb_off;
    uint32_t vb_stride;
    MeshKey key;
    bool small_mesh = false;
};
std::vector<Job> g_pending;
std::vector<Job> g_small_pending; // LookupSmall's jobs: recorded when g_pending is empty
std::unordered_set<uint64_t> g_small_queued; // their vb_va
struct Cached {
    uint32_t hash;
    uint32_t ib_bytes; // the index extent the hash was taken over
    uint32_t recheck_frame = 0; // a small mesh's take still unconfirmed: hashed again from this frame
    uint32_t changes = 0; // how often the takes of this small mesh disagreed in a row
    bool small_mesh = false;
};
std::map<MeshKey, Cached> g_cache; // by address first: a freed range is one run
std::map<uint64_t, uint32_t> g_vertex_counts; // by vertex buffer address, as VertexCount was told
// A memo entry stands while the generation of its address's bucket is the one it was taken under: a change to one
// cached mesh resets the memos of the meshes in its bucket only.
constexpr size_t kGenBuckets = 4096;
std::atomic<uint32_t> g_bucket_gen[kGenBuckets] = {};

std::atomic<uint32_t>& GenOf(uint64_t vb_va)
{
    return g_bucket_gen[((vb_va >> 8) ^ (vb_va >> 20) ^ (vb_va >> 32)) & (kGenBuckets - 1)];
}
enum MemoWait : uint8_t { kWaitNone, kWaitLookup, kWaitSmall };
struct LookupMemo {
    MeshKey key;
    uint32_t hash;
    uint32_t ib_bytes;
    uint32_t gen;
    uint32_t recheck_frame;
    uint32_t frame; // a waiting entry stands for this frame only
    MemoWait wait; // the hash is queued or in flight: the answer meanwhile, as that lookup gave it
};
constexpr uint32_t kSmallRecheckFrames = 30;
constexpr uint32_t kSmallRecheckDoublings = 7;

bool RecheckDue(uint32_t recheck_frame)
{
    return recheck_frame && g_frame_id >= recheck_frame;
}
constexpr size_t kMemoSlots = 4096;
thread_local std::unique_ptr<LookupMemo[]> t_memo;

LookupMemo& MemoFor(const MeshKey& key)
{
    if (!t_memo) t_memo = std::make_unique<LookupMemo[]>(kMemoSlots);
    const uint64_t mixed = (key.vb_va >> 8) * 0xA39628CA9AF19E87ull +
        (key.declared_bytes ^ ((uint64_t)key.vertices << 32)) * 0xA6ACE2824738343Full;
    return t_memo[(size_t)(mixed >> 52)];
}

bool MemoStands(const LookupMemo& m, const MeshKey& key, uint32_t gen, MemoWait wait)
{
    if (!(m.key == key) || m.gen != gen) return false;
    return m.wait == kWaitNone || (m.wait == wait && m.frame == g_frame_id);
}

void MemoWaiting(
    LookupMemo& m, const MeshKey& key, uint32_t meanwhile, uint32_t ib_bytes, uint32_t gen, MemoWait wait)
{
    m = LookupMemo{ key, meanwhile, ib_bytes, gen, 0, g_frame_id, wait };
}
enum BumpCause { kBumpChanged, kBumpRecheck, kBumpFreed, kBumpCauses };
#ifdef WWMI_DEBUG
enum MissCause { kMissEmpty, kMissOtherMesh, kMissStale, kMissWider, kMissRecheck, kMissUncached, kMissCauses };
std::atomic<uint32_t> g_rate_misses[kMissCauses] = {};
std::atomic<uint32_t> g_rate_bumps[kBumpCauses] = {};
#endif

void BumpGen(uint64_t vb_va, BumpCause cause)
{
    GenOf(vb_va).fetch_add(1, std::memory_order_acq_rel);
#ifdef WWMI_DEBUG
    g_rate_bumps[cause].fetch_add(1, std::memory_order_relaxed);
#else
    (void)cause;
#endif
}

#ifdef WWMI_DEBUG
MissCause MemoMiss(const LookupMemo& m, const MeshKey& key, uint32_t gen, MissCause last)
{
    if (!(m.key == key)) return m.key.vb_va ? kMissOtherMesh : kMissEmpty;
    return m.gen != gen ? kMissStale : last;
}

void NoteMiss(MissCause memo, bool cached)
{
    g_rate_misses[cached ? memo : kMissUncached].fetch_add(1, std::memory_order_relaxed);
}
#endif

struct CountMemo {
    uint64_t vb_va;
    uint32_t gen;
    uint32_t vertices;
};
thread_local std::unique_ptr<CountMemo[]> t_counts;

bool MemoGoesStale(const Cached& was, const Cached& now)
{
    if (was.hash != now.hash || now.ib_bytes < was.ib_bytes) return true;
    return now.recheck_frame && (!was.recheck_frame || now.recheck_frame < was.recheck_frame);
}

void StoreLocked(const MeshKey& key, const Cached& c)
{
    const auto [it, fresh] = g_cache.try_emplace(key, c);
    if (fresh) return;
    const Cached was = it->second;
    it->second = c;
    if (!MemoGoesStale(was, c)) return;
    BumpGen(key.vb_va, was.hash != c.hash || c.ib_bytes < was.ib_bytes ? kBumpChanged : kBumpRecheck);
}
// one hash in flight at a time (NON-BLOCKING: dispatch, read the result a later present -- never stall).
bool g_inflight = false;
UINT64 g_inflight_fv = 0;
Job g_inflight_job = {};
bool g_inflight_stale = false; // its region was rewritten while it computed: do not cache
bool g_recorded = false; // Record wrote a dispatch this frame; Submitted names its fence
LARGE_INTEGER g_inflight_t0 = {};
uint64_t g_inflight_ext = 0; // vb view extent (vbW - vb_off) of the in-flight job
std::atomic<uint32_t> g_ibhash_slow_logged{ 0 };
std::atomic<uint32_t> g_ibhash_skip_logged{ 0 };
LARGE_INTEGER g_rate_t0 = {};
uint32_t g_rate_jobs = 0;
uint32_t g_rate_slow = 0;
uint64_t g_rate_bytes = 0;
double g_rate_max_ms = 0.0;

double QpcMs(const LARGE_INTEGER& a, const LARGE_INTEGER& b)
{
    LARGE_INTEGER fq;
    QueryPerformanceFrequency(&fq);
    return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)fq.QuadPart;
}

// THE SHADER'S OUTPUT: a header and one (crc, bytes) per thread of the slice pass. See IbVbHash.hlsl.
static constexpr uint32_t kThreads = 1024;
static constexpr uint64_t kSlice = 4096;

uint32_t SliceGroups(uint64_t vb_extent)
{
    const uint64_t bytes = (std::min)(vb_extent, (uint64_t)0xFFFFFFFFu);
    const uint64_t per_group = kThreads * kSlice;
    return (uint32_t)(std::max)((bytes + per_group - 1) / per_group, (uint64_t)1);
}

uint64_t OutBytes(uint32_t slices)
{
    return 8 + (uint64_t)slices * 8;
}

uint64_t g_out_bytes = 0;
uint32_t g_inflight_slices = 0;

bool EnsureOut(ID3D12Device* dev, uint64_t bytes)
{
    if (bytes <= g_out_bytes) return true;
    ComPtr<ID3D12Resource> out = WwmiMakeBuffer(dev, bytes, D3D12_HEAP_TYPE_DEFAULT,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ComPtr<ID3D12Resource> rb =
        WwmiMakeBuffer(dev, bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    if (!out || !rb) return false;
    g_out = out;
    g_rb = rb;
    g_out_bytes = bytes;
    return true;
}

uint32_t gf2_times(const uint32_t* mat, uint32_t vec)
{
    uint32_t sum = 0;
    for (; vec; vec >>= 1, ++mat)
        if (vec & 1u) sum ^= *mat;
    return sum;
}

void gf2_square(uint32_t* square, const uint32_t* mat)
{
    for (int n = 0; n < 32; ++n) square[n] = gf2_times(mat, mat[n]);
}

struct CombineOp {
    uint64_t len = 0;
    uint32_t m[32] = {};

    uint32_t operator()(uint32_t crc1, uint32_t crc2, uint64_t len2)
    {
        if (len2 == 0) return crc1;
        if (len2 != len) {
            len = len2;
            build(len2);
        }
        return gf2_times(m, crc1) ^ crc2;
    }

    void build(uint64_t bytes)
    {
        uint32_t base[32];
        uint32_t sq[32];
        uint32_t acc[32];
        base[0] = 0x82F63B78u; // one zero bit: the reflected polynomial
        for (int n = 1; n < 32; ++n) base[n] = 1u << (n - 1);
        for (int k = 0; k < 3; ++k) { // 8 bits
            gf2_square(sq, base);
            for (int n = 0; n < 32; ++n) base[n] = sq[n];
        }
        for (int n = 0; n < 32; ++n) m[n] = 1u << n; // identity
        for (;;) {
            if (bytes & 1u) {
                for (int n = 0; n < 32; ++n) acc[n] = gf2_times(base, m[n]);
                for (int n = 0; n < 32; ++n) m[n] = acc[n];
            }
            bytes >>= 1;
            if (!bytes) break;
            gf2_square(sq, base);
            for (int n = 0; n < 32; ++n) base[n] = sq[n];
        }
    }
};

uint32_t chain_desc(uint32_t data_crc, uint32_t byteWidth)
{
    uint32_t desc[6] = { byteWidth, 0u, 0x9u, 0u, 0u, 0u };
    return PortApi::Crc32c(data_crc, desc, sizeof(desc));
}
}

namespace IbHash {

bool Init(ID3D12Device* dev)
{
    if (g_ready_fast.load(std::memory_order_acquire)) return true;
    std::unique_lock l(g_mtx);
    if (g_ready) return true;
    if (g_failed || !dev) return false;
    D3D12_ROOT_PARAMETER rp[4] = {};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rp[0].Constants.ShaderRegister = 0;
    rp[0].Constants.Num32BitValues = 6;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    rp[1].Descriptor.ShaderRegister = 0; // t0 = IB
    rp[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    rp[2].Descriptor.ShaderRegister = 1; // t1 = VB
    rp[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    rp[3].Descriptor.ShaderRegister = 0; // u0 = out (crc,vbBytes)
    D3D12_ROOT_SIGNATURE_DESC rsd = {};
    rsd.NumParameters = 4;
    rsd.pParameters = rp;
    ComPtr<ID3DBlob> bl;
    ComPtr<ID3DBlob> er;
    if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &bl, &er))) {
        logger::write("IbHash: rootsig fail");
        g_failed = true;
        return false;
    }
    if (FAILED(dev->CreateRootSignature(0, bl->GetBufferPointer(), bl->GetBufferSize(), IID_PPV_ARGS(&g_rs)))) {
        g_failed = true;
        return false;
    }
    auto cso = WwmiReadFile((g_addon.cso_dir + L"\\IbVbHash.cso").c_str());
    if (cso.empty()) {
        logger::write("IbHash: IbVbHash.cso missing");
        g_failed = true;
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = g_rs.Get();
    pd.CS.pShaderBytecode = cso.data();
    pd.CS.BytecodeLength = cso.size();
    if (FAILED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&g_pso)))) {
        logger::write("IbHash: PSO fail");
        g_failed = true;
        return false;
    }
    if (!EnsureOut(dev, OutBytes(kThreads))) {
        g_failed = true;
        return false;
    }
    g_ready = true;
    g_ready_fast.store(true, std::memory_order_release);
    logger::write("IbHash: initialized (GPU crc32c, in the present pass)");
    return true;
}

uint32_t Lookup(ID3D12Resource* ib_res, uint32_t ib_off, uint32_t ib_bytes, uint32_t idx_size, ID3D12Resource* vb_res,
    uint32_t vb_off, uint32_t vb_stride, bool grow, uint32_t vertices)
{
    if (!ib_res || !vb_res || !ib_bytes || !idx_size || !vb_stride) return 0;
    if (!Init(g_addon.d3d12_device)) return 0;
    const uint64_t vb_va = vb_res->GetGPUVirtualAddress() + vb_off; // UNIQUE per char (pooled VBs)
    const MeshKey key{ vb_va, grow || vertices ? 0u : ib_bytes, vertices };
    LookupMemo& m = MemoFor(key);
    const uint32_t gen = GenOf(vb_va).load(std::memory_order_acquire);
    if (MemoStands(m, key, gen, kWaitLookup) && !(grow && (m.hash || m.wait) && ib_bytes > m.ib_bytes))
        return m.hash;
#ifdef WWMI_DEBUG
    const MissCause memo_miss = MemoMiss(m, key, gen, kMissWider);
#endif
    uint32_t meanwhile = 0;
    {
        std::shared_lock l(g_mtx); // the hot path: a cached hash, read in parallel
        auto it = g_cache.find(key);
#ifdef WWMI_DEBUG
        NoteMiss(memo_miss, it != g_cache.end());
#endif
        const bool further = grow && it != g_cache.end() && it->second.hash && ib_bytes > it->second.ib_bytes;
        if (it != g_cache.end() && !further) {
            m = LookupMemo{ key, it->second.hash, it->second.ib_bytes, gen, it->second.recheck_frame, 0, kWaitNone };
            return it->second.hash;
        }
        meanwhile = further ? it->second.hash : 0;
        if (g_inflight && g_inflight_job.key == key) { // being computed
            MemoWaiting(m, key, meanwhile, ib_bytes, gen, kWaitLookup);
            return meanwhile;
        }
    }
    std::unique_lock l(g_mtx);
    if (g_inflight && g_inflight_job.key == key) {
        MemoWaiting(m, key, meanwhile, ib_bytes, gen, kWaitLookup);
        return meanwhile;
    }
    for (auto& j : g_pending) {
        if (j.key == key) { // dedup pending; a queued job may still widen
            if (grow && ib_bytes > j.ib_bytes) j.ib_bytes = ib_bytes;
            MemoWaiting(m, key, meanwhile, ib_bytes, gen, kWaitLookup);
            return meanwhile;
        }
    }
    if (!grow || g_pending.size() < 32) { // a claim waits for a take that does not widen: never turned away
        ib_res->AddRef();
        vb_res->AddRef();
        g_pending.push_back({ ib_res, vb_res, ib_off, ib_bytes, idx_size, vb_off, vb_stride, key });
    }
    MemoWaiting(m, key, meanwhile, ib_bytes, gen, kWaitLookup);
    return meanwhile;
}

uint32_t VertexCount(uint64_t vb_va, uint32_t told)
{
    if (!t_counts) t_counts = std::make_unique<CountMemo[]>(kMemoSlots);
    CountMemo& m = t_counts[(size_t)(((vb_va >> 8) * 0xA39628CA9AF19E87ull) >> 52)];
    const uint32_t gen = GenOf(vb_va).load(std::memory_order_acquire);
    if (m.vb_va == vb_va && m.gen == gen && (m.vertices || !told)) return m.vertices;
    uint32_t known = 0;
    {
        std::shared_lock l(g_mtx);
        const auto it = g_vertex_counts.find(vb_va);
        if (it != g_vertex_counts.end()) known = it->second;
    }
    if (!known && told) {
        std::unique_lock l(g_mtx);
        known = g_vertex_counts.try_emplace(vb_va, told).first->second;
        BumpGen(vb_va, kBumpChanged); // the threads that remember "not told"
    }
    m = CountMemo{ vb_va, known && told ? GenOf(vb_va).load(std::memory_order_acquire) : gen, known };
    return known;
}

uint32_t LookupSmall(ID3D12Resource* ib_res, uint32_t ib_off, uint32_t ib_bytes, uint32_t idx_size,
    ID3D12Resource* vb_res, uint32_t vb_off, uint32_t vb_stride)
{
    if (!ib_res || !vb_res || !ib_bytes || !idx_size || !vb_stride) return 0;
    if (!Init(g_addon.d3d12_device)) return 0;
    const uint64_t vb_va = vb_res->GetGPUVirtualAddress() + vb_off;
    const MeshKey key{ vb_va };
    LookupMemo& m = MemoFor(key);
    const uint32_t gen = GenOf(vb_va).load(std::memory_order_acquire);
    const auto due = [ib_bytes](const auto& take) { // a LookupMemo or a Cached: unconfirmed, or this draw reaches further
        return RecheckDue(take.recheck_frame) || (take.hash && ib_bytes > take.ib_bytes);
    };
    if (MemoStands(m, key, gen, kWaitSmall) && (m.wait || !due(m))) return m.hash;
#ifdef WWMI_DEBUG
    const MissCause memo_miss = MemoMiss(m, key, gen, kMissRecheck);
#endif
    uint32_t kept = 0;
    {
        std::shared_lock l(g_mtx);
        const bool busy = (g_inflight && g_inflight_job.key == key) || g_small_queued.count(vb_va);
        auto it = g_cache.find(key);
#ifdef WWMI_DEBUG
        NoteMiss(memo_miss, it != g_cache.end());
#endif
        if (it != g_cache.end()) {
            if (busy && due(it->second)) {
                MemoWaiting(m, key, it->second.hash, ib_bytes, gen, kWaitSmall);
                return it->second.hash;
            }
            m = LookupMemo{ key, it->second.hash, it->second.ib_bytes, gen, it->second.recheck_frame, 0, kWaitNone };
            if (!due(it->second)) return it->second.hash;
            kept = it->second.hash;
        } else if (busy) {
            MemoWaiting(m, key, 0, ib_bytes, gen, kWaitSmall);
            return 0;
        }
    }
    D3D12_HEAP_PROPERTIES hp = {};
    D3D12_HEAP_FLAGS hf = D3D12_HEAP_FLAG_NONE;
    const bool cpu_written = SUCCEEDED(vb_res->GetHeapProperties(&hp, &hf)) && hp.Type != D3D12_HEAP_TYPE_DEFAULT;
    std::unique_lock l(g_mtx);
    if ((g_inflight && g_inflight_job.key == key) || g_small_queued.count(vb_va)) {
        MemoWaiting(m, key, kept, ib_bytes, gen, kWaitSmall);
        return kept;
    }
    auto it = g_cache.find(key);
    if (it != g_cache.end()) {
        if (!due(it->second)) return it->second.hash;
        ib_bytes = (std::max)(ib_bytes, it->second.ib_bytes); // a recheck never narrows the take
    }
    if (it == g_cache.end() && cpu_written) {
        StoreLocked(key, Cached{ 0, ib_bytes });
        return 0;
    }
    MemoWaiting(m, key, kept, ib_bytes, gen, kWaitSmall);
    for (const Job& j : g_pending)
        if (j.key == key) return kept;
    ib_res->AddRef();
    vb_res->AddRef();
    g_small_pending.push_back({ ib_res, vb_res, ib_off, ib_bytes, idx_size, vb_off, vb_stride, key, true });
    g_small_queued.insert(vb_va);
    return kept;
}

#ifdef WWMI_DEBUG
std::string PoisonSmall(uint64_t vb_va)
{
    std::unique_lock l(g_mtx);
    auto it = g_cache.find(MeshKey{ vb_va });
    if (it == g_cache.end() || !it->second.small_mesh) return "ERR no small-mesh hash kept for that address";
    const uint32_t was = it->second.hash;
    it->second.hash = ~was;
    it->second.recheck_frame = g_frame_id + kSmallRecheckFrames;
    it->second.changes = 0;
    BumpGen(vb_va, kBumpChanged);
    char out[160];
    std::snprintf(out, sizeof out, "%llx: kept %08x, now %08x until its re-hash from frame %u",
        (unsigned long long)vb_va, was, ~was, it->second.recheck_frame);
    logger::write("PIPE: smallpoison %s", out);
    return out;
}
#endif

void ForgetRange(uint64_t va, uint64_t bytes)
{
    if (!va || !bytes) return;
    const MeshKey lo{ va };
    const MeshKey hi{ va + bytes };
    const auto inside = [va, bytes](const Job& j) { return j.key.vb_va >= va && j.key.vb_va < va + bytes; };
    {
        std::shared_lock l(g_mtx);
        if (g_cache.lower_bound(lo) == g_cache.lower_bound(hi) &&
            g_vertex_counts.lower_bound(va) == g_vertex_counts.lower_bound(va + bytes) &&
            !(g_inflight && inside(g_inflight_job)) &&
            std::none_of(g_pending.begin(), g_pending.end(), inside) &&
            std::none_of(g_small_pending.begin(), g_small_pending.end(), inside))
            return;
    }
    std::vector<Job> dropped;
    {
        std::unique_lock l(g_mtx);
        const auto first = g_cache.lower_bound(lo);
        const auto last = g_cache.lower_bound(hi);
        for (auto it = first; it != last; ++it) BumpGen(it->first.vb_va, kBumpFreed);
        g_cache.erase(first, last);
        const auto count_first = g_vertex_counts.lower_bound(va);
        const auto count_last = g_vertex_counts.lower_bound(va + bytes);
        for (auto it = count_first; it != count_last; ++it) BumpGen(it->first, kBumpFreed);
        g_vertex_counts.erase(count_first, count_last);
        if (g_inflight && inside(g_inflight_job)) g_inflight_stale = true;
        for (size_t i = 0; i < g_pending.size();) {
            if (inside(g_pending[i])) {
                dropped.push_back(g_pending[i]);
                g_pending.erase(g_pending.begin() + i);
            } else {
                ++i;
            }
        }
        for (size_t i = 0; i < g_small_pending.size();) {
            if (inside(g_small_pending[i])) {
                dropped.push_back(g_small_pending[i]);
                g_small_queued.erase(g_small_pending[i].key.vb_va);
                g_small_pending.erase(g_small_pending.begin() + i);
            } else {
                ++i;
            }
        }
    }
    for (const Job& j : dropped) {
        j.ib->Release();
        j.vb->Release();
    }
}

void DrainQueue()
{
    if (g_inflight) {
        if (g_recorded || !g_fence) return;
        const UINT64 completed = g_fence->GetCompletedValue();
        if (completed == UINT64_MAX || completed < g_inflight_fv)
            return; // still computing -- check next present
        void* p = nullptr;
        D3D12_RANGE rr = { 0, (SIZE_T)OutBytes(g_inflight_slices) };
        uint32_t data_crc = 0;
        uint32_t vbBytes = 0;
        if (SUCCEEDED(g_rb->Map(0, &rr, &p)) && p) {
            const uint32_t* o = reinterpret_cast<const uint32_t*>(p);
            vbBytes = o[0]; // clamped to the view by the shader
            data_crc = o[2];
            CombineOp combine;
            for (uint32_t k = 1; k < g_inflight_slices; ++k)
                data_crc = combine(data_crc, o[2 + k * 2], o[3 + k * 2]);
            D3D12_RANGE w = { 0, 0 };
            g_rb->Unmap(0, &w);
        }
        uint32_t full = chain_desc(data_crc, vbBytes);
        if (!vbBytes) // the shader cannot write 0 here: the dispatch did not run
            logger::write(
                "IBHASH-ZERO: a collected job holds vbBytes=0 -- its dispatch never ran | ib_off=%u ibBytes=%u idx=%u stride=%u vbExtent=%llu vb_va=%llx",
                g_inflight_job.ib_off, g_inflight_job.ib_bytes, g_inflight_job.idx_size, g_inflight_job.vb_stride,
                (unsigned long long)g_inflight_ext, (unsigned long long)g_inflight_job.key.vb_va);
        if (g_debug) {
            LARGE_INTEGER t1;
            QueryPerformanceCounter(&t1);
            const double ms = QpcMs(g_inflight_t0, t1);
            const Job& ij = g_inflight_job;
            const bool slow = ms >= 100.0 || vbBytes >= (1u << 20);
            ++g_rate_jobs;
            g_rate_bytes += vbBytes;
            if (ms > g_rate_max_ms) g_rate_max_ms = ms;
            if (slow) ++g_rate_slow;
            if (slow && g_ibhash_slow_logged.fetch_add(1, std::memory_order_relaxed) < 2000)
                logger::write(
                    "IBHASH-SLOW %.1f ms dispatch-to-seen | vbBytes=%u (%u vertices x stride %u) vbExtent=%llu B"
                    " | ib_off=%u ibBytes=%u idx=%u (%u indices) vb_va=%llx",
                    ms, vbBytes, ij.vb_stride ? vbBytes / ij.vb_stride : 0u, ij.vb_stride,
                    (unsigned long long)g_inflight_ext, ij.ib_off, ij.ib_bytes, ij.idx_size, ij.ib_bytes / ij.idx_size,
                    (unsigned long long)ij.key.vb_va);
            if (!g_rate_t0.QuadPart) g_rate_t0 = t1;
            if (QpcMs(g_rate_t0, t1) >= 10000.0) {
                char memo[384] = "";
#ifdef WWMI_DEBUG
                uint32_t miss[kMissCauses];
                uint32_t misses = 0;
                for (int i = 0; i < kMissCauses; ++i) {
                    miss[i] = g_rate_misses[i].exchange(0, std::memory_order_relaxed);
                    misses += miss[i];
                }
                std::snprintf(memo, sizeof memo,
                    "; %u lookups past the per-thread memo (%u first on the thread, %u another mesh in the slot, %u "
                    "stale, %u a wider extent, %u a small mesh's recheck due, %u not hashed yet); bucket resets: %u by "
                    "a changed hash, %u by a small mesh's recheck, %u by a freed buffer",
                    misses, miss[kMissEmpty], miss[kMissOtherMesh], miss[kMissStale], miss[kMissWider],
                    miss[kMissRecheck], miss[kMissUncached],
                    g_rate_bumps[kBumpChanged].exchange(0, std::memory_order_relaxed),
                    g_rate_bumps[kBumpRecheck].exchange(0, std::memory_order_relaxed),
                    g_rate_bumps[kBumpFreed].exchange(0, std::memory_order_relaxed));
#endif
                logger::write(
                    "IBHASH-RATE last %.0f s: %u hashes, %llu VB bytes, slowest %.1f ms, %u slow (>=100 ms or >=1 MB)%s",
                    QpcMs(g_rate_t0, t1) / 1000.0, g_rate_jobs, (unsigned long long)g_rate_bytes, g_rate_max_ms,
                    g_rate_slow, memo);
                g_rate_t0 = t1;
                g_rate_jobs = 0;
                g_rate_slow = 0;
                g_rate_bytes = 0;
                g_rate_max_ms = 0.0;
            }
        }
        logger::trace("IBHASH vb_va=%llx ibBytes=%u idx=%u stride=%u vbBytes=%u dataCrc=%08x FULL(vbHash)=%08x",
            (unsigned long long)g_inflight_job.key.vb_va, g_inflight_job.ib_bytes, g_inflight_job.idx_size,
            g_inflight_job.vb_stride, vbBytes, data_crc, full);
        Job done;
#ifdef WWMI_DEBUG
        bool changed = false;
        uint32_t replaced = 0;
        uint32_t retry_in = 0;
        Cached narrower{ 0, 0 };
#endif
        {
            std::unique_lock l(g_mtx);
            if (vbBytes && !g_inflight_stale) { // 0 bytes: not run, the next draw requeues
                Cached c{ full, g_inflight_job.ib_bytes };
                c.small_mesh = g_inflight_job.small_mesh;
                if (c.small_mesh) {
                    const auto it = g_cache.find(g_inflight_job.key);
                    const bool earlier =
                        it != g_cache.end() && it->second.recheck_frame && it->second.ib_bytes == c.ib_bytes;
#ifdef WWMI_DEBUG
                    if (it != g_cache.end() && it->second.ib_bytes < c.ib_bytes && it->second.hash != full)
                        narrower = it->second;
#endif
                    if (!earlier || it->second.hash != full) {
                        c.changes = earlier ? it->second.changes + 1 : 0;
                        c.recheck_frame =
                            g_frame_id + (kSmallRecheckFrames << (std::min)(c.changes, kSmallRecheckDoublings));
#ifdef WWMI_DEBUG
                        if (earlier) {
                            changed = true;
                            replaced = it->second.hash;
                            retry_in = c.recheck_frame - g_frame_id;
                        }
#endif
                    }
                }
                StoreLocked(g_inflight_job.key, c);
            }
            done = g_inflight_job;
            g_inflight = false;
            g_inflight_stale = false;
        }
#ifdef WWMI_DEBUG
        if (changed)
            logger::write("SMALLHASH-CHANGED vb_va=%llx: %08x taken again as %08x; kept unconfirmed, re-hashed in %u "
                          "frames",
                (unsigned long long)done.key.vb_va, replaced, full, retry_in);
        if (narrower.hash)
            logger::report("SMALLHASH-WIDENED vb_va=%llx: %08x over %u index bytes, %08x over %u",
                (unsigned long long)done.key.vb_va, narrower.hash, narrower.ib_bytes, full, done.ib_bytes);
#endif
        done.ib->Release();
        done.vb->Release();
    }
}

static D3D12_RESOURCE_STATES SrvStateOf(ID3D12Resource* res)
{
    const uint32_t s = g_resources.StateOf(res);
    if (s == MigotoPort::kResStateUnknown || s == (uint32_t)D3D12_RESOURCE_STATE_COMMON || s == kTrackedCommon)
        return D3D12_RESOURCE_STATE_COMMON;
    return (D3D12_RESOURCE_STATES)s;
}

bool Record(ID3D12GraphicsCommandList* cl)
{
    if (!cl || g_inflight) return false; // one hash in flight at a time
    Job j;
    {
        std::unique_lock l(g_mtx);
        if (!g_ready) return false;
        if (!g_pending.empty()) {
            const auto next = std::min_element(g_pending.begin(), g_pending.end(),
                [](const Job& a, const Job& b) { return a.key.Turn() < b.key.Turn(); }); // the oldest of its kind
            j = *next;
            g_pending.erase(next);
        } else if (!g_small_pending.empty()) {
            j = g_small_pending.front();
            g_small_pending.erase(g_small_pending.begin());
        } else {
            return false;
        }
    }
    uint64_t ibW = j.ib->GetDesc().Width;
    uint64_t vbW = j.vb->GetDesc().Width;
    if ((uint64_t)j.ib_off + j.ib_bytes > ibW || j.vb_off >= vbW) { // bad range -> cache 0, skip
        {
            std::unique_lock l(g_mtx);
            StoreLocked(j.key, Cached{ 0, j.ib_bytes });
            if (j.small_mesh) g_small_queued.erase(j.key.vb_va);
        }
        j.ib->Release();
        j.vb->Release();
        return false;
    }
    if (g_mods_toggles.ibhash_gpu_skip) { // X35: same outcome as a bad range -- cached 0, no dispatch
        if (g_debug && g_ibhash_skip_logged.fetch_add(1, std::memory_order_relaxed) < 50)
            logger::write(
                "IBHASH-SKIP vb_va=%llx ibBytes=%u idx=%u stride=%u vbExtent=%llu B -- X35 on, cached 0, not dispatched",
                (unsigned long long)j.key.vb_va, j.ib_bytes, j.idx_size, j.vb_stride,
                (unsigned long long)(vbW - j.vb_off));
        {
            std::unique_lock l(g_mtx);
            StoreLocked(j.key, Cached{ 0, j.ib_bytes });
            if (j.small_mesh) g_small_queued.erase(j.key.vb_va);
        }
        j.ib->Release();
        j.vb->Release();
        return false;
    }
    const uint64_t vb_ext = vbW - j.vb_off; // the view's extent: the shader clamps to it
    const uint32_t groups = SliceGroups(vb_ext);
    if (!EnsureOut(g_addon.d3d12_device, OutBytes(groups * kThreads))) {
        logger::report("IBHASH: no room for the slice table of a %llu B vertex buffer view -- not hashed now, "
                       "asked again at its next draw",
            (unsigned long long)vb_ext);
        {
            std::unique_lock l(g_mtx);
            if (j.small_mesh) g_small_queued.erase(j.key.vb_va);
        }
        j.ib->Release();
        j.vb->Release();
        return false;
    }
    if (!g_game_residency.Keep(g_addon.d3d12_device, j.ib) || !g_game_residency.Keep(g_addon.d3d12_device, j.vb)) {
        {
            std::unique_lock l(g_mtx);
            if (j.small_mesh) g_small_queued.erase(j.key.vb_va); // asked again at its next draw
        }
        j.ib->Release();
        j.vb->Release();
        return false;
    }
    const D3D12_RESOURCE_STATES ib_st = SrvStateOf(j.ib);
    const D3D12_RESOURCE_STATES vb_st = SrvStateOf(j.vb);
    const bool ib_tr =
        ib_st != D3D12_RESOURCE_STATE_COMMON && !(ib_st & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    const bool vb_tr = vb_st != D3D12_RESOURCE_STATE_COMMON &&
        !(vb_st & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) && j.vb != j.ib;
    if (ib_tr) TransitionBarrier(cl, j.ib, ib_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if (vb_tr) TransitionBarrier(cl, j.vb, vb_st, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    cl->SetPipelineState(g_pso.Get());
    cl->SetComputeRootSignature(g_rs.Get());
    uint32_t consts[6] = { j.ib_bytes, j.idx_size, j.vb_stride,
        vb_ext > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)vb_ext, 0u, j.key.vertices };
    cl->SetComputeRoot32BitConstants(0, 6, consts, 0);
    cl->SetComputeRootShaderResourceView(1, j.ib->GetGPUVirtualAddress() + j.ib_off); // t0 IB
    cl->SetComputeRootShaderResourceView(2, j.vb->GetGPUVirtualAddress() + j.vb_off); // t1 VB
    cl->SetComputeRootUnorderedAccessView(3, g_out->GetGPUVirtualAddress());
    const int gt = g_gpu_timer.Begin(cl, GT_IbHash);
    void* const hp = HotPath::GpuBracketBegin(cl, GT_IbHash);
    cl->Dispatch(1, 1, 1);
    D3D12_RESOURCE_BARRIER header{};
    header.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    header.UAV.pResource = g_out.Get();
    cl->ResourceBarrier(1, &header);
    cl->SetComputeRoot32BitConstant(0, 1u, 4);
    cl->Dispatch(groups, 1, 1);
    HotPath::GpuBracketEnd(cl, hp);
    g_gpu_timer.End(cl, gt);
    if (ib_tr) TransitionBarrier(cl, j.ib, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, ib_st);
    if (vb_tr) TransitionBarrier(cl, j.vb, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, vb_st);
    const uint64_t out_bytes = OutBytes(groups * kThreads);
    CopyAsSource(cl, g_out.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
        [&] { cl->CopyBufferRegion(g_rb.Get(), 0, g_out.Get(), 0, out_bytes); });
    QueryPerformanceCounter(&g_inflight_t0);
    g_inflight_ext = vb_ext;
    g_inflight_slices = groups * kThreads;
    {
        std::unique_lock l(g_mtx); // the fence comes with Submitted
        g_inflight = true;
        g_recorded = true;
        g_inflight_job = j;
        if (j.small_mesh) g_small_queued.erase(j.key.vb_va);
    }
    return true;
}

void Submitted(ID3D12Fence* fence, uint64_t value)
{
    std::unique_lock l(g_mtx);
    if (!g_recorded) return;
    g_recorded = false;
    if (!g_inflight) return;
    g_fence = fence; // read the result once this value passes
    g_inflight_fv = value;
}

void NotSubmitted()
{
    Job j;
    {
        std::unique_lock l(g_mtx);
        if (!g_recorded) return;
        g_recorded = false;
        g_inflight = false;
        g_inflight_stale = false;
        j = g_inflight_job;
    }
    j.ib->Release();
    j.vb->Release();
}

void LogInflight(const char* why)
{
    if (!g_inflight) {
        logger::write("IBHASH-INFLIGHT (%s): no hash dispatch was in flight", why);
        return;
    }
    LARGE_INTEGER t1;
    QueryPerformanceCounter(&t1);
    const Job& ij = g_inflight_job;
    logger::write("IBHASH-INFLIGHT (%s): a hash was dispatched %.1f ms earlier and never collected | ib_off=%u "
                  "ibBytes=%u idx=%u (%u indices) stride=%u vbExtent=%llu B vb_va=%llx",
        why, QpcMs(g_inflight_t0, t1), ij.ib_off, ij.ib_bytes, ij.idx_size,
        ij.idx_size ? ij.ib_bytes / ij.idx_size : 0u, ij.vb_stride, (unsigned long long)g_inflight_ext,
        (unsigned long long)ij.key.vb_va);
}

} // namespace IbHash

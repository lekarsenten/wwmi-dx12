// skel_capture.cpp -- see skel_capture.h.
#include "../addon_common.h"
#ifdef WWMI_DEBUG
#include "skel_capture.h"
#include "removal_pin.h"
#include "../core/d3d12_buffer.h"
#include "../core/gpu_progress.h"
#include "../core/utils.h"
#include "../migoto/dx12_bridge.h"
#include "../migoto/dx12_context.h"
#include "../migoto/dx12_pipeline.h"
#include "../migoto/dx12_wrap.h"
#include "../mods/game_cb_reader.h"
#include <algorithm>
#include <cstdio>
#include <cwctype>

SkelCapture g_skel_capture;

namespace {
constexpr UINT64 kPageBytes = 32ull << 20;
constexpr uint32_t kGameBones = 12288;
constexpr UINT kCb4 = 4;
constexpr UINT kCb3 = 3;
thread_local uint64_t t_root[2] = {}; // vs-cb4, vs-cb3 as last bound by the engine on this thread
}

int32_t SkelCapture::TakeGpu(ID3D12Device* dev, UINT64 bytes, Page** page, UINT64* at)
{
    bytes = (bytes + 255) & ~255ull;
    if (pages_.empty() || pages_.back().size - pages_.back().used < bytes) {
        Page p;
        p.size = (std::max)(kPageBytes, bytes);
        if (FAILED(CreateD3D12Buffer(dev, D3D12_HEAP_TYPE_READBACK, p.size, D3D12_RESOURCE_STATE_COPY_DEST, &p.buf)))
            return -1;
        void* m = nullptr;
        if (FAILED(p.buf->Map(0, nullptr, &m)) || !m) return -1;
        p.cpu = static_cast<const uint8_t*>(m);
        pages_.push_back(std::move(p));
    }
    Page& p = pages_.back();
    *page = &p;
    *at = p.used;
    p.used += bytes;
    blobs_.push_back({ (int32_t)pages_.size() - 1, (uint32_t)bytes, *at });
    stamp_ = GpuStamp();
    return (int32_t)blobs_.size() - 1;
}

int32_t SkelCapture::TakeGame(const Game& g)
{
    if (!g.res || !g.va) return -1;
    if (const auto it = game_by_va_.find(g.va); it != game_by_va_.end()) return it->second;
    const size_t at = cpu_.size();
    cpu_.resize(at + kGameBones);
    const uint32_t got = g_game_cbs.Snapshot(g.res, g.va, cpu_.data() + at, kGameBones, true);
    if (!got) {
        cpu_.resize(at);
        return -1;
    }
    blobs_.push_back({ -1, kGameBones, at });
    return game_by_va_[g.va] = (int32_t)blobs_.size() - 1;
}

int32_t SkelCapture::TakePositions(ID3D12GraphicsCommandList* cl, ID3D12Device* dev)
{
    ID3D11Buffer* const b = MigotoPort::State().vb[0];
    MigotoPort::WrapResource* const w = b ? MigotoPort::AsWrapResource(b) : nullptr;
    if (!w || !w->dx12 || w->foreign || w->gpu_va || w->heap_type == D3D12_HEAP_TYPE_UPLOAD) return -1;
    const UINT64 width = w->dx12->GetDesc().Width;
    if (width < kSlices * kSliceBytes) return -1;
    Page* page = nullptr;
    UINT64 at = 0;
    const int32_t id = TakeGpu(dev, kSlices * kSliceBytes, &page, &at);
    if (id < 0) return -1;
    MigotoPort::TransitionResource(cl, b, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const UINT64 step = (width - kSliceBytes) / (kSlices - 1) & ~3ull;
    for (UINT64 i = 0; i < kSlices; ++i)
        cl->CopyBufferRegion(page->buf.Get(), at + i * kSliceBytes, w->dx12, i * step, kSliceBytes);
    MigotoPort::TransitionResource(
        cl, b, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    RemovalPin::Ours(cl, "skelcap");
    return id;
}

void SkelCapture::NoteCopy(
    ID3D12GraphicsCommandList* cl, ID3D12Resource* src, UINT64 at, UINT bytes, D3D12_GPU_VIRTUAL_ADDRESS va)
{
    ID3D12Device* const dev = MigotoPort::GetDx12Bridge().device;
    if (!On() || !cl || !src || !dev) return;
    std::lock_guard l(mutex_);
    Page* page = nullptr;
    UINT64 to = 0;
    const int32_t id = TakeGpu(dev, bytes, &page, &to);
    if (id < 0) return;
    cl->CopyBufferRegion(page->buf.Get(), to, src, at, bytes);
    by_va_[va] = id;
}

void SkelCapture::NoteRoot(UINT slot, D3D12_GPU_VIRTUAL_ADDRESS va)
{
    if (slot == kCb4) t_root[0] = va;
    if (slot == kCb3) t_root[1] = va;
}

void SkelCapture::NoteDraw(ID3D12GraphicsCommandList* cl, const void* section, const std::wstring& ns,
    SkelCaptureDraw d, const Game& cb4, const Game& cb3)
{
    ID3D12Device* const dev = MigotoPort::GetDx12Bridge().device;
    if (!On() || !dev) return;
    std::lock_guard l(mutex_);
    const auto same = [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); };
    if (std::search(ns.begin(), ns.end(), mod_.begin(), mod_.end(), same) == ns.end()) return;
    if (game_frame_ != g_frame_id) {
        game_frame_ = g_frame_id;
        game_by_va_.clear();
        last_section_ = nullptr;
    }
    if (section != last_section_) {
        last_section_ = section;
        ++sections_;
        last_positions_ = TakePositions(cl, dev);
    }
    const MigotoPort::PipeState& st = MigotoPort::State();
    const UINT slots[2] = { kCb4, kCb3 };
    for (int i = 0; i < 2; ++i) {
        ID3D11Buffer* const b = st.cb[0][slots[i]];
        MigotoPort::WrapResource* const w = b ? MigotoPort::AsWrapResource(b) : nullptr;
        if (!w || w->foreign) continue;
        d.root_va[i] = t_root[i];
        if (const auto it = by_va_.find(t_root[i]); it != by_va_.end()) d.skeleton[i] = it->second;
    }
    for (int i = 0; i < 5; ++i) {
        ID3D11Buffer* const b = st.vb[i];
        MigotoPort::WrapResource* const w = b ? MigotoPort::AsWrapResource(b) : nullptr;
        if (w && w->dx12) d.vb_va[i] = w->gpu_va ? w->gpu_va : w->dx12->GetGPUVirtualAddress();
    }
    d.frame = g_frame_id;
    d.section = sections_;
    d.list = (uint64_t)(uintptr_t)cl;
    d.game[0] = TakeGame(cb4);
    d.game[1] = TakeGame(cb3);
    d.positions = last_positions_;
    draws_.push_back(d);
}

void SkelCapture::Clear()
{
    until_.store(0, std::memory_order_release);
    std::vector<Page>().swap(pages_);
    std::vector<uint8_t>().swap(cpu_);
    std::vector<Blob>().swap(blobs_);
    std::vector<SkelCaptureDraw>().swap(draws_);
    by_va_.clear();
    game_by_va_.clear();
    last_section_ = nullptr;
    sections_ = 0;
    last_positions_ = -1;
    stamp_ = 0;
}

std::string SkelCapture::Save()
{
    const std::wstring dir = MigotoPort::DumpDir() + L"\\pipe";
    CreateDirectoryW(MigotoPort::DumpDir().c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    wchar_t path[MAX_PATH];
    swprintf_s(path, L"%s\\skelcap_f%u.bin", dir.c_str(), from_);
    FILE* f = nullptr;
    _wfopen_s(&f, path, L"wb");
    if (!f) return "ERR cannot write " + Utf8(path);
    const char magic[8] = { 'S', 'K', 'C', 'A', 'P', '1', 0, 0 };
    const uint32_t head[4] = { (uint32_t)sizeof(SkelCaptureDraw), (uint32_t)draws_.size(), (uint32_t)blobs_.size(), 0 };
    size_t ok = std::fwrite(magic, sizeof magic, 1, f);
    ok += std::fwrite(head, sizeof head, 1, f);
    ok += std::fwrite(draws_.data(), sizeof(SkelCaptureDraw), draws_.size(), f);
    for (const Blob& b : blobs_) {
        ok += std::fwrite(&b.bytes, sizeof b.bytes, 1, f);
        ok += std::fwrite(b.page < 0 ? cpu_.data() + b.at : pages_[b.page].cpu + b.at, b.bytes, 1, f);
    }
    const bool whole = std::fclose(f) == 0 && ok == 2 + draws_.size() + 2 * blobs_.size();
    return (whole ? "" : "ERR written in part: ") + Utf8(path) + " (" + std::to_string(draws_.size()) + " draws, " +
        std::to_string(blobs_.size()) + " blobs)";
}

std::string SkelCapture::Command(const std::vector<std::string>& args)
{
    std::lock_guard l(mutex_);
    const uint32_t until = until_.load(std::memory_order_acquire);
    if (args.size() == 1 && args[0] == "off") {
        if (until && (g_frame_id < until || !GpuPassed(stamp_))) return "ERR still recording";
        Clear();
        return "skelcap off";
    }
    if (args.size() == 2) {
        char* end = nullptr;
        const unsigned long frames = std::strtoul(args[0].c_str(), &end, 10);
        if (!end || *end || !frames) return "ERR not a frame count: " + args[0];
        if (until) return "ERR a recording is there: skelcap saves it, skelcap off drops it";
        Clear();
        mod_ = Wide(args[1]);
        from_ = g_frame_id + 2;
        until_.store(from_ + (uint32_t)frames, std::memory_order_release);
        return "recording f=" + std::to_string(from_) + ".." + std::to_string(from_ + frames);
    }
    if (!args.empty()) return "ERR skelcap <frames> <mod> | skelcap | skelcap off";
    if (!until) return "no recording";
    if (g_frame_id < until + 4 || !GpuPassed(stamp_))
        return "recording until f=" + std::to_string(until) + ", now f=" + std::to_string(g_frame_id) + ", " +
            std::to_string(draws_.size()) + " draws so far";
    const std::string said = Save();
    if (said.compare(0, 3, "ERR")) Clear();
    return said;
}
#endif

// draw_dump_publish.cpp -- what a frame-analysis capture is told about a draw: the game's bound targets,
// textures, geometry and VS constant buffers, published into their engine's PipeState. See draw_dump_publish.h.
#include "../addon_common.h"
#include "../hooks/resource_tracker.h"
#include "../hooks/cmd_bind_hooks.h"
#include "../mods/layout_registry.h"
#include "../hooks/pipeline_registry.h" // PipelineRegistry::SrvRegs -- what the bound shaders read (PSV0)
#include "../rabbitfx/rabbitfx_bind.h" // RfxBinder::BindsForDump
#include "draw_dump_publish.h"
#include "diag_arms.h"
#include "../mods/buffer_relocation.h"
#include "../rabbitfx/rfx_patch.h" // kRfxParamsReg
#include "../textures/tex_toggles.h"
#include "../textures/tex_rules.h"
#include "../textures/tex_identity.h"
#include "../textures/tex_select.h"
#include "../textures/mod_texture_store.h"
#include "../migoto/dx12_input_layout.h"
#include "../migoto/dx12_pipeline.h" // kMaxCB, kMaxUAV: the D3D11 register files the dump fills
#include "../migoto/frame_analysis_driver.h"
#include "../migoto/port_api.h"
#include "../hooks/command_list_registry.h"
#include "../mods/character_recognition.h" // InSkinBand, IsCharMeshVb0 -- a dispatch on character data
#include "DrawCallInfo.h"
#include <algorithm>
#include <bitset>
#include <iterator>
#include <type_traits>
#include <vector>

void PublishGameBoundStateForDump(command_list* cmd_list)
{
    // DEPTH: the DSV this command list has bound, resolved to its resource.
    uint64_t dsv_handle = 0;
    CmdRT snap = g_command_lists.Rt(cmd_list);
    if (snap.has_dsv) dsv_handle = snap.dsv;
    if (dsv_handle) {
        if (device* dev = cmd_list->get_device()) {
            resource r = dev->get_resource_from_view(resource_view{ dsv_handle });
            PortApi::PushGameDepthTarget(r.handle ? reinterpret_cast<ID3D12Resource*>(r.handle) : nullptr);
        }
    } else {
        PortApi::PushGameDepthTarget(nullptr);
    }

    if (device* dev = cmd_list->get_device()) {
        for (uint32_t i = 0; i < 8; ++i) {
            ID3D12Resource* rt = nullptr;
            if (i < snap.rtv_count && snap.rtv[i]) {
                resource r = dev->get_resource_from_view(resource_view{ snap.rtv[i] });
                rt = r.handle ? reinterpret_cast<ID3D12Resource*>(r.handle) : nullptr;
            }
            PortApi::PushGameRenderTarget(i, rt);
        }
    }
}

namespace {

constexpr unsigned kVbs = (unsigned)std::extent_v<decltype(CmdState::vb)>; // every slot the bind hooks track

struct DumpSlots {
    char stage = 0;
    std::bitset<128> tex;
    std::bitset<128> buf;
    std::bitset<16> cb;
    std::bitset<16> uav;
};
thread_local DumpSlots t_dump_slots[3]; // vs, ps, cs: what this dump published, cleared by its End

// The buffers this call's dump publishes, each once: a buffer bound at several registers (a 32 MB pool at eleven) is
// copied back once, the other registers are named in the log.
struct CallBuffer {
    ID3D12Resource* res;
    char stage;
    char cls;
    unsigned reg;
};
thread_local std::vector<CallBuffer> t_call_buffers;

const CallBuffer* PublishedBefore(ID3D12Resource* res)
{
    for (const CallBuffer& c : t_call_buffers)
        if (c.res == res) return &c;
    return nullptr;
}

DumpSlots& SlotsOf(char stage)
{
    DumpSlots& s = t_dump_slots[stage == 'v' ? 0 : stage == 'p' ? 1 : 2];
    s.stage = stage;
    return s;
}

void ClearDumpSlots(DumpSlots& s)
{
    for (unsigned r = 0; r < 128; ++r) {
        if (s.tex[r]) PortApi::UnpushGameTexture(s.stage, r);
        if (s.buf[r]) PortApi::PushGameBufferSrv(s.stage, r, nullptr, 0, 0);
    }
    for (unsigned r = 0; r < 16; ++r) {
        if (s.cb[r]) PortApi::PushGameConstantBufferRecord(s.stage, r, nullptr, 0, 0);
        if (s.uav[r]) PortApi::PushGameComputeUav(r, nullptr, 0, 0);
    }
    s.tex.reset();
    s.buf.reset();
    s.cb.reset();
    s.uav.reset();
}

// One register of a root signature map, as the frame dump needs it: the resource, the address the view starts at
// (a table entry's view offset is not recorded: its buffer's start) and the bytes from there.
struct MappedBind {
    ID3D12Resource* res = nullptr;
    uint64_t va = 0;
    uint32_t size = 0;
    bool texture = false;
    bool root = false;
};

bool ResolveMapped(command_list* cmd_list, const RegBind& b, TargetClass kind, bool compute, MappedBind& out)
{
    out = MappedBind{};
    if (b.param == 0xFF || b.param >= 64) return false;
    device* dev = cmd_list->get_device();
    if (!dev) return false;
    const RootParam& rp = g_command_lists.Gfx(cmd_list).root[b.param];
    if (!b.is_table) {
        out.root = true;
        if (kind == TargetClass::ConstantBuffer) {
            const RootCbvBind& cb = g_command_lists.Cbv(cmd_list).binds[b.param];
            out.res = cb.res;
            out.va = cb.va;
            out.size = cb.size;
        } else {
            out.res = rp.res;
            out.va = rp.va;
        }
        uint64_t base = 0;
        if (!out.res || !g_resources.VaOf(reinterpret_cast<uint64_t>(out.res), &base)) return false;
        if (!out.va) out.va = base;
        if (out.va < base) return false;
        if (!out.size || out.size == 0xFFFFFFFFu) {
            const uint64_t width = out.res->GetDesc().Width;
            const uint64_t off = out.va - base;
            out.size = width > off ? (uint32_t)std::min<uint64_t>(width - off, 0xFFFFFFFEull) : 0u;
        }
        return out.size != 0;
    }
    const TableStart ts = TableStartOf(dev, compute ? rp.compute_table() : rp.table);
    if (!ts) return false;
    if (kind == TargetClass::ConstantBuffer) {
        HeapCbv hc;
        if (!g_descriptors.FindCbv({ ts.heap, ts.base + b.offset }, hc) || !hc.res) return false;
        uint64_t base = 0;
        if (!g_resources.VaOf(reinterpret_cast<uint64_t>(hc.res), &base)) return false;
        out.res = hc.res;
        out.va = hc.va ? hc.va : base;
        out.size = hc.size;
        return true;
    }
    ResInfo ri;
    if (!g_descriptors.Find({ ts.heap, ts.base + b.offset }, ri) || !ri.res) return false;
    uint64_t base = 0;
    if (!g_resources.VaOf(reinterpret_cast<uint64_t>(ri.res), &base)) return false;
    out.res = ri.res;
    out.va = base;
    out.size = ri.size;
    out.texture = !ri.is_buffer;
    return true;
}

unsigned CbBytes(uint32_t size)
{
    return (size && size <= 65536u) ? (size + 15u) & ~15u : 4096u;
}

} // namespace

void PublishGameTexturesForDump(command_list* cmd_list, bool game_draw)
{
    if (!g_diag_arms.dump_game_textures) return;
    device* dev = cmd_list->get_device();
    if (!dev) return;

    const uint64_t layh = g_command_lists.GfxLayout(cmd_list);
    static thread_local LayoutRegMap rm;
    if (!g_layouts.WithRegMap(layh, [&](const LayoutRegMap& m) { rm = m; })) {
        char line[160];
        snprintf(line, sizeof line, "%06u textures NOT PUBLISHED: no register map for layout %llx",
            MigotoPort::FrameAnalysisDrawIndex(), (unsigned long long)layh);
        MigotoPort::FrameAnalysisNote(line);
        return;
    }
    const auto& root = g_command_lists.Gfx(cmd_list).root;
    const unsigned di = MigotoPort::FrameAnalysisDrawIndex();
    const bool swap_live =
        g_tex_toggles.placement_swap && !g_tex_toggles.disable && g_tex_rules.Ready(); // TexPlacement::Swap's own gate
    const uint64_t pso = g_command_lists.Gfx(cmd_list).gfx_pso;
    const DxilSrvRegs ps_regs = g_pipelines.SrvRegs(pso, 'p');
    const DxilSrvRegs vs_regs = g_pipelines.SrvRegs(pso, 'v');
    auto publish_stage = [&](char stage, const RegBind* regs, const DxilSrvRegs& bound) {
        if (bound.parsed) {
            unsigned n = 0;
            for (unsigned r = 0; r < 128; ++r) n += bound.has(r) ? 1 : 0;
            char line[160];
            snprintf(line, sizeof line,
                "%06u %cs textures: the shader binds %u t register(s)%s (PSV0); the rest of the root signature's are not published",
                di, stage, n, bound.unbounded ? " plus an unbounded range" : "");
            MigotoPort::FrameAnalysisNote(line);
        }
        DumpSlots& pushed = SlotsOf(stage);
        for (uint32_t r = 0; r < 128; ++r) {
            const RegBind& b = regs[r];
            if (!bound.reads(r)) { // declared by the layout, never read by the shader
                if (game_draw) { // an earlier draw's game texture there would be dumped as this draw's
                    PortApi::UnpushGameTexture(stage, r);
                    PortApi::PushGameBufferSrv(stage, r, nullptr, 0, 0);
                }
                continue;
            }
            if (b.param == 0xFF || b.param >= 64) continue;
            MappedBind mb;
            if (ResolveMapped(cmd_list, b, TargetClass::ShaderResource, false, mb) && !mb.texture) {
                char line[240];
                if (const CallBuffer* first = PublishedBefore(mb.res)) {
                    snprintf(line, sizeof line,
                        "%06u %cs-t%u <- GAME buffer res=%p va=%llx bytes=%u: the same buffer as %cs-%c%u, dumped there",
                        di, stage, r, (void*)mb.res, (unsigned long long)mb.va, mb.size, first->stage, first->cls,
                        first->reg);
                    PortApi::PushGameBufferSrv(stage, r, nullptr, 0, 0);
                    MigotoPort::FrameAnalysisNote(line);
                    continue;
                }
                const int pushed_buf = PortApi::PushGameBufferSrv(stage, r, mb.res, mb.va, mb.size);
                pushed.buf[r] = true;
                t_call_buffers.push_back(CallBuffer{ mb.res, stage, 't', r });
                snprintf(line, sizeof line, "%06u %cs-t%u <- GAME buffer res=%p va=%llx bytes=%u (%s p%u+%u)%s", di,
                    stage, r, (void*)mb.res, (unsigned long long)mb.va, mb.size, mb.root ? "root SRV" : "table",
                    (unsigned)b.param, b.offset,
                    pushed_buf == PortApi::kPushTexOverMod ? " (over a PipeState mod bind the game PSO never reads)"
                                                           : "");
                MigotoPort::FrameAnalysisNote(line);
                continue;
            }
            if (!b.is_table) continue;
            const TableStart ts = TableStartOf(dev, root[b.param].table);
            if (!ts) continue;
            const uint32_t slot = ts.base + b.offset;
            ResInfo ri;
            if (!g_descriptors.Find({ ts.heap, slot }, ri) || !ri.res) continue;
            const uint64_t rk = reinterpret_cast<uint64_t>(ri.res);
            TexInfo d{};
            if (!g_tex_identity.DimsOf(rk, &d) || d.width == 0) continue; // a texture still alive, not a buffer view
            const uint32_t chash = g_tex_identity.HashOf(rk); // content hash == the ini's hash=
            ID3D12Resource* res = ri.res;
            uint32_t hash = chash;
            const char* src = "GAME";
            if (const uint32_t asset = g_tex_select.LodTargetOf(chash)) hash = asset;
            const uint32_t rule = swap_live && chash ? g_tex_select.RuleHashFor(chash) : 0;
            const bool rep_now = rule && g_tex_select.Replacement(rule).ptr != 0;
            if (ri.swapped) {
                if (g_mod_textures.IndexOf(ri.swapped) >= 0) {
                    res = ri.swapped;
                    hash = 0;
                    src = "MOD (stamped)";
                } else
                    src = "GAME (stamp record is not a live mod texture -- ignored)";
            } else if (rep_now)
                src = ri.miss_frame
                    ? "GAME -- NOT STAMPED: the placement's selection was EMPTY (see miss_f), the rule selects a replacement now"
                    : "GAME -- NOT STAMPED though the rule selects a replacement now (no placement miss recorded)";
            const int pushed_tex = PortApi::PushGameTexture(stage, r, res, hash);
            if (game_draw) pushed.tex[r] = true;
            char line[320];
            snprintf(line, sizeof line,
                "%06u %cs-t%u <- %s res=%p stamped=%p miss_f=%u placed_f=%u now_f=%u gamehash=%08x rule=%08x rep_now=%d game=%ux%u fmt=%u p%u+%u%s",
                di, stage, r, src, (void*)res, (void*)ri.swapped, ri.miss_frame, ri.wrote_frame, g_frame_id, chash,
                rule, rep_now ? 1 : 0, d.width, d.height, d.format, (unsigned)b.param, b.offset,
                pushed_tex == PortApi::kPushTexOverMod ? " (over a PipeState mod bind the game PSO never reads)" : "");
            MigotoPort::FrameAnalysisNote(line);
        }
    };
    publish_stage('p', rm.t_ps, ps_regs);
    publish_stage('v', rm.t_vs, vs_regs);
    if (const auto* rb = g_rfx_bind.BindsForDump(di)) {
        for (const RfxDumpBind& b : *rb) {
            char line[240];
            if (b.res) {
                const int pushed = PortApi::PushGameTexture('p', (unsigned)b.reg, b.res, 0);
                snprintf(line, sizeof line,
                    "%06u ps-t%d <- RFX shadow bind: MOD res=%p (over the game's register above)%s", di, b.reg,
                    (void*)b.res, pushed == PortApi::kPushTexOverMod ? " (over a PipeState mod bind)" : "");
            } else {
                snprintf(line, sizeof line, "%06u ps-t%d <- RFX shadow bind: %s (not published)", di, b.reg,
                    b.srv.ptr
                        ? (b.reg == (int)kRfxParamsReg ? "the glow params buffer"
                                                       : "a descriptor that is not a mod texture (null, or the game's)")
                        : "no descriptor");
            }
            MigotoPort::FrameAnalysisNote(line);
        }
    }
}

thread_local unsigned t_x24_vb_mask = 0;
thread_local bool t_x24_ib = false;

uint64_t X27ResolveVsCbs(command_list* cmd_list, X27Cb out[8])
{
    for (int r = 0; r < 8; ++r) out[r] = X27Cb{};
    uint64_t layh = 0;
    layh = g_command_lists.GfxLayout(cmd_list);
    const auto& root = g_command_lists.Gfx(cmd_list).root;
    if (!layh) return 0;
    RegBind rb[8];
    if (!g_layouts.WithRegMap(layh, [&](const LayoutRegMap& m) {
            for (int r = 0; r < 8; ++r) rb[r] = m.b_vs[r];
        }))
        return layh;
    const CmdCbvBinds& cb = g_command_lists.Cbv(cmd_list);
    device* dev = cmd_list->get_device();
    for (int r = 0; r < 8; ++r) {
        if (rb[r].param == 0xFF || rb[r].param >= 64) continue;
        X27Cb& o = out[r];
        o.param = rb[r].param;
        o.off = rb[r].offset;
        if (!rb[r].is_table) {
            o.kind = 1;
            o.res = cb.binds[o.param].res;
            o.va = cb.binds[o.param].va;
            o.size = cb.binds[o.param].size;
            continue;
        }
        o.kind = 3;
        if (!dev) continue;
        const TableStart ts = TableStartOf(dev, root[o.param].table);
        HeapCbv hc;
        if (ts && g_descriptors.FindCbv({ ts.heap, ts.base + o.off }, hc)) {
            o.kind = 2;
            o.res = hc.res;
            o.va = hc.va;
            o.size = hc.size;
        }
    }
    return layh;
}
void X27Format(char* buf, size_t cap, const X27Cb cbs[8])
{
    size_t n = 0;
    buf[0] = 0;
    for (int r = 0; r < 8 && n + 72 < cap; ++r) {
        const X27Cb& o = cbs[r];
        if (o.kind == 0) continue;
        const int k = _snprintf_s(buf + n, cap - n, _TRUNCATE, " b%d=%s p%u+%u va=%llx sz=%u", r,
            o.kind == 1       ? "root"
                : o.kind == 2 ? "table"
                              : "table-unrecorded",
            (unsigned)o.param, o.off, (unsigned long long)o.va, o.size);
        if (k < 0) break;
        n += (size_t)k;
    }
}

void PublishGameDrawForDump(command_list* cmd_list, bool injected, ID3D12Resource* sub6_res, uint64_t sub6_va,
    uint32_t sub6_bytes, uint8_t sub6_verdict)
{
    if (!MigotoPort::FrameAnalysisArmed()) return;
    t_x24_vb_mask = 0;
    t_x24_ib = false;
    uint64_t gva[kVbs] = {};
    uint32_t gsz[kVbs] = {};
    uint32_t gstr[kVbs] = {};
    ID3D12Resource* gres[kVbs] = {};
    uint64_t ib_va = 0;
    uint32_t ib_size = 0;
    uint32_t ib_bytes = 0;
    ID3D12Resource* ib_res = nullptr;
    uint64_t pso = 0;
    {
        auto const& gs = g_command_lists.Gfx(cmd_list);
        for (unsigned s = 0; s < kVbs; ++s) {
            gva[s] = gs.vb[s].va;
            gsz[s] = gs.vb[s].size;
            gstr[s] = gs.vb[s].stride;
            gres[s] = gs.vb[s].res;
        }
        ib_va = gs.ib.va;
        ib_size = gs.ib.size;
        ib_bytes = gs.ib.index_bytes;
        ib_res = gs.ib.res;
        pso = gs.gfx_pso;
    }
    // A CommandListRegistry::Gfx pointer is a bind-time record, not a reference: accept it only while the VA maps still know it.
    auto alive = [](ID3D12Resource* r, uint64_t* base) -> bool {
        if (!r) return false;
        uint64_t va = 0;
        if (!g_resources.VaOf(reinterpret_cast<uint64_t>(r), &va)) return false;
        if (base) *base = va;
        return true;
    };
    char line[360];
    const unsigned di = MigotoPort::FrameAnalysisDrawIndex();
    if (!injected) {
        MigotoPort::SetCurrentInputLayout(pso);
        PublishGameBoundStateForDump(cmd_list);
        PublishGameTexturesForDump(cmd_list, true);
        uint64_t base = 0;
        if (ib_va && ib_bytes && alive(ib_res, &base) && ib_va >= base) {
            const unsigned off = (unsigned)(ib_va - base);
            PortApi::PushGameIndexBuffer(ib_res, base, ib_size + off, ib_bytes, off);
            t_x24_ib = true;
            snprintf(line, sizeof line, "%06u ib <- GAME res=%p va=%llx bytes=%u index_bytes=%u", di, (void*)ib_res,
                (unsigned long long)ib_va, ib_size, ib_bytes);
            MigotoPort::FrameAnalysisNote(line);
        }
    }
    for (unsigned s = 0; s < kVbs; ++s) {
        if (s == 6 && injected && sub6_verdict) {
            // What RELOCBIND put on the native list for THIS draw. PipeState never saw it.
            if (sub6_res && sub6_va) {
                const uint64_t base = sub6_res->GetGPUVirtualAddress(); // ours (widened / frozen copy): alive
                const unsigned off = (sub6_va >= base) ? (unsigned)(sub6_va - base) : 0u;
                PortApi::PushGameVertexBuffer(6, sub6_res, base, sub6_bytes + off, gstr[6], off);
                t_x24_vb_mask |= 1u << 6;
            }
            snprintf(line, sizeof line,
                "%06u vb6 <- PORT %s res=%p va=%llx bytes=%u stride=%u (game had bound %p va=%llx)", di,
                sub6_verdict == 1       ? "SUBSTITUTE: this mod's WIDENED buffer (the chain's output)"
                    : sub6_verdict == 6 ? "FROZEN COPY of the widened buffer"
                                        : "NULL view (zeros)",
                (void*)sub6_res, (unsigned long long)sub6_va, sub6_bytes, gstr[6], (void*)gres[6],
                (unsigned long long)gva[6]);
            MigotoPort::FrameAnalysisNote(line);
            continue;
        }
        if (injected && PortApi::PipeStateVbBound(s)) continue; // the ini bound it: already in the dump as theirs
        if (!gva[s] || !gstr[s]) continue;
        uint64_t base = 0;
        if (!alive(gres[s], &base) || gva[s] < base) {
            snprintf(line, sizeof line,
                "%06u vb%u <- GAME va=%llx stride=%u NOT PUBLISHED: resource %p no longer tracked", di, s,
                (unsigned long long)gva[s], gstr[s], (void*)gres[s]);
            MigotoPort::FrameAnalysisNote(line);
            continue;
        }
        const unsigned off = (unsigned)(gva[s] - base);
        PortApi::PushGameVertexBuffer(s, gres[s], base, gsz[s] + off, gstr[s], off);
        t_x24_vb_mask |= 1u << s;
        RelocBuf rb{};
        if (g_buffer_reloc.Resolve(gres[s], &rb))
            snprintf(line, sizeof line,
                "%06u vb%u <- GAME res=%p va=%llx bytes=%u stride=%u -- the VANILLA buffer the port "
                "WIDENED (widened copy %p, %llu B); this draw reads the game's own contents, not the chain's",
                di, s, (void*)gres[s], (unsigned long long)gva[s], gsz[s], gstr[s], (void*)rb.res,
                (unsigned long long)rb.bytes);
        else
            snprintf(line, sizeof line, "%06u vb%u <- GAME res=%p va=%llx bytes=%u stride=%u", di, s, (void*)gres[s],
                (unsigned long long)gva[s], gsz[s], gstr[s]);
        MigotoPort::FrameAnalysisNote(line);
    }
    {
        const uint64_t layh = g_command_lists.GfxLayout(cmd_list);
        RegBind b_vs[16];
        RegBind b_ps[16];
        const bool mapped = layh && g_layouts.WithRegMap(layh, [&](const LayoutRegMap& m) {
            std::copy(std::begin(m.b_vs), std::end(m.b_vs), b_vs);
            std::copy(std::begin(m.b_ps), std::end(m.b_ps), b_ps);
        });
        char cbl[240];
        if (!mapped) {
            snprintf(cbl, sizeof cbl, "%06u cb <- %s layout=%llx not mapped: no constant buffer published", di,
                injected ? "INJECTED" : "GAME", (unsigned long long)layh);
            MigotoPort::FrameAnalysisNote(cbl);
        }
        for (const char stage : { 'v', 'p' }) {
            const RegBind* regs = stage == 'v' ? b_vs : b_ps;
            std::array<uint32_t, 16> declared{};
            g_pipelines.CbufferBytes(pso, stage, declared);
            for (unsigned r = 0; mapped && r < (unsigned)MigotoPort::kMaxCB; ++r) {
                MappedBind mb;
                if (!ResolveMapped(cmd_list, regs[r], TargetClass::ConstantBuffer, false, mb)) continue;
                if (PortApi::PipeStateCbBound(stage, r)) { // an ini bind or a mod's copy: already in the dump as theirs
                    snprintf(cbl, sizeof cbl, "%06u %cs-cb%u <- kept: PipeState holds a bind for it", di, stage, r);
                    MigotoPort::FrameAnalysisNote(cbl);
                    continue;
                }
                const bool by_shader = declared[r] != 0;
                unsigned bytes = by_shader ? (declared[r] + 15u) & ~15u : CbBytes(mb.size);
                if (by_shader && mb.size && mb.size < bytes) bytes = mb.size;
                PortApi::PushGameConstantBufferRecord(stage, r, mb.res, mb.va, bytes);
                SlotsOf(stage).cb[r] = true;
                snprintf(cbl, sizeof cbl, "%06u %cs-cb%u <- %s %s p%u+%u res=%p va=%llx bytes=%u (%s)", di, stage, r,
                    injected ? "INJECTED" : "GAME", mb.root ? "root" : "table", (unsigned)regs[r].param,
                    regs[r].offset, (void*)mb.res, (unsigned long long)mb.va, bytes,
                    by_shader ? "the size the shader declares" : "the shader's size unknown");
                MigotoPort::FrameAnalysisNote(cbl);
            }
        }
    }
}

void PublishGameDrawForDumpEnd()
{
    for (unsigned s = 0; s < kVbs; ++s)
        if (t_x24_vb_mask & (1u << s)) PortApi::PushGameVertexBuffer(s, nullptr, 0, 0, 0, 0);
    if (t_x24_ib) PortApi::PushGameIndexBuffer(nullptr, 0, 0, 0, 0);
    ClearDumpSlots(SlotsOf('v'));
    ClearDumpSlots(SlotsOf('p'));
    t_call_buffers.clear();
    t_x24_vb_mask = 0;
    t_x24_ib = false;
}

void DumpGameDispatch(command_list* cmd_list, bool shapekey, uint64_t cs_hash, uint32_t gx, uint32_t gy, uint32_t gz)
{
    if (!MigotoPort::FrameAnalysisArmed()) return;
    struct Found {
        TargetClass kind;
        unsigned reg;
        MappedBind mb;
    };
    static thread_local std::vector<Found> found;
    static thread_local LayoutRegMap rm;
    found.clear();
    const uint64_t layh = g_command_lists.CmpLayout(cmd_list);
    const bool mapped = layh && g_layouts.WithRegMap(layh, [&](const LayoutRegMap& m) { rm = m; });
    bool char_data = shapekey;
    auto scan = [&](const RegBind* regs, unsigned n, TargetClass kind) {
        for (unsigned r = 0; r < n; ++r) {
            MappedBind mb;
            if (!ResolveMapped(cmd_list, regs[r], kind, true, mb)) continue;
            found.push_back(Found{ kind, r, mb });
            if (!char_data) char_data = g_recognition.InSkinBand(mb.va) || g_recognition.IsCharMeshVb0(mb.va);
        }
    };
    if (mapped) {
        scan(rm.t_cs, (unsigned)std::size(rm.t_cs), TargetClass::ShaderResource);
        scan(rm.u_cs, (unsigned)std::size(rm.u_cs), TargetClass::UnorderedAccessView);
        scan(rm.b_cs, (unsigned)std::size(rm.b_cs), TargetClass::ConstantBuffer);
    }
    if (!MigotoPort::FrameAnalysisWantGameDispatch(char_data)) return;

    char line[300];
    snprintf(line, sizeof line,
        "CSSetShader(pComputeShader:0x%p, ppClassInstances:0x0000000000000000, NumClassInstances:0) hash=%016llx",
        reinterpret_cast<void*>(g_command_lists.Gfx(cmd_list).cmp_pso), (unsigned long long)cs_hash);
    MigotoPort::FrameAnalysisNote(line);
    if (!mapped) {
        snprintf(line, sizeof line, "cs <- GAME layout=%llx not mapped: no register published",
            (unsigned long long)layh);
        MigotoPort::FrameAnalysisNote(line);
    }
    DumpSlots& pushed = SlotsOf('c');
    for (const Found& f : found) {
        const MappedBind& mb = f.mb;
        const char* what = mb.texture ? "texture" : "buffer";
        const char* where = mb.root ? "root" : "table";
        const char cls = f.kind == TargetClass::ShaderResource ? 't'
            : f.kind == TargetClass::UnorderedAccessView      ? 'u'
                                                              : 'b';
        const char* verdict = "";
        char same[64] = {};
        const CallBuffer* first = mb.texture || f.kind == TargetClass::ConstantBuffer ? nullptr : PublishedBefore(mb.res);
        if (first)
            snprintf(same, sizeof same, " -- the same buffer as %cs-%c%u, dumped there", first->stage, first->cls,
                first->reg);
        if (f.kind == TargetClass::ShaderResource) {
            if (PortApi::PipeStateSrvHeld('c', f.reg))
                verdict = " -- kept: PipeState holds an ini bind there";
            else if (mb.texture) {
                PortApi::PushGameTexture('c', f.reg, mb.res, g_tex_identity.HashOf(reinterpret_cast<uint64_t>(mb.res)));
                pushed.tex[f.reg] = true;
            } else if (first) {
                verdict = same;
            } else {
                PortApi::PushGameBufferSrv('c', f.reg, mb.res, mb.va, mb.size);
                pushed.buf[f.reg] = true;
                t_call_buffers.push_back(CallBuffer{ mb.res, 'c', 't', f.reg });
            }
        } else if (f.kind == TargetClass::UnorderedAccessView) {
            if (f.reg >= (unsigned)MigotoPort::kMaxUAV)
                verdict = " -- not published: past the 8 UAV registers DX11 has";
            else if (mb.texture)
                verdict = " -- not published: a texture UAV";
            else if (PortApi::PipeStateComputeUavHeld(f.reg))
                verdict = " -- kept: PipeState holds an ini bind there";
            else if (first)
                verdict = same;
            else if (PortApi::PushGameComputeUav(f.reg, mb.res, mb.size, mb.va) == PortApi::kPushUavNotUavResource)
                verdict = " -- not published: the resource has no UAV flag, so our record of this descriptor names "
                          "another resource";
            else {
                pushed.uav[f.reg] = true;
                t_call_buffers.push_back(CallBuffer{ mb.res, 'c', 'u', f.reg });
            }
        } else {
            if (f.reg >= (unsigned)MigotoPort::kMaxCB)
                verdict = " -- not published: past the 14 constant buffers DX11 has";
            else if (PortApi::PipeStateCbBound('c', f.reg))
                verdict = " -- kept: PipeState holds a bind there";
            else {
                PortApi::PushGameConstantBufferRecord('c', f.reg, mb.res, mb.va, CbBytes(mb.size));
                pushed.cb[f.reg] = true;
            }
        }
        snprintf(line, sizeof line, "cs-%c%u <- GAME %s %s p%u res=%p va=%llx bytes=%u%s", cls, f.reg, what,
            where, (unsigned)(f.kind == TargetClass::ShaderResource ? rm.t_cs[f.reg].param
                    : f.kind == TargetClass::UnorderedAccessView     ? rm.u_cs[f.reg].param
                                                                     : rm.b_cs[f.reg].param),
            (void*)mb.res, (unsigned long long)mb.va, mb.size, verdict);
        MigotoPort::FrameAnalysisNote(line);
    }
    snprintf(line, sizeof line, "Dispatch(ThreadGroupCountX:%u, ThreadGroupCountY:%u, ThreadGroupCountZ:%u)", gx, gy,
        gz);
    MigotoPort::FrameAnalysisNote(line);
    DrawCallInfo dci{};
    dci.type = DrawCall::Dispatch;
    dci.ThreadGroupCountX = gx;
    dci.ThreadGroupCountY = gy;
    dci.ThreadGroupCountZ = gz;
    MigotoPort::FrameAnalysisAfterDraw(true, &dci, 0, 0, cs_hash);
    ClearDumpSlots(pushed);
    t_call_buffers.clear();
}

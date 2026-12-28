// game_vs_draw.cpp -- see game_vs_draw.h.
#include "game_vs_draw.h"
#include "../addon/addon.h"
#include "../core/fnv.h"
#include "../core/log.h"
#include "../hooks/dxil_psv.h"
#include "../hooks/pipeline_registry.h"
#include "../rabbitfx/mod_pso_worker.h"
#include "../rabbitfx/pso_clone.h"
#include "../rabbitfx/rfx_dxil.h"
#include <d3dcommon.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <utility>

GameVsDraws g_game_vs_draws;

namespace {

using MigotoPort::GameRegister;

bool SameName(const std::string& a, const std::string& b)
{
    return _stricmp(a.c_str(), b.c_str()) == 0;
}

bool Ident(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

// A semantic as HLSL spells it: the trailing digits are its index.
bool SplitSemantic(const std::string& s, std::string& name, uint32_t& index)
{
    size_t d = s.size();
    while (d > 0 && isdigit((unsigned char)s[d - 1])) --d;
    if (!d) return false;
    name = s.substr(0, d);
    index = d < s.size() ? (uint32_t)strtoul(s.c_str() + d, nullptr, 10) : 0;
    return true;
}

std::string Spelled(const std::string& name, uint32_t index)
{
    return index ? name + std::to_string(index) : name;
}

// A stretch of the source and what goes in its place.
struct Edit {
    size_t at = 0;
    size_t len = 0;
    std::string text;
};

// The parameter list of the entry `main`, as [open, close) offsets into `src`.
bool EntryParameters(const std::string& src, size_t& open, size_t& close)
{
    for (size_t at = src.find("main"); at != std::string::npos; at = src.find("main", at + 4)) {
        if (at > 0 && Ident(src[at - 1])) continue;
        size_t p = at + 4;
        while (p < src.size() && isspace((unsigned char)src[p])) ++p;
        if (p >= src.size() || src[p] != '(') continue;
        int depth = 0;
        for (size_t q = p; q < src.size(); ++q) {
            if (src[q] == '(') {
                ++depth;
            } else if (src[q] == ')' && --depth == 0) {
                open = p + 1;
                close = q;
                return true;
            }
        }
        return false;
    }
    return false;
}

// Every semantic written in [open, close) of `src`, comments skipped: where it is and how it is spelled.
std::vector<Edit> Semantics(const std::string& src, size_t open, size_t close)
{
    std::vector<Edit> out;
    for (size_t p = open; p < close; ++p) {
        if (src.compare(p, 2, "//") == 0) {
            p = src.find('\n', p);
            if (p == std::string::npos || p >= close) break;
            continue;
        }
        if (src.compare(p, 2, "/*") == 0) {
            p = src.find("*/", p + 2);
            if (p == std::string::npos || p >= close) break;
            ++p;
            continue;
        }
        if (src[p] != ':') continue;
        size_t s = p + 1;
        while (s < close && isspace((unsigned char)src[s])) ++s;
        size_t e = s;
        while (e < close && Ident(src[e])) ++e;
        if (e > s) out.push_back(Edit{ s, e - s, src.substr(s, e - s) });
        p = e > s ? e - 1 : p;
    }
    return out;
}

// SV_PrimitiveID, SV_IsFrontFace, SV_SampleIndex: the rasterizer's, not the vertex shader's, so no link to match.
bool FromRasterizer(const DxilElement& in)
{
    return in.system_value == 7 || in.system_value == 9 || in.system_value == 10;
}

bool Same(const DxilElement& a, const DxilElement& b)
{
    return SameName(a.name, b.name) && a.index == b.index;
}

// The vertex shader's output `in` reads: the same semantic, or the one a compiler wrote with a suffix after the index
// (UE writes TEXCOORD10 as "TEXCOORD10_centroid", index 0). Null when there is none, or more than one.
const DxilElement* Written(const std::vector<DxilElement>& vs, const DxilElement& in)
{
    for (const DxilElement& o : vs)
        if (Same(o, in)) return &o;
    const std::string stem = in.name + std::to_string(in.index) + "_";
    const DxilElement* hit = nullptr;
    for (const DxilElement& o : vs) {
        if (o.index || o.name.size() <= stem.size() || _strnicmp(o.name.c_str(), stem.c_str(), stem.size()) != 0)
            continue;
        if (hit) return nullptr;
        hit = &o;
    }
    return hit;
}

// The entry parameter whose semantic is `in`'s, among `written`.
std::vector<Edit>::const_iterator ParameterOf(const std::vector<Edit>& written, const DxilElement& in)
{
    return std::find_if(written.begin(), written.end(), [&](const Edit& e) {
        std::string name;
        uint32_t index = 0;
        return SplitSemantic(e.text, name, index) && SameName(name, in.name) && index == in.index;
    });
}

// The parameter of main [open, close) whose semantic is at `semantic`, cut from the list; `decl` is its "type name".
bool DropParameter(const std::string& src, size_t open, size_t close, size_t semantic, std::string& decl, Edit& cut)
{
    const size_t colon = src.rfind(':', semantic);
    size_t start = colon == std::string::npos || colon < open ? std::string::npos : src.find_last_of(",(", colon);
    if (start == std::string::npos || start + 1 < open) return false;
    ++start;
    cut = Edit{ start, (std::min)(src.find(',', semantic), close) - start, "" };
    std::istringstream words(src.substr(start, colon - start));
    std::string type;
    std::string name;
    std::string more;
    if (!(words >> type >> name) || (words >> more)) return false;
    if (!std::all_of(name.begin(), name.end(), Ident)) return false;
    decl = type + " " + name;
    return true;
}

// The commas of [open, close) that go with the parameters cut from it (`dropped`: where each began): one stays when
// the parameter after it does and any before it does.
void DropCommas(
    const std::string& src, size_t open, size_t close, const std::set<size_t>& dropped, std::vector<Edit>& edits)
{
    bool kept = !dropped.count(open);
    for (size_t comma = src.find(',', open); comma < close; comma = src.find(',', comma + 1)) {
        const bool next = !dropped.count(comma + 1);
        if (!next || !kept) edits.push_back(Edit{ comma, 1, "" });
        kept |= next;
    }
}

// The pixel shader of `path` compiled, its inputs named as the game's vertex shader names its outputs (`vs`). An input
// the vertex shader does not write becomes a zero global: DX11 leaves it undefined, D3D12 does not link it.
std::unique_ptr<std::vector<uint8_t>> Build(const wchar_t* path, const std::vector<DxilElement>& vs, std::string& note)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        note = "the file does not open";
        return nullptr;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    std::string src = ss.str();
    auto code = std::make_unique<std::vector<uint8_t>>();
    std::string why;
    if (!RfxDxilCompilePixel(src, path, *code, why)) {
        note = why;
        return nullptr;
    }
    std::vector<DxilElement> ours;
    if (!DxilShaderInputs(code->data(), code->size(), ours)) {
        note = "its compiled input signature does not parse";
        return nullptr;
    }
    size_t open = 0;
    size_t close = 0;
    const std::vector<Edit> written =
        EntryParameters(src, open, close) ? Semantics(src, open, close) : std::vector<Edit>{};
    std::vector<Edit> edits;
    std::set<size_t> dropped;
    std::string zeroed;
    for (const DxilElement& in : ours) {
        if (FromRasterizer(in)) continue;
        const DxilElement* g = Written(vs, in);
        if (g && Same(*g, in)) continue;
        const auto w = ParameterOf(written, in);
        if (w == written.end()) {
            note = "its input " + Spelled(in.name, in.index) + " is not written as a parameter of main";
            return nullptr;
        }
        if (!g) {
            std::string decl;
            Edit cut;
            if (!DropParameter(src, open, close, w->at, decl, cut)) {
                note = "the game's vertex shader writes no " + w->text + ", and its parameter could not be taken out";
                return nullptr;
            }
            edits.push_back(cut);
            dropped.insert(cut.at);
            zeroed += "static " + decl + " = 0;\n";
            note += (note.empty() ? "" : ", ") + w->text + " to a zero (the vertex shader writes none)";
            continue;
        }
        edits.push_back(Edit{ w->at, w->len, Spelled(g->name, g->index) });
        note += (note.empty() ? "" : ", ") + w->text + " to " + edits.back().text;
    }
    if (!zeroed.empty()) {
        DropCommas(src, open, close, dropped, edits);
        const size_t line = src.rfind('\n', open - 1);
        edits.push_back(Edit{ line == std::string::npos ? 0 : line + 1, 0, zeroed });
    }
    if (edits.empty()) {
        note = "its inputs are the game's already";
        return code;
    }
    std::sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) { return a.at > b.at; });
    for (const Edit& e : edits) src.replace(e.at, e.len, e.text);
    code->clear();
    if (!RfxDxilCompilePixel(src, path, *code, why)) {
        note = "renamed, it no longer compiles: " + why;
        return nullptr;
    }
    if (!DxilShaderInputs(code->data(), code->size(), ours)) {
        note = "its renamed input signature does not parse";
        return nullptr;
    }
    for (const DxilElement& in : ours) {
        if (FromRasterizer(in)) continue;
        const DxilElement* g = Written(vs, in);
        if (!g || !Same(*g, in)) {
            note = "renamed, its input " + Spelled(in.name, in.index) + " is still not one the vertex shader writes";
            return nullptr;
        }
    }
    return code;
}

unsigned char SrvDimension(uint32_t kind)
{
    switch (kind) {
    case 1: return D3D_SRV_DIMENSION_TEXTURE1D;
    case 2: return D3D_SRV_DIMENSION_TEXTURE2D;
    case 3: return D3D_SRV_DIMENSION_TEXTURE2DMS;
    case 4: return D3D_SRV_DIMENSION_TEXTURE3D;
    case 5: return D3D_SRV_DIMENSION_TEXTURECUBE;
    case 6: return D3D_SRV_DIMENSION_TEXTURE1DARRAY;
    case 7: return D3D_SRV_DIMENSION_TEXTURE2DARRAY;
    case 8: return D3D_SRV_DIMENSION_TEXTURE2DMSARRAY;
    case 9: return D3D_SRV_DIMENSION_TEXTURECUBEARRAY;
    default: return D3D_SRV_DIMENSION_BUFFER;
    }
}

// The registers of a vertex shader's container; `why` names the first one a list's root signature cannot take.
bool ReadRegisters(const void* code, size_t size, std::vector<GameRegister>& out, std::string& why)
{
    std::vector<DxilBinding> binds;
    if (!DxilShaderBindings(code, size, binds)) {
        why = "its PSV0 resource records do not parse";
        return false;
    }
    for (const DxilBinding& b : binds) {
        if (b.space || b.upper == 0xFFFFFFFFu || b.upper < b.lower || b.upper - b.lower >= D3D12_MAX_ROOT_COST ||
            b.type < 1 || b.type > 5) {
            why = "it reads a resource of type " + std::to_string(b.type) + " in space " + std::to_string(b.space) +
                " at " + std::to_string(b.lower) + ".." + std::to_string(b.upper);
            return false;
        }
        for (uint32_t r = b.lower; r <= b.upper; ++r) {
            GameRegister g;
            g.reg = r;
            if (b.type == 1) {
                g.kind = 's';
                g.sit = D3D_SIT_SAMPLER;
            } else if (b.type == 2) {
                g.kind = 'b';
                g.sit = D3D_SIT_CBUFFER;
            } else {
                g.kind = 't';
                g.sit = (unsigned char)(b.type == 4 ? D3D_SIT_BYTEADDRESS
                        : b.type == 5               ? D3D_SIT_STRUCTURED
                                                    : D3D_SIT_TEXTURE);
                g.dim = b.type == 3 ? SrvDimension(b.kind) : (unsigned char)D3D_SRV_DIMENSION_BUFFER;
            }
            out.push_back(g);
        }
    }
    return true;
}

// A pixel shader reading every output of the vertex shader `vs` and drawing magenta, or the COLOR output when
// `vertex_color` (magenta without one).
std::unique_ptr<std::vector<uint8_t>> ProbePixel(
    const wchar_t* path, const std::vector<DxilElement>& vs, bool vertex_color, std::string& note)
{
    std::string params;
    std::string color;
    for (size_t i = 0; i < vs.size(); ++i) {
        const DxilElement& o = vs[i];
        unsigned n = 0;
        for (unsigned c = 0; c < 4; ++c)
            if ((o.mask >> c) & 1u) n = c + 1;
        const char* type = o.component_type == 1 ? "uint" : o.component_type == 2 ? "int" : "float";
        const std::string name = "i" + std::to_string(i);
        params += std::string(params.empty() ? "" : ", ") + (o.component_type == 3 ? "" : "nointerpolation ") + type +
            (n > 1 ? std::to_string(n) : "") + " " + name + " : " + Spelled(o.name, o.index);
        if (vertex_color && color.empty() && SameName(o.name, "COLOR") && o.index == 0 && n >= 3 &&
            o.component_type == 3)
            color = name;
    }
    const std::string src = "float4 main(" + params + ") : SV_Target\n{\n    return " +
        (color.empty() ? std::string("float4(1, 0, 1, 1)") : "float4(" + color + ".xyz, 1)") + ";\n}\n";
    auto code = std::make_unique<std::vector<uint8_t>>();
    if (!RfxDxilCompilePixel(src, path, *code, note)) return nullptr;
    note = color.empty() ? "probe: magenta" : "probe: the vertex colour";
    return code;
}

} // namespace

std::shared_ptr<const std::vector<uint8_t>> GameVsDraws::Pixel(const wchar_t* path, uint64_t content,
    const void* game_vs, size_t game_vs_size, const void* game_ps, size_t game_ps_size)
{
    if (!path) return nullptr;
    const Probe probe = GetProbe();
    std::vector<DxilElement> game;
    const bool game_ok = DxilShaderOutputs(game_vs, game_vs_size, game);
    uint64_t key = Fnv1a64(path, wcslen(path) * sizeof(wchar_t), 0xA2C2B0A1E80795A8ull);
    key = Fnv1a64(&content, sizeof content, key);
    key = Fnv1a64(&game_ok, sizeof game_ok, key);
    key = Fnv1a64(&probe, sizeof probe, key);
    if (probe == Probe::GamePixel) key = Fnv1a64(game_ps, game_ps_size, key);
    for (const DxilElement& g : game) {
        key = Fnv1a64(g.name.data(), g.name.size(), key);
        const uint32_t at[3] = { g.index, g.reg, g.first };
        key = Fnv1a64(at, sizeof at, key);
    }
    std::lock_guard<std::mutex> l(pixels_mutex_);
    if (const auto have = pixels_.find(key); have != pixels_.end()) return have->second.code;
    std::erase_if(pixels_, [&](const auto& p) { return p.second.path == path && p.second.content != content; });
    PixelBuild& made = pixels_[key];
    made.path = path;
    made.content = content;
    {
        const auto t0 = std::chrono::steady_clock::now();
        std::string note = "the game's vertex shader has no output signature";
        if (probe == Probe::GamePixel && game_ps && game_ps_size) {
            made.code = std::make_shared<const std::vector<uint8_t>>(
                static_cast<const uint8_t*>(game_ps), static_cast<const uint8_t*>(game_ps) + game_ps_size);
            note = "probe: the game's own pixel shader";
        } else if (game_ok) {
            note.clear();
            if (RfxDxilInit((g_addon.cso_dir + L"\\dxc").c_str(), note))
                made.code = probe == Probe::Real ? Build(path, game, note)
                                                 : ProbePixel(path, game, probe == Probe::VertexColor, note);
        }
        logger::write("GAMEVS-PS %ls: %s for the game's vertex shader in %.1f ms (%s)", path,
            made.code ? "built" : "NOT built -- the game's own draw stays,", logger::ms_since(t0), note.c_str());
    }
    return made.code;
}

bool GameVsDraws::VertexRegisters(uint64_t pso, std::vector<GameRegister>& out)
{
    uint64_t vs = 0;
    uint64_t ps = 0;
    uint64_t gs = 0;
    g_pipelines.BoundHashes(pso, &vs, &ps, &gs);
    if (!vs) return false;
    auto known = [&](bool& asked) {
        std::lock_guard<std::mutex> l(vertex_mutex_);
        const auto it = vertex_.find(vs);
        asked = it != vertex_.end();
        if (!asked || !it->second.ok) return false;
        out = it->second.regs;
        return true;
    };
    bool asked = false;
    if (known(asked)) return true;
    if (asked) return false;
    auto clone = std::make_shared<PsoClone>();
    if (!g_pso_clones.DeepCopy(pso, *clone)) return false;
    {
        std::lock_guard<std::mutex> l(vertex_mutex_);
        if (!vertex_.try_emplace(vs).second) return false;
    }
    g_mod_pso_worker.Do([this, vs, clone] { ReadVertex(vs, *clone); });
    return known(asked);
}

void GameVsDraws::ReadVertex(uint64_t vs, const PsoClone& clone)
{
    const reshade::api::shader_desc* code = nullptr;
    for (const reshade::api::pipeline_subobject& so : clone.subs)
        if (so.type == reshade::api::pipeline_subobject_type::vertex_shader && so.count == 1 && so.data)
            code = static_cast<const reshade::api::shader_desc*>(so.data);
    VertexRegs v;
    std::string why = "the game's pipeline has no vertex shader";
    v.ok = code && code->code_size && ReadRegisters(code->code, code->code_size, v.regs, why);
    logger::write("GAMEVS-VS %016llx: %s", (unsigned long long)vs,
        v.ok ? ("its " + std::to_string(v.regs.size()) + " register(s) go into the section's root signature").c_str()
             : (why + " -- a section's pixel shader is not drawn on it").c_str());
    std::lock_guard<std::mutex> l(vertex_mutex_);
    vertex_[vs] = std::move(v);
}

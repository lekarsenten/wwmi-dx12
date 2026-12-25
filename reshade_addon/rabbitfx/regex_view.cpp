// regex_view.cpp -- see regex_view.h.
#include "regex_view.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>

namespace {

// The View uniform buffer is one row longer on DX12 past row 276: fxc's CB0[286] is dxc's row 286 read. A
// buffer of its size in cb0 gets its count back to DX11's when the last row read is past that point.
constexpr unsigned kViewShiftAfterRow = 276;
constexpr unsigned kViewBytes = 6016;

std::vector<std::string> Tokens(const std::string& s)
{
    std::vector<std::string> t;
    std::istringstream is(s);
    std::string w;
    while (is >> w) t.push_back(w);
    return t;
}

bool IsUInt(const std::string& s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit((unsigned char)c) != 0; });
}

std::vector<std::string> Lines(const std::string& text)
{
    std::vector<std::string> out;
    size_t at = 0;
    while (at <= text.size()) {
        size_t nl = text.find('\n', at);
        if (nl == std::string::npos) nl = text.size();
        std::string ln = text.substr(at, nl - at);
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        out.push_back(std::move(ln));
        at = nl + 1;
    }
    return out;
}

// "TEXCOORD10_centroid" index 0 -> "TEXCOORD" 10, as fxc names it; true when the name asked for centroid.
bool SplitSemantic(std::string& name, unsigned& index)
{
    static const char* kSuffix[] = { "_centroid", "_sample", "_noperspective", "_nointerpolation" };
    bool centroid = false;
    for (const char* sfx : kSuffix) {
        const size_t n = std::char_traits<char>::length(sfx);
        if (name.size() > n && name.compare(name.size() - n, n, sfx) == 0) {
            centroid |= sfx == kSuffix[0];
            name.erase(name.size() - n);
        }
    }
    if (index != 0) return centroid;
    size_t d = name.size();
    while (d > 0 && std::isdigit((unsigned char)name[d - 1])) --d;
    if (d == name.size() || d == 0) return centroid;
    index = (unsigned)std::strtoul(name.c_str() + d, nullptr, 10);
    name.erase(d);
    return centroid;
}

// One row of a signature table: Name Index Mask Register SysValue Format Used. Mask and Used may be blank or split.
bool SigRow(const std::string& ln, RegexViewSig& s)
{
    if (ln.size() < 3 || ln[0] != ';') return false;
    const std::vector<std::string> t = Tokens(ln.substr(1));
    if (t.size() < 5 || t[0] == "Name" || t[0][0] == '-' || !IsUInt(t[1])) return false;
    size_t i = 2;
    std::string mask;
    while (i < t.size() && !IsUInt(t[i])) mask += t[i++];
    if (i + 2 >= t.size()) return false;
    s.name = t[0];
    s.index = (unsigned)std::strtoul(t[1].c_str(), nullptr, 10);
    s.mask = mask;
    s.reg = (unsigned)std::strtoul(t[i].c_str(), nullptr, 10);
    s.sv = t[i + 1];
    s.centroid = SplitSemantic(s.name, s.index);
    return true;
}

std::string Interp(const std::string& mode)
{
    static const std::map<std::string, std::string> kMap = {
        { "linear", "linear" },
        { "linearCentroid", "linear centroid" },
        { "linearSample", "linear sample" },
        { "noperspective", "linear noperspective" },
        { "linearNoperspective", "linear noperspective" },
        { "noperspectiveCentroid", "linear noperspective centroid" },
        { "linearNoperspectiveCentroid", "linear noperspective centroid" },
        { "noperspectiveSample", "linear noperspective sample" },
        { "linearNoperspectiveSample", "linear noperspective sample" },
        { "nointerpolation", "constant" },
        { "constant", "constant" },
    };
    const auto it = kMap.find(mode);
    return it == kMap.end() ? "linear" : it->second;
}

std::string SvName(const std::string& sv)
{
    static const std::map<std::string, std::string> kMap = {
        { "POS", "position" },
        { "FFACE", "is_front_face" },
        { "PRIMID", "primitive_id" },
        { "SAMPLE", "sampleIndex" },
        { "RTINDEX", "rendertarget_array_index" },
        { "VPINDEX", "viewport_array_index" },
        { "VERTID", "vertex_id" },
        { "INSTID", "instance_id" },
        { "CLIPDST", "clip_distance" },
        { "CULLDST", "cull_distance" },
    };
    const auto it = kMap.find(sv);
    return it == kMap.end() ? "" : it->second;
}

std::string Dim11(const std::string& dim)
{
    static const std::map<std::string, std::string> kMap = {
        { "1d", "texture1d" },
        { "2d", "texture2d" },
        { "2dMS", "texture2dms" },
        { "3d", "texture3d" },
        { "cube", "texturecube" },
        { "1darray", "texture1darray" },
        { "2darray", "texture2darray" },
        { "2darrayMS", "texture2dmsarray" },
        { "cubearray", "texturecubearray" },
        { "buf", "buffer" },
    };
    const auto it = kMap.find(dim);
    return it == kMap.end() ? "" : it->second;
}

std::string RetType(const std::string& fmt)
{
    if (fmt == "u32") return "(uint,uint,uint,uint)";
    if (fmt == "i32") return "(sint,sint,sint,sint)";
    return "(float,float,float,float)";
}

struct PsvElement {
    std::string name;
    unsigned index = 0;
    std::string interp;
};

// "; TEXCOORD   0   linear" in a PSV table; the mode is blank for outputs.
bool PsvRow(const std::string& ln, PsvElement& e)
{
    if (ln.size() < 3 || ln[0] != ';') return false;
    const std::vector<std::string> t = Tokens(ln.substr(1));
    if (t.size() < 2 || t[0] == "Name" || t[0][0] == '-' || !IsUInt(t[1])) return false;
    e.name = t[0];
    e.index = (unsigned)std::strtoul(t[1].c_str(), nullptr, 10);
    e.interp = t.size() > 2 ? t[2] : "";
    SplitSemantic(e.name, e.index);
    return true;
}

// "@dx.op.loadInput.f32(i32 4, i32 <element>, i32 <row>, i8 <col>, ..." -> its operands; -1 for a computed one.
bool LoadInput(const std::string& ln, int& element, int& row, int& col)
{
    const size_t at = ln.find("@dx.op.loadInput.");
    if (at == std::string::npos) return false;
    const size_t p = ln.find("(i32 4, i32 ", at);
    if (p == std::string::npos) return false;
    const char* s = ln.c_str() + p + std::char_traits<char>::length("(i32 4, i32 ");
    char* e = nullptr;
    element = (int)std::strtol(s, &e, 10);
    if (std::strncmp(e, ", i32 ", 6) != 0) return false;
    s = e + 6;
    row = *s == '%' ? -1 : (int)std::strtol(s, &e, 10);
    if (*s == '%') e = (char*)std::strchr(s, ',');
    if (!e || std::strncmp(e, ", i8 ", 5) != 0) return false;
    s = e + 5;
    col = *s == '%' ? -1 : (int)std::strtol(s, nullptr, 10);
    return true;
}

struct Binding {
    std::string type; // cbuffer, texture, sampler, UAV
    std::string format;
    std::string dim;
    unsigned reg = 0;
};

struct CbUse {
    int max_row = -1;
    bool dynamic = false;
};

struct Handle {
    int cls = 0; // DXIL resource class: 0 SRV, 1 UAV, 2 CBV, 3 sampler
    unsigned reg = 0;
};

// "  %16 = call ..." -> "%16"; empty for an instruction that defines nothing.
std::string Defined(const std::string& ln)
{
    const size_t p = ln.find_first_not_of(' ');
    const size_t eq = ln.find(" = ");
    if (p == std::string::npos || ln[p] != '%' || eq == std::string::npos) return {};
    return ln.substr(p, eq - p);
}

// The float literals of an instruction: LLVM writes them as 5.000000e-01, or as a double's bits, 0x3FDAAAAAA0000000.
void Floats(const std::string& ln, std::vector<uint32_t>& out)
{
    const size_t stop = (std::min)(ln.find(';'), ln.size());
    for (size_t i = 1; i < stop; ++i) {
        const bool starts = ln[i - 1] == ' ' || (ln[i - 1] == '-' && i >= 2 && ln[i - 2] == ' ');
        if (!starts || !std::isdigit((unsigned char)ln[i])) continue;
        if (ln.compare(i, 2, "0x") == 0) {
            size_t n = 0;
            while (i + 2 + n < stop && std::isxdigit((unsigned char)ln[i + 2 + n])) ++n;
            if (n == 16) {
                const uint64_t bits = std::strtoull(ln.substr(i + 2, 16).c_str(), nullptr, 16);
                double d = 0;
                std::memcpy(&d, &bits, sizeof d);
                out.push_back(RegexBodyFloat(d));
            }
            i += 2 + n;
            continue;
        }
        char* e = nullptr;
        const double d = std::strtod(ln.c_str() + i, &e);
        const std::string tok(ln.c_str() + i, (size_t)(e - (ln.c_str() + i)));
        if (tok.find('.') != std::string::npos && tok.find('e') != std::string::npos) out.push_back(RegexBodyFloat(d));
        i += tok.empty() ? 0 : tok.size() - 1;
    }
}

// "call void @dx.op.storeOutput.f32(i32 5, i32 0, i32 0, i8 3, float 0.000000e+00)": the target component it writes,
// a literal or a value. `sigs`: the output signature, in element order.
void Store(const std::string& ln, size_t at, const std::vector<RegexViewSig>& sigs, std::vector<RegexBodyStore>& stores)
{
    const size_t open = ln.find('(', at);
    const size_t close = open == std::string::npos ? open : ln.find(')', open);
    if (close == std::string::npos) return;
    std::vector<std::string> args;
    std::string cur;
    for (size_t i = open + 1; i < close; ++i) {
        if (ln[i] == ',') {
            args.push_back(cur);
            cur.clear();
        } else {
            cur += ln[i];
        }
    }
    args.push_back(cur);
    if (args.size() != 5) return;
    auto value = [](const std::string& a) { return a.substr(a.find_last_of(' ') + 1); };
    const unsigned id = (unsigned)std::strtoul(value(args[1]).c_str(), nullptr, 10);
    const unsigned col = (unsigned)std::strtoul(value(args[3]).c_str(), nullptr, 10);
    if (id >= sigs.size() || sigs[id].sv != "TARGET" || col > 3) return;
    const std::string v = value(args[4]);
    bool literal = false;
    double d = 0;
    if (v.rfind("0x", 0) == 0 && v.size() == 18) {
        const uint64_t bits = std::strtoull(v.c_str() + 2, nullptr, 16);
        std::memcpy(&d, &bits, sizeof d);
        literal = true;
    } else if (!v.empty() && (std::isdigit((unsigned char)v[0]) || v[0] == '-')) {
        d = std::strtod(v.c_str(), nullptr);
        literal = true;
    }
    const float f = (float)d;
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof bits);
    RegexBodyAddStore(stores, sigs[id].index, col, literal, bits);
}

// "%5 = call %dx.types.Handle @dx.op.createHandle(i32 57, i8 2, i32 1, i32 3, i1 false)" -> ("%5", 2, 1, 3).
bool CreateHandle(const std::string& ln, std::string& name, int& cls, int& range, int& index)
{
    const size_t eq = ln.find(" = call %dx.types.Handle @dx.op.createHandle(i32 57, i8 ");
    if (eq == std::string::npos) return false;
    const size_t p = ln.find_first_not_of(' ');
    name = ln.substr(p, eq - p);
    const char* s = ln.c_str() + eq + std::char_traits<char>::length(" = call %dx.types.Handle @dx.op.createHandle(i32 57, i8 ");
    char* e = nullptr;
    cls = (int)std::strtol(s, &e, 10);
    if (std::strncmp(e, ", i32 ", 6) != 0) return false;
    range = (int)std::strtol(e + 6, &e, 10);
    if (std::strncmp(e, ", i32 ", 6) != 0) return false;
    index = (int)std::strtol(e + 6, &e, 10);
    return true;
}

} // namespace

bool RegexViewBuild(const std::string& dxil_asm, RegexView& out, std::string& why)
{
    out = RegexView{};
    const std::vector<std::string> lines = Lines(dxil_asm);

    if (dxil_asm.find("!{!\"ps\", i32 6") != std::string::npos)
        out.stage = 'p';
    else if (dxil_asm.find("!{!\"vs\", i32 6") != std::string::npos)
        out.stage = 'v';
    else if (dxil_asm.find("!{!\"cs\", i32 6") != std::string::npos)
        out.stage = 'c';
    else {
        why = "not a vertex, pixel or compute shader's disassembly";
        return false;
    }

    // The signature tables with masks come first, one row per register; the PSV's tables after them list the
    // elements (rows merged) in DXIL's element order, with the interpolation modes.
    std::vector<RegexViewSig>* table = nullptr;
    bool seen_in = false;
    bool seen_out = false;
    std::vector<PsvElement> psv_in;
    std::vector<PsvElement>* psv = nullptr;
    std::vector<PsvElement> psv_out;
    std::vector<unsigned> cb_bytes;
    bool in_cbuffer = false;
    bool in_binds = false;
    std::vector<Binding> binds;
    std::unordered_map<std::string, unsigned> cb_of_range; // "CB<range>" -> cb register
    std::unordered_map<std::string, unsigned> t_of_range;  // "T<range>" -> t register
    for (const std::string& ln : lines) {
        if (ln.rfind("; Input signature:", 0) == 0) {
            table = seen_in ? nullptr : &out.in;
            psv = seen_in ? &psv_in : nullptr;
            seen_in = true;
            continue;
        }
        if (ln.rfind("; Output signature:", 0) == 0) {
            table = seen_out ? nullptr : &out.out;
            psv = seen_out ? &psv_out : nullptr;
            seen_out = true;
            continue;
        }
        if (ln.rfind("; Patch Constant signature:", 0) == 0 || ln.rfind("; Buffer Definitions:", 0) == 0 ||
            ln.rfind("; Resource Bindings:", 0) == 0 || ln.rfind("; Pipeline Runtime Information:", 0) == 0 ||
            ln.rfind("; shader hash:", 0) == 0 || ln.rfind("; ViewId state:", 0) == 0 || ln.rfind(";", 0) != 0) {
            table = nullptr;
            psv = nullptr;
            in_binds = ln.rfind("; Resource Bindings:", 0) == 0;
            continue;
        }
        if (table) {
            RegexViewSig s;
            if (SigRow(ln, s)) table->push_back(s);
            continue;
        }
        if (psv) {
            PsvElement e;
            if (PsvRow(ln, e)) psv->push_back(e);
            continue;
        }
        if (ln.rfind("; cbuffer", 0) == 0) {
            in_cbuffer = true;
            continue;
        }
        if (in_cbuffer) {
            const size_t a = ln.find("[");
            const size_t b = ln.find(" x i8]");
            if (a != std::string::npos && b != std::string::npos && a < b) {
                cb_bytes.push_back((unsigned)std::strtoul(ln.c_str() + a + 1, nullptr, 10));
                in_cbuffer = false;
                continue;
            }
            const size_t sz = ln.find("Size:");
            if (ln.rfind("; }", 0) == 0 && sz != std::string::npos) {
                cb_bytes.push_back((unsigned)std::strtoul(ln.c_str() + sz + 5, nullptr, 10));
                in_cbuffer = false;
            }
            continue;
        }
        if (in_binds) {
            const std::vector<std::string> t = Tokens(ln.substr(1));
            if (t.size() < 6 || t[0] == "Name" || t[0][0] == '-') continue;
            const size_t n = t.size();
            Binding bd;
            bd.type = t[n - 6];
            bd.format = t[n - 5];
            bd.dim = t[n - 4];
            const std::string& id = t[n - 3];
            const std::string& bind = t[n - 2];
            size_t d = 0;
            while (d < bind.size() && !std::isdigit((unsigned char)bind[d])) ++d;
            if (d == bind.size()) continue;
            bd.reg = (unsigned)std::strtoul(bind.c_str() + d, nullptr, 10);
            binds.push_back(bd);
            if (bd.type == "cbuffer" && id.rfind("CB", 0) == 0) cb_of_range[id.substr(2)] = bd.reg;
            if (bd.type == "texture" && id.rfind("T", 0) == 0) t_of_range[id.substr(1)] = bd.reg;
        }
    }

    // Components read of each input register, from the loads: fxc declares only those.
    for (const std::string& ln : lines) {
        int element = 0;
        int row = 0;
        int col = 0;
        if (!LoadInput(ln, element, row, col) || element < 0 || (size_t)element >= psv_in.size()) continue;
        const PsvElement& e = psv_in[(size_t)element];
        for (RegexViewSig& s : out.in) {
            if (s.name != e.name || s.index < e.index) continue;
            if (row >= 0 && s.index != e.index + (unsigned)row) continue;
            s.interp = e.interp;
            for (int c = 0; c < 4; ++c) {
                const char ch = "xyzw"[c];
                if ((col < 0 || col == c) && s.mask.find(ch) != std::string::npos) s.read |= 1u << c;
            }
        }
    }

    // Rows read of each constant buffer. What the instructions read goes in the body: the components taken of each
    // row read, the operations on each texture, the float literals.
    std::unordered_map<std::string, Handle> handles; // SSA name
    std::unordered_map<std::string, std::pair<unsigned, unsigned>> cb_loads; // SSA name -> cb register, row
    std::map<unsigned, CbUse> use;
    bool in_body = false;
    for (const std::string& ln : lines) {
        if (ln.rfind("define ", 0) == 0) in_body = true;
        if (!in_body || ln.rfind("  ", 0) != 0) continue;
        Floats(ln, out.body.floats);
        if (const size_t so = ln.find("@dx.op.storeOutput."); so != std::string::npos) {
            Store(ln, so, out.out, out.body.stores);
            continue;
        }
        const std::string name = Defined(ln);
        int cls = 0;
        int range = 0;
        int index = 0;
        std::string created;
        if (CreateHandle(ln, created, cls, range, index)) {
            const auto& of_range = cls == 2 ? cb_of_range : t_of_range;
            const auto it = of_range.find(std::to_string(range));
            if (cls == 0 || cls == 2) handles[created] = { cls, it != of_range.end() ? it->second : (unsigned)index };
            continue;
        }
        const size_t fb = ln.find("@dx.op.createHandleFromBinding(i32 217, %dx.types.ResBind { i32 ");
        if (fb != std::string::npos) {
            const size_t cl = ln.find(", i8 ", fb);
            if (!name.empty() && cl != std::string::npos) {
                handles[name] = { (int)std::strtol(ln.c_str() + cl + 5, nullptr, 10),
                    (unsigned)std::strtoul(
                        ln.c_str() + fb + std::char_traits<char>::length("@dx.op.createHandleFromBinding(i32 217, %dx.types.ResBind { i32 "),
                        nullptr, 10) };
            }
            continue;
        }
        const size_t an = ln.find("@dx.op.annotateHandle(i32 216, %dx.types.Handle ");
        if (an != std::string::npos) {
            const size_t src = an + std::char_traits<char>::length("@dx.op.annotateHandle(i32 216, %dx.types.Handle ");
            const size_t end = ln.find(',', src);
            if (!name.empty() && end != std::string::npos) {
                const auto it = handles.find(ln.substr(src, end - src));
                if (it != handles.end()) handles[name] = it->second;
            }
            continue;
        }
        const size_t ev = ln.find("extractvalue %dx.types.CBufRet.");
        if (ev != std::string::npos) {
            const size_t src = ln.find(" %", ev + std::char_traits<char>::length("extractvalue %dx.types.CBufRet."));
            const size_t end = src == std::string::npos ? std::string::npos : ln.find(", ", src);
            if (end == std::string::npos) continue;
            const auto it = cb_loads.find(ln.substr(src + 1, end - src - 1));
            if (it != cb_loads.end())
                out.body.cb.push_back({ it->second.first, it->second.second, (unsigned)std::strtoul(ln.c_str() + end + 2, nullptr, 10) });
            continue;
        }
        const size_t op = ln.find("@dx.op.");
        if (op == std::string::npos) continue;
        const size_t op_end = ln.find('.', op + 7);
        const size_t h = ln.find(", %dx.types.Handle ", op);
        if (op_end == std::string::npos || h == std::string::npos || ln.find("(i32 ", op) > h) continue;
        const size_t hs = h + std::char_traits<char>::length(", %dx.types.Handle ");
        const size_t he = ln.find_first_of(",)", hs);
        if (he == std::string::npos) continue;
        const auto it = handles.find(ln.substr(hs, he - hs));
        if (it == handles.end()) continue;
        const std::string what = ln.substr(op + 7, op_end - op - 7);
        if (it->second.cls == 0) {
            out.body.textures.push_back({ what, it->second.reg });
            continue;
        }
        if (it->second.cls != 2 || what != "cbufferLoadLegacy") continue;
        const size_t r = ln.find("i32 ", he);
        if (r == std::string::npos) continue;
        CbUse& u = use[it->second.reg];
        if (ln[r + 4] == '%') {
            u.dynamic = true;
            continue;
        }
        const int row = (int)std::strtol(ln.c_str() + r + 4, nullptr, 10);
        u.max_row = (std::max)(u.max_row, row);
        if (!name.empty()) cb_loads[name] = { it->second.reg, (unsigned)row };
    }
    RegexBodySort(out.body);

    std::ostringstream v;
    v << (out.stage == 'p' ? "ps_5_0" : out.stage == 'v' ? "vs_5_0" : "cs_5_0") << "\n";
    v << "dcl_globalFlags refactoringAllowed\n";
    std::vector<const Binding*> cbs;
    std::vector<const Binding*> samplers;
    std::vector<const Binding*> textures;
    std::vector<const Binding*> uavs;
    for (const Binding& bd : binds) {
        if (bd.type == "cbuffer") cbs.push_back(&bd);
        else if (bd.type == "sampler") samplers.push_back(&bd);
        else if (bd.type == "texture") textures.push_back(&bd);
        else if (bd.type == "UAV") uavs.push_back(&bd);
    }
    auto by_reg = [](const Binding* a, const Binding* b) { return a->reg < b->reg; };
    std::sort(cbs.begin(), cbs.end(), by_reg);
    std::sort(samplers.begin(), samplers.end(), by_reg);
    std::sort(textures.begin(), textures.end(), by_reg);
    std::sort(uavs.begin(), uavs.end(), by_reg);
    for (size_t i = 0; i < cbs.size(); ++i) {
        const Binding& bd = *cbs[i];
        const auto it = use.find(bd.reg);
        if (it == use.end()) continue; // fxc declares only the buffers the shader reads
        const unsigned bytes = i < cb_bytes.size() ? cb_bytes[i] : 0;
        unsigned rows = it->second.max_row < 0 ? 0 : (unsigned)it->second.max_row + 1;
        if (it->second.dynamic && bytes) rows = (std::max)(rows, (bytes + 15) / 16);
        if (bd.reg == 0 && rows > kViewShiftAfterRow + 1 && bytes == kViewBytes) --rows;
        v << "dcl_constantbuffer CB" << bd.reg << "[" << rows << "], "
          << (it->second.dynamic ? "dynamicIndexed" : "immediateIndexed") << "\n";
    }
    for (const Binding* bd : samplers) v << "dcl_sampler s" << bd->reg << ", mode_default\n";
    for (const Binding* bd : textures) {
        const std::string d = Dim11(bd->dim);
        if (!d.empty())
            v << "dcl_resource_" << d << " " << RetType(bd->format) << " t" << bd->reg << "\n";
        else
            v << "dcl_resource_structured t" << bd->reg << "\n";
    }
    for (const Binding* bd : uavs) {
        const std::string d = Dim11(bd->dim);
        if (!d.empty())
            v << "dcl_uav_typed_" << d << " " << RetType(bd->format) << " u" << bd->reg << "\n";
        else
            v << "dcl_uav_structured u" << bd->reg << "\n";
    }
    std::vector<const RegexViewSig*> ins;
    for (const RegexViewSig& s : out.in)
        if (s.read) ins.push_back(&s);
    std::stable_sort(ins.begin(), ins.end(), [](const RegexViewSig* a, const RegexViewSig* b) { return a->reg < b->reg; });
    for (const RegexViewSig* s : ins) {
        const std::string sv = SvName(s->sv);
        std::string comps;
        for (int c = 0; c < 4; ++c)
            if (s->read & (1u << c)) comps += "xyzw"[c];
        const std::string reg = "v" + std::to_string(s->reg) + "." + comps;
        const std::string interp = Interp(s->interp) + (s->centroid ? " centroid" : "");
        if (out.stage == 'p') {
            if (s->sv == "NONE")
                v << "dcl_input_ps " << interp << " " << reg << "\n";
            else if (s->sv == "POS")
                v << "dcl_input_ps_siv " << interp << " " << reg << ", " << sv << "\n";
            else
                v << "dcl_input_ps_sgv constant " << reg << ", " << sv << "\n";
        } else if (out.stage == 'v') {
            if (s->sv == "NONE")
                v << "dcl_input " << reg << "\n";
            else
                v << "dcl_input_sgv " << reg << ", " << sv << "\n";
        }
    }
    for (const RegexViewSig& s : out.out) {
        if (s.sv == "DEPTH") {
            v << "dcl_output oDepth\n";
            continue;
        }
        if (s.sv == "COVERAGE") {
            v << "dcl_output oMask\n";
            continue;
        }
        const std::string reg = "o" + std::to_string(s.reg) + "." + s.mask;
        if (s.sv == "NONE" || s.sv == "TARGET")
            v << "dcl_output " << reg << "\n";
        else
            v << "dcl_output_siv " << reg << ", " << SvName(s.sv) << "\n";
    }
    v << "ret\n";
    out.text = v.str();
    return true;
}

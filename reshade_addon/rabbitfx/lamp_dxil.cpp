// lamp_dxil.cpp -- OURS. See lamp_dxil.h.
#include "lamp_dxil.h"
#include "dxil_text.h"
#include <algorithm>
#include <array>
#include <mutex>
#include <regex>
#include <set>

using namespace DxilText;

namespace {
std::mutex g_one_at_a_time;

struct ViewCb {
    std::string handle; // the value that holds it; empty: the shader does not declare it
    uint32_t bytes = 0;
    std::set<uint32_t> rows; // read
};

// The constants whose type is named View, and the rows a shader reads of them.
bool FindView(const std::string& t, ViewCb& out, std::string& why)
{
    std::smatch m;
    static const std::regex kNode(
        R"(\n!\d+ = !\{i32 (\d+), %hostlayout\.View\* undef, !"[^"]*", i32 0, i32 (\d+), i32 1, i32 (\d+), )");
    if (!std::regex_search(t, m, kNode)) return true;
    out.bytes = (uint32_t)std::stoul(m[3]);
    const std::string make = " = call %dx.types.Handle @dx.op.createHandle(i32 57, i8 2, i32 " + m[1].str() + ", i32 " +
        m[2].str() + ", i1 false)";
    const size_t at = t.find(make);
    if (at == std::string::npos) {
        why = "where the view constants are opened is not found";
        return false;
    }
    if (t.find(make, at + 1) != std::string::npos) {
        why = "the view constants are opened twice";
        return false;
    }
    const size_t from = t.rfind('%', at);
    out.handle = t.substr(from, at - from);
    const std::string load = "(i32 59, %dx.types.Handle " + out.handle + ", i32 ";
    for (size_t i = t.find(load); i != std::string::npos; i = t.find(load, i + 1)) {
        const size_t row = i + load.size();
        if (t[row] == '%') {
            why = "a row of the view constants is worked out while drawing";
            return false;
        }
        out.rows.insert((uint32_t)std::stoul(t.substr(row, 8)));
    }
    return true;
}

bool FreeRow(const ViewCb& ps, const ViewCb& vs, uint32_t& row)
{
    for (row = ps.bytes / 16; row-- > 0;)
        if (!ps.rows.count(row) && !vs.rows.count(row)) return true;
    return false;
}

bool Patch(std::string& t, const std::string& vs, LampDxil& out)
{
    const size_t body = t.find("\ndefine void @");
    const size_t second_block = t.find("\n; <label>:", body);
    if (body == std::string::npos || second_block == std::string::npos) {
        out.why = "no entry point";
        return false;
    }
    if (t.find(", %hostlayout.ForwardLightData* undef, ") == std::string::npos &&
        t.find(", %DeferredLightUniforms* undef, ") == std::string::npos) {
        out.why = "it lights with no lamps";
        return false;
    }
    // A character: the kind's two high bits, both set.
    static const std::regex kCharacter(R"(\n  (%\d+) = and i32 %\d+, 12\n  (%\d+) = icmp eq i32 (%\d+), 12\n)");
    std::smatch m;
    const std::string first = t.substr(body, second_block - body);
    if (!std::regex_search(first, m, kCharacter) || m[1] != m[3]) {
        out.why = "the entry block does not ask for characters";
        return false;
    }
    const std::string character = m[2];

    // Their kind, 12 or 13, is one no lamp lights. 1 is an ordinary lit surface.
    static const std::regex kKind(R"((\n  %\d+ = select i1 %\d+, )i32 13, i32 12\n)");
    const auto kinds = std::distance(std::sregex_iterator(t.begin(), t.end(), kKind), std::sregex_iterator());
    if (!kinds) {
        out.why = "characters have no kind of their own here";
        return false;
    }
    t = std::regex_replace(t, kKind, "$1i32 1, i32 1\n");

    ViewCb view;
    ViewCb vs_view;
    if (!FindView(t, view, out.why) || !FindView(vs, vs_view, out.why)) return false;
    if (view.handle.empty() || !FreeRow(view, vs_view, out.row)) {
        out.why = "no free row in the view constants";
        return false;
    }
    out.view_bytes = view.bytes;

    static const std::regex kStore(
        R"(\n  call void @dx\.op\.storeOutput\.f32\(i32 5, i32 (\d+), i32 0, i8 (\d), float ([^)]+)\))");
    std::array<std::string, 4> colour;
    size_t stores = 0;
    size_t before = std::string::npos;
    for (std::sregex_iterator i(t.begin(), t.end(), kStore), end; i != end; ++i, ++stores) {
        if ((*i)[1] != "0") continue;
        if (before == std::string::npos) before = (size_t)i->position();
        colour[std::stoul((*i)[2]) & 3] = (*i)[3];
    }
    if (stores != 4 || std::any_of(colour.begin(), colour.end(), [](const std::string& c) { return c.empty(); })) {
        out.why = "it does not write one colour once";
        return false;
    }
    for (size_t c = 0; c < colour.size(); ++c) {
        const std::string old = "i32 5, i32 0, i32 0, i8 " + std::to_string(c) + ", float " + colour[c] + ")";
        const size_t at = t.find(old, before);
        t.replace(at, old.size(),
            "i32 5, i32 0, i32 0, i8 " + std::to_string(c) + ", float %wwggzj.o" + std::to_string(c) + ")");
    }
    std::string add =
        "\n  %wwggzj.c = call %dx.types.CBufRet.f32 @dx.op.cbufferLoadLegacy.f32(i32 59, %dx.types.Handle " +
        view.handle + ", i32 " + std::to_string(out.row) + ")" +
        "\n  %wwggzj.b = extractvalue %dx.types.CBufRet.f32 %wwggzj.c, 0" + "\n  %wwggzj.k = select i1 " + character +
        ", float %wwggzj.b, float 1.000000e+00";
    for (size_t c = 0; c < 3; ++c)
        add += "\n  %wwggzj.o" + std::to_string(c) + " = fmul fast float " + colour[c] + ", %wwggzj.k";
    add += "\n  %wwggzj.o3 = select i1 " + character + ", float 0.000000e+00, float " + colour[3];
    t.insert(before, add);
    out.why = std::to_string(kinds) + " place(s), brightness in row " + std::to_string(out.row);
    return true;
}
}

bool LampDxilPatch(const void* ps, size_t ps_size, const void* vs, size_t vs_size, LampDxil& out)
try {
    std::lock_guard l(g_one_at_a_time);
    DxcCreateInstanceProc create = nullptr;
    if (!Factory(create, out.why)) return false;
    Com<IDxcLibrary> lib;
    Com<IDxcCompiler> comp;
    Com<IDxcAssembler> as;
    Com<IDxcValidator> val;
    if (FAILED(create(CLSID_DxcLibrary, __uuidof(IDxcLibrary), (void**)&lib)) ||
        FAILED(create(CLSID_DxcCompiler, __uuidof(IDxcCompiler), (void**)&comp)) ||
        FAILED(create(CLSID_DxcAssembler, __uuidof(IDxcAssembler), (void**)&as)) ||
        FAILED(create(CLSID_DxcValidator, __uuidof(IDxcValidator), (void**)&val))) {
        out.why = "DxcCreateInstance failed";
        return false;
    }
    std::string text;
    std::string vs_text;
    if (!DisassembleText(lib.p, comp.p, ps, ps_size, text, out.why) ||
        !DisassembleText(lib.p, comp.p, vs, vs_size, vs_text, out.why))
        return false;
    text.insert(0, "\n");
    vs_text.insert(0, "\n");
    if (!Patch(text, vs_text, out)) return false;
    const std::string found = out.why;
    if (!AssembleSigned(lib.p, as.p, val.p, text, out.code, out.why)) {
        out.code.clear();
        return false;
    }
    out.why = found;
    return true;
} catch (const std::exception& e) { // a number or an expression of the text that is not as expected
    out.code.clear();
    out.why = e.what();
    return false;
}

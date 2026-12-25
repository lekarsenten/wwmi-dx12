// dxil_text.cpp -- OURS. See dxil_text.h.
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "dxil_text.h"

namespace DxilText {

namespace {

HMODULE g_dxc = nullptr;
HMODULE g_dxil = nullptr;
DxcCreateInstanceProc g_dxc_create = nullptr;
DxcCreateInstanceProc g_dxil_create = nullptr;
bool g_init_tried = false;
bool g_init_ok = false;
std::string g_init_why;
std::mutex g_init_mtx;

} // namespace

std::string BlobText(IDxcBlob* b)
{
    if (!b || !b->GetBufferSize()) return {};
    std::string s((const char*)b->GetBufferPointer(), b->GetBufferSize());
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}
std::string ErrText(IDxcOperationResult* r)
{
    Com<IDxcBlobEncoding> e;
    if (r && SUCCEEDED(r->GetErrorBuffer(&e)) && e) return BlobText(e.p);
    return {};
}

// The operands of `!N = !{a, b, c}` split at top-level commas (quotes, <>, [], {} and () nest).
std::vector<std::string> Operands(const std::string& node)
{
    std::vector<std::string> out;
    const size_t open = node.find("!{");
    const size_t close = node.rfind('}');
    if (open == std::string::npos || close == std::string::npos || close < open + 2) return out;
    int depth = 0;
    bool quote = false;
    std::string cur;
    for (size_t i = open + 2; i < close; ++i) {
        const char c = node[i];
        if (quote) {
            cur += c;
            if (c == '"') quote = false;
            continue;
        }
        if (c == '"') {
            quote = true;
            cur += c;
            continue;
        }
        if (c == '<' || c == '[' || c == '{' || c == '(') ++depth;
        if (c == '>' || c == ']' || c == '}' || c == ')') --depth;
        if (c == ',' && depth == 0) {
            out.push_back(cur);
            cur.clear();
            continue;
        }
        cur += c;
    }
    out.push_back(cur);
    for (auto& s : out) {
        size_t a = s.find_first_not_of(' ');
        size_t b = s.find_last_not_of(' ');
        s = (a == std::string::npos) ? std::string() : s.substr(a, b - a + 1);
    }
    return out;
}
// `!12` -> 12, `null` -> -1, anything else -> -2.
int NodeRef(const std::string& op)
{
    if (op == "null") return -1;
    if (op.size() < 2 || op[0] != '!') return -2;
    int n = 0;
    for (size_t i = 1; i < op.size(); ++i) {
        if (op[i] < '0' || op[i] > '9') return -2;
        n = n * 10 + (op[i] - '0');
    }
    return n;
}
// `i32 51` / `i8 3` -> the integer; false when the operand is not an integer constant.
bool IntOf(const std::string& op, long long& v)
{
    const size_t sp = op.find(' ');
    if (sp == std::string::npos || op[0] != 'i') return false;
    char* end = nullptr;
    v = strtoll(op.c_str() + sp + 1, &end, 10);
    return end && *end == '\0';
}
std::string Join(const std::vector<std::string>& ops)
{
    std::string s = "!{";
    for (size_t i = 0; i < ops.size(); ++i) {
        if (i) s += ", ";
        s += ops[i];
    }
    return s + "}";
}

// A float as LLVM IR spells it exactly: the hex of its double.
std::string FloatLit(float f)
{
    const double d = f;
    uint64_t u = 0;
    memcpy(&u, &d, sizeof u);
    char s[24];
    snprintf(s, sizeof s, "0x%016llX", (unsigned long long)u);
    return s;
}

// The disassembly of a DXIL container.
bool DisassembleText(
    IDxcLibrary* lib, IDxcCompiler* comp, const void* code, size_t size, std::string& text, std::string& why)
{
    Com<IDxcBlobEncoding> src;
    if (FAILED(lib->CreateBlobWithEncodingOnHeapCopy(code, (UINT32)size, 0, &src))) {
        why = "blob";
        return false;
    }
    Com<IDxcBlobEncoding> dis;
    if (FAILED(comp->Disassemble(src.p, &dis)) || !dis) {
        why = "disassemble failed (not a DXIL container?)";
        return false;
    }
    text = BlobText(dis.p);
    return true;
}

// `text` assembled to a container, validated and signed.
bool AssembleSigned(IDxcLibrary* lib, IDxcAssembler* as, IDxcValidator* val, const std::string& text,
    std::vector<uint8_t>& code, std::string& why)
{
    Com<IDxcBlobEncoding> txt;
    if (FAILED(lib->CreateBlobWithEncodingOnHeapCopy(text.data(), (UINT32)text.size(), CP_UTF8, &txt))) {
        why = "blob";
        return false;
    }
    Com<IDxcOperationResult> ar;
    HRESULT st = E_FAIL;
    if (FAILED(as->AssembleToContainer(txt.p, &ar)) || !ar || FAILED(ar->GetStatus(&st)) || FAILED(st)) {
        why = "assemble: " + ErrText(ar.p);
        return false;
    }
    Com<IDxcBlob> cont;
    ar->GetResult(&cont);
    if (!cont) {
        why = "assemble: no container";
        return false;
    }
    Com<IDxcOperationResult> vr;
    HRESULT vst = E_FAIL;
    if (FAILED(val->Validate(cont.p, DxcValidatorFlags_InPlaceEdit, &vr)) || !vr || FAILED(vr->GetStatus(&vst)) ||
        FAILED(vst)) {
        why = "validate: " + ErrText(vr.p);
        return false;
    }
    code.assign(
        (const uint8_t*)cont->GetBufferPointer(), (const uint8_t*)cont->GetBufferPointer() + cont->GetBufferSize());
    return true;
}

bool Init(const wchar_t* dll_dir, std::string& why)
{
    std::lock_guard<std::mutex> l(g_init_mtx);
    if (g_init_tried) {
        why = g_init_why;
        return g_init_ok;
    }
    g_init_tried = true;
    const std::wstring dir = dll_dir ? dll_dir : L".";
    g_dxc = LoadLibraryExW((dir + L"\\dxcompiler.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    g_dxil = LoadLibraryExW((dir + L"\\dxil.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_dxc || !g_dxil) {
        g_init_why = std::string(!g_dxc ? "dxcompiler.dll" : "dxil.dll") + " did not load (error " +
            std::to_string(GetLastError()) + ")";
        why = g_init_why;
        return false;
    }
    g_dxc_create = (DxcCreateInstanceProc)GetProcAddress(g_dxc, "DxcCreateInstance");
    g_dxil_create = (DxcCreateInstanceProc)GetProcAddress(g_dxil, "DxcCreateInstance");
    if (!g_dxc_create || !g_dxil_create) {
        g_init_why = "DxcCreateInstance export missing";
        why = g_init_why;
        return false;
    }
    g_init_ok = true;
    g_init_why = "ok";
    why = g_init_why;
    return true;
}

bool Factories(DxcCreateInstanceProc& dxc, DxcCreateInstanceProc& dxil, std::string& why)
{
    std::lock_guard<std::mutex> l(g_init_mtx);
    if (!g_init_ok) {
        why = "not initialised: " + g_init_why;
        return false;
    }
    dxc = g_dxc_create;
    dxil = g_dxil_create;
    return true;
}

} // namespace DxilText

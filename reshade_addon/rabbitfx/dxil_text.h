// dxil_text.h -- OURS. dxcompiler's LLVM text of a DXIL container, edited as text: the DLLs, disassembly,
// metadata nodes and operands, and assembly back to a validated, signed container. windows + dxcapi + std
// only, so offline harnesses compile it as the add-on does.
#pragma once
#include <windows.h>
#include <dxcapi.h>
#include <cstdint>
#include <string>
#include <vector>

namespace DxilText {

template <class T> struct Com {
    T* p = nullptr;
    ~Com()
    {
        if (p) p->Release();
    }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

std::string BlobText(IDxcBlob* b);
std::string ErrText(IDxcOperationResult* r);

struct Module {
    std::string t;
    int max_node = -1;

    void Scan()
    {
        max_node = -1;
        for (size_t i = 0; (i = t.find("\n!", i)) != std::string::npos; ++i) {
            size_t j = i + 2;
            int n = 0;
            bool any = false;
            while (j < t.size() && t[j] >= '0' && t[j] <= '9') {
                n = n * 10 + (t[j] - '0');
                ++j;
                any = true;
            }
            if (any && t.compare(j, 3, " = ") == 0 && n > max_node) max_node = n;
        }
    }
    // [begin, end) of the line that defines `!n`; npos when there is none.
    bool NodeSpan(int n, size_t& b, size_t& e) const
    {
        const std::string key = "\n!" + std::to_string(n) + " = ";
        const size_t i = t.find(key);
        if (i == std::string::npos) return false;
        b = i + 1;
        e = t.find('\n', b);
        if (e == std::string::npos) e = t.size();
        return true;
    }
    std::string Node(int n) const
    {
        size_t b;
        size_t e;
        return NodeSpan(n, b, e) ? t.substr(b, e - b) : std::string();
    }
    void SetNode(int n, const std::string& line)
    {
        size_t b;
        size_t e;
        if (NodeSpan(n, b, e)) t.replace(b, e - b, line);
    }
    int AddNode(const std::string& body)
    { // body = `!{...}`
        const int n = ++max_node;
        if (!t.empty() && t.back() != '\n') t += '\n';
        t += "!" + std::to_string(n) + " = " + body + "\n";
        return n;
    }
};

std::vector<std::string> Operands(const std::string& node);
int NodeRef(const std::string& op);
bool IntOf(const std::string& op, long long& v);
std::string Join(const std::vector<std::string>& ops);
std::string FloatLit(float f);

bool DisassembleText(
    IDxcLibrary* lib, IDxcCompiler* comp, const void* code, size_t size, std::string& text, std::string& why);
bool AssembleSigned(IDxcLibrary* lib, IDxcAssembler* as, IDxcValidator* val, const std::string& text,
    std::vector<uint8_t>& code, std::string& why);

// Loads dxcompiler.dll and dxil.dll from `dll_dir` once; later calls return the first outcome.
bool Init(const wchar_t* dll_dir, std::string& why);
// Their DxcCreateInstance; false with "not initialised: <reason>" until Init succeeded.
bool Factories(DxcCreateInstanceProc& dxc, DxcCreateInstanceProc& dxil, std::string& why);

} // namespace DxilText

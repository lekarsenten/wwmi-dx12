// dx11_text.h -- OURS. Lines of DX11 assembly as text: what the [ShaderRegex*] files share. std only: the offline
// harnesses build it.
#pragma once
#include <string>
#include <vector>

inline std::string Dx11Trim(const std::string& s)
{
    const size_t a = s.find_first_not_of(" \t\r");
    if (a == std::string::npos) return {};
    const size_t b = s.find_last_not_of(" \t\r");
    return s.substr(a, b - a + 1);
}

// The operands after an instruction's opcode, split at commas outside parentheses.
inline std::vector<std::string> Dx11Operands(const std::string& s)
{
    std::vector<std::string> out;
    std::string cur;
    int depth = 0;
    for (const char c : s) {
        if (c == '(') ++depth;
        if (c == ')') --depth;
        if (c == ',' && depth == 0) {
            out.push_back(Dx11Trim(cur));
            cur.clear();
            continue;
        }
        cur += c;
    }
    if (!Dx11Trim(cur).empty()) out.push_back(Dx11Trim(cur));
    return out;
}

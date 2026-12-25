// regex_replace_fit.cpp -- OURS. See regex_replace_fit.h.
#include "regex_replace_fit.h"
#include "dx11_text.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace {

uint32_t FloatBits(double v)
{
    const float f = (float)v;
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof bits);
    return bits;
}

// The target components a DX11 instruction line writes: `mov oN.m, l(...)` as literals, anything else computed.
void Dx11Store(const std::string& line, std::vector<RegexBodyStore>& out)
{
    const size_t opcode = line.find_first_of(" \t");
    if (opcode == std::string::npos) return;
    const std::vector<std::string> ops = Dx11Operands(line.substr(opcode));
    if (ops.empty() || ops[0].size() < 2 || ops[0][0] != 'o' || !isdigit((unsigned char)ops[0][1])) return;
    const unsigned target = (unsigned)std::strtoul(ops[0].c_str() + 1, nullptr, 10);
    const size_t dot = ops[0].find('.');
    const std::string mask = dot == std::string::npos ? "xyzw" : ops[0].substr(dot + 1);
    std::vector<double> lits;
    if (line.compare(0, 4, "mov ") == 0 && ops.size() == 2 && ops[1].rfind("l(", 0) == 0 && ops[1].back() == ')') {
        std::string body = ops[1].substr(2, ops[1].size() - 3);
        for (char& c : body)
            if (c == ',') c = ' ';
        std::istringstream in(body);
        double v = 0;
        while (in >> v) lits.push_back(v);
    }
    const bool literal = lits.size() == 1 || lits.size() == 4;
    for (const char m : mask) {
        const char* at = std::strchr("xyzw", m);
        if (!at || !*at) continue;
        const unsigned c = (unsigned)(at - "xyzw");
        RegexBodyAddStore(out, target, c, literal, literal ? FloatBits(lits.size() == 1 ? lits[0] : lits[c]) : 0u);
    }
}

const RegexBodyStore* Find(const std::vector<RegexBodyStore>& in, unsigned target, unsigned comp)
{
    for (const RegexBodyStore& s : in)
        if (s.target == target && s.comp == comp) return &s;
    return nullptr;
}

std::string State(const RegexBodyStore* s)
{
    if (!s) return "not written";
    if (!s->literal) return "computed";
    float f = 0;
    std::memcpy(&f, &s->bits, sizeof f);
    std::ostringstream o;
    o << "the literal " << f;
    return o.str();
}

} // namespace

bool RegexReplaceRefParse(const std::string& file_text, std::vector<RegexBodyStore>& out)
{
    out.clear();
    std::vector<std::string> lines;
    std::istringstream in(file_text);
    std::string ln;
    while (std::getline(in, ln)) lines.push_back(Dx11Trim(ln));
    size_t start = lines.size();
    for (size_t i = 0; i + 1 < lines.size(); ++i)
        if ((lines[i] == "ps_5_0" || lines[i] == "ps_4_0" || lines[i] == "ps_4_1") && lines[i + 1].rfind("dcl_", 0) == 0) {
            start = i + 1;
            break;
        }
    if (start == lines.size()) return false;
    for (size_t i = start; i < lines.size(); ++i) {
        const std::string& t = lines[i];
        if (t.rfind("//", 0) == 0 || t.rfind("*/", 0) == 0) break;
        if (!t.empty() && t.rfind("dcl_", 0) != 0) Dx11Store(t, out);
    }
    return true;
}

std::string RegexReplaceDiffers(const std::vector<RegexBodyStore>& ref, const RegexBody& body)
{
    for (const std::vector<RegexBodyStore>* side : { &ref, &body.stores })
        for (const RegexBodyStore& s : *side) {
            const RegexBodyStore* a = Find(ref, s.target, s.comp);
            const RegexBodyStore* b = Find(body.stores, s.target, s.comp);
            if (State(a) != State(b))
                return std::string("o") + std::to_string(s.target) + "." + "xyzw"[s.comp] + " is " + State(b) +
                    " here, " + State(a) + " in the shader the replacement was written for";
        }
    return "";
}

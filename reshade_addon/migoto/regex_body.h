// regex_body.h -- OURS. What a shader's instructions read, in the terms a DX11 [ShaderRegex*] pattern names them:
// constant-buffer elements, texture operations by register, float literals. regex_view collects it from the DXIL;
// regex_fit from a pattern's instruction lines, and asks whether the shader reads all of it. Self-contained (std only).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// A pixel shader's target component: written as one literal everywhere, or computed.
struct RegexBodyStore {
    unsigned target = 0;
    unsigned comp = 0; // 0 = x
    bool literal = false;
    uint32_t bits = 0; // the literal's float bits

    bool operator<(const RegexBodyStore& o) const
    {
        return std::tie(target, comp, literal, bits) < std::tie(o.target, o.comp, o.literal, o.bits);
    }
    bool operator==(const RegexBodyStore& o) const
    {
        return target == o.target && comp == o.comp && literal == o.literal && bits == o.bits;
    }
};

// Each list sorted and without repeats once RegexBodySort has run (one is kept per game shader).
struct RegexBody {
    std::vector<std::tuple<unsigned, unsigned, unsigned>> cb; // register, row, component (0 = x)
    std::vector<std::pair<std::string, unsigned>> textures;   // DXIL operation ("sampleBias"), t register
    std::vector<uint32_t> floats;                             // RegexBodyFloat of each float literal
    std::vector<RegexBodyStore> stores;                       // one per target component written
};

// Adds one write of a target component: two different literals, or any computed value, make it computed.
inline void RegexBodyAddStore(std::vector<RegexBodyStore>& stores, unsigned target, unsigned comp, bool literal,
    uint32_t bits)
{
    for (RegexBodyStore& s : stores)
        if (s.target == target && s.comp == comp) {
            if (s.literal && (!literal || s.bits != bits)) {
                s.literal = false;
                s.bits = 0;
            }
            return;
        }
    stores.push_back({ target, comp, literal, literal ? bits : 0u });
}

template <class T>
void RegexBodySortList(std::vector<T>& v)
{
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    v.shrink_to_fit();
}

inline void RegexBodySort(RegexBody& b)
{
    RegexBodySortList(b.cb);
    RegexBodySortList(b.textures);
    RegexBodySortList(b.floats);
    RegexBodySortList(b.stores);
}

// A literal's magnitude as a 32-bit float, by its bits: fxc writes l(-0.055000) where dxc may subtract 0.055.
inline uint32_t RegexBodyFloat(double v)
{
    const float f = std::fabs((float)v);
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof bits);
    return bits;
}

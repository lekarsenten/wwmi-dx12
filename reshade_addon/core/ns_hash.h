#pragma once
#include <cstdint>
#include "fnv.h"

inline uint64_t NsHash(const wchar_t* ns)
{
    if (!ns || !*ns) return 0;
    uint64_t h = kFnv64Basis;
    for (const wchar_t* c = ns; *c; ++c) h = (h ^ (uint64_t)*c) * kFnv64Prime;
    return h;
}

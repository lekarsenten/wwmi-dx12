#pragma once
// The add-on's own graphics memory, by kind: each resource or heap it creates carries a token in its D3D12
// private data, and D3D12 releases the token with the object, so the counts drop without the release sites.
#include <d3d12.h>
#include <cstdint>

enum class VramKind : int {
    ModTexture,
    ModBuffer,
    EnlargedGameBuffer,
    ConstantCopy,
    Other,
    Count,
};

namespace VramLedger {
void Track(ID3D12Resource* res, VramKind kind);
void Track(ID3D12Heap* heap, VramKind kind);

struct Totals {
    uint64_t video[(int)VramKind::Count] = {};
    uint64_t system = 0;
    uint64_t video_all = 0;
};
Totals Now();
const char* Name(VramKind kind);
} // namespace VramLedger

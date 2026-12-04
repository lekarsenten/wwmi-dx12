#pragma once
// A4 for a mod's own pixel shader that rebuilds the game's fade from the game's material buffer (`ref ps-cbN`): the
// sections get a copy of that buffer with each fixed opacity's first operand set to its second, so the mod's shader
// reads what the decensored game shader computes, min(second, second) (rfx_dxil.cpp Decensor).
#include <d3d12.h>
#include <cstdint>
#include <shared_mutex>
#include <unordered_map>
#include <vector>
#include "rfx_dxil.h"
#include "../core/cb_ring.h"

class DecensorCbs {
public:
    void NoteShader(uint64_t ps_hash, const std::vector<RfxOpacitySite>& sites);
    // The copy of ps-cb<reg> (its first `bytes`) in place of *res / *va; false, both untouched, when the shader has
    // no site in that buffer or the buffer cannot be read.
    bool Unveil(uint64_t ps_hash, unsigned reg, uint32_t bytes, ID3D12Resource** res, uint64_t* va);

private:
    struct Move {
        uint8_t reg;
        uint32_t to; // float index into the buffer: the first operand
        uint32_t from; // the second
    };
    static constexpr uint32_t kRingBytes = 1024u * 1024u; // the ring's first buffer
    std::shared_mutex mutex_;
    std::unordered_map<uint64_t, std::vector<Move>> moves_;
    CbRing ring_;
};
extern DecensorCbs g_decensor_cbs;

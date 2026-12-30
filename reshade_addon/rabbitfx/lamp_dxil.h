// lamp_dxil.h -- OURS. The game's lamp shaders made to light characters too (docs/notes/core/char_lights.md).
// windows + dxcapi + std only, as dxil_text.h: tools\lamp_dxil_test compiles it without the game.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct LampDxil {
    std::vector<uint8_t> code; // the patched, validated, signed pixel shader; empty: `why` says what was not found
    uint32_t view_bytes = 0; // the view constants, as the shader declares them
    uint32_t row = 0; // of them, read by neither shader before: x is now how bright lamps are on characters
    std::string why;
};

// Needs RfxDxilInit. `vs` is the vertex shader drawn with it: it gets the same constants, so the row is free there too.
bool LampDxilPatch(const void* ps, size_t ps_size, const void* vs, size_t vs_size, LampDxil& out);

// regex_dxil.h -- OURS. A mod's [ShaderRegex*] insert (migoto/regex_insert.h), written in DX11 assembly, translated
// into the DXIL of a game pixel shader: dxcompiler's disassembly is edited as text (dxil_text.h), then assembled,
// validated and signed. DX11 registers are 32-bit lanes, so each temp lane is an i32 value and float instructions
// bitcast in and out; an inserted resource is a new SRV in space 0. One instruction or declaration the translator
// does not know fails the whole insert: a partial patch is never returned.
//
// Needs RfxDxilInit (it loads the dxc DLLs). windows + dxcapi + std only: tools\regex_dxil_test builds it offline.
#pragma once
#include "../migoto/regex_insert.h"

#include <cstdint>
#include <string>
#include <vector>

// A texture the insert declares: the shader reads it at `placed`, the first register after every SRV range the shader
// already declares, so it lands where the game's own table can carry it.
struct RegexDxilSrv {
    unsigned declared = 0;
    unsigned placed = 0;
};

struct RegexDxilResult {
    std::vector<uint8_t> code; // patched, validated, signed
    std::string why; // failure: the step and the instruction; success: what was inserted
    std::vector<RegexDxilSrv> srvs; // the t registers the patch added
    std::string ll_after; // the edited text, for harness dumps
};

// `earlier`: the textures earlier inserts on this shader added. 3DMigoto adds a declaration only once, so a later
// group's insert may load one of them without declaring it; it reads it where the earlier insert placed it.
bool RegexDxilApply(const void* ps, size_t size, const RegexInsert& ins, const std::vector<RegexDxilSrv>& earlier,
    RegexDxilResult& out);

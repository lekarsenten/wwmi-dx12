// regex_view.h -- OURS. What a DX12 shader's 3DMigoto disassembly would declare on DX11, for mods' [ShaderRegex*].
//
// A mod's regex group runs on DX11 assembly text. The game's DX12 shaders are DXIL, but what they declare -- the
// signatures, the constant buffers and the rows read of them, samplers, textures -- is the same, so this writes those
// declarations as fxc does and ends the text with `ret`. A pattern that needs the shader's instructions does not match
// it; what the instructions read goes in `body` instead (regex_body.h). Self-contained (std only):
// tools\shader_regex_test builds it into an offline harness.
#pragma once
#include "../migoto/regex_body.h"

#include <string>
#include <vector>

struct RegexViewSig {
    std::string name;  // semantic, its index split off ("TEXCOORD10_centroid" 0 -> "TEXCOORD" 10)
    unsigned index = 0;
    unsigned reg = 0;
    std::string mask;   // the signature's components
    unsigned read = 0;  // inputs: the components the shader loads, bit 0 = x
    std::string sv;     // NONE, POS, FFACE, TARGET, DEPTH, ...
    std::string interp; // DXIL's InterpMode (inputs of a pixel shader)
    bool centroid = false; // the semantic carried a _centroid suffix
};

struct RegexView {
    char stage = 0; // 'v', 'p', 'c'
    std::string text;
    std::vector<RegexViewSig> in;
    std::vector<RegexViewSig> out;
    RegexBody body;
};

// `dxil_asm`: dxcompiler's disassembly of the shader. False, with `why`, when the text is not one.
bool RegexViewBuild(const std::string& dxil_asm, RegexView& out, std::string& why);

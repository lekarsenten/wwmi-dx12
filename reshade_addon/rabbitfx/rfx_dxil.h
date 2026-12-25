// rfx_dxil.h -- OURS. The DX12 form of RabbitFX's [ShaderRegexMain] patch.
//
// On DX11 RabbitFX regex-patches the game's pixel shader ASSEMBLY. The DX12 game ships DXIL, and the
// same edit is possible one level up: dxcompiler.dll disassembles a DXIL container to LLVM IR text and
// ASSEMBLES such text back (IDxcAssembler), and dxil.dll validates and signs the result (IDxcValidator)
// -- the same signature every .cso we build with dxc carries. DXIL's discard, texture load / sample and
// output writes are plain calls, so the ini's straight-line injection needs no control flow: it goes in
// at the function's entry.
//
// Self-contained on purpose (windows + dxcapi + std only): tools\rfx_dxil_test.cpp compiles this file
// into an offline harness, so a patch can be proved against a dumped shader without the game.
#pragma once
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

// A box of the render target in pixels, and the vertex colour range a pixel inside it is discarded for.
struct RfxDxilCut {
    float x0; // SV_Position.xy in [x0, x1) x [y0, y1)
    float y0;
    float x1;
    float y1;
    float lo[3]; // COLOR0.rgb in [lo, hi]
    float hi[3];
};

struct RfxDxilSpec {
    unsigned glow_reg = 50; // Texture2D: the GlowMap
    unsigned fx_reg = 51; // Texture2D: the FX map
    unsigned params_reg = 52; // Buffer<float4>: [0] = hue turns, sat bias, val bias, brightness (x217..w217)
    bool decensor = false;
    bool inject = true; // false: the decensor constants only, no SRVs added (the game's own root signature)
    std::vector<RfxDxilCut> cuts; // not empty: these cuts alone -- no RabbitFX blocks, no decensor
    bool matcap = false; // the dual-layer matcap (KatFXMatcap) on o0.xyz / o3.xyz; params in params_reg [1], [2]
    unsigned matcap_reg[4] = { 53, 54, 55, 56 }; // Texture2D: the ini's t124, t125, t126, t127
};

// One float a shader reads from a constant buffer: cb<reg>[row].xyzw[comp]. reg 0xFF: not a plain CB load.
struct RfxCbRef {
    uint8_t reg = 0xFF;
    uint16_t row = 0;
    uint8_t comp = 0;
};

// A fade switch the decensor edited: below 0.5 the fixed opacity min(a, b), else the camera fade.
struct RfxOpacitySite {
    RfxCbRef sw;
    RfxCbRef a;
    RfxCbRef b;
};

struct RfxDxilResult {
    std::vector<uint8_t> code; // the patched, validated, signed container
    std::string why; // on failure: the step and the reason; on success: what was resolved
    bool settled = false; // the outcome follows from the shader and the spec alone, so it can be kept on disk
    std::string ll_before; // the disassembly and the patched text, for the corpus dump
    std::string ll_after;
    unsigned srv_max_reg = 0;
    bool has_glow = false;
    std::string glow_why;
    bool has_matcap = false;
    std::string matcap_why; // why not, or where: the normal's values and the cb0 range
    unsigned decensored = 0; // COLOR0.w - 1/3 constants moved to -0.15
    unsigned degated = 0; // dither subtractions neutralised
    unsigned unmasked = 0; // FMin - 1/3 discard thresholds moved to +1
    unsigned unveiled = 0; // fixed opacities min(first, second) of one CB made min(second, second)
    std::vector<RfxOpacitySite> opacity; // where each of those switches and mins reads the material
};

bool RfxDxilInit(const wchar_t* dll_dir, std::string& why);

// dxcompiler's disassembly of a DXIL container. Needs RfxDxilInit; safe on any thread.
bool RfxDxilDisassemble(const void* code, size_t size, std::string& text, std::string& why);

bool RfxDxilPatch(const void* ps, size_t ps_size, const RfxDxilSpec& spec, RfxDxilResult& out);

// A character outline vertex shader with its material offset left out of SV_Position and VELOCITY_PREV_POS, so the
// shell lies on the mesh: every add on those outputs that joins a value reading the normal (ATTRIBUTE2) to one reading
// the position (ATTRIBUTE0) and not the normal gets 0 for the normal's side. Fails when SV_Position has fewer than 3.
bool RfxDxilZeroOffset(const void* vs, size_t vs_size, RfxDxilResult& out);

// Every output component a pixel shader stores as a literal: (output element << 2 | component, the literal as the
// disassembler writes it, e.g. "0.000000e+00"). False when the shader could not be disassembled.
bool RfxDxilLiteralStores(
    const void* ps, size_t ps_size, std::set<std::pair<uint32_t, std::string>>& out, std::string& why);

// HLSL `source` read from `path` (which #include resolves against) compiled to a signed ps_6_0 container: entry
// `main`, 3DMigoto's PIXEL_SHADER define, and HLSL 2018 rules, the language an fxc-era [CustomShader] is written in.
// On failure `why` carries the compiler's messages.
bool RfxDxilCompilePixel(const std::string& source, const std::wstring& path, std::vector<uint8_t>& code, std::string& why);

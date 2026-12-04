// rfx_matcap_block.hlsl -- the SOURCE of the IR block rfx_dxil.cpp injects for the dual-layer matcap
// (KatFXMatcap's [ShaderRegex\zKatFXMatcap\Matcap.Pattern.Replace]). Not loaded at runtime:
// tools\gen_rfx_matcap_ir.py compiles it with dxc, lifts the straight-line body out of the disassembly
// and writes reshade_addon\rfx_matcap_ir.inc. It must stay BRANCHLESS (one basic block): the block goes
// in front of the game's output stores, where its inputs are the game's own values:
//   N      the shader's normalised world normal
//   E, B   the game's o0.xyz (emissive) and o3.xyz (base colour)
//   uv     TEXCOORD0, for the masks
//   v      the game's cb0: rows 12..14 turn the world normal into view space
// Layer 1 = matcap t125 + mask t126, layer 2 = matcap t124 + mask t127 (the ini's registers; ours are
// t54, t55, t53, t56). Params[1] = x125..w125 (blend 1, opacity 1, blend 2, opacity 2),
// Params[2] = x126..w126 (strength 1, strength 2, mask opacity 1, mask opacity 2).
// Blend: 0 emissive lerp, 1 emissive add, 2 emissive screen, 4 base lerp, anything else base multiply.
Texture2D<float4> Mc2   : register(t53);
Texture2D<float4> Mc1   : register(t54);
Texture2D<float4> Mask1 : register(t55);
Texture2D<float4> Mask2 : register(t56);
Buffer<float4>    Params : register(t52);
SamplerState      Samp  : register(s0);
cbuffer View : register(b0)
{
    float4 v[15];
};

bool Bound(Texture2D<float4> t)
{
    uint w;
    uint h;
    t.GetDimensions(w, h);
    return (w + h) != 0;
}

// Scalar selects: dxc turns a vector ternary into a branch with phis, and the block must be one.
float3 Pick(bool c, float3 a, float3 b)
{
    return float3(c ? a.x : b.x, c ? a.y : b.y, c ? a.z : b.z);
}

void Layer(Texture2D<float4> mc, Texture2D<float4> mask, float2 muv, float2 uv, float blend, float opacity,
    float strength, float mask_opacity, inout float3 em, inout float3 base)
{
    // No ?: or && on anything that reads a resource: dxc branches around it.
    float m = mask.Sample(Samp, uv).x;
    float masked = (float)Bound(mask);
    float factor = opacity * (masked * mask_opacity * (m - 1.0) + 1.0);
    bool on = (uint)Bound(mc) & (uint)(factor > 0.0001);
    float3 col = mc.Sample(Samp, muv).xyz * (strength + (float)(strength == 0.0));
    uint mode = (uint)blend;
    float3 e_add = em + col * factor;
    float3 e_lerp = em + factor * (col - em);
    float3 e_screen = em + col * factor * (1.0 - em);
    float3 b_lerp = base + factor * (col - base);
    float3 b_mul = base * (factor * (col - 1.0) + 1.0);
    bool to_em = mode <= 2;
    float3 ne = Pick(mode == 1, e_add, Pick(mode == 0, e_lerp, e_screen));
    float3 nb = Pick(mode == 4, b_lerp, b_mul);
    em = Pick((uint)on & (uint)to_em, ne, em);
    base = Pick((uint)on & (uint)!to_em, nb, base);
}

struct Out
{
    float4 o0 : SV_Target0;
    float4 o3 : SV_Target1;
};

Out main(float2 uv : TEXCOORD0, float3 N : NORMAL, float3 E : COLOR0, float3 B : COLOR1)
{
    float2 n = N.x * v[12].xy + N.y * v[13].xy + N.z * v[14].xy;
    float2 muv = float2(saturate(n.x * 0.5 + 0.5), saturate(-n.y * 0.5 + 0.5));
    float4 p1 = Params[1];
    float4 p2 = Params[2];
    float3 em = E;
    float3 base = B;
    Layer(Mc1, Mask1, muv, uv, p1.x, p1.y, p2.x, p2.z, em, base);
    Layer(Mc2, Mask2, muv, uv, p1.z, p1.w, p2.y, p2.w, em, base);
    Out o;
    o.o0 = float4(em, 0.0);
    o.o3 = float4(base, 0.0);
    return o;
}

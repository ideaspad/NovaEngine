// 2D Canvas / Sprite stress shader with complex macro permutation matrix.
#include "../common/frame_ubo.slang"
#include "../common/math_util.slang"

#ifndef USE_ALPHA_CLIP
#define USE_ALPHA_CLIP 0
#endif
#ifndef USE_PALETTE_TINT
#define USE_PALETTE_TINT 0
#endif
#ifndef USE_SECOND_SAMPLER
#define USE_SECOND_SAMPLER 0
#endif
#ifndef BLEND_MODE
#define BLEND_MODE 0
#endif

#if USE_PALETTE_TINT
struct PaletteParams {
    float4 primaryColor;
    float4 secondaryColor;
    float mixFactor;
    float alphaCutoff;
    float pad0;
    float pad1;
};
[[vk::binding(0, 1)]] ConstantBuffer<PaletteParams> gPalette;
#endif

[[vk::binding(0, 2)]] Texture2D<float4> gAtlas;
[[vk::binding(1, 2)]] SamplerState gLinearSampler;
#if USE_SECOND_SAMPLER
[[vk::binding(2, 2)]] SamplerState gPointSampler;
#endif

[shader("vertex")]
BaseVaryings vertexMain(BaseVertex v) {
    BaseVaryings o;
    o.position = mul(gFrame.viewProj, float4(v.position, 1.0));
    o.uv = v.uv;
    o.color = v.color * gFrame.tint[1];
    return o;
}

[shader("fragment")]
float4 fragmentMain(BaseVaryings v) : SV_Target {
    float4 sampleA = gAtlas.Sample(gLinearSampler, v.uv);
#if USE_SECOND_SAMPLER
    float4 sampleB = gAtlas.Sample(gPointSampler, v.uv);
    float4 texel = lerp(sampleA, sampleB, 0.5);
#else
    float4 texel = sampleA;
#endif

    float4 col = texel * v.color * gFrame.exposure;

#if USE_PALETTE_TINT
    float3 tinted = lerp(gPalette.primaryColor.rgb, gPalette.secondaryColor.rgb, gPalette.mixFactor);
    col.rgb *= tinted;
    float cutoff = gPalette.alphaCutoff;
#else
    float cutoff = 0.5;
#endif

#if USE_ALPHA_CLIP
    if (col.a < cutoff) {
        discard;
    }
#endif

#if BLEND_MODE == 1
    return applyPremul(col);
#elif BLEND_MODE == 2
    return float4(col.rgb * 1.25, 1.0);
#else
    return col;
#endif
}

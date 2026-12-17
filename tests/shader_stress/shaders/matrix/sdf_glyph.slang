// SDF / MSDF glyph rendering stress shader with outline and drop shadow variants.
#include "../common/frame_ubo.slang"
#include "../common/math_util.slang"

#ifndef SDF_OUTLINE
#define SDF_OUTLINE 0
#endif
#ifndef SDF_SHADOW
#define SDF_SHADOW 0
#endif
#ifndef SDF_MULTICHANNEL
#define SDF_MULTICHANNEL 0
#endif

struct SDFStyleUBO {
    float4 outlineColor;
    float4 shadowColor;
    float2 shadowOffset;
    float smoothing;
    float outlineWidth;
};
[[vk::binding(0, 2)]] ConstantBuffer<SDFStyleUBO> gSDF;
[[vk::binding(1, 2)]] Texture2D<float4> gGlyphAtlas;
[[vk::binding(2, 2)]] SamplerState gGlyphSampler;

[shader("vertex")]
BaseVaryings vertexMain(BaseVertex v) {
    BaseVaryings o;
    o.position = mul(gFrame.viewProj, float4(v.position, 1.0));
    o.uv = v.uv;
    o.color = v.color * gFrame.tint[1];
    return o;
}

float sampleDistance(float2 uv) {
    float4 s = gGlyphAtlas.Sample(gGlyphSampler, uv);
#if SDF_MULTICHANNEL
    return median3(s.r, s.g, s.b);
#else
    return s.r;
#endif
}

[shader("fragment")]
float4 fragmentMain(BaseVaryings v) : SV_Target {
    float dist = sampleDistance(v.uv);
    float smooth = max(gSDF.smoothing, 0.001);
    float fillAlpha = smoothstep(0.5 - smooth, 0.5 + smooth, dist);
    float4 outCol = float4(v.color.rgb, v.color.a * fillAlpha);

#if SDF_OUTLINE
    float outlineEdge = 0.5 - gSDF.outlineWidth;
    float outlineAlpha = smoothstep(outlineEdge - smooth, outlineEdge + smooth, dist);
    float3 blendedRgb = lerp(gSDF.outlineColor.rgb, outCol.rgb, fillAlpha);
    outCol = float4(blendedRgb, max(outCol.a, outlineAlpha * gSDF.outlineColor.a));
#endif

#if SDF_SHADOW
    float shadowDist = sampleDistance(v.uv - gSDF.shadowOffset);
    float shadowAlpha = smoothstep(0.5 - smooth * 2.0, 0.5 + smooth * 2.0, shadowDist) * gSDF.shadowColor.a;
    outCol.rgb = lerp(gSDF.shadowColor.rgb, outCol.rgb, outCol.a);
    outCol.a = max(outCol.a, shadowAlpha);
#endif

    return outCol;
}

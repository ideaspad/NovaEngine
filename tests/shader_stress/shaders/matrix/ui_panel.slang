// UI Panel stress shader with rounded corners, nine-slice, clip mask, and premultiplied alpha.
#include "../common/frame_ubo.slang"
#include "../common/math_util.slang"

#ifndef USE_ROUNDED_CORNERS
#define USE_ROUNDED_CORNERS 0
#endif
#ifndef USE_NINE_SLICE
#define USE_NINE_SLICE 0
#endif
#ifndef USE_CLIP_MASK
#define USE_CLIP_MASK 0
#endif
#ifndef PREMULTIPLIED_ALPHA
#define PREMULTIPLIED_ALPHA 0
#endif

struct UIStyleUBO {
    float4 rectSizeRadius; // xy=size, z=radius, w=borderWidth
    float4 borderColor;
    float4 sliceInsets;    // l, t, r, b
};
[[vk::binding(0, 2)]] ConstantBuffer<UIStyleUBO> gUIStyle;
[[vk::binding(1, 2)]] Texture2D<float4> gUITex;
[[vk::binding(2, 2)]] SamplerState gUISampler;
#if USE_CLIP_MASK
[[vk::binding(3, 2)]] Texture2D<float4> gClipMaskTex;
[[vk::binding(4, 2)]] SamplerState gClipMaskSampler;
#endif

[shader("vertex")]
BaseVaryings vertexMain(BaseVertex v) {
    BaseVaryings o;
    o.position = mul(gFrame.viewProj, float4(v.position, 1.0));
    o.uv = v.uv;
    o.color = v.color * gFrame.tint[0];
    return o;
}

[shader("fragment")]
float4 fragmentMain(BaseVaryings v) : SV_Target {
    float2 uv = v.uv;
#if USE_NINE_SLICE
    uv = clamp(uv * (1.0 - gUIStyle.sliceInsets.xy - gUIStyle.sliceInsets.zw) + gUIStyle.sliceInsets.xy, 0.0, 1.0);
#endif
    float4 col = gUITex.Sample(gUISampler, uv) * v.color;

#if USE_ROUNDED_CORNERS
    float2 p = (v.uv - 0.5) * gUIStyle.rectSizeRadius.xy;
    float2 halfSize = gUIStyle.rectSizeRadius.xy * 0.5 - gUIStyle.rectSizeRadius.z;
    float2 q = abs(p) - max(halfSize, float2(0.0, 0.0));
    float d = length(max(q, float2(0.0, 0.0))) - gUIStyle.rectSizeRadius.z;
    float edgeAlpha = 1.0 - smoothstep(-1.0, 1.0, d);
    float borderMix = smoothstep(-gUIStyle.rectSizeRadius.w - 1.0, -gUIStyle.rectSizeRadius.w, d);
    col.rgb = lerp(col.rgb, gUIStyle.borderColor.rgb, borderMix * gUIStyle.borderColor.a);
    col.a *= edgeAlpha;
#endif

#if USE_CLIP_MASK
    float maskAlpha = gClipMaskTex.Sample(gClipMaskSampler, v.uv).r;
    col.a *= maskAlpha;
#endif

#if PREMULTIPLIED_ALPHA
    return applyPremul(col);
#else
    return col;
#endif
}

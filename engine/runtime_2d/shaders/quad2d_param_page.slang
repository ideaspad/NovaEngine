// Extended 2D Quad material shader supporting:
// - NOVA_PARAM_INLINE=1: 48B Instance2D (slot 0) + 4B packed u32 (slot 1, loc 5)
//   bits 0..7 flash, 8..15 dissolve, 16..23 opacity, 24..31 style (0=orig, 1=grayscale)
// - NOVA_PARAM_PAGE=1:   48B Instance2D (slot 0) + 4B row index u32 (slot 1, loc 5)
//   reading RGBA32F param page at group 3 binding 0/1 (2 texels/row, mip 0, nearest).
// Follows docs/architecture/presentation/material.md §2, §4, §5.

#ifndef NOVA_TEXTURE_SLOTS
#define NOVA_TEXTURE_SLOTS 1
#endif

[[vk::binding(0, 0)]] Texture2D<float4> tex0;
#if NOVA_TEXTURE_SLOTS >= 2
[[vk::binding(1, 0)]] Texture2D<float4> tex1;
#endif
#if NOVA_TEXTURE_SLOTS >= 4
[[vk::binding(2, 0)]] Texture2D<float4> tex2;
[[vk::binding(3, 0)]] Texture2D<float4> tex3;
#endif

#if NOVA_TEXTURE_SLOTS == 1
[[vk::binding(1, 0)]] SamplerState samp0;
#elif NOVA_TEXTURE_SLOTS == 2
[[vk::binding(2, 0)]] SamplerState samp0;
[[vk::binding(3, 0)]] SamplerState samp1;
#else
[[vk::binding(4, 0)]] SamplerState samp0;
[[vk::binding(5, 0)]] SamplerState samp1;
[[vk::binding(6, 0)]] SamplerState samp2;
[[vk::binding(7, 0)]] SamplerState samp3;
#endif

struct ViewportParams
{
    float4 viewport;
    float4 viewportY;
};

[[vk::binding(0, 1)]] ConstantBuffer<ViewportParams> frameParams;

struct FixedMaterialParams
{
    float4 flashTint; // straight RGBA
};

[[vk::binding(0, 2)]] ConstantBuffer<FixedMaterialParams> materialParams;
[[vk::binding(1, 2)]] Texture2D<float4> noiseMaskTex;
[[vk::binding(2, 2)]] SamplerState noiseMaskSamp;

#ifdef NOVA_PARAM_PAGE
[[vk::binding(0, 3)]] Texture2D<float4> paramPageTex;
[[vk::binding(1, 3)]] SamplerState paramPageSamp;
#endif

struct ParamQuadOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float4 uvSlotShape : TEXCOORD1;
    nointerpolation uint paramWord : TEXCOORD2;
};

// Dual-stream vertex layout:
//   Slot 0 (48B per-instance): loc 0..4 (Instance2D)
//   Slot 1 (4B per-instance):  loc 5 (uint inlineWord or paramPage row index)
ParamQuadOutput vertexMain(
    uint vertexId : SV_VulkanVertexID,
    float4 posSize : TEXCOORD0,
    float2 rotZ : TEXCOORD1,
    float4 colorNorm : TEXCOORD2,
    uint packedFlagsRaw : TEXCOORD3,
    float4 uvRect : TEXCOORD4,
    uint paramWordRaw : TEXCOORD5)
{
    float fx = float((50u >> vertexId) & 1u);
    float fy = float((44u >> vertexId) & 1u);

    float lx = (fx - 0.5) * posSize.z;
    float ly = (fy - 0.5) * posSize.w;

    float c = cos(rotZ.x);
    float s = sin(rotZ.x);
    float px = posSize.x + lx * c - ly * s;
    float py = posSize.y + lx * s + ly * c;

    float3 point = float3(px, py, 1.0);
    float ndcX = dot(frameParams.viewport.xyz, point);
    float ndcY = dot(frameParams.viewportY.xyz, point);

    float u = lerp(uvRect.x, uvRect.z, fx);
    float rawV = lerp(uvRect.y, uvRect.w, fy);
    float v = select(frameParams.viewport.w > 0.5, 1.0 - rawV, rawV);

    float texSlot = float(packedFlagsRaw & 0xFu);
    float shapeType = float((packedFlagsRaw >> 4u) & 0xFu);

    ParamQuadOutput o;
    o.clip = float4(ndcX, ndcY, 0.5, 1.0);
    o.color = colorNorm;
    o.uvSlotShape = float4(u, v, texSlot, shapeType);
    o.paramWord = paramWordRaw;
    return o;
}

float4 SampleSourceSlot(int slot, float2 uv)
{
#if NOVA_TEXTURE_SLOTS == 1
    return tex0.SampleLevel(samp0, uv, 0.0);
#elif NOVA_TEXTURE_SLOTS == 2
    if (slot == 0)
        return tex0.SampleLevel(samp0, uv, 0.0);
    return tex1.SampleLevel(samp1, uv, 0.0);
#else
    if (slot == 0)
        return tex0.SampleLevel(samp0, uv, 0.0);
    if (slot == 1)
        return tex1.SampleLevel(samp1, uv, 0.0);
    if (slot == 2)
        return tex2.SampleLevel(samp2, uv, 0.0);
    return tex3.SampleLevel(samp3, uv, 0.0);
#endif
}

float4 fragmentMain(ParamQuadOutput q) : SV_Target
{
    int slot = int(q.uvSlotShape.z + 0.5);
    float4 src = SampleSourceSlot(slot, q.uvSlotShape.xy);
    float maskVal = noiseMaskTex.SampleLevel(noiseMaskSamp, q.uvSlotShape.xy, 0.0).r;

#ifdef NOVA_PARAM_PAGE
    // Page width=2, height=128 (RGBA32F). Left texel=(flash, dissolve, opacity, style).
    float rowV = (float(q.paramWord) + 0.5) * (1.0 / 128.0);
    float4 row0 = paramPageTex.SampleLevel(paramPageSamp, float2(0.25, rowV), 0.0);
    float flash = row0.x;
    float dissolve = row0.y;
    float opacity = row0.z;
    uint style = uint(row0.w + 0.5);
#else
    uint word = q.paramWord;
    float flash = float(word & 0xFFu) * (1.0 / 255.0);
    float dissolve = float((word >> 8u) & 0xFFu) * (1.0 / 255.0);
    float opacity = float((word >> 16u) & 0xFFu) * (1.0 / 255.0);
    uint style = (word >> 24u) & 0xFFu;
#endif

    float3 rgb = src.rgb * q.color.rgb;
    if (style == 1u)
    {
        float luma = dot(rgb, float3(0.2126, 0.7152, 0.0722));
        rgb = float3(luma, luma, luma);
    }
    rgb = lerp(rgb, materialParams.flashTint.rgb, flash * materialParams.flashTint.a);

    float dissolveCov = 1.0;
    if (dissolve >= 1.0)
    {
        dissolveCov = 0.0;
    }
    else if (dissolve > 0.0)
    {
        const float w = 0.05;
        dissolveCov = smoothstep(dissolve - w, dissolve + w, maskVal);
    }

    float alpha = src.a * q.color.a * opacity * dissolveCov;
    // Output premultiplied color for Premul / Screen pipelines.
    return float4(rgb * alpha, alpha);
}

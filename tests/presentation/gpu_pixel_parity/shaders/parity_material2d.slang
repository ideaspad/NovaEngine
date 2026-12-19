// Shared Slang shader for V02 dual custom materials (48B Instance2D + 4B inline param word).
// Matches engine/runtime_2d/shaders/quad2d_param_page.slang & material.md §2, §4, §5.

[[vk::binding(0, 0)]] Texture2D<float4> tex0 : register(t0, space0);
[[vk::binding(1, 0)]] Texture2D<float4> tex1 : register(t1, space0);
[[vk::binding(2, 0)]] SamplerState samp0 : register(s2, space0);
[[vk::binding(3, 0)]] SamplerState samp1 : register(s3, space0);

struct MatFrameParams
{
    float4 viewport;
    float4 viewportY;
    float4 flashTint; // straight RGBA
};

[[vk::binding(0, 1)]] ConstantBuffer<MatFrameParams> frameParams : register(b0, space1);

struct MatOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float2 uv : TEXCOORD1;
    nointerpolation uint paramWord : TEXCOORD2;
};

#ifdef NOVA_SHADER_HLSL
#define NOVA_VERTEX_ID_SEMANTIC SV_VertexID
#else
#define NOVA_VERTEX_ID_SEMANTIC SV_VulkanVertexID
#endif

MatOutput matVs(
    uint vertexId : NOVA_VERTEX_ID_SEMANTIC,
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

    float3 pt = float3(px, py, 1.0);
    float ndcX = dot(frameParams.viewport.xyz, pt);
    float ndcY = dot(frameParams.viewportY.xyz, pt);

    float u = lerp(uvRect.x, uvRect.z, fx);
    float rawV = lerp(uvRect.y, uvRect.w, fy);
    float v = select(frameParams.viewport.w > 0.5, 1.0 - rawV, rawV);

    MatOutput o;
    o.clip = float4(ndcX, ndcY, 0.5, 1.0);
    o.color = colorNorm;
    o.uv = float2(u, v);
    o.paramWord = paramWordRaw + (packedFlagsRaw & 0u);
    return o;
}

float4 matFs(MatOutput q) : SV_Target
{
    float4 src = tex0.SampleLevel(samp0, q.uv, 0.0);
    float maskVal = tex1.SampleLevel(samp1, q.uv, 0.0).r;

    uint word = q.paramWord;
    float flash = float(word & 0xFFu) * (1.0 / 255.0);
    float dissolve = float((word >> 8u) & 0xFFu) * (1.0 / 255.0);
    float opacity = float((word >> 16u) & 0xFFu) * (1.0 / 255.0);
    uint style = (word >> 24u) & 0xFFu;

    float3 rgb = src.rgb * q.color.rgb;
    if (style == 1u)
    {
        float luma = dot(rgb, float3(0.2126, 0.7152, 0.0722));
        rgb = float3(luma, luma, luma);
    }
    rgb = lerp(rgb, frameParams.flashTint.rgb, flash * frameParams.flashTint.a);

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
    return float4(rgb * alpha, alpha);
}

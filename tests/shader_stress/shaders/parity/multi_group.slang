// Cross-frontend parity Slang shader using all 4 BindGroups (0..3) and 1-texture-2-sampler pairing.
#include "../common/frame_ubo.slang"

struct PassUBO {
    float4 ambientColor;
    float gamma;
    float pad0;
    float2 pixelScale;
};
[[vk::binding(0, 1)]] ConstantBuffer<PassUBO> gPass;

struct MaterialUBO {
    float4 albedoColor;
    float4 uvTransform;
};
[[vk::binding(0, 2)]] ConstantBuffer<MaterialUBO> gMat;
[[vk::binding(1, 2)]] Texture2D<float4> gMainTex;
[[vk::binding(2, 2)]] SamplerState gLinearSmp;
[[vk::binding(3, 2)]] SamplerState gPointSmp;

struct ObjectUBO {
    float4x4 modelMatrix;
    float4 instanceTint;
};
[[vk::binding(0, 3)]] ConstantBuffer<ObjectUBO> gObj;

[shader("vertex")]
BaseVaryings vertexMain(BaseVertex v) {
    BaseVaryings o;
    float4 world = mul(gObj.modelMatrix, float4(v.position, 1.0));
    o.position = mul(gFrame.viewProj, world);
    o.uv = v.uv;
    o.color = v.color * gFrame.tint[1] * gObj.instanceTint;
    return o;
}

[shader("fragment")]
float4 fragmentMain(BaseVaryings v) : SV_Target {
    float2 uv = v.uv * gMat.uvTransform.xy + gMat.uvTransform.zw;
    float4 a = gMainTex.Sample(gLinearSmp, uv);
    float4 b = gMainTex.Sample(gPointSmp, uv + gPass.pixelScale * gFrame.invWidth);
    float4 base = lerp(a, b, 0.5) * gMat.albedoColor * v.color;
    float3 lit = base.rgb * gFrame.exposure + gPass.ambientColor.rgb * gPass.gamma;
    return float4(lit, base.a);
}

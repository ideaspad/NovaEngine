// Intra-stage binding slot collision in Slang: UBO and Texture2D both claim set=1, binding=2.
struct BadSlotUBO {
    float4 tint;
};
[[vk::binding(2, 1)]] ConstantBuffer<BadSlotUBO> gConflictUbo;
[[vk::binding(2, 1)]] Texture2D<float4> gConflictTex;
[[vk::binding(3, 1)]] SamplerState gConflictSmp;

[shader("fragment")]
float4 fragmentMain([[vk::location(0)]] float2 uv : TEXCOORD0) : SV_Target {
    return gConflictTex.Sample(gConflictSmp, uv) * gConflictUbo.tint;
}

[[vk::binding(1, 0)]] Texture2D<float4> badAtlas;
[[vk::binding(1, 0)]] SamplerState badFilter;
[shader("fragment")]
float4 fragmentMain() : SV_Target {
    return badAtlas.Sample(badFilter, float2(0.5, 0.5));
}

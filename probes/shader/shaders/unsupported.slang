[[vk::binding(1, 0)]] Texture2D<float4> atlas;
[[vk::binding(2, 0)]] SamplerState pointFilter;
[shader("fragment")]
float4 fragmentMain() : SV_Target {
    return atlas.GatherRed(pointFilter, float2(0.5, 0.5));
}

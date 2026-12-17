[[vk::binding(0, 2)]] Texture2D<float4> tex;
[[vk::binding(1, 2)]] SamplerState filtering;
[shader("fragment")]
float4 fragmentMain() : SV_Target {
    return tex.GatherRed(filtering, float2(0.25, 0.75));
}

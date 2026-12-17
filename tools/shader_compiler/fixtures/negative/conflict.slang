[[vk::binding(2, 1)]] Texture2D<float4> tex;
[[vk::binding(2, 1)]] SamplerState filtering;
[shader("fragment")]
float4 fragmentMain() : SV_Target {
    return tex.Sample(filtering, float2(0.4, 0.5));
}

#include "frame.slang"
[[vk::binding(0, 2)]] Texture2D<float4> atlas;
[[vk::binding(1, 2)]] SamplerState linearFilter;

[shader("vertex")]
Varyings vertexMain(Vertex v) {
    Varyings o;
    o.position = mul(frame.projection, float4(v.position, 1));
    o.uv = v.uv;
    o.color = frame.tint[1] * v.color;
    return o;
}

[shader("fragment")]
float4 fragmentMain(Varyings v) : SV_Target {
    float4 texel = atlas.Sample(linearFilter, v.uv);
    return shade(texel, v.color);
}

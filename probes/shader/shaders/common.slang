struct Frame {
    float4x4 M;
#ifdef LAYOUT_DRIFT
    float4 padding;
#endif
    float4 tint[2];
};
[[vk::binding(0, 0)]] ConstantBuffer<Frame> frame;
[[vk::binding(1, 0)]] Texture2D<float4> atlas;
[[vk::binding(2, 0)]] SamplerState pointFilter;
[[vk::binding(3, 0)]] SamplerState linearFilter;

struct Vertex {
    [[vk::location(0)]] float4 position : POSITION;
    [[vk::location(1)]] float3 uvMode : TEXCOORD0;
    [[vk::location(2)]] float4 color : COLOR0;
};
struct Varyings {
    float4 position : SV_Position;
    [[vk::location(0)]] float3 uvMode : TEXCOORD0;
    [[vk::location(1)]] float4 color : COLOR0;
};

[shader("vertex")]
Varyings vertexMain(Vertex v) {
    Varyings o;
    o.position = v.position;
    o.uvMode = v.uvMode;
    float4 probe = mul(frame.M, float4(1, 2, 0.5, 1));
    o.color = all(probe == frame.tint[1]) ? v.color : float4(1, 0, 0, 1);
    return o;
}

[shader("fragment")]
float4 fragmentMain(Varyings v) : SV_Target {
    float4 n = atlas.Sample(pointFilter, v.uvMode.xy);
    float4 l = atlas.Sample(linearFilter, v.uvMode.xy);
    if (v.uvMode.z > 0.5) return float4(n.r, l.r, 0, 1);
    return shade(n, l, v.color);
}

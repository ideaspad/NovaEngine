[[vk::binding(0, 0)]] Texture2D<float4> tex0;
[[vk::binding(1, 0)]] SamplerState samp0;

struct MeshOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float2 uv : TEXCOORD1;
};

// Per-vertex stream (2x float4 = 32B GPU upload view of 20B Vertex2D):
//   location 0: (ndcX, ndcY, u, v)
//   location 1: (r, g, b, a) normalized [0..1] (premultiplied alpha for RmlUi)
MeshOutput vertexMain(float4 posUv : TEXCOORD0, float4 color : TEXCOORD1)
{
    MeshOutput o;
    o.clip = float4(posUv.x, posUv.y, 0.5, 1.0);
    o.color = color;
    o.uv = posUv.zw;
    return o;
}

float4 fragmentMain(MeshOutput m) : SV_Target
{
    float4 texel = tex0.SampleLevel(samp0, m.uv, 0.0);
    return m.color * texel;
}

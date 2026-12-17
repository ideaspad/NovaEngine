[[vk::binding(0, 0)]] Texture2D<float4> tex0;
[[vk::binding(1, 0)]] SamplerState samp0;

struct MeshOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float2 uv : TEXCOORD1;
};

// Canonical 20-byte Vertex2D layout (MakeVertex2DVertexLayout, slot 0, per-vertex):
//   location 0: float2 (x, y)               @ offset 0
//   location 1: uint4  (colorRGBA Uint8x4)  @ offset 8
//   location 2: float2 (u, v)               @ offset 12
MeshOutput vertexMain(
    float2 pos : TEXCOORD0,
    uint4 colorU8 : TEXCOORD1,
    float2 uv : TEXCOORD2)
{
    float ndcX = pos.x * (2.0 / 256.0) - 1.0;
    float ndcY = 1.0 - pos.y * (2.0 / 256.0);

    float v = uv.y;
#if defined(FLIP_UV)
    v = 1.0 - v;
#endif

    MeshOutput o;
    o.clip = float4(ndcX, ndcY, 0.5, 1.0);
    o.color = float4(colorU8) * (1.0 / 255.0);
    o.uv = float2(uv.x, v);
    return o;
}

float4 fragmentMain(MeshOutput m) : SV_Target
{
    float4 texel = tex0.SampleLevel(samp0, m.uv, 0.0);
    return m.color * texel;
}

[[vk::binding(0, 0)]] Texture2D<float4> tex0;
[[vk::binding(1, 0)]] SamplerState samp0;

struct ViewportParams
{
    // (2.0 / width, 2.0 / height, flipV [0 or 1], 0.0)
    float4 viewport;
};

[[vk::binding(0, 1)]] ConstantBuffer<ViewportParams> frameParams;

struct MeshOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float2 uv : TEXCOORD1;
};

// Direct 20-byte Batcher2D::Vertex2D vertex layout (slot 0, divisor=0):
//   location 0: float2 (x, y) in viewport pixel coordinates
//   location 1: uint8x4 (colorRGBA) -> uint4 on Vulkan, float4 [0..255] on WebGL2
//   location 2: float2 (u, v)
MeshOutput vertexMain(
    float2 pos : TEXCOORD0,
#ifdef NOVA_WEBGL2
    float4 color255 : TEXCOORD1,
#else
    uint4 color255 : TEXCOORD1,
#endif
    float2 uv : TEXCOORD2)
{
    float ndcX = pos.x * frameParams.viewport.x - 1.0;
    float ndcY = 1.0 - pos.y * frameParams.viewport.y;
    float v = frameParams.viewport.z > 0.5 ? (1.0 - uv.y) : uv.y;

    MeshOutput o;
    o.clip = float4(ndcX, ndcY, 0.5, 1.0);
    o.color = float4(color255) * (1.0 / 255.0);
    o.uv = float2(uv.x, v);
    return o;
}

float4 fragmentMain(MeshOutput m) : SV_Target
{
    float4 texel = tex0.SampleLevel(samp0, m.uv, 0.0);
    return m.color * texel;
}

[[vk::binding(0, 0)]] Texture2D<float4> tex0;
[[vk::binding(1, 0)]] SamplerState samp0;

struct ViewportParams
{
    // Canvas-to-clip affine rows (x, y, translation), with UV orientation in viewport.w.
    float4 viewport;
    float4 viewportY;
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
//   location 1: uint8x4 (colorRGBA) -> uint4 on Vulkan and WebGL2
//   location 2: float2 (u, v)
MeshOutput vertexMain(
    float2 pos : TEXCOORD0,
    uint4 color255 : TEXCOORD1,
    float2 uv : TEXCOORD2)
{
    float3 point = float3(pos, 1.0);
    float ndcX = dot(frameParams.viewport.xyz, point);
    float ndcY = dot(frameParams.viewportY.xyz, point);
    float v = select(frameParams.viewport.w > 0.5, 1.0 - uv.y, uv.y);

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

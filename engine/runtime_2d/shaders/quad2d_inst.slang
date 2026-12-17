[[vk::binding(0, 0)]] Texture2D<float4> tex0;
[[vk::binding(1, 0)]] Texture2D<float4> tex1;
[[vk::binding(2, 0)]] Texture2D<float4> tex2;
[[vk::binding(3, 0)]] Texture2D<float4> tex3;
[[vk::binding(4, 0)]] SamplerState samp0;
[[vk::binding(5, 0)]] SamplerState samp1;
[[vk::binding(6, 0)]] SamplerState samp2;
[[vk::binding(7, 0)]] SamplerState samp3;

struct ViewportParams
{
    // (2.0 / width, 2.0 / height, flipV [0 or 1], 0.0)
    float4 viewport;
};

[[vk::binding(0, 1)]] ConstantBuffer<ViewportParams> frameParams;

struct QuadOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float4 uvSlotShape : TEXCOORD1;
};

// Direct 48-byte Batcher2D::Instance2D vertex layout (slot 0, divisor=1):
//   location 0: float4 (x, y, sx, sy)
//   location 1: float2 (rotation, zDepth)
//   location 2: uint8x4 (colorRGBA) -> uint4 on Vulkan, float4 [0..255] on WebGL2
//   location 3: uint32 (packedFlags) -> uint on Vulkan, float on WebGL2
//   location 4: float4 (u0, v0, u1, v1)
QuadOutput vertexMain(
    uint vertexId : SV_VulkanVertexID,
    float4 posSize : TEXCOORD0,
    float2 rotZ : TEXCOORD1,
#ifdef NOVA_WEBGL2
    float4 color255 : TEXCOORD2,
    float packedFlagsRaw : TEXCOORD3,
#else
    uint4 color255 : TEXCOORD2,
    uint packedFlagsRaw : TEXCOORD3,
#endif
    float4 uvRect : TEXCOORD4)
{
    float fx = (vertexId == 1u || vertexId == 4u || vertexId == 5u) ? 1.0 : 0.0;
    float fy = (vertexId == 2u || vertexId == 3u || vertexId == 5u) ? 1.0 : 0.0;

    float lx = (fx - 0.5) * posSize.z;
    float ly = (fy - 0.5) * posSize.w;

    float c = cos(rotZ.x);
    float s = sin(rotZ.x);
    float px = posSize.x + lx * c - ly * s;
    float py = posSize.y + lx * s + ly * c;

    float ndcX = px * frameParams.viewport.x - 1.0;
    float ndcY = 1.0 - py * frameParams.viewport.y;

    float u = lerp(uvRect.x, uvRect.z, fx);
    float rawV = lerp(uvRect.y, uvRect.w, fy);
    float v = frameParams.viewport.z > 0.5 ? (1.0 - rawV) : rawV;

#ifdef NOVA_WEBGL2
    uint flags = uint(packedFlagsRaw + 0.5);
#else
    uint flags = packedFlagsRaw;
#endif
    float texSlot = float(flags & 0xFu);
    float shapeType = float((flags >> 4u) & 0xFu);

    QuadOutput o;
    o.clip = float4(ndcX, ndcY, 0.5, 1.0);
    o.color = float4(color255) * (1.0 / 255.0);
    o.uvSlotShape = float4(u, v, texSlot, shapeType);
    return o;
}

float4 SampleSlot(int slot, float2 uv)
{
    if (slot == 0)
    {
        return tex0.SampleLevel(samp0, uv, 0.0);
    }
    if (slot == 1)
    {
        return tex1.SampleLevel(samp1, uv, 0.0);
    }
    if (slot == 2)
    {
        return tex2.SampleLevel(samp2, uv, 0.0);
    }
    return tex3.SampleLevel(samp3, uv, 0.0);
}

float4 fragmentMain(QuadOutput q) : SV_Target
{
    int slot = int(q.uvSlotShape.z + 0.5);
    int shape = int(q.uvSlotShape.w + 0.5);
    float4 texel = SampleSlot(slot, q.uvSlotShape.xy);
    if (shape == 1)
    {
        // SDFRect / solid panel
        return q.color;
    }
    if (shape == 2)
    {
        // R8Unorm glyph coverage in texel.r
        return float4(q.color.rgb, q.color.a * texel.r);
    }
    return q.color * texel;
}

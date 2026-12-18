[[vk::binding(0, 0)]] Texture2D<float4> tex0;
[[vk::binding(1, 0)]] Texture2D<float4> tex1;
[[vk::binding(2, 0)]] SamplerState samp0;
[[vk::binding(3, 0)]] SamplerState samp1;

struct QuadOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float4 uvSlotShape : TEXCOORD1;
    float4 sdfLocalHalf : TEXCOORD2;
    float sdfRadius : TEXCOORD3;
};

// Canonical 48-byte Instance2D layout (MakeInstance2DVertexLayout, slot 0, per-instance):
//   location 0: float4 (x, y, sx, sy)         @ offset 0
//   location 1: float2 (rotation, zDepth)     @ offset 16
//   location 2: uint4  (colorRGBA Uint8x4)    @ offset 24
//   location 3: uint   (packedFlags Uint32)   @ offset 28
//   location 4: float4 (u0, v0, u1, v1)       @ offset 32
// Quad corners generated via SV_VertexID (0..5) -> matches Batcher2D::SubmitToDevice Draw(6, count, 0, 0).
QuadOutput vertexMain(
    float4 posSize : TEXCOORD0,
    float2 rotDepth : TEXCOORD1,
    uint4 colorU8 : TEXCOORD2,
    uint packedFlags : TEXCOORD3,
    float4 uvRect : TEXCOORD4,
    uint vertexId : SV_VulkanVertexID)
{
    float fx = (vertexId == 1u || vertexId == 4u || vertexId == 5u) ? 1.0 : 0.0;
    float fy = (vertexId == 2u || vertexId == 3u || vertexId == 5u) ? 1.0 : 0.0;

    float lx = (fx - 0.5) * posSize.z;
    float ly = (fy - 0.5) * posSize.w;

    float c = cos(rotDepth.x);
    float s = sin(rotDepth.x);
    float px = posSize.x + lx * c - ly * s;
    float py = posSize.y + lx * s + ly * c;

    // 256x256 top-left pixel space -> NDC [-1, +1] with +Y up.
    float ndcX = px * (2.0 / 256.0) - 1.0;
    float ndcY = 1.0 - py * (2.0 / 256.0);

    float u = lerp(uvRect.x, uvRect.z, fx);
    float v = lerp(uvRect.y, uvRect.w, fy);

    uint texSlot = packedFlags & 0x0Fu;
    uint shapeType = (packedFlags >> 4u) & 0x0Fu;
    float cornerRadius = float((packedFlags >> 16u) & 0xFFFFu) * (1.0 / 256.0);

    QuadOutput o;
    o.clip = float4(ndcX, ndcY, 0.5, 1.0);
    o.color = float4(colorU8) * (1.0 / 255.0);
    o.uvSlotShape = float4(u, v, float(texSlot), float(shapeType));
    o.sdfLocalHalf = float4(lx, ly, abs(posSize.z) * 0.5, abs(posSize.w) * 0.5);
    o.sdfRadius = cornerRadius;
    return o;
}

float4 fragmentMain(QuadOutput q) : SV_Target
{
    int slot = int(q.uvSlotShape.z + 0.5);
    int shape = int(q.uvSlotShape.w + 0.5);
    float4 texel = (slot == 0)
        ? tex0.SampleLevel(samp0, q.uvSlotShape.xy, 0.0)
        : tex1.SampleLevel(samp1, q.uvSlotShape.xy, 0.0);
    if (shape == 1)
    {
        if (q.sdfRadius > 0.0)
        {
            float2 halfSize = q.sdfLocalHalf.zw;
            float r = min(q.sdfRadius, min(halfSize.x, halfSize.y));
            float2 d = abs(q.sdfLocalHalf.xy) - (halfSize - float2(r, r));
            float dist = length(max(d, float2(0.0, 0.0))) + min(max(d.x, d.y), 0.0) - r;
            float cov = clamp(0.5 - dist, 0.0, 1.0);
            return float4(q.color.rgb, q.color.a * cov);
        }
        return q.color;
    }
    return q.color * texel;
}

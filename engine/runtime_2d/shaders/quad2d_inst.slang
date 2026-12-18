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
    // Canvas-to-clip affine rows (x, y, translation), with UV orientation in viewport.w.
    float4 viewport;
    float4 viewportY;
};

[[vk::binding(0, 1)]] ConstantBuffer<ViewportParams> frameParams;

struct QuadOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float4 uvSlotShape : TEXCOORD1;
    float4 rectParams : TEXCOORD2;
};

// Direct 48-byte Batcher2D::Instance2D vertex layout (slot 0, divisor=1):
//   location 0: float4 (x, y, sx, sy)
//   location 1: float2 (rotation, zDepth)
//   location 2: uint8x4 (colorRGBA) -> uint4 on Vulkan and WebGL2
//   location 3: uint32 (packedFlags) -> uint on Vulkan and WebGL2
//   location 4: float4 (u0, v0, u1, v1)
QuadOutput vertexMain(
    uint vertexId : SV_VulkanVertexID,
    float4 posSize : TEXCOORD0,
    float2 rotZ : TEXCOORD1,
    uint4 color255 : TEXCOORD2,
    uint packedFlagsRaw : TEXCOORD3,
    float4 uvRect : TEXCOORD4)
{
    // Corner coordinates for the six vertices of the two triangles.
    float fx = float((50u >> vertexId) & 1u);
    float fy = float((44u >> vertexId) & 1u);

    float lx = (fx - 0.5) * posSize.z;
    float ly = (fy - 0.5) * posSize.w;

    float c = cos(rotZ.x);
    float s = sin(rotZ.x);
    float px = posSize.x + lx * c - ly * s;
    float py = posSize.y + lx * s + ly * c;

    float3 point = float3(px, py, 1.0);
    float ndcX = dot(frameParams.viewport.xyz, point);
    float ndcY = dot(frameParams.viewportY.xyz, point);

    float u = lerp(uvRect.x, uvRect.z, fx);
    float rawV = lerp(uvRect.y, uvRect.w, fy);
    float v = select(frameParams.viewport.w > 0.5, 1.0 - rawV, rawV);

    uint flags = packedFlagsRaw;
    float texSlot = float(flags & 0xFu);
    // Only SDFRect carries a nonzero 8.8 radius. Extract each field before converting to float.
    float radius = float(flags >> 16u) / 256.0;
    float shapeType = select(radius > 0.0, 1.0, float((flags >> 4u) & 0xFu));

    QuadOutput o;
    o.clip = float4(ndcX, ndcY, 0.5, 1.0);
    o.color = float4(color255) * (1.0 / 255.0);
    o.uvSlotShape = float4(u, v, texSlot, shapeType);
    o.rectParams = float4(abs(posSize.zw) * 0.5, radius, float((flags >> 8u) & 0xFFu));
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
    if (shape == 1)
    {
        // Local-space rounded box, equivalent to EvaluateRoundedRectSdf2D.
        // fwidth converts one screen pixel to local units under rotation and zoom.
        float2 halfSize = q.rectParams.xy;
        float radius = min(q.rectParams.z, min(halfSize.x, halfSize.y));
        if (radius <= 0.0)
            return q.color;
        float2 local = (q.uvSlotShape.xy * 2.0 - 1.0) * halfSize;
        float2 delta = abs(local) - (halfSize - radius);
        // NMax(x, 0) and NMin(x, 0) both choose zero for an unordered x.
        float2 outside = select(delta > 0.0, delta, float2(0.0));
        float inside = max(delta.x, delta.y);
        float dist = length(outside) + select(inside < 0.0, inside, 0.0) - radius;
        float width = fwidth(dist) * 0.5;
        float halfAA = select(width > 0.0001, width, 0.0001);
        int blend = int(q.rectParams.w + 0.5);
        if (blend == 1)
        {
            if (dist > 0.0)
                discard;
            return q.color;
        }
        float coverage = 1.0 - smoothstep(-halfAA, halfAA, dist);
        // PremultipliedAlpha and Multiply already receive premultiplied colors.
        float rgbCoverage = select((blend == 3) | (blend == 4), coverage, 1.0);
        return float4(q.color.rgb * rgbCoverage, q.color.a * coverage);
    }
    float4 texel = SampleSlot(slot, q.uvSlotShape.xy);
    if (shape == 2)
    {
        // R8Unorm glyph coverage in texel.r
        return float4(q.color.rgb, q.color.a * texel.r);
    }
    return q.color * texel;
}

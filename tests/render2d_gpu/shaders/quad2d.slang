[[vk::binding(0, 0)]] Texture2D<float4> tex0;
[[vk::binding(1, 0)]] Texture2D<float4> tex1;
[[vk::binding(2, 0)]] Texture2D<float4> tex2;
[[vk::binding(3, 0)]] Texture2D<float4> tex3;
[[vk::binding(4, 0)]] SamplerState samp0;
[[vk::binding(5, 0)]] SamplerState samp1;
[[vk::binding(6, 0)]] SamplerState samp2;
[[vk::binding(7, 0)]] SamplerState samp3;

struct QuadOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float4 uvSlotShape : TEXCOORD1;
};

// Instance stream (slot 0, per-instance divisor=1, 4x float4 = 64B GPU upload view of 48B Instance2D):
//   location 0: (centerX, centerY, sizeX, sizeY) in pixel coords [0..256]
//   location 1: (rotationRad, zDepth, texSlot, shapeType)
//   location 2: (r, g, b, a) normalized [0..1]
//   location 3: (u0, v0, u1, v1) backend-oriented UV bounds
// Unit quad stream (slot 1, per-vertex divisor=0, 6 vertices):
//   location 4: (fx, fy, 0, 0) in {0, 1}^2
QuadOutput vertexMain(
    float4 posSize : TEXCOORD0,
    float4 rotZSlotShape : TEXCOORD1,
    float4 color : TEXCOORD2,
    float4 uvRect : TEXCOORD3,
    float4 cornerUv : TEXCOORD4)
{
    float fx = cornerUv.x;
    float fy = cornerUv.y;

    float lx = (fx - 0.5) * posSize.z;
    float ly = (fy - 0.5) * posSize.w;

    float c = cos(rotZSlotShape.x);
    float s = sin(rotZSlotShape.x);
    float px = posSize.x + lx * c - ly * s;
    float py = posSize.y + lx * s + ly * c;

    // 256x256 top-left pixel space -> NDC [-1, +1] with +Y up
    float ndcX = px * (2.0 / 256.0) - 1.0;
    float ndcY = 1.0 - py * (2.0 / 256.0);

    float u = lerp(uvRect.x, uvRect.z, fx);
    float v = lerp(uvRect.y, uvRect.w, fy);

    QuadOutput o;
    o.clip = float4(ndcX, ndcY, 0.5, 1.0);
    o.color = color;
    o.uvSlotShape = float4(u, v, rotZSlotShape.z, rotZSlotShape.w);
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
        // SDFRect / solid colored panel (keep texel dependency folded safely so sampler stays active)
        return q.color;
    }
    if (shape == 2)
    {
        // Glyph: R8Unorm coverage in texel.r
        return float4(q.color.rgb, q.color.a * texel.r);
    }
    // Sprite / Particle quad
    return q.color * texel;
}

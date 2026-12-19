// Shared Slang shader for 20B Vertex2D meshes + group opacity + soft-edge rect mask
// (V05 rotated atlas / flipX, V06 sorted semi-transparent sprites, V08 stencil + soft mask,
//  V13 257x129 4-corner + premul group alpha composite, V14 5-pt concave polygon).

[[vk::binding(0, 0)]] Texture2D<float4> tex0 : register(t0, space0);
[[vk::binding(1, 0)]] SamplerState samp0 : register(s1, space0);

struct MeshFrameParams
{
    float4 viewport;        // (2/W, 0, -1, flipV)
    float4 viewportY;       // (0, -2/H, 1, 0) for top-left NDC
    float4 tintScale;       // premul scale (r, g, b, a), e.g. (0.5,0.5,0.5,0.5) for group alpha
    float4 softMaskRect;    // (x0, y0, x1, y1) in top-left pixel coords; active when x1 > x0
    float4 softMaskFeather; // (leftW, rightW, topW, bottomW) in pixels
};

[[vk::binding(0, 1)]] ConstantBuffer<MeshFrameParams> frameParams : register(b0, space1);

struct MeshOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float4 uvPixel : TEXCOORD1;
};

MeshOutput meshVs(
    float2 pos : TEXCOORD0,
    uint4 color255 : TEXCOORD1,
    float2 uv : TEXCOORD2)
{
    float3 pt = float3(pos, 1.0);
    float ndcX = dot(frameParams.viewport.xyz, pt);
    float ndcY = dot(frameParams.viewportY.xyz, pt);
    float v = select(frameParams.viewport.w > 0.5, 1.0 - uv.y, uv.y);

    MeshOutput o;
    o.clip = float4(ndcX, ndcY, 0.5, 1.0);
    o.color = float4(color255) * (1.0 / 255.0);
    o.uvPixel = float4(uv.x, v, pos.x, pos.y);
    return o;
}

float4 meshFs(MeshOutput m) : SV_Target
{
    float4 texel = tex0.SampleLevel(samp0, m.uvPixel.xy, 0.0);
    float4 outColor = m.color * texel * frameParams.tintScale;
    if (frameParams.softMaskRect.z > frameParams.softMaskRect.x)
    {
        float px = m.uvPixel.z;
        float py = m.uvPixel.w;
        float x0 = frameParams.softMaskRect.x;
        float y0 = frameParams.softMaskRect.y;
        float x1 = frameParams.softMaskRect.z;
        float y1 = frameParams.softMaskRect.w;
        float cov = 1.0;
        if (px < x0 || px >= x1 || py < y0 || py >= y1)
        {
            cov = 0.0;
        }
        else
        {
            if (frameParams.softMaskFeather.x > 0.0)
            {
                cov *= saturate((px - x0) / frameParams.softMaskFeather.x);
            }
            if (frameParams.softMaskFeather.y > 0.0)
            {
                cov *= saturate((x1 - px) / frameParams.softMaskFeather.y);
            }
            if (frameParams.softMaskFeather.z > 0.0)
            {
                cov *= saturate((py - y0) / frameParams.softMaskFeather.z);
            }
            if (frameParams.softMaskFeather.w > 0.0)
            {
                cov *= saturate((y1 - py) / frameParams.softMaskFeather.w);
            }
        }
        outColor *= cov;
    }
    return outColor;
}

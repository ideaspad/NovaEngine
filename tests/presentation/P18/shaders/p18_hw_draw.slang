// P18 Live Hardware D3D12 Direct vs Single Indirect draw parity shader (vs_6_0 / ps_6_0).
// Reads compute-written storage buffers via SRV (t0, t1) and renders 65 non-overlapping
// 4x4 colored tiles into a 64x64 RGBA8Unorm render target.

StructuredBuffer<uint> bState : register(t0, space0);
StructuredBuffer<uint> bVisible : register(t1, space0);

struct VsIn {
    float2 pos : TEXCOORD0;
    uint instanceId : SV_InstanceID;
};

struct VsOut {
    float4 clipPos : SV_Position;
    nointerpolation float4 color : COLOR0;
};

[shader("vertex")]
VsOut vertexMain(VsIn input) {
    uint idx = bVisible[input.instanceId];
    uint val = bState[idx];

    uint col = idx % 16u;
    uint row = idx / 16u;
    // Map cell (col, row) of 16x16 grid (each 4x4 pixels in 64x64 RT) to NDC [-1, 1] top-left origin.
    float x0 = -1.0f + (float(col) * 2.0f) / 16.0f;
    float x1 = -1.0f + (float(col + 1u) * 2.0f) / 16.0f;
    float y0 = 1.0f - (float(row) * 2.0f) / 16.0f;
    float y1 = 1.0f - (float(row + 1u) * 2.0f) / 16.0f;

    float ndcX = lerp(x0, x1, input.pos.x);
    float ndcY = lerp(y0, y1, input.pos.y);

    float r = float(val & 0xFFu) / 255.0f;
    float g = float((val >> 8u) & 0xFFu) / 255.0f;
    float b = float(((idx * 37u) + 17u) & 0xFFu) / 255.0f;

    VsOut o;
    o.clipPos = float4(ndcX, ndcY, 0.0f, 1.0f);
    o.color = float4(r, g, b, 1.0f);
    return o;
}

[shader("fragment")]
float4 fragmentMain(VsOut input) : SV_Target0 {
    return input.color;
}

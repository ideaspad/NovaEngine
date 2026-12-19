// P19 / P24 Stateful GPU Compute Particle Render Shaders (Slang 2026.24 compatible).
// Vertex stage genuinely consumes the Compute-written StatePageBuffer (ByteAddressBuffer)
// produced by particle_compute_kernels.slang, supporting BOTH DirectInstanced and
// SingleIndexedIndirect draw paths with zero CPU particle readback or vertex-buffer copy.
// Target profiles: D3D12 (DXIL vs_6_0 / ps_6_0), Vulkan 1.1+ (SPIR-V 1.1), Metal (MSL).
// Excluded on WebGL2 / Android GLES3.

struct ComputeDrawUniforms {
    float2 viewportOrigin;
    float2 viewportSize;
    uint useVisibleIndices;
    uint visibleCountOverride;
    uint pad0;
    uint pad1;
};

[[vk::binding(0, 0)]] ConstantBuffer<ComputeDrawUniforms> uDraw : register(b0, space0);
[[vk::binding(1, 0)]] ByteAddressBuffer bStatePage : register(t1, space0);
[[vk::binding(2, 0)]] StructuredBuffer<uint> bVisibleIndices : register(t2, space0);

// Exact SoA column offsets matching engine/vfx/compute/compute_state_layout.hpp & particle_compute_kernels.slang.
uint DrawPosOffset(uint cap, uint idx)    { return 64u + idx * 8u; }
uint DrawRotAngOffset(uint cap, uint idx) { return 64u + cap * 32u + idx * 8u; }
uint DrawSizeOffset(uint cap, uint idx)   { return 64u + cap * 40u + idx * 8u; }
uint DrawColorOffset(uint cap, uint idx)  { return 64u + cap * 48u + idx * 4u; }

struct ComputeQuadVsIn {
    float2 corner : TEXCOORD0; // [0..1] x [0..1] unit quad
    uint instanceId : SV_InstanceID;
};

struct ComputeQuadVsOut {
    float4 clipPos : SV_Position;
    nointerpolation float4 color : COLOR0;
};

[shader("vertex")]
ComputeQuadVsOut vs_compute_particle(ComputeQuadVsIn input) {
    ComputeQuadVsOut outV;
    uint aliveCount = bStatePage.Load(0u);
    uint cap = bStatePage.Load(4u);
    uint validCount = (uDraw.useVisibleIndices != 0u && uDraw.visibleCountOverride > 0u)
                          ? min(uDraw.visibleCountOverride, min(aliveCount, cap))
                          : min(aliveCount, cap);

    // Direct-instanced empty instances (instanceId >= validCount) and 0-particle drained emitters
    // collapse outside the clip frustum so ZERO fragments are rasterized.
    if (cap == 0u || input.instanceId >= validCount) {
        outV.clipPos = float4(2.0f, 2.0f, 2.0f, 1.0f);
        outV.color = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return outV;
    }

    uint slot = (uDraw.useVisibleIndices != 0u) ? bVisibleIndices[input.instanceId] : input.instanceId;
    if (slot >= cap) {
        outV.clipPos = float4(2.0f, 2.0f, 2.0f, 1.0f);
        outV.color = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return outV;
    }

    float2 center = asfloat(bStatePage.Load2(DrawPosOffset(cap, slot)));
    float2 size = asfloat(bStatePage.Load2(DrawSizeOffset(cap, slot)));
    float2 rotAng = asfloat(bStatePage.Load2(DrawRotAngOffset(cap, slot)));
    uint rgba = bStatePage.Load(DrawColorOffset(cap, slot));

    float2 local = (input.corner - float2(0.5f, 0.5f)) * size;
    float s = sin(rotAng.x);
    float c = cos(rotAng.x);
    float2 rotated = float2(local.x * c - local.y * s, local.x * s + local.y * c);
    float2 worldPos = center + rotated;

    float2 uv = (worldPos - uDraw.viewportOrigin) / max(uDraw.viewportSize, float2(1.0f, 1.0f));
    float ndcX = uv.x * 2.0f - 1.0f;
    float ndcY = 1.0f - uv.y * 2.0f;

    float r = float(rgba & 0xFFu) / 255.0f;
    float g = float((rgba >> 8u) & 0xFFu) / 255.0f;
    float b = float((rgba >> 16u) & 0xFFu) / 255.0f;
    float a = float((rgba >> 24u) & 0xFFu) / 255.0f;

    outV.clipPos = float4(ndcX, ndcY, 0.0f, 1.0f);
    outV.color = float4(r, g, b, a);
    return outV;
}

[shader("fragment")]
float4 ps_compute_particle(ComputeQuadVsOut input) : SV_Target0 {
    return input.color;
}

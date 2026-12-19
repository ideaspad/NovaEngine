// V01 / V07 Live D3D12 End-to-End GPU Graphics Shaders (vs_6_0 / ps_6_0).
// 1. vfxParticleVs / vfxParticlePs:
//    Directly consumes P19 GPU-resident StatePageBuffer (ByteAddressBuffer t0) written by
//    particle_compute_kernels.slang WITHOUT any CPU readback in between, rendering rotated
//    particle quads via ExecuteIndirect (or Direct DrawIndexedInstanced for parity).
// 2. vfxTrailVs / vfxTrailPs:
//    Renders P15/V07 Vertex2D (pos, Unorm8x4 color, uv) trail & ribbon batches including
//    dual-batch 65,535 uint16 index splits with observable UV/color seam continuity.

struct VfxDrawParams {
    float4 bounds;      // (minX, minY, maxX, maxY)
    uint capacity;
    uint minDrawSizePx; // optional minimum half-size clamp in world units * 1000
    uint pad0;
    uint pad1;
};

ConstantBuffer<VfxDrawParams> uDraw : register(b0, space0);
ByteAddressBuffer bStatePage : register(t1, space0);

struct ParticleVsIn {
    float2 localPos : TEXCOORD0;
    uint instanceId : SV_InstanceID;
};

struct ParticleVsOut {
    float4 clipPos : SV_Position;
    nointerpolation float4 color : COLOR0;
};

uint PosOffset(uint cap, uint idx)       { return 64u + idx * 8u; }
uint RotAngOffset(uint cap, uint idx)    { return 64u + cap * 32u + idx * 8u; }
uint SizeOffset(uint cap, uint idx)      { return 64u + cap * 40u + idx * 8u; }
uint ColorOffset(uint cap, uint idx)     { return 64u + cap * 48u + idx * 4u; }

float4 UnpackRgba8(uint packed) {
    return float4(
        float(packed & 0xFFu) / 255.0f,
        float((packed >> 8u) & 0xFFu) / 255.0f,
        float((packed >> 16u) & 0xFFu) / 255.0f,
        float((packed >> 24u) & 0xFFu) / 255.0f);
}

[shader("vertex")]
ParticleVsOut vfxParticleVs(ParticleVsIn input) {
    uint idx = input.instanceId;
    uint aliveCount = bStatePage.Load(0u);
    uint cap = bStatePage.Load(4u);
    if (cap == 0u) {
        cap = uDraw.capacity;
    }

    ParticleVsOut o;
    if (idx >= aliveCount || idx >= cap) {
        o.clipPos = float4(2.0f, 2.0f, 0.0f, 1.0f);
        o.color = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return o;
    }

    float2 center = asfloat(bStatePage.Load2(PosOffset(cap, idx)));
    float2 rotAng = asfloat(bStatePage.Load2(RotAngOffset(cap, idx)));
    float2 sz = asfloat(bStatePage.Load2(SizeOffset(cap, idx)));
    uint packedColor = bStatePage.Load(ColorOffset(cap, idx));

    float minSize = float(uDraw.minDrawSizePx) * 0.001f;
    sz = max(sz, float2(minSize, minSize));

    float c = cos(rotAng.x);
    float s = sin(rotAng.x);
    float2 scaled = input.localPos * sz;
    float2 worldPos = center + float2(scaled.x * c - scaled.y * s, scaled.x * s + scaled.y * c);

    float invW = 1.0f / max(uDraw.bounds.z - uDraw.bounds.x, 1e-6f);
    float invH = 1.0f / max(uDraw.bounds.w - uDraw.bounds.y, 1e-6f);
    float ndcX = ((worldPos.x - uDraw.bounds.x) * invW) * 2.0f - 1.0f;
    float ndcY = 1.0f - ((worldPos.y - uDraw.bounds.y) * invH) * 2.0f;

    o.clipPos = float4(ndcX, ndcY, 0.0f, 1.0f);
    o.color = UnpackRgba8(packedColor);
    return o;
}

[shader("fragment")]
float4 vfxParticlePs(ParticleVsOut input) : SV_Target0 {
    return input.color;
}

// ---- V07 Trail / Ribbon Vertex2D Shaders ----

struct TrailDrawParams {
    float4 bounds; // (minX, minY, maxX, maxY)
    float4 flags;  // (uvIntoBlueChannel, 0, 0, 0)
};

ConstantBuffer<TrailDrawParams> uTrail : register(b0, space0);

struct TrailVsIn {
    float2 pos : TEXCOORD0;
    float4 color : TEXCOORD1;
    float2 uv : TEXCOORD2;
};

struct TrailVsOut {
    float4 clipPos : SV_Position;
    float4 color : COLOR0;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
TrailVsOut vfxTrailVs(TrailVsIn input) {
    float invW = 1.0f / max(uTrail.bounds.z - uTrail.bounds.x, 1e-6f);
    float invH = 1.0f / max(uTrail.bounds.w - uTrail.bounds.y, 1e-6f);
    float ndcX = ((input.pos.x - uTrail.bounds.x) * invW) * 2.0f - 1.0f;
    float ndcY = 1.0f - ((input.pos.y - uTrail.bounds.y) * invH) * 2.0f;

    TrailVsOut o;
    o.clipPos = float4(ndcX, ndcY, 0.0f, 1.0f);
    o.color = input.color;
    o.uv = input.uv;
    return o;
}

[shader("fragment")]
float4 vfxTrailPs(TrailVsOut input) : SV_Target0 {
    if (uTrail.flags.x > 0.5f) {
        // Encode tiled frac(u) into blue channel (0.25..1.0) while preserving interpolated vertex RG!
        float uFrac = frac(input.uv.x);
        return float4(input.color.r, input.color.g, 0.25f + 0.75f * uFrac, 1.0f);
    }
    return float4(input.color.rgb, 1.0f);
}

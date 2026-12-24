// P19 / P24 / Wave 3 Stateful GPU Compute Particle Render Shaders (Slang 2026.24 compatible).
// Vertex stage genuinely consumes the Compute-written StatePageBuffer (ByteAddressBuffer)
// produced by particle_compute_kernels.slang, supporting BOTH DirectInstanced and
// SingleIndexedIndirect draw paths with zero CPU particle readback or vertex-buffer copy.
// Wave 3 parity features (zero-default safe for legacy 32 B P24 callers):
//   - Per-instance dynamic overrides (tintColorRGBA, uniformScale, emissionRateScale, simSpaceFlags/localSpaceOrigin)
//   - Velocity-aligned stretched billboards (lengthScale, speedScale, maxStretch, zero-speed fallback)
//   - Flipbook / atlas UV stepping (cols, rows, frameCount, startFrame, fps or age-normalized, loop or clamp, random start)
// Target profiles: D3D12 (DXIL vs_6_0 / ps_6_0), Vulkan 1.1+ (SPIR-V 1.1), Metal (MSL).
// Excluded on WebGL2 / Android GLES3.

static const uint kComputeDrawFlagTintOverride = 1u << 0u;
static const uint kComputeDrawFlagUniformScale = 1u << 1u;
static const uint kComputeDrawFlagVelocityStretch = 1u << 2u;
static const uint kComputeDrawFlagFlipbook = 1u << 3u;
static const uint kComputeDrawFlagFlipbookLoop = 1u << 4u;
static const uint kComputeDrawFlagFlipbookUseFps = 1u << 5u;
static const uint kComputeDrawFlagFlipbookRandomStart = 1u << 6u;
static const uint kComputeDrawFlagLocalSpace = 1u << 7u;
static const uint kComputeSimSpaceLocal = 1u << 0u;
static const uint kComputeRngChannelFlipbookStart = 17u;

// Exact 96-byte (6 x 16B std140 rows) draw constant buffer.
// First 32 bytes preserve P19/P24 layout bit-for-bit; bytes 32..95 are zero-default safe.
struct ComputeDrawUniforms {
    // Row 0 (0..15)
    float2 viewportOrigin;
    float2 viewportSize;
    // Row 1 (16..31)
    uint useVisibleIndices;
    uint visibleCountOverride;
    uint drawFeatureFlags;       // Legacy P24 pad0 = 0 -> all Wave 3 features disabled
    uint substepLow;             // Legacy P24 pad1 = 0
    // Row 2 (32..47): Per-instance dynamic overrides
    uint tintColorRGBA;          // Packed linear RGBA8 (R in LSB), active when kComputeDrawFlagTintOverride
    float uniformScale;          // Positive size multiplier, active when kComputeDrawFlagUniformScale
    float emissionRateScale;     // Mirrored override scalar (uniform parity with SimUniforms)
    uint simSpaceFlags;          // Bit 0: LocalSpace; mirrors SimUniforms.simSpaceFlags
    // Row 3 (48..63): Local-space origin & velocity stretch parameters
    float2 localSpaceOrigin;     // Added to center when LocalSpace is active
    float stretchLengthScale;    // Base length multiplier along velocity axis (>= 0)
    float stretchSpeedScale;     // Extra length multiplier per unit speed (>= 0)
    // Row 4 (64..79): Stretch clamp, flipbook FPS, stepDt, atlas cols/rows
    float stretchMaxStretch;     // Upper clamp on total stretch factor (0 = unclamped)
    float flipbookFps;           // 0 = age-normalized mode; >0 = FPS mode
    float stepDt;                // Substep duration in seconds
    uint flipbookColsRows;       // [0..15] cols | [16..31] rows
    // Row 5 (80..95): Flipbook frame count / start frame & deterministic RNG seed
    uint flipbookFramesStart;    // [0..15] frameCount | [16..31] startFrame
    uint emitterId;
    uint instanceSeedLow;
    uint instanceSeedHigh;
};

[[vk::binding(0, 0)]] ConstantBuffer<ComputeDrawUniforms> uDraw : register(b0, space0);
[[vk::binding(1, 0)]] ByteAddressBuffer bStatePage : register(t1, space0);
[[vk::binding(2, 0)]] StructuredBuffer<uint> bVisibleIndices : register(t2, space0);
[[vk::binding(3, 0)]] Texture2D<float4> tAtlas : register(t3, space0);
[[vk::binding(4, 0)]] SamplerState sAtlas : register(s0, space0);

// Exact SoA column offsets matching engine/vfx/compute/compute_state_layout.hpp & particle_compute_kernels.slang.
uint DrawPosOffset(uint cap, uint idx)       { return 64u + idx * 8u; }
uint DrawVelOffset(uint cap, uint idx)       { return 64u + cap * 8u + idx * 8u; }
uint DrawLifeExpOffset(uint cap, uint idx)   { return 64u + cap * 16u + idx * 8u; }
uint DrawBirthSeqOffset(uint cap, uint idx)  { return 64u + cap * 24u + idx * 8u; }
uint DrawRotAngOffset(uint cap, uint idx)    { return 64u + cap * 32u + idx * 8u; }
uint DrawSizeOffset(uint cap, uint idx)      { return 64u + cap * 40u + idx * 8u; }
uint DrawColorOffset(uint cap, uint idx)     { return 64u + cap * 48u + idx * 4u; }
uint DrawBirthStepOffset(uint cap, uint idx) { return 64u + cap * 52u + idx * 8u; }

uint ComputeDrawChannelRandomU32(uint seedLo, uint seedHi, uint emitterLo, uint emitterHi,
                                 uint seqLo, uint seqHi, uint channel) {
    uint x = 0x811c9dc5u;
    x = (x ^ seedLo) * 0x01000193u;
    x = (x ^ seedHi) * 0x01000193u;
    x = (x ^ emitterLo) * 0x01000193u;
    x = (x ^ emitterHi) * 0x01000193u;
    x = (x ^ seqLo) * 0x01000193u;
    x = (x ^ seqHi) * 0x01000193u;
    x = (x ^ channel) * 0x01000193u;
    x = (x ^ (x >> 16u)) * 0x7feb352du;
    x = (x ^ (x >> 15u)) * 0x846ca68bu;
    x = x ^ (x >> 16u);
    return x;
}

float4 UnpackComputeRGBA8(uint rgba) {
    float r = float(rgba & 0xFFu) / 255.0f;
    float g = float((rgba >> 8u) & 0xFFu) / 255.0f;
    float b = float((rgba >> 16u) & 0xFFu) / 255.0f;
    float a = float((rgba >> 24u) & 0xFFu) / 255.0f;
    return float4(r, g, b, a);
}

float2 ApplyComputeFlipbookUv(float2 localUv, uint drawFlags, uint birthSeqLo, uint birthSeqHi,
                              float ageSec, float normalizedAge) {
    uint cols = uDraw.flipbookColsRows & 0xFFFFu;
    uint rows = (uDraw.flipbookColsRows >> 16u) & 0xFFFFu;
    if (cols == 0u || rows == 0u || (cols == 1u && rows == 1u)) {
        return localUv;
    }

    uint reqFrames = uDraw.flipbookFramesStart & 0xFFFFu;
    uint startFrame = (uDraw.flipbookFramesStart >> 16u) & 0xFFFFu;
    uint totalCells = cols * rows;
    uint effStart = min(startFrame, totalCells - 1u);
    uint maxAvail = totalCells - effStart;
    uint effFrames = (reqFrames == 0u || reqFrames > maxAvail) ? maxAvail : reqFrames;
    effFrames = max(effFrames, 1u);

    uint rndOffset = 0u;
    if ((drawFlags & kComputeDrawFlagFlipbookRandomStart) != 0u) {
        uint h = ComputeDrawChannelRandomU32(uDraw.instanceSeedLow, uDraw.instanceSeedHigh, uDraw.emitterId, 0u,
                                             birthSeqLo, birthSeqHi, kComputeRngChannelFlipbookStart);
        rndOffset = h % effFrames;
    }

    uint rawFrame = 0u;
    if ((drawFlags & kComputeDrawFlagFlipbookUseFps) != 0u && uDraw.flipbookFps > 0.0f) {
        float rawF = floor(max(ageSec, 0.0f) * uDraw.flipbookFps);
        rawFrame = (rawF > 0.0f) ? uint(rawF) : 0u;
    } else {
        uint idx = uint(floor(clamp(normalizedAge, 0.0f, 1.0f) * float(effFrames)));
        rawFrame = min(idx, effFrames - 1u);
    }

    uint combined = rndOffset + rawFrame;
    uint localFrame = ((drawFlags & kComputeDrawFlagFlipbookLoop) != 0u)
                          ? (combined % effFrames)
                          : min(combined, effFrames - 1u);
    uint cell = effStart + localFrame;
    uint col = cell % cols;
    uint row = cell / cols;

    float2 clampedUv = clamp(localUv, float2(0.0f, 0.0f), float2(1.0f, 1.0f));
    float invCols = 1.0f / float(cols);
    float invRows = 1.0f / float(rows);
    float uMin = float(col) * invCols;
    float vMin = float(row) * invRows;
    float uMax = float(col + 1u) * invCols;
    float vMax = float(row + 1u) * invRows;
    return float2(uMin + (uMax - uMin) * clampedUv.x, vMin + (vMax - vMin) * clampedUv.y);
}

struct ComputeQuadVsIn {
    float2 corner : TEXCOORD0; // [0..1] x [0..1] unit quad
    uint instanceId : SV_InstanceID;
};

struct ComputeQuadVsOut {
    float4 clipPos : SV_Position;
    nointerpolation float4 color : COLOR0;
    float2 uv : TEXCOORD0;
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
        outV.uv = float2(0.0f, 0.0f);
        return outV;
    }

    uint slot = (uDraw.useVisibleIndices != 0u) ? bVisibleIndices[input.instanceId] : input.instanceId;
    if (slot >= cap) {
        outV.clipPos = float4(2.0f, 2.0f, 2.0f, 1.0f);
        outV.color = float4(0.0f, 0.0f, 0.0f, 0.0f);
        outV.uv = float2(0.0f, 0.0f);
        return outV;
    }

    uint drawFlags = uDraw.drawFeatureFlags;

    float2 center = asfloat(bStatePage.Load2(DrawPosOffset(cap, slot)));
    float2 size = asfloat(bStatePage.Load2(DrawSizeOffset(cap, slot)));
    float2 rotAng = asfloat(bStatePage.Load2(DrawRotAngOffset(cap, slot)));
    uint rgba = bStatePage.Load(DrawColorOffset(cap, slot));

    if ((drawFlags & kComputeDrawFlagLocalSpace) != 0u || (uDraw.simSpaceFlags & kComputeSimSpaceLocal) != 0u) {
        center += uDraw.localSpaceOrigin;
    }

    if ((drawFlags & kComputeDrawFlagUniformScale) != 0u && uDraw.uniformScale > 0.0f) {
        size *= uDraw.uniformScale;
    }

    float s = sin(rotAng.x);
    float c = cos(rotAng.x);
    if ((drawFlags & kComputeDrawFlagVelocityStretch) != 0u) {
        float2 vel = asfloat(bStatePage.Load2(DrawVelOffset(cap, slot)));
        float speed = sqrt(max(dot(vel, vel), 0.0f));
        float stretch = uDraw.stretchLengthScale + speed * uDraw.stretchSpeedScale;
        if (uDraw.stretchMaxStretch > 0.0f) {
            stretch = min(stretch, uDraw.stretchMaxStretch);
        }
        stretch = max(stretch, 0.0f);
        size.x *= stretch;
        if (speed > 1e-5f) {
            c = vel.x / speed;
            s = vel.y / speed;
        }
    }

    float2 local = (input.corner - float2(0.5f, 0.5f)) * size;
    float2 rotated = float2(local.x * c - local.y * s, local.x * s + local.y * c);
    float2 worldPos = center + rotated;

    float2 vpUv = (worldPos - uDraw.viewportOrigin) / max(uDraw.viewportSize, float2(1.0f, 1.0f));
    float ndcX = vpUv.x * 2.0f - 1.0f;
    float ndcY = 1.0f - vpUv.y * 2.0f;

    float4 finalColor = UnpackComputeRGBA8(rgba);
    if ((drawFlags & kComputeDrawFlagTintOverride) != 0u) {
        finalColor *= UnpackComputeRGBA8(uDraw.tintColorRGBA);
    }

    float2 quadUv = input.corner;
    if ((drawFlags & kComputeDrawFlagFlipbook) != 0u) {
        float lifetime = asfloat(bStatePage.Load(DrawLifeExpOffset(cap, slot)));
        uint birthStepLo = bStatePage.Load(DrawBirthStepOffset(cap, slot));
        uint2 birthSeq = bStatePage.Load2(DrawBirthSeqOffset(cap, slot));
        uint stepDelta = uDraw.substepLow - birthStepLo;
        float ageSec = float(stepDelta) * max(uDraw.stepDt, 0.0f);
        float normalizedAge = (lifetime > 0.0f) ? clamp(ageSec / lifetime, 0.0f, 1.0f) : 0.0f;
        quadUv = ApplyComputeFlipbookUv(input.corner, drawFlags, birthSeq.x, birthSeq.y, ageSec, normalizedAge);
    }

    outV.clipPos = float4(ndcX, ndcY, 0.0f, 1.0f);
    outV.color = finalColor;
    outV.uv = quadUv;
    return outV;
}

[shader("fragment")]
float4 ps_compute_particle(ComputeQuadVsOut input) : SV_Target0 {
    return input.color;
}

[shader("fragment")]
float4 ps_compute_particle_textured(ComputeQuadVsOut input) : SV_Target0 {
    return input.color * tAtlas.Sample(sAtlas, input.uv);
}

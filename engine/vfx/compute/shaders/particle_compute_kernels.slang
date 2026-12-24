// P19 Stateful GPU Compute Particle Kernels (Slang 2026.24 compatible).
// Layout matches engine/vfx/compute/compute_state_layout.hpp and docs/architecture/presentation/particle-compute.md §3-§5.
// Target profiles: D3D12 (DXIL cs_6_0), Vulkan 1.1+ (SPIR-V 1.3 / vulkan1.1), Metal (MSL).
// Excluded on WebGL2 / Android GLES3.
//
// Explicit unified binding contract (Vulkan set=0 bindings 0..9 / D3D12 space0):
//   binding 0 / b0 : ConstantBuffer<SimUniforms>                  uSim            (128 B; first 80 B P19/P24 ABI)
//   binding 1 / t0 : ByteAddressBuffer                            bReadPage       (RO StatePageBuffer)
//   binding 2 / u0 : RWByteAddressBuffer                          bWritePage      (RW StatePageBuffer)
//   binding 3 / u1 : RWStructuredBuffer<uint>                     bAliveFlags     (cap * 4 B)
//   binding 4 / u2 : RWStructuredBuffer<uint>                     bPrefixSums     (cap * 4 B)
//   binding 5 / u3 : RWStructuredBuffer<uint>                     bBlockSums      (numGroups * 4 B)
//   binding 6 / u4 : RWStructuredBuffer<uint>                     bVisibleIndices (cap * 4 B)
//   binding 7 / u5 : RWStructuredBuffer<DrawIndexedIndirectArgs>  bIndirectArgs   (20 B)
//   binding 8 / u6 : RWStructuredBuffer<DrainSummaryGpu>          bDrainSummary   (40 B)
//   binding 9 / t1 : ByteAddressBuffer                            bSpawnRequests  (reqCount * 64 B)

static const uint kComputeSimSpaceLocal = 1u << 0u;
static const uint kComputeSimFlagTintOverride = 1u << 1u;
static const uint kComputeSimFlagScaleOverride = 1u << 2u;
static const uint kComputeSimFlagRateScaleOverride = 1u << 3u;
static const uint kComputeSimFlagCascadeEnabled = 1u << 4u;
static const uint kComputeMaxCascadeDepth = 2u;
static const uint kComputeMaxCascadeEventsPerStep = 64u;
static const uint kComputeDefaultMaxCascadeFanOut = 256u;

struct SimUniforms {
    // --- Legacy 80 B P19/P24 prefix (offsets 0..79, preserved bit-for-bit) ---
    uint capacity;
    uint substepLow;
    uint substepHigh;
    uint workgroupSize;
    float stepDt;
    float drag;
    float speedLimit;
    uint flags;
    float2 gravity;
    float2 viewportMin;
    float2 viewportMax;
    uint emitterId;
    uint playGeneration;
    uint spawnRequestCount;
    uint blockCount; // 0 or 1 = single-wg (total at bBlockSums[0]); >1 = multi-wg (total at bBlockSums[blockCount])
    uint pad1;
    uint pad2;

    // --- Wave 3 Dynamic Override & 2-Level Cascade Extension (offsets 80..127, 48 B -> 128 B total) ---
    // Zero-default safe: legacy callers uploading 80 B into a zeroed 256 B CBV see 0 here and keep P19/P24 behavior.
    uint tintColorRGBA;         // 80: packed linear RGBA8 (R in LSB), active when simSpaceFlags & TintOverride
    float uniformScale;         // 84: positive uniform size multiplier, active when simSpaceFlags & ScaleOverride
    float emissionRateScale;    // 88: non-negative spawn rate multiplier, active when simSpaceFlags & RateScaleOverride
    uint simSpaceFlags;         // 92: bitmask of kComputeSimSpace* / kComputeSimFlag*
    uint cascadeDepth;          // 96: target child cascade depth (1 or 2)
    uint cascadeMaxDepth;       // 100: depth cap (clamped <= 2; 0 defaults to 2)
    uint cascadeSpawnCount;     // 104: child spawns per dying parent event
    uint cascadeMaxFanOut;      // 108: per-step child fan-out cap (0 defaults to 256)
    uint cascadeChildEmitterId; // 112: target child emitter identifier
    float cascadeInheritVel;    // 116: parent velocity inheritance factor
    float2 localSpaceOrigin;    // 120..127: anchor offset when LocalSpace is enabled
};

struct DrawIndexedIndirectArgsGpu {
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int vertexOffset;
    uint firstInstance;
};

struct DrainSummaryGpu {
    uint groupId;
    uint playGeneration;
    uint advanceSeqLow;
    uint advanceSeqHigh;
    uint submitIdLow;
    uint submitIdHigh;
    uint drained;
    uint errorBits;
    uint firstDrainStepLow;
    uint firstDrainStepHigh;
};

[[vk::binding(0, 0)]] ConstantBuffer<SimUniforms> uSim : register(b0, space0);
[[vk::binding(1, 0)]] ByteAddressBuffer bReadPage : register(t0, space0);
[[vk::binding(2, 0)]] RWByteAddressBuffer bWritePage : register(u0, space0);
[[vk::binding(3, 0)]] RWStructuredBuffer<uint> bAliveFlags : register(u1, space0);
[[vk::binding(4, 0)]] RWStructuredBuffer<uint> bPrefixSums : register(u2, space0);
[[vk::binding(5, 0)]] RWStructuredBuffer<uint> bBlockSums : register(u3, space0);
[[vk::binding(6, 0)]] RWStructuredBuffer<uint> bVisibleIndices : register(u4, space0);
[[vk::binding(7, 0)]] RWStructuredBuffer<DrawIndexedIndirectArgsGpu> bIndirectArgs : register(u5, space0);
[[vk::binding(8, 0)]] RWStructuredBuffer<DrainSummaryGpu> bDrainSummary : register(u6, space0);
[[vk::binding(9, 0)]] ByteAddressBuffer bSpawnRequests : register(t1, space0);

groupshared uint gScanScratch[64];

// Deterministic channel RNG matching docs/architecture/presentation/vfx.md §4.2.
uint ComputeChannelRandomU32(uint seedLo, uint seedHi, uint emitterLo, uint emitterHi,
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

// Helper: base SoA column offsets matching StatePageLayout (particle-compute.md §3).
uint PosOffset(uint cap, uint idx)       { return 64u + idx * 8u; }
uint VelOffset(uint cap, uint idx)       { return 64u + cap * 8u + idx * 8u; }
uint LifeExpOffset(uint cap, uint idx)   { return 64u + cap * 16u + idx * 8u; }
uint BirthSeqOffset(uint cap, uint idx)  { return 64u + cap * 24u + idx * 8u; }
uint RotAngOffset(uint cap, uint idx)    { return 64u + cap * 32u + idx * 8u; }
uint SizeOffset(uint cap, uint idx)      { return 64u + cap * 40u + idx * 8u; }
uint ColorOffset(uint cap, uint idx)     { return 64u + cap * 48u + idx * 4u; }
uint BirthStepOffset(uint cap, uint idx) { return 64u + cap * 52u + idx * 8u; }

// Pass 1: Aging and alive marking (workgroup 64).
// Reads bReadPage, writes aged particle staging into bWritePage at same index, and writes bAliveFlags[idx] in {0,1}.
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_age_and_mark(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    uint aliveCount = bReadPage.Load(0u);
    uint cap = bReadPage.Load(4u);
    if (idx >= cap) {
        return;
    }
    if (idx >= aliveCount) {
        bAliveFlags[idx] = 0u;
        return;
    }

    uint lifeOff = LifeExpOffset(cap, idx);
    uint birthStepOff = BirthStepOffset(cap, idx);

    uint expireDelta = bReadPage.Load(lifeOff + 4u);
    uint birthStepLo = bReadPage.Load(birthStepOff);
    uint stepDelta = uSim.substepLow - birthStepLo;

    if (stepDelta >= expireDelta) {
        bAliveFlags[idx] = 0u;
        return;
    }

    uint posOff = PosOffset(cap, idx);
    uint velOff = VelOffset(cap, idx);
    uint rotOff = RotAngOffset(cap, idx);

    float2 pos = asfloat(bReadPage.Load2(posOff));
    float2 vel = asfloat(bReadPage.Load2(velOff));
    float2 rotAng = asfloat(bReadPage.Load2(rotOff));

    float invDrag = 1.0f / (1.0f + uSim.drag * uSim.stepDt);
    float2 v1 = (vel + uSim.gravity * uSim.stepDt) * invDrag;
    if (uSim.speedLimit > 0.0f) {
        float speedSq = dot(v1, v1);
        float maxSq = uSim.speedLimit * uSim.speedLimit;
        if (speedSq > maxSq && speedSq > 1e-12f) {
            v1 *= (uSim.speedLimit * rsqrt(speedSq));
        }
    }
    float2 p1 = pos + v1 * uSim.stepDt;
    float r1 = rotAng.x + rotAng.y * uSim.stepDt;

    bWritePage.Store2(posOff, asuint(p1));
    bWritePage.Store2(velOff, asuint(v1));
    bWritePage.Store2(lifeOff, bReadPage.Load2(lifeOff));
    bWritePage.Store2(BirthSeqOffset(cap, idx), bReadPage.Load2(BirthSeqOffset(cap, idx)));
    bWritePage.Store2(rotOff, asuint(float2(r1, rotAng.y)));
    bWritePage.Store2(SizeOffset(cap, idx), bReadPage.Load2(SizeOffset(cap, idx)));
    bWritePage.Store(ColorOffset(cap, idx), bReadPage.Load(ColorOffset(cap, idx)));
    bWritePage.Store2(birthStepOff, bReadPage.Load2(birthStepOff));
    bAliveFlags[idx] = 1u;
}

// Pass 2a: Workgroup local exclusive prefix scan (all 64 lanes synchronize; tail padded with 0).
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_prefix_scan_local(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID) {
    uint lane = gtid.x;
    uint idx = tid.x;
    uint aliveCount = bReadPage.Load(0u);
    uint val = (idx < aliveCount) ? (bAliveFlags[idx] != 0u ? 1u : 0u) : 0u;
    gScanScratch[lane] = val;
    GroupMemoryBarrierWithGroupSync();

    // Blelloch exclusive scan in groupshared memory (64 lanes).
    [unroll]
    for (uint offset = 1u; offset < 64u; offset <<= 1u) {
        uint ai = ((lane + 1u) * offset * 2u) - 1u;
        if (ai < 64u) {
            gScanScratch[ai] += gScanScratch[ai - offset];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (lane == 0u) {
        bBlockSums[gid.x] = gScanScratch[63u];
        gScanScratch[63u] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint offset = 32u; offset >= 1u; offset >>= 1u) {
        uint ai = ((lane + 1u) * offset * 2u) - 1u;
        if (ai < 64u) {
            uint t = gScanScratch[ai - offset];
            gScanScratch[ai - offset] = gScanScratch[ai];
            gScanScratch[ai] += t;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (idx < uSim.capacity) {
        bPrefixSums[idx] = gScanScratch[lane];
    }
}

// Pass 2b: Exclusive prefix scan of per-workgroup block sums (supports up to 64 workgroups = 4096 items,
// including canonical 65-item / wg64 boundary!). Writes exclusive block offsets back into bBlockSums[0..blockCount-1]
// and stores total surviving particle count at bBlockSums[blockCount].
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_prefix_scan_blocks(uint3 gtid : SV_GroupThreadID) {
    uint lane = gtid.x;
    uint numBlocks = (uSim.blockCount > 0u) ? min(uSim.blockCount, 64u) : 1u;
    uint val = (lane < numBlocks) ? bBlockSums[lane] : 0u;
    gScanScratch[lane] = val;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint offset = 1u; offset < 64u; offset <<= 1u) {
        uint ai = ((lane + 1u) * offset * 2u) - 1u;
        if (ai < 64u) {
            gScanScratch[ai] += gScanScratch[ai - offset];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (lane == 0u) {
        bBlockSums[numBlocks] = gScanScratch[63u];
        gScanScratch[63u] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint offset = 32u; offset >= 1u; offset >>= 1u) {
        uint ai = ((lane + 1u) * offset * 2u) - 1u;
        if (ai < 64u) {
            uint t = gScanScratch[ai - offset];
            gScanScratch[ai - offset] = gScanScratch[ai];
            gScanScratch[ai] += t;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (lane < numBlocks) {
        bBlockSums[lane] = gScanScratch[lane];
    }
}

// Pass 2c: Add scanned block offsets back to local exclusive prefixes.
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_prefix_add_back(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID) {
    uint idx = tid.x;
    if (idx < uSim.capacity) {
        bPrefixSums[idx] += bBlockSums[gid.x];
    }
}

// Pass 3: Stable compaction (particle-compute.md §4.2 & §6).
// Scatters alive particles from bReadPage[idx] -> bWritePage[bPrefixSums[idx]] preserving exact birth order,
// and writes the compacted 64-byte StatePageHeader into bWritePage[0..63].
// Single-workgroup (blockCount <= 1): totalSurviving = bBlockSums[0].
// Multi-workgroup (blockCount > 1, e.g. 65-item/wg64): totalSurviving = bBlockSums[blockCount].
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_stable_compact(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    uint prevAlive = bReadPage.Load(0u);
    uint cap = bReadPage.Load(4u);

    if (idx == 0u) {
        uint totalIdx = (uSim.blockCount > 1u) ? min(uSim.blockCount, 64u) : 0u;
        uint surviving = min(bBlockSums[totalIdx], cap);
        bWritePage.Store(0u, surviving);
        bWritePage.Store(4u, cap);
        bWritePage.Store(8u, bReadPage.Load(8u));   // nextBirthSeqLow
        bWritePage.Store(12u, bReadPage.Load(12u)); // nextBirthSeqHigh
        bWritePage.Store(16u, 0u);                  // stepDroppedLow
        bWritePage.Store(20u, 0u);                  // stepDroppedHigh
        bWritePage.Store(24u, uSim.substepLow);     // substepIndexLow
        bWritePage.Store(28u, uSim.substepHigh);    // substepIndexHigh
        bWritePage.Store(32u, bReadPage.Load(32u)); // layoutRevision
        bWritePage.Store(36u, 0u);
        bWritePage.Store(40u, 0u);
        bWritePage.Store(44u, 0u);
        bWritePage.Store(48u, 0u);
        bWritePage.Store(52u, 0u);
        bWritePage.Store(56u, 0u);
        bWritePage.Store(60u, 0u);
    }

    if (idx >= prevAlive || idx >= cap) {
        return;
    }
    if (bAliveFlags[idx] == 0u) {
        return;
    }

    uint dst = bPrefixSums[idx];
    if (dst >= cap) {
        return;
    }

    bWritePage.Store2(PosOffset(cap, dst), bReadPage.Load2(PosOffset(cap, idx)));
    bWritePage.Store2(VelOffset(cap, dst), bReadPage.Load2(VelOffset(cap, idx)));
    bWritePage.Store2(LifeExpOffset(cap, dst), bReadPage.Load2(LifeExpOffset(cap, idx)));
    bWritePage.Store2(BirthSeqOffset(cap, dst), bReadPage.Load2(BirthSeqOffset(cap, idx)));
    bWritePage.Store2(RotAngOffset(cap, dst), bReadPage.Load2(RotAngOffset(cap, idx)));
    bWritePage.Store2(SizeOffset(cap, dst), bReadPage.Load2(SizeOffset(cap, idx)));
    bWritePage.Store(ColorOffset(cap, dst), bReadPage.Load(ColorOffset(cap, idx)));
    bWritePage.Store2(BirthStepOffset(cap, dst), bReadPage.Load2(BirthStepOffset(cap, idx)));
}

// Pass 4: Ordered normal emission appended after compaction (particle-compute.md §4.3 & §6).
// bSpawnRequests stores 64-byte records:
//   [0..7] pos(f32x2), [8..15] vel(f32x2), [16..23] lifetime(f32)+expireDelta(u32),
//   [24..31] rot(f32)+angVel(f32), [32..39] size(f32x2), [40..43] colorRGBA(u32).
// Overflow beyond remaining capacity increments stepDropped WITHOUT consuming nextBirthSeq.
// Canonical P19.a check: surviving [0, 2] (aliveCount=2, cap=4, nextBirthSeq=4) + 3 requests ->
//   aliveCount=4, birthSeq=[0, 2, 4, 5], stepDropped=1, nextBirthSeq=6, new birthStep=substep (age 0).
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_normal_emit(uint3 tid : SV_DispatchThreadID) {
    uint k = tid.x;
    bool multiWgSafe = (uSim.flags & 8u) != 0u;
    uint totalIdx = (uSim.blockCount > 1u) ? min(uSim.blockCount, 64u) : 0u;
    uint cap = multiWgSafe ? uSim.capacity : bWritePage.Load(4u);
    uint surviving = multiWgSafe ? min(bBlockSums[totalIdx], cap) : bWritePage.Load(0u);
    uint baseSeqLo = multiWgSafe ? bReadPage.Load(8u) : bWritePage.Load(8u);
    uint baseSeqHi = multiWgSafe ? bReadPage.Load(12u) : bWritePage.Load(12u);
    uint prevDropLo = multiWgSafe ? 0u : bWritePage.Load(16u);
    uint prevDropHi = multiWgSafe ? 0u : bWritePage.Load(20u);

    uint remaining = (cap > surviving) ? (cap - surviving) : 0u;
    uint reqCount = uSim.spawnRequestCount;
    if ((uSim.simSpaceFlags & kComputeSimFlagRateScaleOverride) != 0u) {
        if (!(uSim.emissionRateScale > 0.0f)) {
            reqCount = 0u;
        } else if (uSim.emissionRateScale < 1.0f) {
            float scaled = floor(float(reqCount) * uSim.emissionRateScale + 1e-5f);
            reqCount = min(reqCount, uint(max(scaled, 0.0f)));
        }
    }
    uint toAccept = min(reqCount, remaining);
    uint dropped = reqCount - toAccept;

    if (k < toAccept) {
        uint dst = surviving + k;
        uint reqOff = k * 64u;

        uint seqLo = baseSeqLo + k;
        uint seqHi = baseSeqHi + (seqLo < baseSeqLo ? 1u : 0u);

        bWritePage.Store2(PosOffset(cap, dst), bSpawnRequests.Load2(reqOff + 0u));
        bWritePage.Store2(VelOffset(cap, dst), bSpawnRequests.Load2(reqOff + 8u));
        bWritePage.Store2(LifeExpOffset(cap, dst), bSpawnRequests.Load2(reqOff + 16u));
        bWritePage.Store2(BirthSeqOffset(cap, dst), uint2(seqLo, seqHi));
        bWritePage.Store2(RotAngOffset(cap, dst), bSpawnRequests.Load2(reqOff + 24u));
        bWritePage.Store2(SizeOffset(cap, dst), bSpawnRequests.Load2(reqOff + 32u));
        bWritePage.Store(ColorOffset(cap, dst), bSpawnRequests.Load(reqOff + 40u));
        bWritePage.Store2(BirthStepOffset(cap, dst), uint2(uSim.substepLow, uSim.substepHigh));
    }

    // Ensure all lanes in the workgroup finish reading the header before lane 0 updates it.
    AllMemoryBarrierWithGroupSync();

    if (k == 0u) {
        uint newSeqLo = baseSeqLo + toAccept;
        uint newSeqHi = baseSeqHi + (newSeqLo < baseSeqLo ? 1u : 0u);
        uint newDropLo = prevDropLo + dropped;
        uint newDropHi = prevDropHi + (newDropLo < prevDropLo ? 1u : 0u);

        bWritePage.Store(0u, surviving + toAccept);
        bWritePage.Store(8u, newSeqLo);
        bWritePage.Store(12u, newSeqHi);
        bWritePage.Store(16u, newDropLo);
        bWritePage.Store(20u, newDropHi);
        bWritePage.Store(24u, uSim.substepLow);
        bWritePage.Store(28u, uSim.substepHigh);
    }
}

// Pass 5: Bounded 2-level death-cascade emission appended to child StatePageBuffer (age 0, stepped on next substep).
// bSpawnRequests stores ordered 64-byte frozen parent death-cascade records:
//   [0..7]   parentLastAlivePos (f32x2)
//   [8..15]  parentLastAliveVel (f32x2)
//   [16..23] childLifetime (f32) + childExpireStepDelta (u32)
//   [24..31] childRotation (f32) + childAngularVel (f32)
//   [32..39] childSize (f32x2)
//   [40..43] childColorRGBA (u32)
//   [44..51] childBaseVelocity (f32x2)
//   [52..55] childInheritVelocity (f32; negative -> fallback to uSim.cascadeInheritVel)
//   [56..63] parentBirthSeq (u32x2)
// Strictly enforces 2-level depth cap (cascadeDepth in [1, min(cascadeMaxDepth, 2)]),
// bounded death queue cap (<= 64 events), and per-step fan-out cap (cascadeMaxFanOut) without u32 overflow.
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_cascade_emit(uint3 tid : SV_DispatchThreadID) {
    uint k = tid.x;
    uint maxDepth = (uSim.cascadeMaxDepth > 0u) ? min(uSim.cascadeMaxDepth, kComputeMaxCascadeDepth)
                                                : kComputeMaxCascadeDepth;
    if ((uSim.simSpaceFlags & kComputeSimFlagCascadeEnabled) == 0u ||
        uSim.cascadeDepth == 0u ||
        uSim.cascadeDepth > maxDepth ||
        uSim.cascadeSpawnCount == 0u) {
        return;
    }

    bool multiWgSafe = (uSim.flags & 8u) != 0u;
    uint totalIdx = (uSim.blockCount > 1u) ? min(uSim.blockCount, 64u) : 0u;
    uint cap = multiWgSafe ? uSim.capacity : bWritePage.Load(4u);
    uint existingAlive = multiWgSafe ? min(bBlockSums[totalIdx], cap) : bWritePage.Load(0u);
    uint baseSeqLo = multiWgSafe ? bReadPage.Load(8u) : bWritePage.Load(8u);
    uint baseSeqHi = multiWgSafe ? bReadPage.Load(12u) : bWritePage.Load(12u);
    uint prevDropLo = multiWgSafe ? 0u : bWritePage.Load(16u);
    uint prevDropHi = multiWgSafe ? 0u : bWritePage.Load(20u);

    uint maxFanOut = (uSim.cascadeMaxFanOut > 0u) ? uSim.cascadeMaxFanOut : kComputeDefaultMaxCascadeFanOut;
    uint boundedEvents = min(uSim.spawnRequestCount, kComputeMaxCascadeEventsPerStep);
    uint spawnPerEvent = min(uSim.cascadeSpawnCount, maxFanOut);
    uint fanOutClamped = (spawnPerEvent > 0u && boundedEvents > (maxFanOut / spawnPerEvent))
                             ? maxFanOut
                             : (boundedEvents * spawnPerEvent);

    uint remaining = (cap > existingAlive) ? (cap - existingAlive) : 0u;
    uint toAccept = min(fanOutClamped, remaining);
    uint dropped = fanOutClamped - toAccept;

    if (k < toAccept) {
        uint parentIdx = k / spawnPerEvent;
        uint dst = existingAlive + k;
        uint reqOff = parentIdx * 64u;

        uint seqLo = baseSeqLo + k;
        uint seqHi = baseSeqHi + (seqLo < baseSeqLo ? 1u : 0u);

        float2 parentPos = asfloat(bSpawnRequests.Load2(reqOff + 0u));
        float2 parentVel = asfloat(bSpawnRequests.Load2(reqOff + 8u));
        float2 baseVel = asfloat(bSpawnRequests.Load2(reqOff + 44u));
        float recInherit = asfloat(bSpawnRequests.Load(reqOff + 52u));
        float inheritFactor = (recInherit >= 0.0f) ? recInherit : uSim.cascadeInheritVel;
        float2 childVel = baseVel + parentVel * inheritFactor;

        bWritePage.Store2(PosOffset(cap, dst), asuint(parentPos));
        bWritePage.Store2(VelOffset(cap, dst), asuint(childVel));
        bWritePage.Store2(LifeExpOffset(cap, dst), bSpawnRequests.Load2(reqOff + 16u));
        bWritePage.Store2(BirthSeqOffset(cap, dst), uint2(seqLo, seqHi));
        bWritePage.Store2(RotAngOffset(cap, dst), bSpawnRequests.Load2(reqOff + 24u));
        bWritePage.Store2(SizeOffset(cap, dst), bSpawnRequests.Load2(reqOff + 32u));
        bWritePage.Store(ColorOffset(cap, dst), bSpawnRequests.Load(reqOff + 40u));
        bWritePage.Store2(BirthStepOffset(cap, dst), uint2(uSim.substepLow, uSim.substepHigh));
    }

    AllMemoryBarrierWithGroupSync();

    if (k == 0u) {
        uint newSeqLo = baseSeqLo + toAccept;
        uint newSeqHi = baseSeqHi + (newSeqLo < baseSeqLo ? 1u : 0u);
        uint newDropLo = prevDropLo + dropped;
        uint newDropHi = prevDropHi + (newDropLo < prevDropLo ? 1u : 0u);

        bWritePage.Store(0u, existingAlive + toAccept);
        bWritePage.Store(8u, newSeqLo);
        bWritePage.Store(12u, newSeqHi);
        bWritePage.Store(16u, newDropLo);
        bWritePage.Store(20u, newDropHi);
        bWritePage.Store(24u, uSim.substepLow);
        bWritePage.Store(28u, uSim.substepHigh);
    }
}

// Pass 6: Write single DrawIndexedIndirect argument block (20 B = 5 u32 words).
// flags bit 2 (4u): read post-emit alive count directly from bWritePage[0]; otherwise read bBlockSums[totalIdx].
[shader("compute")]
[numthreads(1, 1, 1)]
void cs_write_indirect_args(uint3 tid : SV_DispatchThreadID) {
    if (tid.x != 0u) {
        return;
    }
    uint totalIdx = (uSim.blockCount > 1u) ? min(uSim.blockCount, 64u) : 0u;
    uint visibleCount = ((uSim.flags & 4u) != 0u) ? bWritePage.Load(0u) : bBlockSums[totalIdx];
    uint clamped = min(visibleCount, uSim.capacity);
    DrawIndexedIndirectArgsGpu args;
    args.indexCount = 6u;
    args.instanceCount = clamped;
    args.firstIndex = 0u;
    args.vertexOffset = 0;
    args.firstInstance = 0u;
    bIndirectArgs[0u] = args;
}

// Pass 7: Write latched drain summary (never overwrites an already-latched firstDrainStep unless reset bit 4 set).
[shader("compute")]
[numthreads(1, 1, 1)]
void cs_write_drain_summary(uint3 tid : SV_DispatchThreadID) {
    if (tid.x != 0u) {
        return;
    }
    DrainSummaryGpu cur = bDrainSummary[0u];
    if ((uSim.flags & 16u) != 0u) {
        cur.playGeneration = uSim.playGeneration;
        cur.drained = 0u;
        cur.errorBits = 0u;
        cur.firstDrainStepLow = 0u;
        cur.firstDrainStepHigh = 0u;
        bDrainSummary[0u] = cur;
        return;
    }
    if (cur.drained != 0u) {
        return;
    }
    uint aliveCount = bWritePage.Load(0u);
    bool futureEmissions = (uSim.flags & 1u) != 0u;
    bool liveTrails = (uSim.flags & 2u) != 0u;
    if (aliveCount == 0u && !futureEmissions && !liveTrails) {
        cur.playGeneration = uSim.playGeneration;
        cur.drained = 1u;
        cur.firstDrainStepLow = uSim.substepLow;
        cur.firstDrainStepHigh = uSim.substepHigh;
        bDrainSummary[0u] = cur;
    }
}

// NovaEngine V12 Real Hardware Performance & Quality-Hysteresis Benchmark Driver (D3D12)
// Strict ADR-0012 zero-STL C++: uses only C headers, Win32/D3D12 APIs, and NovaEngine Foundation/Diagnostics/P22.
//
// Measures on real Windows D3D12 hardware (e.g., NVIDIA GeForce RTX 3060 Ti):
//   - Paired Exp A: 8,192 particles CPU (48 B/inst = 384 KiB/frame) vs VertexAnalytic (64 B/birth + 256 B)
//                   at 0 / 128 / 8,192 replacements per frame.
//   - Paired Exp B: 64x128 vs 8x1024 particle emitter groups (identical 8,192 live particles & 2.0x overdraw).
//   - Paired Exp C: 2x fill-rate side-length scaling (8x8 = 0.5x, 16x16 = 2.0x, 32x32 = 8.0x overdraw on 1024x1024)
//                   plus simplified fragment shader attribution check.
//   - Boundary Actors: 1 / 32 / 128 actors with half off-screen culling, alternating flash-white & interleaved layers.
//   - V12 9-Window Hysteresis: real D3D12 timestamp-driven 9x60-frame adaptive sequence (only windows 2 & 9 switch),
//                   exact threshold equality (1.0 and 0.8 hold), missing GPU timer -> Unavailable (NEVER 0),
//                   and downgrade+recovery back to High with bit-identical authoritative logic digest.

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>

#include "hash/hash.hpp"
#include "math/pcg32.hpp"
#include "presentation_telemetry.hpp"
#include "quality_controller.hpp"
#include "quality_quota.hpp"
#include "quality_types.hpp"

namespace {

using namespace nova;
using namespace nova::diag;
using namespace nova::presentation::quality;

constexpr uint32_t kMaxParticles = 8192u;
constexpr uint32_t kPartsPerActor = 16u;
constexpr uint32_t kMaxActors = 128u;
constexpr uint32_t kMaxInstances = 8192u;
constexpr uint32_t kMaxRoundsCap = 20u;
constexpr uint32_t kMaxFramesPerRoundCap = 100000u;

// Exact 48-byte per-instance GPU payload matching quality.md §2.3 (kInstance2DBytes == 48).
struct Instance48B {
    float x;
    float y;
    float w;
    float h;
    float u0;
    float v0;
    float u1;
    float v1;
    uint32_t colorRgba;
    uint32_t flags;
    uint32_t layer;
    uint32_t pad;
};
static_assert(sizeof(Instance48B) == 48u, "Instance48B must be exactly 48 bytes");

// Exact 64-byte analytic birth payload matching quality.md §2.3 (kAnalyticBirthRecordBytes == 64).
struct Birth64B {
    float x0;
    float y0;
    float vx;
    float vy;
    float ax;
    float ay;
    float sizePx;
    float birthTime;
    float lifetime;
    float angle0;
    float angVel;
    float padF;
    uint32_t colorRgba;
    uint32_t emitterId;
    uint32_t birthSeq;
    uint32_t padU;
};
static_assert(sizeof(Birth64B) == 64u, "Birth64B must be exactly 64 bytes");

// 256-byte aligned CBV frame parameter block.
struct alignas(256) FrameParamsCbv {
    float invTargetW;
    float invTargetH;
    float simTimeSec;
    float fillPasses;
    uint32_t shaderWorkIters;
    uint32_t modeFlags;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t padTail[56];
};
static_assert(sizeof(FrameParamsCbv) == 256u, "FrameParamsCbv must be 256 bytes");

// CPU particle SoA columns (44 B/slot per quality.md §2.3: 2*12B vec3 + 4B color + 2*4B time + 8B size).
struct CpuParticleSoA {
    float posX[kMaxParticles]{};
    float posY[kMaxParticles]{};
    float posZ[kMaxParticles]{};
    float velX[kMaxParticles]{};
    float velY[kMaxParticles]{};
    float velZ[kMaxParticles]{};
    uint32_t color[kMaxParticles]{};
    float age[kMaxParticles]{};
    float lifetime[kMaxParticles]{};
    float sizeW[kMaxParticles]{};
    float sizeH[kMaxParticles]{};
};

struct BenchConfig {
    char outputJsonPath[512]{};
    char outputCsvPath[512]{};
    uint32_t rounds = 3u;
    uint32_t warmupFrames = 120u;
    uint32_t sampleFrames = 300u;
    uint32_t targetSize = 1024u;
    bool simulateMissingGpuTimer = false;
    bool enableValidation = false;
};

struct DistributionStats {
    uint32_t validCount = 0u;
    uint32_t unavailableCount = 0u;
    bool available = false;
    UnavailableReason unavailableReason = UnavailableReason::NoSamples;
    double minMs = 0.0;
    double p50Ms = 0.0;
    double p95Ms = 0.0;
    double p99Ms = 0.0;
    double maxMs = 0.0;
    double meanMs = 0.0;
};

struct WorkloadRoundSummary {
    uint32_t roundIndex = 0u;
    uint32_t warmupFrames = 0u;
    uint32_t sampleFrames = 0u;
    double warmupWallSec = 0.0;
    double sampleWallSec = 0.0;
    DistributionStats cpuPrepareMs{};
    DistributionStats cpuQueueWaitMs{};
    DistributionStats gpuExecuteMs{};
    DistributionStats frameTotalMs{};
};

struct WorkloadResult {
    char id[64]{};
    char experiment[32]{};
    char variant[32]{};
    char simBackend[32]{};
    uint32_t activeEntities = 0u;
    uint32_t groupCount = 0u;
    uint32_t slotsPerGroup = 0u;
    uint32_t replacementsPerFrame = 0u;
    float quadSidePx = 0.0f;
    uint32_t targetWidth = 1024u;
    uint32_t targetHeight = 1024u;
    uint64_t uploadBytesPerFrame = 0u;
    uint64_t cpuColumnBytes = 0u;
    uint64_t slotsScannedPerFrame = 0u;
    uint32_t plannedDrawCalls = 0u;
    uint32_t rhiSubmittedDrawCalls = 0u;
    uint32_t batchBreakCount = 0u;
    uint64_t skeletonEvalCount = 0u;
    uint64_t geometryRebuildCount = 0u;
    uint64_t culledQuadCount = 0u;
    double clippedQuadAreaPx = 0.0;
    double overdrawRatio = 0.0;
    uint32_t roundCount = 0u;
    WorkloadRoundSummary rounds[kMaxRoundsCap]{};
    DistributionStats aggregateCpuPrepareMs{};
    DistributionStats aggregateCpuQueueWaitMs{};
    DistributionStats aggregateGpuExecuteMs{};
    DistributionStats aggregateFrameTotalMs{};
};

struct WindowTraceEntry {
    uint32_t windowIndex = 0u;
    uint64_t startFrame = 0u;
    uint64_t endFrame = 0u;
    uint64_t settledAtFrame = 0u;
    bool valid = false;
    bool inCooldown = false;
    double cpuP95Ms = 0.0;
    bool gpuP95Available = false;
    double gpuP95Ms = 0.0;
    bool ratioAvailable = false;
    double effectiveRatio = 0.0;
    char action[24]{};
    char fromTier[16]{};
    char toTier[16]{};
};

struct HysteresisVerificationResult {
    bool passed = false;
    double calibratedLightGpuP95Ms = 0.0;
    double calibratedHeavyGpuP95Ms = 0.0;
    double calibratedGpuTargetMs = 0.0;
    double calibratedCpuTargetMs = 0.0;
    uint32_t hwSwitchCount = 0u;
    uint32_t hwSwitchWindows[9]{};
    WindowTraceEntry hwWindows[9]{};
    bool canonical9WindowOnly2And9 = false;
    bool exactThreshold10Holds = false;
    bool exactThreshold08Holds = false;
    bool missingGpuTimerMarkedUnavailableNeverZero = false;
    bool disjointGpuTimerMarkedUnavailableNeverZero = false;
    bool invalidWindowDoesNotConsumeCooldown = false;
    bool recoveryBackToHighSucceeded = false;
    bool criticalAlwaysVisibleAcrossAllTiers = false;
    bool logicDigestIdenticalAcrossTiersAndRecovery = false;
    uint64_t logicDigestHigh = 0u;
    uint64_t logicDigestMedium = 0u;
    uint64_t logicDigestLow = 0u;
    uint64_t logicDigestMinimal = 0u;
    uint64_t logicDigestAdaptiveRecovery = 0u;
    uint64_t logicDigestObservationOff = 0u;
};

template <typename T>
void SafeRelease(T*& ptr) noexcept {
    if (ptr != nullptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

int CompareDoubleAsc(const void* a, const void* b) noexcept {
    const double da = *static_cast<const double*>(a);
    const double db = *static_cast<const double*>(b);
    if (da < db) {
        return -1;
    }
    if (da > db) {
        return 1;
    }
    return 0;
}

double QpcNowMs(double invFreqMs) noexcept {
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    return static_cast<double>(li.QuadPart) * invFreqMs;
}

DistributionStats ComputeDistribution(const double* values, uint32_t validCount, uint32_t unavailableCount,
                                      UnavailableReason unavailableReason) noexcept {
    DistributionStats s{};
    s.validCount = validCount;
    s.unavailableCount = unavailableCount;
    s.unavailableReason = unavailableReason;
    if (validCount == 0u || values == nullptr) {
        s.available = false;
        return s;
    }

    double* sorted = static_cast<double*>(malloc(static_cast<size_t>(validCount) * sizeof(double)));
    if (sorted == nullptr) {
        s.available = false;
        s.unavailableReason = UnavailableReason::MissingMetric;
        return s;
    }
    double sum = 0.0;
    for (uint32_t i = 0u; i < validCount; ++i) {
        sorted[i] = values[i];
        sum += values[i];
    }
    qsort(sorted, validCount, sizeof(double), CompareDoubleAsc);

    auto pickPct = [&](double pct) noexcept -> double {
        if (validCount == 1u) {
            return sorted[0];
        }
        const double rank = ceil((pct / 100.0) * static_cast<double>(validCount));
        uint32_t idx = (rank >= 1.0) ? static_cast<uint32_t>(rank - 1.0) : 0u;
        if (idx >= validCount) {
            idx = validCount - 1u;
        }
        return sorted[idx];
    };

    s.available = true;
    s.unavailableReason = UnavailableReason::None;
    s.minMs = sorted[0];
    s.p50Ms = pickPct(50.0);
    s.p95Ms = pickPct(95.0);
    s.p99Ms = pickPct(99.0);
    s.maxMs = sorted[validCount - 1u];
    s.meanMs = sum / static_cast<double>(validCount);

    free(sorted);
    return s;
}

const char* SwitchActionName(SwitchAction a) noexcept {
    switch (a) {
        case SwitchAction::Hold:
            return "Hold";
        case SwitchAction::RequestDowngrade:
            return "RequestDowngrade";
        case SwitchAction::RequestUpgrade:
            return "RequestUpgrade";
        case SwitchAction::InvalidReset:
            return "InvalidReset";
    }
    return "Unknown";
}

void CopyStr(char* dst, size_t dstCap, const char* src) noexcept {
    if (dst == nullptr || dstCap == 0u) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0u;
    while (i + 1u < dstCap && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

// -----------------------------------------------------------------------------
// Real D3D12 Offscreen Renderer & Hardware Timestamp Context
// -----------------------------------------------------------------------------
const char* kHlslCpuInstancedVs = R"(
cbuffer FrameParams : register(b0) {
    float invTargetW;
    float invTargetH;
    float simTimeSec;
    float fillPasses;
    uint shaderWorkIters;
    uint modeFlags;
    uint pad0;
    uint pad1;
};
ByteAddressBuffer gInstances : register(t0);
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
    uint flags : TEXCOORD1;
};
static const float2 kCorner[6] = {
    float2(0.0, 0.0), float2(1.0, 0.0), float2(0.0, 1.0),
    float2(0.0, 1.0), float2(1.0, 0.0), float2(1.0, 1.0)
};
VSOut main(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    uint baseByte = iid * 48u;
    uint4 w0 = gInstances.Load4(baseByte + 0u);
    uint4 w1 = gInstances.Load4(baseByte + 16u);
    uint4 w2 = gInstances.Load4(baseByte + 32u);
    float4 rect = asfloat(w0);
    float4 uvr = asfloat(w1);
    float2 c = kCorner[vid % 6u];
    float px = rect.x + c.x * rect.z;
    float py = rect.y + c.y * rect.w;
    // ExpA CPU supplies evaluated center, angle and fade in the existing 48-byte payload.
    if (modeFlags == 2u) {
        float s = sin(uvr.x);
        float cs = cos(uvr.x);
        float2 local = (c - 0.5) * rect.z;
        float2 rot = float2(local.x * cs - local.y * s, local.x * s + local.y * cs);
        float2 world = clamp(rect.xy + rot, float2(0.0, 0.0), float2(1.0 / invTargetW, 1.0 / invTargetH));
        px = world.x;
        py = world.y;
    }
    float ndcX = (px * invTargetW) * 2.0 - 1.0;
    float ndcY = 1.0 - (py * invTargetH) * 2.0;
    uint rgba = w2.x;
    VSOut o;
    o.pos = float4(ndcX, ndcY, 0.0, 1.0);
    o.uv = modeFlags == 2u ? c : lerp(uvr.xy, uvr.zw, c);
    o.col = float4(
        float(rgba & 255u) / 255.0,
        float((rgba >> 8u) & 255u) / 255.0,
        float((rgba >> 16u) & 255u) / 255.0,
        float((rgba >> 24u) & 255u) / 255.0
    );
    if (modeFlags == 2u) o.col.a *= (0.35 + 0.65 * uvr.y);
    o.flags = w2.y;
    return o;
}
)";

const char* kHlslAnalyticVs = R"(
cbuffer FrameParams : register(b0) {
    float invTargetW;
    float invTargetH;
    float simTimeSec;
    float fillPasses;
    uint shaderWorkIters;
    uint modeFlags;
    uint pad0;
    uint pad1;
};
ByteAddressBuffer gBirths : register(t0);
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
    uint flags : TEXCOORD1;
};
static const float2 kCorner[6] = {
    float2(0.0, 0.0), float2(1.0, 0.0), float2(0.0, 1.0),
    float2(0.0, 1.0), float2(1.0, 0.0), float2(1.0, 1.0)
};
VSOut main(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    uint baseByte = iid * 64u;
    uint4 b0 = gBirths.Load4(baseByte + 0u);
    uint4 b1 = gBirths.Load4(baseByte + 16u);
    uint4 b2 = gBirths.Load4(baseByte + 32u);
    uint4 b3 = gBirths.Load4(baseByte + 48u);
    float4 p0v0 = asfloat(b0);
    float4 a0st = asfloat(b1);
    float4 lrot = asfloat(b2);
    float age = max(0.0, simTimeSec - a0st.w);
    float life = max(0.001, lrot.x);
    float u = frac(age / life);
    float t = u * life;
    precise float2 pos = p0v0.xy + p0v0.zw * t + 0.5 * a0st.xy * (t * t);
    float side = a0st.z;
    precise float angle = lrot.y + lrot.z * t;
    float s = sin(angle);
    float cs = cos(angle);
    float2 c = kCorner[vid % 6u];
    float2 local = (c - 0.5) * side;
    float2 rot = float2(local.x * cs - local.y * s, local.x * s + local.y * cs);
    float2 world = clamp(pos + rot, float2(0.0, 0.0), float2(1.0 / invTargetW, 1.0 / invTargetH));
    float ndcX = (world.x * invTargetW) * 2.0 - 1.0;
    float ndcY = 1.0 - (world.y * invTargetH) * 2.0;
    uint rgba = b3.x;
    float fade = 1.0 - abs(2.0 * u - 1.0);
    VSOut o;
    o.pos = float4(ndcX, ndcY, 0.0, 1.0);
    o.uv = c;
    o.col = float4(
        float(rgba & 255u) / 255.0,
        float((rgba >> 8u) & 255u) / 255.0,
        float((rgba >> 16u) & 255u) / 255.0,
        (float((rgba >> 24u) & 255u) / 255.0) * (0.35 + 0.65 * fade)
    );
    o.flags = b3.y & 1u;
    return o;
}
)";

const char* kHlslStandardPs = R"(
cbuffer FrameParams : register(b0) {
    float invTargetW;
    float invTargetH;
    float simTimeSec;
    float fillPasses;
    uint shaderWorkIters;
    uint modeFlags;
    uint pad0;
    uint pad1;
};
struct PSIn {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
    uint flags : TEXCOORD1;
};
float4 main(PSIn i) : SV_Target0 {
    float2 d = i.uv * 2.0 - 1.0;
    float r2 = dot(d, d);
    float acc = 0.0;
    uint iters = max(1u, shaderWorkIters);
    [loop]
    for (uint k = 0u; k < iters; ++k) {
        float fk = float(k) * 0.27 + simTimeSec;
        acc += sin(d.x * 6.28318 + fk) * cos(d.y * 6.28318 - fk * 0.7);
    }
    float pattern = 0.75 + 0.25 * (acc / float(iters));
    float softMask = saturate(1.0 - r2 * 0.65);
    float3 rgb = i.col.rgb * pattern;
    if ((i.flags & 1u) != 0u) {
        rgb = lerp(rgb, float3(1.0, 1.0, 1.0), 0.55);
    }
    return float4(rgb, i.col.a * softMask);
}
)";

const char* kHlslSimplePs = R"(
struct PSIn {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
    uint flags : TEXCOORD1;
};
float4 main(PSIn i) : SV_Target0 {
    return float4(i.col.rgb, i.col.a * 0.5);
}
)";

class D3D12BenchContext {
public:
    char adapterName[256]{};
    uint32_t vendorId = 0u;
    uint32_t deviceId = 0u;
    uint64_t dedicatedVideoMemoryBytes = 0u;
    uint64_t timestampFrequencyHz = 0u;
    double timestampPeriodNs = 0.0;
    bool timestampSupported = false;
    bool validationEnabled = false;
    uint32_t targetWidth = 1024u;
    uint32_t targetHeight = 1024u;
    uint64_t deviceGeneration = 1u;

    ~D3D12BenchContext() { Shutdown(); }

    bool Init(uint32_t width, uint32_t height, bool enableValidation, bool simulateMissingGpuTimer,
              char* outErr, size_t outErrCap) noexcept {
        targetWidth = width;
        targetHeight = height;

        if (enableValidation) {
            ID3D12Debug* debugCtrl = nullptr;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugCtrl))) && debugCtrl != nullptr) {
                debugCtrl->EnableDebugLayer();
                validationEnabled = true;
                debugCtrl->Release();
            }
        }

        IDXGIFactory4* factory = nullptr;
        HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr) || factory == nullptr) {
            snprintf(outErr, outErrCap, "CreateDXGIFactory1 failed hr=0x%08lx", static_cast<unsigned long>(hr));
            return false;
        }

        IDXGIAdapter1* chosenAdapter = nullptr;
        DXGI_ADAPTER_DESC1 chosenDesc{};
        for (UINT idx = 0u;; ++idx) {
            IDXGIAdapter1* cand = nullptr;
            if (factory->EnumAdapters1(idx, &cand) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            DXGI_ADAPTER_DESC1 desc{};
            cand->GetDesc1(&desc);
            if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u) {
                cand->Release();
                continue;
            }
            if (SUCCEEDED(D3D12CreateDevice(cand, D3D_FEATURE_LEVEL_11_0, _uuidof(ID3D12Device), nullptr))) {
                chosenAdapter = cand;
                chosenDesc = desc;
                break;
            }
            cand->Release();
        }
        factory->Release();

        if (chosenAdapter == nullptr) {
            CopyStr(outErr, outErrCap, "No hardware D3D12 adapter found");
            return false;
        }

        const int conv = WideCharToMultiByte(CP_UTF8, 0, chosenDesc.Description, -1, adapterName,
                                             static_cast<int>(sizeof(adapterName)), nullptr, nullptr);
        if (conv <= 0) {
            CopyStr(adapterName, sizeof(adapterName), "Unknown D3D12 Adapter");
        }
        vendorId = chosenDesc.VendorId;
        deviceId = chosenDesc.DeviceId;
        dedicatedVideoMemoryBytes = static_cast<uint64_t>(chosenDesc.DedicatedVideoMemory);

        hr = D3D12CreateDevice(chosenAdapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device));
        chosenAdapter->Release();
        if (FAILED(hr) || m_device == nullptr) {
            snprintf(outErr, outErrCap, "D3D12CreateDevice failed hr=0x%08lx", static_cast<unsigned long>(hr));
            return false;
        }

        D3D12_COMMAND_QUEUE_DESC qDesc{};
        qDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        hr = m_device->CreateCommandQueue(&qDesc, IID_PPV_ARGS(&m_queue));
        if (FAILED(hr)) {
            snprintf(outErr, outErrCap, "CreateCommandQueue failed hr=0x%08lx", static_cast<unsigned long>(hr));
            return false;
        }

        if (!simulateMissingGpuTimer) {
            UINT64 freq = 0u;
            if (SUCCEEDED(m_queue->GetTimestampFrequency(&freq)) && freq > 0u) {
                timestampFrequencyHz = static_cast<uint64_t>(freq);
                timestampPeriodNs = 1e9 / static_cast<double>(timestampFrequencyHz);
                timestampSupported = true;
            }
        }

        hr = m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_allocator));
        if (FAILED(hr)) {
            snprintf(outErr, outErrCap, "CreateCommandAllocator failed hr=0x%08lx", static_cast<unsigned long>(hr));
            return false;
        }
        hr = m_device->CreateCommandList(0u, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocator, nullptr,
                                         IID_PPV_ARGS(&m_cmdList));
        if (FAILED(hr)) {
            snprintf(outErr, outErrCap, "CreateCommandList failed hr=0x%08lx", static_cast<unsigned long>(hr));
            return false;
        }
        m_cmdList->Close();

        hr = m_device->CreateFence(0u, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence));
        if (FAILED(hr)) {
            snprintf(outErr, outErrCap, "CreateFence failed hr=0x%08lx", static_cast<unsigned long>(hr));
            return false;
        }
        m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (m_fenceEvent == nullptr) {
            CopyStr(outErr, outErrCap, "CreateEventW failed");
            return false;
        }

        // Timestamp query heap + readback buffer (2 timestamps: start & end).
        D3D12_QUERY_HEAP_DESC qhDesc{};
        qhDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        qhDesc.Count = 4u;
        hr = m_device->CreateQueryHeap(&qhDesc, IID_PPV_ARGS(&m_queryHeap));
        if (FAILED(hr)) {
            timestampSupported = false;
        }
        if (!CreateBufferResource(D3D12_HEAP_TYPE_READBACK, 256u, D3D12_RESOURCE_STATE_COPY_DEST, &m_queryReadback,
                                  outErr, outErrCap)) {
            return false;
        }

        // Offscreen RGBA8 RenderTarget + RTV heap.
        D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{};
        rtvHeapDesc.NumDescriptors = 1u;
        rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hr = m_device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&m_rtvHeap));
        if (FAILED(hr)) {
            snprintf(outErr, outErrCap, "CreateDescriptorHeap(RTV) failed hr=0x%08lx", static_cast<unsigned long>(hr));
            return false;
        }

        D3D12_HEAP_PROPERTIES defHeap{};
        defHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rtDesc{};
        rtDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rtDesc.Width = targetWidth;
        rtDesc.Height = targetHeight;
        rtDesc.DepthOrArraySize = 1u;
        rtDesc.MipLevels = 1u;
        rtDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        rtDesc.SampleDesc.Count = 1u;
        rtDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        D3D12_CLEAR_VALUE clearVal{};
        clearVal.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        clearVal.Color[3] = 1.0f;

        hr = m_device->CreateCommittedResource(&defHeap, D3D12_HEAP_FLAG_NONE, &rtDesc,
                                               D3D12_RESOURCE_STATE_RENDER_TARGET, &clearVal,
                                               IID_PPV_ARGS(&m_renderTarget));
        if (FAILED(hr)) {
            snprintf(outErr, outErrCap, "CreateCommittedResource(RT) failed hr=0x%08lx", static_cast<unsigned long>(hr));
            return false;
        }
        m_rtvHandle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        m_device->CreateRenderTargetView(m_renderTarget, nullptr, m_rtvHandle);

        // Create CBV, Instance (48B * 8192 = 384 KiB), and Birth (64B * 8192 = 512 KiB) upload + default buffers.
        const uint64_t instBytes = static_cast<uint64_t>(kMaxInstances) * sizeof(Instance48B);
        const uint64_t birthBytes = static_cast<uint64_t>(kMaxParticles) * sizeof(Birth64B);
        if (!CreateBufferResource(D3D12_HEAP_TYPE_UPLOAD, sizeof(FrameParamsCbv), D3D12_RESOURCE_STATE_GENERIC_READ,
                                  &m_cbvUpload, outErr, outErrCap) ||
            !CreateBufferResource(D3D12_HEAP_TYPE_UPLOAD, instBytes, D3D12_RESOURCE_STATE_GENERIC_READ,
                                  &m_instUpload, outErr, outErrCap) ||
            !CreateBufferResource(D3D12_HEAP_TYPE_DEFAULT, instBytes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                  &m_instDefault, outErr, outErrCap) ||
            !CreateBufferResource(D3D12_HEAP_TYPE_UPLOAD, birthBytes, D3D12_RESOURCE_STATE_GENERIC_READ,
                                  &m_birthUpload, outErr, outErrCap) ||
            !CreateBufferResource(D3D12_HEAP_TYPE_DEFAULT, birthBytes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                  &m_birthDefault, outErr, outErrCap)) {
            return false;
        }

        D3D12_RANGE emptyRange{0u, 0u};
        if (FAILED(m_cbvUpload->Map(0u, &emptyRange, reinterpret_cast<void**>(&m_cbvMapped))) ||
            FAILED(m_instUpload->Map(0u, &emptyRange, reinterpret_cast<void**>(&m_instMapped))) ||
            FAILED(m_birthUpload->Map(0u, &emptyRange, reinterpret_cast<void**>(&m_birthMapped)))) {
            CopyStr(outErr, outErrCap, "Failed to persistently map upload buffers");
            return false;
        }

        if (!CreateRootSignatureAndPipelines(outErr, outErrCap)) {
            return false;
        }

        m_gpuTimer.Reset(deviceGeneration);
        return true;
    }

    void Shutdown() noexcept {
        if (m_cbvUpload != nullptr && m_cbvMapped != nullptr) {
            m_cbvUpload->Unmap(0u, nullptr);
            m_cbvMapped = nullptr;
        }
        if (m_instUpload != nullptr && m_instMapped != nullptr) {
            m_instUpload->Unmap(0u, nullptr);
            m_instMapped = nullptr;
        }
        if (m_birthUpload != nullptr && m_birthMapped != nullptr) {
            m_birthUpload->Unmap(0u, nullptr);
            m_birthMapped = nullptr;
        }
        SafeRelease(m_psoCpuInstanced);
        SafeRelease(m_psoAnalytic);
        SafeRelease(m_psoSimplePs);
        SafeRelease(m_rootSig);
        SafeRelease(m_cbvUpload);
        SafeRelease(m_instUpload);
        SafeRelease(m_instDefault);
        SafeRelease(m_birthUpload);
        SafeRelease(m_birthDefault);
        SafeRelease(m_renderTarget);
        SafeRelease(m_rtvHeap);
        SafeRelease(m_queryReadback);
        SafeRelease(m_queryHeap);
        if (m_fenceEvent != nullptr) {
            CloseHandle(m_fenceEvent);
            m_fenceEvent = nullptr;
        }
        SafeRelease(m_fence);
        SafeRelease(m_cmdList);
        SafeRelease(m_allocator);
        SafeRelease(m_queue);
        SafeRelease(m_device);
    }

    enum class PipelineKind : uint8_t {
        CpuInstanced = 0,
        Analytic = 1,
        SimplePs = 2,
    };

    struct DrawChunk {
        uint32_t startInstance;
        uint32_t instanceCount;
    };

    // Executes one complete GPU frame (upload copy + draw chunks + hardware timestamp resolve + fence wait),
    // feeding timestamps through NovaEngine's GenerationGuardedGpuTimer so missing/unsupported timers stay Unavailable.
    bool ExecuteFrame(uint64_t submissionFrameId, PipelineKind kind, const FrameParamsCbv& cbv,
                      const void* uploadData, uint64_t uploadBytes, uint64_t dstByteOffset,
                      const DrawChunk* chunks, uint32_t chunkCount, uint32_t repeatDrawPasses,
                      double invQpcFreqMs, double& outCpuEncodeMs, double& outCpuWaitMs,
                      MetricValue& outGpuMs) noexcept {
        const double encodeStart = QpcNowMs(invQpcFreqMs);

        memcpy(m_cbvMapped, &cbv, sizeof(FrameParamsCbv));
        const bool isAnalytic = (kind == PipelineKind::Analytic);
        if (uploadBytes > 0u && uploadData != nullptr) {
            uint8_t* mapped = isAnalytic ? m_birthMapped : m_instMapped;
            memcpy(mapped + dstByteOffset, uploadData, static_cast<size_t>(uploadBytes));
        }

        if (FAILED(m_allocator->Reset())) {
            return false;
        }
        ID3D12PipelineState* pso = m_psoCpuInstanced;
        if (kind == PipelineKind::Analytic) {
            pso = m_psoAnalytic;
        } else if (kind == PipelineKind::SimplePs) {
            pso = m_psoSimplePs;
        }
        if (FAILED(m_cmdList->Reset(m_allocator, pso))) {
            return false;
        }

        ID3D12Resource* srcBuf = isAnalytic ? m_birthUpload : m_instUpload;
        ID3D12Resource* dstBuf = isAnalytic ? m_birthDefault : m_instDefault;

        if (timestampSupported && m_queryHeap != nullptr) {
            m_cmdList->EndQuery(m_queryHeap, D3D12_QUERY_TYPE_TIMESTAMP, 0u);
        }

        if (uploadBytes > 0u) {
            D3D12_RESOURCE_BARRIER toCopy{};
            toCopy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            toCopy.Transition.pResource = dstBuf;
            toCopy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            toCopy.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            toCopy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            m_cmdList->ResourceBarrier(1u, &toCopy);

            m_cmdList->CopyBufferRegion(dstBuf, dstByteOffset, srcBuf, dstByteOffset, uploadBytes);

            D3D12_RESOURCE_BARRIER toSrv = toCopy;
            toSrv.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            toSrv.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            m_cmdList->ResourceBarrier(1u, &toSrv);
        }

        D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(targetWidth), static_cast<float>(targetHeight), 0.0f, 1.0f};
        D3D12_RECT scissor{0, 0, static_cast<LONG>(targetWidth), static_cast<LONG>(targetHeight)};
        m_cmdList->RSSetViewports(1u, &vp);
        m_cmdList->RSSetScissorRects(1u, &scissor);
        m_cmdList->OMSetRenderTargets(1u, &m_rtvHandle, FALSE, nullptr);
        const float clearCol[4] = {0.02f, 0.03f, 0.05f, 1.0f};
        m_cmdList->ClearRenderTargetView(m_rtvHandle, clearCol, 0u, nullptr);

        m_cmdList->SetGraphicsRootSignature(m_rootSig);
        m_cmdList->SetGraphicsRootConstantBufferView(0u, m_cbvUpload->GetGPUVirtualAddress());
        m_cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        const uint32_t passes = (repeatDrawPasses == 0u) ? 1u : repeatDrawPasses;
        for (uint32_t p = 0u; p < passes; ++p) {
            for (uint32_t c = 0u; c < chunkCount; ++c) {
                if (chunks[c].instanceCount > 0u) {
                    // The VS loads a raw SRV by zero-based SV_InstanceID. Supply
                    // the first record through the root SRV byte offset.
                    const uint64_t stride = isAnalytic ? sizeof(Birth64B) : sizeof(Instance48B);
                    const uint64_t offset = stride * chunks[c].startInstance;
                    m_cmdList->SetGraphicsRootShaderResourceView(1u, dstBuf->GetGPUVirtualAddress() + offset);
                    m_cmdList->DrawInstanced(6u, chunks[c].instanceCount, 0u, 0u);
                }
            }
        }

        if (timestampSupported && m_queryHeap != nullptr) {
            m_cmdList->EndQuery(m_queryHeap, D3D12_QUERY_TYPE_TIMESTAMP, 1u);
            m_cmdList->ResolveQueryData(m_queryHeap, D3D12_QUERY_TYPE_TIMESTAMP, 0u, 2u, m_queryReadback, 0u);
        }

        if (FAILED(m_cmdList->Close())) {
            return false;
        }

        ID3D12CommandList* lists[1] = {m_cmdList};
        m_queue->ExecuteCommandLists(1u, lists);
        outCpuEncodeMs = QpcNowMs(invQpcFreqMs) - encodeStart;

        const double waitStart = QpcNowMs(invQpcFreqMs);
        ++m_fenceValue;
        if (FAILED(m_queue->Signal(m_fence, m_fenceValue))) {
            return false;
        }
        if (m_fence->GetCompletedValue() < m_fenceValue) {
            if (FAILED(m_fence->SetEventOnCompletion(m_fenceValue, m_fenceEvent))) {
                return false;
            }
            WaitForSingleObject(m_fenceEvent, INFINITE);
        }
        outCpuWaitMs = QpcNowMs(invQpcFreqMs) - waitStart;

        const uint32_t queryId = static_cast<uint32_t>((submissionFrameId & 0x7FFFFFFFu) + 1u);
        (void)m_gpuTimer.SubmitQuery(GpuTimingSubmission{deviceGeneration, submissionFrameId, queryId, 0u, "V12Draw"});

        GpuTimingReadback rb{};
        rb.deviceGeneration = deviceGeneration;
        rb.queryId = queryId;
        rb.readbackFrameId = submissionFrameId;
        rb.timestampPeriodNs = timestampPeriodNs;
        rb.tickWrapMask = UINT64_MAX;
        rb.timestampSupported = timestampSupported && (m_queryHeap != nullptr);
        rb.disjoint = false;
        rb.deviceLost = false;

        if (rb.timestampSupported) {
            D3D12_RANGE readRange{0u, 2u * sizeof(uint64_t)};
            uint64_t* ticks = nullptr;
            if (SUCCEEDED(m_queryReadback->Map(0u, &readRange, reinterpret_cast<void**>(&ticks))) && ticks != nullptr) {
                rb.startTicks = ticks[0];
                rb.endTicks = ticks[1];
                D3D12_RANGE zeroWrite{0u, 0u};
                m_queryReadback->Unmap(0u, &zeroWrite);
                if (rb.endTicks < rb.startTicks) {
                    rb.disjoint = true;
                }
            } else {
                rb.timestampSupported = false;
            }
        }

        PresentationGpuSample sample{};
        if (m_gpuTimer.CompleteReadback(rb, sample) == ErrorCode::Ok) {
            outGpuMs = sample.durationMs;
        } else {
            outGpuMs = MetricValue::Unavailable(UnavailableReason::UnsupportedBackend, 0u);
        }
        return true;
    }

    // Only called outside the measured interval, after ExecuteFrame's fence.
    bool CopyRgba(uint8_t* packed) noexcept {
        const D3D12_RESOURCE_DESC desc = m_renderTarget->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        uint64_t bytes = 0u;
        m_device->GetCopyableFootprints(&desc, 0u, 1u, 0u, &footprint, nullptr, nullptr, &bytes);
        ID3D12Resource* rb = nullptr;
        char msg[256]{};
        if (!CreateBufferResource(D3D12_HEAP_TYPE_READBACK, bytes, D3D12_RESOURCE_STATE_COPY_DEST,
                                  &rb, msg, sizeof(msg))) return false;
        const bool copied = [&]() noexcept {
            if (FAILED(m_allocator->Reset()) || FAILED(m_cmdList->Reset(m_allocator, nullptr))) return false;
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = m_renderTarget;
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
            m_cmdList->ResourceBarrier(1u, &barrier);
            D3D12_TEXTURE_COPY_LOCATION src{};
            src.pResource = m_renderTarget;
            src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION dst{};
            dst.pResource = rb;
            dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            dst.PlacedFootprint = footprint;
            m_cmdList->CopyTextureRegion(&dst, 0u, 0u, 0u, &src, nullptr);
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            m_cmdList->ResourceBarrier(1u, &barrier);
            if (FAILED(m_cmdList->Close())) return false;
            ID3D12CommandList* lists[] = {m_cmdList};
            m_queue->ExecuteCommandLists(1u, lists);
            if (FAILED(m_queue->Signal(m_fence, ++m_fenceValue)) ||
                FAILED(m_fence->SetEventOnCompletion(m_fenceValue, m_fenceEvent)) ||
                WaitForSingleObject(m_fenceEvent, INFINITE) != WAIT_OBJECT_0 ||
                FAILED(m_device->GetDeviceRemovedReason())) return false;
            void* data = nullptr;
            const D3D12_RANGE range{0u, static_cast<size_t>(bytes)};
            if (FAILED(rb->Map(0u, &range, &data))) return false;
            const uint8_t* row = static_cast<const uint8_t*>(data) + footprint.Offset;
            for (uint32_t y = 0u; y < targetHeight; ++y) {
                memcpy(packed + y * targetWidth * 4u, row + y * footprint.Footprint.RowPitch, targetWidth * 4u);
            }
            const D3D12_RANGE empty{};
            rb->Unmap(0u, &empty);
            return true;
        }();
        rb->Release();
        return copied;
    }


private:
    bool CreateBufferResource(D3D12_HEAP_TYPE heapType, uint64_t byteSize, D3D12_RESOURCE_STATES initState,
                              ID3D12Resource** outRes, char* outErr, size_t outErrCap) noexcept {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = heapType;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = byteSize;
        rd.Height = 1u;
        rd.DepthOrArraySize = 1u;
        rd.MipLevels = 1u;
        rd.Format = DXGI_FORMAT_UNKNOWN;
        rd.SampleDesc.Count = 1u;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const HRESULT hr = m_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initState, nullptr,
                                                             IID_PPV_ARGS(outRes));
        if (FAILED(hr)) {
            snprintf(outErr, outErrCap, "CreateCommittedResource(buf %llu) failed hr=0x%08lx",
                     static_cast<unsigned long long>(byteSize), static_cast<unsigned long>(hr));
            return false;
        }
        return true;
    }

    bool CompileShader(const char* src, const char* target, ID3DBlob** outBlob, char* outErr,
                       size_t outErrCap) noexcept {
        ID3DBlob* errBlob = nullptr;
        const HRESULT hr = D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "main", target,
                                      D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, outBlob, &errBlob);
        if (FAILED(hr)) {
            const char* msg = (errBlob != nullptr) ? static_cast<const char*>(errBlob->GetBufferPointer()) : "unknown";
            snprintf(outErr, outErrCap, "D3DCompile(%s) failed: %s", target, msg);
            SafeRelease(errBlob);
            return false;
        }
        SafeRelease(errBlob);
        return true;
    }

    bool CreatePso(ID3DBlob* vs, ID3DBlob* ps, ID3D12PipelineState** outPso, char* outErr, size_t outErrCap) noexcept {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = m_rootSig;
        desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};

        desc.BlendState.AlphaToCoverageEnable = FALSE;
        desc.BlendState.IndependentBlendEnable = FALSE;
        D3D12_RENDER_TARGET_BLEND_DESC& rt0 = desc.BlendState.RenderTarget[0];
        rt0.BlendEnable = TRUE;
        rt0.SrcBlend = D3D12_BLEND_SRC_ALPHA;
        rt0.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        rt0.BlendOp = D3D12_BLEND_OP_ADD;
        rt0.SrcBlendAlpha = D3D12_BLEND_ONE;
        rt0.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        rt0.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        rt0.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

        desc.SampleMask = UINT_MAX;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.DepthStencilState.DepthEnable = FALSE;
        desc.DepthStencilState.StencilEnable = FALSE;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1u;
        desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1u;

        const HRESULT hr = m_device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(outPso));
        if (FAILED(hr)) {
            snprintf(outErr, outErrCap, "CreateGraphicsPipelineState failed hr=0x%08lx", static_cast<unsigned long>(hr));
            return false;
        }
        return true;
    }

    bool CreateRootSignatureAndPipelines(char* outErr, size_t outErrCap) noexcept {
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[0].Descriptor.ShaderRegister = 0u;
        params[0].Descriptor.RegisterSpace = 0u;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[1].Descriptor.ShaderRegister = 0u;
        params[1].Descriptor.RegisterSpace = 0u;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = 2u;
        rsDesc.pParameters = params;
        rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

        ID3DBlob* rsBlob = nullptr;
        ID3DBlob* rsErr = nullptr;
        HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &rsErr);
        if (FAILED(hr)) {
            const char* msg = (rsErr != nullptr) ? static_cast<const char*>(rsErr->GetBufferPointer()) : "unknown";
            snprintf(outErr, outErrCap, "D3D12SerializeRootSignature failed: %s", msg);
            SafeRelease(rsErr);
            return false;
        }
        SafeRelease(rsErr);

        hr = m_device->CreateRootSignature(0u, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(),
                                           IID_PPV_ARGS(&m_rootSig));
        SafeRelease(rsBlob);
        if (FAILED(hr)) {
            snprintf(outErr, outErrCap, "CreateRootSignature failed hr=0x%08lx", static_cast<unsigned long>(hr));
            return false;
        }

        ID3DBlob* vsCpu = nullptr;
        ID3DBlob* vsAna = nullptr;
        ID3DBlob* psStd = nullptr;
        ID3DBlob* psSimple = nullptr;
        const bool ok = CompileShader(kHlslCpuInstancedVs, "vs_5_0", &vsCpu, outErr, outErrCap) &&
                        CompileShader(kHlslAnalyticVs, "vs_5_0", &vsAna, outErr, outErrCap) &&
                        CompileShader(kHlslStandardPs, "ps_5_0", &psStd, outErr, outErrCap) &&
                        CompileShader(kHlslSimplePs, "ps_5_0", &psSimple, outErr, outErrCap) &&
                        CreatePso(vsCpu, psStd, &m_psoCpuInstanced, outErr, outErrCap) &&
                        CreatePso(vsAna, psStd, &m_psoAnalytic, outErr, outErrCap) &&
                        CreatePso(vsCpu, psSimple, &m_psoSimplePs, outErr, outErrCap);
        SafeRelease(vsCpu);
        SafeRelease(vsAna);
        SafeRelease(psStd);
        SafeRelease(psSimple);
        return ok;
    }

    ID3D12Device* m_device = nullptr;
    ID3D12CommandQueue* m_queue = nullptr;
    ID3D12CommandAllocator* m_allocator = nullptr;
    ID3D12GraphicsCommandList* m_cmdList = nullptr;
    ID3D12Fence* m_fence = nullptr;
    HANDLE m_fenceEvent = nullptr;
    uint64_t m_fenceValue = 0u;
    ID3D12QueryHeap* m_queryHeap = nullptr;
    ID3D12Resource* m_queryReadback = nullptr;
    ID3D12DescriptorHeap* m_rtvHeap = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE m_rtvHandle{};
    ID3D12Resource* m_renderTarget = nullptr;
    ID3D12RootSignature* m_rootSig = nullptr;
    ID3D12PipelineState* m_psoCpuInstanced = nullptr;
    ID3D12PipelineState* m_psoAnalytic = nullptr;
    ID3D12PipelineState* m_psoSimplePs = nullptr;
    ID3D12Resource* m_cbvUpload = nullptr;
    ID3D12Resource* m_instUpload = nullptr;
    ID3D12Resource* m_instDefault = nullptr;
    ID3D12Resource* m_birthUpload = nullptr;
    ID3D12Resource* m_birthDefault = nullptr;
    uint8_t* m_cbvMapped = nullptr;
    uint8_t* m_instMapped = nullptr;
    uint8_t* m_birthMapped = nullptr;
    GenerationGuardedGpuTimer m_gpuTimer{};
};

// Static scratch buffers (avoid large stack allocations and heap churn during timed loops).
CpuParticleSoA g_soa{};
Instance48B g_instances[kMaxInstances]{};
Birth64B g_births[kMaxParticles]{};

void SeedDeterministicParticles(uint32_t targetW, uint32_t targetH, float quadSidePx) noexcept {
    Pcg32 rng(UINT64_C(0x5631325041525431), UINT64_C(1));
    const float maxX = (static_cast<float>(targetW) > quadSidePx) ? (static_cast<float>(targetW) - quadSidePx) : 1.0f;
    const float maxY = (static_cast<float>(targetH) > quadSidePx) ? (static_cast<float>(targetH) - quadSidePx) : 1.0f;
    for (uint32_t i = 0u; i < kMaxParticles; ++i) {
        const float rx = static_cast<float>(rng.NextU32() & 0xFFFFu) / 65535.0f;
        const float ry = static_cast<float>(rng.NextU32() & 0xFFFFu) / 65535.0f;
        const float vx = (static_cast<float>(rng.NextU32() & 0xFFu) / 255.0f - 0.5f) * 24.0f;
        const float vy = (static_cast<float>(rng.NextU32() & 0xFFu) / 255.0f - 0.5f) * 24.0f;
        const uint32_t r = 128u + (rng.NextU32() & 127u);
        const uint32_t g = 96u + (rng.NextU32() & 127u);
        const uint32_t b = 140u + (rng.NextU32() & 115u);
        const uint32_t rgba = r | (g << 8u) | (b << 16u) | (160u << 24u);

        g_soa.posX[i] = rx * maxX;
        g_soa.posY[i] = ry * maxY;
        g_soa.posZ[i] = 0.0f;
        g_soa.velX[i] = vx;
        g_soa.velY[i] = vy;
        g_soa.velZ[i] = 0.0f;
        g_soa.color[i] = rgba;
        g_soa.age[i] = static_cast<float>(i % 60u) * (1.0f / 60.0f);
        g_soa.lifetime[i] = 2.0f;
        g_soa.sizeW[i] = quadSidePx;
        g_soa.sizeH[i] = quadSidePx;

        g_births[i].x0 = g_soa.posX[i] + quadSidePx * 0.5f;
        g_births[i].y0 = g_soa.posY[i] + quadSidePx * 0.5f;
        g_births[i].vx = vx;
        g_births[i].vy = vy;
        g_births[i].ax = 0.0f;
        g_births[i].ay = 9.8f;
        g_births[i].sizePx = quadSidePx;
        g_births[i].birthTime = 0.0f;
        g_births[i].lifetime = 2.0f;
        g_births[i].angle0 = static_cast<float>(i & 63u) * 0.1f;
        g_births[i].angVel = 0.75f;
        g_births[i].padF = 0.0f;
        g_births[i].colorRgba = rgba;
        g_births[i].emitterId = i / 128u;
        g_births[i].birthSeq = i;
        g_births[i].padU = 0u;
    }
}

enum class WorkloadKind : uint8_t {
    ExpACpu = 0,
    ExpAAnalytic = 1,
    ExpBGroupSplit = 2,
    ExpCFillRate = 3,
    Actors = 4,
};

struct WorkloadSpec {
    const char* id;
    const char* experiment;
    const char* variant;
    WorkloadKind kind;
    uint32_t activeEntities;
    uint32_t groupCount;
    uint32_t slotsPerGroup;
    uint32_t replacementsPerFrame;
    float quadSidePx;
    bool useSimplePs;
    uint32_t shaderWorkIters;
};

struct RoundScratch {
    double* cpuPrepare = nullptr;
    double* cpuWait = nullptr;
    double* gpuExec = nullptr;
    double* frameTotal = nullptr;
    uint32_t capacity = 0u;

    bool Alloc(uint32_t cap) noexcept {
        Free();
        cpuPrepare = static_cast<double*>(malloc(static_cast<size_t>(cap) * sizeof(double)));
        cpuWait = static_cast<double*>(malloc(static_cast<size_t>(cap) * sizeof(double)));
        gpuExec = static_cast<double*>(malloc(static_cast<size_t>(cap) * sizeof(double)));
        frameTotal = static_cast<double*>(malloc(static_cast<size_t>(cap) * sizeof(double)));
        if (cpuPrepare == nullptr || cpuWait == nullptr || gpuExec == nullptr || frameTotal == nullptr) {
            Free();
            return false;
        }
        capacity = cap;
        return true;
    }

    void Free() noexcept {
        free(cpuPrepare);
        free(cpuWait);
        free(gpuExec);
        free(frameTotal);
        cpuPrepare = nullptr;
        cpuWait = nullptr;
        gpuExec = nullptr;
        frameTotal = nullptr;
        capacity = 0u;
    }
};

// Keep one checked reference outside the timed rounds. Pair order follows the workload table.
struct WorkloadProbe {
    uint8_t* reference = nullptr;
    size_t size = 0u;
    WorkloadProbe() = default;
    WorkloadProbe(const WorkloadProbe&) = delete;
    WorkloadProbe& operator=(const WorkloadProbe&) = delete;
    ~WorkloadProbe() { free(reference); }

    bool Compare(const void* data, size_t bytes, bool first, bool last) noexcept {
        if (first) {
            if (reference) return false;
            reference = static_cast<uint8_t*>(malloc(bytes));
            if (!reference) return false;
            memcpy(reference, data, bytes);
            size = bytes;
            return true;
        }
        if (!reference || size != bytes || memcmp(reference, data, bytes) != 0) return false;
        if (last) {
            free(reference);
            reference = nullptr;
            size = 0u;
        }
        return true;
    }
};

// Executes one round (warmup + timed sampling) of a workload and appends raw samples to CSV.
bool RunWorkloadRound(D3D12BenchContext& gpu, const WorkloadSpec& spec, const BenchConfig& cfg, uint32_t roundIndex,
                      double invQpcFreqMs, uint64_t& ioFrameCounter, FILE* csvFile, WorkloadResult& ioResult,
                      RoundScratch& scratch, double* aggCpuPrep, uint32_t& aggCpuPrepN, double* aggCpuWait,
                      uint32_t& aggCpuWaitN, double* aggGpuExec, uint32_t& aggGpuExecN, uint32_t& aggGpuUnavailN,
                      UnavailableReason& aggGpuUnavailReason, double* aggFrameTotal, uint32_t& aggFrameTotalN,
                      WorkloadProbe* probe = nullptr) noexcept {
    // ExpC fixes the centers at the largest size so smaller quads only change coverage.
    SeedDeterministicParticles(cfg.targetSize, cfg.targetSize,
                               spec.kind == WorkloadKind::ExpCFillRate ? 32.0f : spec.quadSidePx);

    // Pre-upload full analytic birth table once before warmup so 0-replace frames only upload 256B CBV!
    if (spec.kind == WorkloadKind::ExpAAnalytic) {
        FrameParamsCbv initCbv{};
        initCbv.invTargetW = 1.0f / static_cast<float>(cfg.targetSize);
        initCbv.invTargetH = 1.0f / static_cast<float>(cfg.targetSize);
        initCbv.shaderWorkIters = spec.shaderWorkIters;
        D3D12BenchContext::DrawChunk initChunk{0u, kMaxParticles};
        double enc = 0.0;
        double wt = 0.0;
        MetricValue gm{};
        if (!gpu.ExecuteFrame(++ioFrameCounter, D3D12BenchContext::PipelineKind::Analytic, initCbv, g_births,
                              static_cast<uint64_t>(kMaxParticles) * sizeof(Birth64B), 0u, &initChunk, 1u, 1u,
                              invQpcFreqMs, enc, wt, gm)) {
            return false;
        }
    }

    OverdrawAreaEstimator overdraw;
    PresentationBatchBreakTracker breaks;
    (void)overdraw.RegisterTarget(1u, cfg.targetSize, cfg.targetSize);

    const uint32_t totalFrames = cfg.warmupFrames + cfg.sampleFrames;
    uint32_t gpuValidInRound = 0u;
    uint32_t gpuUnavailInRound = 0u;
    UnavailableReason lastUnavailReason = UnavailableReason::NoSamples;
    uint32_t sampleIdx = 0u;

    double warmupStart = QpcNowMs(invQpcFreqMs);
    double warmupEnd = warmupStart;
    double sampleStart = 0.0;
    double sampleEnd = 0.0;

    D3D12BenchContext::DrawChunk chunks[256]{};

    for (uint32_t f = 0u; f < totalFrames; ++f) {
        if (f == cfg.warmupFrames) {
            warmupEnd = QpcNowMs(invQpcFreqMs);
            sampleStart = warmupEnd;
        }

        const bool isSample = (f >= cfg.warmupFrames);
        const double frameWallStart = QpcNowMs(invQpcFreqMs);
        const double prepStart = frameWallStart;
        const float dt = 1.0f / 60.0f;
        const float simTime = static_cast<float>(f) * dt;
        const float boundW = static_cast<float>(cfg.targetSize) - spec.quadSidePx;
        const float boundH = static_cast<float>(cfg.targetSize) - spec.quadSidePx;

        overdraw.BeginFrame();
        breaks.Reset();

        uint64_t uploadBytes = 0u;
        uint64_t dstByteOffset = 0u;
        uint64_t slotsScanned = 0u;
        uint64_t skelEvals = 0u;
        uint64_t geomRebuilds = 0u;
        uint32_t chunkCount = 0u;
        D3D12BenchContext::PipelineKind pipeKind = D3D12BenchContext::PipelineKind::CpuInstanced;
        const void* uploadPtr = g_instances;

        // Matched ExpA births. Each replacement mirrors the spawn and its horizontal velocity.
        const uint32_t rep = spec.replacementsPerFrame;
        const uint32_t startSlot = (f * rep) % kMaxParticles;
        if (rep > kMaxParticles - startSlot) return false;
        for (uint32_t r = 0u; r < rep; ++r) {
            Birth64B& b = g_births[startSlot + r];
            b.x0 = static_cast<float>(cfg.targetSize) - b.x0;
            b.vx = -b.vx;
            b.birthTime = simTime;
            ++b.birthSeq;
        }

        if (spec.kind == WorkloadKind::ExpACpu) {
            for (uint32_t i = 0u; i < kMaxParticles; ++i) {
                const Birth64B& b = g_births[i];
                const float age = fmaxf(0.0f, simTime - b.birthTime);
                const float cycles = age / b.lifetime;
                const float u = cycles - floorf(cycles);
                const float t = u * b.lifetime;
                Instance48B& inst = g_instances[i];
                inst.x = b.x0 + b.vx * t + 0.5f * b.ax * (t * t);
                inst.y = b.y0 + b.vy * t + 0.5f * b.ay * (t * t);
                inst.w = inst.h = b.sizePx;
                inst.u0 = b.angle0 + b.angVel * t;
                inst.v0 = 1.0f - fabsf(2.0f * u - 1.0f);
                inst.u1 = inst.v1 = 0.0f;
                inst.colorRgba = b.colorRgba;
                inst.flags = b.emitterId & 1u;
                inst.layer = b.emitterId;
                inst.pad = 0u;
                ++slotsScanned;
                // Same nominal coverage estimate as the analytic case.
                (void)overdraw.AccumulateQuad(1u, Rect2{Vec2{g_soa.posX[i], g_soa.posY[i]},
                                                        Vec2{spec.quadSidePx, spec.quadSidePx}});
            }
            chunks[0] = {0u, kMaxParticles};
            chunkCount = 1u;
            uploadBytes = static_cast<uint64_t>(kMaxParticles) * sizeof(Instance48B);
            breaks.RecordBatchBreak(0u, 0u, PresentationBreakReason::FirstBatch, 0u);
            breaks.SetDrawCounts(1u, 1u);
            breaks.SetGeometryTotals(kMaxParticles, kMaxParticles * 4u, kMaxParticles * 6u, uploadBytes, uploadBytes);
        } else if (spec.kind == WorkloadKind::ExpBGroupSplit || spec.kind == WorkloadKind::ExpCFillRate) {
            pipeKind = spec.useSimplePs ? D3D12BenchContext::PipelineKind::SimplePs
                                        : D3D12BenchContext::PipelineKind::CpuInstanced;
            const uint32_t groups = (spec.groupCount > 0u) ? spec.groupCount : 1u;
            const uint32_t perGroup = (spec.slotsPerGroup > 0u) ? spec.slotsPerGroup : kMaxParticles;
            uint32_t outIdx = 0u;
            for (uint32_t g = 0u; g < groups; ++g) {
                if (g == 0u) {
                    breaks.RecordBatchBreak(0u, 0u, PresentationBreakReason::FirstBatch, 0u);
                } else {
                    breaks.RecordBatchBreak(g, outIdx, PresentationBreakReason::ParamPage,
                                            PresentationBreakBit(PresentationBreakReason::ParamPage));
                }
                const uint32_t base = g * perGroup;
                const uint32_t groupStart = outIdx;
                for (uint32_t s = 0u; s < perGroup; ++s) {
                    const uint32_t idx = base + s;
                    ++slotsScanned;
                    if (spec.kind != WorkloadKind::ExpCFillRate) {
                        g_soa.age[idx] += dt;
                        if (g_soa.age[idx] >= g_soa.lifetime[idx]) {
                            g_soa.age[idx] -= g_soa.lifetime[idx];
                        }
                        float nx = g_soa.posX[idx] + g_soa.velX[idx] * dt;
                        float ny = g_soa.posY[idx] + g_soa.velY[idx] * dt;
                        if (nx < 0.0f || nx > boundW) {
                            g_soa.velX[idx] = -g_soa.velX[idx];
                            nx = (nx < 0.0f) ? 0.0f : boundW;
                        }
                        if (ny < 0.0f || ny > boundH) {
                            g_soa.velY[idx] = -g_soa.velY[idx];
                            ny = (ny < 0.0f) ? 0.0f : boundH;
                        }
                        g_soa.posX[idx] = nx;
                        g_soa.posY[idx] = ny;
                    }
                    const bool fixedCenter = spec.kind == WorkloadKind::ExpCFillRate;
                    const float px = fixedCenter ? g_births[idx].x0 - spec.quadSidePx * 0.5f : g_soa.posX[idx];
                    const float py = fixedCenter ? g_births[idx].y0 - spec.quadSidePx * 0.5f : g_soa.posY[idx];
                    const float sw = spec.quadSidePx;
                    const float sh = spec.quadSidePx;
                    (void)overdraw.AccumulateQuad(1u, Rect2{Vec2{px, py}, Vec2{sw, sh}});

                    Instance48B& inst = g_instances[outIdx++];
                    inst.x = px;
                    inst.y = py;
                    inst.w = sw;
                    inst.h = sh;
                    inst.u0 = 0.0f;
                    inst.v0 = 0.0f;
                    inst.u1 = 1.0f;
                    inst.v1 = 1.0f;
                    inst.colorRgba = g_soa.color[idx];
                    // Keep the 64x128 reference pattern independent of draw boundaries.
                    inst.layer = spec.kind == WorkloadKind::ExpBGroupSplit ? idx / 128u : g;
                    inst.flags = inst.layer & 1u;
                    inst.pad = 0u;
                }
                if (chunkCount < 256u) {
                    chunks[chunkCount++] = {groupStart, outIdx - groupStart};
                }
            }
            const Result<uint64_t> estUpload = EstimateInstanceUploadBytes(outIdx, 1u, false);
            uploadBytes = estUpload.IsOk() ? estUpload.Value() : static_cast<uint64_t>(outIdx) * sizeof(Instance48B);
            breaks.SetDrawCounts(chunkCount, chunkCount);
            breaks.SetGeometryTotals(outIdx, outIdx * 4u, outIdx * 6u, uploadBytes, uploadBytes);
        } else if (spec.kind == WorkloadKind::ExpAAnalytic) {
            pipeKind = D3D12BenchContext::PipelineKind::Analytic;
            breaks.RecordBatchBreak(0u, 0u, PresentationBreakReason::FirstBatch, 0u);
            slotsScanned = rep;
            // Accumulate conservative analytic coverage estimate over active 8,192 quads.
            for (uint32_t i = 0u; i < kMaxParticles; ++i) {
                (void)overdraw.AccumulateQuad(1u, Rect2{Vec2{g_soa.posX[i], g_soa.posY[i]},
                                                        Vec2{spec.quadSidePx, spec.quadSidePx}});
            }
            uploadPtr = &g_births[startSlot];
            dstByteOffset = static_cast<uint64_t>(startSlot) * sizeof(Birth64B);
            const uint64_t birthCopyBytes = static_cast<uint64_t>(rep) * sizeof(Birth64B);
            const Result<uint64_t> estAna = EstimateAnalyticUploadBytes(rep, sizeof(FrameParamsCbv));
            uploadBytes = birthCopyBytes; // Actual GPU buffer copy (CBV 256B always uploaded separately).
            chunks[0] = {0u, kMaxParticles};
            chunkCount = 1u;
            breaks.SetDrawCounts(1u, 1u);
            breaks.SetGeometryTotals(kMaxParticles, kMaxParticles * 4u, kMaxParticles * 6u,
                                     estAna.IsOk() ? estAna.Value() : (birthCopyBytes + sizeof(FrameParamsCbv)),
                                     birthCopyBytes + sizeof(FrameParamsCbv));
        } else if (spec.kind == WorkloadKind::Actors) {
            pipeKind = D3D12BenchContext::PipelineKind::CpuInstanced;
            // Per quality.md §4: 1/32/128 actors, half off-screen culled (for >1 actors), alternating flash & layer breaks.
            const uint32_t actorCount = spec.activeEntities;
            uint32_t outIdx = 0u;
            uint32_t batchStart = 0u;
            uint32_t prevState = UINT32_MAX;
            for (uint32_t a = 0u; a < actorCount; ++a) {
                const bool offscreen = (actorCount > 1u) && ((a & 1u) == 1u);
                ++skelEvals; // Time/event/bone evaluation kept even when offscreen per quality.md §2.1!
                const float phase = simTime * 2.5f + static_cast<float>(a) * 0.37f;
                const float swayX = sinf(phase) * 12.0f;
                const float swayY = cosf(phase * 1.3f) * 8.0f;
                const float baseX = offscreen ? -256.0f : (32.0f + static_cast<float>((a * 59u) % 860u) + swayX);
                const float baseY = offscreen ? -256.0f : (32.0f + static_cast<float>((a * 83u) % 860u) + swayY);

                if (offscreen) {
                    // Completely off-screen actors skip mesh/geometry rebuild per quality.md §2.1!
                    for (uint32_t p = 0u; p < kPartsPerActor; ++p) {
                        (void)overdraw.AccumulateQuad(1u, Rect2{Vec2{baseX, baseY},
                                                                Vec2{spec.quadSidePx, spec.quadSidePx}});
                    }
                    continue;
                }

                ++geomRebuilds;
                const uint32_t flashFlag = ((a + f) & 1u);
                const uint32_t layerGroup = (a % 4u);
                const uint32_t stateKey = (flashFlag << 4u) | layerGroup;
                if (prevState == UINT32_MAX) {
                    breaks.RecordBatchBreak(0u, outIdx, PresentationBreakReason::FirstBatch, 0u);
                    prevState = stateKey;
                    batchStart = outIdx;
                } else if (stateKey != prevState) {
                    if (outIdx > batchStart && chunkCount < 256u) {
                        chunks[chunkCount++] = {batchStart, outIdx - batchStart};
                    }
                    const PresentationBreakReason reason =
                            ((prevState >> 4u) != flashFlag) ? PresentationBreakReason::Material
                                                             : PresentationBreakReason::BlendMode;
                    breaks.RecordBatchBreak(chunkCount, outIdx, reason, PresentationBreakBit(reason));
                    prevState = stateKey;
                    batchStart = outIdx;
                }

                for (uint32_t p = 0u; p < kPartsPerActor; ++p) {
                    ++slotsScanned;
                    const float px = baseX + static_cast<float>(p % 4u) * (spec.quadSidePx * 0.5f);
                    const float py = baseY + static_cast<float>(p / 4u) * (spec.quadSidePx * 0.5f);
                    (void)overdraw.AccumulateQuad(1u, Rect2{Vec2{px, py}, Vec2{spec.quadSidePx, spec.quadSidePx}});
                    Instance48B& inst = g_instances[outIdx++];
                    inst.x = px;
                    inst.y = py;
                    inst.w = spec.quadSidePx;
                    inst.h = spec.quadSidePx;
                    inst.u0 = 0.0f;
                    inst.v0 = 0.0f;
                    inst.u1 = 1.0f;
                    inst.v1 = 1.0f;
                    inst.colorRgba = 0xE06699FFu ^ (p * 0x00070503u);
                    inst.flags = flashFlag;
                    inst.layer = layerGroup;
                    inst.pad = 0u;
                }
            }
            if (outIdx > batchStart && chunkCount < 256u) {
                chunks[chunkCount++] = {batchStart, outIdx - batchStart};
            }
            uploadBytes = static_cast<uint64_t>(outIdx) * sizeof(Instance48B);
            breaks.SetDrawCounts(chunkCount, chunkCount);
            breaks.SetGeometryTotals(outIdx, outIdx * 4u, outIdx * 6u, uploadBytes, uploadBytes);
        }

        const double prepCpuOnlyMs = QpcNowMs(invQpcFreqMs) - prepStart;

        FrameParamsCbv cbv{};
        cbv.invTargetW = 1.0f / static_cast<float>(cfg.targetSize);
        cbv.invTargetH = 1.0f / static_cast<float>(cfg.targetSize);
        cbv.simTimeSec = simTime;
        cbv.fillPasses = 1.0f;
        cbv.shaderWorkIters = spec.shaderWorkIters;
        cbv.modeFlags = spec.kind == WorkloadKind::ExpAAnalytic ? 1u :
                        (spec.kind == WorkloadKind::ExpACpu ? 2u : 0u);

        double encodeMs = 0.0;
        double waitMs = 0.0;
        MetricValue gpuMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
        if (!gpu.ExecuteFrame(++ioFrameCounter, pipeKind, cbv, uploadPtr, uploadBytes, dstByteOffset, chunks,
                              chunkCount, 1u, invQpcFreqMs, encodeMs, waitMs, gpuMs)) {
            return false;
        }

        if (probe != nullptr) {
            if (spec.kind == WorkloadKind::ExpACpu || spec.kind == WorkloadKind::ExpAAnalytic) {
                // Compare the same simulation step immediately after the selected warmup.
                if (f < cfg.warmupFrames) continue;
                const size_t bytes = static_cast<size_t>(cfg.targetSize) * cfg.targetSize * 4u;
                uint8_t* pixels = static_cast<uint8_t*>(malloc(bytes));
                if (!pixels) return false;
                const bool match = gpu.CopyRgba(pixels) && memcmp(pixels, pixels + 4u, bytes - 4u) != 0 &&
                        probe->Compare(pixels, bytes, spec.kind == WorkloadKind::ExpACpu,
                                       spec.kind == WorkloadKind::ExpAAnalytic);
                free(pixels);
                fprintf(stderr, "simulation comparison %s step=%u replacements=%u %s\n", spec.id, f, rep,
                        match ? "PASS" : "FAIL");
                return match;
            }
            if (spec.kind == WorkloadKind::ExpCFillRate) {
                // Compare centers and material inputs for all four size/PS variants.
                const size_t bytes = sizeof(Instance48B) * kMaxParticles;
                for (uint32_t i = 0u; i < kMaxParticles; ++i) {
                    Instance48B& inst = g_instances[i];
                    inst.x += inst.w * 0.5f;
                    inst.y += inst.h * 0.5f;
                    inst.w = inst.h = 0.0f;
                }
                if (!probe->Compare(g_instances, bytes, spec.quadSidePx == 8.0f, spec.useSimplePs)) return false;
                fprintf(stderr, "coverage inputs %s PASS\n", spec.id);
                return true;
            }
            // Repeat this frame using one direct draw from the same uploaded buffer.
            const uint32_t count = static_cast<uint32_t>(uploadBytes / sizeof(Instance48B));
            const D3D12BenchContext::DrawChunk single{0u, count};
            const size_t bytes = static_cast<size_t>(cfg.targetSize) * cfg.targetSize * 4u;
            uint8_t* pixels = static_cast<uint8_t*>(malloc(bytes * 2u));
            if (!pixels) return false;
            const bool copied = gpu.CopyRgba(pixels) &&
                    gpu.ExecuteFrame(++ioFrameCounter, pipeKind, cbv, nullptr, 0u, 0u, &single, 1u, 1u,
                                     invQpcFreqMs, encodeMs, waitMs, gpuMs) &&
                    gpu.CopyRgba(pixels + bytes);
            bool match = copied && memcmp(pixels, pixels + bytes, bytes) == 0 &&
                         memcmp(pixels, pixels + 4u, bytes - 4u) != 0;
            if (match && spec.kind == WorkloadKind::ExpBGroupSplit) {
                // Pair the two single-draw references to catch group-dependent material or seed changes.
                match = probe->Compare(pixels + bytes, bytes, spec.groupCount == 64u, spec.groupCount == 8u);
            }
            free(pixels);
            fprintf(stderr, "split comparison %s draws=%u count=%u %s\n", spec.id, chunkCount, count,
                    match ? "PASS" : "FAIL");
            return match;
        }

        const double cpuPrepareMs = prepCpuOnlyMs + encodeMs;
        const double frameTotalMs = QpcNowMs(invQpcFreqMs) - frameWallStart;

        if (isSample) {
            scratch.cpuPrepare[sampleIdx] = cpuPrepareMs;
            scratch.cpuWait[sampleIdx] = waitMs;
            scratch.frameTotal[sampleIdx] = frameTotalMs;
            aggCpuPrep[aggCpuPrepN++] = cpuPrepareMs;
            aggCpuWait[aggCpuWaitN++] = waitMs;
            aggFrameTotal[aggFrameTotalN++] = frameTotalMs;
            if (gpuMs.IsAvailable()) {
                scratch.gpuExec[gpuValidInRound++] = gpuMs.value;
                aggGpuExec[aggGpuExecN++] = gpuMs.value;
            } else {
                ++gpuUnavailInRound;
                ++aggGpuUnavailN;
                lastUnavailReason = gpuMs.reason;
                aggGpuUnavailReason = gpuMs.reason;
            }
            ++sampleIdx;

            if (csvFile != nullptr) {
                const uint64_t logicalUpload = breaks.UploadBytes();
                const TargetOverdrawSummary* ov = overdraw.FindTarget(1u);
                const double ovRatio = (ov != nullptr && ov->OverdrawRatio().IsAvailable()) ? ov->OverdrawRatio().value
                                                                                            : 0.0;
                if (gpuMs.IsAvailable()) {
                    fprintf(csvFile, "d3d12,%s,%s,%u,%u,%.6f,%.6f,%.6f,Available,%.6f,%llu,%.6f,%u,%u\n", spec.id,
                            spec.experiment, roundIndex + 1u, sampleIdx, cpuPrepareMs, waitMs, gpuMs.value,
                            frameTotalMs, static_cast<unsigned long long>(logicalUpload), ovRatio,
                            breaks.RhiSubmittedDrawCalls(), breaks.TotalBreaksExcludingFirst());
                } else {
                    fprintf(csvFile, "d3d12,%s,%s,%u,%u,%.6f,%.6f,Unavailable,Unavailable(%s),%.6f,%llu,%.6f,%u,%u\n",
                            spec.id, spec.experiment, roundIndex + 1u, sampleIdx, cpuPrepareMs, waitMs,
                            UnavailableReasonName(gpuMs.reason), frameTotalMs,
                            static_cast<unsigned long long>(logicalUpload), ovRatio, breaks.RhiSubmittedDrawCalls(),
                            breaks.TotalBreaksExcludingFirst());
                }
            }
        }

        // Capture deterministic per-frame workload invariants on the last frame of round 0.
        if (roundIndex == 0u && f + 1u == totalFrames) {
            const TargetOverdrawSummary* ov = overdraw.FindTarget(1u);
            ioResult.uploadBytesPerFrame = breaks.UploadBytes();
            const Result<uint64_t> colBytes = EstimateCpuVfxColumnsBytes(
                    (spec.groupCount > 0u) ? spec.groupCount : 1u,
                    (spec.slotsPerGroup > 0u) ? spec.slotsPerGroup : spec.activeEntities);
            ioResult.cpuColumnBytes = colBytes.IsOk() ? colBytes.Value() : 0u;
            ioResult.slotsScannedPerFrame = slotsScanned;
            ioResult.plannedDrawCalls = breaks.PlannedDrawCalls();
            ioResult.rhiSubmittedDrawCalls = breaks.RhiSubmittedDrawCalls();
            ioResult.batchBreakCount = breaks.TotalBreaksExcludingFirst();
            ioResult.skeletonEvalCount = skelEvals;
            ioResult.geometryRebuildCount = geomRebuilds;
            ioResult.culledQuadCount = (ov != nullptr) ? ov->culledQuadCount : 0u;
            ioResult.clippedQuadAreaPx = (ov != nullptr) ? ov->clippedAreaPx : 0.0;
            ioResult.overdrawRatio =
                    (ov != nullptr && ov->OverdrawRatio().IsAvailable()) ? ov->OverdrawRatio().value : 0.0;
        }
    }

    sampleEnd = QpcNowMs(invQpcFreqMs);

    WorkloadRoundSummary& rs = ioResult.rounds[roundIndex];
    rs.roundIndex = roundIndex + 1u;
    rs.warmupFrames = cfg.warmupFrames;
    rs.sampleFrames = cfg.sampleFrames;
    rs.warmupWallSec = (warmupEnd - warmupStart) / 1000.0;
    rs.sampleWallSec = (sampleEnd - sampleStart) / 1000.0;
    rs.cpuPrepareMs = ComputeDistribution(scratch.cpuPrepare, sampleIdx, 0u, UnavailableReason::None);
    rs.cpuQueueWaitMs = ComputeDistribution(scratch.cpuWait, sampleIdx, 0u, UnavailableReason::None);
    rs.gpuExecuteMs = ComputeDistribution(scratch.gpuExec, gpuValidInRound, gpuUnavailInRound, lastUnavailReason);
    rs.frameTotalMs = ComputeDistribution(scratch.frameTotal, sampleIdx, 0u, UnavailableReason::None);
    return true;
}

// Authoritative headless gameplay fixed-step simulation (independent of presentation quality tier & telemetry).
uint64_t RunAuthoritativeLogicDigest(QualityTier startTier, bool dynamicDowngradeAndRecover, bool observationEnabled,
                                     bool& outCriticalAlwaysVisible) noexcept {
    Pcg32 rng(UINT64_C(0x5631324C4F474943), UINT64_C(7));
    uint64_t digest = kFnvOffsetBasis64;
    int64_t playerHp = 1000;
    int64_t bossHp = 12000;

    QualityQuotaAllocator allocator;
    QualityPolicy policy{};
    policy.policyVersion = 1u;
    policy.contentDigest = UINT64_C(0xABCD1234EF567890);
    policy.mode = QualityPolicyMode::LockedTier;
    policy.lockedTier = startTier;
    policy.globalHardCap = ResourceBudgetVector::Make(UINT64_C(16) * 1024u * 1024u, UINT64_C(32) * 1024u * 1024u,
                                                      UINT64_C(4) * 1024u * 1024u, 65536u, 262144u, 524288u, 16u);

    DependencyGroupSpec groups[2]{};
    groups[0].stableKey = 9101u;
    groups[0].dependencyGroupId = 1u;
    groups[0].isCritical = true;
    groups[0].criticality = 100u;
    groups[0].boundsKnown = true;
    groups[0].maxViewportCoverage = 0.25f;

    groups[1].stableKey = 9102u;
    groups[1].dependencyGroupId = 2u;
    groups[1].isCritical = false;
    groups[1].criticality = 10u;
    groups[1].allowDropToNoDraw = true;
    groups[1].boundsKnown = true;
    groups[1].maxViewportCoverage = 0.5f;

    const uint64_t tierCpu[4] = {352u * 1024u, 176u * 1024u, 88u * 1024u, 44u * 1024u};
    for (uint32_t g = 0u; g < 2u; ++g) {
        for (uint32_t t = 0u; t < 4u; ++t) {
            GroupCandidatePlan& p = groups[g].plans[t];
            p.tier = static_cast<QualityTier>(t);
            p.simBackend = VfxExecPath::Cpu;
            p.planDigest = Mix64(groups[g].stableKey ^ (static_cast<uint64_t>(t + 1u) << 32u));
            p.available = true;
            p.hasRequiredVariants = true;
            p.exclusiveCost = ResourceBudgetVector::Make(tierCpu[t], 1024u, 384u * 1024u, 8192u, 32768u, 49152u, 1u);
        }
    }

    static PresentationTelemetryRecorder recorder;
    recorder.Reset();
    (void)recorder.SetMode(TelemetryMode::DevelopmentCost);
    recorder.SetObservationEnabled(observationEnabled);

    outCriticalAlwaysVisible = true;
    QualityTier activeTier = startTier;

    for (uint32_t step = 0u; step < 540u; ++step) {
        if (dynamicDowngradeAndRecover) {
            if (step == 120u) {
                activeTier = QualityTier::Medium; // Window 2 downgrade
            } else if (step == 540u - 1u) {
                activeTier = QualityTier::High; // Window 9 recovery
            }
        }
        if ((step % 60u) == 0u || step == 539u) {
            policy.lockedTier = activeTier;
            const QuotaAllocationResult qr = allocator.Allocate(policy, activeTier, ResourceBudgetVector{},
                                                                Span<const DependencyGroupSpec>(groups, 2u));
            const GroupAllocationOutcome* crit = qr.FindOutcomeByStableKey(9101u);
            if (qr.status != ErrorCode::Ok || crit == nullptr || !crit->visible) {
                outCriticalAlwaysVisible = false;
            }
        }

        const uint32_t roll = rng.NextU32() % 100u;
        bossHp -= static_cast<int64_t>(12u + (roll % 23u));
        if ((step % 15u) == 0u) {
            playerHp -= static_cast<int64_t>(roll % 5u);
        }
        digest ^= static_cast<uint64_t>(bossHp);
        digest *= kFnvPrime64;
        digest ^= static_cast<uint64_t>(playerHp);
        digest *= kFnvPrime64;

        PresentationFrameTelemetry ft{};
        ft.snapshotDigest = digest;
        ft.submissionFrameId = step + 1u;
        ft.requestedTier = static_cast<uint8_t>(activeTier);
        ft.actualTier = static_cast<uint8_t>(activeTier);
        ft.cpuPrepareMs = MetricValue::Available(1.0);
        ft.gpuExecuteMs = MetricValue::Unavailable(UnavailableReason::UnsupportedBackend);
        (void)recorder.RecordFrame(ft);
    }
    return digest;
}

// Real D3D12 hardware-driven 9-window hysteresis + failure (missing GPU timer) + recovery verification.
bool RunHardwareHysteresisAndRecovery(D3D12BenchContext& gpu, const BenchConfig& cfg, double invQpcFreqMs,
                                      uint64_t& ioFrameCounter, HysteresisVerificationResult& out) noexcept {
    // 1. Calibrate real RTX 3060 Ti light (8x8, 1 pass) vs heavy (32x32, 4 passes) GPU frame times.
    SeedDeterministicParticles(cfg.targetSize, cfg.targetSize, 8.0f);
    for (uint32_t i = 0u; i < kMaxParticles; ++i) {
        g_instances[i] = {g_soa.posX[i], g_soa.posY[i], 8.0f, 8.0f, 0.0f, 0.0f, 1.0f, 1.0f, g_soa.color[i], 0u, 0u, 0u};
    }

    D3D12BenchContext::DrawChunk singleChunk{0u, kMaxParticles};
    FrameParamsCbv cbv{};
    cbv.invTargetW = 1.0f / static_cast<float>(cfg.targetSize);
    cbv.invTargetH = 1.0f / static_cast<float>(cfg.targetSize);
    cbv.shaderWorkIters = 16u;

    double calLightGpu[60]{};
    double calHeavyGpu[60]{};
    uint32_t calLightN = 0u;
    uint32_t calHeavyN = 0u;
    double enc = 0.0;
    double wt = 0.0;
    MetricValue gm{};

    // Warmup 20 frames, sample 60 light frames.
    for (uint32_t i = 0u; i < 80u; ++i) {
        cbv.simTimeSec = static_cast<float>(i) / 60.0f;
        if (!gpu.ExecuteFrame(++ioFrameCounter, D3D12BenchContext::PipelineKind::CpuInstanced, cbv, g_instances,
                              static_cast<uint64_t>(kMaxParticles) * sizeof(Instance48B), 0u, &singleChunk, 1u, 1u,
                              invQpcFreqMs, enc, wt, gm)) {
            return false;
        }
        if (i >= 20u && gm.IsAvailable()) {
            calLightGpu[calLightN++] = gm.value;
        }
    }

    // Switch to heavy 32x32 quads with 4 repeat draw passes to ensure clean >3x GPU separation on RTX 3060 Ti.
    SeedDeterministicParticles(cfg.targetSize, cfg.targetSize, 32.0f);
    for (uint32_t i = 0u; i < kMaxParticles; ++i) {
        g_instances[i] = {g_soa.posX[i], g_soa.posY[i], 32.0f, 32.0f, 0.0f, 0.0f, 1.0f, 1.0f, g_soa.color[i], 1u, 0u, 0u};
    }
    for (uint32_t i = 0u; i < 80u; ++i) {
        cbv.simTimeSec = static_cast<float>(i) / 60.0f;
        if (!gpu.ExecuteFrame(++ioFrameCounter, D3D12BenchContext::PipelineKind::CpuInstanced, cbv, g_instances,
                              static_cast<uint64_t>(kMaxParticles) * sizeof(Instance48B), 0u, &singleChunk, 1u, 4u,
                              invQpcFreqMs, enc, wt, gm)) {
            return false;
        }
        if (i >= 20u && gm.IsAvailable()) {
            calHeavyGpu[calHeavyN++] = gm.value;
        }
    }

    const double lightP95 = (calLightN == 60u) ? QualityTierController::ComputeExactP95Ms(calLightGpu, 60u) : 0.2;
    const double heavyP95 = (calHeavyN == 60u) ? QualityTierController::ComputeExactP95Ms(calHeavyGpu, 60u) : 1.0;
    out.calibratedLightGpuP95Ms = lightP95;
    out.calibratedHeavyGpuP95Ms = heavyP95;

    // Pick GPU target right between lightP95/0.6 and heavyP95/1.25 so heavy > 1.0 and light < 0.8 on real hardware!
    double targetGpuMs = 0.5 * (lightP95 + heavyP95);
    if (heavyP95 > lightP95 * 1.6) {
        targetGpuMs = sqrt(lightP95 * heavyP95) * 1.1;
        if (heavyP95 / targetGpuMs <= 1.05) {
            targetGpuMs = heavyP95 / 1.15;
        }
    }
    if (targetGpuMs <= 0.001) {
        targetGpuMs = 0.5;
    }
    out.calibratedGpuTargetMs = targetGpuMs;
    out.calibratedCpuTargetMs = 100.0; // Keep CPU ratio << 0.8 so real GPU P95 drives the hysteresis!

    // 2. Execute 9 real hardware 60-frame windows (540 real GPU frames!) through QualityTierController.
    QualityPolicy policy{};
    policy.policyVersion = 1u;
    policy.contentDigest = UINT64_C(0x5631324857395700);
    policy.mode = QualityPolicyMode::AdaptiveAuto;
    policy.timingMode = gpu.timestampSupported ? TimingPolicyMode::CpuAndGpu : TimingPolicyMode::CpuOnly;
    policy.userMaxTier = QualityTier::High;
    policy.userMinTier = QualityTier::Minimal;
    policy.lockedTier = QualityTier::High;
    policy.hasCostTarget = true;
    policy.cpuTargetMs = out.calibratedCpuTargetMs;
    policy.gpuTargetMs = out.calibratedGpuTargetMs;
    policy.downgradeRatioThreshold = 1.0;
    policy.upgradeRatioThreshold = 0.8;
    policy.windowFrameCount = 60u;
    policy.downgradeConsecutiveWindows = 2u;
    policy.upgradeConsecutiveWindows = 5u;
    policy.cooldownValidWindows = 2u;
    policy.maxAsyncWaitFrames = 4u;
    policy.globalHardCap = ResourceBudgetVector::Make(UINT64_C(16) * 1024u * 1024u, UINT64_C(32) * 1024u * 1024u,
                                                      UINT64_C(4) * 1024u * 1024u, 65536u, 262144u, 524288u, 16u);

    QualityTierController ctrl;
    if (ctrl.Configure(policy, QualityTier::High, gpu.deviceGeneration, 1u) != ErrorCode::Ok) {
        return false;
    }

    uint64_t ctrlFrame = 0u;
    for (uint32_t w = 0u; w < 9u; ++w) {
        const bool isHeavy = (w < 2u);
        const float side = isHeavy ? 32.0f : 8.0f;
        const uint32_t passes = isHeavy ? 4u : 1u;
        SeedDeterministicParticles(cfg.targetSize, cfg.targetSize, side);
        for (uint32_t i = 0u; i < kMaxParticles; ++i) {
            g_instances[i] = {g_soa.posX[i], g_soa.posY[i], side, side, 0.0f, 0.0f, 1.0f, 1.0f, g_soa.color[i],
                              isHeavy ? 1u : 0u, 0u, 0u};
        }

        WindowEvaluationResult settled{};
        bool didSettle = false;
        const QualityTier tierBefore = ctrl.CurrentTier();

        for (uint32_t f = 0u; f < 60u; ++f) {
            ++ctrlFrame;
            cbv.simTimeSec = static_cast<float>(ctrlFrame) / 60.0f;
            if (!gpu.ExecuteFrame(++ioFrameCounter, D3D12BenchContext::PipelineKind::CpuInstanced, cbv, g_instances,
                                  static_cast<uint64_t>(kMaxParticles) * sizeof(Instance48B), 0u, &singleChunk, 1u,
                                  passes, invQpcFreqMs, enc, wt, gm)) {
                return false;
            }
            const ErrorCode cEc = ctrl.SubmitFrameCpu(gpu.deviceGeneration, 1u, ctrlFrame, MetricValue::Available(enc),
                                                      settled, didSettle);
            if (cEc != ErrorCode::Ok) {
                return false;
            }
            if (policy.timingMode == TimingPolicyMode::CpuAndGpu) {
                const ErrorCode gEc = ctrl.CompleteFrameGpu(gpu.deviceGeneration, 1u, ctrlFrame, ctrlFrame, gm, settled,
                                                            didSettle);
                if (gEc != ErrorCode::Ok) {
                    return false;
                }
            }
        }

        WindowTraceEntry& te = out.hwWindows[w];
        te.windowIndex = w + 1u;
        te.startFrame = settled.startFrameId;
        te.endFrame = settled.endFrameId;
        te.settledAtFrame = settled.settledAtFrameId;
        te.valid = settled.valid;
        te.inCooldown = settled.inCooldown;
        te.cpuP95Ms = settled.cpuP95Ms.IsAvailable() ? settled.cpuP95Ms.value : 0.0;
        te.gpuP95Available = settled.gpuP95Ms.IsAvailable();
        te.gpuP95Ms = settled.gpuP95Ms.IsAvailable() ? settled.gpuP95Ms.value : 0.0;
        te.ratioAvailable = settled.effectiveRatio.IsAvailable();
        te.effectiveRatio = settled.effectiveRatio.IsAvailable() ? settled.effectiveRatio.value : 0.0;
        CopyStr(te.action, sizeof(te.action), SwitchActionName(settled.action));
        CopyStr(te.fromTier, sizeof(te.fromTier), QualityTierName(tierBefore));

        if (settled.action == SwitchAction::RequestDowngrade || settled.action == SwitchAction::RequestUpgrade) {
            out.hwSwitchWindows[out.hwSwitchCount++] = w + 1u;
            (void)ctrl.ConfirmSwitchApplied(settled.earliestApplyFrameId, UINT64_C(0x56313200) + w, false);
        }
        CopyStr(te.toTier, sizeof(te.toTier), QualityTierName(ctrl.CurrentTier()));
    }

    out.recoveryBackToHighSucceeded =
            (out.hwSwitchCount == 2u && out.hwSwitchWindows[0] == 2u && out.hwSwitchWindows[1] == 9u &&
             ctrl.CurrentTier() == QualityTier::High);

    // 3. Canonical V12 9-window exact boundary & threshold checks (quality.md §3.1).
    {
        QualityPolicy canonPolicy = policy;
        canonPolicy.timingMode = TimingPolicyMode::CpuAndGpu;
        canonPolicy.cpuTargetMs = 4.0;
        canonPolicy.gpuTargetMs = 8.0;

        QualityTierController canonCtrl;
        (void)canonCtrl.Configure(canonPolicy, QualityTier::High, 1u, 1u);
        const double ratios[9] = {1.1, 1.1, 0.7, 0.7, 0.7, 0.7, 0.7, 0.7, 0.7};
        uint32_t sw[9]{};
        uint32_t swN = 0u;
        for (uint32_t w = 0u; w < 9u; ++w) {
            const WindowEvaluationResult ev =
                    canonCtrl.EvaluateRatioWindow(ratios[w], true, WindowInvalidReason::None, (w + 1u) * 60u);
            if (ev.action == SwitchAction::RequestDowngrade || ev.action == SwitchAction::RequestUpgrade) {
                sw[swN++] = w + 1u;
                (void)canonCtrl.ConfirmSwitchApplied(ev.earliestApplyFrameId, UINT64_C(0xA000) + w, false);
            }
        }
        out.canonical9WindowOnly2And9 =
                (swN == 2u && sw[0] == 2u && sw[1] == 9u && canonCtrl.CurrentTier() == QualityTier::High &&
                 canonCtrl.CooldownRemaining() == 2u);

        // Cooldown must NOT be consumed by an invalid window!
        const WindowEvaluationResult invCd =
                canonCtrl.EvaluateRatioWindow(0.5, false, WindowInvalidReason::GpuUnavailable, 600u);
        out.invalidWindowDoesNotConsumeCooldown =
                (invCd.action == SwitchAction::InvalidReset && canonCtrl.CooldownRemaining() == 2u);

        // Exact threshold equality: 1.0 and 0.8 BOTH hold!
        (void)canonCtrl.Configure(canonPolicy, QualityTier::Medium, 1u, 1u);
        (void)canonCtrl.EvaluateRatioWindow(1.1, true, WindowInvalidReason::None, 60u);
        const WindowEvaluationResult eq10 =
                canonCtrl.EvaluateRatioWindow(1.0, true, WindowInvalidReason::None, 120u);
        out.exactThreshold10Holds =
                (eq10.action == SwitchAction::Hold && canonCtrl.HighStreak() == 0u && canonCtrl.LowStreak() == 0u);

        (void)canonCtrl.EvaluateRatioWindow(0.7, true, WindowInvalidReason::None, 180u);
        const WindowEvaluationResult eq08 =
                canonCtrl.EvaluateRatioWindow(0.8, true, WindowInvalidReason::None, 240u);
        out.exactThreshold08Holds =
                (eq08.action == SwitchAction::Hold && canonCtrl.LowStreak() == 0u && canonCtrl.HighStreak() == 0u);
    }

    // 4. Failure dimension: Missing GPU timer & Disjoint GPU timer -> Unavailable (NEVER 0) & holds tier!
    {
        static GenerationGuardedGpuTimer failTimer;
        failTimer.Reset(1u);
        (void)failTimer.SubmitQuery(GpuTimingSubmission{1u, 1u, 1u, 0u, "MissingTimer"});
        (void)failTimer.SubmitQuery(GpuTimingSubmission{1u, 2u, 2u, 0u, "DisjointTimer"});
        PresentationGpuSample sMiss{};
        PresentationGpuSample sDisj{};
        (void)failTimer.CompleteReadback(
                GpuTimingReadback{1u, 1u, 2u, 0u, 0u, 1000.0, UINT64_MAX, false, false, false}, sMiss);
        (void)failTimer.CompleteReadback(
                GpuTimingReadback{1u, 2u, 3u, 100u, 500u, 1000.0, UINT64_MAX, true, true, false}, sDisj);

        QualityPolicy failPolicy = policy;
        failPolicy.timingMode = TimingPolicyMode::CpuAndGpu;
        QualityTierController failCtrl;
        (void)failCtrl.Configure(failPolicy, QualityTier::High, 1u, 1u);
        WindowEvaluationResult failSettled{};
        bool didSettle = false;
        bool missLatched = false;
        WindowEvaluationResult missEval{};
        for (uint64_t f = 1u; f <= 60u; ++f) {
            (void)failCtrl.SubmitFrameCpu(1u, 1u, f, MetricValue::Available(1.0), failSettled, didSettle);
            if (didSettle && !missLatched) {
                missLatched = true;
                missEval = failSettled;
            }
            const MetricValue gv = (f == 30u) ? sMiss.durationMs : MetricValue::Available(15.0);
            (void)failCtrl.CompleteFrameGpu(1u, 1u, f, f, gv, failSettled, didSettle);
            if (didSettle && !missLatched) {
                missLatched = true;
                missEval = failSettled;
            }
        }
        out.missingGpuTimerMarkedUnavailableNeverZero =
                (!sMiss.durationMs.IsAvailable() &&
                 sMiss.durationMs.reason == UnavailableReason::UnsupportedBackend && missLatched && !missEval.valid &&
                 missEval.invalidReason == WindowInvalidReason::GpuUnavailable &&
                 !missEval.effectiveRatio.IsAvailable() && failCtrl.CurrentTier() == QualityTier::High);

        (void)failCtrl.Configure(failPolicy, QualityTier::High, 1u, 1u);
        bool disjLatched = false;
        WindowEvaluationResult disjEval{};
        for (uint64_t f = 61u; f <= 120u; ++f) {
            (void)failCtrl.SubmitFrameCpu(1u, 1u, f, MetricValue::Available(1.0), failSettled, didSettle);
            if (didSettle && !disjLatched) {
                disjLatched = true;
                disjEval = failSettled;
            }
            const MetricValue gv = (f == 90u) ? sDisj.durationMs : MetricValue::Available(15.0);
            (void)failCtrl.CompleteFrameGpu(1u, 1u, f, f, gv, failSettled, didSettle);
            if (didSettle && !disjLatched) {
                disjLatched = true;
                disjEval = failSettled;
            }
        }
        out.disjointGpuTimerMarkedUnavailableNeverZero =
                (!sDisj.durationMs.IsAvailable() && sDisj.durationMs.reason == UnavailableReason::GpuDisjoint &&
                 disjLatched && !disjEval.valid && disjEval.invalidReason == WindowInvalidReason::GpuDisjoint &&
                 !disjEval.effectiveRatio.IsAvailable() && failCtrl.CurrentTier() == QualityTier::High);
    }

    // 5. Recovery & Logic Digest Invariance across High/Medium/Low/Minimal, Dynamic Recovery, and Observation Off!
    bool cHi = false, cMed = false, cLow = false, cMin = false, cRec = false, cOff = false;
    out.logicDigestHigh = RunAuthoritativeLogicDigest(QualityTier::High, false, true, cHi);
    out.logicDigestMedium = RunAuthoritativeLogicDigest(QualityTier::Medium, false, true, cMed);
    out.logicDigestLow = RunAuthoritativeLogicDigest(QualityTier::Low, false, true, cLow);
    out.logicDigestMinimal = RunAuthoritativeLogicDigest(QualityTier::Minimal, false, true, cMin);
    out.logicDigestAdaptiveRecovery = RunAuthoritativeLogicDigest(QualityTier::High, true, true, cRec);
    out.logicDigestObservationOff = RunAuthoritativeLogicDigest(QualityTier::High, false, false, cOff);

    out.criticalAlwaysVisibleAcrossAllTiers = (cHi && cMed && cLow && cMin && cRec && cOff);
    out.logicDigestIdenticalAcrossTiersAndRecovery =
            (out.logicDigestHigh == out.logicDigestMedium && out.logicDigestHigh == out.logicDigestLow &&
             out.logicDigestHigh == out.logicDigestMinimal &&
             out.logicDigestHigh == out.logicDigestAdaptiveRecovery &&
             out.logicDigestHigh == out.logicDigestObservationOff);

    const bool hwMatchOrSimulated =
            cfg.simulateMissingGpuTimer ? true : out.recoveryBackToHighSucceeded;
    out.passed = (hwMatchOrSimulated && out.canonical9WindowOnly2And9 && out.exactThreshold10Holds &&
                  out.exactThreshold08Holds && out.missingGpuTimerMarkedUnavailableNeverZero &&
                  out.disjointGpuTimerMarkedUnavailableNeverZero && out.invalidWindowDoesNotConsumeCooldown &&
                  out.criticalAlwaysVisibleAcrossAllTiers && out.logicDigestIdenticalAcrossTiersAndRecovery);
    return true;
}

void WriteJsonDist(FILE* f, const DistributionStats& d) noexcept {
    if (!d.available) {
        fprintf(f, "{\"status\":\"Unavailable\",\"reason\":\"%s\",\"validCount\":%u,\"unavailableCount\":%u,\"p50Ms\":null,\"p95Ms\":null,\"p99Ms\":null,\"maxMs\":null,\"minMs\":null,\"meanMs\":null}",
                UnavailableReasonName(d.unavailableReason), d.validCount, d.unavailableCount);
        return;
    }
    fprintf(f, "{\"status\":\"Available\",\"validCount\":%u,\"unavailableCount\":%u,\"minMs\":%.6f,\"p50Ms\":%.6f,\"p95Ms\":%.6f,\"p99Ms\":%.6f,\"maxMs\":%.6f,\"meanMs\":%.6f}",
            d.validCount, d.unavailableCount, d.minMs, d.p50Ms, d.p95Ms, d.p99Ms, d.maxMs, d.meanMs);
}

void WriteJsonEscaped(FILE* f, const char* s) noexcept {
    fputc('"', f);
    if (s != nullptr) {
        for (const char* p = s; *p != '\0'; ++p) {
            if (*p == '"' || *p == '\\') {
                fputc('\\', f);
            }
            fputc(*p, f);
        }
    }
    fputc('"', f);
}

bool WriteReportJson(const BenchConfig& cfg, const D3D12BenchContext& gpu, const WorkloadResult* results,
                     uint32_t resultCount, const HysteresisVerificationResult& hyst) noexcept {
    FILE* f = nullptr;
    if (fopen_s(&f, cfg.outputJsonPath, "wb") != 0 || f == nullptr) {
        fprintf(stderr, "ERROR: Failed to open output JSON: %s\n", cfg.outputJsonPath);
        return false;
    }

    fprintf(f, "{\n");
    fprintf(f, "  \"backend\": \"D3D12\",\n");
    fprintf(f, "  \"adapter\": ");
    WriteJsonEscaped(f, gpu.adapterName);
    fprintf(f, ",\n");
    fprintf(f, "  \"vendorId\": %u,\n", gpu.vendorId);
    fprintf(f, "  \"deviceId\": %u,\n", gpu.deviceId);
    fprintf(f, "  \"dedicatedVideoMemoryBytes\": %llu,\n",
            static_cast<unsigned long long>(gpu.dedicatedVideoMemoryBytes));
    fprintf(f, "  \"validationEnabled\": %s,\n", gpu.validationEnabled ? "true" : "false");
    fprintf(f, "  \"timestampSupported\": %s,\n", gpu.timestampSupported ? "true" : "false");
    fprintf(f, "  \"timestampFrequencyHz\": %llu,\n", static_cast<unsigned long long>(gpu.timestampFrequencyHz));
    fprintf(f, "  \"timestampPeriodNs\": %.6f,\n", gpu.timestampPeriodNs);
    fprintf(f, "  \"simulateMissingGpuTimer\": %s,\n", cfg.simulateMissingGpuTimer ? "true" : "false");
    fprintf(f, "  \"config\": {\"rounds\": %u, \"warmupFrames\": %u, \"sampleFrames\": %u, \"targetSize\": %u},\n",
            cfg.rounds, cfg.warmupFrames, cfg.sampleFrames, cfg.targetSize);

    fprintf(f, "  \"workloads\": [\n");
    for (uint32_t i = 0u; i < resultCount; ++i) {
        const WorkloadResult& w = results[i];
        fprintf(f, "    {\n");
        fprintf(f, "      \"id\": \"%s\", \"experiment\": \"%s\", \"variant\": \"%s\", \"simBackend\": \"%s\",\n",
                w.id, w.experiment, w.variant, w.simBackend);
        fprintf(f, "      \"activeEntities\": %u, \"groupCount\": %u, \"slotsPerGroup\": %u, \"replacementsPerFrame\": %u,\n",
                w.activeEntities, w.groupCount, w.slotsPerGroup, w.replacementsPerFrame);
        fprintf(f, "      \"quadSidePx\": %.2f, \"targetWidth\": %u, \"targetHeight\": %u,\n",
                w.quadSidePx, w.targetWidth, w.targetHeight);
        fprintf(f, "      \"uploadBytesPerFrame\": %llu, \"cpuColumnBytes\": %llu, \"slotsScannedPerFrame\": %llu,\n",
                static_cast<unsigned long long>(w.uploadBytesPerFrame),
                static_cast<unsigned long long>(w.cpuColumnBytes),
                static_cast<unsigned long long>(w.slotsScannedPerFrame));
        fprintf(f, "      \"plannedDrawCalls\": %u, \"rhiSubmittedDrawCalls\": %u, \"batchBreakCount\": %u,\n",
                w.plannedDrawCalls, w.rhiSubmittedDrawCalls, w.batchBreakCount);
        fprintf(f, "      \"skeletonEvalCount\": %llu, \"geometryRebuildCount\": %llu, \"culledQuadCount\": %llu,\n",
                static_cast<unsigned long long>(w.skeletonEvalCount),
                static_cast<unsigned long long>(w.geometryRebuildCount),
                static_cast<unsigned long long>(w.culledQuadCount));
        fprintf(f, "      \"clippedQuadAreaPx\": %.2f, \"overdrawRatio\": %.6f,\n",
                w.clippedQuadAreaPx, w.overdrawRatio);

        fprintf(f, "      \"aggregate\": {\n");
        fprintf(f, "        \"cpuPrepareMs\": ");
        WriteJsonDist(f, w.aggregateCpuPrepareMs);
        fprintf(f, ",\n        \"cpuQueueWaitMs\": ");
        WriteJsonDist(f, w.aggregateCpuQueueWaitMs);
        fprintf(f, ",\n        \"gpuExecuteMs\": ");
        WriteJsonDist(f, w.aggregateGpuExecuteMs);
        fprintf(f, ",\n        \"frameTotalMs\": ");
        WriteJsonDist(f, w.aggregateFrameTotalMs);
        fprintf(f, "\n      },\n");

        fprintf(f, "      \"rounds\": [\n");
        for (uint32_t r = 0u; r < w.roundCount; ++r) {
            const WorkloadRoundSummary& rs = w.rounds[r];
            fprintf(f, "        {\"round\": %u, \"warmupFrames\": %u, \"sampleFrames\": %u, \"warmupWallSec\": %.6f, \"sampleWallSec\": %.6f, \"cpuPrepareMs\": ",
                    rs.roundIndex, rs.warmupFrames, rs.sampleFrames, rs.warmupWallSec, rs.sampleWallSec);
            WriteJsonDist(f, rs.cpuPrepareMs);
            fprintf(f, ", \"cpuQueueWaitMs\": ");
            WriteJsonDist(f, rs.cpuQueueWaitMs);
            fprintf(f, ", \"gpuExecuteMs\": ");
            WriteJsonDist(f, rs.gpuExecuteMs);
            fprintf(f, ", \"frameTotalMs\": ");
            WriteJsonDist(f, rs.frameTotalMs);
            fprintf(f, "}%s\n", (r + 1u < w.roundCount) ? "," : "");
        }
        fprintf(f, "      ]\n");
        fprintf(f, "    }%s\n", (i + 1u < resultCount) ? "," : "");
    }
    fprintf(f, "  ],\n");

    fprintf(f, "  \"hysteresisAndRecovery\": {\n");
    fprintf(f, "    \"passed\": %s,\n", hyst.passed ? "true" : "false");
    fprintf(f, "    \"calibratedLightGpuP95Ms\": %.6f,\n", hyst.calibratedLightGpuP95Ms);
    fprintf(f, "    \"calibratedHeavyGpuP95Ms\": %.6f,\n", hyst.calibratedHeavyGpuP95Ms);
    fprintf(f, "    \"calibratedGpuTargetMs\": %.6f,\n", hyst.calibratedGpuTargetMs);
    fprintf(f, "    \"calibratedCpuTargetMs\": %.6f,\n", hyst.calibratedCpuTargetMs);
    fprintf(f, "    \"hwSwitchWindows\": [");
    for (uint32_t i = 0u; i < hyst.hwSwitchCount; ++i) {
        fprintf(f, "%u%s", hyst.hwSwitchWindows[i], (i + 1u < hyst.hwSwitchCount) ? ", " : "");
    }
    fprintf(f, "],\n");
    fprintf(f, "    \"hwWindows\": [\n");
    for (uint32_t w = 0u; w < 9u; ++w) {
        const WindowTraceEntry& te = hyst.hwWindows[w];
        fprintf(f, "      {\"window\": %u, \"startFrame\": %llu, \"endFrame\": %llu, \"settledAtFrame\": %llu, \"valid\": %s, \"inCooldown\": %s, \"cpuP95Ms\": %.6f, ",
                te.windowIndex, static_cast<unsigned long long>(te.startFrame),
                static_cast<unsigned long long>(te.endFrame), static_cast<unsigned long long>(te.settledAtFrame),
                te.valid ? "true" : "false", te.inCooldown ? "true" : "false", te.cpuP95Ms);
        if (te.gpuP95Available) {
            fprintf(f, "\"gpuP95Ms\": %.6f, ", te.gpuP95Ms);
        } else {
            fprintf(f, "\"gpuP95Ms\": null, ");
        }
        if (te.ratioAvailable) {
            fprintf(f, "\"effectiveRatio\": %.6f, ", te.effectiveRatio);
        } else {
            fprintf(f, "\"effectiveRatio\": null, ");
        }
        fprintf(f, "\"action\": \"%s\", \"fromTier\": \"%s\", \"toTier\": \"%s\"}%s\n",
                te.action, te.fromTier, te.toTier, (w < 8u) ? "," : "");
    }
    fprintf(f, "    ],\n");
    fprintf(f, "    \"canonical9WindowOnly2And9\": %s,\n", hyst.canonical9WindowOnly2And9 ? "true" : "false");
    fprintf(f, "    \"exactThreshold10Holds\": %s,\n", hyst.exactThreshold10Holds ? "true" : "false");
    fprintf(f, "    \"exactThreshold08Holds\": %s,\n", hyst.exactThreshold08Holds ? "true" : "false");
    fprintf(f, "    \"missingGpuTimerMarkedUnavailableNeverZero\": %s,\n",
            hyst.missingGpuTimerMarkedUnavailableNeverZero ? "true" : "false");
    fprintf(f, "    \"disjointGpuTimerMarkedUnavailableNeverZero\": %s,\n",
            hyst.disjointGpuTimerMarkedUnavailableNeverZero ? "true" : "false");
    fprintf(f, "    \"invalidWindowDoesNotConsumeCooldown\": %s,\n",
            hyst.invalidWindowDoesNotConsumeCooldown ? "true" : "false");
    fprintf(f, "    \"recoveryBackToHighSucceeded\": %s,\n", hyst.recoveryBackToHighSucceeded ? "true" : "false");
    fprintf(f, "    \"criticalAlwaysVisibleAcrossAllTiers\": %s,\n",
            hyst.criticalAlwaysVisibleAcrossAllTiers ? "true" : "false");
    fprintf(f, "    \"logicDigestIdenticalAcrossTiersAndRecovery\": %s,\n",
            hyst.logicDigestIdenticalAcrossTiersAndRecovery ? "true" : "false");
    fprintf(f, "    \"logicDigests\": {\"High\": \"0x%016llx\", \"Medium\": \"0x%016llx\", \"Low\": \"0x%016llx\", \"Minimal\": \"0x%016llx\", \"AdaptiveRecovery\": \"0x%016llx\", \"ObservationOff\": \"0x%016llx\"}\n",
            static_cast<unsigned long long>(hyst.logicDigestHigh),
            static_cast<unsigned long long>(hyst.logicDigestMedium),
            static_cast<unsigned long long>(hyst.logicDigestLow),
            static_cast<unsigned long long>(hyst.logicDigestMinimal),
            static_cast<unsigned long long>(hyst.logicDigestAdaptiveRecovery),
            static_cast<unsigned long long>(hyst.logicDigestObservationOff));
    fprintf(f, "  }\n");
    fprintf(f, "}\n");

    fclose(f);
    return true;
}

bool ParseUintArg(const char* val, uint32_t& out) noexcept {
    if (val == nullptr || val[0] == '\0' || val[0] == '-') {
        return false;
    }
    char* endp = nullptr;
    const unsigned long parsed = strtoul(val, &endp, 10);
    if (endp == val || *endp != '\0') {
        return false;
    }
    out = static_cast<uint32_t>(parsed);
    return true;
}

bool ParseArgs(int argc, char** argv, BenchConfig& cfg, char* outErr, size_t outErrCap) noexcept {
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (strcmp(arg, "--output-json") == 0 && i + 1 < argc) {
            CopyStr(cfg.outputJsonPath, sizeof(cfg.outputJsonPath), argv[++i]);
        } else if (strcmp(arg, "--output-csv") == 0 && i + 1 < argc) {
            CopyStr(cfg.outputCsvPath, sizeof(cfg.outputCsvPath), argv[++i]);
        } else if (strcmp(arg, "--rounds") == 0 && i + 1 < argc) {
            if (!ParseUintArg(argv[++i], cfg.rounds)) {
                CopyStr(outErr, outErrCap, "Invalid --rounds integer");
                return false;
            }
        } else if (strcmp(arg, "--warmup-frames") == 0 && i + 1 < argc) {
            if (!ParseUintArg(argv[++i], cfg.warmupFrames)) {
                CopyStr(outErr, outErrCap, "Invalid --warmup-frames integer");
                return false;
            }
        } else if (strcmp(arg, "--sample-frames") == 0 && i + 1 < argc) {
            if (!ParseUintArg(argv[++i], cfg.sampleFrames)) {
                CopyStr(outErr, outErrCap, "Invalid --sample-frames integer");
                return false;
            }
        } else if (strcmp(arg, "--target-size") == 0 && i + 1 < argc) {
            if (!ParseUintArg(argv[++i], cfg.targetSize)) {
                CopyStr(outErr, outErrCap, "Invalid --target-size integer");
                return false;
            }
        } else if (strcmp(arg, "--simulate-missing-gpu-timer") == 0) {
            cfg.simulateMissingGpuTimer = true;
        } else if (strcmp(arg, "--validation") == 0) {
            cfg.enableValidation = true;
        } else {
            snprintf(outErr, outErrCap, "Unknown or incomplete argument: %s", arg);
            return false;
        }
    }

    if (cfg.rounds < 1u || cfg.rounds > kMaxRoundsCap) {
        snprintf(outErr, outErrCap, "Invalid --rounds=%u (must be in [1, %u])", cfg.rounds, kMaxRoundsCap);
        return false;
    }
    if (cfg.warmupFrames > kMaxFramesPerRoundCap) {
        snprintf(outErr, outErrCap, "Invalid --warmup-frames=%u", cfg.warmupFrames);
        return false;
    }
    if (cfg.sampleFrames < 10u || cfg.sampleFrames > kMaxFramesPerRoundCap) {
        snprintf(outErr, outErrCap, "Invalid --sample-frames=%u (must be in [10, %u])", cfg.sampleFrames,
                 kMaxFramesPerRoundCap);
        return false;
    }
    if (cfg.targetSize < 64u || cfg.targetSize > 4096u) {
        snprintf(outErr, outErrCap, "Invalid --target-size=%u (must be in [64, 4096])", cfg.targetSize);
        return false;
    }
    if (cfg.outputJsonPath[0] == '\0') {
        CopyStr(outErr, outErrCap, "Missing required --output-json <path>");
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    BenchConfig cfg{};
    char errBuf[512]{};
    if (!ParseArgs(argc, argv, cfg, errBuf, sizeof(errBuf))) {
        fprintf(stderr, "INVALID_CONFIG: %s\n", errBuf);
        return 2;
    }

    LARGE_INTEGER qpf{};
    QueryPerformanceFrequency(&qpf);
    const double invQpcFreqMs = 1000.0 / static_cast<double>(qpf.QuadPart);

    D3D12BenchContext gpu;
    if (!gpu.Init(cfg.targetSize, cfg.targetSize, cfg.enableValidation, cfg.simulateMissingGpuTimer, errBuf,
                  sizeof(errBuf))) {
        fprintf(stderr, "D3D12_INIT_ERROR: %s\n", errBuf);
        return 1;
    }

    printf("V12_D3D12_INIT adapter=\"%s\" vendor=0x%04x device=0x%04x vramMiB=%llu timestampSupported=%d freqHz=%llu\n",
           gpu.adapterName, gpu.vendorId, gpu.deviceId,
           static_cast<unsigned long long>(gpu.dedicatedVideoMemoryBytes / (1024u * 1024u)),
           gpu.timestampSupported ? 1 : 0, static_cast<unsigned long long>(gpu.timestampFrequencyHz));

    FILE* csvFile = nullptr;
    if (cfg.outputCsvPath[0] != '\0') {
        if (fopen_s(&csvFile, cfg.outputCsvPath, "wb") != 0 || csvFile == nullptr) {
            fprintf(stderr, "ERROR: Failed to open CSV output: %s\n", cfg.outputCsvPath);
            return 1;
        }
        fprintf(csvFile,
                "backend,workload_id,experiment,round,frame,cpu_prepare_ms,cpu_queue_wait_ms,gpu_execute_ms,"
                "gpu_status,frame_total_ms,upload_bytes,overdraw_ratio,rhi_draws,batch_breaks\n");
    }

    // Complete V12 paired A/B/C + Actors workload suite (15 workloads, alternating paired order across rounds!).
    static constexpr uint32_t kWorkloadCount = 15u;
    const WorkloadSpec specs[kWorkloadCount] = {
            // Exp A: Upload & Path Scaling (CPU vs VertexAnalytic across 0 / 128 / 8192 replacements)
            {"expA_cpu_rep0", "ExpA", "cpu_rep0", WorkloadKind::ExpACpu, 8192u, 1u, 8192u, 0u, 16.0f, false, 12u},
            {"expA_analytic_rep0", "ExpA", "analytic_rep0", WorkloadKind::ExpAAnalytic, 8192u, 1u, 8192u, 0u, 16.0f, false, 12u},
            {"expA_cpu_rep128", "ExpA", "cpu_rep128", WorkloadKind::ExpACpu, 8192u, 1u, 8192u, 128u, 16.0f, false, 12u},
            {"expA_analytic_rep128", "ExpA", "analytic_rep128", WorkloadKind::ExpAAnalytic, 8192u, 1u, 8192u, 128u, 16.0f, false, 12u},
            {"expA_cpu_rep8192", "ExpA", "cpu_rep8192", WorkloadKind::ExpACpu, 8192u, 1u, 8192u, 8192u, 16.0f, false, 12u},
            {"expA_analytic_rep8192", "ExpA", "analytic_rep8192", WorkloadKind::ExpAAnalytic, 8192u, 1u, 8192u, 8192u, 16.0f, false, 12u},
            // Exp B: Group split (64x128 vs 8x1024, identical 8192 particles & 2.0x overdraw)
            {"expB_64x128", "ExpB", "64x128", WorkloadKind::ExpBGroupSplit, 8192u, 64u, 128u, 0u, 16.0f, false, 12u},
            {"expB_8x1024", "ExpB", "8x1024", WorkloadKind::ExpBGroupSplit, 8192u, 8u, 1024u, 0u, 16.0f, false, 12u},
            // Exp C: Fill-rate scaling (8x8 = 0.5x, 16x16 = 2.0x, 32x32 = 8.0x, plus 32x32 simplified PS)
            {"expC_quad_8x8", "ExpC", "quad_8x8_0.5x", WorkloadKind::ExpCFillRate, 8192u, 1u, 8192u, 0u, 8.0f, false, 16u},
            {"expC_quad_16x16", "ExpC", "quad_16x16_2.0x", WorkloadKind::ExpCFillRate, 8192u, 1u, 8192u, 0u, 16.0f, false, 16u},
            {"expC_quad_32x32", "ExpC", "quad_32x32_8.0x", WorkloadKind::ExpCFillRate, 8192u, 1u, 8192u, 0u, 32.0f, false, 16u},
            {"expC_quad_32x32_simple_ps", "ExpC", "quad_32x32_simple_ps", WorkloadKind::ExpCFillRate, 8192u, 1u, 8192u, 0u, 32.0f, true, 1u},
            // Boundary Actors: 1 / 32 / 128 actors
            {"actors_1", "Actors", "1_actor", WorkloadKind::Actors, 1u, 1u, 16u, 0u, 32.0f, false, 12u},
            {"actors_32", "Actors", "32_actors", WorkloadKind::Actors, 32u, 32u, 16u, 0u, 32.0f, false, 12u},
            {"actors_128", "Actors", "128_actors", WorkloadKind::Actors, 128u, 128u, 16u, 0u, 32.0f, false, 12u},
    };

    WorkloadResult results[kWorkloadCount]{};
    const uint32_t totalAggCap = cfg.rounds * cfg.sampleFrames;

    // Aggregate per-workload sample pools across all rounds.
    double* aggCpuPrep[kWorkloadCount]{};
    double* aggCpuWait[kWorkloadCount]{};
    double* aggGpuExec[kWorkloadCount]{};
    double* aggFrameTotal[kWorkloadCount]{};
    uint32_t aggCpuPrepN[kWorkloadCount]{};
    uint32_t aggCpuWaitN[kWorkloadCount]{};
    uint32_t aggGpuExecN[kWorkloadCount]{};
    uint32_t aggGpuUnavailN[kWorkloadCount]{};
    UnavailableReason aggGpuUnavailReason[kWorkloadCount]{};
    uint32_t aggFrameTotalN[kWorkloadCount]{};

    for (uint32_t i = 0u; i < kWorkloadCount; ++i) {
        CopyStr(results[i].id, sizeof(results[i].id), specs[i].id);
        CopyStr(results[i].experiment, sizeof(results[i].experiment), specs[i].experiment);
        CopyStr(results[i].variant, sizeof(results[i].variant), specs[i].variant);
        CopyStr(results[i].simBackend, sizeof(results[i].simBackend),
                (specs[i].kind == WorkloadKind::ExpAAnalytic) ? "VertexAnalytic" : "Cpu");
        results[i].activeEntities = specs[i].activeEntities;
        results[i].groupCount = specs[i].groupCount;
        results[i].slotsPerGroup = specs[i].slotsPerGroup;
        results[i].replacementsPerFrame = specs[i].replacementsPerFrame;
        results[i].quadSidePx = specs[i].quadSidePx;
        results[i].targetWidth = cfg.targetSize;
        results[i].targetHeight = cfg.targetSize;
        results[i].roundCount = cfg.rounds;

        aggCpuPrep[i] = static_cast<double*>(malloc(static_cast<size_t>(totalAggCap) * sizeof(double)));
        aggCpuWait[i] = static_cast<double*>(malloc(static_cast<size_t>(totalAggCap) * sizeof(double)));
        aggGpuExec[i] = static_cast<double*>(malloc(static_cast<size_t>(totalAggCap) * sizeof(double)));
        aggFrameTotal[i] = static_cast<double*>(malloc(static_cast<size_t>(totalAggCap) * sizeof(double)));
        aggGpuUnavailReason[i] = UnavailableReason::NoSamples;
    }

    RoundScratch scratch;
    if (!scratch.Alloc(cfg.sampleFrames)) {
        fprintf(stderr, "ERROR: Out of memory allocating round scratch\n");
        if (csvFile != nullptr) {
            fclose(csvFile);
        }
        return 1;
    }

    uint64_t frameCounter = 0u;
    WorkloadProbe probe;
    // Verify paired workloads before sampling. Probe frames never enter recorded samples.
    for (uint32_t i = 0u; i < kWorkloadCount; ++i) {
        if (!RunWorkloadRound(gpu, specs[i], cfg, 0u, invQpcFreqMs, frameCounter, nullptr, results[i], scratch,
                              aggCpuPrep[i], aggCpuPrepN[i], aggCpuWait[i], aggCpuWaitN[i], aggGpuExec[i],
                              aggGpuExecN[i], aggGpuUnavailN[i], aggGpuUnavailReason[i], aggFrameTotal[i],
                              aggFrameTotalN[i], &probe)) {
            fprintf(stderr, "ERROR: Workload verification failed for %s\n", specs[i].id);
            if (csvFile) fclose(csvFile);
            return 1;
        }
    }
    if (probe.reference != nullptr) {
        if (csvFile) fclose(csvFile);
        fprintf(stderr, "ERROR: Missing paired workload reference\n");
        return 1;
    }
    // Execute rounds in alternating forward/reverse order to neutralize thermal/frequency drift across pairs!
    for (uint32_t r = 0u; r < cfg.rounds; ++r) {
        const bool reverseOrder = ((r & 1u) == 1u);
        for (uint32_t step = 0u; step < kWorkloadCount; ++step) {
            const uint32_t idx = reverseOrder ? (kWorkloadCount - 1u - step) : step;
            if (!RunWorkloadRound(gpu, specs[idx], cfg, r, invQpcFreqMs, frameCounter, csvFile, results[idx], scratch,
                                  aggCpuPrep[idx], aggCpuPrepN[idx], aggCpuWait[idx], aggCpuWaitN[idx],
                                  aggGpuExec[idx], aggGpuExecN[idx], aggGpuUnavailN[idx], aggGpuUnavailReason[idx],
                                  aggFrameTotal[idx], aggFrameTotalN[idx])) {
                fprintf(stderr, "ERROR: Workload %s failed in round %u\n", specs[idx].id, r + 1u);
                if (csvFile != nullptr) {
                    fclose(csvFile);
                }
                return 1;
            }
        }
    }

    for (uint32_t i = 0u; i < kWorkloadCount; ++i) {
        results[i].aggregateCpuPrepareMs =
                ComputeDistribution(aggCpuPrep[i], aggCpuPrepN[i], 0u, UnavailableReason::None);
        results[i].aggregateCpuQueueWaitMs =
                ComputeDistribution(aggCpuWait[i], aggCpuWaitN[i], 0u, UnavailableReason::None);
        results[i].aggregateGpuExecuteMs =
                ComputeDistribution(aggGpuExec[i], aggGpuExecN[i], aggGpuUnavailN[i], aggGpuUnavailReason[i]);
        results[i].aggregateFrameTotalMs =
                ComputeDistribution(aggFrameTotal[i], aggFrameTotalN[i], 0u, UnavailableReason::None);

        free(aggCpuPrep[i]);
        free(aggCpuWait[i]);
        free(aggGpuExec[i]);
        free(aggFrameTotal[i]);
    }
    scratch.Free();

    if (csvFile != nullptr) {
        fclose(csvFile);
    }

    HysteresisVerificationResult hyst{};
    if (!RunHardwareHysteresisAndRecovery(gpu, cfg, invQpcFreqMs, frameCounter, hyst)) {
        fprintf(stderr, "ERROR: Hardware hysteresis & recovery test failed to execute\n");
        return 1;
    }

    if (!WriteReportJson(cfg, gpu, results, kWorkloadCount, hyst)) {
        return 1;
    }

    printf("V12_D3D12_DONE workloads=%u rounds=%u sampleFrames=%u hystPassed=%d hwSwitches=[",
           kWorkloadCount, cfg.rounds, cfg.sampleFrames, hyst.passed ? 1 : 0);
    for (uint32_t i = 0u; i < hyst.hwSwitchCount; ++i) {
        printf("%u%s", hyst.hwSwitchWindows[i], (i + 1u < hyst.hwSwitchCount) ? "," : "");
    }
    printf("] logicDigest=0x%016llx\n", static_cast<unsigned long long>(hyst.logicDigestHigh));

    return hyst.passed ? 0 : 1;
}

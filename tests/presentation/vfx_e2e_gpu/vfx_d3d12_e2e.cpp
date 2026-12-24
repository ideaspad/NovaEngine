// Live Windows D3D12 End-to-End GPU Verification for V01 & V07 (ADR-0012 zero STL).
// Covers all 5 dimensions: Normal, Boundary, Failure, Recovery, Real Perf.
// Runs live on physical D3D12 hardware with Debug Layer + GBV + DRED (--validation).

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "analytic/analytic_types.hpp"
#include "commands/command_encoder.hpp"
#include "compute/compute_types.hpp"
#include "d3d12_device.hpp"
#include "data/nef1_compiler.hpp"
#include "data/nef1_format.hpp"
#include "geometry.hpp"
#include "hash/hash.hpp"
#include "memory/allocator.hpp"
#include "particle_buffer.hpp"
#include "test_harness.hpp"
#include "vfx_compute.hpp"
#include "vfx_cpu_runtime.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::compute;
using namespace nova::rhi::test;
using namespace nova::render;
using namespace nova::render::geometry;
using namespace nova::vfx;
using namespace nova::vfx::analytic;
using namespace nova::vfx::compute;

// Canonical 4-node effect JSON (ab00000000000001, seed 424242, 120 Hz).
static const char* kFourNodeEffectJson = R"JSON({
  "schema": 2,
  "assetGuid": "ab00000000000001",
  "clock": "visual",
  "stepHz": 120,
  "seed": 424242,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10, "space": "local", "maxParticles": 1,
      "bursts": [{"time": 0, "count": 1}],
      "lifetime": 0.75, "size": [48, 48], "angularVelocity": 2,
      "alpha": [[0, 0], [0.5, 1], [1, 0]],
      "outputs": [{"kind": "quad", "order": -2, "material": "ab00000000000101", "texture": "ab00000000000201"}]
    },
    {
      "emitterId": 20, "space": "world", "maxParticles": 1,
      "bursts": [{"time": 0.0125, "count": 1}, {"time": 0.2625, "count": 2}],
      "lifetime": 0.25, "size": [16, 16], "velocity": [0, -12], "speedLimit": 12,
      "outputs": [{"kind": "quad", "order": -1, "material": "ab00000000000102", "texture": "ab00000000000202"}]
    },
    {
      "emitterId": 30, "space": "world", "maxParticles": 2,
      "onDeath": {"source": 20, "count": 2, "inheritVelocity": 0.5},
      "lifetime": 0.25, "size": [3, 3], "velocity": [6, 0],
      "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}]
    },
    {
      "emitterId": 40, "space": "world", "maxParticles": 1,
      "bursts": [{"time": 0, "count": 1}],
      "lifetime": 0.5, "velocity": [120, 0],
      "outputs": [{"kind": "trail", "order": 1, "material": "ab00000000000102", "texture": "ab00000000000204",
                   "history": {"capacity": 32, "spacing": 1, "lifetime": 0.125, "width": 2, "keepTail": true}}]
    }
  ]
})JSON";

static const char* kExpectedFourNodeSha256 =
    "af7eac9417e902e748ad3b3b8d5224ee0b3254bd9f140ec7f0cc11e1aae9cadb";

[[nodiscard]] bool NearF(float a, float b, float eps = 1e-4f) noexcept {
    return fabsf(a - b) <= eps;
}

[[nodiscard]] bool IsFiniteDouble(double v) noexcept {
    return isfinite(v) != 0;
}

void EscapeJsonString(const char* src, size_t srcLen, char* dst, size_t dstCap) noexcept {
    if (dst == nullptr || dstCap == 0u) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    size_t out = 0u;
    const size_t limit = dstCap - 1u;
    for (size_t i = 0u; i < srcLen; ++i) {
        const unsigned char ch = static_cast<unsigned char>(src[i]);
        const char* esc = nullptr;
        char uBuf[7]{};
        size_t escLen = 0u;
        switch (ch) {
            case '"': esc = "\\\""; escLen = 2u; break;
            case '\\': esc = "\\\\"; escLen = 2u; break;
            case '\b': esc = "\\b"; escLen = 2u; break;
            case '\f': esc = "\\f"; escLen = 2u; break;
            case '\n': esc = "\\n"; escLen = 2u; break;
            case '\r': esc = "\\r"; escLen = 2u; break;
            case '\t': esc = "\\t"; escLen = 2u; break;
            default:
                if (ch < 0x20u) {
                    const int n = snprintf(uBuf, sizeof(uBuf), "\\u%04x", static_cast<unsigned>(ch));
                    if (n == 6) {
                        esc = uBuf;
                        escLen = 6u;
                    }
                }
                break;
        }
        if (esc != nullptr) {
            if (out + escLen > limit) {
                break;
            }
            memcpy(dst + out, esc, escLen);
            out += escLen;
        } else {
            if (out + 1u > limit) {
                break;
            }
            dst[out++] = static_cast<char>(ch);
        }
    }
    dst[out] = '\0';
}

void CheckDeviceZeroLiveResources(TestContext& ctx, const D3D12Device& device) noexcept {
    NOVA_CHECK(ctx, device.LiveBufferCount() == 0u);
    NOVA_CHECK(ctx, device.LiveTextureCount() == 0u);
    NOVA_CHECK(ctx, device.LiveTextureViewCount() == 0u);
    NOVA_CHECK(ctx, device.LiveSamplerCount() == 0u);
    NOVA_CHECK(ctx, device.LiveShaderCount() == 0u);
    NOVA_CHECK(ctx, device.LiveBindGroupLayoutCount() == 0u);
    NOVA_CHECK(ctx, device.LiveBindGroupCount() == 0u);
    NOVA_CHECK(ctx, device.LivePipelineLayoutCount() == 0u);
    NOVA_CHECK(ctx, device.LiveRenderPipelineCount() == 0u);
    NOVA_CHECK(ctx, device.LiveFenceCount() == 0u);
    NOVA_CHECK(ctx, device.LiveSwapchainCount() == 0u);
}

void CheckD3D12DiagnosticsClean(TestContext& ctx, const D3D12Diagnostics& diag, bool requireValidation) noexcept {
    NOVA_CHECK(ctx, diag.errors == 0u);
    NOVA_CHECK(ctx, diag.warnings == 0u);
    NOVA_CHECK(ctx, diag.liveLeaks == 0u);
    if (requireValidation) {
        NOVA_CHECK(ctx, diag.validation);
        NOVA_CHECK(ctx, diag.liveAuditComplete);
    }
}

[[nodiscard]] double NowUs() noexcept {
    static LARGE_INTEGER freq{};
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return (static_cast<double>(now.QuadPart) * 1000000.0) / static_cast<double>(freq.QuadPart);
}

void SortDoubles(double* vals, size_t n) noexcept {
    for (size_t i = 1u; i < n; ++i) {
        const double key = vals[i];
        size_t j = i;
        while (j > 0u && vals[j - 1u] > key) {
            vals[j] = vals[j - 1u];
            --j;
        }
        vals[j] = key;
    }
}

struct PerfStats {
    double p50Us = 0.0;
    double p95Us = 0.0;
    double maxUs = 0.0;
    double meanUs = 0.0;
    uint32_t samples = 0u;
};

PerfStats ComputePerfStats(double* vals, uint32_t n) noexcept {
    PerfStats out{};
    out.samples = n;
    if (n == 0u) {
        return out;
    }
    double sum = 0.0;
    for (uint32_t i = 0u; i < n; ++i) {
        sum += vals[i];
    }
    SortDoubles(vals, n);
    out.meanUs = sum / static_cast<double>(n);
    out.p50Us = vals[n / 2u];
    const uint32_t idx95 = (n * 95u) / 100u;
    out.p95Us = vals[idx95 < n ? idx95 : (n - 1u)];
    out.maxUs = vals[n - 1u];
    return out;
}

// ---- Minimal zero-STL RGBA8 PNG Writer (uncompressed deflate blocks) ----
uint32_t PngCrc32(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= data[i];
        for (uint32_t b = 0u; b < 8u; ++b) {
            crc = (crc >> 1u) ^ ((crc & 1u) != 0u ? 0xEDB88320u : 0u);
        }
    }
    return ~crc;
}

bool PushBE32(Array<uint8_t>& out, uint32_t v) noexcept {
    return out.TryPushBack(static_cast<uint8_t>((v >> 24u) & 0xFFu)) &&
           out.TryPushBack(static_cast<uint8_t>((v >> 16u) & 0xFFu)) &&
           out.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu)) &&
           out.TryPushBack(static_cast<uint8_t>(v & 0xFFu));
}

bool SaveRgba8Png(AllocatorContext alloc, const char* captureDir, const char* name, uint32_t w, uint32_t h,
                  const uint8_t* rgba) noexcept {
    if (!captureDir || !captureDir[0] || !name || !rgba || w == 0u || h == 0u) {
        return false;
    }
    const uint32_t stride = w * 4u + 1u;
    const uint32_t rawLen = stride * h;
    const uint32_t blocks = (rawLen + 65534u) / 65535u;
    const uint32_t idatLen = 6u + rawLen + blocks * 5u;

    Array<uint8_t> png(alloc);
    if (!png.Reserve(64u + idatLen)) {
        return false;
    }
    static constexpr uint8_t kSig[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    for (uint32_t i = 0u; i < 8u; ++i) {
        if (!png.TryPushBack(kSig[i])) return false;
    }
    auto beginChunk = [&](uint32_t len, const char tag[4]) -> bool {
        return PushBE32(png, len) && png.TryPushBack(static_cast<uint8_t>(tag[0])) &&
               png.TryPushBack(static_cast<uint8_t>(tag[1])) && png.TryPushBack(static_cast<uint8_t>(tag[2])) &&
               png.TryPushBack(static_cast<uint8_t>(tag[3]));
    };
    auto endChunk = [&](uint32_t len) -> bool {
        return PushBE32(png, PngCrc32(png.Data() + png.Size() - len - 4u, static_cast<size_t>(len) + 4u));
    };

    if (!beginChunk(13u, "IHDR") || !PushBE32(png, w) || !PushBE32(png, h) || !png.TryPushBack(8u) ||
        !png.TryPushBack(6u) || !png.TryPushBack(0u) || !png.TryPushBack(0u) || !png.TryPushBack(0u) ||
        !endChunk(13u)) {
        return false;
    }
    if (!beginChunk(idatLen, "IDAT") || !png.TryPushBack(0x78u) || !png.TryPushBack(0x01u)) {
        return false;
    }
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    uint32_t at = 0u;
    while (at < rawLen) {
        const uint32_t n = (rawLen - at < 65535u) ? (rawLen - at) : 65535u;
        const uint16_t n16 = static_cast<uint16_t>(n);
        const uint16_t nn16 = static_cast<uint16_t>(~n16);
        if (!png.TryPushBack((at + n == rawLen) ? 1u : 0u) ||
            !png.TryPushBack(static_cast<uint8_t>(n16 & 0xFFu)) ||
            !png.TryPushBack(static_cast<uint8_t>(n16 >> 8u)) ||
            !png.TryPushBack(static_cast<uint8_t>(nn16 & 0xFFu)) ||
            !png.TryPushBack(static_cast<uint8_t>(nn16 >> 8u))) {
            return false;
        }
        for (uint32_t j = 0u; j < n; ++j, ++at) {
            const uint32_t row = at / stride;
            const uint32_t col = at % stride;
            const uint8_t v = (col == 0u) ? 0u : rgba[static_cast<size_t>(row) * w * 4u + (col - 1u)];
            if (!png.TryPushBack(v)) return false;
            s1 = (s1 + v) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
    }
    if (!PushBE32(png, (s2 << 16u) | s1) || !endChunk(idatLen) || !beginChunk(0u, "IEND") || !endChunk(0u)) {
        return false;
    }

    char fullPath[512]{};
    const int written = snprintf(fullPath, sizeof(fullPath), "%s\\%s", captureDir, name);
    if (written <= 0 || static_cast<size_t>(written) >= sizeof(fullPath)) {
        return false;
    }
    FILE* f = nullptr;
    if (fopen_s(&f, fullPath, "wb") != 0 || !f) {
        return false;
    }
    const size_t nw = fwrite(png.Data(), 1u, png.Size(), f);
    fclose(f);
    return nw == png.Size();
}

struct DxilBlob {
    u8 bytes[65536]{};
    size_t size = 0u;

    [[nodiscard]] Span<const u8> AsSpan() const noexcept { return Span<const u8>(bytes, size); }
    [[nodiscard]] StringView AsView() const noexcept {
        return StringView(reinterpret_cast<const char*>(bytes), size);
    }
};

[[nodiscard]] bool LoadDxilFile(const char* dir, const char* filename, DxilBlob& out) noexcept {
    char fullPath[512]{};
    const int n = snprintf(fullPath, sizeof(fullPath), "%s\\%s", dir, filename);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(fullPath)) {
        return false;
    }
    FILE* f = nullptr;
    if (fopen_s(&f, fullPath, "rb") != 0 || f == nullptr) {
        fprintf(stderr, "FAIL LoadDxilFile open failed: %s\n", fullPath);
        return false;
    }
    const size_t readCount = fread(out.bytes, 1u, sizeof(out.bytes), f);
    const bool eof = (feof(f) != 0);
    fclose(f);
    if (!eof || readCount < 36u || memcmp(out.bytes, "DXBC", 4u) != 0) {
        fprintf(stderr, "FAIL LoadDxilFile invalid DXIL: %s (bytes=%zu)\n", fullPath, readCount);
        return false;
    }
    out.size = readCount;
    return true;
}

HWND CreateHiddenTestWindow(const wchar_t* className, int width, int height) noexcept {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = className;
    RegisterClassW(&wc);
    RECT rect{0, 0, width, height};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    return CreateWindowExW(0, className, L"NovaVfxD3D12E2E", WS_OVERLAPPEDWINDOW, 0, 0, rect.right - rect.left,
                           rect.bottom - rect.top, nullptr, nullptr, wc.hInstance, nullptr);
}

// Exact SimUniforms (80 B) layout from engine/vfx/compute/shaders/particle_compute_kernels.slang.
struct SimUniformsGpu {
    u32 capacity = 0u;
    u32 substepLow = 0u;
    u32 substepHigh = 0u;
    u32 workgroupSize = 64u;
    float stepDt = 1.0f / 120.0f;
    float drag = 0.0f;
    float speedLimit = 0.0f;
    u32 flags = 0u;
    float gravityX = 0.0f;
    float gravityY = 0.0f;
    float viewportMinX = -1000.0f;
    float viewportMinY = -1000.0f;
    float viewportMaxX = 1000.0f;
    float viewportMaxY = 1000.0f;
    u32 emitterId = 0u;
    u32 playGeneration = 1u;
    u32 spawnRequestCount = 0u;
    u32 pad0 = 0u;
    u32 pad1 = 0u;
    u32 pad2 = 0u;
};
static_assert(sizeof(SimUniformsGpu) == 80u, "SimUniformsGpu must be 80 B");

struct VfxDrawParamsGpu {
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 256.0f;
    float maxY = 256.0f;
    u32 capacity = 4u;
    u32 minDrawSizePx = 0u;
    u32 pad0 = 0u;
    u32 pad1 = 0u;
};
static_assert(sizeof(VfxDrawParamsGpu) == 32u, "VfxDrawParamsGpu must be 32 B");

struct TrailDrawParamsGpu {
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 256.0f;
    float maxY = 256.0f;
    float uvIntoBlue = 0.0f;
    float pad0 = 0.0f;
    float pad1 = 0.0f;
    float pad2 = 0.0f;
};
static_assert(sizeof(TrailDrawParamsGpu) == 32u, "TrailDrawParamsGpu must be 32 B");

struct LoadedDxilSet {
    DxilBlob csAgeMark{};
    DxilBlob csPrefixScan{};
    DxilBlob csPrefixAddBack{};
    DxilBlob csStableCompact{};
    DxilBlob csNormalEmit{};
    DxilBlob csWriteIndirect{};
    DxilBlob csWriteDrain{};
    DxilBlob vsParticle{};
    DxilBlob psParticle{};
    DxilBlob vsTrail{};
    DxilBlob psTrail{};

    [[nodiscard]] bool LoadAll(const char* dxilDir) noexcept {
        return LoadDxilFile(dxilDir, "p19_cs_age_and_mark.dxil", csAgeMark) &&
               LoadDxilFile(dxilDir, "p19_cs_prefix_scan_local.dxil", csPrefixScan) &&
               LoadDxilFile(dxilDir, "p19_cs_prefix_add_back.dxil", csPrefixAddBack) &&
               LoadDxilFile(dxilDir, "p19_cs_stable_compact.dxil", csStableCompact) &&
               LoadDxilFile(dxilDir, "p19_cs_normal_emit.dxil", csNormalEmit) &&
               LoadDxilFile(dxilDir, "p19_cs_write_indirect_args.dxil", csWriteIndirect) &&
               LoadDxilFile(dxilDir, "p19_cs_write_drain_summary.dxil", csWriteDrain) &&
               LoadDxilFile(dxilDir, "vfx_vs_particle.dxil", vsParticle) &&
               LoadDxilFile(dxilDir, "vfx_ps_particle.dxil", psParticle) &&
               LoadDxilFile(dxilDir, "vfx_vs_trail.dxil", vsTrail) &&
               LoadDxilFile(dxilDir, "vfx_ps_trail.dxil", psTrail);
    }
};

inline void WriteU32(u8* base, u32 off, u32 v) noexcept { memcpy(base + off, &v, sizeof(u32)); }
inline void WriteF32(u8* base, u32 off, float v) noexcept { memcpy(base + off, &v, sizeof(float)); }
inline u32 ReadU32(const u8* base, u32 off) noexcept {
    u32 v = 0u;
    memcpy(&v, base + off, sizeof(u32));
    return v;
}
inline float ReadF32(const u8* base, u32 off) noexcept {
    float v = 0.0f;
    memcpy(&v, base + off, sizeof(float));
    return v;
}

inline void WriteSoaParticle(u8* page, u32 cap, u32 idx, float px, float py, float vx, float vy, float life,
                             u32 expireDelta, u32 birthSeqLo, float rot, float angVel, float sx, float sy, u32 color,
                             u32 birthStepLo) noexcept {
    WriteF32(page, 64u + idx * 8u, px);
    WriteF32(page, 64u + idx * 8u + 4u, py);
    WriteF32(page, 64u + cap * 8u + idx * 8u, vx);
    WriteF32(page, 64u + cap * 8u + idx * 8u + 4u, vy);
    WriteF32(page, 64u + cap * 16u + idx * 8u, life);
    WriteU32(page, 64u + cap * 16u + idx * 8u + 4u, expireDelta);
    WriteU32(page, 64u + cap * 24u + idx * 8u, birthSeqLo);
    WriteU32(page, 64u + cap * 24u + idx * 8u + 4u, 0u);
    WriteF32(page, 64u + cap * 32u + idx * 8u, rot);
    WriteF32(page, 64u + cap * 32u + idx * 8u + 4u, angVel);
    WriteF32(page, 64u + cap * 40u + idx * 8u, sx);
    WriteF32(page, 64u + cap * 40u + idx * 8u + 4u, sy);
    WriteU32(page, 64u + cap * 48u + idx * 4u, color);
    WriteU32(page, 64u + cap * 52u + idx * 8u, birthStepLo);
    WriteU32(page, 64u + cap * 52u + idx * 8u + 4u, 0u);
}

inline void WriteSpawnReq64(u8* buf, u32 reqIdx, float px, float py, float vx, float vy, float life, u32 expireDelta,
                            float rot, float angVel, float sx, float sy, u32 color) noexcept {
    u8* p = buf + reqIdx * 64u;
    memset(p, 0, 64u);
    WriteF32(p, 0u, px);
    WriteF32(p, 4u, py);
    WriteF32(p, 8u, vx);
    WriteF32(p, 12u, vy);
    WriteF32(p, 16u, life);
    WriteU32(p, 20u, expireDelta);
    WriteF32(p, 24u, rot);
    WriteF32(p, 28u, angVel);
    WriteF32(p, 32u, sx);
    WriteF32(p, 36u, sy);
    WriteU32(p, 40u, color);
}

[[nodiscard]] ComputeDeviceCapabilities MakeCapableD3D12Caps(u64 deviceGen) noexcept {
    ComputeDeviceCapabilities caps{};
    caps.backend = BackendType::D3D12;
    caps.profile = GraphicsProfile::WindowsD3D12;
    caps.tier = DeviceTier::Tier2;
    caps.deviceGeneration = deviceGen;
    caps.features = Feature::Compute | Feature::StorageBuffer;
    caps.queueSupportsComputeAndGraphics = true;
    caps.maxWorkgroupSizeX = 256u;
    caps.maxWorkgroupSizeY = 256u;
    caps.maxWorkgroupSizeZ = 64u;
    caps.maxWorkgroupInvocations = 256u;
    caps.maxSharedMemoryBytes = 16384u;
    caps.maxDispatchGroupsX = 65535u;
    caps.maxComputeStorageBuffersWrite = 8u;
    caps.maxVertexStorageBuffersRead = 8u;
    caps.maxStorageBufferBindingSize = UINT64_C(64) * 1024u * 1024u;
    caps.minStorageBufferOffsetAlignment = 256u;
    caps.maxDrawInstances = 65536u;
    caps.supportsAnalyticGpu = true;
    caps.supportsDirectInstancedComputeDraw = true;
    caps.supportsSingleDrawIndexedIndirect = true;
    caps.supportsAsyncCompletionSummary = true;
    caps.pipelinesVerified = true;
    caps.recoveryHistorySupported = true;
    caps.computeKernelVariantAvailable = true;
    return caps;
}

// Helper: count lit (non-black RGB) pixels in a rectangular pixel region [x0..x1) x [y0..y1).
uint32_t CountLitPixels(const u8* rgba, u32 width, u32 height, u32 x0, u32 y0, u32 x1, u32 y1) noexcept {
    uint32_t count = 0u;
    const u32 ex = x1 < width ? x1 : width;
    const u32 ey = y1 < height ? y1 : height;
    for (u32 y = y0; y < ey; ++y) {
        for (u32 x = x0; x < ex; ++x) {
            const size_t off = (static_cast<size_t>(y) * width + x) * 4u;
            if (rgba[off + 0u] > 4u || rgba[off + 1u] > 4u || rgba[off + 2u] > 4u) {
                ++count;
            }
        }
    }
    return count;
}

// Helper: Render one or two Vertex2D batches via CommandEncoder onto a fresh RGBA8 RT and read back pixels.
struct TrailBatchUpload {
    Span<const Vertex2D> verts{};
    Span<const u16> indices{};
};

[[nodiscard]] bool RenderTrailBatchesD3D12(D3D12Device& device, AllocatorContext alloc, const LoadedDxilSet& dxil,
                                           u32 rtW, u32 rtH, const TrailDrawParamsGpu& params,
                                           Span<const TrailBatchUpload> batches, Array<u8>& outRgba,
                                           double* outGpuUs = nullptr) noexcept {
    ShaderModuleHandle vsMod{};
    ShaderModuleHandle psMod{};
    BindGroupLayoutHandle bgl{};
    PipelineLayoutHandle pl{};
    RenderPipelineHandle pso{};
    BufferHandle ubo{};
    TextureHandle rtTex{};
    TextureViewHandle rtView{};
    BindGroupHandle bg{};
    Array<BufferHandle> vbs(alloc);
    Array<BufferHandle> ibs(alloc);

    bool ok = true;
    const ShaderModuleDesc vsDesc{StringView("vfxTrailVs"), ShaderStage::Vertex, StringView("vfxTrailVs"),
                                  dxil.vsTrail.AsView()};
    const ShaderModuleDesc psDesc{StringView("vfxTrailPs"), ShaderStage::Fragment, StringView("vfxTrailPs"),
                                  dxil.psTrail.AsView()};
    auto vsRes = device.CreateShaderModule(vsDesc);
    if (vsRes.IsOk()) {
        vsMod = vsRes.Value();
    } else {
        ok = false;
    }
    if (ok) {
        auto psRes = device.CreateShaderModule(psDesc);
        if (psRes.IsOk()) {
            psMod = psRes.Value();
        } else {
            ok = false;
        }
    }

    if (ok) {
        const BindingLayoutEntry bglEntries[1] = {
            {0u, BindingType::UniformBuffer, ShaderStage::Vertex | ShaderStage::Fragment, 1u},
        };
        auto bglRes = device.CreateBindGroupLayout({"vfx_trail_bgl", 0u, Span<const BindingLayoutEntry>(bglEntries, 1u)});
        if (bglRes.IsOk()) {
            bgl = bglRes.Value();
        } else {
            ok = false;
        }
    }
    if (ok) {
        const BindGroupLayoutHandle bglArr[1] = {bgl};
        auto plRes = device.CreatePipelineLayout({"vfx_trail_pl", Span<const BindGroupLayoutHandle>(bglArr, 1u)});
        if (plRes.IsOk()) {
            pl = plRes.Value();
        } else {
            ok = false;
        }
    }
    if (ok) {
        const VertexBufferLayout vbLayout{0u, sizeof(Vertex2D), false};
        const VertexAttribute vAttrs[3] = {
            {0u, 0u, VertexFormat::Float32x2, 0u},
            {1u, 0u, VertexFormat::Unorm8x4, 8u},
            {2u, 0u, VertexFormat::Float32x2, 12u},
        };
        const ColorTargetState ct{Format::RGBA8Unorm};
        RenderPipelineDesc rpDesc{};
        rpDesc.label = StringView("vfx_trail_pso");
        rpDesc.layout = pl;
        rpDesc.vertexShader = vsMod;
        rpDesc.fragmentShader = psMod;
        rpDesc.vertexLayout = {Span<const VertexBufferLayout>(&vbLayout, 1u), Span<const VertexAttribute>(vAttrs, 3u)};
        rpDesc.primitive.topology = PrimitiveTopology::TriangleList;
        rpDesc.primitive.cullMode = CullMode::None;
        rpDesc.colorTargets = Span<const ColorTargetState>(&ct, 1u);
        auto psoRes = device.CreateRenderPipeline(rpDesc);
        if (psoRes.IsOk()) {
            pso = psoRes.Value();
        } else {
            ok = false;
        }
    }
    if (ok) {
        auto uboRes = device.CreateBuffer({"vfx_trail_ubo", BufferUsage::Uniform | BufferUsage::CopyDst,
                                           MemoryType::CPUToGPU, 256u});
        if (uboRes.IsOk()) {
            ubo = uboRes.Value();
        } else {
            ok = false;
        }
    }
    if (ok) {
        TextureDesc rtDesc{};
        rtDesc.format = Format::RGBA8Unorm;
        rtDesc.extent = {rtW, rtH, 1u};
        rtDesc.mipLevels = 1u;
        rtDesc.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
        auto rtTexRes = device.CreateTexture(rtDesc);
        if (rtTexRes.IsOk()) {
            rtTex = rtTexRes.Value();
        } else {
            ok = false;
        }
    }
    if (ok) {
        auto rv = device.CreateTextureView(rtTex, {});
        if (rv.IsOk()) {
            rtView = rv.Value();
        } else {
            ok = false;
        }
    }
    if (ok) {
        ok = device.WriteBuffer(ubo, 0u, Span<const u8>(reinterpret_cast<const u8*>(&params), sizeof(params))).IsOk();
    }
    if (ok) {
        BindGroupEntry bgEntry{};
        bgEntry.binding = 0u;
        bgEntry.resource = BindGroupResource::FromBuffer(ubo, 0u, 256u);
        auto bgRes = device.CreateBindGroup({"vfx_trail_bg", bgl, Span<const BindGroupEntry>(&bgEntry, 1u)});
        if (bgRes.IsOk()) {
            bg = bgRes.Value();
        } else {
            ok = false;
        }
    }

    if (ok) {
        ok = vbs.Reserve(batches.Size()) && ibs.Reserve(batches.Size());
        for (size_t i = 0u; ok && i < batches.Size(); ++i) {
            const auto& b = batches[i];
            if (b.verts.IsEmpty() || b.indices.IsEmpty()) {
                continue;
            }
            const u64 vbBytes = static_cast<u64>(b.verts.Size()) * sizeof(Vertex2D);
            const u64 ibBytes = static_cast<u64>(b.indices.Size()) * sizeof(u16);
            auto vbR = device.CreateBuffer({"vfx_trail_vb", BufferUsage::Vertex | BufferUsage::CopyDst,
                                            MemoryType::CPUToGPU, vbBytes});
            BufferHandle vbH{};
            BufferHandle ibH{};
            if (vbR.IsOk()) {
                vbH = vbR.Value();
            } else {
                ok = false;
            }
            if (ok) {
                auto ibR = device.CreateBuffer({"vfx_trail_ib", BufferUsage::Index | BufferUsage::CopyDst,
                                                MemoryType::CPUToGPU, ibBytes});
                if (ibR.IsOk()) {
                    ibH = ibR.Value();
                } else {
                    ok = false;
                }
            }
            if (ok) {
                ok = device.WriteBuffer(vbH, 0u, Span<const u8>(reinterpret_cast<const u8*>(b.verts.Data()), vbBytes))
                         .IsOk() &&
                     device.WriteBuffer(ibH, 0u, Span<const u8>(reinterpret_cast<const u8*>(b.indices.Data()), ibBytes))
                         .IsOk();
            }
            if (ok) {
                const bool pushedVb = vbs.TryPushBack(vbH);
                const bool pushedIb = pushedVb ? ibs.TryPushBack(ibH) : false;
                if (!pushedVb) {
                    (void)device.DestroyBuffer(vbH);
                    (void)device.DestroyBuffer(ibH);
                    ok = false;
                } else if (!pushedIb) {
                    (void)device.DestroyBuffer(ibH);
                    ok = false;
                }
            } else {
                if (vbH.IsValid()) (void)device.DestroyBuffer(vbH);
                if (ibH.IsValid()) (void)device.DestroyBuffer(ibH);
            }
        }
    }

    if (ok) {
        const double t0 = NowUs();
        CommandEncoder enc;
        ok = enc.Initialize(device, alloc).IsOk();
        if (ok) {
            RenderPassColorAttachment att{};
            att.view = rtView;
            att.loadOp = LoadOp::Clear;
            att.storeOp = StoreOp::Store;
            att.clearValue = {0.0f, 0.0f, 0.0f, 1.0f}; // matches D3D12 optimized clear value (0 warnings!)
            ok = enc.BeginRenderPass({"vfx_trail_pass", Span<const RenderPassColorAttachment>(&att, 1u)}).IsOk();
            if (ok) {
                ok = enc.SetViewport(ViewportRect{0.0f, 0.0f, static_cast<float>(rtW), static_cast<float>(rtH), 0.0f,
                                                  1.0f})
                         .IsOk() &&
                     enc.SetScissor(Rect2D{0, 0, rtW, rtH}).IsOk() && enc.SetPipeline(pso).IsOk() &&
                     enc.SetBindGroup(0u, bg).IsOk();
                size_t bufIdx = 0u;
                for (size_t i = 0u; ok && i < batches.Size(); ++i) {
                    if (batches[i].verts.IsEmpty() || batches[i].indices.IsEmpty()) {
                        continue;
                    }
                    ok = enc.SetVertexBuffer(0u, vbs[bufIdx], 0u).IsOk() &&
                         enc.SetIndexBuffer(ibs[bufIdx], IndexFormat::Uint16, 0u).IsOk() &&
                         enc.DrawIndexed(static_cast<u32>(batches[i].indices.Size()), 1u, 0u, 0, 0u).IsOk();
                    ++bufIdx;
                }
                if (ok) {
                    ok = enc.EndRenderPass().IsOk();
                }
            }
            if (ok) {
                auto cb = enc.Finish();
                ok = cb.IsOk();
                if (ok) {
                    auto tok = device.Submit(cb.Value());
                    ok = tok.IsOk() && device.WaitIdle().IsOk();
                }
            }
        }
        const double t1 = NowUs();
        if (outGpuUs) {
            *outGpuUs = t1 - t0;
        }
    }

    if (ok) {
        const size_t rgbaBytes = static_cast<size_t>(rtW) * rtH * 4u;
        outRgba.Clear();
        ok = outRgba.Reserve(rgbaBytes);
        for (size_t i = 0u; ok && i < rgbaBytes; ++i) {
            ok = outRgba.TryPushBack(0u);
        }
        if (ok) {
            ok = device.Readback(rtTex, Span<u8>(outRgba.Data(), rgbaBytes)).IsOk();
        }
    }

    (void)device.WaitIdle();
    for (size_t i = 0u; i < vbs.Size(); ++i) {
        if (vbs[i].IsValid()) (void)device.DestroyBuffer(vbs[i]);
    }
    for (size_t i = 0u; i < ibs.Size(); ++i) {
        if (ibs[i].IsValid()) (void)device.DestroyBuffer(ibs[i]);
    }
    if (bg.IsValid()) (void)device.DestroyBindGroup(bg);
    if (rtView.IsValid()) (void)device.DestroyTextureView(rtView);
    if (rtTex.IsValid()) (void)device.DestroyTexture(rtTex);
    if (ubo.IsValid()) (void)device.DestroyBuffer(ubo);
    if (pso.IsValid()) (void)device.DestroyRenderPipeline(pso);
    if (pl.IsValid()) (void)device.DestroyPipelineLayout(pl);
    if (bgl.IsValid()) (void)device.DestroyBindGroupLayout(bgl);
    if (vsMod.IsValid()) (void)device.DestroyShaderModule(vsMod);
    if (psMod.IsValid()) (void)device.DestroyShaderModule(psMod);
    return ok;
}

// ============================================================================
// Case 1 [Normal & Boundary]: V01 4-Node Effect (ab00000000000001) Steps 0..92
// ============================================================================
void RunCase1_V01FourNodeTrajectory(TestContext& ctx, AllocatorContext alloc) noexcept {
    // 1A: Compile canonical 4-node NEF1 and verify exact 1092B + SHA-256.
    Nef1Diagnostic diag{};
    Nef1CompileRequest req{};
    req.expectedGuid = UINT64_C(0xab00000000000001);
    req.useDefaultTestReflection = true;
    req.verifyRoundTrip = true;
    auto compRes = CompileEffectSourceToNef1(StringView(kFourNodeEffectJson, strlen(kFourNodeEffectJson)), req, alloc,
                                             &diag);
    NOVA_CHECK(ctx, compRes.IsOk());
    if (compRes.IsErr()) {
        return;
    }
    char hex[65]{};
    FormatSha256Hex(compRes.Value().EnvelopeSha256(), hex);
    NOVA_CHECK(ctx, compRes.Value().Nbl1Blob().Size() == 1092u);
    NOVA_CHECK(ctx, strcmp(hex, kExpectedFourNodeSha256) == 0);

    // 1B: CPU Reference Instance steps 0..92 + 0/1/4 substep equivalence.
    const Nef1Plan& plan = compRes.Value().VerifiedPlan();
    VfxInjectedCapabilities cpuCaps{};
    VfxCpuEffectInstance cpuSim;
    NOVA_CHECK(ctx, cpuSim.Initialize(alloc, plan, 1u, 1001u, 1u, Nef1SimMode::Auto, cpuCaps, Vec2(0.0f, 0.0f)).IsOk());

    // ComputeParticleRuntime steps 0..92 (aligned with CPU reference!).
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);
    ComputeEffectRuntimeDesc effDesc{};
    effDesc.assetGuid = UINT64_C(0xab00000000000001);
    effDesc.worldKey = 100u;
    effDesc.instanceId = 1u;
    effDesc.playGeneration = 1u;
    effDesc.seed = 424242u;
    effDesc.stepHz = 120u;
    effDesc.requestedMode = SimMode::ForceGpu;
    effDesc.recoveryPolicy = ComputeRecoveryPolicy::Continuous;
    effDesc.emitters = Span<const ComputeEmitterRuntimeDesc>(descs.Data(), 4u);

    const ComputeDeviceCapabilities d3dCaps = MakeCapableD3D12Caps(1u);
    ComputeParticleRuntime compRt;
    NOVA_CHECK(ctx, compRt.Initialize(alloc, effDesc, d3dCaps).IsOk());
    NOVA_CHECK(ctx, compRt.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());

    uint64_t cpuFp33 = 0u;
    uint64_t compDigest33 = 0u;
    for (uint64_t step = 1u; step <= 92u; ++step) {
        const Vec2 anchor(static_cast<float>(step), 0.0f);
        const ComputeAnchorSample cAnc{step, anchor};
        NOVA_CHECK(ctx, cpuSim.AdvanceSteps(1u, Span<const Vec2>(&anchor, 1u), 1u).IsOk());
        NOVA_CHECK(ctx, compRt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&cAnc, 1u)).IsOk());

        if (step == 32u) {
            // Smoke drop=1 + birthSeq 1 at X=31.5; 2 sparks at OLD parent (1.5, -2.9), vel (6, -6), birthStep=32.
            const VfxNodeRuntimeSnapshot s20 = cpuSim.GetNodeSnapshot(1u);
            NOVA_CHECK(ctx, s20.aliveCount == 1u && s20.acceptedTotal == 2u && s20.droppedTotal == 1u);
            NOVA_CHECK(ctx, cpuSim.NodeParticles(1u).Data()[0u].birthSeq == 1u &&
                                NearF(cpuSim.NodeParticles(1u).Data()[0u].pos.x, 31.5f));
            NOVA_CHECK(ctx, cpuSim.NodeParticles(2u).Size() == 2u);
            const auto* compPage30 = compRt.TryGetCommittedPage(30u);
            NOVA_CHECK(ctx, compPage30 != nullptr);
            for (u32 k = 0u; compPage30 != nullptr && k < 2u; ++k) {
                const VfxCpuParticle& sp = cpuSim.NodeParticles(2u).Data()[k];
                const ComputeParticleRecord csp = compPage30->ReadParticle(k);
                NOVA_CHECK(ctx, sp.birthSeq == k && sp.birthStep == 32u);
                NOVA_CHECK(ctx, NearF(sp.pos.x, 1.5f) && NearF(sp.pos.y, -2.9f));
                NOVA_CHECK(ctx, NearF(sp.vel.x, 6.0f) && NearF(sp.vel.y, -6.0f));
                NOVA_CHECK(ctx, csp.birthSeq == k && csp.birthStep == 32u && NearF(csp.position.x, 1.5f) &&
                                    NearF(csp.position.y, -2.9f));
            }
            // 0-substep redraw MUST be a strict no-op on both!
            const uint64_t fpBefore = cpuSim.ComputeStateFingerprint();
            const uint64_t digBefore = compRt.ComputeCommittedStateDigest();
            NOVA_CHECK(ctx, cpuSim.AdvanceSteps(0u, {}, 1u).IsOk());
            NOVA_CHECK(ctx, compRt.AdvanceSubsteps(0u, {}).IsOk());
            NOVA_CHECK(ctx, cpuSim.ComputeStateFingerprint() == fpBefore);
            NOVA_CHECK(ctx, compRt.ComputeCommittedStateDigest() == digBefore);
        } else if (step == 33u) {
            cpuFp33 = cpuSim.ComputeStateFingerprint();
            compDigest33 = compRt.ComputeCommittedStateDigest();
            const auto* compPage30 = compRt.TryGetCommittedPage(30u);
            NOVA_CHECK(ctx, compPage30 != nullptr);
            NOVA_CHECK(ctx, NearF(cpuSim.NodeParticles(2u).Data()[0u].pos.x, 1.55f) &&
                                NearF(cpuSim.NodeParticles(2u).Data()[0u].pos.y, -2.95f));
            if (compPage30 != nullptr) {
                NOVA_CHECK(ctx, NearF(compPage30->ReadParticle(0u).position.x, 1.55f) &&
                                    NearF(compPage30->ReadParticle(0u).position.y, -2.95f));
            }
        } else if (step == 45u) {
            NOVA_CHECK(ctx, NearF(cpuSim.NodeParticles(0u).Data()[0u].rotationRad, 0.75f, 1e-4f));
            NOVA_CHECK(ctx, NearF(cpuSim.NodeParticles(0u).Data()[0u].alphaMultiplier, 1.0f, 1e-5f));
        } else if (step == 60u) {
            NOVA_CHECK(ctx, cpuSim.NodeParticles(3u).Size() == 0u && cpuSim.NodeTrailPoints(3u).Size() == 14u);
        } else if (step == 90u) {
            NOVA_CHECK(ctx, cpuSim.NodeParticles(0u).Size() == 0u && cpuSim.NodeParticles(2u).Size() == 2u);
        } else if (step == 92u) {
            NOVA_CHECK(ctx, cpuSim.DrainState().AllGroupsLatched() && cpuSim.DrainState().MaxLatchedStep() == 92u);
            NOVA_CHECK(ctx, cpuSim.GetNodeSnapshot(0u).acceptedTotal == 1u);
            NOVA_CHECK(ctx, cpuSim.GetNodeSnapshot(1u).acceptedTotal == 2u);
            NOVA_CHECK(ctx, cpuSim.GetNodeSnapshot(2u).acceptedTotal == 4u);
            NOVA_CHECK(ctx, cpuSim.GetNodeSnapshot(3u).acceptedTotal == 1u);
            NOVA_CHECK(ctx, compRt.TotalAcceptedForEmitter(10u) == 1u && compRt.TotalAcceptedForEmitter(20u) == 2u &&
                                compRt.TotalAcceptedForEmitter(30u) == 4u && compRt.TotalAcceptedForEmitter(40u) == 1u);
        }
    }

    // 4-substep batch equivalence (29 -> 33 in ONE 4-substep call == single-step at 33!)
    VfxCpuEffectInstance cpu4;
    ComputeParticleRuntime comp4;
    NOVA_CHECK(ctx, cpu4.Initialize(alloc, plan, 1u, 1001u, 1u, Nef1SimMode::Auto, cpuCaps, Vec2(0.0f, 0.0f)).IsOk());
    NOVA_CHECK(ctx, comp4.Initialize(alloc, effDesc, d3dCaps).IsOk());
    NOVA_CHECK(ctx, comp4.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());
    for (uint64_t s = 1u; s <= 29u; ++s) {
        const Vec2 a(static_cast<float>(s), 0.0f);
        const ComputeAnchorSample ca{s, a};
        NOVA_CHECK(ctx, cpu4.AdvanceSteps(1u, Span<const Vec2>(&a, 1u), 4u).IsOk());
        NOVA_CHECK(ctx, comp4.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&ca, 1u)).IsOk());
    }
    const Vec2 b4[4] = {Vec2(30.0f, 0.0f), Vec2(31.0f, 0.0f), Vec2(32.0f, 0.0f), Vec2(33.0f, 0.0f)};
    const ComputeAnchorSample cb4[4] = {{30u, b4[0]}, {31u, b4[1]}, {32u, b4[2]}, {33u, b4[3]}};
    NOVA_CHECK(ctx, cpu4.AdvanceSteps(4u, Span<const Vec2>(b4, 4u), 4u).IsOk());
    NOVA_CHECK(ctx, comp4.AdvanceSubsteps(4u, Span<const ComputeAnchorSample>(cb4, 4u)).IsOk());
    NOVA_CHECK(ctx, cpu4.ComputeStateFingerprint() == cpuFp33);
    NOVA_CHECK(ctx, comp4.ComputeCommittedStateDigest() == compDigest33);

    printf("V01_4NODE_TRAJECTORY sha256=%s accepted=(1,2,4,1) substeps_0_1_4=PASS step32_oldParent=(1.5,-2.9)\n", hex);
}

// ============================================================================
// Case 2 [Normal & Boundary]: Real D3D12 GPU Compute Compaction + Draw Consumption
// Proves REAL GPU evaluation (NOT CPU fallback!) using poisoned VRAM + direct GPU
// ByteAddressBuffer SRV + GPU-written DrawIndexedIndirectArgs!
// ============================================================================
struct GpuV01DrawHashes {
    u64 indirectHash = 0u;
    u64 directHash = 0u;
    u32 litPixels = 0u;
};

GpuV01DrawHashes RunGpuCompactionAndDrawPipeline(TestContext& ctx, D3D12Device& device, AllocatorContext alloc,
                                                 const LoadedDxilSet& dxil, const char* captureDir,
                                                 bool saveCaptures) noexcept {
    GpuV01DrawHashes hashes{};

    // ---- 2A: Full-pool death+birth on REAL RTX 3060 Ti GPU (cap=4, alive 1010 + 3 spawns -> birthSeq 0,2,4,5) ----
    // Pre-fill bStagePage, bWritePage, and bIndirectArgs with poison 0xDEAD0000 in GPU VRAM so ANY missing
    // GPU compute write fails immediately!
    static constexpr u32 kCap = 4u;
    static constexpr u32 kPageBytes = 64u + 60u * kCap; // 304 B
    static constexpr u32 kBirthSeqOff = 64u + 24u * kCap;
    static constexpr u32 kBirthStepOff = 64u + 52u * kCap;

    u8 readPageInit[kPageBytes]{};
    u8 stagePageInit[kPageBytes]{};
    u8 poisonPage[kPageBytes]{};
    for (u32 off = 0u; off < kPageBytes; off += 4u) {
        WriteU32(poisonPage, off, 0xDEAD0000u);
    }

    // Header: alive=4, cap=4, nextBirthSeq=4, layoutRev=1
    WriteU32(readPageInit, 0u, 4u);
    WriteU32(readPageInit, 4u, kCap);
    WriteU32(readPageInit, 8u, 4u);
    WriteU32(readPageInit, 12u, 0u);
    WriteU32(readPageInit, 32u, 1u);
    // Slots 0 & 2 survive (expireDelta=20), slots 1 & 3 die at step 11 (expireDelta=11, birthStep=0)!
    // Distinct colors & world positions so rendered GPU pixels uniquely prove GPU integration & compaction!
    WriteSoaParticle(readPageInit, kCap, 0u, 32.0f, 64.0f, 120.0f, 0.0f, 2.0f, 20u, 0u, 0.0f, 0.0f, 24.0f, 24.0f,
                     0xFF2020FFu, 0u); // Red (survives, GPU ages x: 32 -> 33)
    WriteSoaParticle(readPageInit, kCap, 1u, 96.0f, 64.0f, 0.0f, 0.0f, 1.1f, 11u, 1u, 0.0f, 0.0f, 24.0f, 24.0f,
                     0xFF00FFFFu, 0u); // Yellow (DIES at step 11!)
    WriteSoaParticle(readPageInit, kCap, 2u, 96.0f, 128.0f, 0.0f, 120.0f, 2.0f, 20u, 2u, 0.0f, 0.0f, 24.0f, 24.0f,
                     0xFF20FF20u, 0u); // Green (survives, GPU ages y: 128 -> 129)
    WriteSoaParticle(readPageInit, kCap, 3u, 160.0f, 64.0f, 0.0f, 0.0f, 1.1f, 11u, 3u, 0.0f, 0.0f, 24.0f, 24.0f,
                     0xFFFF00FFu, 0u); // Magenta (DIES at step 11!)
    // Seed stagePage header only; particle payload stays poisoned until cs_age_and_mark writes it on GPU!
    memcpy(stagePageInit, poisonPage, kPageBytes);
    memcpy(stagePageInit, readPageInit, 64u);

    u8 spawnReqsInit[3u * 64u]{};
    // 3 spawn requests into 2 free slots -> birthSeq 4 (Blue @ 160,128) & birthSeq 5 (Cyan @ 208,192), 3rd dropped!
    WriteSpawnReq64(spawnReqsInit, 0u, 160.0f, 128.0f, 0.0f, 0.0f, 1.0f, 30u, 0.0f, 0.0f, 24.0f, 24.0f, 0xFFFF4020u);
    WriteSpawnReq64(spawnReqsInit, 1u, 208.0f, 192.0f, 0.0f, 0.0f, 1.0f, 30u, 0.0f, 0.0f, 24.0f, 24.0f, 0xFFFFFF20u);
    WriteSpawnReq64(spawnReqsInit, 2u, 240.0f, 240.0f, 0.0f, 0.0f, 1.0f, 30u, 0.0f, 0.0f, 24.0f, 24.0f, 0xFF808080u);

    SimUniformsGpu uSim{};
    uSim.capacity = kCap;
    uSim.substepLow = 11u;
    uSim.workgroupSize = 64u;
    uSim.stepDt = 1.0f / 120.0f;
    uSim.emitterId = 20u;
    uSim.playGeneration = 1u;
    uSim.spawnRequestCount = 3u;

    SimUniformsGpu uSimDraw{};
    uSimDraw = uSim;
    uSimDraw.substepLow = 12u; // Step 12: all 4 compacted+emitted particles live -> blockSum == 4 -> indirect=(6,4)!
    uSimDraw.spawnRequestCount = 0u;

    auto makeBuf = [&](const char* name, BufferUsage usage, u64 size) -> BufferHandle {
        auto r = device.CreateBuffer(
            {name, usage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly, size});
        NOVA_CHECK(ctx, r.IsOk());
        return r.IsOk() ? r.Value() : BufferHandle{};
    };

    const BufferHandle simBuf = makeBuf("v01_uSim", BufferUsage::Uniform, 256u);
    const BufferHandle simDrawBuf = makeBuf("v01_uSimDraw", BufferUsage::Uniform, 256u);
    const BufferHandle readBuf = makeBuf("v01_bRead", BufferUsage::Storage, 512u);
    const BufferHandle stageBuf = makeBuf("v01_bStage", BufferUsage::Storage, 512u);
    const BufferHandle writeBuf = makeBuf("v01_bWrite", BufferUsage::Storage, 512u);
    const BufferHandle drawStageBuf = makeBuf("v01_bDrawStage", BufferUsage::Storage, 512u);
    const BufferHandle aliveBuf = makeBuf("v01_bAlive", BufferUsage::Storage, 256u);
    const BufferHandle prefixBuf = makeBuf("v01_bPrefix", BufferUsage::Storage, 256u);
    const BufferHandle blockBuf = makeBuf("v01_bBlock", BufferUsage::Storage, 256u);
    const BufferHandle indCompBuf = makeBuf("v01_bIndComp", BufferUsage::Storage | BufferUsage::Indirect, 256u);
    const BufferHandle indDrawBuf = makeBuf("v01_bIndDraw", BufferUsage::Storage | BufferUsage::Indirect, 256u);
    const BufferHandle indZeroBuf = makeBuf("v01_bIndZero", BufferUsage::Storage | BufferUsage::Indirect, 256u);
    const BufferHandle spawnBuf = makeBuf("v01_bSpawn", BufferUsage::Storage, 256u);

    const nova::rhi::compute::DrawIndexedIndirectArgs poisonInd{0xDEADu, 0xDEADu, 0u, 0, 0u};
    const nova::rhi::compute::DrawIndexedIndirectArgs zeroInd{6u, 0u, 0u, 0, 0u};

    const bool coreBufsOk = simBuf.IsValid() && simDrawBuf.IsValid() && readBuf.IsValid() && stageBuf.IsValid() &&
                            writeBuf.IsValid() && drawStageBuf.IsValid() && aliveBuf.IsValid() &&
                            prefixBuf.IsValid() && blockBuf.IsValid() && indCompBuf.IsValid() &&
                            indDrawBuf.IsValid() && indZeroBuf.IsValid() && spawnBuf.IsValid();
    NOVA_CHECK(ctx, coreBufsOk);

    ShaderModuleHandle vsMod{};
    ShaderModuleHandle psMod{};
    BindGroupLayoutHandle bgl{};
    PipelineLayoutHandle pl{};
    BufferHandle vb{};
    BufferHandle ib{};
    BufferHandle drawUbo{};
    RenderPipelineHandle pso{};
    TextureHandle rtInd{};
    TextureHandle rtDir{};
    TextureHandle rtZero{};
    TextureViewHandle rtIndView{};
    TextureViewHandle rtDirView{};
    TextureViewHandle rtZeroView{};

    bool computeOk = coreBufsOk;
    if (computeOk) {
        computeOk =
            device.WriteBuffer(simBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&uSim), sizeof(uSim))).IsOk() &&
            device.WriteBuffer(simDrawBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&uSimDraw), sizeof(uSimDraw))).IsOk() &&
            device.WriteBuffer(readBuf, 0u, Span<const u8>(readPageInit, kPageBytes)).IsOk() &&
            device.WriteBuffer(stageBuf, 0u, Span<const u8>(stagePageInit, kPageBytes)).IsOk() &&
            device.WriteBuffer(writeBuf, 0u, Span<const u8>(poisonPage, kPageBytes)).IsOk() &&
            device.WriteBuffer(drawStageBuf, 0u, Span<const u8>(poisonPage, kPageBytes)).IsOk() &&
            device.WriteBuffer(spawnBuf, 0u, Span<const u8>(spawnReqsInit, sizeof(spawnReqsInit))).IsOk() &&
            device.WriteBuffer(indCompBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&poisonInd), sizeof(poisonInd))).IsOk() &&
            device.WriteBuffer(indDrawBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&poisonInd), sizeof(poisonInd))).IsOk() &&
            device.WriteBuffer(indZeroBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&zeroInd), sizeof(zeroInd))).IsOk();
        NOVA_CHECK(ctx, computeOk);
    }

    // Execute 7-pass REAL GPU pipeline in ONE command list submission (ZERO CPU involvement between passes!):
    // Pass 0: cs_age_and_mark(readBuf -> stageBuf, aliveBuf) -> GPU kills slots 1 & 3, ages slots 0 & 2!
    // Pass 1: cs_prefix_scan_local(stageBuf, aliveBuf -> prefixBuf, blockBuf) -> [0,1,1,2], blockSum=2
    // Pass 2: cs_stable_compact(stageBuf -> writeBuf) -> compacts aged survivors [0, 2]
    // Pass 3: cs_normal_emit(spawnBuf -> writeBuf) -> appends birthSeq [4, 5], drops 1 -> aliveCount=4
    // Pass 4: cs_write_indirect_args(blockBuf -> indCompBuf) -> writes (6, 2)
    // Pass 5: cs_age_and_mark(writeBuf -> drawStageBuf, aliveBuf) at step 12 -> all 4 alive!
    // Pass 6: cs_prefix_scan_local(writeBuf, aliveBuf -> prefixBuf, blockBuf) -> blockSum=4
    // Pass 7: cs_write_indirect_args(blockBuf -> indDrawBuf) -> writes (6, 4) for live ExecuteIndirect draw!
    if (computeOk) {
        D3D12ComputeBinding b0[4] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, readBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, stageBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
        };
        D3D12ComputeBinding b1[5] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, stageBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, kCap * 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
        };
        D3D12ComputeBinding b2[6] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, stageBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writeBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, kCap * 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
        };
        D3D12ComputeBinding b3[5] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, stageBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 1u, 0u, spawnBuf, 0u, sizeof(spawnReqsInit), 0u},
            {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writeBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
        };
        D3D12ComputeBinding b4[4] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writeBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 5u, 0u, indCompBuf, 0u, 20u, 20u},
        };
        D3D12ComputeBinding b5[4] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simDrawBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, writeBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, drawStageBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
        };
        D3D12ComputeBinding b6[5] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simDrawBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, writeBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, kCap * 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
        };
        D3D12ComputeBinding b7[4] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simDrawBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writeBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 5u, 0u, indDrawBuf, 0u, 20u, 20u},
        };

        D3D12ComputePassDesc passes[8]{};
        passes[0] = {dxil.csAgeMark.AsSpan(), Span<const D3D12ComputeBinding>(b0, 4u), 1u, 1u, 1u, true};
        passes[1] = {dxil.csPrefixScan.AsSpan(), Span<const D3D12ComputeBinding>(b1, 5u), 1u, 1u, 1u, true};
        passes[2] = {dxil.csStableCompact.AsSpan(), Span<const D3D12ComputeBinding>(b2, 6u), 1u, 1u, 1u, true};
        passes[3] = {dxil.csNormalEmit.AsSpan(), Span<const D3D12ComputeBinding>(b3, 5u), 1u, 1u, 1u, true};
        passes[4] = {dxil.csWriteIndirect.AsSpan(), Span<const D3D12ComputeBinding>(b4, 4u), 1u, 1u, 1u, true};
        passes[5] = {dxil.csAgeMark.AsSpan(), Span<const D3D12ComputeBinding>(b5, 4u), 1u, 1u, 1u, true};
        passes[6] = {dxil.csPrefixScan.AsSpan(), Span<const D3D12ComputeBinding>(b6, 5u), 1u, 1u, 1u, true};
        passes[7] = {dxil.csWriteIndirect.AsSpan(), Span<const D3D12ComputeBinding>(b7, 4u), 1u, 1u, 1u, true};

        computeOk = device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(passes, 8u)).IsOk();
        NOVA_CHECK(ctx, computeOk);
    }

    // ---- 2B: Immediately consume GPU-computed writeBuf (t0 RawSrv) + indDrawBuf via ExecuteIndirect! ----
    // (Done BEFORE any CPU readback of writeBuf to prove draw consumes GPU-resident VRAM directly!)
    bool gfxOk = computeOk;
    if (gfxOk) {
        const ShaderModuleDesc vsDesc{StringView("vfxParticleVs"), ShaderStage::Vertex, StringView("vfxParticleVs"),
                                      dxil.vsParticle.AsView()};
        const ShaderModuleDesc psDesc{StringView("vfxParticlePs"), ShaderStage::Fragment, StringView("vfxParticlePs"),
                                      dxil.psParticle.AsView()};
        auto vsRes = device.CreateShaderModule(vsDesc);
        auto psRes = device.CreateShaderModule(psDesc);
        if (vsRes.IsOk()) vsMod = vsRes.Value();
        if (psRes.IsOk()) psMod = psRes.Value();
        gfxOk = vsMod.IsValid() && psMod.IsValid();
        NOVA_CHECK(ctx, gfxOk);
    }

    if (gfxOk) {
        const BindingLayoutEntry gfxEntries[2] = {
            {0u, BindingType::UniformBuffer, ShaderStage::Vertex, 1u},
            {1u, BindingType::ReadOnlyStorageBuffer, ShaderStage::Vertex, 1u},
        };
        auto bglRes = device.CreateBindGroupLayout({"v01_gfx_bgl", 0u, Span<const BindingLayoutEntry>(gfxEntries, 2u)});
        if (bglRes.IsOk()) bgl = bglRes.Value();
        gfxOk = bgl.IsValid();
        NOVA_CHECK(ctx, gfxOk);
    }
    if (gfxOk) {
        const BindGroupLayoutHandle bglArr[1] = {bgl};
        auto plRes = device.CreatePipelineLayout({"v01_gfx_pl", Span<const BindGroupLayoutHandle>(bglArr, 1u)});
        if (plRes.IsOk()) pl = plRes.Value();
        gfxOk = pl.IsValid();
        NOVA_CHECK(ctx, gfxOk);
    }

    struct QuadVert {
        float x;
        float y;
    };
    const QuadVert quadVerts[4] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {-0.5f, 0.5f}, {0.5f, 0.5f}};
    const u16 quadIdx[6] = {0u, 1u, 2u, 2u, 1u, 3u};
    if (gfxOk) {
        auto vbRes = device.CreateBuffer({"v01_qvb", BufferUsage::Vertex | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                          sizeof(quadVerts)});
        auto ibRes = device.CreateBuffer({"v01_qib", BufferUsage::Index | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                          sizeof(quadIdx)});
        auto drawUboRes = device.CreateBuffer({"v01_draw_ubo", BufferUsage::Uniform | BufferUsage::CopyDst,
                                               MemoryType::CPUToGPU, 256u});
        if (vbRes.IsOk()) vb = vbRes.Value();
        if (ibRes.IsOk()) ib = ibRes.Value();
        if (drawUboRes.IsOk()) drawUbo = drawUboRes.Value();
        gfxOk = vb.IsValid() && ib.IsValid() && drawUbo.IsValid();
        NOVA_CHECK(ctx, gfxOk);
    }

    if (gfxOk) {
        const VfxDrawParamsGpu drawParams{0.0f, 0.0f, 256.0f, 256.0f, kCap, 0u, 0u, 0u};
        gfxOk =
            device.WriteBuffer(vb, 0u, Span<const u8>(reinterpret_cast<const u8*>(quadVerts), sizeof(quadVerts))).IsOk() &&
            device.WriteBuffer(ib, 0u, Span<const u8>(reinterpret_cast<const u8*>(quadIdx), sizeof(quadIdx))).IsOk() &&
            device.WriteBuffer(drawUbo, 0u, Span<const u8>(reinterpret_cast<const u8*>(&drawParams), sizeof(drawParams))).IsOk();
        NOVA_CHECK(ctx, gfxOk);
    }

    if (gfxOk) {
        const VertexBufferLayout vbLayout{0u, sizeof(QuadVert), false};
        const VertexAttribute vAttr{0u, 0u, VertexFormat::Float32x2, 0u};
        const ColorTargetState ct{Format::RGBA8Unorm};
        RenderPipelineDesc rpDesc{};
        rpDesc.label = StringView("v01_particle_pso");
        rpDesc.layout = pl;
        rpDesc.vertexShader = vsMod;
        rpDesc.fragmentShader = psMod;
        rpDesc.vertexLayout = {Span<const VertexBufferLayout>(&vbLayout, 1u), Span<const VertexAttribute>(&vAttr, 1u)};
        rpDesc.primitive.cullMode = CullMode::None;
        rpDesc.colorTargets = Span<const ColorTargetState>(&ct, 1u);
        auto psoRes = device.CreateRenderPipeline(rpDesc);
        if (psoRes.IsOk()) pso = psoRes.Value();
        gfxOk = pso.IsValid();
        NOVA_CHECK(ctx, gfxOk);
    }

    if (gfxOk) {
        TextureDesc rtDesc{};
        rtDesc.format = Format::RGBA8Unorm;
        rtDesc.extent = {256u, 256u, 1u};
        rtDesc.mipLevels = 1u;
        rtDesc.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
        auto rtIndRes = device.CreateTexture(rtDesc);
        auto rtDirRes = device.CreateTexture(rtDesc);
        auto rtZeroRes = device.CreateTexture(rtDesc);
        if (rtIndRes.IsOk()) rtInd = rtIndRes.Value();
        if (rtDirRes.IsOk()) rtDir = rtDirRes.Value();
        if (rtZeroRes.IsOk()) rtZero = rtZeroRes.Value();
        gfxOk = rtInd.IsValid() && rtDir.IsValid() && rtZero.IsValid();
        NOVA_CHECK(ctx, gfxOk);
    }
    if (gfxOk) {
        auto rtIndViewRes = device.CreateTextureView(rtInd, {});
        auto rtDirViewRes = device.CreateTextureView(rtDir, {});
        auto rtZeroViewRes = device.CreateTextureView(rtZero, {});
        if (rtIndViewRes.IsOk()) rtIndView = rtIndViewRes.Value();
        if (rtDirViewRes.IsOk()) rtDirView = rtDirViewRes.Value();
        if (rtZeroViewRes.IsOk()) rtZeroView = rtZeroViewRes.Value();
        gfxOk = rtIndView.IsValid() && rtDirView.IsValid() && rtZeroView.IsValid();
        NOVA_CHECK(ctx, gfxOk);
    }

    if (gfxOk) {
        D3D12ComputeBinding gfxBindings[2] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, drawUbo, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 1u, 0u, writeBuf, 0u, kPageBytes, 0u},
        };

        D3D12IndirectDrawDesc drawIndirect{};
        drawIndirect.pipeline = pso;
        drawIndirect.colorTarget = rtIndView;
        drawIndirect.targetWidth = 256u;
        drawIndirect.targetHeight = 256u;
        drawIndirect.vertexBuffer = vb;
        drawIndirect.vertexStride = sizeof(QuadVert);
        drawIndirect.indexBuffer = ib;
        drawIndirect.indexFormat = IndexFormat::Uint16;
        drawIndirect.indirectBuffer = indDrawBuf;
        drawIndirect.indirectOffset = 0u;
        drawIndirect.graphicsBindings = Span<const D3D12ComputeBinding>(gfxBindings, 2u);
        drawIndirect.useDirectDrawInstead = false;

        D3D12IndirectDrawDesc drawDirect = drawIndirect;
        drawDirect.colorTarget = rtDirView;
        drawDirect.useDirectDrawInstead = true;
        drawDirect.directIndexCount = 6u;
        drawDirect.directInstanceCount = 4u;

        D3D12IndirectDrawDesc drawZero = drawIndirect;
        drawZero.colorTarget = rtZeroView;
        drawZero.indirectBuffer = indZeroBuf;
        drawZero.useDirectDrawInstead = false;

        NOVA_CHECK(ctx, device.ExecuteSingleIndirectOrDirectDraw(drawIndirect).IsOk());
        NOVA_CHECK(ctx, device.ExecuteSingleIndirectOrDirectDraw(drawDirect).IsOk());
        NOVA_CHECK(ctx, device.ExecuteSingleIndirectOrDirectDraw(drawZero).IsOk());

        // Now read back GPU compute buffers AND GPU rendered pixels and verify every invariant!
        u8 gpuWrite[kPageBytes]{};
        nova::rhi::compute::DrawIndexedIndirectArgs gpuIndComp{};
        nova::rhi::compute::DrawIndexedIndirectArgs gpuIndDraw{};
        NOVA_CHECK(ctx, device.ReadbackBuffer(writeBuf, 0u, Span<u8>(gpuWrite, kPageBytes)).IsOk());
        NOVA_CHECK(ctx, device.ReadbackBuffer(indCompBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&gpuIndComp), 20u)).IsOk());
        NOVA_CHECK(ctx, device.ReadbackBuffer(indDrawBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&gpuIndDraw), 20u)).IsOk());

        // Verify GPU compute compaction results:
        // alive=4, nextBirthSeq=6, dropped=1, birthSeq=[0,2,4,5], GPU-aged pos0=(33,64), pos1=(96,129), new birthStep=11!
        NOVA_CHECK(ctx, ReadU32(gpuWrite, 0u) == 4u && ReadU32(gpuWrite, 8u) == 6u && ReadU32(gpuWrite, 16u) == 1u);
        NOVA_CHECK(ctx, ReadU32(gpuWrite, kBirthSeqOff + 0u) == 0u && ReadU32(gpuWrite, kBirthSeqOff + 8u) == 2u &&
                            ReadU32(gpuWrite, kBirthSeqOff + 16u) == 4u && ReadU32(gpuWrite, kBirthSeqOff + 24u) == 5u);
        NOVA_CHECK(ctx, ReadU32(gpuWrite, kBirthStepOff + 16u) == 11u && ReadU32(gpuWrite, kBirthStepOff + 24u) == 11u);
        NOVA_CHECK(ctx, NearF(ReadF32(gpuWrite, 64u + 0u), 33.0f) && NearF(ReadF32(gpuWrite, 64u + 4u), 64.0f));
        NOVA_CHECK(ctx, NearF(ReadF32(gpuWrite, 64u + 8u), 96.0f) && NearF(ReadF32(gpuWrite, 64u + 12u), 129.0f));
        NOVA_CHECK(ctx, gpuIndComp.indexCount == 6u && gpuIndComp.instanceCount == 2u);
        NOVA_CHECK(ctx, gpuIndDraw.indexCount == 6u && gpuIndDraw.instanceCount == 4u);

        static constexpr size_t kRgbaBytes = 256u * 256u * 4u;
        Array<u8> pxInd(alloc);
        Array<u8> pxDir(alloc);
        Array<u8> pxZero(alloc);
        bool pxAllocOk = pxInd.Reserve(kRgbaBytes) && pxDir.Reserve(kRgbaBytes) && pxZero.Reserve(kRgbaBytes);
        for (size_t i = 0u; pxAllocOk && i < kRgbaBytes; ++i) {
            pxAllocOk = pxInd.TryPushBack(0u) && pxDir.TryPushBack(0u) && pxZero.TryPushBack(0u);
        }
        NOVA_CHECK(ctx, pxAllocOk && pxInd.Size() == kRgbaBytes && pxDir.Size() == kRgbaBytes &&
                            pxZero.Size() == kRgbaBytes);
        if (pxAllocOk) {
            NOVA_CHECK(ctx, device.Readback(rtInd, Span<u8>(pxInd.Data(), kRgbaBytes)).IsOk());
            NOVA_CHECK(ctx, device.Readback(rtDir, Span<u8>(pxDir.Data(), kRgbaBytes)).IsOk());
            NOVA_CHECK(ctx, device.Readback(rtZero, Span<u8>(pxZero.Data(), kRgbaBytes)).IsOk());

            // Exact Direct vs Single ExecuteIndirect pixel parity!
            NOVA_CHECK(ctx, memcmp(pxInd.Data(), pxDir.Data(), kRgbaBytes) == 0);
            hashes.indirectHash = Hash64(pxInd.Data(), kRgbaBytes, 0u);
            hashes.directHash = Hash64(pxDir.Data(), kRgbaBytes, 0u);
            hashes.litPixels = CountLitPixels(pxInd.Data(), 256u, 256u, 0u, 0u, 256u, 256u);
            NOVA_CHECK(ctx, hashes.indirectHash == hashes.directHash && hashes.indirectHash != 0u);

            // Check each of the 4 GPU-evaluated particle centers rendered in pxInd:
            // Slot 0 (birthSeq 0, Red 0xFF2020FF) @ (33, 64)
            // Slot 1 (birthSeq 2, Green 0xFF20FF20) @ (96, 129)
            // Slot 2 (birthSeq 4, Blue 0xFFFF4020) @ (160, 128)
            // Slot 3 (birthSeq 5, Cyan 0xFFFFFF20) @ (208, 192)
            // Dead slot 1 old position (96, 64) MUST be black (0,0,0,255) — proving GPU compaction removed it!
            auto checkPx = [&](u32 x, u32 y, u8 r, u8 g, u8 b) {
                const size_t off = (static_cast<size_t>(y) * 256u + x) * 4u;
                NOVA_CHECK(ctx, pxInd[off + 0u] == r && pxInd[off + 1u] == g && pxInd[off + 2u] == b);
            };
            checkPx(33u, 64u, 255u, 32u, 32u);
            checkPx(96u, 129u, 32u, 255u, 32u);
            checkPx(160u, 128u, 32u, 64u, 255u);
            checkPx(208u, 192u, 32u, 255u, 255u);
            checkPx(96u, 64u, 0u, 0u, 0u); // Dead particle 1 MUST NOT be drawn!
            // Negative control: zero-instance indirect buffer MUST produce 0 lit pixels!
            NOVA_CHECK(ctx, CountLitPixels(pxZero.Data(), 256u, 256u, 0u, 0u, 256u, 256u) == 0u);

            if (saveCaptures && captureDir && captureDir[0]) {
                NOVA_CHECK(ctx, SaveRgba8Png(alloc, captureDir, "d3d12_v01_gpu_indirect.png", 256u, 256u, pxInd.Data()));
                NOVA_CHECK(ctx, SaveRgba8Png(alloc, captureDir, "d3d12_v01_gpu_direct.png", 256u, 256u, pxDir.Data()));
                NOVA_CHECK(ctx, SaveRgba8Png(alloc, captureDir, "d3d12_v01_gpu_zero_indirect.png", 256u, 256u, pxZero.Data()));
            }
        }
    }

    // ---- 2C: Live GPU step-31->32 smoke death/drop + step-32->33 spark GPU integration ----
    if (coreBufsOk) {
        // Node 20 (cap=1): birthSeq=0 at step 31 (1.5, -2.9), birthStep=2, expireDelta=30 -> dies at step 32!
        // Burst 2 requests 2 spawns -> GPU accepts birthSeq=1 at (31.5, 0), drops 1!
        static constexpr u32 kCap1 = 1u;
        static constexpr u32 kPage1 = 64u + 60u * kCap1; // 124 B
        u8 n20Read[kPage1]{};
        u8 n20Stage[kPage1]{};
        WriteU32(n20Read, 0u, 1u);
        WriteU32(n20Read, 4u, kCap1);
        WriteU32(n20Read, 8u, 1u);
        WriteU32(n20Read, 32u, 1u);
        WriteSoaParticle(n20Read, kCap1, 0u, 1.5f, -2.9f, 0.0f, -12.0f, 0.25f, 30u, 0u, 0.0f, 0.0f, 16.0f, 16.0f,
                         0xFFFFFFFFu, 2u);
        memcpy(n20Stage, n20Read, 64u);
        u8 n20Spawns[2u * 64u]{};
        WriteSpawnReq64(n20Spawns, 0u, 31.5f, 0.0f, 0.0f, -12.0f, 0.25f, 30u, 0.0f, 0.0f, 16.0f, 16.0f, 0xFFFFFFFFu);
        WriteSpawnReq64(n20Spawns, 1u, 31.5f, 0.0f, 0.0f, -12.0f, 0.25f, 30u, 0.0f, 0.0f, 16.0f, 16.0f, 0xFFFFFFFFu);

        SimUniformsGpu u20{};
        u20.capacity = 1u;
        u20.substepLow = 32u;
        u20.workgroupSize = 64u;
        u20.stepDt = 1.0f / 120.0f;
        u20.speedLimit = 12.0f;
        u20.emitterId = 20u;
        u20.spawnRequestCount = 2u;

        // Node 30 (cap=2): 2 sparks born at step 32 at OLD parent (1.5, -2.9), vel (6, -6) -> step 33 GPU ages to (1.55, -2.95)!
        static constexpr u32 kCap2 = 2u;
        static constexpr u32 kPage2 = 64u + 60u * kCap2; // 184 B
        u8 n30Read[kPage2]{};
        u8 n30Stage[kPage2]{};
        WriteU32(n30Read, 0u, 2u);
        WriteU32(n30Read, 4u, kCap2);
        WriteU32(n30Read, 8u, 2u);
        WriteU32(n30Read, 32u, 1u);
        WriteSoaParticle(n30Read, kCap2, 0u, 1.5f, -2.9f, 6.0f, -6.0f, 0.25f, 30u, 0u, 0.0f, 0.0f, 3.0f, 3.0f,
                         0xFF00AAFFu, 32u);
        WriteSoaParticle(n30Read, kCap2, 1u, 1.5f, -2.9f, 6.0f, -6.0f, 0.25f, 30u, 1u, 0.0f, 0.0f, 3.0f, 3.0f,
                         0xFF00AAFFu, 32u);
        memcpy(n30Stage, n30Read, 64u);

        SimUniformsGpu u30{};
        u30.capacity = 2u;
        u30.substepLow = 33u;
        u30.workgroupSize = 64u;
        u30.stepDt = 1.0f / 120.0f;
        u30.emitterId = 30u;
        u30.spawnRequestCount = 0u;

        const BufferHandle u20Buf = makeBuf("n20_u", BufferUsage::Uniform, 256u);
        const BufferHandle r20Buf = makeBuf("n20_r", BufferUsage::Storage, 256u);
        const BufferHandle s20Buf = makeBuf("n20_s", BufferUsage::Storage, 256u);
        const BufferHandle w20Buf = makeBuf("n20_w", BufferUsage::Storage, 256u);
        const BufferHandle sp20Buf = makeBuf("n20_sp", BufferUsage::Storage, 256u);
        const BufferHandle u30Buf = makeBuf("n30_u", BufferUsage::Uniform, 256u);
        const BufferHandle r30Buf = makeBuf("n30_r", BufferUsage::Storage, 256u);
        const BufferHandle s30Buf = makeBuf("n30_s", BufferUsage::Storage, 256u);

        const bool subBufsOk = u20Buf.IsValid() && r20Buf.IsValid() && s20Buf.IsValid() && w20Buf.IsValid() &&
                               sp20Buf.IsValid() && u30Buf.IsValid() && r30Buf.IsValid() && s30Buf.IsValid();
        NOVA_CHECK(ctx, subBufsOk);
        if (subBufsOk) {
            NOVA_CHECK(ctx, device.WriteBuffer(u20Buf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&u20), sizeof(u20))).IsOk());
            NOVA_CHECK(ctx, device.WriteBuffer(r20Buf, 0u, Span<const u8>(n20Read, kPage1)).IsOk());
            NOVA_CHECK(ctx, device.WriteBuffer(s20Buf, 0u, Span<const u8>(n20Stage, kPage1)).IsOk());
            NOVA_CHECK(ctx, device.WriteBuffer(sp20Buf, 0u, Span<const u8>(n20Spawns, sizeof(n20Spawns))).IsOk());
            NOVA_CHECK(ctx, device.WriteBuffer(u30Buf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&u30), sizeof(u30))).IsOk());
            NOVA_CHECK(ctx, device.WriteBuffer(r30Buf, 0u, Span<const u8>(n30Read, kPage2)).IsOk());
            NOVA_CHECK(ctx, device.WriteBuffer(s30Buf, 0u, Span<const u8>(n30Stage, kPage2)).IsOk());

            D3D12ComputeBinding n20Age[4] = {
                {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, u20Buf, 0u, 256u, 0u},
                {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, r20Buf, 0u, kPage1, 0u},
                {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, s20Buf, 0u, kPage1, 0u},
                {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, 4u, 4u},
            };
            D3D12ComputeBinding n20Scan[5] = {
                {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, u20Buf, 0u, 256u, 0u},
                {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, s20Buf, 0u, kPage1, 0u},
                {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, 4u, 4u},
                {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, 4u, 4u},
                {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
            };
            D3D12ComputeBinding n20Comp[6] = {
                {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, u20Buf, 0u, 256u, 0u},
                {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, s20Buf, 0u, kPage1, 0u},
                {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, w20Buf, 0u, kPage1, 0u},
                {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, 4u, 4u},
                {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, 4u, 4u},
                {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
            };
            D3D12ComputeBinding n20Emit[5] = {
                {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, u20Buf, 0u, 256u, 0u},
                {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, s20Buf, 0u, kPage1, 0u},
                {D3D12ComputeBinding::Kind::RawSrv, 1u, 0u, sp20Buf, 0u, sizeof(n20Spawns), 0u},
                {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, w20Buf, 0u, kPage1, 0u},
                {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
            };
            D3D12ComputeBinding n30Age[4] = {
                {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, u30Buf, 0u, 256u, 0u},
                {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, r30Buf, 0u, kPage2, 0u},
                {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, s30Buf, 0u, kPage2, 0u},
                {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, 8u, 4u},
            };
            D3D12ComputePassDesc v01Passes[5] = {
                {dxil.csAgeMark.AsSpan(), Span<const D3D12ComputeBinding>(n20Age, 4u), 1u, 1u, 1u, true},
                {dxil.csPrefixScan.AsSpan(), Span<const D3D12ComputeBinding>(n20Scan, 5u), 1u, 1u, 1u, true},
                {dxil.csStableCompact.AsSpan(), Span<const D3D12ComputeBinding>(n20Comp, 6u), 1u, 1u, 1u, true},
                {dxil.csNormalEmit.AsSpan(), Span<const D3D12ComputeBinding>(n20Emit, 5u), 1u, 1u, 1u, true},
                {dxil.csAgeMark.AsSpan(), Span<const D3D12ComputeBinding>(n30Age, 4u), 1u, 1u, 1u, true},
            };
            NOVA_CHECK(ctx, device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(v01Passes, 5u)).IsOk());

            u8 out20[kPage1]{};
            u8 out30[kPage2]{};
            NOVA_CHECK(ctx, device.ReadbackBuffer(w20Buf, 0u, Span<u8>(out20, kPage1)).IsOk());
            NOVA_CHECK(ctx, device.ReadbackBuffer(s30Buf, 0u, Span<u8>(out30, kPage2)).IsOk());
            // Node 20 GPU output at step 32: alive=1, nextBirthSeq=2, dropped=1, pos=(31.5, 0), birthSeq=1, birthStep=32!
            NOVA_CHECK(ctx, ReadU32(out20, 0u) == 1u && ReadU32(out20, 8u) == 2u && ReadU32(out20, 16u) == 1u);
            NOVA_CHECK(ctx, NearF(ReadF32(out20, 64u), 31.5f) && ReadU32(out20, 64u + 24u) == 1u &&
                                ReadU32(out20, 64u + 52u) == 32u);
            // Node 30 GPU output at step 33: both sparks integrated on GPU to (1.55, -2.95)!
            NOVA_CHECK(ctx, NearF(ReadF32(out30, 64u + 0u), 1.55f) && NearF(ReadF32(out30, 64u + 4u), -2.95f));
            NOVA_CHECK(ctx, NearF(ReadF32(out30, 64u + 8u), 1.55f) && NearF(ReadF32(out30, 64u + 12u), -2.95f));
        }

        (void)device.WaitIdle();
        if (u20Buf.IsValid()) (void)device.DestroyBuffer(u20Buf);
        if (r20Buf.IsValid()) (void)device.DestroyBuffer(r20Buf);
        if (s20Buf.IsValid()) (void)device.DestroyBuffer(s20Buf);
        if (w20Buf.IsValid()) (void)device.DestroyBuffer(w20Buf);
        if (sp20Buf.IsValid()) (void)device.DestroyBuffer(sp20Buf);
        if (u30Buf.IsValid()) (void)device.DestroyBuffer(u30Buf);
        if (r30Buf.IsValid()) (void)device.DestroyBuffer(r30Buf);
        if (s30Buf.IsValid()) (void)device.DestroyBuffer(s30Buf);
    }

    (void)device.WaitIdle();
    if (rtIndView.IsValid()) (void)device.DestroyTextureView(rtIndView);
    if (rtDirView.IsValid()) (void)device.DestroyTextureView(rtDirView);
    if (rtZeroView.IsValid()) (void)device.DestroyTextureView(rtZeroView);
    if (rtInd.IsValid()) (void)device.DestroyTexture(rtInd);
    if (rtDir.IsValid()) (void)device.DestroyTexture(rtDir);
    if (rtZero.IsValid()) (void)device.DestroyTexture(rtZero);
    if (pso.IsValid()) (void)device.DestroyRenderPipeline(pso);
    if (pl.IsValid()) (void)device.DestroyPipelineLayout(pl);
    if (bgl.IsValid()) (void)device.DestroyBindGroupLayout(bgl);
    if (vsMod.IsValid()) (void)device.DestroyShaderModule(vsMod);
    if (psMod.IsValid()) (void)device.DestroyShaderModule(psMod);
    if (vb.IsValid()) (void)device.DestroyBuffer(vb);
    if (ib.IsValid()) (void)device.DestroyBuffer(ib);
    if (drawUbo.IsValid()) (void)device.DestroyBuffer(drawUbo);
    if (simBuf.IsValid()) (void)device.DestroyBuffer(simBuf);
    if (simDrawBuf.IsValid()) (void)device.DestroyBuffer(simDrawBuf);
    if (readBuf.IsValid()) (void)device.DestroyBuffer(readBuf);
    if (stageBuf.IsValid()) (void)device.DestroyBuffer(stageBuf);
    if (writeBuf.IsValid()) (void)device.DestroyBuffer(writeBuf);
    if (drawStageBuf.IsValid()) (void)device.DestroyBuffer(drawStageBuf);
    if (aliveBuf.IsValid()) (void)device.DestroyBuffer(aliveBuf);
    if (prefixBuf.IsValid()) (void)device.DestroyBuffer(prefixBuf);
    if (blockBuf.IsValid()) (void)device.DestroyBuffer(blockBuf);
    if (indCompBuf.IsValid()) (void)device.DestroyBuffer(indCompBuf);
    if (indDrawBuf.IsValid()) (void)device.DestroyBuffer(indDrawBuf);
    if (indZeroBuf.IsValid()) (void)device.DestroyBuffer(indZeroBuf);
    if (spawnBuf.IsValid()) (void)device.DestroyBuffer(spawnBuf);

    return hashes;
}

// ============================================================================
// Case 3 [Normal, Boundary, Failure, Recovery]: V07 Dual-Target Trail/Ribbon +
// 65,535 Index Split + Atomic Tail-Capacity Reject & Recovery on Real D3D12 GPU
// ============================================================================
void RunCase3_V07TrailRibbonGpu(TestContext& ctx, D3D12Device& device, AllocatorContext alloc,
                                const LoadedDxilSet& dxil, const char* captureDir) noexcept {
    // 3A: Dual-target detach, tail expiry, slot reuse without cross-line artifacts.
    TrailConfig cfg{};
    cfg.space = CoordinateSpace2D::World;
    cfg.samplingMode = TrailSamplingMode::Equidistant;
    cfg.overflowPolicy = TrailOverflowPolicy::StrictReject;
    cfg.spacing = 4.0;
    cfg.pointLifetime = 0.5;
    cfg.maxPoints = 64u;
    cfg.maxSubstepsPerStep = 32u;

    TrailHistory2D trail;
    NOVA_CHECK(ctx, trail.Initialize(alloc, cfg, 7u, 1u).IsOk());
    // Run 1: x=20..88, y=64
    NOVA_CHECK(ctx, trail.StepSample(1u, 0.0, Vec2(20.0f, 64.0f)).IsOk());
    NOVA_CHECK(ctx, trail.StepSample(2u, 0.1, Vec2(88.0f, 64.0f)).IsOk());
    // Explicit Detach() -> gap x=104..152 MUST remain completely empty on GPU!
    trail.Detach();
    // Run 2: x=168..236, y=64
    NOVA_CHECK(ctx, trail.StepSample(3u, 0.2, Vec2(168.0f, 64.0f)).IsOk());
    NOVA_CHECK(ctx, trail.StepSample(4u, 0.3, Vec2(236.0f, 64.0f)).IsOk());

    StripStyle style{};
    style.widthStart = 12.0f;
    style.widthEnd = 12.0f;
    style.colorStartRGBA = 0xFF20E0FFu;
    style.colorEndRGBA = 0xFF20FF40u;
    style.uvMode = StripUvMode::Tile;
    style.tilePeriod = 16.0f;
    GeometrySubmitMeta meta{};

    const uint64_t samplesBefore = trail.SampleCount();
    const Transform2D mainCam = Transform2D::Identity();
    const Transform2D halfCam = Transform2D::Scaling(Vec2(0.5f, 0.5f));
    MemoryGeometrySink sinkMainA, sinkHalfA, sinkMainB, sinkHalfB;
    NOVA_CHECK(ctx, sinkMainA.Initialize(alloc).IsOk() && sinkHalfA.Initialize(alloc).IsOk() &&
                        sinkMainB.Initialize(alloc).IsOk() && sinkHalfB.Initialize(alloc).IsOk());
    NOVA_CHECK(ctx, trail.ExtractToSink(sinkMainA, 0.3, style, Transform2D::Identity(), mainCam, 1.0f, meta).IsOk());
    NOVA_CHECK(ctx, trail.ExtractToSink(sinkHalfA, 0.3, style, Transform2D::Identity(), halfCam, 1.0f, meta).IsOk());
    NOVA_CHECK(ctx, trail.ExtractToSink(sinkHalfB, 0.3, style, Transform2D::Identity(), halfCam, 1.0f, meta).IsOk());
    NOVA_CHECK(ctx, trail.ExtractToSink(sinkMainB, 0.3, style, Transform2D::Identity(), mainCam, 1.0f, meta).IsOk());
    NOVA_CHECK(ctx, trail.SampleCount() == samplesBefore);
    NOVA_CHECK(ctx, sinkMainA.Vertices().Size() == sinkMainB.Vertices().Size() &&
                        sinkHalfA.Vertices().Size() == sinkHalfB.Vertices().Size());

    // Render BOTH targets (256x256 Main & 128x128 Half) on REAL D3D12 GPU!
    Array<u8> mainRgba(alloc);
    Array<u8> halfRgba(alloc);
    const TrailBatchUpload mainBatch[1] = {{sinkMainA.Vertices(), sinkMainA.Indices16()}};
    const TrailBatchUpload halfBatch[1] = {{sinkHalfA.Vertices(), sinkHalfA.Indices16()}};
    NOVA_CHECK(ctx, RenderTrailBatchesD3D12(device, alloc, dxil, 256u, 256u, {0.0f, 0.0f, 256.0f, 256.0f, 1.0f},
                                            Span<const TrailBatchUpload>(mainBatch, 1u), mainRgba));
    NOVA_CHECK(ctx, RenderTrailBatchesD3D12(device, alloc, dxil, 128u, 128u, {0.0f, 0.0f, 128.0f, 128.0f, 1.0f},
                                            Span<const TrailBatchUpload>(halfBatch, 1u), halfRgba));

    // Verify Run 1 lit, Run 2 lit, and ZERO cross-line pixels in the detached gap on BOTH targets!
    const u32 mainRun1 = CountLitPixels(mainRgba.Data(), 256u, 256u, 24u, 58u, 84u, 70u);
    const u32 mainGap = CountLitPixels(mainRgba.Data(), 256u, 256u, 104u, 0u, 152u, 256u);
    const u32 mainRun2 = CountLitPixels(mainRgba.Data(), 256u, 256u, 172u, 58u, 232u, 70u);
    const u32 halfRun1 = CountLitPixels(halfRgba.Data(), 128u, 128u, 12u, 29u, 42u, 35u);
    const u32 halfGap = CountLitPixels(halfRgba.Data(), 128u, 128u, 52u, 0u, 76u, 128u);
    const u32 halfRun2 = CountLitPixels(halfRgba.Data(), 128u, 128u, 86u, 29u, 116u, 35u);
    NOVA_CHECK(ctx, mainRun1 > 400u && mainRun2 > 400u && mainGap == 0u);
    NOVA_CHECK(ctx, halfRun1 > 100u && halfRun2 > 100u && halfGap == 0u);
    if (captureDir && captureDir[0]) {
        NOVA_CHECK(ctx, SaveRgba8Png(alloc, captureDir, "d3d12_v07_detach_main256.png", 256u, 256u, mainRgba.Data()));
        NOVA_CHECK(ctx, SaveRgba8Png(alloc, captureDir, "d3d12_v07_detach_half128.png", 128u, 128u, halfRgba.Data()));
    }

    // Tail expiry: stop emitting and advance t=0.65 (run 1 expired, run 2 survives) -> t=0.90 (all expired -> 0 lit!)
    trail.SetEmitting(false);
    NOVA_CHECK(ctx, trail.StepSample(5u, 0.65, Vec2(240.0f, 64.0f)).IsOk());
    MemoryGeometrySink sinkMidExp;
    NOVA_CHECK(ctx, sinkMidExp.Initialize(alloc).IsOk());
    NOVA_CHECK(ctx, trail.ExtractToSink(sinkMidExp, 0.65, style, Transform2D::Identity(), mainCam, 1.0f, meta).IsOk());
    Array<u8> expRgba(alloc);
    const TrailBatchUpload expBatch[1] = {{sinkMidExp.Vertices(), sinkMidExp.Indices16()}};
    NOVA_CHECK(ctx, RenderTrailBatchesD3D12(device, alloc, dxil, 256u, 256u, {0.0f, 0.0f, 256.0f, 256.0f, 1.0f},
                                            Span<const TrailBatchUpload>(expBatch, 1u), expRgba));
    NOVA_CHECK(ctx, CountLitPixels(expRgba.Data(), 256u, 256u, 24u, 58u, 84u, 70u) == 0u);
    NOVA_CHECK(ctx, CountLitPixels(expRgba.Data(), 256u, 256u, 172u, 58u, 232u, 70u) > 400u);
    NOVA_CHECK(ctx, trail.StepSample(6u, 0.90, Vec2(240.0f, 64.0f)).IsOk() && trail.IsEmpty());

    // Slot reuse without cross-line artifacts: ReuseSlot(2) + new trail at y=192 + ribbon isolation!
    trail.ReuseSlot(2u);
    trail.SetEmitting(true);
    NOVA_CHECK(ctx, trail.InstanceGeneration() == 2u && trail.IsEmpty());
    NOVA_CHECK(ctx, trail.StepSample(1u, 10.0, Vec2(168.0f, 192.0f)).IsOk());
    NOVA_CHECK(ctx, trail.StepSample(2u, 10.1, Vec2(236.0f, 192.0f)).IsOk());
    MemoryGeometrySink sinkReused;
    NOVA_CHECK(ctx, sinkReused.Initialize(alloc).IsOk());
    NOVA_CHECK(ctx, trail.ExtractToSink(sinkReused, 10.1, style, Transform2D::Identity(), mainCam, 1.0f, meta).IsOk());
    Array<u8> reusedRgba(alloc);
    const TrailBatchUpload reusedBatch[1] = {{sinkReused.Vertices(), sinkReused.Indices16()}};
    NOVA_CHECK(ctx, RenderTrailBatchesD3D12(device, alloc, dxil, 256u, 256u, {0.0f, 0.0f, 256.0f, 256.0f, 0.0f},
                                            Span<const TrailBatchUpload>(reusedBatch, 1u), reusedRgba));
    // Old y=64 band AND middle y=100..160 band MUST have 0 cross-line pixels; new y=192 band lit!
    NOVA_CHECK(ctx, CountLitPixels(reusedRgba.Data(), 256u, 256u, 0u, 0u, 256u, 160u) == 0u);
    NOVA_CHECK(ctx, CountLitPixels(reusedRgba.Data(), 256u, 256u, 172u, 186u, 232u, 198u) > 400u);
    if (captureDir && captureDir[0]) {
        NOVA_CHECK(ctx, SaveRgba8Png(alloc, captureDir, "d3d12_v07_slot_reuse.png", 256u, 256u, reusedRgba.Data()));
    }

    // Particle ribbon grouping + recycled slot isolation rendered on D3D12 GPU!
    const ParticleRibbonSample ribSamples[5] = {
        {1u, 0u, 10u, 1u, 1u, Vec2(20.0f, 64.0f), 12.0f, 0xFF2020FFu, 0.1f, 1.0f, true},
        {1u, 0u, 20u, 2u, 2u, Vec2(20.0f, 192.0f), 12.0f, 0xFF20FF20u, 0.1f, 1.0f, true},
        {1u, 0u, 10u, 3u, 3u, Vec2(220.0f, 64.0f), 12.0f, 0xFF2020FFu, 0.1f, 1.0f, true},
        {1u, 0u, 20u, 4u, 4u, Vec2(220.0f, 192.0f), 12.0f, 0xFF20FF20u, 0.1f, 1.0f, true},
        {1u, 0u, 30u, 5u, 5u, Vec2(128.0f, 128.0f), 12.0f, 0xFFFF2020u, 0.0f, 1.0f, true}, // solitary reused slot!
    };
    MemoryGeometrySink ribSink;
    NOVA_CHECK(ctx, ribSink.Initialize(alloc).IsOk());
    RibbonGroupingOptions grp{};
    grp.isolateByParentBirthSeq = true;
    StripStyle ribStyle = style;
    ribStyle.widthStart = 12.0f;
    ribStyle.widthEnd = 12.0f;
    const auto ribRes = StripMeshGenerator2D::ExtractParticleRibbons(
        alloc, ribSink, Span<const ParticleRibbonSample>(ribSamples, 5u), grp, ribStyle, Transform2D::Identity(),
        mainCam, 1.0f, meta);
    NOVA_CHECK(ctx, ribRes.IsOk() && ribRes.Value().totalVertices == 8u && ribRes.Value().totalIndices == 12u);
    Array<u8> ribRgba(alloc);
    const TrailBatchUpload ribBatch[1] = {{ribSink.Vertices(), ribSink.Indices16()}};
    NOVA_CHECK(ctx, RenderTrailBatchesD3D12(device, alloc, dxil, 256u, 256u, {0.0f, 0.0f, 256.0f, 256.0f, 0.0f},
                                            Span<const TrailBatchUpload>(ribBatch, 1u), ribRgba));
    NOVA_CHECK(ctx, CountLitPixels(ribRgba.Data(), 256u, 256u, 30u, 58u, 210u, 70u) > 1000u);
    NOVA_CHECK(ctx, CountLitPixels(ribRgba.Data(), 256u, 256u, 30u, 186u, 210u, 198u) > 1000u);
    NOVA_CHECK(ctx, CountLitPixels(ribRgba.Data(), 256u, 256u, 0u, 96u, 256u, 160u) == 0u); // Zero cross-line or solitary pixel!
    if (captureDir && captureDir[0]) {
        NOVA_CHECK(ctx, SaveRgba8Png(alloc, captureDir, "d3d12_v07_ribbon_dual.png", 256u, 256u, ribRgba.Data()));
    }

    // 3B: 65,535 uint16 index split (32,768 sections -> 65,538 verts, 196,602 indices, 1,703,964 B),
    // atomic tail-capacity rejection + recovery, AND real D3D12 dual-batch GPU seam rendering!
    static constexpr uint32_t kSections = 32768u;
    Array<PolylinePoint> longLine(alloc);
    NOVA_CHECK(ctx, longLine.Reserve(kSections));
    for (uint32_t i = 0u; i < kSections; ++i) {
        PolylinePoint pp{};
        pp.position = Vec2(static_cast<float>(i), 0.0f);
        pp.colorRGBA = nova::render::geometry::LerpRGBA8(0xFF0000FFu, 0xFF00FF00u,
                                 static_cast<float>(i) / static_cast<float>(kSections - 1u));
        pp.hasExplicitColor = true;
        (void)longLine.TryPushBack(pp);
    }

    StripStyle splitStyle{};
    splitStyle.widthStart = 2.0f;
    splitStyle.widthEnd = 2.0f;
    splitStyle.uvMode = StripUvMode::Tile;
    splitStyle.tilePeriod = 4.0f;

    // Failure: 40-byte-short atomic rejection (0 partial batches/vertices/indices!).
    MemoryGeometrySink splitSink;
    MemoryGeometrySink::Budget tightBudget{};
    tightBudget.maxVertices = 65536u;
    tightBudget.maxIndices16 = 200000u;
    tightBudget.maxPayloadBytes = 65536ull * 20ull + 196602ull * 2ull; // exact 40 B short!
    NOVA_CHECK(ctx, splitSink.Initialize(alloc, tightBudget).IsOk());

    GeometryRejectInfo reject{};
    const auto failRes = StripMeshGenerator2D::ExtractPolyline(alloc, splitSink, longLine.AsSpan(), splitStyle,
                                                               Transform2D::Identity(), mainCam, 1.0f, meta,
                                                               GeometryBatchLimits{}, &reject);
    NOVA_CHECK(ctx, failRes.IsErr() && failRes.GetError().code == ErrorCode::OutOfCapacity);
    NOVA_CHECK(ctx, reject.kind == GeometryRejectKind::CapacityExceeded && reject.requiredCount == 65538u &&
                        reject.requiredBytes == 1703964u && (reject.requiredBytes - reject.availableBytes) == 40u);
    NOVA_CHECK(ctx, splitSink.Segments().IsEmpty() && splitSink.Vertices().IsEmpty() && splitSink.Indices16().IsEmpty());

    // Also verify ComputeTrailHistoryPage atomic triangle budget rejection + recovery!
    {
        ComputeTrailConfig tcfg{};
        tcfg.mode = ComputeTrailMode::TrailPerParticle;
        tcfg.uvMode = ComputeTrailUvMode::TileArcLength;
        tcfg.capacity = 16u;
        tcfg.minSpacing = 1.0f;
        tcfg.pointLifetimeSeconds = 1.0f;
        tcfg.defaultWidth = 2.0f;
        tcfg.uvTilePeriod = 2.0f;
        ComputeTrailHistoryPage cTrail;
        NOVA_CHECK(ctx, cTrail.Initialize(alloc, tcfg, 1.0f / 120.0f).IsOk());
        for (u32 i = 0u; i < 5u; ++i) {
            NOVA_CHECK(ctx, cTrail.AppendTrailSample(1u, 1u, 40u, 100u, i, Vec2(static_cast<float>(i * 2u), 0.0f),
                                                     2.0f, 0xFFFFFFFFu)
                                .IsOk());
        }
        ComputeTrailStripOutput cOut;
        NOVA_CHECK(ctx, cOut.Initialize(alloc).IsOk());
        // Needs 8 triangles; budget=4 MUST reject atomically with 0 partial output!
        NOVA_CHECK(ctx, cTrail.BuildStripForViewport(ComputeViewportRect2D{}, 4u, cOut).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, cOut.budgetExceeded && cOut.triangles.IsEmpty() && cOut.vertices.IsEmpty());
        // Recovery with budget=16 succeeds!
        NOVA_CHECK(ctx, cTrail.BuildStripForViewport(ComputeViewportRect2D{}, 16u, cOut).IsOk());
        NOVA_CHECK(ctx, !cOut.budgetExceeded && cOut.triangleCount == 8u);
    }

    // Recovery: expand budget to exact 65,538 verts / 1,703,964 B -> succeeds with 2 batches!
    MemoryGeometrySink::Budget goodBudget = tightBudget;
    goodBudget.maxVertices = 65538u;
    goodBudget.maxPayloadBytes = 1703964u;
    splitSink.SetBudget(goodBudget);
    const auto okRes = StripMeshGenerator2D::ExtractPolyline(alloc, splitSink, longLine.AsSpan(), splitStyle,
                                                             Transform2D::Identity(), mainCam, 1.0f, meta,
                                                             GeometryBatchLimits{}, &reject);
    NOVA_CHECK(ctx, okRes.IsOk() && okRes.Value().batchCount == 2u && okRes.Value().totalVertices == 65538u &&
                        okRes.Value().totalIndices == 196602u && okRes.Value().totalPayloadBytes == 1703964u);
    NOVA_CHECK(ctx, splitSink.Segments().Size() == 2u && splitSink.Segments()[0].vertexCount == 65534u &&
                        splitSink.Segments()[1].vertexCount == 4u);

    // Exact UV & color seam continuity at batch 0 end == batch 1 start!
    const Vertex2D& b0L = splitSink.Vertices()[65532u];
    const Vertex2D& b0R = splitSink.Vertices()[65533u];
    const Vertex2D& b1L = splitSink.Vertices()[65534u];
    const Vertex2D& b1R = splitSink.Vertices()[65535u];
    NOVA_CHECK(ctx, NearF(b0L.x, b1L.x) && NearF(b0L.y, b1L.y) && NearF(b0L.u, b1L.u) && NearF(b0L.v, b1L.v) &&
                        b0L.colorRGBA == b1L.colorRGBA);
    NOVA_CHECK(ctx, NearF(b0R.u, b1R.u) && b0R.colorRGBA == b1R.colorRGBA);

    // Render BOTH batches of the 65,535-split strip on REAL D3D12 GPU zoomed on the seam [32764..32767]!
    // Batch 0 draws x=[0..32766] (65,534 verts, 196,596 indices), Batch 1 draws x=[32766..32767] (4 verts, 6 indices).
    // Seam sits at x = 32766.0 -> screen pixel x = (2/3) * 256 ~= 170.67!
    const auto& seg0 = splitSink.Segments()[0];
    const auto& seg1 = splitSink.Segments()[1];
    const TrailBatchUpload splitBatches[2] = {
        {Span<const Vertex2D>(splitSink.Vertices().Data() + seg0.firstVertex, seg0.vertexCount),
         Span<const u16>(splitSink.Indices16().Data() + seg0.firstIndex, seg0.indexCount)},
        {Span<const Vertex2D>(splitSink.Vertices().Data() + seg1.firstVertex, seg1.vertexCount),
         Span<const u16>(splitSink.Indices16().Data() + seg1.firstIndex, seg1.indexCount)},
    };
    Array<u8> seamRgba(alloc);
    NOVA_CHECK(ctx, RenderTrailBatchesD3D12(device, alloc, dxil, 256u, 64u,
                                            {32764.0f, -2.0f, 32767.0f, 2.0f, 1.0f},
                                            Span<const TrailBatchUpload>(splitBatches, 2u), seamRgba));

    // Verify ZERO black seam crack pixels across the entire centerline y=32 from x=4..251,
    // AND smooth continuous blue (tiled frac(U)) & green across the seam boundary at x=170..171!
    u32 seamCracks = 0u;
    int maxJumpB = 0;
    for (u32 x = 4u; x < 252u; ++x) {
        const size_t off = (32u * 256u + x) * 4u;
        if (seamRgba[off + 1u] < 200u || seamRgba[off + 2u] < 50u) {
            ++seamCracks;
        }
        if (x >= 165u && x <= 176u) {
            const size_t prevOff = (32u * 256u + (x - 1u)) * 4u;
            const int dB = abs(static_cast<int>(seamRgba[off + 2u]) - static_cast<int>(seamRgba[prevOff + 2u]));
            if (dB > maxJumpB) {
                maxJumpB = dB;
            }
        }
    }
    NOVA_CHECK(ctx, seamCracks == 0u && maxJumpB <= 4);
    if (captureDir && captureDir[0]) {
        NOVA_CHECK(ctx, SaveRgba8Png(alloc, captureDir, "d3d12_v07_split65535_seam.png", 256u, 64u, seamRgba.Data()));
    }

    printf("V07_D3D12_GPU mainGap=%u halfGap=%u seamCracks=%u seamMaxDeltaB=%d batches=2 verts=65538 indices=196602\n",
           mainGap, halfGap, seamCracks, maxJumpB);
}

// ============================================================================
// Case 4 [Failure]: ForceGpu Non-Compute Reject, Preflight & Analytic Layout Reject
// ============================================================================
void RunCase4_FailureRejections(TestContext& ctx) noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);
    FixedArray<ComputeEmitterPlanInput, 4> inputs{};
    for (u32 i = 0u; i < 4u; ++i) {
        inputs[i].emitterId = descs[i].emitterId;
        inputs[i].maxParticles = descs[i].maxParticles;
        inputs[i].deathParentEmitterId = descs[i].deathParentEmitterId;
        inputs[i].analyticEligible = descs[i].analyticEligible;
        inputs[i].requiresStatefulHistory = descs[i].requiresStatefulHistory;
        inputs[i].hasTrailHistory = descs[i].hasTrail;
        inputs[i].cpuEquivalentAvailable = true;
    }
    const auto graphRes = BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(inputs.Data(), 4u));
    NOVA_CHECK(ctx, graphRes.IsOk());
    if (graphRes.IsErr()) {
        return;
    }

    // 4A: ForceGpu on WebGL2 -> MUST reject entire effect with UnsupportedPlatform & zero partial publish!
    ComputeDeviceCapabilities webgl2Caps{};
    webgl2Caps.backend = BackendType::WebGL2;
    webgl2Caps.profile = GraphicsProfile::WebWebGL2;
    webgl2Caps.supportsAnalyticGpu = true;
    NOVA_CHECK(ctx, SelectComputeEffectPlan(graphRes.Value(), webgl2Caps, SimMode::ForceGpu).Code() ==
                        ErrorCode::UnsupportedPlatform);
    const ComputeEffectPlanReport webglEval = EvaluateComputeEffectPlan(graphRes.Value(), webgl2Caps, SimMode::ForceGpu);
    NOVA_CHECK(ctx, !webglEval.supported && webglEval.diagnostic == CapabilityDiagnosticCode::UnsupportedCapability);
    NOVA_CHECK(ctx, webglEval.groupDecisions[0u].selectedPath == ComputeExecutionPath::None);

    // 4B: ForceGpu on Android GLES3 -> MUST reject entire effect!
    ComputeDeviceCapabilities gles3Caps = webgl2Caps;
    gles3Caps.profile = GraphicsProfile::AndroidGLES3;
    NOVA_CHECK(ctx, SelectComputeEffectPlan(graphRes.Value(), gles3Caps, SimMode::ForceGpu).Code() ==
                        ErrorCode::UnsupportedPlatform);

    // 4C: Missing async completion summary -> ForceGpu rejected!
    ComputeDeviceCapabilities noSumCaps = MakeCapableD3D12Caps(1u);
    noSumCaps.supportsAsyncCompletionSummary = false;
    const ComputeEffectPlanReport noSumEval = EvaluateComputeEffectPlan(graphRes.Value(), noSumCaps, SimMode::ForceGpu);
    NOVA_CHECK(ctx, !noSumEval.supported &&
                        noSumEval.groupDecisions[1u].computeExclusion ==
                            ComputeExclusionReason::MissingAsyncCompletionSummary);

    // 4D: Analytic invalid vertex layouts rejected!
    AnalyticDualStreamLayoutSpec badInt = MakeAnalyticDualStreamLayout(true);
    badInt.attributes[6].format = VertexFormat::Float32;
    const AnalyticLayoutDiagnostic badIntDiag = ValidateAnalyticDualStreamLayout(badInt.Desc(), true);
    NOVA_CHECK(ctx, !badIntDiag.valid && badIntDiag.reason == AnalyticRejectReason::WrongIntegerInterpretation);

    AnalyticDualStreamLayoutSpec shortStride = MakeAnalyticDualStreamLayout(true);
    shortStride.buffers[1].stride = 63u;
    const AnalyticLayoutDiagnostic shortDiag = ValidateAnalyticDualStreamLayout(shortStride.Desc(), true);
    NOVA_CHECK(ctx, !shortDiag.valid && shortDiag.reason == AnalyticRejectReason::InvalidLayoutStride);

    printf("FAILURE_REJECTIONS forceGpuWebGL2=REJECTED forceGpuGLES3=REJECTED missingSummary=REJECTED badAnalyticLayout=REJECTED\n");
}

// ============================================================================
// Case 5 [Recovery]: D3D12 Device Loss / Rebind with 0 Leaks & 0 Duplicate Bursts
// ============================================================================
void RunCase5_RecoveryDeviceRebind(TestContext& ctx, AllocatorContext alloc, HWND hwnd, bool validation,
                                   const LoadedDxilSet& dxil, u64 preLossIndirectHash,
                                   const char* captureDir) noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);
    ComputeEffectRuntimeDesc effDesc{};
    effDesc.assetGuid = UINT64_C(0xab00000000000001);
    effDesc.worldKey = 300u;
    effDesc.instanceId = 3u;
    effDesc.playGeneration = 1u;
    effDesc.seed = 424242u;
    effDesc.stepHz = 120u;
    effDesc.requestedMode = SimMode::ForceGpu;
    effDesc.recoveryPolicy = ComputeRecoveryPolicy::Continuous;
    effDesc.emitters = Span<const ComputeEmitterRuntimeDesc>(descs.Data(), 4u);

    const ComputeDeviceCapabilities capsGen1 = MakeCapableD3D12Caps(1u);
    const ComputeDeviceCapabilities capsGen2 = MakeCapableD3D12Caps(2u);

    // Fault-free reference to step 33
    ComputeParticleRuntime rtRef;
    NOVA_CHECK(ctx, rtRef.Initialize(alloc, effDesc, capsGen1).IsOk() && rtRef.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());
    for (u64 s = 1u; s <= 33u; ++s) {
        const ComputeAnchorSample anc{s, Vec2(static_cast<float>(s), 0.0f)};
        NOVA_CHECK(ctx, rtRef.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());
    }
    const u64 refDigest33 = rtRef.ComputeCommittedStateDigest();

    // Fault-injected runtime: step 31 -> pre-submit fail -> retry step 32 with present fail -> PresentPending ->
    // RetryPresentationOnly -> MarkDeviceLost -> failed rebuild -> gen-2 D3D12Device open + RebuildAndRecover -> step 33!
    ComputeParticleRuntime rtFault;
    NOVA_CHECK(ctx, rtFault.Initialize(alloc, effDesc, capsGen1).IsOk() && rtFault.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());
    for (u64 s = 1u; s <= 31u; ++s) {
        const ComputeAnchorSample anc{s, Vec2(static_cast<float>(s), 0.0f)};
        NOVA_CHECK(ctx, rtFault.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());
    }
    const ComputeAnchorSample anc32{32u, Vec2(32.0f, 0.0f)};
    const ComputeAnchorSample anc33{33u, Vec2(33.0f, 0.0f)};
    ComputeRoundFaultInjection fPre{};
    fPre.failBeforeSubmit = true;
    NOVA_CHECK(ctx, rtFault.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc32, 1u), fPre).IsErr());
    NOVA_CHECK(ctx, rtFault.CommittedStep() == 31u);

    ComputeRoundFaultInjection fPres{};
    fPres.failPresentAfterSubmit = true;
    const auto r32 = rtFault.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc32, 1u), fPres);
    NOVA_CHECK(ctx, r32.IsOk() && r32.Value().simulationCommitted && !r32.Value().presentationSucceeded);
    NOVA_CHECK(ctx, rtFault.DeviceState() == ComputeRuntimeDeviceState::PresentPending);
    NOVA_CHECK(ctx, rtFault.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc33, 1u)).IsErr()); // no double-sim!
    NOVA_CHECK(ctx, rtFault.RetryPresentationOnly().IsOk());

    rtFault.MarkDeviceLost();
    NOVA_CHECK(ctx, rtFault.DeviceState() == ComputeRuntimeDeviceState::DeviceLost);
    NOVA_CHECK(ctx, rtFault.RebuildAndRecover(capsGen2, true).Code() == ErrorCode::CompileFailed);
    NOVA_CHECK(ctx, rtFault.DeviceState() == ComputeRuntimeDeviceState::DeviceLost);

    // Open a brand-new Gen-2 physical D3D12Device with full Debug Layer + GBV + DRED!
    // Keep diag2 outside the D3D12Device scope so ~D3D12Device() populates liveLeaks & liveAuditComplete before we assert!
    D3D12Diagnostics diag2{};
    {
        D3D12Surface surface2(hwnd);
        D3D12Device device2(alloc);
        const bool open2Ok = device2.Open(surface2, diag2, validation).IsOk();
        NOVA_CHECK(ctx, open2Ok);
        NOVA_CHECK(ctx, rtFault.RebuildAndRecover(capsGen2, false).IsOk());
        NOVA_CHECK(ctx, rtFault.ActiveDeviceGeneration() == 2u);
        NOVA_CHECK(ctx, rtFault.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc33, 1u)).IsOk());
        NOVA_CHECK(ctx, rtFault.ComputeCommittedStateDigest() == refDigest33);
        // Zero duplicate bursts!
        NOVA_CHECK(ctx, rtFault.TotalAcceptedForEmitter(10u) == 1u && rtFault.TotalAcceptedForEmitter(20u) == 2u &&
                            rtFault.TotalAcceptedForEmitter(30u) == 2u && rtFault.TotalDroppedForEmitter(20u) == 1u);

        if (open2Ok) {
            // Re-run real GPU compute compaction + ExecuteIndirect draw on Gen-2 D3D12Device -> MUST match Gen-1 pixel hash!
            const GpuV01DrawHashes postHashes =
                RunGpuCompactionAndDrawPipeline(ctx, device2, alloc, dxil, captureDir, false);
            NOVA_CHECK(ctx, postHashes.indirectHash == preLossIndirectHash && postHashes.directHash == preLossIndirectHash);
            NOVA_CHECK(ctx, device2.WaitIdle().IsOk());
            CheckDeviceZeroLiveResources(ctx, device2);
        }
    }
    CheckD3D12DiagnosticsClean(ctx, diag2, validation);

    printf("RECOVERY_D3D12_REBIND gen2=PASS digestMatch=1 pixelHashMatch=1 errors=%u warnings=%u liveLeaks=%u liveAudit=%d dupBursts=0\n",
           diag2.errors, diag2.warnings, diag2.liveLeaks, diag2.liveAuditComplete ? 1 : 0);
}

// ============================================================================
// Case 6 [Real Perf]: Timed Particle Emit / Sim / Upload / GPU Compute / Trail Draw
// ============================================================================
void RunCase6_RealPerf(TestContext& ctx, D3D12Device& device, AllocatorContext alloc,
                       const LoadedDxilSet& dxil, const char* adapterName) noexcept {
    static constexpr u32 kWarmup = 2u;
    static constexpr u32 kIters = 10u;
    double cpuSimSamples[kIters]{};
    double gpuCompSamples[kIters]{};
    double gpuDrawSamples[kIters]{};
    double trailSplitSamples[kIters]{};

    // 6A: CPU 4-node 92-step simulation timing
    Nef1CompileRequest req{};
    req.expectedGuid = UINT64_C(0xab00000000000001);
    req.useDefaultTestReflection = true;
    auto compRes = CompileEffectSourceToNef1(StringView(kFourNodeEffectJson, strlen(kFourNodeEffectJson)), req, alloc);
    NOVA_CHECK(ctx, compRes.IsOk());
    if (compRes.IsErr()) {
        return;
    }
    const Nef1Plan& plan = compRes.Value().VerifiedPlan();
    VfxInjectedCapabilities cpuCaps{};
    for (u32 it = 0u; it < kWarmup + kIters; ++it) {
        const double t0 = NowUs();
        VfxCpuEffectInstance sim;
        NOVA_CHECK(ctx, sim.Initialize(alloc, plan, 1u, 1001u, 1u, Nef1SimMode::Auto, cpuCaps, Vec2(0.0f, 0.0f)).IsOk());
        for (u64 s = 1u; s <= 92u; ++s) {
            const Vec2 a(static_cast<float>(s), 0.0f);
            NOVA_CHECK(ctx, sim.AdvanceSteps(1u, Span<const Vec2>(&a, 1u), 1u).IsOk());
        }
        const double dt = NowUs() - t0;
        if (it >= kWarmup) {
            cpuSimSamples[it - kWarmup] = dt;
        }
    }

    // 6B: Live D3D12 GPU compute (128 particles, 2 workgroups) + ExecuteIndirect draw timing
    static constexpr u32 kCap = 128u;
    static constexpr u32 kPageBytes = 64u + 60u * kCap; // 7,744 B
    Array<u8> pageInit(alloc);
    bool initDataOk = pageInit.Reserve(kPageBytes);
    for (u32 i = 0u; initDataOk && i < kPageBytes; ++i) {
        initDataOk = pageInit.TryPushBack(0u);
    }
    Array<u8> spawnsInit(alloc);
    initDataOk = initDataOk && spawnsInit.Reserve(64u * 64u);
    for (u32 i = 0u; initDataOk && i < 64u * 64u; ++i) {
        initDataOk = spawnsInit.TryPushBack(0u);
    }
    NOVA_CHECK(ctx, initDataOk && pageInit.Size() == kPageBytes && spawnsInit.Size() == 64u * 64u);
    if (!initDataOk) {
        return;
    }
    WriteU32(pageInit.Data(), 0u, kCap);
    WriteU32(pageInit.Data(), 4u, kCap);
    WriteU32(pageInit.Data(), 8u, kCap);
    WriteU32(pageInit.Data(), 32u, 1u);
    for (u32 i = 0u; i < kCap; ++i) {
        const u32 expD = (i & 1u) ? 11u : 20u;
        WriteSoaParticle(pageInit.Data(), kCap, i, static_cast<float>((i % 16u) * 16u + 8u),
                         static_cast<float>((i / 16u) * 32u + 16u), 10.0f, -5.0f, 1.0f, expD, i, 0.0f, 0.5f, 8.0f,
                         8.0f, 0xFF40C0FFu, 0u);
    }
    for (u32 i = 0u; i < 64u; ++i) {
        WriteSpawnReq64(spawnsInit.Data(), i, 128.0f, 128.0f, 5.0f, 5.0f, 1.0f, 20u, 0.0f, 0.0f, 8.0f, 8.0f,
                        0xFFFF8040u);
    }

    SimUniformsGpu uSim{};
    uSim.capacity = kCap;
    uSim.substepLow = 11u;
    uSim.workgroupSize = 64u;
    uSim.stepDt = 1.0f / 120.0f;
    uSim.spawnRequestCount = 64u;

    auto mk = [&](const char* name, BufferUsage u, u64 sz) {
        auto r = device.CreateBuffer({name, u | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly, sz});
        NOVA_CHECK(ctx, r.IsOk());
        return r.IsOk() ? r.Value() : BufferHandle{};
    };
    const BufferHandle simBuf = mk("pf_u", BufferUsage::Uniform, 256u);
    const BufferHandle rBuf = mk("pf_r", BufferUsage::Storage, kPageBytes);
    const BufferHandle sBuf = mk("pf_s", BufferUsage::Storage, kPageBytes);
    const BufferHandle wBuf = mk("pf_w", BufferUsage::Storage, kPageBytes);
    const BufferHandle aBuf = mk("pf_a", BufferUsage::Storage, 512u);
    const BufferHandle pBuf = mk("pf_p", BufferUsage::Storage, 512u);
    const BufferHandle blkBuf = mk("pf_blk", BufferUsage::Storage, 256u);
    const BufferHandle indBuf = mk("pf_ind", BufferUsage::Storage | BufferUsage::Indirect, 256u);
    const BufferHandle spBuf = mk("pf_sp", BufferUsage::Storage, 4096u);

    ShaderModuleHandle vsM{};
    ShaderModuleHandle psM{};
    BindGroupLayoutHandle bgl{};
    PipelineLayoutHandle pl{};
    BufferHandle vb{};
    BufferHandle ib{};
    BufferHandle du{};
    RenderPipelineHandle pso{};
    TextureHandle rt{};
    TextureViewHandle rtv{};

    bool gpuOk = simBuf.IsValid() && rBuf.IsValid() && sBuf.IsValid() && wBuf.IsValid() && aBuf.IsValid() &&
                 pBuf.IsValid() && blkBuf.IsValid() && indBuf.IsValid() && spBuf.IsValid();
    NOVA_CHECK(ctx, gpuOk);
    if (gpuOk) {
        gpuOk =
            device.WriteBuffer(simBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&uSim), sizeof(uSim))).IsOk() &&
            device.WriteBuffer(spBuf, 0u, spawnsInit.AsSpan()).IsOk();
        NOVA_CHECK(ctx, gpuOk);
    }

    struct QV { float x; float y; };
    const QV qv[4] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {-0.5f, 0.5f}, {0.5f, 0.5f}};
    const u16 qi[6] = {0u, 1u, 2u, 2u, 1u, 3u};

    if (gpuOk) {
        const ShaderModuleDesc vsD{StringView("vfxParticleVs"), ShaderStage::Vertex, StringView("vfxParticleVs"), dxil.vsParticle.AsView()};
        const ShaderModuleDesc psD{StringView("vfxParticlePs"), ShaderStage::Fragment, StringView("vfxParticlePs"), dxil.psParticle.AsView()};
        auto vsRes = device.CreateShaderModule(vsD);
        auto psRes = device.CreateShaderModule(psD);
        if (vsRes.IsOk()) vsM = vsRes.Value();
        if (psRes.IsOk()) psM = psRes.Value();
        gpuOk = vsM.IsValid() && psM.IsValid();
        NOVA_CHECK(ctx, gpuOk);
    }
    if (gpuOk) {
        const BindingLayoutEntry ge[2] = {
            {0u, BindingType::UniformBuffer, ShaderStage::Vertex, 1u},
            {1u, BindingType::ReadOnlyStorageBuffer, ShaderStage::Vertex, 1u},
        };
        auto bglRes = device.CreateBindGroupLayout({"pf_bgl", 0u, Span<const BindingLayoutEntry>(ge, 2u)});
        if (bglRes.IsOk()) bgl = bglRes.Value();
        gpuOk = bgl.IsValid();
        NOVA_CHECK(ctx, gpuOk);
    }
    if (gpuOk) {
        const BindGroupLayoutHandle bglA[1] = {bgl};
        auto plRes = device.CreatePipelineLayout({"pf_pl", Span<const BindGroupLayoutHandle>(bglA, 1u)});
        if (plRes.IsOk()) pl = plRes.Value();
        gpuOk = pl.IsValid();
        NOVA_CHECK(ctx, gpuOk);
    }
    if (gpuOk) {
        auto vbRes = device.CreateBuffer({"pf_vb", BufferUsage::Vertex | BufferUsage::CopyDst, MemoryType::CPUToGPU, sizeof(qv)});
        auto ibRes = device.CreateBuffer({"pf_ib", BufferUsage::Index | BufferUsage::CopyDst, MemoryType::CPUToGPU, sizeof(qi)});
        auto duRes = device.CreateBuffer({"pf_du", BufferUsage::Uniform | BufferUsage::CopyDst, MemoryType::CPUToGPU, 256u});
        if (vbRes.IsOk()) vb = vbRes.Value();
        if (ibRes.IsOk()) ib = ibRes.Value();
        if (duRes.IsOk()) du = duRes.Value();
        gpuOk = vb.IsValid() && ib.IsValid() && du.IsValid();
        NOVA_CHECK(ctx, gpuOk);
    }
    if (gpuOk) {
        const VfxDrawParamsGpu dp{0.0f, 0.0f, 256.0f, 256.0f, kCap, 0u, 0u, 0u};
        gpuOk =
            device.WriteBuffer(vb, 0u, Span<const u8>(reinterpret_cast<const u8*>(qv), sizeof(qv))).IsOk() &&
            device.WriteBuffer(ib, 0u, Span<const u8>(reinterpret_cast<const u8*>(qi), sizeof(qi))).IsOk() &&
            device.WriteBuffer(du, 0u, Span<const u8>(reinterpret_cast<const u8*>(&dp), sizeof(dp))).IsOk();
        NOVA_CHECK(ctx, gpuOk);
    }
    if (gpuOk) {
        const VertexBufferLayout vbl{0u, sizeof(QV), false};
        const VertexAttribute va{0u, 0u, VertexFormat::Float32x2, 0u};
        const ColorTargetState ct{Format::RGBA8Unorm};
        RenderPipelineDesc rpd{};
        rpd.label = StringView("pf_pso");
        rpd.layout = pl;
        rpd.vertexShader = vsM;
        rpd.fragmentShader = psM;
        rpd.vertexLayout = {Span<const VertexBufferLayout>(&vbl, 1u), Span<const VertexAttribute>(&va, 1u)};
        rpd.primitive.cullMode = CullMode::None;
        rpd.colorTargets = Span<const ColorTargetState>(&ct, 1u);
        auto psoRes = device.CreateRenderPipeline(rpd);
        if (psoRes.IsOk()) pso = psoRes.Value();
        gpuOk = pso.IsValid();
        NOVA_CHECK(ctx, gpuOk);
    }
    if (gpuOk) {
        TextureDesc rtd{};
        rtd.format = Format::RGBA8Unorm;
        rtd.extent = {256u, 256u, 1u};
        rtd.mipLevels = 1u;
        rtd.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
        auto rtRes = device.CreateTexture(rtd);
        if (rtRes.IsOk()) rt = rtRes.Value();
        gpuOk = rt.IsValid();
        NOVA_CHECK(ctx, gpuOk);
    }
    if (gpuOk) {
        auto rtvRes = device.CreateTextureView(rt, {});
        if (rtvRes.IsOk()) rtv = rtvRes.Value();
        gpuOk = rtv.IsValid();
        NOVA_CHECK(ctx, gpuOk);
    }

    if (gpuOk) {
        D3D12ComputeBinding bAge[4] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, rBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, sBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aBuf, 0u, kCap * 4u, 4u},
        };
        D3D12ComputeBinding bScan[5] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, sBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aBuf, 0u, kCap * 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, pBuf, 0u, kCap * 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blkBuf, 0u, 8u, 4u},
        };
        D3D12ComputeBinding bComp[6] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, sBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, wBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aBuf, 0u, kCap * 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, pBuf, 0u, kCap * 4u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blkBuf, 0u, 8u, 4u},
        };
        D3D12ComputeBinding bEmit[5] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, sBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 1u, 0u, spBuf, 0u, 4096u, 0u},
            {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, wBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blkBuf, 0u, 8u, 4u},
        };
        D3D12ComputeBinding bInd[4] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, wBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blkBuf, 0u, 8u, 4u},
            {D3D12ComputeBinding::Kind::StructuredUav, 5u, 0u, indBuf, 0u, 20u, 20u},
        };
        D3D12ComputePassDesc compPasses[5] = {
            {dxil.csAgeMark.AsSpan(), Span<const D3D12ComputeBinding>(bAge, 4u), 2u, 1u, 1u, true},
            {dxil.csPrefixScan.AsSpan(), Span<const D3D12ComputeBinding>(bScan, 5u), 2u, 1u, 1u, true},
            {dxil.csStableCompact.AsSpan(), Span<const D3D12ComputeBinding>(bComp, 6u), 2u, 1u, 1u, true},
            {dxil.csNormalEmit.AsSpan(), Span<const D3D12ComputeBinding>(bEmit, 5u), 1u, 1u, 1u, true},
            {dxil.csWriteIndirect.AsSpan(), Span<const D3D12ComputeBinding>(bInd, 4u), 1u, 1u, 1u, true},
        };
        D3D12ComputeBinding gb[2] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, du, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 1u, 0u, wBuf, 0u, kPageBytes, 0u},
        };
        D3D12IndirectDrawDesc idd{};
        idd.pipeline = pso;
        idd.colorTarget = rtv;
        idd.targetWidth = 256u;
        idd.targetHeight = 256u;
        idd.vertexBuffer = vb;
        idd.vertexStride = sizeof(QV);
        idd.indexBuffer = ib;
        idd.indexFormat = IndexFormat::Uint16;
        idd.indirectBuffer = indBuf;
        idd.graphicsBindings = Span<const D3D12ComputeBinding>(gb, 2u);

        for (u32 it = 0u; it < kWarmup + kIters; ++it) {
            NOVA_CHECK(ctx, device.WriteBuffer(rBuf, 0u, pageInit.AsSpan()).IsOk());
            NOVA_CHECK(ctx, device.WriteBuffer(sBuf, 0u, pageInit.AsSpan()).IsOk());
            const double tc0 = NowUs();
            NOVA_CHECK(ctx, device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(compPasses, 5u)).IsOk());
            const double tc1 = NowUs();
            const double td0 = NowUs();
            NOVA_CHECK(ctx, device.ExecuteSingleIndirectOrDirectDraw(idd).IsOk());
            const double td1 = NowUs();
            if (it >= kWarmup) {
                gpuCompSamples[it - kWarmup] = tc1 - tc0;
                gpuDrawSamples[it - kWarmup] = td1 - td0;
            }
        }
    }

    // 6C: V07 65,538-vertex dual-batch trail extraction timing
    static constexpr u32 kTrailIters = 10u;
    Array<PolylinePoint> pts(alloc);
    bool ptsOk = pts.Reserve(32768u);
    for (u32 i = 0u; ptsOk && i < 32768u; ++i) {
        PolylinePoint pp{};
        pp.position = Vec2(static_cast<float>(i), 0.0f);
        pp.colorRGBA = 0xFF00FF00u;
        pp.hasExplicitColor = true;
        ptsOk = pts.TryPushBack(pp);
    }
    NOVA_CHECK(ctx, ptsOk && pts.Size() == 32768u);
    if (ptsOk) {
        StripStyle st{};
        st.widthStart = 2.0f;
        st.widthEnd = 2.0f;
        st.uvMode = StripUvMode::Tile;
        st.tilePeriod = 4.0f;
        GeometrySubmitMeta meta{};
        MemoryGeometrySink sink;
        MemoryGeometrySink::Budget bg{};
        bg.maxVertices = 65538u;
        bg.maxIndices16 = 200000u;
        bg.maxPayloadBytes = 2000000u;
        NOVA_CHECK(ctx, sink.Initialize(alloc, bg).IsOk());
        for (u32 it = 0u; it < 2u + kTrailIters; ++it) {
            sink.ResetFrame();
            const double t0 = NowUs();
            NOVA_CHECK(ctx, StripMeshGenerator2D::ExtractPolyline(alloc, sink, pts.AsSpan(), st, Transform2D::Identity(),
                                                                  Transform2D::Identity(), 1.0f, meta)
                                .IsOk());
            const double dt = NowUs() - t0;
            if (it >= 2u) {
                trailSplitSamples[it - 2u] = dt;
            }
        }
    }

    const PerfStats cpuPs = ComputePerfStats(cpuSimSamples, kIters);
    const PerfStats compPs = ComputePerfStats(gpuCompSamples, kIters);
    const PerfStats drawPs = ComputePerfStats(gpuDrawSamples, kIters);
    const PerfStats trailPs = ComputePerfStats(trailSplitSamples, kTrailIters);
    const bool allFinite = IsFiniteDouble(cpuPs.p50Us) && IsFiniteDouble(cpuPs.p95Us) && IsFiniteDouble(cpuPs.maxUs) &&
                           IsFiniteDouble(compPs.p50Us) && IsFiniteDouble(compPs.p95Us) && IsFiniteDouble(compPs.maxUs) &&
                           IsFiniteDouble(drawPs.p50Us) && IsFiniteDouble(drawPs.p95Us) && IsFiniteDouble(drawPs.maxUs) &&
                           IsFiniteDouble(trailPs.p50Us) && IsFiniteDouble(trailPs.p95Us) && IsFiniteDouble(trailPs.maxUs);
    NOVA_CHECK(ctx, allFinite);
    char escAdapter[512]{};
    EscapeJsonString(adapterName, adapterName ? strlen(adapterName) : 0u, escAdapter, sizeof(escAdapter));
    printf("PERF_D3D12_JSON={\"adapter\":\"%s\","
           "\"cpu4Node92StepUs\":{\"p50\":%.2f,\"p95\":%.2f,\"max\":%.2f,\"samples\":%u},"
           "\"d3d12Compute128Pass5Us\":{\"p50\":%.2f,\"p95\":%.2f,\"max\":%.2f,\"samples\":%u},"
           "\"d3d12IndirectDrawUs\":{\"p50\":%.2f,\"p95\":%.2f,\"max\":%.2f,\"samples\":%u},"
           "\"v07Split65538ExtractUs\":{\"p50\":%.2f,\"p95\":%.2f,\"max\":%.2f,\"samples\":%u}}\n",
           escAdapter,
           allFinite ? cpuPs.p50Us : 0.0, allFinite ? cpuPs.p95Us : 0.0, allFinite ? cpuPs.maxUs : 0.0, cpuPs.samples,
           allFinite ? compPs.p50Us : 0.0, allFinite ? compPs.p95Us : 0.0, allFinite ? compPs.maxUs : 0.0, compPs.samples,
           allFinite ? drawPs.p50Us : 0.0, allFinite ? drawPs.p95Us : 0.0, allFinite ? drawPs.maxUs : 0.0, drawPs.samples,
           allFinite ? trailPs.p50Us : 0.0, allFinite ? trailPs.p95Us : 0.0, allFinite ? trailPs.maxUs : 0.0, trailPs.samples);

    (void)device.WaitIdle();
    if (rtv.IsValid()) (void)device.DestroyTextureView(rtv);
    if (rt.IsValid()) (void)device.DestroyTexture(rt);
    if (pso.IsValid()) (void)device.DestroyRenderPipeline(pso);
    if (pl.IsValid()) (void)device.DestroyPipelineLayout(pl);
    if (bgl.IsValid()) (void)device.DestroyBindGroupLayout(bgl);
    if (vsM.IsValid()) (void)device.DestroyShaderModule(vsM);
    if (psM.IsValid()) (void)device.DestroyShaderModule(psM);
    if (vb.IsValid()) (void)device.DestroyBuffer(vb);
    if (ib.IsValid()) (void)device.DestroyBuffer(ib);
    if (du.IsValid()) (void)device.DestroyBuffer(du);
    if (simBuf.IsValid()) (void)device.DestroyBuffer(simBuf);
    if (rBuf.IsValid()) (void)device.DestroyBuffer(rBuf);
    if (sBuf.IsValid()) (void)device.DestroyBuffer(sBuf);
    if (wBuf.IsValid()) (void)device.DestroyBuffer(wBuf);
    if (aBuf.IsValid()) (void)device.DestroyBuffer(aBuf);
    if (pBuf.IsValid()) (void)device.DestroyBuffer(pBuf);
    if (blkBuf.IsValid()) (void)device.DestroyBuffer(blkBuf);
    if (indBuf.IsValid()) (void)device.DestroyBuffer(indBuf);
    if (spBuf.IsValid()) (void)device.DestroyBuffer(spBuf);
}

} // namespace

int main(int argc, char** argv) {
    const char* dxilDir = nullptr;
    const char* captureDir = nullptr;
    bool requireValidation = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--dxil-dir") == 0 && i + 1 < argc) {
            dxilDir = argv[++i];
        } else if (strcmp(argv[i], "--capture-dir") == 0 && i + 1 < argc) {
            captureDir = argv[++i];
        } else if (strcmp(argv[i], "--validation") == 0) {
            requireValidation = true;
        }
    }
    if (!dxilDir) {
        fprintf(stderr, "Usage: nova_vfx_d3d12_e2e --dxil-dir <dir> [--capture-dir <dir>] [--validation]\n");
        return 2;
    }

    TestContext ctx{};
    HeapAllocator alloc;

    LoadedDxilSet dxil{};
    if (!dxil.LoadAll(dxilDir)) {
        fprintf(stderr, "FAIL loading DXIL shaders from %s\n", dxilDir);
        return 1;
    }

    static constexpr wchar_t kWindowClassName[] = L"NovaVfxD3D12E2EWin";
    HWND hwnd = CreateHiddenTestWindow(kWindowClassName, 256, 256);
    if (!hwnd) {
        fprintf(stderr, "FAIL CreateHiddenTestWindow\n");
        return 1;
    }

    u64 preLossIndirectHash = 0u;
    D3D12Diagnostics diag{};
    {
        D3D12Surface surface(hwnd);
        D3D12Device device(alloc.Context());
        const Result<void> openRes = device.Open(surface, diag, requireValidation);
        if (openRes.IsErr()) {
            fprintf(stderr, "FAIL D3D12Device::Open(validation=%d) err=%s code=%u hr=0x%08x\n",
                    requireValidation ? 1 : 0, openRes.GetError().message.Data(), static_cast<u32>(openRes.Code()),
                    openRes.GetError().position);
            DestroyWindow(hwnd);
            UnregisterClassW(kWindowClassName, GetModuleHandleW(nullptr));
            return 1;
        }
        printf("GPU_D3D12_ADAPTER name=\"%s\" vendor=0x%04x device=0x%04x vramMB=%llu tier=%u validation=%d compute=%d indirect=%d\n",
               diag.adapter, diag.vendorId, diag.deviceId,
               static_cast<unsigned long long>(diag.dedicatedVideoMemory / (1024ull * 1024ull)), diag.bindingTier,
               diag.validation ? 1 : 0, diag.computeReady ? 1 : 0, diag.indirectReady ? 1 : 0);

        ctx.BeginCase("V01.FourNodeTrajectory0To92AndSubsteps");
        RunCase1_V01FourNodeTrajectory(ctx, alloc.Context());
        ctx.EndCase();

        ctx.BeginCase("V01.RealD3D12GpuComputeCompactionAndIndirectDraw");
        NOVA_CHECK(ctx, HasFeature(device.GetFeatures(), Feature::Compute));
        NOVA_CHECK(ctx, device.GetLimits().supportsDrawIndexedIndirect && device.GetLimits().isLiveHardwareReport);
        const GpuV01DrawHashes h = RunGpuCompactionAndDrawPipeline(ctx, device, alloc.Context(), dxil, captureDir, true);
        preLossIndirectHash = h.indirectHash;
        printf("V01_D3D12_GPU_DRAW indirectHash=0x%016llx directHash=0x%016llx litPixels=%u realGpuEval=1\n",
               static_cast<unsigned long long>(h.indirectHash), static_cast<unsigned long long>(h.directHash),
               h.litPixels);
        ctx.EndCase();

        ctx.BeginCase("V07.DualTargetTrailRibbonSplit65535AndAtomicReject");
        RunCase3_V07TrailRibbonGpu(ctx, device, alloc.Context(), dxil, captureDir);
        ctx.EndCase();

        ctx.BeginCase("Failure.ForceGpuAndPreflightRejections");
        RunCase4_FailureRejections(ctx);
        ctx.EndCase();

        ctx.BeginCase("Perf.D3D12GpuComputeDrawAndCpuSim");
        RunCase6_RealPerf(ctx, device, alloc.Context(), dxil, diag.adapter);
        ctx.EndCase();

        ctx.BeginCase("D3D12.Gen1LiveResourcesZero");
        NOVA_CHECK(ctx, device.WaitIdle().IsOk());
        CheckDeviceZeroLiveResources(ctx, device);
        ctx.EndCase();
    }

    // Assert D3D12 diagnostics AFTER ~D3D12Device() completes ReportLiveDeviceObjects!
    ctx.BeginCase("D3D12.Gen1ZeroErrorsWarningsLiveLeaks");
    CheckD3D12DiagnosticsClean(ctx, diag, requireValidation);
    printf("GPU_D3D12_GEN1_DIAG errors=%u warnings=%u liveLeaks=%u liveAudit=%d fenceWaits=%llu\n", diag.errors,
           diag.warnings, diag.liveLeaks, diag.liveAuditComplete ? 1 : 0,
           static_cast<unsigned long long>(diag.fenceWaits));
    ctx.EndCase();

    ctx.BeginCase("Recovery.D3D12DeviceLossRebindZeroLeaksNoDupBurst");
    RunCase5_RecoveryDeviceRebind(ctx, alloc.Context(), hwnd, requireValidation, dxil, preLossIndirectHash, captureDir);
    ctx.EndCase();

    DestroyWindow(hwnd);
    UnregisterClassW(kWindowClassName, GetModuleHandleW(nullptr));

    ctx.BeginCase("Memory.ZeroLeaks");
    NOVA_CHECK(ctx, alloc.ActiveCount() == 0u && alloc.ActiveBytes() == 0u &&
                        alloc.InvalidDeallocationCount() == 0u &&
                        alloc.CrossContextDeallocationCount() == 0u);
    ctx.EndCase();

    const bool passed = ctx.Finalize();
    printf("VFX_D3D12_E2E_SUMMARY cases=%llu checks=%llu failures=%llu failed_cases=%llu activeCount=%llu activeBytes=%llu invalidDeallocs=%llu crossCtxDeallocs=%llu\n",
           static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures), static_cast<unsigned long long>(ctx.failedCases),
           static_cast<unsigned long long>(alloc.ActiveCount()),
           static_cast<unsigned long long>(alloc.ActiveBytes()),
           static_cast<unsigned long long>(alloc.InvalidDeallocationCount()),
           static_cast<unsigned long long>(alloc.CrossContextDeallocationCount()));
    return passed ? 0 : 1;
}

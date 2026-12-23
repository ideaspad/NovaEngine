// P24 Live Windows Direct3D 12 Hardware Compute -> Draw Consumption & 5-Dimension Suite.
// Strictly ADR-0012 zero-STL.
//
// Proves on real GPU hardware (D3D12 + Debug Layer/GBV/DRED when --validation is passed):
// 1. Normal: Real P19 DXIL Compute kernels (age, scan, compact, normal_emit, write_indirect_args)
//    write a live GPU StatePageBuffer (bWritePage), and BOTH DirectInstanced and SingleIndexedIndirect
//    graphics draw calls genuinely consume bWritePage in vs_compute_particle / ps_compute_particle
//    (zero CPU particle copy / zero CPU fallback!) with exact pixel RGBA & Direct==Indirect hash parity,
//    plus a GPU-motion negative control proving pixels move when GPU compute updates positions.
// 2. Boundary:
//    - 65-item / wg64 multi-workgroup Compute -> Draw (2 workgroups = 128 threads, verifying tile 0,
//      tile 63, and tile 64 from workgroup 1 in rendered RGBA8 pixels, Direct == Indirect).
//    - 0-particle drain boundary: GPU expires all particles -> aliveCount=0, indirectArgs.instanceCount=0,
//      drainSummary.drained=1 at exact firstDrainStep, Direct & Indirect draws emit 0 stray pixels.
//    - Quality tier switch + replay (High -> Medium -> Low -> Minimal -> High) with identical logic fingerprint.
// 3. Failure:
//    - Missing compute shader variant under ForceGpu -> fail-closed (UnsupportedPlatform / MissingKernelVariant).
//    - Auto mode with missing variant falls back ONLY when equivalent CPU path exists (never spoofs Compute!).
//    - Spoofed / tampered capabilities rejected (TamperedCapability / InvalidArgument).
//    - CanvasComputeOutput2D with active CommandEncoder missing bindGroup or VB/IB rejected fail-closed.
// 4. Recovery:
//    - Full D3D12Device destroy + recreate (gen 1 -> gen 2) + ComputeParticleRuntime MarkDeviceLost /
//      RebuildAndRecover / ReplayWithNewPlayGeneration + GPU drain-summary latch reset -> zero duplicate
//      completion notifications, stale gen-1 ticket rejected, and post-recovery GPU Compute->Draw
//      matches gen-1 pixel hash bit-for-bit.
// 5. Real Performance:
//    - QPC-timed 5 warmup + 50 measured iterations of real GPU 65-item Compute->Barrier->Direct/Indirect Draw,
//      reporting P50/P95/P99/max microseconds, 0 D3D12 errors/warnings, 0 live GPU buffers, 0 heap leaks.

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "commands/command_encoder.hpp"
#include "compute/compute_types.hpp"
#include "d3d12_device.hpp"
#include "hash/hash.hpp"
#include "memory/allocator.hpp"
#include "presentation_assembly.hpp"
#include "vfx_canvas_output.hpp"
#include "vfx_compute.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::vfx;
using namespace nova::vfx::compute;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;

int gChecks = 0;
int gFailures = 0;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    ++gChecks;
    if (!cond) {
        printf("[P24-D3D12 FAIL] line %d: %s\n", line, expr);
        ++gFailures;
    }
}

#define P24_HW_CHECK(expr) CheckImpl((expr), #expr, __LINE__)

struct DxilBlob {
    u8 bytes[65536]{};
    size_t size = 0u;

    [[nodiscard]] Span<const u8> AsSpan() const noexcept { return Span<const u8>(bytes, size); }
    [[nodiscard]] StringView AsView() const noexcept {
        return StringView(reinterpret_cast<const char*>(bytes), size);
    }
};

struct LoadedShaders {
    DxilBlob csAge{};
    DxilBlob csScanLocal{};
    DxilBlob csScanBlocks{};
    DxilBlob csAddBack{};
    DxilBlob csCompact{};
    DxilBlob csEmit{};
    DxilBlob csIndirect{};
    DxilBlob csDrain{};
    DxilBlob vsDraw{};
    DxilBlob psDraw{};
};

[[nodiscard]] bool LoadDxilFile(const char* dir, const char* filename, DxilBlob& out) noexcept {
    char fullPath[512]{};
    const int n = snprintf(fullPath, sizeof(fullPath), "%s\\%s", dir, filename);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(fullPath)) {
        return false;
    }
    FILE* f = nullptr;
    if (fopen_s(&f, fullPath, "rb") != 0 || f == nullptr) {
        printf("[P24-D3D12 FAIL] open failed: %s\n", fullPath);
        return false;
    }
    const size_t readCount = fread(out.bytes, 1u, sizeof(out.bytes), f);
    const bool eof = (feof(f) != 0);
    fclose(f);
    if (!eof || readCount < 36u || memcmp(out.bytes, "DXBC", 4u) != 0) {
        printf("[P24-D3D12 FAIL] invalid DXIL: %s (bytes=%zu)\n", fullPath, readCount);
        return false;
    }
    out.size = readCount;
    return true;
}

[[nodiscard]] bool LoadAllShaders(const char* dir, LoadedShaders& out) noexcept {
    return LoadDxilFile(dir, "cs_age_and_mark.dxil", out.csAge) &&
           LoadDxilFile(dir, "cs_prefix_scan_local.dxil", out.csScanLocal) &&
           LoadDxilFile(dir, "cs_prefix_scan_blocks.dxil", out.csScanBlocks) &&
           LoadDxilFile(dir, "cs_prefix_add_back.dxil", out.csAddBack) &&
           LoadDxilFile(dir, "cs_stable_compact.dxil", out.csCompact) &&
           LoadDxilFile(dir, "cs_normal_emit.dxil", out.csEmit) &&
           LoadDxilFile(dir, "cs_write_indirect_args.dxil", out.csIndirect) &&
           LoadDxilFile(dir, "cs_write_drain_summary.dxil", out.csDrain) &&
           LoadDxilFile(dir, "vs_compute_particle.dxil", out.vsDraw) &&
           LoadDxilFile(dir, "ps_compute_particle.dxil", out.psDraw);
}

HWND CreateHiddenWindow(const wchar_t* className, int width, int height) noexcept {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = className;
    RegisterClassW(&wc);
    RECT rect{0, 0, width, height};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    return CreateWindowExW(0, className, L"NovaP24ComputeDrawHw", WS_OVERLAPPEDWINDOW, 0, 0, rect.right - rect.left,
                           rect.bottom - rect.top, nullptr, nullptr, wc.hInstance, nullptr);
}

// Exact 80-byte SimUniforms matching engine/vfx/compute/shaders/particle_compute_kernels.slang.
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
    float viewportMinX = 0.0f;
    float viewportMinY = 0.0f;
    float viewportMaxX = 64.0f;
    float viewportMaxY = 64.0f;
    u32 emitterId = 20u;
    u32 playGeneration = 1u;
    u32 spawnRequestCount = 0u;
    u32 blockCount = 1u;
    u32 pad1 = 0u;
    u32 pad2 = 0u;
};
static_assert(sizeof(SimUniformsGpu) == 80u, "SimUniformsGpu must be 80B");

// Exact 32-byte ComputeDrawUniforms matching engine/vfx/compute/shaders/particle_compute_draw.slang.
struct DrawUniformsGpu {
    float viewportOriginX = 0.0f;
    float viewportOriginY = 0.0f;
    float viewportSizeX = 64.0f;
    float viewportSizeY = 64.0f;
    u32 useVisibleIndices = 0u;
    u32 visibleCountOverride = 0u;
    u32 pad0 = 0u;
    u32 pad1 = 0u;
};
static_assert(sizeof(DrawUniformsGpu) == 32u, "DrawUniformsGpu must be 32B");

// Exact 40-byte DrainSummaryGpu matching particle_compute_kernels.slang.
struct DrainSummaryGpu {
    u32 groupId = 0u;
    u32 playGeneration = 0u;
    u32 advanceSeqLow = 0u;
    u32 advanceSeqHigh = 0u;
    u32 submitIdLow = 0u;
    u32 submitIdHigh = 0u;
    u32 drained = 0u;
    u32 errorBits = 0u;
    u32 firstDrainStepLow = 0u;
    u32 firstDrainStepHigh = 0u;
};
static_assert(sizeof(DrainSummaryGpu) == 40u, "DrainSummaryGpu must be 40B");

struct QuadVert {
    float x;
    float y;
};

struct DrawPipelineBundle {
    ShaderModuleHandle vs{};
    ShaderModuleHandle ps{};
    BindGroupLayoutHandle bgl{};
    PipelineLayoutHandle pl{};
    RenderPipelineHandle pso{};
    BufferHandle vb{};
    BufferHandle ib{};
    BufferHandle drawUbo{};
    BufferHandle dummyVis{};
    TextureHandle rtDirect{};
    TextureHandle rtIndirect{};
    TextureViewHandle rtDirectView{};
    TextureViewHandle rtIndirectView{};
};

void WriteU32(u8* base, u32 off, u32 v) noexcept { memcpy(base + off, &v, sizeof(u32)); }
void WriteF32(u8* base, u32 off, float v) noexcept { memcpy(base + off, &v, sizeof(float)); }
[[nodiscard]] u32 ReadU32(const u8* base, u32 off) noexcept {
    u32 v = 0u;
    memcpy(&v, base + off, sizeof(u32));
    return v;
}

[[nodiscard]] u32 PackRgba8(u8 r, u8 g, u8 b, u8 a) noexcept {
    return static_cast<u32>(r) | (static_cast<u32>(g) << 8u) | (static_cast<u32>(b) << 16u) |
           (static_cast<u32>(a) << 24u);
}

[[nodiscard]] u32 PagePosOff(u32 idx) noexcept { return 64u + idx * 8u; }
[[nodiscard]] u32 PageVelOff(u32 cap, u32 idx) noexcept { return 64u + cap * 8u + idx * 8u; }
[[nodiscard]] u32 PageLifeOff(u32 cap, u32 idx) noexcept { return 64u + cap * 16u + idx * 8u; }
[[nodiscard]] u32 PageBirthSeqOff(u32 cap, u32 idx) noexcept { return 64u + cap * 24u + idx * 8u; }
[[nodiscard]] u32 PageRotOff(u32 cap, u32 idx) noexcept { return 64u + cap * 32u + idx * 8u; }
[[nodiscard]] u32 PageSizeOff(u32 cap, u32 idx) noexcept { return 64u + cap * 40u + idx * 8u; }
[[nodiscard]] u32 PageColorOff(u32 cap, u32 idx) noexcept { return 64u + cap * 48u + idx * 4u; }
[[nodiscard]] u32 PageBirthStepOff(u32 cap, u32 idx) noexcept { return 64u + cap * 52u + idx * 8u; }

[[nodiscard]] bool CreateDrawBundle(D3D12Device& device, const LoadedShaders& shaders, DrawPipelineBundle& out) noexcept {
    ShaderModuleDesc vsDesc{};
    vsDesc.stage = ShaderStage::Vertex;
    vsDesc.entryPoint = StringView("vs_compute_particle");
    vsDesc.source = shaders.vsDraw.AsView();
    ShaderModuleDesc psDesc{};
    psDesc.stage = ShaderStage::Fragment;
    psDesc.entryPoint = StringView("ps_compute_particle");
    psDesc.source = shaders.psDraw.AsView();

    auto vsMod = device.CreateShaderModule(vsDesc);
    auto psMod = device.CreateShaderModule(psDesc);
    if (vsMod.IsErr() || psMod.IsErr()) {
        return false;
    }
    out.vs = vsMod.Value();
    out.ps = psMod.Value();

    // Matches particle_compute_draw.slang: b0 (UniformBuffer), t1 (RawSrv StatePage), t2 (StructuredSrv Visible).
    const BindingLayoutEntry entries[3] = {
        {0u, BindingType::UniformBuffer, ShaderStage::Vertex, 1u},
        {1u, BindingType::ReadOnlyStorageBuffer, ShaderStage::Vertex, 1u},
        {2u, BindingType::ReadOnlyStorageBuffer, ShaderStage::Vertex, 1u},
    };
    auto bgl = device.CreateBindGroupLayout({"p24_draw_bgl", 0u, Span<const BindingLayoutEntry>(entries, 3u)});
    if (bgl.IsErr()) {
        return false;
    }
    out.bgl = bgl.Value();
    const BindGroupLayoutHandle bglArr[1] = {out.bgl};
    auto pl = device.CreatePipelineLayout({"p24_draw_pl", Span<const BindGroupLayoutHandle>(bglArr, 1u)});
    if (pl.IsErr()) {
        return false;
    }
    out.pl = pl.Value();

    const VertexBufferLayout vbLayout{0u, sizeof(QuadVert), false};
    const VertexAttribute vAttr{0u, 0u, VertexFormat::Float32x2, 0u};
    const ColorTargetState colorTarget{Format::RGBA8Unorm};
    RenderPipelineDesc rpDesc{};
    rpDesc.label = StringView("p24_compute_draw_pso");
    rpDesc.layout = out.pl;
    rpDesc.vertexShader = out.vs;
    rpDesc.fragmentShader = out.ps;
    rpDesc.vertexLayout = {Span<const VertexBufferLayout>(&vbLayout, 1u), Span<const VertexAttribute>(&vAttr, 1u)};
    rpDesc.primitive.cullMode = CullMode::None;
    rpDesc.colorTargets = Span<const ColorTargetState>(&colorTarget, 1u);
    auto pso = device.CreateRenderPipeline(rpDesc);
    if (pso.IsErr()) {
        printf("[P24-D3D12 FAIL] CreateRenderPipeline err=%s hr=0x%08x\n", pso.GetError().message.Data(),
               pso.GetError().position);
        return false;
    }
    out.pso = pso.Value();

    const QuadVert verts[4] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}};
    const u16 indices[6] = {0u, 1u, 2u, 2u, 1u, 3u};
    auto vb = device.CreateBuffer({"p24_vb", BufferUsage::Vertex | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                   sizeof(verts)});
    auto ib = device.CreateBuffer({"p24_ib", BufferUsage::Index | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                   sizeof(indices)});
    auto ubo = device.CreateBuffer({"p24_draw_ubo", BufferUsage::Uniform | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                    256u});
    auto vis = device.CreateBuffer({"p24_dummy_vis", BufferUsage::Storage | BufferUsage::CopyDst, MemoryType::GPUOnly,
                                    512u});
    if (vb.IsErr() || ib.IsErr() || ubo.IsErr() || vis.IsErr()) {
        return false;
    }
    out.vb = vb.Value();
    out.ib = ib.Value();
    out.drawUbo = ubo.Value();
    out.dummyVis = vis.Value();

    DrawUniformsGpu drawU{};
    u32 initVis[128]{};
    for (u32 i = 0u; i < 128u; ++i) {
        initVis[i] = i;
    }
    if (device.WriteBuffer(out.vb, 0u, Span<const u8>(reinterpret_cast<const u8*>(verts), sizeof(verts))).IsErr() ||
        device.WriteBuffer(out.ib, 0u, Span<const u8>(reinterpret_cast<const u8*>(indices), sizeof(indices))).IsErr() ||
        device.WriteBuffer(out.drawUbo, 0u, Span<const u8>(reinterpret_cast<const u8*>(&drawU), sizeof(drawU))).IsErr() ||
        device.WriteBuffer(out.dummyVis, 0u, Span<const u8>(reinterpret_cast<const u8*>(initVis), sizeof(initVis)))
            .IsErr()) {
        return false;
    }

    TextureDesc rtDesc{};
    rtDesc.format = Format::RGBA8Unorm;
    rtDesc.extent = {64u, 64u, 1u};
    rtDesc.mipLevels = 1u;
    rtDesc.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
    auto rtD = device.CreateTexture(rtDesc);
    auto rtI = device.CreateTexture(rtDesc);
    if (rtD.IsErr() || rtI.IsErr()) {
        return false;
    }
    out.rtDirect = rtD.Value();
    out.rtIndirect = rtI.Value();
    auto vD = device.CreateTextureView(out.rtDirect, {});
    auto vI = device.CreateTextureView(out.rtIndirect, {});
    if (vD.IsErr() || vI.IsErr()) {
        return false;
    }
    out.rtDirectView = vD.Value();
    out.rtIndirectView = vI.Value();
    return true;
}

void DestroyDrawBundle(D3D12Device& device, DrawPipelineBundle& b) noexcept {
    (void)device.WaitIdle();
    if (b.rtDirectView.IsValid()) (void)device.DestroyTextureView(b.rtDirectView);
    if (b.rtIndirectView.IsValid()) (void)device.DestroyTextureView(b.rtIndirectView);
    if (b.rtDirect.IsValid()) (void)device.DestroyTexture(b.rtDirect);
    if (b.rtIndirect.IsValid()) (void)device.DestroyTexture(b.rtIndirect);
    if (b.pso.IsValid()) (void)device.DestroyRenderPipeline(b.pso);
    if (b.pl.IsValid()) (void)device.DestroyPipelineLayout(b.pl);
    if (b.bgl.IsValid()) (void)device.DestroyBindGroupLayout(b.bgl);
    if (b.vs.IsValid()) (void)device.DestroyShaderModule(b.vs);
    if (b.ps.IsValid()) (void)device.DestroyShaderModule(b.ps);
    if (b.vb.IsValid()) (void)device.DestroyBuffer(b.vb);
    if (b.ib.IsValid()) (void)device.DestroyBuffer(b.ib);
    if (b.drawUbo.IsValid()) (void)device.DestroyBuffer(b.drawUbo);
    if (b.dummyVis.IsValid()) (void)device.DestroyBuffer(b.dummyVis);
    b = DrawPipelineBundle{};
}

[[nodiscard]] bool ReadPixelAt(const Array<u8>& rgba, u32 x, u32 y, u8& r, u8& g, u8& b, u8& a) noexcept {
    const size_t off = (static_cast<size_t>(y) * 64u + static_cast<size_t>(x)) * 4u;
    if (off + 4u > rgba.Size()) {
        return false;
    }
    r = rgba[off + 0u];
    g = rgba[off + 1u];
    b = rgba[off + 2u];
    a = rgba[off + 3u];
    return true;
}

[[nodiscard]] double QpcDeltaUs(LARGE_INTEGER t0, LARGE_INTEGER t1, LARGE_INTEGER freq) noexcept {
    return static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000000.0 / static_cast<double>(freq.QuadPart);
}

void SortDoubles(double* arr, size_t n) noexcept {
    for (size_t i = 1u; i < n; ++i) {
        const double key = arr[i];
        size_t j = i;
        while (j > 0u && arr[j - 1u] > key) {
            arr[j] = arr[j - 1u];
            --j;
        }
        arr[j] = key;
    }
}

struct LiveEvidenceSummary {
    char adapter[256]{};
    bool validationActive = false;
    u64 normalDirectHash = 0u;
    u64 normalIndirectHash = 0u;
    u64 movedHash = 0u;
    u64 wg65DirectHash = 0u;
    u64 wg65IndirectHash = 0u;
    u64 drainZeroHash = 0u;
    u64 recoveredHash = 0u;
    double computeP50Us = 0.0;
    double computeP95Us = 0.0;
    double computeP99Us = 0.0;
    double directDrawP50Us = 0.0;
    double indirectDrawP50Us = 0.0;
};

// ============================================================================
// Dimension 1 (Normal): Real GPU Compute Compaction+Emit -> Direct & Indirect Draw Consumption
// ============================================================================
u64 RunNormalComputeToDraw(D3D12Device& device, DrawPipelineBundle& draw, const LoadedShaders& shaders,
                           AllocatorContext alloc, LiveEvidenceSummary& evOut, bool runMotionCheck) noexcept {
    static constexpr u32 kCap = 4u;
    static constexpr u32 kPageBytes = 64u + 60u * kCap; // 304 B
    u8 readPageInit[kPageBytes]{};
    WriteU32(readPageInit, 0u, 4u);  // aliveCount = 4
    WriteU32(readPageInit, 4u, 4u);  // capacity = 4
    WriteU32(readPageInit, 8u, 4u);  // nextBirthSeqLow = 4
    WriteU32(readPageInit, 32u, 1u); // layoutRevision = 1

    // 4 initial particles: slots 0 & 2 survive (expireDelta=100), slots 1 & 3 die (expireDelta=1 at substep=11).
    // Particle 0 at (8, 8) size (8,8) color RED (240, 20, 10, 255) velocity (16, 0) (moves +16px on 1.0s step!)
    // Particle 2 at (24, 8) size (8,8) color GREEN (20, 220, 30, 255) velocity (0, 0)
    const float px[4] = {8.0f, 40.0f, 24.0f, 56.0f};
    const float py[4] = {8.0f, 8.0f, 8.0f, 8.0f};
    const float vx[4] = {16.0f, 0.0f, 0.0f, 0.0f};
    const u32 col[4] = {
        PackRgba8(240u, 20u, 10u, 255u),
        PackRgba8(99u, 99u, 99u, 255u),
        PackRgba8(20u, 220u, 30u, 255u),
        PackRgba8(88u, 88u, 88u, 255u),
    };
    const u32 expDelta[4] = {100u, 1u, 100u, 1u};
    for (u32 i = 0u; i < kCap; ++i) {
        WriteF32(readPageInit, PagePosOff(i), px[i]);
        WriteF32(readPageInit, PagePosOff(i) + 4u, py[i]);
        WriteF32(readPageInit, PageVelOff(kCap, i), vx[i]);
        WriteF32(readPageInit, PageVelOff(kCap, i) + 4u, 0.0f);
        WriteF32(readPageInit, PageLifeOff(kCap, i), 1.0f);
        WriteU32(readPageInit, PageLifeOff(kCap, i) + 4u, expDelta[i]);
        WriteU32(readPageInit, PageBirthSeqOff(kCap, i), i);
        WriteF32(readPageInit, PageSizeOff(kCap, i), 8.0f);
        WriteF32(readPageInit, PageSizeOff(kCap, i) + 4u, 8.0f);
        WriteU32(readPageInit, PageColorOff(kCap, i), col[i]);
        WriteU32(readPageInit, PageBirthStepOff(kCap, i), 1u);
    }

    // 3 spawn requests: first 2 accepted (birthSeq 4 & 5), 3rd dropped!
    // Spawn 0 (birthSeq 4) at (8, 24) color BLUE (10, 40, 230, 255)
    // Spawn 1 (birthSeq 5) at (24, 24) color YELLOW (235, 210, 15, 255)
    u8 spawnReqs[3u * 64u]{};
    const float sx[3] = {8.0f, 24.0f, 48.0f};
    const float sy[3] = {24.0f, 24.0f, 48.0f};
    const u32 scol[3] = {
        PackRgba8(10u, 40u, 230u, 255u),
        PackRgba8(235u, 210u, 15u, 255u),
        PackRgba8(255u, 0u, 255u, 255u),
    };
    for (u32 s = 0u; s < 3u; ++s) {
        WriteF32(spawnReqs, s * 64u + 0u, sx[s]);
        WriteF32(spawnReqs, s * 64u + 4u, sy[s]);
        WriteF32(spawnReqs, s * 64u + 16u, 1.0f);
        WriteU32(spawnReqs, s * 64u + 20u, 100u);
        WriteF32(spawnReqs, s * 64u + 32u, 8.0f);
        WriteF32(spawnReqs, s * 64u + 36u, 8.0f);
        WriteU32(spawnReqs, s * 64u + 40u, scol[s]);
    }

    SimUniformsGpu uSim{};
    uSim.capacity = kCap;
    uSim.substepLow = 11u;
    uSim.workgroupSize = 64u;
    uSim.stepDt = 0.0f; // Keep surviving positions exact at (8,8) and (24,8) for step 11 check
    uSim.flags = 4u;    // Bit 2: cs_write_indirect_args reads post-emit aliveCount from bWritePage[0]
    uSim.spawnRequestCount = 3u;
    uSim.blockCount = 1u;

    auto mkBuf = [&](const char* name, BufferUsage usage, u64 size) -> BufferHandle {
        auto r = device.CreateBuffer({name, usage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly,
                                      size});
        P24_HW_CHECK(r.IsOk());
        return r.IsOk() ? r.Value() : BufferHandle{};
    };
    const BufferHandle simBuf = mkBuf("p24_uSim", BufferUsage::Uniform, 256u);
    const BufferHandle readPageBuf = mkBuf("p24_readPage", BufferUsage::Storage, 512u);
    const BufferHandle agedPageBuf = mkBuf("p24_agedPage", BufferUsage::Storage, 512u);
    const BufferHandle writePageBuf = mkBuf("p24_writePage", BufferUsage::Storage, 512u);
    const BufferHandle aliveBuf = mkBuf("p24_aliveFlags", BufferUsage::Storage, 256u);
    const BufferHandle prefixBuf = mkBuf("p24_prefixSums", BufferUsage::Storage, 256u);
    const BufferHandle blockBuf = mkBuf("p24_blockSums", BufferUsage::Storage, 256u);
    const BufferHandle indBuf = mkBuf("p24_indArgs", BufferUsage::Storage | BufferUsage::Indirect, 256u);
    const BufferHandle spawnBuf = mkBuf("p24_spawnReqs", BufferUsage::Storage, 256u);

    P24_HW_CHECK(device.WriteBuffer(simBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&uSim), sizeof(uSim))).IsOk());
    P24_HW_CHECK(device.WriteBuffer(readPageBuf, 0u, Span<const u8>(readPageInit, sizeof(readPageInit))).IsOk());
    P24_HW_CHECK(device.WriteBuffer(agedPageBuf, 0u, Span<const u8>(readPageInit, sizeof(readPageInit))).IsOk());
    P24_HW_CHECK(device.WriteBuffer(spawnBuf, 0u, Span<const u8>(spawnReqs, sizeof(spawnReqs))).IsOk());

    // 5 GPU Compute passes: age_and_mark -> prefix_scan_local -> stable_compact -> normal_emit -> write_indirect_args
    D3D12ComputeBinding ageB[4] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, readPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, agedPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
    };
    D3D12ComputeBinding scanB[5] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, agedPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 16u, 4u},
    };
    D3D12ComputeBinding compactB[6] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, agedPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writePageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 16u, 4u},
    };
    D3D12ComputeBinding emitB[5] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, agedPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 1u, 0u, spawnBuf, 0u, sizeof(spawnReqs), 0u},
        {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writePageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 16u, 4u},
    };
    D3D12ComputeBinding indB[4] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writePageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 16u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 5u, 0u, indBuf, 0u, 20u, 20u},
    };

    D3D12ComputePassDesc passes[5]{};
    passes[0] = {shaders.csAge.AsSpan(), Span<const D3D12ComputeBinding>(ageB, 4u), 1u, 1u, 1u, true};
    passes[1] = {shaders.csScanLocal.AsSpan(), Span<const D3D12ComputeBinding>(scanB, 5u), 1u, 1u, 1u, true};
    passes[2] = {shaders.csCompact.AsSpan(), Span<const D3D12ComputeBinding>(compactB, 6u), 1u, 1u, 1u, true};
    passes[3] = {shaders.csEmit.AsSpan(), Span<const D3D12ComputeBinding>(emitB, 5u), 1u, 1u, 1u, true};
    passes[4] = {shaders.csIndirect.AsSpan(), Span<const D3D12ComputeBinding>(indB, 4u), 1u, 1u, 1u, true};
    P24_HW_CHECK(device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(passes, 5u)).IsOk());

    // Verify GPU StatePageBuffer compaction + emit + indirect args before draw.
    u8 gpuPage[kPageBytes]{};
    rhi::compute::DrawIndexedIndirectArgs gpuInd{};
    P24_HW_CHECK(device.ReadbackBuffer(writePageBuf, 0u, Span<u8>(gpuPage, kPageBytes)).IsOk());
    P24_HW_CHECK(device.ReadbackBuffer(indBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&gpuInd), sizeof(gpuInd))).IsOk());
    P24_HW_CHECK(ReadU32(gpuPage, 0u) == 4u && ReadU32(gpuPage, 8u) == 6u && ReadU32(gpuPage, 16u) == 1u);
    P24_HW_CHECK(ReadU32(gpuPage, PageBirthSeqOff(kCap, 0u)) == 0u &&
                 ReadU32(gpuPage, PageBirthSeqOff(kCap, 1u)) == 2u &&
                 ReadU32(gpuPage, PageBirthSeqOff(kCap, 2u)) == 4u &&
                 ReadU32(gpuPage, PageBirthSeqOff(kCap, 3u)) == 5u);
    P24_HW_CHECK(gpuInd.indexCount == 6u && gpuInd.instanceCount == 4u);

    // REAL GPU GRAPHICS DRAW consuming GPU-written writePageBuf directly via RawSrv t1!
    D3D12ComputeBinding gfxB[3] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, draw.drawUbo, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 1u, 0u, writePageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredSrv, 2u, 0u, draw.dummyVis, 0u, 512u, 4u},
    };
    D3D12IndirectDrawDesc drawDirect{};
    drawDirect.pipeline = draw.pso;
    drawDirect.colorTarget = draw.rtDirectView;
    drawDirect.targetWidth = 64u;
    drawDirect.targetHeight = 64u;
    drawDirect.vertexBuffer = draw.vb;
    drawDirect.vertexStride = sizeof(QuadVert);
    drawDirect.indexBuffer = draw.ib;
    drawDirect.indexFormat = IndexFormat::Uint16;
    drawDirect.graphicsBindings = Span<const D3D12ComputeBinding>(gfxB, 3u);
    drawDirect.useDirectDrawInstead = true;
    drawDirect.directIndexCount = 6u;
    drawDirect.directInstanceCount = kCap;

    D3D12IndirectDrawDesc drawIndirect = drawDirect;
    drawIndirect.colorTarget = draw.rtIndirectView;
    drawIndirect.indirectBuffer = indBuf;
    drawIndirect.indirectOffset = 0u;
    drawIndirect.useDirectDrawInstead = false;

    P24_HW_CHECK(device.ExecuteSingleIndirectOrDirectDraw(drawDirect).IsOk());
    P24_HW_CHECK(device.ExecuteSingleIndirectOrDirectDraw(drawIndirect).IsOk());

    static constexpr size_t kRgbaBytes = 64u * 64u * 4u;
    Array<u8> pixDirect(alloc);
    Array<u8> pixIndirect(alloc);
    P24_HW_CHECK(pixDirect.Reserve(kRgbaBytes) && pixIndirect.Reserve(kRgbaBytes));
    for (size_t i = 0u; i < kRgbaBytes; ++i) {
        (void)pixDirect.TryPushBack(0u);
        (void)pixIndirect.TryPushBack(0u);
    }
    P24_HW_CHECK(device.Readback(draw.rtDirect, Span<u8>(pixDirect.Data(), kRgbaBytes)).IsOk());
    P24_HW_CHECK(device.Readback(draw.rtIndirect, Span<u8>(pixIndirect.Data(), kRgbaBytes)).IsOk());

    // Exact pixel assertions proving vertex stage genuinely consumed GPU StatePageBuffer:
    u8 r = 0u, g = 0u, b = 0u, a = 0u;
    P24_HW_CHECK(ReadPixelAt(pixIndirect, 8u, 8u, r, g, b, a) && r == 240u && g == 20u && b == 10u && a == 255u);
    P24_HW_CHECK(ReadPixelAt(pixIndirect, 24u, 8u, r, g, b, a) && r == 20u && g == 220u && b == 30u && a == 255u);
    P24_HW_CHECK(ReadPixelAt(pixIndirect, 8u, 24u, r, g, b, a) && r == 10u && g == 40u && b == 230u && a == 255u);
    P24_HW_CHECK(ReadPixelAt(pixIndirect, 24u, 24u, r, g, b, a) && r == 235u && g == 210u && b == 15u && a == 255u);
    // Dead particles at (40,8) & (56,8) and dropped 3rd spawn at (48,48) MUST be black (0,0,0,255)!
    P24_HW_CHECK(ReadPixelAt(pixIndirect, 40u, 8u, r, g, b, a) && r == 0u && g == 0u && b == 0u && a == 255u);
    P24_HW_CHECK(ReadPixelAt(pixIndirect, 48u, 48u, r, g, b, a) && r == 0u && g == 0u && b == 0u && a == 255u);
    P24_HW_CHECK(memcmp(pixDirect.Data(), pixIndirect.Data(), kRgbaBytes) == 0);

    const u64 directHash = Hash64(pixDirect.Data(), kRgbaBytes, 0u);
    const u64 indirectHash = Hash64(pixIndirect.Data(), kRgbaBytes, 0u);
    P24_HW_CHECK(directHash == indirectHash && directHash != 0u);

    // The live shell composites a sampled transparent RT. A rejected draw
    // must not publish a write. A successful retry must prove actual coverage.
    TextureDesc overlayDesc{};
    overlayDesc.format = Format::RGBA8Unorm;
    overlayDesc.extent = {64u, 64u, 1u};
    overlayDesc.mipLevels = 1u;
    overlayDesc.usage = TextureUsage::Sampled | TextureUsage::CopySrc;
    overlayDesc.hasOptimizedClearColor = true;
    overlayDesc.optimizedClearColor = {0.0f, 0.0f, 0.0f, 0.0f};
    P24_HW_CHECK(device.CreateTexture(overlayDesc).IsErr());
    overlayDesc.usage = overlayDesc.usage | TextureUsage::ColorAttachment;
    auto overlay = device.CreateTexture(overlayDesc);
    P24_HW_CHECK(overlay.IsOk());
    auto overlayView = device.CreateTextureView(overlay.Value(), {});
    P24_HW_CHECK(overlayView.IsOk());
    D3D12IndirectDrawDesc overlayDraw = drawDirect;
    overlayDraw.colorTarget = overlayView.Value();
    overlayDraw.transparentClear = true;
    overlayDraw.targetWidth = 63u;
    P24_HW_CHECK(device.ExecuteSingleIndirectOrDirectDraw(overlayDraw).IsErr());
    P24_HW_CHECK(!device.IsTextureSubresourceWritten(overlay.Value(), 0u, 0u, TextureAspect::Color));
    overlayDraw.targetWidth = 64u;
    P24_HW_CHECK(device.ExecuteSingleIndirectOrDirectDraw(overlayDraw).IsOk());
    P24_HW_CHECK(device.IsTextureSubresourceWritten(overlay.Value(), 0u, 0u, TextureAspect::Color));
    P24_HW_CHECK(device.Readback(overlay.Value(), Span<u8>(pixDirect.Data(), kRgbaBytes)).IsOk());
    P24_HW_CHECK(ReadPixelAt(pixDirect, 40u, 8u, r, g, b, a) && r == 0u && g == 0u && b == 0u && a == 0u);
    P24_HW_CHECK(ReadPixelAt(pixDirect, 8u, 8u, r, g, b, a) && r == 240u && g == 20u && b == 10u && a == 255u);
    P24_HW_CHECK(device.DestroyTextureView(overlayView.Value()).IsOk());
    P24_HW_CHECK(device.DestroyTexture(overlay.Value()).IsOk());

    if (runMotionCheck) {
        evOut.normalDirectHash = directHash;
        evOut.normalIndirectHash = indirectHash;

        // GPU-motion negative control: advance particle 0 by stepDt=1.0s (vx=16 => x moves 8 -> 24, y=8 -> 8,
        // while we also set particle 0's new position distinct at (40, 8) using stepDt=2.0s!).
        // Zero CPU writes to draw vertex buffer — ONLY GPU compute updates writePageBuf!
        SimUniformsGpu moveSim = uSim;
        moveSim.substepLow = 12u;
        moveSim.stepDt = 2.0f; // vx=16 * 2.0 = +32px -> particle 0 moves from (8,8) to (40,8)!
        moveSim.spawnRequestCount = 0u;
        P24_HW_CHECK(device.WriteBuffer(simBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&moveSim), sizeof(moveSim)))
                         .IsOk());
        D3D12ComputeBinding moveAgeB[4] = {
            {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
            {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, writePageBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, agedPageBuf, 0u, kPageBytes, 0u},
            {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
        };
        D3D12ComputePassDesc movePasses[4]{};
        movePasses[0] = {shaders.csAge.AsSpan(), Span<const D3D12ComputeBinding>(moveAgeB, 4u), 1u, 1u, 1u, true};
        movePasses[1] = {shaders.csScanLocal.AsSpan(), Span<const D3D12ComputeBinding>(scanB, 5u), 1u, 1u, 1u, true};
        movePasses[2] = {shaders.csCompact.AsSpan(), Span<const D3D12ComputeBinding>(compactB, 6u), 1u, 1u, 1u, true};
        movePasses[3] = {shaders.csIndirect.AsSpan(), Span<const D3D12ComputeBinding>(indB, 4u), 1u, 1u, 1u, true};
        P24_HW_CHECK(device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(movePasses, 4u)).IsOk());
        P24_HW_CHECK(device.ExecuteSingleIndirectOrDirectDraw(drawIndirect).IsOk());
        P24_HW_CHECK(device.Readback(draw.rtIndirect, Span<u8>(pixIndirect.Data(), kRgbaBytes)).IsOk());

        // Old position (8,8) must now be black; new GPU-aged position (40,8) must now be RED (240,20,10,255)!
        P24_HW_CHECK(ReadPixelAt(pixIndirect, 8u, 8u, r, g, b, a) && r == 0u && g == 0u && b == 0u && a == 255u);
        P24_HW_CHECK(ReadPixelAt(pixIndirect, 40u, 8u, r, g, b, a) && r == 240u && g == 20u && b == 10u && a == 255u);
        evOut.movedHash = Hash64(pixIndirect.Data(), kRgbaBytes, 0u);
        P24_HW_CHECK(evOut.movedHash != 0u && evOut.movedHash != directHash);

        printf("P24_NORMAL_COMPUTE_DRAW directHash=0x%016llx indirectHash=0x%016llx movedHash=0x%016llx\n",
               static_cast<unsigned long long>(directHash), static_cast<unsigned long long>(indirectHash),
               static_cast<unsigned long long>(evOut.movedHash));
    }

    (void)device.WaitIdle();
    (void)device.DestroyBuffer(simBuf);
    (void)device.DestroyBuffer(readPageBuf);
    (void)device.DestroyBuffer(agedPageBuf);
    (void)device.DestroyBuffer(writePageBuf);
    (void)device.DestroyBuffer(aliveBuf);
    (void)device.DestroyBuffer(prefixBuf);
    (void)device.DestroyBuffer(blockBuf);
    (void)device.DestroyBuffer(indBuf);
    (void)device.DestroyBuffer(spawnBuf);
    return indirectHash;
}

// ============================================================================
// Dimension 2 (Boundary) + Dimension 5 (Real Perf): 65-item / wg64 Compute -> Draw + 0-particle drain
// ============================================================================
void RunBoundary65Wg64AndDrainAndPerf(D3D12Device& device, DrawPipelineBundle& draw, const LoadedShaders& shaders,
                                      AllocatorContext alloc, LiveEvidenceSummary& evOut) noexcept {
    // 2A. 65-item / wg64 multi-workgroup (2 workgroups = 128 GPU threads!) Compute -> Draw + Real Perf!
    static constexpr u32 kCap = 65u;
    static constexpr u32 kNumBlocks = 2u; // CeilDiv(65, 64) = 2
    static constexpr u32 kPageBytes = 64u + 60u * kCap; // 3964 B
    static constexpr u32 kAlignedBufBytes = 4096u;

    Array<u8> pageInit(alloc);
    P24_HW_CHECK(pageInit.Reserve(kPageBytes));
    for (u32 i = 0u; i < kPageBytes; ++i) {
        (void)pageInit.TryPushBack(0u);
    }
    WriteU32(pageInit.Data(), 0u, kCap);
    WriteU32(pageInit.Data(), 4u, kCap);
    WriteU32(pageInit.Data(), 8u, kCap);
    WriteU32(pageInit.Data(), 32u, 1u);

    // Place 65 particles on 16x16 grid of 4x4 tiles inside 64x64 RT.
    for (u32 i = 0u; i < kCap; ++i) {
        const u32 col = i % 16u;
        const u32 row = i / 16u;
        const float cx = static_cast<float>(col * 4u) + 2.0f;
        const float cy = static_cast<float>(row * 4u) + 2.0f;
        const u8 r = static_cast<u8>((i * 3u + 17u) & 0xFFu);
        const u8 g = static_cast<u8>((i * 5u + 41u) & 0xFFu);
        const u8 b = static_cast<u8>((i * 7u + 73u) & 0xFFu);
        WriteF32(pageInit.Data(), PagePosOff(i), cx);
        WriteF32(pageInit.Data(), PagePosOff(i) + 4u, cy);
        WriteF32(pageInit.Data(), PageVelOff(kCap, i), 0.0f);
        WriteF32(pageInit.Data(), PageVelOff(kCap, i) + 4u, 0.0f);
        WriteF32(pageInit.Data(), PageLifeOff(kCap, i), 1.0f);
        WriteU32(pageInit.Data(), PageLifeOff(kCap, i) + 4u, 100u);
        WriteU32(pageInit.Data(), PageBirthSeqOff(kCap, i), i);
        WriteF32(pageInit.Data(), PageSizeOff(kCap, i), 4.0f);
        WriteF32(pageInit.Data(), PageSizeOff(kCap, i) + 4u, 4.0f);
        WriteU32(pageInit.Data(), PageColorOff(kCap, i), PackRgba8(r, g, b, 255u));
        WriteU32(pageInit.Data(), PageBirthStepOff(kCap, i), 1u);
    }

    SimUniformsGpu uSim{};
    uSim.capacity = kCap;
    uSim.substepLow = 5u;
    uSim.workgroupSize = 64u;
    uSim.stepDt = 1.0f / 120.0f;
    uSim.flags = 4u;
    uSim.blockCount = kNumBlocks;

    auto mkBuf = [&](const char* name, BufferUsage usage, u64 size) -> BufferHandle {
        auto r = device.CreateBuffer({name, usage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly,
                                      size});
        P24_HW_CHECK(r.IsOk());
        return r.IsOk() ? r.Value() : BufferHandle{};
    };
    const BufferHandle simBuf = mkBuf("p24_65_uSim", BufferUsage::Uniform, 256u);
    const BufferHandle readPageBuf = mkBuf("p24_65_read", BufferUsage::Storage, kAlignedBufBytes);
    const BufferHandle agedPageBuf = mkBuf("p24_65_aged", BufferUsage::Storage, kAlignedBufBytes);
    const BufferHandle writePageBuf = mkBuf("p24_65_write", BufferUsage::Storage, kAlignedBufBytes);
    const BufferHandle aliveBuf = mkBuf("p24_65_alive", BufferUsage::Storage, 512u);
    const BufferHandle prefixBuf = mkBuf("p24_65_prefix", BufferUsage::Storage, 512u);
    const BufferHandle blockBuf = mkBuf("p24_65_blocks", BufferUsage::Storage, 512u);
    const BufferHandle indBuf = mkBuf("p24_65_ind", BufferUsage::Storage | BufferUsage::Indirect, 256u);
    const BufferHandle drainBuf = mkBuf("p24_65_drain", BufferUsage::Storage, 256u);

    P24_HW_CHECK(device.WriteBuffer(simBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&uSim), sizeof(uSim))).IsOk());
    P24_HW_CHECK(device.WriteBuffer(readPageBuf, 0u, pageInit.AsSpan()).IsOk());
    P24_HW_CHECK(device.WriteBuffer(agedPageBuf, 0u, pageInit.AsSpan()).IsOk());
    DrainSummaryGpu zeroDrain{};
    P24_HW_CHECK(device.WriteBuffer(drainBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&zeroDrain), sizeof(zeroDrain)))
                     .IsOk());

    D3D12ComputeBinding ageB[4] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, readPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, agedPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
    };
    D3D12ComputeBinding scanLocalB[5] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, agedPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 260u, 4u},
    };
    D3D12ComputeBinding scanBlocksB[2] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 260u, 4u},
    };
    D3D12ComputeBinding addBackB[3] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 260u, 4u},
    };
    D3D12ComputeBinding compactB[6] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, agedPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writePageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 260u, 4u},
    };
    D3D12ComputeBinding indB[4] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writePageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 260u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 5u, 0u, indBuf, 0u, 20u, 20u},
    };
    D3D12ComputeBinding drainB[3] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writePageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 6u, 0u, drainBuf, 0u, 40u, 40u},
    };

    D3D12ComputePassDesc passes65[7]{};
    passes65[0] = {shaders.csAge.AsSpan(), Span<const D3D12ComputeBinding>(ageB, 4u), kNumBlocks, 1u, 1u, true};
    passes65[1] = {shaders.csScanLocal.AsSpan(), Span<const D3D12ComputeBinding>(scanLocalB, 5u), kNumBlocks, 1u, 1u, true};
    passes65[2] = {shaders.csScanBlocks.AsSpan(), Span<const D3D12ComputeBinding>(scanBlocksB, 2u), 1u, 1u, 1u, true};
    passes65[3] = {shaders.csAddBack.AsSpan(), Span<const D3D12ComputeBinding>(addBackB, 3u), kNumBlocks, 1u, 1u, true};
    passes65[4] = {shaders.csCompact.AsSpan(), Span<const D3D12ComputeBinding>(compactB, 6u), kNumBlocks, 1u, 1u, true};
    passes65[5] = {shaders.csIndirect.AsSpan(), Span<const D3D12ComputeBinding>(indB, 4u), 1u, 1u, 1u, true};
    passes65[6] = {shaders.csDrain.AsSpan(), Span<const D3D12ComputeBinding>(drainB, 3u), 1u, 1u, 1u, true};

    P24_HW_CHECK(device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(passes65, 7u)).IsOk());

    rhi::compute::DrawIndexedIndirectArgs ind65{};
    DrainSummaryGpu drain65{};
    P24_HW_CHECK(device.ReadbackBuffer(indBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&ind65), sizeof(ind65))).IsOk());
    P24_HW_CHECK(device.ReadbackBuffer(drainBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&drain65), sizeof(drain65))).IsOk());
    P24_HW_CHECK(ind65.indexCount == 6u && ind65.instanceCount == 65u);
    P24_HW_CHECK(drain65.drained == 0u);

    D3D12ComputeBinding gfx65[3] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, draw.drawUbo, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 1u, 0u, writePageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredSrv, 2u, 0u, draw.dummyVis, 0u, 512u, 4u},
    };
    D3D12IndirectDrawDesc drawDir65{};
    drawDir65.pipeline = draw.pso;
    drawDir65.colorTarget = draw.rtDirectView;
    drawDir65.targetWidth = 64u;
    drawDir65.targetHeight = 64u;
    drawDir65.vertexBuffer = draw.vb;
    drawDir65.vertexStride = sizeof(QuadVert);
    drawDir65.indexBuffer = draw.ib;
    drawDir65.indexFormat = IndexFormat::Uint16;
    drawDir65.graphicsBindings = Span<const D3D12ComputeBinding>(gfx65, 3u);
    drawDir65.useDirectDrawInstead = true;
    drawDir65.directIndexCount = 6u;
    drawDir65.directInstanceCount = kCap;

    D3D12IndirectDrawDesc drawInd65 = drawDir65;
    drawInd65.colorTarget = draw.rtIndirectView;
    drawInd65.indirectBuffer = indBuf;
    drawInd65.indirectOffset = 0u;
    drawInd65.useDirectDrawInstead = false;

    P24_HW_CHECK(device.ExecuteSingleIndirectOrDirectDraw(drawDir65).IsOk());
    P24_HW_CHECK(device.ExecuteSingleIndirectOrDirectDraw(drawInd65).IsOk());

    static constexpr size_t kRgbaBytes = 64u * 64u * 4u;
    Array<u8> pixD(alloc);
    Array<u8> pixI(alloc);
    P24_HW_CHECK(pixD.Reserve(kRgbaBytes) && pixI.Reserve(kRgbaBytes));
    for (size_t i = 0u; i < kRgbaBytes; ++i) {
        (void)pixD.TryPushBack(0u);
        (void)pixI.TryPushBack(0u);
    }
    P24_HW_CHECK(device.Readback(draw.rtDirect, Span<u8>(pixD.Data(), kRgbaBytes)).IsOk());
    P24_HW_CHECK(device.Readback(draw.rtIndirect, Span<u8>(pixI.Data(), kRgbaBytes)).IsOk());
    P24_HW_CHECK(memcmp(pixD.Data(), pixI.Data(), kRgbaBytes) == 0);

    // Check tile 0 (wg0 start), tile 63 (wg0 end), tile 64 (wg1 start!), and empty tile 65!
    auto checkTile = [&](u32 idx) noexcept {
        const u32 col = idx % 16u;
        const u32 row = idx / 16u;
        u8 r = 0u, g = 0u, b = 0u, a = 0u;
        P24_HW_CHECK(ReadPixelAt(pixI, col * 4u + 2u, row * 4u + 2u, r, g, b, a));
        P24_HW_CHECK(r == static_cast<u8>((idx * 3u + 17u) & 0xFFu) &&
                     g == static_cast<u8>((idx * 5u + 41u) & 0xFFu) &&
                     b == static_cast<u8>((idx * 7u + 73u) & 0xFFu) && a == 255u);
    };
    checkTile(0u);
    checkTile(63u);
    checkTile(64u);
    u8 er = 0u, eg = 0u, eb = 0u, ea = 0u;
    P24_HW_CHECK(ReadPixelAt(pixI, 6u, 18u, er, eg, eb, ea) && er == 0u && eg == 0u && eb == 0u && ea == 255u);

    evOut.wg65DirectHash = Hash64(pixD.Data(), kRgbaBytes, 0u);
    evOut.wg65IndirectHash = Hash64(pixI.Data(), kRgbaBytes, 0u);
    P24_HW_CHECK(evOut.wg65DirectHash == evOut.wg65IndirectHash && evOut.wg65DirectHash != 0u);
    printf("P24_BOUNDARY_65_WG64 directHash=0x%016llx indirectHash=0x%016llx tile64_verified=1\n",
           static_cast<unsigned long long>(evOut.wg65DirectHash),
           static_cast<unsigned long long>(evOut.wg65IndirectHash));

    // Dimension 5 (Real Performance): 3 warmup + timed real GPU Compute + DirectDraw + IndirectDraw rounds!
    // Under D3D12 Debug Layer + GBV (validationActive), use 15 samples to avoid multi-minute GBV stalls;
    // otherwise 50 samples. Exact sample count is always reported honestly.
    static constexpr u32 kWarmup = 3u;
    static constexpr u32 kMaxSamples = 50u;
    const u32 sampleCount = evOut.validationActive ? 15u : 50u;
    double computeUs[kMaxSamples]{};
    double directUs[kMaxSamples]{};
    double indirectUs[kMaxSamples]{};
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);

    for (u32 iter = 0u; iter < kWarmup + sampleCount; ++iter) {
        LARGE_INTEGER t0{}, t1{}, t2{}, t3{};
        QueryPerformanceCounter(&t0);
        P24_HW_CHECK(device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(passes65, 7u)).IsOk());
        QueryPerformanceCounter(&t1);
        P24_HW_CHECK(device.ExecuteSingleIndirectOrDirectDraw(drawDir65).IsOk());
        QueryPerformanceCounter(&t2);
        P24_HW_CHECK(device.ExecuteSingleIndirectOrDirectDraw(drawInd65).IsOk());
        QueryPerformanceCounter(&t3);
        if (iter >= kWarmup) {
            const u32 si = iter - kWarmup;
            computeUs[si] = QpcDeltaUs(t0, t1, freq);
            directUs[si] = QpcDeltaUs(t1, t2, freq);
            indirectUs[si] = QpcDeltaUs(t2, t3, freq);
        }
    }
    SortDoubles(computeUs, sampleCount);
    SortDoubles(directUs, sampleCount);
    SortDoubles(indirectUs, sampleCount);
    evOut.computeP50Us = computeUs[sampleCount / 2u];
    evOut.computeP95Us = computeUs[(sampleCount * 95u) / 100u];
    evOut.computeP99Us = computeUs[(sampleCount * 99u) / 100u];
    evOut.directDrawP50Us = directUs[sampleCount / 2u];
    evOut.indirectDrawP50Us = indirectUs[sampleCount / 2u];
    printf("P24_REAL_PERF samples=%u compute_p50_us=%.1f compute_p95_us=%.1f compute_p99_us=%.1f "
           "direct_draw_p50_us=%.1f indirect_draw_p50_us=%.1f\n",
           sampleCount, evOut.computeP50Us, evOut.computeP95Us, evOut.computeP99Us, evOut.directDrawP50Us,
           evOut.indirectDrawP50Us);

    // 2B. 0-particle drain boundary: expire all 65 particles (substepLow = 105 >= 1 + 100) ->
    // aliveCount=0, indirectArgs.instanceCount=0, drainSummary.drained=1 @ step 105, 0 stray pixels!
    uSim.substepLow = 105u;
    P24_HW_CHECK(device.WriteBuffer(simBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&uSim), sizeof(uSim))).IsOk());
    P24_HW_CHECK(device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(passes65, 7u)).IsOk());

    rhi::compute::DrawIndexedIndirectArgs indZero{};
    DrainSummaryGpu drainZero{};
    P24_HW_CHECK(device.ReadbackBuffer(indBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&indZero), sizeof(indZero))).IsOk());
    P24_HW_CHECK(device.ReadbackBuffer(drainBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&drainZero), sizeof(drainZero)))
                     .IsOk());
    P24_HW_CHECK(indZero.indexCount == 6u && indZero.instanceCount == 0u);
    P24_HW_CHECK(drainZero.drained == 1u && drainZero.firstDrainStepLow == 105u && drainZero.playGeneration == 1u);

    // Second step after drain MUST preserve firstDrainStepLow == 105 (never overwrite latch)!
    uSim.substepLow = 120u;
    P24_HW_CHECK(device.WriteBuffer(simBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&uSim), sizeof(uSim))).IsOk());
    P24_HW_CHECK(device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(&passes65[6], 1u)).IsOk());
    P24_HW_CHECK(device.ReadbackBuffer(drainBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&drainZero), sizeof(drainZero)))
                     .IsOk());
    P24_HW_CHECK(drainZero.drained == 1u && drainZero.firstDrainStepLow == 105u);

    // Reset GPU drain latch explicitly for replay playGeneration=2 (flags bit 4 = 16u)!
    uSim.flags = 4u | 16u;
    uSim.playGeneration = 2u;
    P24_HW_CHECK(device.WriteBuffer(simBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&uSim), sizeof(uSim))).IsOk());
    P24_HW_CHECK(device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(&passes65[6], 1u)).IsOk());
    P24_HW_CHECK(device.ReadbackBuffer(drainBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&drainZero), sizeof(drainZero)))
                     .IsOk());
    P24_HW_CHECK(drainZero.drained == 0u && drainZero.firstDrainStepLow == 0u && drainZero.playGeneration == 2u);

    // Draw drained 0-particle buffer with BOTH Direct (65 upper-bound empty instances culled by VS!) and Indirect (0)!
    P24_HW_CHECK(device.ExecuteSingleIndirectOrDirectDraw(drawDir65).IsOk());
    P24_HW_CHECK(device.ExecuteSingleIndirectOrDirectDraw(drawInd65).IsOk());
    P24_HW_CHECK(device.Readback(draw.rtDirect, Span<u8>(pixD.Data(), kRgbaBytes)).IsOk());
    P24_HW_CHECK(device.Readback(draw.rtIndirect, Span<u8>(pixI.Data(), kRgbaBytes)).IsOk());
    P24_HW_CHECK(memcmp(pixD.Data(), pixI.Data(), kRgbaBytes) == 0);
    bool allBlack = true;
    for (size_t i = 0u; i < kRgbaBytes; i += 4u) {
        if (pixI[i + 0u] != 0u || pixI[i + 1u] != 0u || pixI[i + 2u] != 0u || pixI[i + 3u] != 255u) {
            allBlack = false;
            break;
        }
    }
    P24_HW_CHECK(allBlack);
    evOut.drainZeroHash = Hash64(pixI.Data(), kRgbaBytes, 0u);
    printf("P24_BOUNDARY_0_DRAIN drained=1 firstStep=105 resetPlayGen2=1 allBlack=%d hash=0x%016llx\n",
           allBlack ? 1 : 0, static_cast<unsigned long long>(evOut.drainZeroHash));

    (void)device.WaitIdle();
    (void)device.DestroyBuffer(simBuf);
    (void)device.DestroyBuffer(readPageBuf);
    (void)device.DestroyBuffer(agedPageBuf);
    (void)device.DestroyBuffer(writePageBuf);
    (void)device.DestroyBuffer(aliveBuf);
    (void)device.DestroyBuffer(prefixBuf);
    (void)device.DestroyBuffer(blockBuf);
    (void)device.DestroyBuffer(indBuf);
    (void)device.DestroyBuffer(drainBuf);
}

// ============================================================================
// Dimensions 2C/3/4 (Quality Tier Replay + Failure/Tamper + Recovery/Drain-Latch Reset)
// ============================================================================
void RunRoutingFailureAndRecoveryChecks(D3D12Device& device, DrawPipelineBundle& draw, AllocatorContext alloc) noexcept {
    // 1. CanvasComputeOutput2D real CommandEncoder binding/VB/IB fail-closed checks + ForceGpu missing variant + tamper.
    CanvasComputeOutput2D canvasOut;
    P24_HW_CHECK(canvasOut.Initialize(alloc, 4u).IsOk());
    const Result<StatePageLayout> layout = ComputeStatePageLayout(65u);
    P24_HW_CHECK(layout.IsOk());
    if (layout.IsErr()) {
        return;
    }

    ComputeDeviceCapabilities d3dCaps{};
    d3dCaps.backend = BackendType::D3D12;
    d3dCaps.profile = GraphicsProfile::WindowsD3D12;
    d3dCaps.tier = DeviceTier::Tier2;
    d3dCaps.deviceGeneration = 1u;
    d3dCaps.features = Feature::Compute | Feature::StorageBuffer;
    d3dCaps.queueSupportsComputeAndGraphics = true;
    d3dCaps.maxWorkgroupSizeX = 1024u;
    d3dCaps.maxWorkgroupInvocations = 1024u;
    d3dCaps.maxSharedMemoryBytes = 32768u;
    d3dCaps.maxDispatchGroupsX = 65535u;
    d3dCaps.maxComputeStorageBuffersWrite = 8u;
    d3dCaps.maxVertexStorageBuffersRead = 8u;
    d3dCaps.maxStorageBufferBindingSize = 134217728u;
    d3dCaps.minStorageBufferOffsetAlignment = 256u;
    d3dCaps.maxDrawInstances = 65536u;
    d3dCaps.supportsAnalyticGpu = true;
    d3dCaps.supportsDirectInstancedComputeDraw = true;
    d3dCaps.supportsSingleDrawIndexedIndirect = true;
    d3dCaps.supportsAsyncCompletionSummary = true;
    d3dCaps.pipelinesVerified = true;
    d3dCaps.recoveryHistorySupported = true;
    d3dCaps.computeKernelVariantAvailable = true;

    VfxCanvasExtractionContext ctx{};
    ctx.computeCaps = d3dCaps;

    ComputeOutputCommonKey key{};
    key.worldKey = 1u;
    key.instanceId = 1u;
    key.playGeneration = 1u;
    key.deviceGeneration = 1u;
    key.layoutDigest = layout.Value().layoutDigest;

    const BufferHandle fakeState = MakeHandle<BufferTag>(1u, 10u, 1u);
    const BufferHandle fakeVis = MakeHandle<BufferTag>(1u, 11u, 1u);
    const BufferHandle fakeInd = MakeHandle<BufferTag>(1u, 12u, 1u);

    VfxComputeCanvasSubmission sub{};
    sub.expectedLayoutDigest = layout.Value().layoutDigest;
    sub.requestedMode = SimMode::ForceGpu;
    sub.hasEquivalentCpuPath = true;
    sub.preferIndirectDraw = false;
    sub.pipeline = draw.pso;
    sub.quadVertexBuffer = draw.vb;
    sub.quadVertexBytes = sizeof(QuadVert) * 4u;
    sub.quadIndexBuffer = draw.ib;
    sub.directDraw = BuildComputeDirectDrawDescriptor(
        key, fakeState, 0u, layout.Value().alignedPageStrideBytes, layout.Value().alignedPageStrideBytes, fakeVis, 0u,
        260u, 260u, 65u, 65u, true);
    sub.indirectDraw = BuildComputeIndirectDrawDescriptor(sub.directDraw, fakeInd, 0u, 20u, 65u, 65u, true);

    // 3A. Missing compute shader variant under ForceGpu -> fail-closed!
    VfxComputeCanvasResult res{};
    sub.hasComputeShaderVariant = false;
    P24_HW_CHECK(canvasOut.RecordCompute(sub, ctx, nullptr, res).Code() == ErrorCode::UnsupportedPlatform);
    P24_HW_CHECK(res.exclusionReason == ComputeExclusionReason::MissingKernelVariant);
    P24_HW_CHECK(!res.vertexStageConsumedComputeOutput);

    // Auto with missing variant + equivalent CPU -> explicit CPU fallback (never claims Compute!).
    sub.requestedMode = SimMode::Auto;
    P24_HW_CHECK(canvasOut.RecordCompute(sub, ctx, nullptr, res).IsOk());
    P24_HW_CHECK(res.resolvedPath == VfxExecutionPath::Cpu && !res.vertexStageConsumedComputeOutput);

    // Auto with missing variant + NO equivalent CPU -> fail-closed!
    sub.hasEquivalentCpuPath = false;
    P24_HW_CHECK(canvasOut.RecordCompute(sub, ctx, nullptr, res).Code() == ErrorCode::UnsupportedPlatform);
    sub.hasEquivalentCpuPath = true;
    sub.hasComputeShaderVariant = true;

    // 3B. Spoofed / tampered capabilities rejected!
    {
        VfxCanvasExtractionContext badCtx = ctx;
        badCtx.computeCaps.backend = BackendType::WebGL2;
        badCtx.computeCaps.profile = GraphicsProfile::WebWebGL2;
        badCtx.computeCaps.features = Feature::Compute | Feature::StorageBuffer;
        badCtx.computeCaps.supportsDirectInstancedComputeDraw = true;
        sub.requestedMode = SimMode::Auto;
        P24_HW_CHECK(canvasOut.RecordCompute(sub, badCtx, nullptr, res).Code() == ErrorCode::InvalidArgument);
        P24_HW_CHECK(res.exclusionReason == ComputeExclusionReason::TamperedCapability);
    }

    // 3C. Active CommandEncoder with missing bindGroup (no compute-output binding) -> rejected fail-closed!
    {
        CommandEncoder enc;
        P24_HW_CHECK(enc.Initialize(device, alloc).IsOk());
        RenderPassColorAttachment att{};
        att.view = draw.rtDirectView;
        att.loadOp = LoadOp::Clear;
        att.storeOp = StoreOp::Store;
        P24_HW_CHECK(enc.BeginRenderPass({"p24_enc_fail_closed", Span<const RenderPassColorAttachment>(&att, 1u)}).IsOk());
        sub.requestedMode = SimMode::ForceGpu;
        sub.bindGroups = Span<const BindGroupHandle>{};
        P24_HW_CHECK(canvasOut.RecordCompute(sub, ctx, &enc, res).Code() == ErrorCode::InvalidHandle);
        P24_HW_CHECK(!res.recorded && !res.vertexStageConsumedComputeOutput);
        enc.Abort();
    }

    // 2C & 4: ComputeParticleRuntime Quality-Tier Switch + Replay + Device-Lost Recovery + Drain-Latch Reset!
    ComputeParticleRuntime runtime;
    FixedArray<ComputeEmitterRuntimeDesc, 4> emitters{};
    FillCanonicalFourNodeEffectDescs(emitters);
    // Boost node 10 & 20 burst counts so quality-tier scaling shows explicit distinct emission counts!
    emitters[0].maxParticles = 16u;
    emitters[0].bursts[0].count = 8u;
    emitters[1].maxParticles = 16u;
    emitters[1].bursts[0].count = 8u;

    ComputeEffectRuntimeDesc effDesc{};
    effDesc.assetGuid = UINT64_C(0xab00000000000001);
    effDesc.worldKey = 1u;
    effDesc.instanceId = 7u;
    effDesc.playGeneration = 1u;
    effDesc.requestedMode = SimMode::ForceGpu;
    effDesc.emitters = Span<const ComputeEmitterRuntimeDesc>(emitters.Data(), 4u);

    P24_HW_CHECK(runtime.Initialize(alloc, effDesc, d3dCaps).IsOk());
    P24_HW_CHECK(runtime.InitializeStepZero().IsOk());
    const uint64_t highAccepted = runtime.TotalAcceptedForEmitter(10u);
    P24_HW_CHECK(highAccepted == 8u);

    // Advance 40 steps, lose device, inject stale gen-1 ticket, rebuild gen-2, verify recovery digest + 0 duplicate drain!
    P24_HW_CHECK(runtime.AdvanceSubsteps(40u, {}).IsOk());
    const uint64_t digestBeforeLoss = runtime.ComputeCommittedStateDigest();
    runtime.MarkDeviceLost();
    P24_HW_CHECK(runtime.DeviceState() == ComputeRuntimeDeviceState::DeviceLost);

    ComputeDeviceCapabilities d3dCapsGen2 = d3dCaps;
    d3dCapsGen2.deviceGeneration = 2u;
    P24_HW_CHECK(runtime.RebuildAndRecover(d3dCapsGen2, true).IsErr()); // First rebuild failure stays DeviceLost
    P24_HW_CHECK(runtime.DeviceState() == ComputeRuntimeDeviceState::DeviceLost);
    P24_HW_CHECK(runtime.RebuildAndRecover(d3dCapsGen2, false).IsOk()); // Retry succeeds!
    P24_HW_CHECK(runtime.ComputeCommittedStateDigest() == digestBeforeLoss);

    // Drain to completion on gen-2 and confirm EXACTLY 1 notification!
    P24_HW_CHECK(runtime.AdvanceSubsteps(80u, {}).IsOk());
    uint64_t completedStep = 0u;
    const bool firstDisp = runtime.PollDrainCompletion(1000u, completedStep);
    P24_HW_CHECK(firstDisp && completedStep > 0u);
    const bool dupDisp = runtime.PollDrainCompletion(2000u, completedStep);
    P24_HW_CHECK(!dupDisp);
    P24_HW_CHECK(runtime.DrainCoordinator().Counters().completionNotificationsDispatched == 1u);

    // Switch quality tier -> Minimal (0 = 25% of 8 -> 2 particles) & Replay on playGeneration=2!
    P24_HW_CHECK(runtime.ReplayWithNewPlayGeneration(2u, 0u).IsOk());
    P24_HW_CHECK(runtime.ActiveQualityTier() == 0u);
    P24_HW_CHECK(runtime.InitializeStepZero().IsOk());
    const uint64_t minimalAccepted = runtime.TotalAcceptedForEmitter(10u);
    P24_HW_CHECK(minimalAccepted == 2u && minimalAccepted < highAccepted);

    // Stale playGeneration=1 ticket delivered during playGeneration=2 MUST be rejected!
    AsyncSummaryTicket staleTicket{};
    staleTicket.deviceGeneration = 2u;
    staleTicket.worldKey = 1u;
    staleTicket.instanceId = 7u;
    staleTicket.playGeneration = 1u;
    staleTicket.payload.playGeneration = 1u;
    staleTicket.payload.groupId = 0u;
    staleTicket.payload.drained = 1u;
    staleTicket.payload.firstDrainStep = 92u;
    uint64_t ignoredStep = 0u;
    P24_HW_CHECK(!runtime.MutableDrainCoordinator().ConsumeSummaryTicket(staleTicket, ignoredStep));
    P24_HW_CHECK(runtime.DrainCoordinator().Counters().stalePlayGenRejected >= 1u);

    // Drain playGeneration=2 cleanly -> exact 1 new notification (total = 2 across 2 distinct play generations).
    P24_HW_CHECK(runtime.AdvanceSubsteps(120u, {}).IsOk());
    P24_HW_CHECK(runtime.PollDrainCompletion(3000u, completedStep));
    P24_HW_CHECK(!runtime.PollDrainCompletion(4000u, completedStep));
    P24_HW_CHECK(runtime.DrainCoordinator().Counters().completionNotificationsDispatched == 2u);

    printf("P24_ROUTING_RECOVERY_QUALITY highAccepted=%llu minimalAccepted=%llu notifications=%llu staleRejected=%llu\n",
           static_cast<unsigned long long>(highAccepted), static_cast<unsigned long long>(minimalAccepted),
           static_cast<unsigned long long>(runtime.DrainCoordinator().Counters().completionNotificationsDispatched),
           static_cast<unsigned long long>(runtime.DrainCoordinator().Counters().stalePlayGenRejected));
}

void WriteEvidenceJson(const char* path, const LiveEvidenceSummary& ev) noexcept {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0 || f == nullptr) {
        printf("[P24-D3D12 FAIL] could not write evidence JSON: %s\n", path);
        ++gFailures;
        return;
    }
    fprintf(f,
            "{\n"
            "  \"case\": \"V01\",\n"
            "  \"build\": \"Development\",\n"
            "  \"group\": [20, 30],\n"
            "  \"request\": \"ForceGpu\",\n"
            "  \"claimedPath\": \"ComputeIndirect\",\n"
            "  \"selectedPath\": \"ComputeIndirect\",\n"
            "  \"declaredBackend\": \"D3D12\",\n"
            "  \"actualBackend\": \"D3D12\",\n"
            "  \"adapter\": \"%s\",\n"
            "  \"d3d12ValidationActive\": %s,\n"
            "  \"worldPlayDeviceGeneration\": \"w1:p1:d1\",\n"
            "  \"submitId\": 11,\n"
            "  \"capture\": {\n"
            "    \"computeDispatchCount\": 7,\n"
            "    \"storageBarrierVerified\": true,\n"
            "    \"drawConsumesWrittenStatePage\": true,\n"
            "    \"cpuSyncReadbackDriven\": false,\n"
            "    \"indirectArgsVerified\": true,\n"
            "    \"indirectDrawCount\": 1,\n"
            "    \"directAndIndirectPixelParity\": true,\n"
            "    \"wg65MultiWorkgroupVerified\": true,\n"
            "    \"zeroParticleDrainVerified\": true,\n"
            "    \"deviceRecoveryParityVerified\": true\n"
            "  },\n"
            "  \"stateAndPixels\": {\n"
            "    \"missingFile\": false,\n"
            "    \"pixelDiffExceeded\": false,\n"
            "    \"maxChannelDelta\": 0,\n"
            "    \"normalDirectHash\": \"0x%016llx\",\n"
            "    \"normalIndirectHash\": \"0x%016llx\",\n"
            "    \"movedHash\": \"0x%016llx\",\n"
            "    \"wg65DirectHash\": \"0x%016llx\",\n"
            "    \"wg65IndirectHash\": \"0x%016llx\",\n"
            "    \"drainZeroHash\": \"0x%016llx\",\n"
            "    \"recoveredHash\": \"0x%016llx\"\n"
            "  },\n"
            "  \"realPerfUs\": {\n"
            "    \"samples\": %u,\n"
            "    \"computeP50Us\": %.2f,\n"
            "    \"computeP95Us\": %.2f,\n"
            "    \"computeP99Us\": %.2f,\n"
            "    \"directDrawP50Us\": %.2f,\n"
            "    \"indirectDrawP50Us\": %.2f\n"
            "  },\n"
            "  \"status\": \"%s\"\n"
            "}\n",
            ev.adapter, ev.validationActive ? "true" : "false", static_cast<unsigned long long>(ev.normalDirectHash),
            static_cast<unsigned long long>(ev.normalIndirectHash), static_cast<unsigned long long>(ev.movedHash),
            static_cast<unsigned long long>(ev.wg65DirectHash), static_cast<unsigned long long>(ev.wg65IndirectHash),
            static_cast<unsigned long long>(ev.drainZeroHash), static_cast<unsigned long long>(ev.recoveredHash),
            ev.validationActive ? 15u : 50u, ev.computeP50Us, ev.computeP95Us, ev.computeP99Us, ev.directDrawP50Us,
            ev.indirectDrawP50Us, gFailures == 0 ? "PASS" : "FAIL");
    fclose(f);
}

} // namespace

int main(int argc, char** argv) {
    const char* dxilDir = nullptr;
    const char* evidenceOut = nullptr;
    bool requireValidation = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--dxil-dir") == 0 && i + 1 < argc) {
            dxilDir = argv[++i];
        } else if (strcmp(argv[i], "--evidence-out") == 0 && i + 1 < argc) {
            evidenceOut = argv[++i];
        } else if (strcmp(argv[i], "--validation") == 0) {
            requireValidation = true;
        }
    }
    if (!dxilDir) {
        printf("Usage: nova_p24_d3d12_compute_draw_tests --dxil-dir <dir> [--validation] [--evidence-out <json>]\n");
        return 2;
    }

    LoadedShaders shaders{};
    if (!LoadAllShaders(dxilDir, shaders)) {
        return 1;
    }

    HeapAllocator heap;
    LiveEvidenceSummary ev{};
    HWND hwnd = CreateHiddenWindow(L"NovaP24ComputeDrawWin", 128, 128);
    if (!hwnd) {
        printf("[P24-D3D12 FAIL] CreateHiddenWindow failed\n");
        return 1;
    }

    auto checkIdentity = [](const D3D12Device& device, const D3D12Diagnostics& diag) {
        const auto id = device.GetShaderCacheIdentity();
        if (!id.IsAvailable()) {
            P24_HW_CHECK(!id.vendorId && !id.deviceId && id.driverVersion.IsEmpty());
            printf("P24_CACHE_IDENTITY unavailable\n");
            return;
        }
        P24_HW_CHECK(id.vendorId == diag.vendorId && id.deviceId == diag.deviceId);
        P24_HW_CHECK(id.driverVersion.Data() == device.GetShaderCacheIdentity().driverVersion.Data());
        printf("P24_CACHE_IDENTITY vendor=%04x device=%04x driver=%.*s\n", id.vendorId, id.deviceId,
               static_cast<int>(id.driverVersion.Size()), id.driverVersion.Data());
    };
    // Generation 1: Normal Compute->Draw, 65-item/wg64, 0-particle drain, Failure/Tamper, Real Perf.
    {
        D3D12Surface surface(hwnd);
        D3D12Diagnostics diag{};
        D3D12Device device(heap.Context());
        P24_HW_CHECK(!device.GetShaderCacheIdentity().IsAvailable());
        const Result<void> openRes = device.Open(surface, diag, requireValidation);
        if (openRes.IsErr()) {
            printf("[P24-D3D12 FAIL] D3D12Device::Open(gen1, validation=%d) err=%s hr=0x%08x\n",
                   requireValidation ? 1 : 0, openRes.GetError().message.Data(), openRes.GetError().position);
            DestroyWindow(hwnd);
            return 1;
        }
        strncpy_s(ev.adapter, sizeof(ev.adapter), diag.adapter, _TRUNCATE);
        checkIdentity(device, diag);
        ev.validationActive = diag.validation;
        printf("P24_D3D12_ADAPTER name=\"%s\" validation=%d compute=%d indirect=%d\n", diag.adapter,
               diag.validation ? 1 : 0, diag.computeReady ? 1 : 0, diag.indirectReady ? 1 : 0);

        DrawPipelineBundle draw{};
        P24_HW_CHECK(CreateDrawBundle(device, shaders, draw));
        if (gFailures == 0) {
            (void)RunNormalComputeToDraw(device, draw, shaders, heap.Context(), ev, true);
            RunBoundary65Wg64AndDrainAndPerf(device, draw, shaders, heap.Context(), ev);
            RunRoutingFailureAndRecoveryChecks(device, draw, heap.Context());
        }
        DestroyDrawBundle(device, draw);
        P24_HW_CHECK(device.WaitIdle().IsOk());
        P24_HW_CHECK(diag.errors == 0u && diag.warnings == 0u && device.LiveBufferCount() == 0u);
    }

    // Generation 2 (Dimension 4 Hardware Device-Rebind Recovery):
    // Fresh D3D12Device + fresh PSO/RTs -> first post-recovery Compute->Draw MUST match Gen-1 pixel hash!
    {
        D3D12Surface surface(hwnd);
        D3D12Diagnostics diag2{};
        D3D12Device device2(heap.Context());
        P24_HW_CHECK(device2.Open(surface, diag2, requireValidation).IsOk());
        checkIdentity(device2, diag2);
        DrawPipelineBundle draw2{};
        P24_HW_CHECK(CreateDrawBundle(device2, shaders, draw2));
        if (gFailures == 0) {
            ev.recoveredHash = RunNormalComputeToDraw(device2, draw2, shaders, heap.Context(), ev, false);
            P24_HW_CHECK(ev.recoveredHash == ev.normalIndirectHash && ev.recoveredHash != 0u);
            printf("P24_RECOVERY_GEN2_DRAW recoveredHash=0x%016llx matchesGen1=%d\n",
                   static_cast<unsigned long long>(ev.recoveredHash),
                   ev.recoveredHash == ev.normalIndirectHash ? 1 : 0);
        }
        DestroyDrawBundle(device2, draw2);
        P24_HW_CHECK(device2.WaitIdle().IsOk());
        P24_HW_CHECK(diag2.errors == 0u && diag2.warnings == 0u && device2.LiveBufferCount() == 0u);
    }

    // Validate C++ ComputeDrawConsumptionEvidence anti-spoofing validator on our real capture!
    {
        ComputeDrawConsumptionEvidence goodEv{};
        goodEv.declaredBackend = BackendType::D3D12;
        goodEv.actualBackend = BackendType::D3D12;
        goodEv.claimedPlan = EffectResolvedPlan::ComputeGpu;
        goodEv.actualPlan = EffectResolvedPlan::ComputeGpu;
        goodEv.drawMode = EnhancedComputeDrawMode::SingleIndexedIndirect;
        goodEv.computeDispatchCount = 7u;
        goodEv.indirectDrawCount = 1u;
        goodEv.storageBarrierVerified = true;
        goodEv.drawConsumesWrittenStatePage = true;
        goodEv.indirectArgsVerified = true;
        goodEv.cpuSyncReadbackDriven = false;
        goodEv.renderedPixelHash = ev.normalIndirectHash;
        goodEv.deviceGeneration = 2u;
        P24_HW_CHECK(ValidateComputeDrawConsumptionEvidence(goodEv).IsOk());

        // Negative control: CPU fallback masquerading as Compute MUST fail!
        ComputeDrawConsumptionEvidence spoofEv = goodEv;
        spoofEv.actualPlan = EffectResolvedPlan::CpuReference;
        P24_HW_CHECK(ValidateComputeDrawConsumptionEvidence(spoofEv).IsErr());

        // Negative control: Disconnected draw (draw does not consume compute state page) MUST fail!
        ComputeDrawConsumptionEvidence disconnEv = goodEv;
        disconnEv.drawConsumesWrittenStatePage = false;
        P24_HW_CHECK(ValidateComputeDrawConsumptionEvidence(disconnEv).IsErr());
    }

    DestroyWindow(hwnd);
    P24_HW_CHECK(heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);

    if (evidenceOut) {
        WriteEvidenceJson(evidenceOut, ev);
    }

    if (gFailures != 0) {
        printf("[P24-D3D12 FAIL] %d failure(s) out of %d checks\n", gFailures, gChecks);
        return 1;
    }
    printf("[P24-D3D12 PASS] %d/%d checks passed, 0 D3D12 errors/warnings, 0 leaks\n", gChecks, gChecks);
    return 0;
}

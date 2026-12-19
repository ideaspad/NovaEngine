#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "compute/compute_types.hpp"
#include "d3d12_device.hpp"
#include "hash/hash.hpp"
#include "test_harness.hpp"
#include "windows_device.hpp"

// Export Microsoft DirectX 12 Agility SDK 1.614.1 symbols ONLY when the build
// actually stages D3D12Core.dll + d3d12SDKLayers.dll in .\D3D12\ beside this
// executable; clean builds without Agility SDK run on Windows inbox D3D12Core.dll.
#if defined(NOVA_P18_USE_AGILITY_SDK) && NOVA_P18_USE_AGILITY_SDK
extern "C" {
__declspec(dllexport) extern const UINT D3D12SDKVersion = 614u;
__declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}
#endif

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::compute;
using namespace nova::rhi::test;

struct DxilBlob {
    u8 bytes[65536]{};
    size_t size = 0;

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
        printf("FAIL LoadDxilFile open failed: %s\n", fullPath);
        return false;
    }
    const size_t readCount = fread(out.bytes, 1u, sizeof(out.bytes), f);
    const bool eof = (feof(f) != 0);
    fclose(f);
    if (!eof || readCount < 36u || memcmp(out.bytes, "DXBC", 4u) != 0) {
        printf("FAIL LoadDxilFile invalid DXIL: %s (bytes=%zu)\n", fullPath, readCount);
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
    return CreateWindowExW(0, className, L"NovaP18D3D12Hw", WS_OVERLAPPEDWINDOW, 0, 0, rect.right - rect.left,
                           rect.bottom - rect.top, nullptr, nullptr, wc.hInstance, nullptr);
}

void ResizeHiddenTestWindow(HWND hwnd, int width, int height) noexcept {
    RECT rect{0, 0, width, height};
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos(hwnd, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// ---- Test 1 & 2: Live RTX 3060 Ti 65-item / wg64 sentinel dispatch + Direct vs Single Indirect GPU pixel parity ----
void RunTest65SentinelAndIndirectParity(TestContext& ctx, D3D12Device& device, AllocatorContext alloc,
                                        const char* dxilDir) noexcept {
    DxilBlob csWrite65{}, csEmitInd{}, vsDraw{}, psDraw{};
    NOVA_CHECK(ctx, LoadDxilFile(dxilDir, "p18_cs_write_65_items.dxil", csWrite65));
    NOVA_CHECK(ctx, LoadDxilFile(dxilDir, "p18_cs_emit_indirect_args.dxil", csEmitInd));
    NOVA_CHECK(ctx, LoadDxilFile(dxilDir, "p18_vs_draw.dxil", vsDraw));
    NOVA_CHECK(ctx, LoadDxilFile(dxilDir, "p18_ps_draw.dxil", psDraw));

    static constexpr u32 kLeadSentinels = 64u;  // 256 bytes (aligned!)
    static constexpr u32 kItemCount = 65u;      // 260 bytes (items 0..64)
    static constexpr u32 kTrailSentinels = 80u; // covers all 63 inactive threads of wg1 + 17 extra guards
    static constexpr u32 kTotalWords = kLeadSentinels + kItemCount + kTrailSentinels;
    static constexpr u32 kLeadSentinelVal = 0xDEADBEEFu;
    static constexpr u32 kTrailSentinelVal = 0xCAFEBABEu;

    u32 initWords[kTotalWords]{};
    for (u32 i = 0; i < kLeadSentinels; ++i) {
        initWords[i] = kLeadSentinelVal;
    }
    for (u32 i = 0; i < kTrailSentinels; ++i) {
        initWords[kLeadSentinels + kItemCount + i] = kTrailSentinelVal;
    }

    const u64 guardedBytes = static_cast<u64>(kTotalWords) * sizeof(u32);
    const u64 dataOffset = static_cast<u64>(kLeadSentinels) * sizeof(u32); // 256 B
    const u64 dataSize = static_cast<u64>(kItemCount) * sizeof(u32);       // 260 B

    struct DispatchParamsGpu {
        u32 logicalItemCount;
        u32 indexCount;
        u32 maxVisibleCapacity;
        u32 reserved;
    };
    const DispatchParamsGpu params{kItemCount, 6u, 128u, 0u};

    auto paramsBufRes = device.CreateBuffer({"p18_params", BufferUsage::Uniform | BufferUsage::CopyDst,
                                             MemoryType::CPUToGPU, 256u});
    auto stateBufRes = device.CreateBuffer(
            {"p18_state", BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly,
             guardedBytes});
    auto visBufRes = device.CreateBuffer(
            {"p18_vis", BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly,
             guardedBytes});
    auto indBufRes = device.CreateBuffer(
            {"p18_ind", BufferUsage::Storage | BufferUsage::Indirect | BufferUsage::CopySrc | BufferUsage::CopyDst,
             MemoryType::GPUOnly, 256u});
    NOVA_CHECK(ctx, paramsBufRes.IsOk() && stateBufRes.IsOk() && visBufRes.IsOk() && indBufRes.IsOk());
    if (paramsBufRes.IsErr() || stateBufRes.IsErr() || visBufRes.IsErr() || indBufRes.IsErr()) {
        return;
    }

    const BufferHandle paramsBuf = paramsBufRes.Value();
    const BufferHandle stateBuf = stateBufRes.Value();
    const BufferHandle visBuf = visBufRes.Value();
    const BufferHandle indBuf = indBufRes.Value();

    NOVA_CHECK(ctx, device.WriteBuffer(paramsBuf, 0u,
                                       Span<const u8>(reinterpret_cast<const u8*>(&params), sizeof(params)))
                            .IsOk());
    NOVA_CHECK(ctx, device.WriteBuffer(stateBuf, 0u,
                                       Span<const u8>(reinterpret_cast<const u8*>(initWords), sizeof(initWords)))
                            .IsOk());
    NOVA_CHECK(ctx, device.WriteBuffer(visBuf, 0u,
                                       Span<const u8>(reinterpret_cast<const u8*>(initWords), sizeof(initWords)))
                            .IsOk());

    // Pass 1: 65-item dispatch with workgroup size 64 -> CeilDiv(65, 64) = 2 workgroups (128 real GPU threads!).
    D3D12ComputeBinding pass0Bindings[3]{};
    pass0Bindings[0] = {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, paramsBuf, 0u, 256u, 0u};
    pass0Bindings[1] = {D3D12ComputeBinding::Kind::StructuredUav, 0u, 0u, stateBuf, dataOffset, dataSize, 4u};
    pass0Bindings[2] = {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, visBuf, dataOffset, dataSize, 4u};

    // Pass 2: Emit 20-byte DrawIndexedIndirectArgs on GPU after UAV barrier.
    D3D12ComputeBinding pass1Bindings[2]{};
    pass1Bindings[0] = {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, paramsBuf, 0u, 256u, 0u};
    pass1Bindings[1] = {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, indBuf, 0u, 20u, 4u};

    D3D12ComputePassDesc passes[2]{};
    passes[0].dxilBytecode = csWrite65.AsSpan();
    passes[0].bindings = Span<const D3D12ComputeBinding>(pass0Bindings, 3u);
    passes[0].groupCountX = CeilDivU32(kItemCount, 64u); // 2 workgroups = 128 GPU threads
    passes[0].groupCountY = 1u;
    passes[0].groupCountZ = 1u;
    passes[0].emitUavBarriersAfter = true;

    passes[1].dxilBytecode = csEmitInd.AsSpan();
    passes[1].bindings = Span<const D3D12ComputeBinding>(pass1Bindings, 2u);
    passes[1].groupCountX = 1u;
    passes[1].groupCountY = 1u;
    passes[1].groupCountZ = 1u;
    passes[1].emitUavBarriersAfter = true;

    const Result<void> execRes = device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(passes, 2u));
    if (execRes.IsErr()) {
        printf("FAIL ExecuteComputePasses(65) err=%s hr=0x%08x\n", execRes.GetError().message.Data(),
               execRes.GetError().position);
    }
    NOVA_CHECK(ctx, execRes.IsOk());

    // Read back ENTIRE guarded buffers from physical GPU VRAM!
    u32 gpuState[kTotalWords]{};
    u32 gpuVis[kTotalWords]{};
    DrawIndexedIndirectArgs gpuIndArgs{};
    NOVA_CHECK(ctx, device.ReadbackBuffer(stateBuf, 0u,
                                          Span<u8>(reinterpret_cast<u8*>(gpuState), sizeof(gpuState)))
                            .IsOk());
    NOVA_CHECK(ctx, device.ReadbackBuffer(visBuf, 0u, Span<u8>(reinterpret_cast<u8*>(gpuVis), sizeof(gpuVis))).IsOk());
    NOVA_CHECK(ctx, device.ReadbackBuffer(indBuf, 0u,
                                          Span<u8>(reinterpret_cast<u8*>(&gpuIndArgs), sizeof(gpuIndArgs)))
                            .IsOk());

    // Verify all 64 leading sentinels, all 65 elements (including element 64 = 6507!), and all 80 trailing sentinels!
    bool leadOk = true;
    for (u32 i = 0; i < kLeadSentinels; ++i) {
        if (gpuState[i] != kLeadSentinelVal || gpuVis[i] != kLeadSentinelVal) {
            leadOk = false;
            break;
        }
    }
    bool itemsOk = true;
    for (u32 i = 0; i < kItemCount; ++i) {
        const u32 expected = (i + 1u) * 100u + 7u;
        if (gpuState[kLeadSentinels + i] != expected || gpuVis[kLeadSentinels + i] != i) {
            printf("FAIL GPU item[%u] state=%u (exp %u) vis=%u\n", i, gpuState[kLeadSentinels + i], expected,
                   gpuVis[kLeadSentinels + i]);
            itemsOk = false;
            break;
        }
    }
    bool trailOk = true;
    for (u32 i = 0; i < kTrailSentinels; ++i) {
        if (gpuState[kLeadSentinels + kItemCount + i] != kTrailSentinelVal ||
            gpuVis[kLeadSentinels + kItemCount + i] != kTrailSentinelVal) {
            trailOk = false;
            break;
        }
    }
    NOVA_CHECK(ctx, leadOk);
    NOVA_CHECK(ctx, itemsOk);
    NOVA_CHECK(ctx, trailOk);
    NOVA_CHECK(ctx, gpuState[kLeadSentinels + 64u] == 6507u);
    NOVA_CHECK(ctx, gpuIndArgs.indexCount == 6u && gpuIndArgs.instanceCount == 65u && gpuIndArgs.firstIndex == 0u &&
                            gpuIndArgs.baseVertex == 0 && gpuIndArgs.firstInstance == 0u);
    printf("GPU_65_READBACK item0=%u item63=%u item64=%u lead=0x%08x trail=0x%08x ind=(%u,%u,%u,%d,%u)\n",
           gpuState[kLeadSentinels + 0u], gpuState[kLeadSentinels + 63u], gpuState[kLeadSentinels + 64u], gpuState[0u],
           gpuState[kLeadSentinels + kItemCount], gpuIndArgs.indexCount, gpuIndArgs.instanceCount,
           gpuIndArgs.firstIndex, gpuIndArgs.baseVertex, gpuIndArgs.firstInstance);

    // ---- Test 2: Live GPU Direct DrawIndexedInstanced vs Single ExecuteIndirect Pixel Parity ----
    ShaderModuleDesc vsDesc{};
    vsDesc.stage = ShaderStage::Vertex;
    vsDesc.entryPoint = StringView("vertexMain");
    vsDesc.source = vsDraw.AsView();
    ShaderModuleDesc psDesc{};
    psDesc.stage = ShaderStage::Fragment;
    psDesc.entryPoint = StringView("fragmentMain");
    psDesc.source = psDraw.AsView();
    auto vsMod = device.CreateShaderModule(vsDesc);
    auto psMod = device.CreateShaderModule(psDesc);
    NOVA_CHECK(ctx, vsMod.IsOk() && psMod.IsOk());

    const BindingLayoutEntry gfxEntries[2] = {
        {0u, BindingType::ReadOnlyStorageBuffer, ShaderStage::Vertex, 1u},
        {1u, BindingType::ReadOnlyStorageBuffer, ShaderStage::Vertex, 1u},
    };
    auto bgl = device.CreateBindGroupLayout({"p18_gfx_srv", 0u, Span<const BindingLayoutEntry>(gfxEntries, 2u)});
    NOVA_CHECK(ctx, bgl.IsOk());
    const BindGroupLayoutHandle bglArr[1] = {bgl.Value()};
    auto pl = device.CreatePipelineLayout({"p18_gfx_pl", Span<const BindGroupLayoutHandle>(bglArr, 1u)});
    NOVA_CHECK(ctx, pl.IsOk());

    struct QuadVert {
        float x;
        float y;
    };
    const QuadVert verts[4] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}};
    const u16 indices[6] = {0u, 1u, 2u, 2u, 1u, 3u};
    auto vbRes = device.CreateBuffer({"p18_vb", BufferUsage::Vertex | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                      sizeof(verts)});
    auto ibRes = device.CreateBuffer({"p18_ib", BufferUsage::Index | BufferUsage::CopyDst, MemoryType::CPUToGPU,
                                      sizeof(indices)});
    NOVA_CHECK(ctx, vbRes.IsOk() && ibRes.IsOk());
    NOVA_CHECK(ctx, device.WriteBuffer(vbRes.Value(), 0u,
                                       Span<const u8>(reinterpret_cast<const u8*>(verts), sizeof(verts)))
                            .IsOk());
    NOVA_CHECK(ctx, device.WriteBuffer(ibRes.Value(), 0u,
                                       Span<const u8>(reinterpret_cast<const u8*>(indices), sizeof(indices)))
                            .IsOk());

    const VertexBufferLayout vbLayout{0u, sizeof(QuadVert), false};
    const VertexAttribute vAttr{0u, 0u, VertexFormat::Float32x2, 0u};
    const ColorTargetState colorTarget{Format::RGBA8Unorm};
    RenderPipelineDesc rpDesc{};
    rpDesc.label = StringView("p18_draw_pso");
    rpDesc.layout = pl.Value();
    rpDesc.vertexShader = vsMod.Value();
    rpDesc.fragmentShader = psMod.Value();
    rpDesc.vertexLayout = {Span<const VertexBufferLayout>(&vbLayout, 1u), Span<const VertexAttribute>(&vAttr, 1u)};
    rpDesc.primitive.cullMode = CullMode::None;
    rpDesc.colorTargets = Span<const ColorTargetState>(&colorTarget, 1u);
    auto psoRes = device.CreateRenderPipeline(rpDesc);
    if (psoRes.IsErr()) {
        printf("FAIL CreateRenderPipeline err=%s hr=0x%08x\n", psoRes.GetError().message.Data(),
               psoRes.GetError().position);
    }
    NOVA_CHECK(ctx, psoRes.IsOk());

    TextureDesc rtDesc{};
    rtDesc.format = Format::RGBA8Unorm;
    rtDesc.extent = {64u, 64u, 1u};
    rtDesc.mipLevels = 1u;
    rtDesc.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
    auto rtDirectRes = device.CreateTexture(rtDesc);
    auto rtIndirectRes = device.CreateTexture(rtDesc);
    NOVA_CHECK(ctx, rtDirectRes.IsOk() && rtIndirectRes.IsOk());
    auto rtDirectView = device.CreateTextureView(rtDirectRes.Value(), {});
    auto rtIndirectView = device.CreateTextureView(rtIndirectRes.Value(), {});
    NOVA_CHECK(ctx, rtDirectView.IsOk() && rtIndirectView.IsOk());

    D3D12ComputeBinding gfxSrvs[2]{};
    gfxSrvs[0] = {D3D12ComputeBinding::Kind::StructuredSrv, 0u, 0u, stateBuf, dataOffset, dataSize, 4u};
    gfxSrvs[1] = {D3D12ComputeBinding::Kind::StructuredSrv, 1u, 0u, visBuf, dataOffset, dataSize, 4u};

    D3D12IndirectDrawDesc drawDirect{};
    drawDirect.pipeline = psoRes.Value();
    drawDirect.colorTarget = rtDirectView.Value();
    drawDirect.targetWidth = 64u;
    drawDirect.targetHeight = 64u;
    drawDirect.vertexBuffer = vbRes.Value();
    drawDirect.vertexStride = sizeof(QuadVert);
    drawDirect.indexBuffer = ibRes.Value();
    drawDirect.indexFormat = IndexFormat::Uint16;
    drawDirect.graphicsBindings = Span<const D3D12ComputeBinding>(gfxSrvs, 2u);
    drawDirect.useDirectDrawInstead = true;
    drawDirect.directIndexCount = 6u;
    drawDirect.directInstanceCount = kItemCount;

    D3D12IndirectDrawDesc drawIndirect = drawDirect;
    drawIndirect.colorTarget = rtIndirectView.Value();
    drawIndirect.indirectBuffer = indBuf;
    drawIndirect.indirectOffset = 0u;
    drawIndirect.useDirectDrawInstead = false;

    NOVA_CHECK(ctx, device.ExecuteSingleIndirectOrDirectDraw(drawDirect).IsOk());
    NOVA_CHECK(ctx, device.ExecuteSingleIndirectOrDirectDraw(drawIndirect).IsOk());

    static constexpr size_t kRgbaBytes = 64u * 64u * 4u;
    Array<u8> pixelsDirect(alloc);
    Array<u8> pixelsIndirect(alloc);
    NOVA_CHECK(ctx, pixelsDirect.Reserve(kRgbaBytes) && pixelsIndirect.Reserve(kRgbaBytes));
    for (size_t i = 0; i < kRgbaBytes; ++i) {
        (void)pixelsDirect.TryPushBack(0u);
        (void)pixelsIndirect.TryPushBack(0u);
    }
    NOVA_CHECK(ctx, device.Readback(rtDirectRes.Value(), Span<u8>(pixelsDirect.Data(), kRgbaBytes)).IsOk());
    NOVA_CHECK(ctx, device.Readback(rtIndirectRes.Value(), Span<u8>(pixelsIndirect.Data(), kRgbaBytes)).IsOk());

    // Exact pixel verification:
    // Instance 64 sits at grid (col=0, row=4) -> pixels x=0..3, y=16..19; value 6507 = 0x196B -> R=0x6B(107), G=0x19(25).
    const size_t tile64Off = (17u * 64u + 1u) * 4u;
    const size_t emptyTileOff = (17u * 64u + 5u) * 4u; // grid (col=1, row=4) = instance 65 -> MUST be black (0,0,0,255)!
    NOVA_CHECK(ctx, pixelsDirect[tile64Off + 0u] == 107u && pixelsDirect[tile64Off + 1u] == 25u);
    NOVA_CHECK(ctx, pixelsDirect[emptyTileOff + 0u] == 0u && pixelsDirect[emptyTileOff + 1u] == 0u &&
                            pixelsDirect[emptyTileOff + 2u] == 0u);
    NOVA_CHECK(ctx, memcmp(pixelsDirect.Data(), pixelsIndirect.Data(), kRgbaBytes) == 0);

    const u64 directHash = Hash64(pixelsDirect.Data(), kRgbaBytes, 0u);
    const u64 indirectHash = Hash64(pixelsIndirect.Data(), kRgbaBytes, 0u);
    NOVA_CHECK(ctx, directHash == indirectHash && directHash != 0u);
    printf("GPU_DRAW_PARITY directHash=0x%016llx indirectHash=0x%016llx tile64=(%u,%u,%u,%u) empty=(%u,%u,%u,%u)\n",
           static_cast<unsigned long long>(directHash), static_cast<unsigned long long>(indirectHash),
           pixelsIndirect[tile64Off + 0u], pixelsIndirect[tile64Off + 1u], pixelsIndirect[tile64Off + 2u],
           pixelsIndirect[tile64Off + 3u], pixelsIndirect[emptyTileOff + 0u], pixelsIndirect[emptyTileOff + 1u],
           pixelsIndirect[emptyTileOff + 2u], pixelsIndirect[emptyTileOff + 3u]);

    // Cleanup all D3D12 resources cleanly.
    (void)device.WaitIdle();
    (void)device.DestroyTextureView(rtDirectView.Value());
    (void)device.DestroyTextureView(rtIndirectView.Value());
    (void)device.DestroyTexture(rtDirectRes.Value());
    (void)device.DestroyTexture(rtIndirectRes.Value());
    (void)device.DestroyRenderPipeline(psoRes.Value());
    (void)device.DestroyPipelineLayout(pl.Value());
    (void)device.DestroyBindGroupLayout(bgl.Value());
    (void)device.DestroyShaderModule(vsMod.Value());
    (void)device.DestroyShaderModule(psMod.Value());
    (void)device.DestroyBuffer(vbRes.Value());
    (void)device.DestroyBuffer(ibRes.Value());
    (void)device.DestroyBuffer(paramsBuf);
    (void)device.DestroyBuffer(stateBuf);
    (void)device.DestroyBuffer(visBuf);
    (void)device.DestroyBuffer(indBuf);
}

// ---- Test 3: Live RTX 3060 Ti execution of @p19-vfx-compute's REAL DXIL cs_6_0 compaction (1010 cap-4 + 3 -> 0,2,4,5) ----
void RunTestP19CompactionOnGpu(TestContext& ctx, D3D12Device& device, const char* dxilDir) noexcept {
    DxilBlob csScan{}, csCompact{}, csEmit{}, csIndirect{};
    NOVA_CHECK(ctx, LoadDxilFile(dxilDir, "p19_cs_prefix_scan_local.dxil", csScan));
    NOVA_CHECK(ctx, LoadDxilFile(dxilDir, "p19_cs_stable_compact.dxil", csCompact));
    NOVA_CHECK(ctx, LoadDxilFile(dxilDir, "p19_cs_normal_emit.dxil", csEmit));
    NOVA_CHECK(ctx, LoadDxilFile(dxilDir, "p19_cs_write_indirect_args.dxil", csIndirect));

    // Exact SimUniforms (80 B) layout from engine/vfx/compute/shaders/particle_compute_kernels.slang (#210).
    struct SimUniformsGpu {
        u32 capacity;
        u32 substepLow;
        u32 substepHigh;
        u32 workgroupSize;
        float stepDt;
        float drag;
        float speedLimit;
        u32 flags;
        float gravityX;
        float gravityY;
        float viewportMinX;
        float viewportMinY;
        float viewportMaxX;
        float viewportMaxY;
        u32 emitterId;
        u32 playGeneration;
        u32 spawnRequestCount;
        u32 pad0;
        u32 pad1;
        u32 pad2;
    };
    static_assert(sizeof(SimUniformsGpu) == 80u, "SimUniformsGpu must match P19 80B contract");

    SimUniformsGpu uSim{};
    uSim.capacity = 4u;
    uSim.substepLow = 11u;
    uSim.substepHigh = 0u;
    uSim.workgroupSize = 64u;
    uSim.stepDt = 1.0f / 120.0f;
    uSim.emitterId = 20u;
    uSim.playGeneration = 1u;
    uSim.spawnRequestCount = 3u;

    // Base SoA page for cap=4: 64 + 60 * 4 = 304 bytes.
    // Header: [0:aliveCount=4, 4:capacity=4, 8:nextBirthSeqLo=4, 12:nextBirthSeqHi=0, ...]
    // BirthSeq column at 64 + 24*cap = 160: 4 entries x 8B (u64 LE) = [0, 1, 2, 3]
    // BirthStep column at 64 + 52*cap = 272: 4 entries x 8B (u64 LE) = [1, 2, 3, 4]
    static constexpr u32 kCap = 4u;
    static constexpr u32 kPageBytes = 64u + 60u * kCap; // 304 B
    static constexpr u32 kBirthSeqOff = 64u + 24u * kCap;
    static constexpr u32 kBirthStepOff = 64u + 52u * kCap;

    u8 readPageInit[kPageBytes]{};
    auto writeU32 = [](u8* base, u32 off, u32 v) { memcpy(base + off, &v, sizeof(u32)); };
    auto readU32 = [](const u8* base, u32 off) -> u32 {
        u32 v = 0;
        memcpy(&v, base + off, sizeof(u32));
        return v;
    };
    writeU32(readPageInit, 0u, 4u);  // aliveCount = 4
    writeU32(readPageInit, 4u, 4u);  // capacity = 4
    writeU32(readPageInit, 8u, 4u);  // nextBirthSeqLow = 4
    writeU32(readPageInit, 12u, 0u); // nextBirthSeqHigh = 0
    writeU32(readPageInit, 32u, 1u); // layoutRevision = 1
    for (u32 i = 0; i < kCap; ++i) {
        writeU32(readPageInit, kBirthSeqOff + i * 8u, i);        // birthSeq = 0,1,2,3
        writeU32(readPageInit, kBirthStepOff + i * 8u, i + 1u);  // birthStep = 1,2,3,4
    }

    const u32 aliveFlagsInit[4] = {1u, 0u, 1u, 0u}; // canonical 1010!
    u8 spawnReqsInit[3u * 64u]{};                   // 3 spawn requests x 64B each
    for (u32 s = 0; s < 3u; ++s) {
        const float px = static_cast<float>(100u + s * 10u);
        const float py = static_cast<float>(200u + s * 10u);
        memcpy(spawnReqsInit + s * 64u + 0u, &px, sizeof(float));
        memcpy(spawnReqsInit + s * 64u + 4u, &py, sizeof(float));
    }

    auto makeBuf = [&](const char* name, BufferUsage usage, u64 size) -> BufferHandle {
        auto r = device.CreateBuffer({name, usage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly,
                                      size});
        NOVA_CHECK(ctx, r.IsOk());
        return r.IsOk() ? r.Value() : BufferHandle{};
    };

    const BufferHandle simBuf = makeBuf("p19_uSim", BufferUsage::Uniform, 256u);
    const BufferHandle readPageBuf = makeBuf("p19_bReadPage", BufferUsage::Storage, 512u);
    const BufferHandle writePageBuf = makeBuf("p19_bWritePage", BufferUsage::Storage, 512u);
    const BufferHandle aliveBuf = makeBuf("p19_bAliveFlags", BufferUsage::Storage, 256u);
    const BufferHandle prefixBuf = makeBuf("p19_bPrefixSums", BufferUsage::Storage, 256u);
    const BufferHandle blockBuf = makeBuf("p19_bBlockSums", BufferUsage::Storage, 256u);
    const BufferHandle indBuf = makeBuf("p19_bIndirectArgs", BufferUsage::Storage | BufferUsage::Indirect, 256u);
    const BufferHandle spawnBuf = makeBuf("p19_bSpawnRequests", BufferUsage::Storage, 256u);

    NOVA_CHECK(ctx, device.WriteBuffer(simBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&uSim), sizeof(uSim)))
                            .IsOk());
    NOVA_CHECK(ctx, device.WriteBuffer(readPageBuf, 0u, Span<const u8>(readPageInit, sizeof(readPageInit))).IsOk());
    NOVA_CHECK(ctx, device.WriteBuffer(aliveBuf, 0u,
                                       Span<const u8>(reinterpret_cast<const u8*>(aliveFlagsInit), sizeof(aliveFlagsInit)))
                            .IsOk());
    NOVA_CHECK(ctx, device.WriteBuffer(spawnBuf, 0u, Span<const u8>(spawnReqsInit, sizeof(spawnReqsInit))).IsOk());

    // Pass 1: cs_prefix_scan_local (uses b0, t0, u1, u2, u3)
    D3D12ComputeBinding scanB[5] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, readPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
    };
    // Pass 2: cs_stable_compact (uses b0, t0, u0, u1, u2, u3)
    D3D12ComputeBinding compactB[6] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, readPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writePageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, aliveBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, prefixBuf, 0u, kCap * 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
    };
    // Pass 3: cs_normal_emit (uses b0, t0, t1, u0, u3)
    D3D12ComputeBinding emitB[5] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 0u, 0u, readPageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::RawSrv, 1u, 0u, spawnBuf, 0u, sizeof(spawnReqsInit), 0u},
        {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writePageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
    };
    // Pass 4: cs_write_indirect_args (uses b0, u0, u3, u5)
    D3D12ComputeBinding indB[4] = {
        {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, simBuf, 0u, 256u, 0u},
        {D3D12ComputeBinding::Kind::RawUav, 0u, 0u, writePageBuf, 0u, kPageBytes, 0u},
        {D3D12ComputeBinding::Kind::StructuredUav, 3u, 0u, blockBuf, 0u, 4u, 4u},
        {D3D12ComputeBinding::Kind::StructuredUav, 5u, 0u, indBuf, 0u, 20u, 20u},
    };

    D3D12ComputePassDesc passes[4]{};
    passes[0] = {csScan.AsSpan(), Span<const D3D12ComputeBinding>(scanB, 5u), 1u, 1u, 1u, true};
    passes[1] = {csCompact.AsSpan(), Span<const D3D12ComputeBinding>(compactB, 6u), 1u, 1u, 1u, true};
    passes[2] = {csEmit.AsSpan(), Span<const D3D12ComputeBinding>(emitB, 5u), 1u, 1u, 1u, true};
    passes[3] = {csIndirect.AsSpan(), Span<const D3D12ComputeBinding>(indB, 4u), 1u, 1u, 1u, true};

    const Result<void> execRes = device.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(passes, 4u));
    if (execRes.IsErr()) {
        printf("FAIL ExecuteComputePasses(P19) err=%s hr=0x%08x\n", execRes.GetError().message.Data(),
               execRes.GetError().position);
    }
    NOVA_CHECK(ctx, execRes.IsOk());

    u32 gpuPrefix[4]{};
    u32 gpuBlockSum = 0u;
    u8 gpuWritePage[kPageBytes]{};
    DrawIndexedIndirectArgs gpuInd{};
    NOVA_CHECK(ctx, device.ReadbackBuffer(prefixBuf, 0u, Span<u8>(reinterpret_cast<u8*>(gpuPrefix), sizeof(gpuPrefix)))
                            .IsOk());
    NOVA_CHECK(ctx, device.ReadbackBuffer(blockBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&gpuBlockSum), sizeof(u32)))
                            .IsOk());
    NOVA_CHECK(ctx, device.ReadbackBuffer(writePageBuf, 0u, Span<u8>(gpuWritePage, sizeof(gpuWritePage))).IsOk());
    NOVA_CHECK(ctx, device.ReadbackBuffer(indBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&gpuInd), sizeof(gpuInd))).IsOk());

    // Exact P19 canonical assertions (1010 cap-4 + 3 -> prefix=[0,1,1,2], blockSum=2, birthSeq=[0,2,4,5], drop=1, next=6)!
    NOVA_CHECK(ctx, gpuPrefix[0] == 0u && gpuPrefix[1] == 1u && gpuPrefix[2] == 1u && gpuPrefix[3] == 2u);
    NOVA_CHECK(ctx, gpuBlockSum == 2u);

    const u32 outAlive = readU32(gpuWritePage, 0u);
    const u32 outCap = readU32(gpuWritePage, 4u);
    const u32 outNextSeq = readU32(gpuWritePage, 8u);
    const u32 outDropped = readU32(gpuWritePage, 16u);
    const u32 outSubstep = readU32(gpuWritePage, 24u);
    const u32 bSeq0 = readU32(gpuWritePage, kBirthSeqOff + 0u * 8u);
    const u32 bSeq1 = readU32(gpuWritePage, kBirthSeqOff + 1u * 8u);
    const u32 bSeq2 = readU32(gpuWritePage, kBirthSeqOff + 2u * 8u);
    const u32 bSeq3 = readU32(gpuWritePage, kBirthSeqOff + 3u * 8u);
    const u32 bStep2 = readU32(gpuWritePage, kBirthStepOff + 2u * 8u);
    const u32 bStep3 = readU32(gpuWritePage, kBirthStepOff + 3u * 8u);

    NOVA_CHECK(ctx, outAlive == 4u && outCap == 4u && outNextSeq == 6u && outDropped == 1u && outSubstep == 11u);
    NOVA_CHECK(ctx, bSeq0 == 0u && bSeq1 == 2u && bSeq2 == 4u && bSeq3 == 5u);
    NOVA_CHECK(ctx, bStep2 == 11u && bStep3 == 11u);
    NOVA_CHECK(ctx, gpuInd.indexCount == 6u && gpuInd.instanceCount == 2u && gpuInd.firstIndex == 0u &&
                            gpuInd.baseVertex == 0 && gpuInd.firstInstance == 0u);

    printf("GPU_P19_COMPACTION prefix=[%u,%u,%u,%u] blockSum=%u alive=%u nextSeq=%u dropped=%u birthSeq=[%u,%u,%u,%u] "
           "spawnStep=[%u,%u] ind=(%u,%u)\n",
           gpuPrefix[0], gpuPrefix[1], gpuPrefix[2], gpuPrefix[3], gpuBlockSum, outAlive, outNextSeq, outDropped,
           bSeq0, bSeq1, bSeq2, bSeq3, bStep2, bStep3, gpuInd.indexCount, gpuInd.instanceCount);

    (void)device.WaitIdle();
    (void)device.DestroyBuffer(simBuf);
    (void)device.DestroyBuffer(readPageBuf);
    (void)device.DestroyBuffer(writePageBuf);
    (void)device.DestroyBuffer(aliveBuf);
    (void)device.DestroyBuffer(prefixBuf);
    (void)device.DestroyBuffer(blockBuf);
    (void)device.DestroyBuffer(indBuf);
    (void)device.DestroyBuffer(spawnBuf);
}

// ---- Test 4: Live Windows D3D12 Shell Smoke Test (shells/windows_dx12/windows_device.cpp) ----
void RunTestWindowsDx12ShellSmoke(TestContext& ctx, AllocatorContext alloc, bool validation) noexcept {
    HWND hwnd = CreateHiddenTestWindow(L"NovaP18ShellSmokeWin", 128, 128);
    NOVA_CHECK(ctx, hwnd != nullptr);
    if (!hwnd) {
        return;
    }
    nova::windows::Graphics gfx(hwnd, alloc, GraphicsProfile::WindowsD3D12, validation);
    const Result<void> openRes = gfx.Open();
    if (openRes.IsErr()) {
        printf("FAIL windows::Graphics::Open err=%s code=%u\n", openRes.GetError().message.Data(),
               static_cast<u32>(openRes.Code()));
    }
    NOVA_CHECK(ctx, openRes.IsOk());
    if (openRes.IsOk()) {
        auto view1 = gfx.Acquire();
        NOVA_CHECK(ctx, view1.IsOk());
        if (view1.IsOk()) {
            CommandEncoder enc;
            NOVA_CHECK(ctx, enc.Initialize(*gfx.Device(), alloc).IsOk());
            RenderPassColorAttachment att{};
            att.view = view1.Value();
            att.loadOp = LoadOp::Clear;
            att.storeOp = StoreOp::Store;
            att.clearValue = {0.1f, 0.2f, 0.3f, 1.0f};
            NOVA_CHECK(ctx, enc.BeginRenderPass({"shell_smoke_1", Span<const RenderPassColorAttachment>(&att, 1u)})
                                    .IsOk());
            NOVA_CHECK(ctx, enc.EndRenderPass().IsOk());
            auto cb = enc.Finish();
            NOVA_CHECK(ctx, cb.IsOk());
            auto tok = gfx.Device()->Submit(cb.Value());
            NOVA_CHECK(ctx, tok.IsOk());
            if (tok.IsOk()) {
                NOVA_CHECK(ctx, gfx.Present(tok.Value()).IsOk());
            }
        }
        // Resize HWND + swapchain & present a second frame.
        ResizeHiddenTestWindow(hwnd, 256, 192);
        NOVA_CHECK(ctx, gfx.Resize(256u, 192u).IsOk());
        auto view2 = gfx.Acquire();
        NOVA_CHECK(ctx, view2.IsOk());
        if (view2.IsOk()) {
            CommandEncoder enc;
            NOVA_CHECK(ctx, enc.Initialize(*gfx.Device(), alloc).IsOk());
            RenderPassColorAttachment att{};
            att.view = view2.Value();
            att.loadOp = LoadOp::Clear;
            att.storeOp = StoreOp::Store;
            att.clearValue = {0.2f, 0.4f, 0.6f, 1.0f};
            NOVA_CHECK(ctx, enc.BeginRenderPass({"shell_smoke_2", Span<const RenderPassColorAttachment>(&att, 1u)})
                                    .IsOk());
            NOVA_CHECK(ctx, enc.EndRenderPass().IsOk());
            auto cb = enc.Finish();
            NOVA_CHECK(ctx, cb.IsOk());
            auto tok = gfx.Device()->Submit(cb.Value());
            NOVA_CHECK(ctx, tok.IsOk());
            if (tok.IsOk()) {
                NOVA_CHECK(ctx, gfx.Present(tok.Value()).IsOk());
            }
        }
        const D3D12Diagnostics& d = gfx.Diagnostics();
        NOVA_CHECK(ctx, d.presents == 2u && d.errors == 0u && d.warnings == 0u);
        NOVA_CHECK(ctx, d.computeReady && d.indirectReady);
        printf("GPU_SHELL_SMOKE adapter=\"%s\" presents=%u errors=%u warnings=%u validation=%d compute=%d indirect=%d\n",
               d.adapter, d.presents, d.errors, d.warnings, d.validation ? 1 : 0, d.computeReady ? 1 : 0,
               d.indirectReady ? 1 : 0);
        gfx.Close();
    }
    DestroyWindow(hwnd);
}

} // namespace

int main(int argc, char** argv) {
    const char* dxilDir = nullptr;
    bool requireValidation = false;
    bool probeValidation = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--dxil-dir") == 0 && i + 1 < argc) {
            dxilDir = argv[++i];
        } else if (strcmp(argv[i], "--validation") == 0) {
            requireValidation = true;
        } else if (strcmp(argv[i], "--probe-validation") == 0) {
            probeValidation = true;
        }
    }
    if (!dxilDir) {
        printf("Usage: nova_p18_d3d12_hw_tests --dxil-dir <dir> [--validation | --probe-validation]\n");
        return 2;
    }

    TestContext ctx{};
    TestAllocator alloc;
    HWND hwnd = CreateHiddenTestWindow(L"NovaP18D3D12ComputeWin", 128, 128);
    if (!hwnd) {
        printf("FAIL CreateHiddenTestWindow\n");
        return 1;
    }

    bool activeValidation = requireValidation;
    if (probeValidation && !requireValidation) {
        D3D12Surface probeSurface(hwnd);
        D3D12Diagnostics probeDiag{};
        D3D12Device probeDevice(alloc.Context());
        const Result<void> probeRes = probeDevice.Open(probeSurface, probeDiag, true);
        if (probeRes.IsOk()) {
            activeValidation = true;
            printf("GPU_VALIDATION_PROBE active=1 hr=0x00000000 reason=\"enabled_debug_layer_gbv_dred\"\n");
        } else {
            activeValidation = false;
            ctx.BeginCase("P18.D3D12Hw.ValidationFailClosed");
            NOVA_CHECK(ctx, probeRes.Code() == ErrorCode::UnsupportedPlatform);
            NOVA_CHECK(ctx, probeRes.GetError().position == 0x887A002Du);
            ctx.EndCase();
            printf("GPU_VALIDATION_PROBE active=0 hr=0x%08x reason=\"missing_os_graphics_tools\"\n",
                   probeRes.GetError().position);
        }
    }

    {
        D3D12Surface surface(hwnd);
        D3D12Diagnostics diag{};
        D3D12Device device(alloc.Context());
        const Result<void> openRes = device.Open(surface, diag, activeValidation);
        if (openRes.IsErr()) {
            printf("FAIL D3D12Device::Open(validation=%d) err=%s code=%u hr=0x%08x\n", activeValidation ? 1 : 0,
                   openRes.GetError().message.Data(), static_cast<u32>(openRes.Code()), openRes.GetError().position);
            DestroyWindow(hwnd);
            return 1;
        }
        char corePath[512]{};
        if (HMODULE hCore = GetModuleHandleA("D3D12Core.dll")) {
            GetModuleFileNameA(hCore, corePath, static_cast<DWORD>(sizeof(corePath)));
        }
        char layersPath[512]{};
        if (HMODULE hLayers = GetModuleHandleA("d3d12SDKLayers.dll")) {
            GetModuleFileNameA(hLayers, layersPath, static_cast<DWORD>(sizeof(layersPath)));
        }
        printf("GPU_D3D12CORE path=\"%s\"\n", corePath[0] ? corePath : "inbox");
        printf("GPU_D3D12SDKLAYERS path=\"%s\"\n", layersPath[0] ? layersPath : "not_loaded");
        printf("GPU_ADAPTER name=\"%s\" vendor=0x%04x device=0x%04x vramMB=%llu tier=%u validation=%d compute=%d indirect=%d\n",
               diag.adapter, diag.vendorId, diag.deviceId,
               static_cast<unsigned long long>(diag.dedicatedVideoMemory / (1024ull * 1024ull)), diag.bindingTier,
               diag.validation ? 1 : 0, diag.computeReady ? 1 : 0, diag.indirectReady ? 1 : 0);

        ctx.BeginCase("P18.D3D12Hw.65SentinelAndDirectVsIndirectParity");
        NOVA_CHECK(ctx, HasFeature(device.GetFeatures(), Feature::Compute));
        NOVA_CHECK(ctx, HasFeature(device.GetFeatures(), Feature::StorageBuffer));
        NOVA_CHECK(ctx, device.GetLimits().supportsDrawIndexedIndirect);
        NOVA_CHECK(ctx, device.GetLimits().isLiveHardwareReport);
        NOVA_CHECK(ctx, diag.validation == activeValidation);
        RunTest65SentinelAndIndirectParity(ctx, device, alloc.Context(), dxilDir);
        ctx.EndCase();

        ctx.BeginCase("P18.D3D12Hw.P19Compaction1010Cap4Plus3");
        RunTestP19CompactionOnGpu(ctx, device, dxilDir);
        ctx.EndCase();

        ctx.BeginCase("P18.D3D12Hw.DiagnosticsZeroErrors");
        NOVA_CHECK(ctx, device.WaitIdle().IsOk());
        NOVA_CHECK(ctx, diag.errors == 0u && diag.warnings == 0u);
        NOVA_CHECK(ctx, diag.fenceWaits > 0u);
        printf("GPU_DIAG_FINAL errors=%u warnings=%u fenceWaits=%llu liveBuffers=%zu\n", diag.errors, diag.warnings,
               static_cast<unsigned long long>(diag.fenceWaits), device.LiveBufferCount());
        ctx.EndCase();
    }
    DestroyWindow(hwnd);

    ctx.BeginCase("P18.D3D12Hw.WindowsDx12ShellSmoke");
    RunTestWindowsDx12ShellSmoke(ctx, alloc.Context(), activeValidation);
    ctx.EndCase();

    ctx.BeginCase("P18.D3D12Hw.ZeroLeaks");
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u && alloc.ActiveBytes() == 0u);
    ctx.EndCase();

    printf("P18 D3D12 HW summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures), static_cast<unsigned long long>(ctx.failedCases));
    return ctx.failures == 0u ? 0 : 1;
}

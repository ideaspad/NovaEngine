#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "compute/compute_types.hpp"
#include "d3d12_device.hpp"
#include "hash/hash.hpp"
#include "memory/allocator.hpp"
#include "memory/capacity.hpp"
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
    static constexpr size_t kMaxBytes = 65536u;
    u8 bytes[kMaxBytes]{};
    size_t size = 0u;

    [[nodiscard]] Span<const u8> AsSpan() const noexcept { return Span<const u8>(bytes, size); }
    [[nodiscard]] StringView AsView() const noexcept {
        return StringView(reinterpret_cast<const char*>(bytes), size);
    }
};

[[nodiscard]] bool LoadDxilFile(const char* dir, const char* filename, DxilBlob& out) noexcept {
    out.size = 0u;
    if (dir == nullptr || dir[0] == '\0' || filename == nullptr || filename[0] == '\0') {
        printf("FAIL LoadDxilFile invalid path arguments\n");
        return false;
    }
    char fullPath[512]{};
    const int n = snprintf(fullPath, sizeof(fullPath), "%s\\%s", dir, filename);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(fullPath)) {
        printf("FAIL LoadDxilFile path too long: %s\n", filename);
        return false;
    }
    FILE* f = nullptr;
    if (fopen_s(&f, fullPath, "rb") != 0 || f == nullptr) {
        printf("FAIL LoadDxilFile open failed: %s\n", fullPath);
        return false;
    }
    const size_t readCount = fread(out.bytes, 1u, sizeof(out.bytes), f);
    const bool readErr = (ferror(f) != 0);
    const bool atEof = (feof(f) != 0) || (fgetc(f) == EOF && ferror(f) == 0);
    fclose(f);
    if (readErr || !atEof || readCount < 36u || memcmp(out.bytes, "DXBC", 4u) != 0) {
        printf("FAIL LoadDxilFile invalid DXIL: %s (bytes=%zu eof=%d err=%d)\n", fullPath, readCount, atEof ? 1 : 0,
               readErr ? 1 : 0);
        return false;
    }
    out.size = readCount;
    return true;
}

class HiddenWindowGuard {
public:
    HiddenWindowGuard(const wchar_t* className, int width, int height) noexcept
        : m_instance(GetModuleHandleW(nullptr)), m_className(className) {
        if (m_className == nullptr || m_className[0] == L'\0' || width <= 0 || height <= 0) {
            return;
        }
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = m_instance;
        wc.lpszClassName = m_className;
        if (RegisterClassW(&wc) != 0u) {
            m_registered = true;
        } else if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return;
        }
        RECT rect{0, 0, width, height};
        if (!AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE)) {
            Cleanup();
            return;
        }
        m_hwnd = CreateWindowExW(0, m_className, L"NovaP18D3D12Hw", WS_OVERLAPPEDWINDOW, 0, 0,
                                 rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, m_instance,
                                 nullptr);
        if (m_hwnd == nullptr) {
            Cleanup();
        }
    }

    ~HiddenWindowGuard() noexcept { Cleanup(); }

    HiddenWindowGuard(const HiddenWindowGuard&) = delete;
    HiddenWindowGuard& operator=(const HiddenWindowGuard&) = delete;

    [[nodiscard]] HWND Handle() const noexcept { return m_hwnd; }

    void Resize(int width, int height) const noexcept {
        if (m_hwnd == nullptr || width <= 0 || height <= 0) {
            return;
        }
        RECT rect{0, 0, width, height};
        if (AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE)) {
            SetWindowPos(m_hwnd, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    void Cleanup() noexcept {
        if (m_hwnd != nullptr) {
            DestroyWindow(m_hwnd);
            m_hwnd = nullptr;
        }
        if (m_registered && m_className != nullptr) {
            UnregisterClassW(m_className, m_instance);
            m_registered = false;
        }
    }

private:
    HINSTANCE m_instance = nullptr;
    const wchar_t* m_className = nullptr;
    HWND m_hwnd = nullptr;
    bool m_registered = false;
};

[[nodiscard]] bool AllocateZeroedBytes(Array<u8>& arr, size_t count) noexcept {
    if (!arr.Reserve(count)) {
        return false;
    }
    for (size_t i = 0u; i < count; ++i) {
        if (!arr.TryPushBack(0u)) {
            return false;
        }
    }
    return arr.Size() == count;
}

void CheckZeroLiveRhiResources(TestContext& ctx, const D3D12Device& device) noexcept {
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
    NOVA_CHECK(ctx, device.PendingDeferredCount() == 0u);
}

void CheckCleanPostTeardownDiagnostics(TestContext& ctx, const D3D12Diagnostics& diag, bool expectValidation) noexcept {
    NOVA_CHECK(ctx, diag.errors == 0u);
    NOVA_CHECK(ctx, diag.warnings == 0u);
    NOVA_CHECK(ctx, diag.liveLeaks == 0u);
    NOVA_CHECK(ctx, diag.suppressedMessages == 0u);
    NOVA_CHECK(ctx, diag.allocations == 0u);
    NOVA_CHECK(ctx, diag.memoryBlocks == 0u);
    NOVA_CHECK(ctx, diag.computePsoCacheEntries == 0u);
    NOVA_CHECK(ctx, diag.computeRootSigCacheEntries == 0u);
    NOVA_CHECK(ctx, diag.removedReason == 0);
    NOVA_CHECK(ctx, !diag.dredCaptured);
    NOVA_CHECK(ctx, diag.dredBreadcrumbs == 0u);
    NOVA_CHECK(ctx, diag.dredNodeCount == 0u);
    NOVA_CHECK(ctx, diag.faultAddress == 0u);
    NOVA_CHECK(ctx, !expectValidation || (diag.validation && diag.liveAuditComplete));
}

// ---- Test 1 & 2: Live RTX 3060 Ti 65-item / wg64 sentinel dispatch + Direct vs Single Indirect GPU pixel parity ----
void RunTest65SentinelAndIndirectParity(TestContext& ctx, D3D12Device& device, AllocatorContext alloc,
                                        const char* dxilDir) noexcept {
    DxilBlob csWrite65{}, csEmitInd{}, vsDraw{}, psDraw{};
    const bool loadedAll = LoadDxilFile(dxilDir, "p18_cs_write_65_items.dxil", csWrite65) &&
                           LoadDxilFile(dxilDir, "p18_cs_emit_indirect_args.dxil", csEmitInd) &&
                           LoadDxilFile(dxilDir, "p18_vs_draw.dxil", vsDraw) &&
                           LoadDxilFile(dxilDir, "p18_ps_draw.dxil", psDraw);
    NOVA_CHECK(ctx, loadedAll);
    if (!loadedAll) {
        return;
    }

    static constexpr u32 kLeadSentinels = 64u;  // 256 bytes (aligned!)
    static constexpr u32 kItemCount = 65u;      // 260 bytes (items 0..64)
    static constexpr u32 kTrailSentinels = 80u; // covers all 63 inactive threads of wg1 + 17 extra guards
    static constexpr u32 kTotalWords = kLeadSentinels + kItemCount + kTrailSentinels;
    static constexpr u32 kLeadSentinelVal = 0xDEADBEEFu;
    static constexpr u32 kTrailSentinelVal = 0xCAFEBABEu;
    static_assert(kTotalWords == 209u, "guarded word count mismatch");
    static_assert(static_cast<u64>(kLeadSentinels) * sizeof(u32) == 256ull, "lead sentinels must be 256B aligned");

    u32 initWords[kTotalWords]{};
    for (u32 i = 0u; i < kLeadSentinels; ++i) {
        initWords[i] = kLeadSentinelVal;
    }
    for (u32 i = 0u; i < kTrailSentinels; ++i) {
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
    static_assert(sizeof(DispatchParamsGpu) == 16u, "DispatchParamsGpu layout mismatch");
    const DispatchParamsGpu params{kItemCount, 6u, 128u, 0u};

    struct ResourcesGuard {
        D3D12Device& dev;
        BufferHandle paramsBuf{};
        BufferHandle stateBuf{};
        BufferHandle visBuf{};
        BufferHandle indBuf{};
        BufferHandle vb{};
        BufferHandle ib{};
        ShaderModuleHandle vsMod{};
        ShaderModuleHandle psMod{};
        BindGroupLayoutHandle bgl{};
        PipelineLayoutHandle pl{};
        RenderPipelineHandle pso{};
        TextureHandle rtDirect{};
        TextureHandle rtIndirect{};
        TextureViewHandle rtDirectView{};
        TextureViewHandle rtIndirectView{};
        bool released = false;

        ~ResourcesGuard() noexcept {
            if (!released) {
                Release(nullptr);
            }
        }

        void Release(TestContext* checkCtx) noexcept {
            released = true;
            if (!dev.IsLost()) {
                const Result<void> waitRes = dev.WaitIdle();
                if (checkCtx != nullptr) {
                    NOVA_CHECK(*checkCtx, waitRes.IsOk());
                }
            }
            auto destroyView = [&](TextureViewHandle& h) noexcept {
                if (h.IsValid()) {
                    const Result<void> r = dev.DestroyTextureView(h);
                    if (checkCtx != nullptr) {
                        NOVA_CHECK(*checkCtx, r.IsOk());
                    }
                    h = {};
                }
            };
            auto destroyTex = [&](TextureHandle& h) noexcept {
                if (h.IsValid()) {
                    const Result<void> r = dev.DestroyTexture(h);
                    if (checkCtx != nullptr) {
                        NOVA_CHECK(*checkCtx, r.IsOk());
                    }
                    h = {};
                }
            };
            auto destroyBuf = [&](BufferHandle& h) noexcept {
                if (h.IsValid()) {
                    const Result<void> r = dev.DestroyBuffer(h);
                    if (checkCtx != nullptr) {
                        NOVA_CHECK(*checkCtx, r.IsOk());
                    }
                    h = {};
                }
            };

            destroyView(rtDirectView);
            destroyView(rtIndirectView);
            destroyTex(rtDirect);
            destroyTex(rtIndirect);
            if (pso.IsValid()) {
                const Result<void> r = dev.DestroyRenderPipeline(pso);
                if (checkCtx != nullptr) {
                    NOVA_CHECK(*checkCtx, r.IsOk());
                }
                pso = {};
            }
            if (pl.IsValid()) {
                const Result<void> r = dev.DestroyPipelineLayout(pl);
                if (checkCtx != nullptr) {
                    NOVA_CHECK(*checkCtx, r.IsOk());
                }
                pl = {};
            }
            if (bgl.IsValid()) {
                const Result<void> r = dev.DestroyBindGroupLayout(bgl);
                if (checkCtx != nullptr) {
                    NOVA_CHECK(*checkCtx, r.IsOk());
                }
                bgl = {};
            }
            if (vsMod.IsValid()) {
                const Result<void> r = dev.DestroyShaderModule(vsMod);
                if (checkCtx != nullptr) {
                    NOVA_CHECK(*checkCtx, r.IsOk());
                }
                vsMod = {};
            }
            if (psMod.IsValid()) {
                const Result<void> r = dev.DestroyShaderModule(psMod);
                if (checkCtx != nullptr) {
                    NOVA_CHECK(*checkCtx, r.IsOk());
                }
                psMod = {};
            }
            destroyBuf(vb);
            destroyBuf(ib);
            destroyBuf(paramsBuf);
            destroyBuf(stateBuf);
            destroyBuf(visBuf);
            destroyBuf(indBuf);

            if (!dev.IsLost()) {
                const Result<void> postWait = dev.WaitIdle();
                if (checkCtx != nullptr) {
                    NOVA_CHECK(*checkCtx, postWait.IsOk());
                }
            }
            dev.Poll();
            dev.CollectGarbage();
        }
    };

    ResourcesGuard res{device};

    auto paramsBufRes = device.CreateBuffer(
            {"p18_params", BufferUsage::Uniform | BufferUsage::CopyDst, MemoryType::CPUToGPU, 256u});
    if (paramsBufRes.IsOk()) {
        res.paramsBuf = paramsBufRes.Value();
    }
    auto stateBufRes = device.CreateBuffer(
            {"p18_state", BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly,
             guardedBytes});
    if (stateBufRes.IsOk()) {
        res.stateBuf = stateBufRes.Value();
    }
    auto visBufRes = device.CreateBuffer(
            {"p18_vis", BufferUsage::Storage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly,
             guardedBytes});
    if (visBufRes.IsOk()) {
        res.visBuf = visBufRes.Value();
    }
    auto indBufRes = device.CreateBuffer(
            {"p18_ind", BufferUsage::Storage | BufferUsage::Indirect | BufferUsage::CopySrc | BufferUsage::CopyDst,
             MemoryType::GPUOnly, 256u});
    if (indBufRes.IsOk()) {
        res.indBuf = indBufRes.Value();
    }
    NOVA_CHECK(ctx, res.paramsBuf.IsValid() && res.stateBuf.IsValid() && res.visBuf.IsValid() && res.indBuf.IsValid());
    if (!res.paramsBuf.IsValid() || !res.stateBuf.IsValid() || !res.visBuf.IsValid() || !res.indBuf.IsValid()) {
        return;
    }

    NOVA_CHECK(ctx, device.WriteBuffer(res.paramsBuf, 0u,
                                       Span<const u8>(reinterpret_cast<const u8*>(&params), sizeof(params)))
                            .IsOk());
    NOVA_CHECK(ctx, device.WriteBuffer(res.stateBuf, 0u,
                                       Span<const u8>(reinterpret_cast<const u8*>(initWords), sizeof(initWords)))
                            .IsOk());
    NOVA_CHECK(ctx, device.WriteBuffer(res.visBuf, 0u,
                                       Span<const u8>(reinterpret_cast<const u8*>(initWords), sizeof(initWords)))
                            .IsOk());

    // Pass 1: 65-item dispatch with workgroup size 64 -> CeilDiv(65, 64) = 2 workgroups (128 real GPU threads!).
    D3D12ComputeBinding pass0Bindings[3]{};
    pass0Bindings[0] = {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, res.paramsBuf, 0u, 256u, 0u};
    pass0Bindings[1] = {D3D12ComputeBinding::Kind::StructuredUav, 0u, 0u, res.stateBuf, dataOffset, dataSize, 4u};
    pass0Bindings[2] = {D3D12ComputeBinding::Kind::StructuredUav, 1u, 0u, res.visBuf, dataOffset, dataSize, 4u};

    // Pass 2: Emit 20-byte DrawIndexedIndirectArgs on GPU after UAV barrier.
    D3D12ComputeBinding pass1Bindings[2]{};
    pass1Bindings[0] = {D3D12ComputeBinding::Kind::Cbv, 0u, 0u, res.paramsBuf, 0u, 256u, 0u};
    pass1Bindings[1] = {D3D12ComputeBinding::Kind::StructuredUav, 2u, 0u, res.indBuf, 0u, 20u, 4u};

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
    if (execRes.IsErr()) {
        return;
    }

    // Read back ENTIRE guarded buffers from physical GPU VRAM!
    u32 gpuState[kTotalWords]{};
    u32 gpuVis[kTotalWords]{};
    DrawIndexedIndirectArgs gpuIndArgs{};
    const bool rbOk =
            device.ReadbackBuffer(res.stateBuf, 0u, Span<u8>(reinterpret_cast<u8*>(gpuState), sizeof(gpuState)))
                    .IsOk() &&
            device.ReadbackBuffer(res.visBuf, 0u, Span<u8>(reinterpret_cast<u8*>(gpuVis), sizeof(gpuVis))).IsOk() &&
            device.ReadbackBuffer(res.indBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&gpuIndArgs), sizeof(gpuIndArgs)))
                    .IsOk();
    NOVA_CHECK(ctx, rbOk);
    if (!rbOk) {
        return;
    }

    // Verify all 64 leading sentinels, all 65 elements (including element 64 = 6507!), and all 80 trailing sentinels!
    bool leadOk = true;
    for (u32 i = 0u; i < kLeadSentinels; ++i) {
        if (gpuState[i] != kLeadSentinelVal || gpuVis[i] != kLeadSentinelVal) {
            leadOk = false;
            break;
        }
    }
    bool itemsOk = true;
    for (u32 i = 0u; i < kItemCount; ++i) {
        const u32 expected = (i + 1u) * 100u + 7u;
        if (gpuState[kLeadSentinels + i] != expected || gpuVis[kLeadSentinels + i] != i) {
            printf("FAIL GPU item[%u] state=%u (exp %u) vis=%u\n", i, gpuState[kLeadSentinels + i], expected,
                   gpuVis[kLeadSentinels + i]);
            itemsOk = false;
            break;
        }
    }
    bool trailOk = true;
    for (u32 i = 0u; i < kTrailSentinels; ++i) {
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
    if (vsMod.IsOk()) {
        res.vsMod = vsMod.Value();
    }
    auto psMod = device.CreateShaderModule(psDesc);
    if (psMod.IsOk()) {
        res.psMod = psMod.Value();
    }
    NOVA_CHECK(ctx, res.vsMod.IsValid() && res.psMod.IsValid());
    if (!res.vsMod.IsValid() || !res.psMod.IsValid()) {
        return;
    }

    const BindingLayoutEntry gfxEntries[2] = {
        {0u, BindingType::ReadOnlyStorageBuffer, ShaderStage::Vertex, 1u},
        {1u, BindingType::ReadOnlyStorageBuffer, ShaderStage::Vertex, 1u},
    };
    auto bgl = device.CreateBindGroupLayout({"p18_gfx_srv", 0u, Span<const BindingLayoutEntry>(gfxEntries, 2u)});
    if (bgl.IsOk()) {
        res.bgl = bgl.Value();
    }
    NOVA_CHECK(ctx, res.bgl.IsValid());
    if (!res.bgl.IsValid()) {
        return;
    }
    const BindGroupLayoutHandle bglArr[1] = {res.bgl};
    auto pl = device.CreatePipelineLayout({"p18_gfx_pl", Span<const BindGroupLayoutHandle>(bglArr, 1u)});
    if (pl.IsOk()) {
        res.pl = pl.Value();
    }
    NOVA_CHECK(ctx, res.pl.IsValid());
    if (!res.pl.IsValid()) {
        return;
    }

    struct QuadVert {
        float x;
        float y;
    };
    const QuadVert verts[4] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}};
    const u16 indices[6] = {0u, 1u, 2u, 2u, 1u, 3u};
    auto vbRes = device.CreateBuffer(
            {"p18_vb", BufferUsage::Vertex | BufferUsage::CopyDst, MemoryType::CPUToGPU, sizeof(verts)});
    if (vbRes.IsOk()) {
        res.vb = vbRes.Value();
    }
    auto ibRes = device.CreateBuffer(
            {"p18_ib", BufferUsage::Index | BufferUsage::CopyDst, MemoryType::CPUToGPU, sizeof(indices)});
    if (ibRes.IsOk()) {
        res.ib = ibRes.Value();
    }
    NOVA_CHECK(ctx, res.vb.IsValid() && res.ib.IsValid());
    if (!res.vb.IsValid() || !res.ib.IsValid()) {
        return;
    }
    NOVA_CHECK(ctx, device.WriteBuffer(res.vb, 0u,
                                       Span<const u8>(reinterpret_cast<const u8*>(verts), sizeof(verts)))
                            .IsOk());
    NOVA_CHECK(ctx, device.WriteBuffer(res.ib, 0u,
                                       Span<const u8>(reinterpret_cast<const u8*>(indices), sizeof(indices)))
                            .IsOk());

    const VertexBufferLayout vbLayout{0u, sizeof(QuadVert), false};
    const VertexAttribute vAttr{0u, 0u, VertexFormat::Float32x2, 0u};
    const ColorTargetState colorTarget{Format::RGBA8Unorm};
    RenderPipelineDesc rpDesc{};
    rpDesc.label = StringView("p18_draw_pso");
    rpDesc.layout = res.pl;
    rpDesc.vertexShader = res.vsMod;
    rpDesc.fragmentShader = res.psMod;
    rpDesc.vertexLayout = {Span<const VertexBufferLayout>(&vbLayout, 1u), Span<const VertexAttribute>(&vAttr, 1u)};
    rpDesc.primitive.cullMode = CullMode::None;
    rpDesc.colorTargets = Span<const ColorTargetState>(&colorTarget, 1u);
    auto psoRes = device.CreateRenderPipeline(rpDesc);
    if (psoRes.IsOk()) {
        res.pso = psoRes.Value();
    } else {
        printf("FAIL CreateRenderPipeline err=%s hr=0x%08x\n", psoRes.GetError().message.Data(),
               psoRes.GetError().position);
    }
    NOVA_CHECK(ctx, res.pso.IsValid());
    if (!res.pso.IsValid()) {
        return;
    }

    TextureDesc rtDesc{};
    rtDesc.format = Format::RGBA8Unorm;
    rtDesc.extent = {64u, 64u, 1u};
    rtDesc.mipLevels = 1u;
    rtDesc.usage = TextureUsage::ColorAttachment | TextureUsage::CopySrc;
    auto rtDirectRes = device.CreateTexture(rtDesc);
    if (rtDirectRes.IsOk()) {
        res.rtDirect = rtDirectRes.Value();
    }
    auto rtIndirectRes = device.CreateTexture(rtDesc);
    if (rtIndirectRes.IsOk()) {
        res.rtIndirect = rtIndirectRes.Value();
    }
    NOVA_CHECK(ctx, res.rtDirect.IsValid() && res.rtIndirect.IsValid());
    if (!res.rtDirect.IsValid() || !res.rtIndirect.IsValid()) {
        return;
    }
    auto rtDirectViewRes = device.CreateTextureView(res.rtDirect, {});
    if (rtDirectViewRes.IsOk()) {
        res.rtDirectView = rtDirectViewRes.Value();
    }
    auto rtIndirectViewRes = device.CreateTextureView(res.rtIndirect, {});
    if (rtIndirectViewRes.IsOk()) {
        res.rtIndirectView = rtIndirectViewRes.Value();
    }
    NOVA_CHECK(ctx, res.rtDirectView.IsValid() && res.rtIndirectView.IsValid());
    if (!res.rtDirectView.IsValid() || !res.rtIndirectView.IsValid()) {
        return;
    }

    D3D12ComputeBinding gfxSrvs[2]{};
    gfxSrvs[0] = {D3D12ComputeBinding::Kind::StructuredSrv, 0u, 0u, res.stateBuf, dataOffset, dataSize, 4u};
    gfxSrvs[1] = {D3D12ComputeBinding::Kind::StructuredSrv, 1u, 0u, res.visBuf, dataOffset, dataSize, 4u};

    D3D12IndirectDrawDesc drawDirect{};
    drawDirect.pipeline = res.pso;
    drawDirect.colorTarget = res.rtDirectView;
    drawDirect.targetWidth = 64u;
    drawDirect.targetHeight = 64u;
    drawDirect.vertexBuffer = res.vb;
    drawDirect.vertexStride = sizeof(QuadVert);
    drawDirect.indexBuffer = res.ib;
    drawDirect.indexFormat = IndexFormat::Uint16;
    drawDirect.graphicsBindings = Span<const D3D12ComputeBinding>(gfxSrvs, 2u);
    drawDirect.useDirectDrawInstead = true;
    drawDirect.directIndexCount = 6u;
    drawDirect.directInstanceCount = kItemCount;

    D3D12IndirectDrawDesc drawIndirect = drawDirect;
    drawIndirect.colorTarget = res.rtIndirectView;
    drawIndirect.indirectBuffer = res.indBuf;
    drawIndirect.indirectOffset = 0u;
    drawIndirect.useDirectDrawInstead = false;

    const bool drawsOk = device.ExecuteSingleIndirectOrDirectDraw(drawDirect).IsOk() &&
                         device.ExecuteSingleIndirectOrDirectDraw(drawIndirect).IsOk();
    NOVA_CHECK(ctx, drawsOk);
    if (!drawsOk) {
        return;
    }

    static constexpr size_t kRgbaBytes = 64u * 64u * 4u;
    Array<u8> pixelsDirect(alloc);
    Array<u8> pixelsIndirect(alloc);
    const bool allocPixelsOk =
            AllocateZeroedBytes(pixelsDirect, kRgbaBytes) && AllocateZeroedBytes(pixelsIndirect, kRgbaBytes);
    NOVA_CHECK(ctx, allocPixelsOk);
    if (!allocPixelsOk) {
        return;
    }
    const bool readbackPixelsOk =
            device.Readback(res.rtDirect, Span<u8>(pixelsDirect.Data(), kRgbaBytes)).IsOk() &&
            device.Readback(res.rtIndirect, Span<u8>(pixelsIndirect.Data(), kRgbaBytes)).IsOk();
    NOVA_CHECK(ctx, readbackPixelsOk);
    if (!readbackPixelsOk) {
        return;
    }

    // Exact pixel verification:
    // Every rendered instance idx in [0..64] sits at grid (col=idx%16, row=idx/16), 4x4 pixels,
    // and every unrendered cell idx in [65..255] must remain black (0,0,0,255).
    bool allRenderedTilesOk = true;
    for (u32 idx = 0u; idx < kItemCount; ++idx) {
        const u32 col = idx % 16u;
        const u32 row = idx / 16u;
        const size_t px = static_cast<size_t>(col) * 4u + 1u;
        const size_t py = static_cast<size_t>(row) * 4u + 1u;
        const size_t off = (py * 64u + px) * 4u;
        const u32 val = (idx + 1u) * 100u + 7u;
        const u8 expR = static_cast<u8>(val & 0xFFu);
        const u8 expG = static_cast<u8>((val >> 8u) & 0xFFu);
        const u8 expB = static_cast<u8>(((idx * 37u) + 17u) & 0xFFu);
        if (off + 4u > kRgbaBytes || pixelsDirect[off + 0u] != expR || pixelsDirect[off + 1u] != expG ||
            pixelsDirect[off + 2u] != expB || pixelsDirect[off + 3u] != 255u) {
            printf("FAIL GPU tile[%u] got=(%u,%u,%u,%u) exp=(%u,%u,%u,255)\n", idx, pixelsDirect[off + 0u],
                   pixelsDirect[off + 1u], pixelsDirect[off + 2u], pixelsDirect[off + 3u], expR, expG, expB);
            allRenderedTilesOk = false;
            break;
        }
    }
    bool allEmptyTilesOk = true;
    for (u32 idx = kItemCount; idx < 256u; ++idx) {
        const u32 col = idx % 16u;
        const u32 row = idx / 16u;
        const size_t px = static_cast<size_t>(col) * 4u + 1u;
        const size_t py = static_cast<size_t>(row) * 4u + 1u;
        const size_t off = (py * 64u + px) * 4u;
        if (off + 4u > kRgbaBytes || pixelsDirect[off + 0u] != 0u || pixelsDirect[off + 1u] != 0u ||
            pixelsDirect[off + 2u] != 0u || pixelsDirect[off + 3u] != 255u) {
            printf("FAIL GPU emptyTile[%u] got=(%u,%u,%u,%u) exp=(0,0,0,255)\n", idx, pixelsDirect[off + 0u],
                   pixelsDirect[off + 1u], pixelsDirect[off + 2u], pixelsDirect[off + 3u]);
            allEmptyTilesOk = false;
            break;
        }
    }
    NOVA_CHECK(ctx, allRenderedTilesOk);
    NOVA_CHECK(ctx, allEmptyTilesOk);

    // Instance 64 sits at grid (col=0, row=4) -> pixels x=0..3, y=16..19; value 6507 = 0x196B -> R=0x6B(107), G=0x19(25).
    const size_t tile64Off = (17u * 64u + 1u) * 4u;
    const size_t emptyTileOff = (17u * 64u + 5u) * 4u; // grid (col=1, row=4) = instance 65 -> MUST be black (0,0,0,255)!
    NOVA_CHECK(ctx, pixelsDirect[tile64Off + 0u] == 107u && pixelsDirect[tile64Off + 1u] == 25u);
    NOVA_CHECK(ctx, pixelsDirect[emptyTileOff + 0u] == 0u && pixelsDirect[emptyTileOff + 1u] == 0u &&
                            pixelsDirect[emptyTileOff + 2u] == 0u && pixelsDirect[emptyTileOff + 3u] == 255u);
    NOVA_CHECK(ctx, memcmp(pixelsDirect.Data(), pixelsIndirect.Data(), kRgbaBytes) == 0);

    const u64 directHash = Hash64(pixelsDirect.Data(), kRgbaBytes, 0u);
    const u64 indirectHash = Hash64(pixelsIndirect.Data(), kRgbaBytes, 0u);
    NOVA_CHECK(ctx, directHash == indirectHash && directHash != 0u);
    printf("GPU_DRAW_PARITY directHash=0x%016llx indirectHash=0x%016llx tile64=(%u,%u,%u,%u) empty=(%u,%u,%u,%u)\n",
           static_cast<unsigned long long>(directHash), static_cast<unsigned long long>(indirectHash),
           pixelsIndirect[tile64Off + 0u], pixelsIndirect[tile64Off + 1u], pixelsIndirect[tile64Off + 2u],
           pixelsIndirect[tile64Off + 3u], pixelsIndirect[emptyTileOff + 0u], pixelsIndirect[emptyTileOff + 1u],
           pixelsIndirect[emptyTileOff + 2u], pixelsIndirect[emptyTileOff + 3u]);

    // Cleanly release all D3D12 resources and verify zero live RHI handles.
    res.Release(&ctx);
    CheckZeroLiveRhiResources(ctx, device);
}

// ---- Test 3: Live RTX 3060 Ti execution of P19's REAL DXIL cs_6_0 compaction (1010 cap-4 + 3 -> 0,2,4,5) ----
void RunTestP19CompactionOnGpu(TestContext& ctx, D3D12Device& device, const char* dxilDir) noexcept {
    DxilBlob csScan{}, csCompact{}, csEmit{}, csIndirect{};
    const bool loadedAll = LoadDxilFile(dxilDir, "p19_cs_prefix_scan_local.dxil", csScan) &&
                           LoadDxilFile(dxilDir, "p19_cs_stable_compact.dxil", csCompact) &&
                           LoadDxilFile(dxilDir, "p19_cs_normal_emit.dxil", csEmit) &&
                           LoadDxilFile(dxilDir, "p19_cs_write_indirect_args.dxil", csIndirect);
    NOVA_CHECK(ctx, loadedAll);
    if (!loadedAll) {
        return;
    }

    // Exact SimUniforms (80 B) layout from engine/vfx/compute/shaders/particle_compute_kernels.slang.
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
    static_assert(kPageBytes == 304u && kBirthSeqOff == 160u && kBirthStepOff == 272u, "P19 SoA layout mismatch");

    u8 readPageInit[kPageBytes]{};
    auto writeU32 = [](u8* base, u32 off, u32 v) noexcept { memcpy(base + off, &v, sizeof(u32)); };
    auto readU32 = [](const u8* base, u32 off) noexcept -> u32 {
        u32 v = 0u;
        memcpy(&v, base + off, sizeof(u32));
        return v;
    };
    writeU32(readPageInit, 0u, 4u);  // aliveCount = 4
    writeU32(readPageInit, 4u, 4u);  // capacity = 4
    writeU32(readPageInit, 8u, 4u);  // nextBirthSeqLow = 4
    writeU32(readPageInit, 12u, 0u); // nextBirthSeqHigh = 0
    writeU32(readPageInit, 32u, 1u); // layoutRevision = 1
    for (u32 i = 0u; i < kCap; ++i) {
        writeU32(readPageInit, kBirthSeqOff + i * 8u, i);       // birthSeq = 0,1,2,3
        writeU32(readPageInit, kBirthStepOff + i * 8u, i + 1u); // birthStep = 1,2,3,4
    }

    const u32 aliveFlagsInit[4] = {1u, 0u, 1u, 0u}; // canonical 1010!
    u8 spawnReqsInit[3u * 64u]{};                   // 3 spawn requests x 64B each
    for (u32 s = 0u; s < 3u; ++s) {
        const float px = static_cast<float>(100u + s * 10u);
        const float py = static_cast<float>(200u + s * 10u);
        memcpy(spawnReqsInit + s * 64u + 0u, &px, sizeof(float));
        memcpy(spawnReqsInit + s * 64u + 4u, &py, sizeof(float));
    }

    struct BuffersGuard {
        D3D12Device& dev;
        BufferHandle handles[8]{};
        bool released = false;

        ~BuffersGuard() noexcept {
            if (!released) {
                Release(nullptr);
            }
        }

        void Release(TestContext* checkCtx) noexcept {
            released = true;
            if (!dev.IsLost()) {
                const Result<void> w = dev.WaitIdle();
                if (checkCtx != nullptr) {
                    NOVA_CHECK(*checkCtx, w.IsOk());
                }
            }
            for (size_t i = 8u; i > 0u; --i) {
                BufferHandle& h = handles[i - 1u];
                if (h.IsValid()) {
                    const Result<void> r = dev.DestroyBuffer(h);
                    if (checkCtx != nullptr) {
                        NOVA_CHECK(*checkCtx, r.IsOk());
                    }
                    h = {};
                }
            }
            if (!dev.IsLost()) {
                const Result<void> postWait = dev.WaitIdle();
                if (checkCtx != nullptr) {
                    NOVA_CHECK(*checkCtx, postWait.IsOk());
                }
            }
            dev.Poll();
            dev.CollectGarbage();
        }
    };

    BuffersGuard bufs{device};
    auto makeBuf = [&](size_t slot, const char* name, BufferUsage usage, u64 size) noexcept -> BufferHandle {
        auto r = device.CreateBuffer(
                {name, usage | BufferUsage::CopySrc | BufferUsage::CopyDst, MemoryType::GPUOnly, size});
        NOVA_CHECK(ctx, r.IsOk());
        if (r.IsOk()) {
            bufs.handles[slot] = r.Value();
            return r.Value();
        }
        return BufferHandle{};
    };

    const BufferHandle simBuf = makeBuf(0u, "p19_uSim", BufferUsage::Uniform, 256u);
    const BufferHandle readPageBuf = makeBuf(1u, "p19_bReadPage", BufferUsage::Storage, 512u);
    const BufferHandle writePageBuf = makeBuf(2u, "p19_bWritePage", BufferUsage::Storage, 512u);
    const BufferHandle aliveBuf = makeBuf(3u, "p19_bAliveFlags", BufferUsage::Storage, 256u);
    const BufferHandle prefixBuf = makeBuf(4u, "p19_bPrefixSums", BufferUsage::Storage, 256u);
    const BufferHandle blockBuf = makeBuf(5u, "p19_bBlockSums", BufferUsage::Storage, 256u);
    const BufferHandle indBuf = makeBuf(6u, "p19_bIndirectArgs", BufferUsage::Storage | BufferUsage::Indirect, 256u);
    const BufferHandle spawnBuf = makeBuf(7u, "p19_bSpawnRequests", BufferUsage::Storage, 256u);

    if (!simBuf.IsValid() || !readPageBuf.IsValid() || !writePageBuf.IsValid() || !aliveBuf.IsValid() ||
        !prefixBuf.IsValid() || !blockBuf.IsValid() || !indBuf.IsValid() || !spawnBuf.IsValid()) {
        return;
    }

    const bool writesOk =
            device.WriteBuffer(simBuf, 0u, Span<const u8>(reinterpret_cast<const u8*>(&uSim), sizeof(uSim))).IsOk() &&
            device.WriteBuffer(readPageBuf, 0u, Span<const u8>(readPageInit, sizeof(readPageInit))).IsOk() &&
            device.WriteBuffer(aliveBuf, 0u,
                               Span<const u8>(reinterpret_cast<const u8*>(aliveFlagsInit), sizeof(aliveFlagsInit)))
                    .IsOk() &&
            device.WriteBuffer(spawnBuf, 0u, Span<const u8>(spawnReqsInit, sizeof(spawnReqsInit))).IsOk();
    NOVA_CHECK(ctx, writesOk);
    if (!writesOk) {
        return;
    }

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
    if (execRes.IsErr()) {
        return;
    }

    u32 gpuPrefix[4]{};
    u32 gpuBlockSum = 0u;
    u8 gpuWritePage[kPageBytes]{};
    DrawIndexedIndirectArgs gpuInd{};
    const bool rbOk =
            device.ReadbackBuffer(prefixBuf, 0u, Span<u8>(reinterpret_cast<u8*>(gpuPrefix), sizeof(gpuPrefix)))
                    .IsOk() &&
            device.ReadbackBuffer(blockBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&gpuBlockSum), sizeof(u32))).IsOk() &&
            device.ReadbackBuffer(writePageBuf, 0u, Span<u8>(gpuWritePage, sizeof(gpuWritePage))).IsOk() &&
            device.ReadbackBuffer(indBuf, 0u, Span<u8>(reinterpret_cast<u8*>(&gpuInd), sizeof(gpuInd))).IsOk();
    NOVA_CHECK(ctx, rbOk);
    if (!rbOk) {
        return;
    }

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

    bufs.Release(&ctx);
    CheckZeroLiveRhiResources(ctx, device);
}

// ---- Test 4: Partial-Init Rollback & Error Recovery (Device/Shell/Live Resource Rollback, Zero Leaks) ----
void RunTestPartialInitRollback(TestContext& ctx, D3D12Device& liveDevice, bool activeValidation) noexcept {
    // 4a. D3D12Device::Open against a lost (null) surface fails closed with zero leaks.
    {
        TestAllocator localAlloc;
        D3D12Diagnostics localDiag{};
        {
            D3D12Surface nullSurface(nullptr);
            D3D12Device dev(localAlloc.Context());
            const Result<void> openRes = dev.Open(nullSurface, localDiag, activeValidation);
            NOVA_CHECK(ctx, openRes.IsErr());
            NOVA_CHECK(ctx, !dev.IsInitialized());
        }
        NOVA_CHECK(ctx, localAlloc.ActiveBlocks() == 0u && localAlloc.ActiveBytes() == 0u);
        NOVA_CHECK(ctx, localAlloc.InvalidDeallocations() == 0u && localAlloc.CrossContextDeallocations() == 0u);
        NOVA_CHECK(ctx, !localAlloc.HasCounterErrors());
        NOVA_CHECK(ctx, localDiag.errors == 0u && localDiag.warnings == 0u && localDiag.liveLeaks == 0u);
    }

    // 4b. D3D12Device::Open with immediate OOM on DeviceBase construction rolls back cleanly.
    {
        TestAllocator localAlloc;
        localAlloc.FailOnAttempt(1u);
        HiddenWindowGuard win(L"NovaP18RollbackWinA", 64, 64);
        NOVA_CHECK(ctx, win.Handle() != nullptr);
        if (win.Handle() != nullptr) {
            D3D12Diagnostics localDiag{};
            {
                D3D12Surface surface(win.Handle());
                D3D12Device dev(localAlloc.Context());
                const Result<void> openRes = dev.Open(surface, localDiag, activeValidation);
                NOVA_CHECK(ctx, openRes.IsErr());
                NOVA_CHECK(ctx, !dev.IsInitialized());
            }
            NOVA_CHECK(ctx, localAlloc.Failures() >= 1u);
            NOVA_CHECK(ctx, localAlloc.ActiveBlocks() == 0u && localAlloc.ActiveBytes() == 0u);
            NOVA_CHECK(ctx, localAlloc.InvalidDeallocations() == 0u && localAlloc.CrossContextDeallocations() == 0u);
            NOVA_CHECK(ctx, !localAlloc.HasCounterErrors());
            NOVA_CHECK(ctx, localDiag.errors == 0u && localDiag.warnings == 0u && localDiag.liveLeaks == 0u);
        }
    }

    // 4c. D3D12Device::Open with OOM right at Impl allocation rolls back cleanly with OutOfMemory.
    {
        TestAllocator localAlloc;
        HiddenWindowGuard win(L"NovaP18RollbackWinB", 64, 64);
        NOVA_CHECK(ctx, win.Handle() != nullptr);
        if (win.Handle() != nullptr) {
            D3D12Diagnostics localDiag{};
            {
                D3D12Surface surface(win.Handle());
                D3D12Device dev(localAlloc.Context());
                localAlloc.FailNext();
                const Result<void> openRes = dev.Open(surface, localDiag, activeValidation);
                NOVA_CHECK(ctx, openRes.IsErr() && openRes.Code() == ErrorCode::OutOfMemory);
                NOVA_CHECK(ctx, !dev.IsInitialized());
            }
            NOVA_CHECK(ctx, localAlloc.ActiveBlocks() == 0u && localAlloc.ActiveBytes() == 0u);
            NOVA_CHECK(ctx, localAlloc.InvalidDeallocations() == 0u && localAlloc.CrossContextDeallocations() == 0u);
            NOVA_CHECK(ctx, !localAlloc.HasCounterErrors());
            NOVA_CHECK(ctx, localDiag.errors == 0u && localDiag.warnings == 0u && localDiag.liveLeaks == 0u);
        }
    }

    // 4d. windows::Graphics::Open with null HWND fails closed and leaves zero HeapAllocator leaks.
    {
        HeapAllocator localHeap;
        {
            nova::windows::Graphics gfx(nullptr, localHeap.Context(), GraphicsProfile::WindowsD3D12, activeValidation);
            const Result<void> openRes = gfx.Open();
            NOVA_CHECK(ctx, openRes.IsErr());
            NOVA_CHECK(ctx, gfx.Device() == nullptr);
            gfx.Close();
        }
        NOVA_CHECK(ctx, localHeap.ActiveCount() == 0u && localHeap.ActiveBytes() == 0u);
        NOVA_CHECK(ctx, localHeap.InvalidDeallocationCount() == 0u && localHeap.CrossContextDeallocationCount() == 0u);
    }

    // 4e. Live GPU device partial-resource creation failure & clean rollback.
    {
        auto b1 = liveDevice.CreateBuffer(
                {"p18_rollback_ok", BufferUsage::Storage | BufferUsage::CopySrc, MemoryType::GPUOnly, 256u});
        NOVA_CHECK(ctx, b1.IsOk());
        auto badBuf = liveDevice.CreateBuffer({"p18_rollback_bad", BufferUsage::Storage, MemoryType::GPUOnly, 0u});
        NOVA_CHECK(ctx, badBuf.IsErr() && badBuf.Code() == ErrorCode::InvalidArgument);

        const u8 corruptDxil[36] = {'N', 'O', 'T', 'D'};
        D3D12ComputePassDesc badPass{};
        badPass.dxilBytecode = Span<const u8>(corruptDxil, sizeof(corruptDxil));
        badPass.groupCountX = 1u;
        badPass.groupCountY = 1u;
        badPass.groupCountZ = 1u;
        const Result<void> badExec =
                liveDevice.ExecuteComputePasses(Span<const D3D12ComputePassDesc>(&badPass, 1u));
        NOVA_CHECK(ctx, badExec.IsErr() && badExec.Code() == ErrorCode::InvalidArgument);

        if (b1.IsOk()) {
            NOVA_CHECK(ctx, liveDevice.DestroyBuffer(b1.Value()).IsOk());
        }
        NOVA_CHECK(ctx, liveDevice.WaitIdle().IsOk());
        liveDevice.Poll();
        liveDevice.CollectGarbage();
        CheckZeroLiveRhiResources(ctx, liveDevice);
    }
}

// ---- Test 5: Live Windows D3D12 Shell Smoke Test (shells/windows_dx12/windows_device.cpp) ----
void RunTestWindowsDx12ShellSmoke(TestContext& ctx, AllocatorContext alloc, bool validation) noexcept {
    HiddenWindowGuard win(L"NovaP18ShellSmokeWin", 128, 128);
    NOVA_CHECK(ctx, win.Handle() != nullptr);
    if (win.Handle() == nullptr) {
        return;
    }
    nova::windows::Graphics gfx(win.Handle(), alloc, GraphicsProfile::WindowsD3D12, validation);
    const Result<void> openRes = gfx.Open();
    if (openRes.IsErr()) {
        printf("FAIL windows::Graphics::Open err=%s code=%u\n", openRes.GetError().message.Data(),
               static_cast<u32>(openRes.Code()));
    }
    NOVA_CHECK(ctx, openRes.IsOk());
    if (openRes.IsOk() && gfx.Device() != nullptr) {
        auto submitEmptyClear = [&](const char* passName, float r, float g, float b) noexcept {
            auto view = gfx.Acquire();
            NOVA_CHECK(ctx, view.IsOk());
            if (view.IsErr()) {
                return;
            }
            CommandEncoder enc;
            const bool encInit = enc.Initialize(*gfx.Device(), alloc).IsOk();
            NOVA_CHECK(ctx, encInit);
            if (!encInit) {
                return;
            }
            RenderPassColorAttachment att{};
            att.view = view.Value();
            att.loadOp = LoadOp::Clear;
            att.storeOp = StoreOp::Store;
            att.clearValue = {r, g, b, 1.0f};
            const bool passOk =
                    enc.BeginRenderPass({passName, Span<const RenderPassColorAttachment>(&att, 1u)}).IsOk() &&
                    enc.EndRenderPass().IsOk();
            NOVA_CHECK(ctx, passOk);
            if (!passOk) {
                return;
            }
            auto cb = enc.Finish();
            NOVA_CHECK(ctx, cb.IsOk());
            if (cb.IsErr()) {
                return;
            }
            auto tok = gfx.Device()->Submit(cb.Value());
            NOVA_CHECK(ctx, tok.IsOk());
            if (tok.IsOk()) {
                NOVA_CHECK(ctx, gfx.Present(tok.Value()).IsOk());
            }
        };

        submitEmptyClear("shell_smoke_1", 0.1f, 0.2f, 0.3f);

        // Resize HWND + swapchain & present a second frame.
        win.Resize(256, 192);
        NOVA_CHECK(ctx, gfx.Resize(256u, 192u).IsOk());
        submitEmptyClear("shell_smoke_2", 0.2f, 0.4f, 0.6f);

        const D3D12Diagnostics& preClose = gfx.Diagnostics();
        NOVA_CHECK(ctx, preClose.presents == 2u && preClose.errors == 0u && preClose.warnings == 0u);
        NOVA_CHECK(ctx, preClose.computeReady && preClose.indirectReady);

        gfx.Close();

        // Audit post-Close diagnostics after ~D3D12Device() executed AuditLiveObjects().
        const D3D12Diagnostics& postClose = gfx.Diagnostics();
        NOVA_CHECK(ctx, gfx.ClosedCleanly());
        CheckCleanPostTeardownDiagnostics(ctx, postClose, validation);
        printf("GPU_SHELL_SMOKE adapter=\"%s\" presents=%u errors=%u warnings=%u liveLeaks=%u liveAuditComplete=%d "
               "closedCleanly=%d validation=%d compute=%d indirect=%d\n",
               postClose.adapter, postClose.presents, postClose.errors, postClose.warnings, postClose.liveLeaks,
               postClose.liveAuditComplete ? 1 : 0, gfx.ClosedCleanly() ? 1 : 0, postClose.validation ? 1 : 0,
               postClose.computeReady ? 1 : 0, postClose.indirectReady ? 1 : 0);
    } else {
        gfx.Close();
    }
}

} // namespace

int main(int argc, char** argv) {
    const char* dxilDir = nullptr;
    bool requireValidation = false;
    bool probeValidation = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--dxil-dir") == 0) {
            if (i + 1 >= argc || argv[i + 1] == nullptr || argv[i + 1][0] == '\0') {
                printf("FAIL missing value for --dxil-dir\n");
                return 2;
            }
            dxilDir = argv[++i];
        } else if (strcmp(argv[i], "--validation") == 0) {
            requireValidation = true;
        } else if (strcmp(argv[i], "--probe-validation") == 0) {
            probeValidation = true;
        } else {
            printf("FAIL unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
    if (dxilDir == nullptr || (requireValidation && probeValidation)) {
        printf("Usage: nova_p18_d3d12_hw_tests --dxil-dir <dir> [--validation | --probe-validation]\n");
        return 2;
    }

    TestContext ctx{};
    HeapAllocator heapAlloc;

    bool activeValidation = requireValidation;
    {
        HiddenWindowGuard mainWin(L"NovaP18D3D12ComputeWin", 128, 128);
        if (mainWin.Handle() == nullptr) {
            printf("FAIL CreateHiddenTestWindow\n");
            return 1;
        }

        if (probeValidation && !requireValidation) {
            D3D12Diagnostics probeDiag{};
            Result<void> probeRes = Result<void>::Success();
            {
                D3D12Surface probeSurface(mainWin.Handle());
                D3D12Device probeDevice(heapAlloc.Context());
                probeRes = probeDevice.Open(probeSurface, probeDiag, true);
            }
            if (probeRes.IsOk()) {
                activeValidation = true;
                ctx.BeginCase("P18.D3D12Hw.ValidationProbeAudit");
                CheckCleanPostTeardownDiagnostics(ctx, probeDiag, true);
                ctx.EndCase();
                printf("GPU_VALIDATION_PROBE active=1 hr=0x00000000 reason=\"enabled_debug_layer_gbv_dred\"\n");
            } else {
                activeValidation = false;
                ctx.BeginCase("P18.D3D12Hw.ValidationFailClosed");
                NOVA_CHECK(ctx, probeRes.Code() == ErrorCode::UnsupportedPlatform);
                NOVA_CHECK(ctx, probeRes.GetError().position == 0x887A002Du);
                NOVA_CHECK(ctx, probeDiag.errors == 0u && probeDiag.warnings == 0u && probeDiag.liveLeaks == 0u);
                ctx.EndCase();
                printf("GPU_VALIDATION_PROBE active=0 hr=0x%08x reason=\"missing_os_graphics_tools\"\n",
                       probeRes.GetError().position);
            }
        }

        D3D12Diagnostics diag{};
        {
            D3D12Surface surface(mainWin.Handle());
            D3D12Device device(heapAlloc.Context());
            const Result<void> openRes = device.Open(surface, diag, activeValidation);
            if (openRes.IsErr()) {
                printf("FAIL D3D12Device::Open(validation=%d) err=%s code=%u hr=0x%08x\n", activeValidation ? 1 : 0,
                       openRes.GetError().message.Data(), static_cast<u32>(openRes.Code()),
                       openRes.GetError().position);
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
            printf("GPU_ADAPTER name=\"%s\" vendor=0x%04x device=0x%04x vramMB=%llu tier=%u validation=%d compute=%d "
                   "indirect=%d\n",
                   diag.adapter, diag.vendorId, diag.deviceId,
                   static_cast<unsigned long long>(diag.dedicatedVideoMemory / (1024ull * 1024ull)), diag.bindingTier,
                   diag.validation ? 1 : 0, diag.computeReady ? 1 : 0, diag.indirectReady ? 1 : 0);

            ctx.BeginCase("P18.D3D12Hw.65SentinelAndDirectVsIndirectParity");
            NOVA_CHECK(ctx, HasFeature(device.GetFeatures(), Feature::Compute));
            NOVA_CHECK(ctx, HasFeature(device.GetFeatures(), Feature::StorageBuffer));
            NOVA_CHECK(ctx, device.GetLimits().supportsDrawIndexedIndirect);
            NOVA_CHECK(ctx, device.GetLimits().isLiveHardwareReport);
            NOVA_CHECK(ctx, diag.validation == activeValidation);
            RunTest65SentinelAndIndirectParity(ctx, device, heapAlloc.Context(), dxilDir);
            ctx.EndCase();

            ctx.BeginCase("P18.D3D12Hw.P19Compaction1010Cap4Plus3");
            RunTestP19CompactionOnGpu(ctx, device, dxilDir);
            ctx.EndCase();

            ctx.BeginCase("P18.D3D12Hw.PartialInitRollback");
            RunTestPartialInitRollback(ctx, device, activeValidation);
            ctx.EndCase();

            ctx.BeginCase("P18.D3D12Hw.DiagnosticsZeroErrors");
            NOVA_CHECK(ctx, device.WaitIdle().IsOk());
            device.Poll();
            device.CollectGarbage();
            CheckZeroLiveRhiResources(ctx, device);
            NOVA_CHECK(ctx, diag.errors == 0u && diag.warnings == 0u && diag.liveLeaks == 0u);
            NOVA_CHECK(ctx, diag.suppressedMessages == 0u && diag.removedReason == 0 && !diag.dredCaptured);
            NOVA_CHECK(ctx, diag.fenceWaits > 0u);
            printf("GPU_DIAG_FINAL errors=%u warnings=%u liveLeaks=%u fenceWaits=%llu liveBuffers=%zu\n", diag.errors,
                   diag.warnings, diag.liveLeaks, static_cast<unsigned long long>(diag.fenceWaits),
                   device.LiveBufferCount());
            ctx.EndCase();
        }

        // Verify post-teardown D3D12 Debug/GBV/DRED/LiveObjects audit AFTER ~D3D12Device() completed.
        ctx.BeginCase("P18.D3D12Hw.PostTeardownLiveAudit");
        CheckCleanPostTeardownDiagnostics(ctx, diag, activeValidation);
        printf("GPU_TEARDOWN_AUDIT errors=%u warnings=%u liveLeaks=%u liveAuditComplete=%d allocations=%u "
               "memoryBlocks=%u suppressed=%u removedReason=%ld dredCaptured=%d\n",
               diag.errors, diag.warnings, diag.liveLeaks, diag.liveAuditComplete ? 1 : 0, diag.allocations,
               diag.memoryBlocks, diag.suppressedMessages, diag.removedReason, diag.dredCaptured ? 1 : 0);
        ctx.EndCase();
    }

    ctx.BeginCase("P18.D3D12Hw.WindowsDx12ShellSmoke");
    RunTestWindowsDx12ShellSmoke(ctx, heapAlloc.Context(), activeValidation);
    ctx.EndCase();

    ctx.BeginCase("P18.D3D12Hw.ZeroLeaks");
    NOVA_CHECK(ctx, heapAlloc.ActiveCount() == 0u);
    NOVA_CHECK(ctx, heapAlloc.ActiveBytes() == 0u);
    NOVA_CHECK(ctx, heapAlloc.InvalidDeallocationCount() == 0u);
    NOVA_CHECK(ctx, heapAlloc.CrossContextDeallocationCount() == 0u);
    NOVA_CHECK(ctx, heapAlloc.FailureCount() == 0u);
    NOVA_CHECK(ctx, heapAlloc.TotalAllocationCount() > 0u);
    NOVA_CHECK(ctx, heapAlloc.TotalAllocationCount() == heapAlloc.TotalDeallocationCount());
    printf("GPU_ALLOC_FINAL activeCount=%llu activeBytes=%llu invalidDeallocs=%llu crossContextDeallocs=%llu "
           "failures=%llu totalAllocs=%llu totalDeallocs=%llu\n",
           static_cast<unsigned long long>(heapAlloc.ActiveCount()),
           static_cast<unsigned long long>(heapAlloc.ActiveBytes()),
           static_cast<unsigned long long>(heapAlloc.InvalidDeallocationCount()),
           static_cast<unsigned long long>(heapAlloc.CrossContextDeallocationCount()),
           static_cast<unsigned long long>(heapAlloc.FailureCount()),
           static_cast<unsigned long long>(heapAlloc.TotalAllocationCount()),
           static_cast<unsigned long long>(heapAlloc.TotalDeallocationCount()));
    ctx.EndCase();

    const bool passed = ctx.Finalize();
    printf("P18 D3D12 HW summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures), static_cast<unsigned long long>(ctx.failedCases));
    fflush(stdout);
    return passed ? 0 : 1;
}

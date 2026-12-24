#include <time.h>

#include "wire03_scene.hpp"
#include "webgl2_device.hpp"

namespace {

using namespace nova;
using namespace nova::rhi;
using namespace nova::rhi::webgl2;
using namespace nova::wire03_rendergraph_2d;

rhi::u64 MonotonicNowNs(void*) noexcept {
    struct timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return static_cast<rhi::u64>(ts.tv_sec) * UINT64_C(1000000000) + static_cast<rhi::u64>(ts.tv_nsec);
}

Result<void> WebGL2Readback(WebGL2Device& gl, TextureHandle source, Span<uint8_t> dst) {
    return gl.ReadTextureRGBA8TopLeft(source, 0u, dst);
}

size_t CountLiveDeviceObjects(const DeviceBase& dev) noexcept {
    return dev.LiveBufferCount() + dev.LiveTextureCount() + dev.LiveTextureViewCount() + dev.LiveSamplerCount() +
           dev.LiveShaderCount() + dev.LiveBindGroupCount() + dev.LiveBindGroupLayoutCount() +
           dev.LivePipelineLayoutCount() + dev.LiveRenderPipelineCount() + dev.LiveFenceCount() +
           dev.LiveSwapchainCount();
}

bool PixelEquals(Span<const uint8_t> rgba, uint32_t width, uint32_t height, uint32_t x, uint32_t y, uint8_t r,
                 uint8_t g, uint8_t b, uint8_t a) noexcept {
    if (x >= width || y >= height) {
        return false;
    }
    const size_t idx = (static_cast<size_t>(y) * width + x) * 4u;
    if (idx + 3u >= rgba.Size()) {
        return false;
    }
    return rgba[idx + 0u] == r && rgba[idx + 1u] == g && rgba[idx + 2u] == b && rgba[idx + 3u] == a;
}

struct ContractTarget {
    TextureHandle tex{};
    TextureViewHandle view{};
    BindGroupHandle bg{};
    uint32_t width = 0u;
    uint32_t height = 0u;

    Result<void> Create(IDevice& dev, uint32_t w, uint32_t h, const char* label, BindGroupLayoutHandle bgl,
                        SamplerHandle sampler) noexcept {
        width = w;
        height = h;
        TextureDesc td{};
        td.label = StringView(label);
        td.dimension = TextureDimension::Dim2D;
        td.format = Format::RGBA8Unorm;
        td.extent = Extent3D{w, h, 1u};
        td.mipLevels = 1u;
        td.arrayLayers = 1u;
        td.sampleCount = 1u;
        td.usage = TextureUsage::ColorAttachment | TextureUsage::Sampled | TextureUsage::CopySrc;
        Result<void> step = TakeHandle(dev.CreateTexture(td), tex);
        if (step.IsOk()) {
            TextureViewDesc tvd{};
            tvd.label = StringView(label);
            step = TakeHandle(dev.CreateTextureView(tex, tvd), view);
        }
        if (step.IsOk()) {
            const BindGroupEntry entries[2] = {
                {0u, BindGroupResource::FromTextureView(view)},
                {1u, BindGroupResource::FromSampler(sampler)},
            };
            step = TakeHandle(dev.CreateBindGroup({StringView(label), bgl, Span<const BindGroupEntry>(entries, 2u)}),
                              bg);
        }
        if (step.IsErr()) {
            (void)Destroy(dev);
        }
        return step;
    }

    Result<void> Destroy(IDevice& dev) noexcept {
        Result<void> out = Result<void>::Success();
        auto keep = [&](Result<void> r) {
            if (out.IsOk() && r.IsErr()) {
                out = r;
            }
        };
        if (bg.IsValid()) {
            keep(dev.DestroyBindGroup(bg));
            bg = {};
        }
        if (view.IsValid()) {
            keep(dev.DestroyTextureView(view));
            view = {};
        }
        if (tex.IsValid()) {
            keep(dev.DestroyTexture(tex));
            tex = {};
        }
        width = 0u;
        height = 0u;
        return out;
    }
};

struct ContractQuadResources {
    IDevice* dev = nullptr;
    TextureHandle whiteTex{};
    TextureViewHandle whiteView{};
    SamplerHandle sampler{};
    ShaderModuleHandle meshVs{};
    ShaderModuleHandle meshFs{};
    BindGroupLayoutHandle meshBgl{};
    PipelineLayoutHandle meshPl{};
    RenderPipelineHandle meshOpaquePipe{};
    BindGroupHandle bgWhite{};
    BufferHandle vertBuf{};
    BufferHandle idxBuf{};

    Result<void> Create(IDevice& device, AllocatorContext alloc) noexcept {
        dev = &device;
        TextureDesc td{};
        td.label = StringView("Wire03.R10.White");
        td.dimension = TextureDimension::Dim2D;
        td.format = Format::RGBA8Unorm;
        td.extent = Extent3D{2u, 2u, 1u};
        td.mipLevels = 1u;
        td.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
        Result<void> step = TakeHandle(device.CreateTexture(td), whiteTex);
        if (step.IsOk()) {
            step = TakeHandle(device.CreateTextureView(whiteTex, TextureViewDesc{}), whiteView);
        }
        if (step.IsOk()) {
            uint8_t whitePx[2u * 2u * 4u];
            memset(whitePx, 255, sizeof(whitePx));
            step = UploadTextureData(device, alloc, whiteTex, 2u, 2u, Span<const uint8_t>(whitePx, sizeof(whitePx)));
        }
        if (step.IsOk()) {
            SamplerDesc sd{};
            sd.label = StringView("Wire03.R10.Nearest");
            sd.magFilter = FilterMode::Nearest;
            sd.minFilter = FilterMode::Nearest;
            sd.mipmapFilter = FilterMode::Nearest;
            step = TakeHandle(device.CreateSampler(sd), sampler);
        }
        const OfflineShaderSet shaders = OfflineShaders();
        if (step.IsOk()) {
            step = TakeHandle(device.CreateShaderModule({StringView("r10.mesh.vs"), ShaderStage::Vertex,
                                                         StringView("main"), shaders.mesh[0]}),
                              meshVs);
        }
        if (step.IsOk()) {
            step = TakeHandle(device.CreateShaderModule({StringView("r10.mesh.fs"), ShaderStage::Fragment,
                                                         StringView("main"), shaders.mesh[1]}),
                              meshFs);
        }
        if (step.IsOk()) {
            const BindingLayoutEntry entries[2] = {
                {0u, BindingType::SampledTexture, ShaderStage::Fragment, 1u},
                {1u, BindingType::Sampler, ShaderStage::Fragment, 1u},
            };
            step = TakeHandle(device.CreateBindGroupLayout(
                                  {StringView("Wire03.R10.MeshBGL"), 0u, Span<const BindingLayoutEntry>(entries, 2u)}),
                              meshBgl);
        }
        if (step.IsOk()) {
            step = TakeHandle(device.CreatePipelineLayout(
                                  {StringView("Wire03.R10.MeshPL"), Span<const BindGroupLayoutHandle>(&meshBgl, 1u)}),
                              meshPl);
        }
        const render::Vertex2DVertexLayoutSpec meshSpec = render::MakeVertex2DVertexLayout(0u);
        if (step.IsOk()) {
            ColorTargetState opaqueTarget{};
            opaqueTarget.format = Format::RGBA8Unorm;
            opaqueTarget.writeMask = 0x0Fu;
            opaqueTarget.blend.enabled = false;
            RenderPipelineDesc rpd{};
            rpd.label = StringView("Wire03.R10.MeshOpaque");
            rpd.layout = meshPl;
            rpd.vertexShader = meshVs;
            rpd.fragmentShader = meshFs;
            rpd.vertexLayout = meshSpec.Desc();
            rpd.primitive.topology = PrimitiveTopology::TriangleList;
            rpd.primitive.cullMode = CullMode::None;
            rpd.colorTargets = Span<const ColorTargetState>(&opaqueTarget, 1u);
            step = TakeHandle(device.CreateRenderPipeline(rpd), meshOpaquePipe);
        }
        if (step.IsOk()) {
            const BindGroupEntry bgEntries[2] = {
                {0u, BindGroupResource::FromTextureView(whiteView)},
                {1u, BindGroupResource::FromSampler(sampler)},
            };
            step = TakeHandle(device.CreateBindGroup(
                                  {StringView("Wire03.R10.BGWhite"), meshBgl, Span<const BindGroupEntry>(bgEntries, 2u)}),
                              bgWhite);
        }
        if (step.IsOk()) {
            BufferDesc vbd{};
            vbd.label = StringView("Wire03.R10.VB");
            vbd.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
            vbd.memory = MemoryType::CPUToGPU;
            vbd.size = sizeof(render::Vertex2D) * 16u;
            step = TakeHandle(device.CreateBuffer(vbd), vertBuf);
        }
        if (step.IsOk()) {
            BufferDesc ibd{};
            ibd.label = StringView("Wire03.R10.IB");
            ibd.usage = BufferUsage::Index | BufferUsage::CopyDst;
            ibd.memory = MemoryType::CPUToGPU;
            ibd.size = sizeof(uint16_t) * 6u;
            step = TakeHandle(device.CreateBuffer(ibd), idxBuf);
        }
        if (step.IsOk()) {
            // Vertex slot 0..3: fullscreen quad in 256-space with flipped FBO V (0,1)->(1,0).
            // Vertex slot 4..7: top-left quadrant [0..128)x[0..128) in 256-space, bright red (240,40,50,255).
            // Vertex slot 8..11: fullscreen quad in green (30,220,60,255).
            // Vertex slot 12..15: fullscreen quad in yellow (248,220,40,255).
            const uint32_t kWhite = render::PackRGBA8(255u, 255u, 255u, 255u);
            const uint32_t kRed = render::PackRGBA8(240u, 40u, 50u, 255u);
            const uint32_t kGreen = render::PackRGBA8(30u, 220u, 60u, 255u);
            const uint32_t kYellow = render::PackRGBA8(248u, 220u, 40u, 255u);
            const render::Vertex2D verts[16] = {
                {0.0f, 0.0f, kWhite, 0.0f, 1.0f},    {256.0f, 0.0f, kWhite, 1.0f, 1.0f},
                {256.0f, 256.0f, kWhite, 1.0f, 0.0f}, {0.0f, 256.0f, kWhite, 0.0f, 0.0f},
                {0.0f, 0.0f, kRed, 0.0f, 0.0f},      {128.0f, 0.0f, kRed, 1.0f, 0.0f},
                {128.0f, 128.0f, kRed, 1.0f, 1.0f},  {0.0f, 128.0f, kRed, 0.0f, 1.0f},
                {0.0f, 0.0f, kGreen, 0.0f, 0.0f},    {256.0f, 0.0f, kGreen, 1.0f, 0.0f},
                {256.0f, 256.0f, kGreen, 1.0f, 1.0f}, {0.0f, 256.0f, kGreen, 0.0f, 1.0f},
                {0.0f, 0.0f, kYellow, 0.0f, 0.0f},   {256.0f, 0.0f, kYellow, 1.0f, 0.0f},
                {256.0f, 256.0f, kYellow, 1.0f, 1.0f}, {0.0f, 256.0f, kYellow, 0.0f, 1.0f},
            };
            const uint16_t indices[6] = {0u, 1u, 2u, 0u, 2u, 3u};
            step = device.WriteBuffer(
                vertBuf, 0u, Span<const uint8_t>(reinterpret_cast<const uint8_t*>(verts), sizeof(verts)));
            if (step.IsOk()) {
                step = device.WriteBuffer(
                    idxBuf, 0u, Span<const uint8_t>(reinterpret_cast<const uint8_t*>(indices), sizeof(indices)));
            }
        }
        return step;
    }

    Result<void> Release() noexcept {
        if (dev == nullptr) {
            return Result<void>::Success();
        }
        Result<void> out = Result<void>::Success();
        auto keep = [&](Result<void> r) {
            if (out.IsOk() && r.IsErr()) {
                out = r;
            }
        };
        if (idxBuf.IsValid()) {
            keep(dev->DestroyBuffer(idxBuf));
            idxBuf = {};
        }
        if (vertBuf.IsValid()) {
            keep(dev->DestroyBuffer(vertBuf));
            vertBuf = {};
        }
        if (bgWhite.IsValid()) {
            keep(dev->DestroyBindGroup(bgWhite));
            bgWhite = {};
        }
        if (meshOpaquePipe.IsValid()) {
            keep(dev->DestroyRenderPipeline(meshOpaquePipe));
            meshOpaquePipe = {};
        }
        if (meshPl.IsValid()) {
            keep(dev->DestroyPipelineLayout(meshPl));
            meshPl = {};
        }
        if (meshBgl.IsValid()) {
            keep(dev->DestroyBindGroupLayout(meshBgl));
            meshBgl = {};
        }
        if (meshFs.IsValid()) {
            keep(dev->DestroyShaderModule(meshFs));
            meshFs = {};
        }
        if (meshVs.IsValid()) {
            keep(dev->DestroyShaderModule(meshVs));
            meshVs = {};
        }
        if (sampler.IsValid()) {
            keep(dev->DestroySampler(sampler));
            sampler = {};
        }
        if (whiteView.IsValid()) {
            keep(dev->DestroyTextureView(whiteView));
            whiteView = {};
        }
        if (whiteTex.IsValid()) {
            keep(dev->DestroyTexture(whiteTex));
            whiteTex = {};
        }
        keep(dev->WaitIdle());
        dev->CollectGarbage();
        dev = nullptr;
        return out;
    }
};

class ContractQuadPass final : public render::IRenderPass {
public:
    const char* passName = "ContractQuadPass";
    render::PassSlot passSlot = render::PassSlot::World2DOpaque;
    const ContractQuadResources* res = nullptr;
    TextureHandle targetTex{};
    TextureViewHandle targetView{};
    LoadOp loadOp = LoadOp::Clear;
    ColorF clearColor{0.0f, 0.0f, 0.0f, 1.0f};
    TextureHandle sampledTex{};
    BindGroupHandle bindGroup{};
    ViewportRect viewport{0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f};
    Rect2D scissor{0, 0, 64u, 64u};
    uint32_t quadIndex = 0u; // 0=FBO-full, 1=TL-red, 2=full-green, 3=full-yellow
    bool drawQuad = true;

    [[nodiscard]] StringView Name() const override { return StringView(passName); }
    [[nodiscard]] render::PassSlot Slot() const override { return passSlot; }

    [[nodiscard]] Result<void> DescribeUses(const render::RenderContext&,
                                            render::PassUsageList& out) const override {
        Result<void> step = (loadOp == LoadOp::Clear)
                                ? out.Add(render::PassUsage::ColorAttachmentClear(targetTex.value))
                                : out.Add(render::PassUsage::ColorAttachmentLoad(targetTex.value));
        if (step.IsOk() && sampledTex.IsValid()) {
            step = out.Add(render::PassUsage::SampledTextureRead(sampledTex.value));
        }
        if (step.IsOk() && drawQuad) {
            step = out.Add(render::PassUsage::BufferRead(res->vertBuf.value, PipelineStage::VertexInput,
                                                         AccessFlags::VertexBufferRead));
            if (step.IsOk()) {
                step = out.Add(render::PassUsage::BufferRead(res->idxBuf.value, PipelineStage::VertexInput,
                                                             AccessFlags::IndexBufferRead));
            }
        }
        return step;
    }

    [[nodiscard]] Result<void> Execute(render::RenderContext& ctx) override {
        RenderPassColorAttachment att{};
        att.view = targetView;
        att.loadOp = loadOp;
        att.storeOp = StoreOp::Store;
        att.clearValue = clearColor;
        RenderPassDesc rpd{};
        rpd.colorAttachments = Span<const RenderPassColorAttachment>(&att, 1u);
        Result<void> step = ctx.encoder->BeginRenderPass(rpd);
        if (step.IsOk() && drawQuad) {
            step = ctx.encoder->SetViewport(viewport);
            if (step.IsOk()) {
                step = ctx.encoder->SetScissor(scissor);
            }
            if (step.IsOk()) {
                step = ctx.encoder->SetPipeline(res->meshOpaquePipe);
            }
            if (step.IsOk()) {
                step = ctx.encoder->SetBindGroup(0u, bindGroup, {});
            }
            if (step.IsOk()) {
                const u64 vbOffset = static_cast<u64>(quadIndex) * 4u * sizeof(render::Vertex2D);
                step = ctx.encoder->SetVertexBuffer(0u, res->vertBuf, vbOffset);
            }
            if (step.IsOk()) {
                step = ctx.encoder->SetIndexBuffer(res->idxBuf, IndexFormat::Uint16, 0u);
            }
            if (step.IsOk()) {
                step = ctx.encoder->DrawIndexed(6u, 1u, 0u, 0, 0u);
            }
        }
        if (step.IsOk()) {
            step = ctx.encoder->EndRenderPass();
        }
        return step;
    }
};

bool EnsurePixelBuffer(Array<uint8_t>& buf, size_t byteCount) noexcept {
    buf.Clear();
    if (!buf.Reserve(byteCount)) {
        return false;
    }
    for (size_t i = 0u; i < byteCount; ++i) {
        if (!buf.TryPushBack(0u)) {
            return false;
        }
    }
    return true;
}

bool SubmitGraphFrame(WebGL2Device& gl, render::RenderPipeline& pipe, AllocatorContext alloc, uint32_t frameIdx,
                      SubmitAuditStats* outAudit = nullptr, uint32_t* outBarriers = nullptr,
                      uint32_t* outImageBarriers = nullptr) noexcept {
    SubmitAuditDevice audit(gl);
    CommandEncoder enc;
    CommandEncoderDescriptor ed{};
    ed.label = StringView("Wire03.R10.Graph");
    ed.arenaCapacityBytes = 64u * 1024u;
    ed.commandLimit = 128u;
    if (enc.Initialize(audit, alloc, ed).IsErr()) {
        return false;
    }
    render::RenderContext ctx{};
    ctx.device = &audit;
    ctx.encoder = &enc;
    ctx.frameIndex = frameIdx;
    ctx.clockNowNs = &MonotonicNowNs;
    ctx.deferStateCommit = true;

    if (pipe.Render(ctx).IsErr()) {
        enc.Abort();
        return false;
    }
    CommandBuffer cb;
    if (enc.FinishInto(cb).IsErr()) {
        pipe.AbortFrameSubmission();
        return false;
    }
    if (outBarriers != nullptr || outImageBarriers != nullptr) {
        const Span<const Barrier> bars = cb.Barriers();
        uint32_t imgCount = 0u;
        for (size_t i = 0u; i < bars.Size(); ++i) {
            if (bars[i].kind == ResourceKind::Texture) {
                ++imgCount;
            }
        }
        if (outBarriers != nullptr) {
            *outBarriers = static_cast<uint32_t>(bars.Size());
        }
        if (outImageBarriers != nullptr) {
            *outImageBarriers = imgCount;
        }
    }
    const Result<SubmissionToken> tok = audit.Submit(cb);
    if (tok.IsErr()) {
        pipe.AbortFrameSubmission();
        return false;
    }
    if (pipe.CommitFrameSubmission(tok.Value()).IsErr()) {
        return false;
    }
    if (audit.WaitIdle().IsErr()) {
        return false;
    }
    (void)gl.GetUploadRing().CollectCompleted(tok.Value());
    if (outAudit != nullptr) {
        *outAudit = audit.Stats();
    }
    return true;
}

bool RunWebGL2RenderGraphContracts(WebGL2Device& gl, AllocatorContext alloc) noexcept {
    uint32_t checks = 0u;
    uint32_t failures = 0u;
    auto expect = [&](bool cond, const char* label) noexcept {
        ++checks;
        if (!cond) {
            ++failures;
            printf("wire03_r10_contract_fail label=%s\n", label);
        }
    };

    ContractQuadResources res;
    if (!CheckResult(res.Create(gl, alloc), "ContractQuadResources::Create")) {
        (void)res.Release();
        return false;
    }

    uint64_t scopeId = 90000u;
    TextureHandle destroyed64Tex{};
    bool resizeMultiPassOk = false;
    bool scissorViewportOk = false;
    bool negativeGuardsOk = false;
    bool chainResizeStressOk = false;
    uint32_t chainResizeCyclesPassed = 0u;

    // -------------------------------------------------------------------------
    // Contract 1: Multi-pass offscreen Target-Resize (64x64 -> 96x48 non-square)
    //             with plan invalidation, warm cache hit parity, and pixel readback
    // -------------------------------------------------------------------------
    {
        ContractTarget rtA;
        ContractTarget rtB;
        Array<uint8_t> pxA(alloc);
        Array<uint8_t> pxB(alloc);

        ContractQuadPass p1;
        p1.passName = "R10ScenePass";
        p1.passSlot = render::PassSlot::World2DOpaque;
        p1.res = &res;
        p1.loadOp = LoadOp::Clear;
        p1.clearColor = ColorF{32.0f / 255.0f, 64.0f / 255.0f, 96.0f / 255.0f, 1.0f};
        p1.sampledTex = res.whiteTex;
        p1.bindGroup = res.bgWhite;
        p1.quadIndex = 1u; // top-left quadrant [0..128)x[0..128) in bright red (240,40,50,255)

        ContractQuadPass p2;
        p2.passName = "R10CompositePass";
        p2.passSlot = render::PassSlot::PostProcess;
        p2.res = &res;
        p2.loadOp = LoadOp::Clear;
        p2.clearColor = ColorF{0.0f, 0.0f, 0.0f, 1.0f};
        p2.quadIndex = 0u; // fullscreen FBO blit with flipped V

        render::RenderPipeline pipe;
        bool stepOk = pipe.Initialize(alloc, 8u, 64u).IsOk() && pipe.RegisterPass(&p2).IsOk() &&
                      pipe.RegisterPass(&p1).IsOk() &&
                      MarkTextureCopyDstInTracker(gl, pipe.StateTracker(), res.whiteTex, scopeId).IsOk() &&
                      MarkBufferValidInTracker(gl, pipe.StateTracker(), res.vertBuf, scopeId).IsOk() &&
                      MarkBufferValidInTracker(gl, pipe.StateTracker(), res.idxBuf, scopeId).IsOk();
        expect(stepOk, "c1_pipeline_init");

        auto bindTargets = [&](uint32_t w, uint32_t h) noexcept -> bool {
            if (rtA.Create(gl, w, h, "Wire03.R10.RtA", res.meshBgl, res.sampler).IsErr()) {
                return false;
            }
            if (rtB.Create(gl, w, h, "Wire03.R10.RtB", res.meshBgl, res.sampler).IsErr()) {
                (void)rtA.Destroy(gl);
                return false;
            }
            p1.targetTex = rtA.tex;
            p1.targetView = rtA.view;
            p1.viewport = ViewportRect{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
            p1.scissor = Rect2D{0, 0, w, h};
            p2.targetTex = rtB.tex;
            p2.targetView = rtB.view;
            p2.sampledTex = rtA.tex;
            p2.bindGroup = rtA.bg;
            p2.viewport = ViewportRect{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
            p2.scissor = Rect2D{0, 0, w, h};
            return true;
        };

        const uint32_t failStart = failures;
        if (stepOk && bindTargets(64u, 64u) && EnsurePixelBuffer(pxA, 64u * 64u * 4u) &&
            EnsurePixelBuffer(pxB, 64u * 64u * 4u)) {
            SubmitAuditStats st0{};
            uint32_t bars0 = 0u;
            uint32_t imgBars0 = 0u;
            const bool f0 = SubmitGraphFrame(gl, pipe, alloc, 0u, &st0, &bars0, &imgBars0);
            expect(f0 && !pipe.LastPlanStats().cacheHit && pipe.LastExecutedPassCount() == 2u &&
                       st0.submitCalls == 1u && st0.renderPasses == 2u && st0.drawIndexedCount == 2u && bars0 > 0u &&
                       imgBars0 > 0u,
                   "c1_64x64_cold_submit");
            expect(WebGL2Readback(gl, rtB.tex, pxA.AsSpan()).IsOk() &&
                       MarkTextureCopySrcInTracker(pipe.StateTracker(), rtB.tex, scopeId).IsOk(),
                   "c1_64x64_readback");
            expect(PixelEquals(pxA.AsSpan(), 64u, 64u, 8u, 8u, 240u, 40u, 50u, 255u) &&
                       PixelEquals(pxA.AsSpan(), 64u, 64u, 31u, 31u, 240u, 40u, 50u, 255u) &&
                       PixelEquals(pxA.AsSpan(), 64u, 64u, 32u, 8u, 32u, 64u, 96u, 255u) &&
                       PixelEquals(pxA.AsSpan(), 64u, 64u, 8u, 32u, 32u, 64u, 96u, 255u) &&
                       PixelEquals(pxA.AsSpan(), 64u, 64u, 56u, 56u, 32u, 64u, 96u, 255u),
                   "c1_64x64_quadrant_pixels");

            // Frame 1 at 64x64: warm plan cache hit + byte-identical readback.
            const bool f1 = SubmitGraphFrame(gl, pipe, alloc, 1u);
            expect(f1 && pipe.LastPlanStats().cacheHit && pipe.LastPlanStats().recompileCount == 1u,
                   "c1_64x64_cache_hit");
            expect(WebGL2Readback(gl, rtB.tex, pxB.AsSpan()).IsOk() &&
                       MarkTextureCopySrcInTracker(pipe.StateTracker(), rtB.tex, scopeId).IsOk() &&
                       memcmp(pxA.Data(), pxB.Data(), pxA.Size()) == 0,
                   "c1_64x64_cache_hit_zero_diff");

            // Destroy 64x64 targets & resize to non-square 96x48 on the SAME RenderPipeline!
            destroyed64Tex = rtA.tex;
            const bool drop64 = rtB.Destroy(gl).IsOk() && rtA.Destroy(gl).IsOk() && gl.WaitIdle().IsOk();
            gl.CollectGarbage();
            expect(drop64, "c1_destroy_64x64");

            // Negative check inside C1: referencing destroyed pre-resize 64x64 target MUST fail pre-submit!
            {
                SubmitAuditDevice negAudit(gl);
                CommandEncoder negEnc;
                CommandEncoderDescriptor ned{};
                ned.arenaCapacityBytes = 32u * 1024u;
                const bool encOk = negEnc.Initialize(negAudit, alloc, ned).IsOk();
                render::RenderContext negCtx{};
                negCtx.device = &negAudit;
                negCtx.encoder = &negEnc;
                negCtx.frameIndex = 2u;
                negCtx.deferStateCommit = true;
                const Result<void> staleRes = encOk ? pipe.Render(negCtx) : Result<void>::Success();
                if (encOk) {
                    negEnc.Abort();
                }
                expect(encOk && staleRes.IsErr() && staleRes.Code() == ErrorCode::InvalidHandle &&
                           negAudit.Stats().submitCalls == 0u && negAudit.Stats().gpuCommands == 0u,
                       "c1_stale_preresize_handle_rejected");
            }

            // Recreate targets at 96x48 (non-square aspect 2:1) and execute on same pipeline.
            const bool resized = bindTargets(96u, 48u) && EnsurePixelBuffer(pxA, 96u * 48u * 4u) &&
                                 EnsurePixelBuffer(pxB, 96u * 48u * 4u);
            expect(resized, "c1_recreate_96x48");
            if (resized) {
                SubmitAuditStats st2{};
                uint32_t bars2 = 0u;
                uint32_t imgBars2 = 0u;
                const bool f2 = SubmitGraphFrame(gl, pipe, alloc, 3u, &st2, &bars2, &imgBars2);
                expect(f2 && !pipe.LastPlanStats().cacheHit && pipe.LastPlanStats().recompileCount == 2u &&
                           st2.submitCalls == 1u && st2.renderPasses == 2u && bars2 > 0u && imgBars2 > 0u,
                       "c1_96x48_recompile_after_resize");
                expect(WebGL2Readback(gl, rtB.tex, pxA.AsSpan()).IsOk() &&
                           MarkTextureCopySrcInTracker(pipe.StateTracker(), rtB.tex, scopeId).IsOk(),
                       "c1_96x48_readback");
                // Top-left quadrant on 96x48 is [0..48) x [0..24)!
                expect(PixelEquals(pxA.AsSpan(), 96u, 48u, 0u, 0u, 240u, 40u, 50u, 255u) &&
                           PixelEquals(pxA.AsSpan(), 96u, 48u, 47u, 23u, 240u, 40u, 50u, 255u) &&
                           PixelEquals(pxA.AsSpan(), 96u, 48u, 48u, 12u, 32u, 64u, 96u, 255u) &&
                           PixelEquals(pxA.AsSpan(), 96u, 48u, 24u, 24u, 32u, 64u, 96u, 255u) &&
                           PixelEquals(pxA.AsSpan(), 96u, 48u, 95u, 47u, 32u, 64u, 96u, 255u),
                       "c1_96x48_nonsquare_quadrant_pixels");

                const bool f3 = SubmitGraphFrame(gl, pipe, alloc, 4u);
                expect(f3 && pipe.LastPlanStats().cacheHit && pipe.LastPlanStats().recompileCount == 2u,
                       "c1_96x48_warm_cache_hit");
                expect(WebGL2Readback(gl, rtB.tex, pxB.AsSpan()).IsOk() &&
                           memcmp(pxA.Data(), pxB.Data(), pxA.Size()) == 0,
                       "c1_96x48_warm_cache_zero_diff");
            }
        }
        expect(rtB.Destroy(gl).IsOk() && rtA.Destroy(gl).IsOk() && gl.WaitIdle().IsOk(), "c1_cleanup");
        gl.CollectGarbage();
        resizeMultiPassOk = (failures == failStart);
    }

    // -------------------------------------------------------------------------
    // Contract 2: Non-square 96x48 Hardware Scissor & Sub-Viewport Y-Flip /
    //             1px Boundary & Intersection Contract on live Chrome WebGL2
    // -------------------------------------------------------------------------
    {
        const uint32_t failStart = failures;
        ContractTarget rt;
        Array<uint8_t> px(alloc);
        const bool ready = rt.Create(gl, 96u, 48u, "Wire03.R10.ScissorRt", res.meshBgl, res.sampler).IsOk() &&
                           EnsurePixelBuffer(px, 96u * 48u * 4u);
        expect(ready, "c2_target_create");

        if (ready) {
            ContractQuadPass clearPass;
            clearPass.passName = "R10BlueClear";
            clearPass.passSlot = render::PassSlot::PreWorld2D;
            clearPass.res = &res;
            clearPass.targetTex = rt.tex;
            clearPass.targetView = rt.view;
            clearPass.loadOp = LoadOp::Clear;
            clearPass.clearColor = ColorF{20.0f / 255.0f, 40.0f / 255.0f, 200.0f / 255.0f, 1.0f};
            clearPass.drawQuad = false;

            ContractQuadPass drawPass;
            drawPass.passName = "R10ScissorDraw";
            drawPass.passSlot = render::PassSlot::World2DOpaque;
            drawPass.res = &res;
            drawPass.targetTex = rt.tex;
            drawPass.targetView = rt.view;
            drawPass.loadOp = LoadOp::Load;
            drawPass.sampledTex = res.whiteTex;
            drawPass.bindGroup = res.bgWhite;
            drawPass.viewport = ViewportRect{0.0f, 0.0f, 96.0f, 48.0f, 0.0f, 1.0f};
            // Top-left sub-scissor [16..48) x [8..28) -> WebGL2 bottom-left [16, 20, 32, 20]
            drawPass.scissor = Rect2D{16, 8, 32u, 20u};
            drawPass.quadIndex = 2u; // fullscreen green (30,220,60,255)

            render::RenderPipeline pipe;
            const bool initOk = pipe.Initialize(alloc, 8u, 64u).IsOk() && pipe.RegisterPass(&clearPass).IsOk() &&
                                pipe.RegisterPass(&drawPass).IsOk() &&
                                MarkTextureCopyDstInTracker(gl, pipe.StateTracker(), res.whiteTex, scopeId).IsOk() &&
                                MarkBufferValidInTracker(gl, pipe.StateTracker(), res.vertBuf, scopeId).IsOk() &&
                                MarkBufferValidInTracker(gl, pipe.StateTracker(), res.idxBuf, scopeId).IsOk();
            expect(initOk && SubmitGraphFrame(gl, pipe, alloc, 0u), "c2_subscissor_submit");
            expect(WebGL2Readback(gl, rt.tex, px.AsSpan()).IsOk() &&
                       MarkTextureCopySrcInTracker(pipe.StateTracker(), rt.tex, scopeId).IsOk(),
                   "c2_subscissor_readback");

            // Exact 1px interior corners & exterior edges of [16..48) x [8..28) on 96x48!
            expect(PixelEquals(px.AsSpan(), 96u, 48u, 16u, 8u, 30u, 220u, 60u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 47u, 8u, 30u, 220u, 60u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 16u, 27u, 30u, 220u, 60u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 47u, 27u, 30u, 220u, 60u, 255u),
                   "c2_subscissor_4_interior_corners");
            expect(PixelEquals(px.AsSpan(), 96u, 48u, 15u, 18u, 20u, 40u, 200u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 48u, 18u, 20u, 40u, 200u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 32u, 7u, 20u, 40u, 200u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 32u, 28u, 20u, 40u, 200u, 255u),
                   "c2_subscissor_4_exterior_edges");

            // 2b: Sub-viewport [48..80) x [16..40) intersected with scissor [56..88) x [20..44)
            //     -> exact yellow intersection [56..80) x [20..40)!
            drawPass.viewport = ViewportRect{48.0f, 16.0f, 32.0f, 24.0f, 0.0f, 1.0f};
            drawPass.scissor = Rect2D{56, 20, 32u, 24u};
            drawPass.quadIndex = 3u; // fullscreen yellow (248,220,40,255)
            expect(SubmitGraphFrame(gl, pipe, alloc, 1u), "c2_subviewport_intersection_submit");
            expect(WebGL2Readback(gl, rt.tex, px.AsSpan()).IsOk() &&
                       MarkTextureCopySrcInTracker(pipe.StateTracker(), rt.tex, scopeId).IsOk(),
                   "c2_subviewport_intersection_readback");
            expect(PixelEquals(px.AsSpan(), 96u, 48u, 56u, 20u, 248u, 220u, 40u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 79u, 20u, 248u, 220u, 40u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 56u, 39u, 248u, 220u, 40u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 79u, 39u, 248u, 220u, 40u, 255u),
                   "c2_subviewport_intersection_4_corners");
            expect(PixelEquals(px.AsSpan(), 96u, 48u, 55u, 30u, 20u, 40u, 200u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 80u, 30u, 20u, 40u, 200u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 68u, 19u, 20u, 40u, 200u, 255u) &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 68u, 40u, 20u, 40u, 200u, 255u),
                   "c2_subviewport_intersection_4_clipped_edges");

            // -----------------------------------------------------------------
            // Contract 3: Negative Scissor & Viewport Pre-Submit Rejection +
            //             Post-Rejection Clean Recovery on the same WebGL2Device
            // -----------------------------------------------------------------
            const uint32_t negStart = failures;
            auto expectInvalidStateCmd = [&](ViewportRect badVp, Rect2D badSc, const char* label) noexcept {
                SubmitAuditDevice negAudit(gl);
                CommandEncoder enc;
                CommandEncoderDescriptor ed{};
                ed.arenaCapacityBytes = 32u * 1024u;
                bool rejected = false;
                if (enc.Initialize(negAudit, alloc, ed).IsOk()) {
                    RenderPassColorAttachment att{};
                    att.view = rt.view;
                    att.loadOp = LoadOp::Clear;
                    att.storeOp = StoreOp::Store;
                    RenderPassDesc rpd{};
                    rpd.colorAttachments = Span<const RenderPassColorAttachment>(&att, 1u);
                    Result<void> s = enc.BeginRenderPass(rpd);
                    if (s.IsOk()) {
                        s = enc.SetViewport(badVp);
                    }
                    if (s.IsOk()) {
                        s = enc.SetScissor(badSc);
                    }
                    if (s.IsOk()) {
                        s = enc.EndRenderPass();
                    }
                    if (s.IsErr()) {
                        rejected = (s.Code() == ErrorCode::InvalidArgument);
                        enc.Abort();
                    } else {
                        CommandBuffer cb;
                        if (enc.FinishInto(cb).IsOk()) {
                            const Result<SubmissionToken> sub = negAudit.Submit(cb);
                            rejected = sub.IsErr() && sub.Code() == ErrorCode::InvalidArgument;
                        }
                    }
                }
                expect(rejected && negAudit.Stats().submitCalls == 0u && negAudit.Stats().gpuCommands == 0u, label);
            };

            expectInvalidStateCmd(ViewportRect{0.0f, 0.0f, 96.0f, 48.0f, 0.0f, 1.0f}, Rect2D{16, 8, 0u, 20u},
                                  "c3_reject_zero_width_scissor");
            expectInvalidStateCmd(ViewportRect{0.0f, 0.0f, 96.0f, 48.0f, 0.0f, 1.0f}, Rect2D{-4, 8, 16u, 16u},
                                  "c3_reject_negative_scissor_x");
            expectInvalidStateCmd(ViewportRect{0.0f, 0.0f, 0.0f, 48.0f, 0.0f, 1.0f}, Rect2D{0, 0, 96u, 48u},
                                  "c3_reject_zero_width_viewport");
            expectInvalidStateCmd(ViewportRect{0.0f, 0.0f, 96.0f, 48.0f, 0.8f, 0.2f}, Rect2D{0, 0, 96u, 48u},
                                  "c3_reject_inverted_depth_viewport");

            // Post-negative recovery: valid full-target green draw succeeds with 0 GL errors!
            drawPass.viewport = ViewportRect{0.0f, 0.0f, 96.0f, 48.0f, 0.0f, 1.0f};
            drawPass.scissor = Rect2D{0, 0, 96u, 48u};
            drawPass.quadIndex = 2u;
            expect(SubmitGraphFrame(gl, pipe, alloc, 2u) && WebGL2Readback(gl, rt.tex, px.AsSpan()).IsOk() &&
                       PixelEquals(px.AsSpan(), 96u, 48u, 48u, 24u, 30u, 220u, 60u, 255u) && gl.PollGlError() == 0u,
                   "c3_recovery_after_invalid_viewport_scissor");
            negativeGuardsOk = (failures == negStart);
        }
        expect(rt.Destroy(gl).IsOk() && gl.WaitIdle().IsOk(), "c2_cleanup");
        gl.CollectGarbage();
        scissorViewportOk = (failures == failStart);
    }

    // -------------------------------------------------------------------------
    // Contract 4: 3-Pass Offscreen Chain (A -> B -> C) across 4 Resize Cycles
    //             proving zero monotonic GPU object leak & pixel propagation
    // -------------------------------------------------------------------------
    {
        const uint32_t failStart = failures;
        const size_t baselineLive = CountLiveDeviceObjects(gl);
        struct ResizeCycleSpec {
            uint32_t w;
            uint32_t h;
            uint8_t r;
            uint8_t g;
            uint8_t b;
        };
        const ResizeCycleSpec cycles[4] = {
            {32u, 32u, 180u, 40u, 60u},
            {64u, 32u, 40u, 190u, 80u},
            {48u, 64u, 60u, 90u, 220u},
            {80u, 40u, 210u, 160u, 30u},
        };
        Array<uint8_t> readPx(alloc);

        for (uint32_t ci = 0u; ci < 4u; ++ci) {
            const ResizeCycleSpec& cs = cycles[ci];
            ContractTarget tA;
            ContractTarget tB;
            ContractTarget tC;
            bool okCycle = tA.Create(gl, cs.w, cs.h, "Wire03.R10.ChainA", res.meshBgl, res.sampler).IsOk() &&
                           tB.Create(gl, cs.w, cs.h, "Wire03.R10.ChainB", res.meshBgl, res.sampler).IsOk() &&
                           tC.Create(gl, cs.w, cs.h, "Wire03.R10.ChainC", res.meshBgl, res.sampler).IsOk() &&
                           EnsurePixelBuffer(readPx, static_cast<size_t>(cs.w) * cs.h * 4u);

            if (okCycle) {
                const ViewportRect vp{0.0f, 0.0f, static_cast<float>(cs.w), static_cast<float>(cs.h), 0.0f, 1.0f};
                const Rect2D sc{0, 0, cs.w, cs.h};

                ContractQuadPass pA;
                pA.passName = "R10ChainA";
                pA.passSlot = render::PassSlot::PreWorld2D;
                pA.res = &res;
                pA.targetTex = tA.tex;
                pA.targetView = tA.view;
                pA.loadOp = LoadOp::Clear;
                pA.clearColor =
                    ColorF{static_cast<float>(cs.r) / 255.0f, static_cast<float>(cs.g) / 255.0f,
                           static_cast<float>(cs.b) / 255.0f, 1.0f};
                pA.drawQuad = false;

                ContractQuadPass pB;
                pB.passName = "R10ChainB";
                pB.passSlot = render::PassSlot::World2DOpaque;
                pB.res = &res;
                pB.targetTex = tB.tex;
                pB.targetView = tB.view;
                pB.loadOp = LoadOp::Clear;
                pB.sampledTex = tA.tex;
                pB.bindGroup = tA.bg;
                pB.viewport = vp;
                pB.scissor = sc;
                pB.quadIndex = 0u;

                ContractQuadPass pC;
                pC.passName = "R10ChainC";
                pC.passSlot = render::PassSlot::PostProcess;
                pC.res = &res;
                pC.targetTex = tC.tex;
                pC.targetView = tC.view;
                pC.loadOp = LoadOp::Clear;
                pC.sampledTex = tB.tex;
                pC.bindGroup = tB.bg;
                pC.viewport = vp;
                pC.scissor = sc;
                pC.quadIndex = 0u;

                render::RenderPipeline chainPipe;
                SubmitAuditStats st{};
                uint32_t bars = 0u;
                uint32_t imgBars = 0u;
                okCycle = chainPipe.Initialize(alloc, 8u, 64u).IsOk() && chainPipe.RegisterPass(&pC).IsOk() &&
                          chainPipe.RegisterPass(&pA).IsOk() && chainPipe.RegisterPass(&pB).IsOk() &&
                          MarkBufferValidInTracker(gl, chainPipe.StateTracker(), res.vertBuf, scopeId).IsOk() &&
                          MarkBufferValidInTracker(gl, chainPipe.StateTracker(), res.idxBuf, scopeId).IsOk() &&
                          SubmitGraphFrame(gl, chainPipe, alloc, ci, &st, &bars, &imgBars) &&
                          chainPipe.LastExecutedPassCount() == 3u && st.renderPasses == 3u &&
                          st.drawIndexedCount == 2u && imgBars >= 2u &&
                          WebGL2Readback(gl, tC.tex, readPx.AsSpan()).IsOk() &&
                          PixelEquals(readPx.AsSpan(), cs.w, cs.h, 0u, 0u, cs.r, cs.g, cs.b, 255u) &&
                          PixelEquals(readPx.AsSpan(), cs.w, cs.h, cs.w / 2u, cs.h / 2u, cs.r, cs.g, cs.b, 255u) &&
                          PixelEquals(readPx.AsSpan(), cs.w, cs.h, cs.w - 1u, cs.h - 1u, cs.r, cs.g, cs.b, 255u);
            }

            const bool cleaned =
                tC.Destroy(gl).IsOk() && tB.Destroy(gl).IsOk() && tA.Destroy(gl).IsOk() && gl.WaitIdle().IsOk();
            gl.CollectGarbage();
            const size_t afterLive = CountLiveDeviceObjects(gl);
            const bool zeroGrowth = cleaned && afterLive == baselineLive && gl.PendingDeferredCount() == 0u &&
                                    gl.PollGlError() == 0u;
            expect(okCycle && zeroGrowth, "c4_3pass_resize_cycle_zero_leak");
            if (okCycle && zeroGrowth) {
                ++chainResizeCyclesPassed;
            }
        }
        chainResizeStressOk = (failures == failStart && chainResizeCyclesPassed == 4u);
    }

    // -------------------------------------------------------------------------
    // Contract 5: WebGL2 Sync & StateCache Health + Complete Resource Teardown
    // -------------------------------------------------------------------------
    const WebGL2SyncStats syncStats = gl.GetSyncStats();
    const WebGL2StateCacheStats cacheStats = gl.GetStateCacheStats();
    expect(syncStats.nativeDrawCalls > 0u && !syncStats.syncFaulted && syncStats.fenceWaitFailures == 0u &&
               syncStats.inFlightBatches == 0u && cacheStats.scissorApplies > 0u && cacheStats.viewportApplies > 0u &&
               destroyed64Tex.IsValid(),
           "c5_webgl2_sync_and_state_cache");

    expect(res.Release().IsOk() && CountLiveDeviceObjects(gl) == 0u && gl.PendingDeferredCount() == 0u &&
               gl.PollGlError() == 0u,
           "c5_full_resource_teardown");

    const bool allOk = (failures == 0u);
    printf("wire03_webgl2_contracts ok=%u checks=%u failures=%u resizeMultiPass=%u scissorViewport=%u "
           "negativeGuards=%u chainResizeStress=%u chainCycles=%u nativeDraws=%llu scissorApplies=%llu "
           "viewportApplies=%llu\n",
           allOk ? 1u : 0u, checks, failures, resizeMultiPassOk ? 1u : 0u, scissorViewportOk ? 1u : 0u,
           negativeGuardsOk ? 1u : 0u, chainResizeStressOk ? 1u : 0u, chainResizeCyclesPassed,
           static_cast<unsigned long long>(syncStats.nativeDrawCalls),
           static_cast<unsigned long long>(cacheStats.scissorApplies),
           static_cast<unsigned long long>(cacheStats.viewportApplies));
    return allOk;
}

} // namespace

extern "C" int wire03_run() {
    bool ok = false;
    {
        WebGL2DeviceDesc desc;
        desc.width = kWidth;
        desc.height = kHeight;
        desc.highPerformance = true;
        desc.failIfMajorPerformanceCaveat = true;
        Result<Unique<WebGL2Device>> created = WebGL2Device::Create(gHeap.Context(), desc);
        if (created.IsErr()) {
            (void)CheckResult(created.GetError(), "WebGL2Device::Create");
            return 1;
        }
        WebGL2Device& gl = *created.Value().Get();
        ok = CheckResult(RenderWire03Session(gl, gHeap.Context(), WebGL2Readback, &MonotonicNowNs),
                         "RenderWire03Session") &&
             RunWebGL2RenderGraphContracts(gl, gHeap.Context()) &&
             CheckDeviceClean(gl);
        if (!ok) {
            const StringView text = gl.LastDiagnostic();
            printf("GL diagnostic %.*s\n", static_cast<int>(text.Size()), text.Data());
        }
        const u32 err = gl.PollGlError();
        printf("glErrors=%u epoch=%u generation=%u\n", err, static_cast<unsigned>(gl.GetEpoch()),
               gl.GetContextInfo().contextGeneration);
        ok = ok && err == 0u && gl.GetContextInfo().isWebGL2 && !gl.IsContextLost();
    }
    return CheckHeapClean() && ok ? 0 : 2;
}

extern "C" const unsigned char* wire03_image(unsigned index) {
    return index < kCaptureCount ? gImages[index] : nullptr;
}

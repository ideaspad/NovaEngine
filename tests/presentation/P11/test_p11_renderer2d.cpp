#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

#include "memory/allocator.hpp"
#include "renderer2d.hpp"
#include "rhi.hpp"
#include "tests/test_harness.hpp"

namespace nova::render::p11_test {

namespace {

using nova::test::RunCase;
using nova::test::TestAllocator;
using nova::test::TestContext;

[[nodiscard]] bool ApproxEq(float a, float b, float eps = 1e-5f) noexcept {
    return std::fabs(a - b) <= eps;
}

struct P11NullFixture {
    Unique<rhi::NullDevice> device;
    rhi::TextureHandle colorTex{};
    rhi::TextureViewHandle colorView{};
    rhi::ShaderModuleHandle vs{};
    rhi::ShaderModuleHandle fs{};
    rhi::PipelineLayoutHandle emptyLayout{};
    rhi::RenderPipelineHandle quadPipe{};
    rhi::RenderPipelineHandle quadParamPipe{};
    rhi::RenderPipelineHandle meshPipe{};
    rhi::RenderPipelineHandle analyticPipe{};
    rhi::SamplerHandle sampler{};
    rhi::BufferHandle instanceBuf{};
    rhi::BufferHandle inlineParamBuf{};
    rhi::BufferHandle meshVb{};
    rhi::BufferHandle meshIb16{};
    rhi::BufferHandle meshIb32{};
    rhi::BufferHandle analyticGeomVb{};
    rhi::BufferHandle analyticGeomIb{};
    rhi::BufferHandle analyticBirthBuf{};
    rhi::Extent2D extent{640u, 360u};

    [[nodiscard]] bool Create(AllocatorContext alloc) noexcept {
        rhi::DeviceDesc desc{};
        desc.uploadRingBytes = 2u * 1024u * 1024u;
        auto devRes = rhi::NullDevice::Create(alloc, desc);
        if (devRes.IsErr()) return false;
        device = std::move(devRes.Value());

        rhi::TextureDesc td{};
        td.label = StringView("P11.Color");
        td.dimension = rhi::TextureDimension::Dim2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = rhi::Extent3D{extent.width, extent.height, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        auto tRes = device->CreateTexture(td);
        if (tRes.IsErr()) return false;
        colorTex = tRes.Value();

        rhi::TextureViewDesc tvd{};
        tvd.label = StringView("P11.ColorView");
        auto vRes = device->CreateTextureView(colorTex, tvd);
        if (vRes.IsErr()) return false;
        colorView = vRes.Value();

        rhi::ShaderModuleDesc vsDesc{};
        vsDesc.label = StringView("P11.VS");
        vsDesc.stage = rhi::ShaderStage::Vertex;
        vsDesc.entryPoint = StringView("vs_main");
        vsDesc.source = StringView("void vs_main() {}");
        auto vsRes = device->CreateShaderModule(vsDesc);
        if (vsRes.IsErr()) return false;
        vs = vsRes.Value();

        rhi::ShaderModuleDesc fsDesc{};
        fsDesc.label = StringView("P11.FS");
        fsDesc.stage = rhi::ShaderStage::Fragment;
        fsDesc.entryPoint = StringView("fs_main");
        fsDesc.source = StringView("void fs_main() {}");
        auto fsRes = device->CreateShaderModule(fsDesc);
        if (fsRes.IsErr()) return false;
        fs = fsRes.Value();

        rhi::PipelineLayoutDesc plDesc{};
        plDesc.label = StringView("P11.EmptyLayout");
        auto plRes = device->CreatePipelineLayout(plDesc);
        if (plRes.IsErr()) return false;
        emptyLayout = plRes.Value();

        const rhi::ColorTargetState colorTarget = MakeColorTargetState2D(BlendMode2D::PremultipliedAlpha);

        auto makePipe = [&](const char* label, rhi::VertexLayoutDesc layout,
                            rhi::RenderPipelineHandle& out) -> bool {
            rhi::RenderPipelineDesc pd{};
            pd.label = StringView(label);
            pd.layout = emptyLayout;
            pd.vertexShader = vs;
            pd.fragmentShader = fs;
            pd.vertexLayout = layout;
            pd.primitive.cullMode = rhi::CullMode::None;
            pd.colorTargets = Span<const rhi::ColorTargetState>(&colorTarget, 1u);
            auto res = device->CreateRenderPipeline(pd);
            if (res.IsErr()) return false;
            out = res.Value();
            return true;
        };

        const auto instSpec = MakeInstance2DVertexLayout(0u);
        const auto instParamSpec = MakeInstance2DWithParamVertexLayout(0u, 1u);
        const auto meshSpec = MakeVertex2DVertexLayout(0u);
        const auto analyticSpec = MakeAnalyticDualStreamVertexLayout(0u, 1u);
        if (!makePipe("P11.Quad48B", instSpec.Desc(), quadPipe) ||
            !makePipe("P11.Quad48B4B", instParamSpec.Desc(), quadParamPipe) ||
            !makePipe("P11.Mesh20B", meshSpec.Desc(), meshPipe) ||
            !makePipe("P11.Analytic20B64B", analyticSpec.Desc(), analyticPipe)) {
            return false;
        }

        auto sRes = device->CreateSampler(MakeSamplerDesc2D(FilterMode2D::Nearest));
        if (sRes.IsErr()) return false;
        sampler = sRes.Value();

        auto makeBuf = [&](const char* label, u64 size, rhi::BufferUsage usage, rhi::BufferHandle& out) -> bool {
            rhi::BufferDesc bd{};
            bd.label = StringView(label);
            bd.size = size;
            bd.usage = usage | rhi::BufferUsage::CopyDst;
            auto bRes = device->CreateBuffer(bd);
            if (bRes.IsErr()) return false;
            out = bRes.Value();
            return true;
        };

        return makeBuf("P11.Inst", 65536u, rhi::BufferUsage::Vertex, instanceBuf) &&
               makeBuf("P11.Param", 16384u, rhi::BufferUsage::Vertex, inlineParamBuf) &&
               makeBuf("P11.MeshVB", 65536u, rhi::BufferUsage::Vertex, meshVb) &&
               makeBuf("P11.MeshIB16", 65536u, rhi::BufferUsage::Index, meshIb16) &&
               makeBuf("P11.MeshIB32", 65536u, rhi::BufferUsage::Index, meshIb32) &&
               makeBuf("P11.AnalyticGeomVB", 4096u, rhi::BufferUsage::Vertex, analyticGeomVb) &&
               makeBuf("P11.AnalyticGeomIB", 4096u, rhi::BufferUsage::Index, analyticGeomIb) &&
               makeBuf("P11.AnalyticBirth", 8u * sizeof(AnalyticBirthInstance64B), rhi::BufferUsage::Vertex,
                       analyticBirthBuf);
    }

    [[nodiscard]] rhi::TextureHandle MakeTex() noexcept {
        rhi::TextureDesc td{};
        td.label = StringView("P11.Sampled");
        td.dimension = rhi::TextureDimension::Dim2D;
        td.format = rhi::Format::RGBA8Unorm;
        td.extent = rhi::Extent3D{16u, 16u, 1u};
        td.mipLevels = 1u;
        td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        auto res = device->CreateTexture(td);
        return res.IsOk() ? res.Value() : rhi::TextureHandle{};
    }

    [[nodiscard]] BatchSubmitConfig MakeSubmitCfg() const noexcept {
        BatchSubmitConfig cfg{};
        cfg.device = device.Get();
        cfg.colorTarget = colorView;
        cfg.targetExtent = extent;
        cfg.instanceGpuBuffer = instanceBuf;
        cfg.inlineParamGpuBuffer = inlineParamBuf;
        cfg.meshVertexGpuBuffer = meshVb;
        cfg.meshIndex16GpuBuffer = meshIb16;
        cfg.meshIndex32GpuBuffer = meshIb32;
        return cfg;
    }
};

// ============================================================================
// P11-01: Separate 48B+4B / 20B / 64B Dual-Stream Bindings & Layout Checks
// ============================================================================
void TestP11DualStreams(TestContext& ctx) {
    TestAllocator alloc;
    {
        // Validate exact vertex layout helpers and cross-layout conflict rejection (material.md §2.1).
        const auto quadParamSpec = MakeInstance2DWithParamVertexLayout(0u, 1u);
        const auto analyticSpec = MakeAnalyticDualStreamVertexLayout(0u, 1u);
        NOVA_CHECK(ctx, ValidateInstance2DWithParamLayout(quadParamSpec.Desc()).IsOk());
        NOVA_CHECK(ctx, ValidateAnalyticDualStreamLayout(analyticSpec.Desc()).IsOk());

        // Inject Quad's [5, 1, Uint32, 0] into analytic layout -> MUST reject (conflicts with Float32x4 @ offset 32).
        AnalyticDualStreamVertexLayoutSpec badAnalytic = analyticSpec;
        badAnalytic.attributes[5] = rhi::VertexAttribute{5u, 1u, rhi::VertexFormat::Uint32, 0u};
        NOVA_CHECK(ctx, ValidateAnalyticDualStreamLayout(badAnalytic.Desc()).Code() == ErrorCode::InvalidArgument);

        // Inject Float32 on integer location 6 (birthStepLo) -> MUST reject.
        AnalyticDualStreamVertexLayoutSpec badInt = analyticSpec;
        badInt.attributes[6].format = rhi::VertexFormat::Float32;
        NOVA_CHECK(ctx, ValidateAnalyticDualStreamLayout(badInt.Desc()).Code() == ErrorCode::InvalidArgument);

        P11NullFixture fx;
        const bool fxOk = fx.Create(alloc.Context());
        NOVA_CHECK(ctx, fxOk);
        if (!fxOk) return;
        const auto texA = fx.MakeTex();

        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 64u, 128u, 128u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 64u, 128u, 128u).IsOk());
        g.SetDefaultPipelines(fx.quadPipe, fx.meshPipe);
        g.SetDefaultSampler(fx.sampler);

        // 1) 48B + 4B inline param stream
        DrawSubmitOptions inlineOpts{};
        inlineOpts.pipeline = fx.quadParamPipe;
        inlineOpts.usesInlineParamStream = true;
        inlineOpts.inlineParamWord = 0x00800080u;
        NOVA_CHECK(ctx, g.DrawImage(texA, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(0, 0), Vec2(32, 32)), 0.0f, 0.0f,
                                    0xFFFFFFFFu, inlineOpts)
                            .IsOk());

        // 2) 20B indexed mesh stream
        const Vertex2D triVerts[3] = {
            {0.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
            {10.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
            {0.0f, 10.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
        };
        const uint16_t triIdx[3] = {0u, 1u, 2u};
        Mesh2DData mesh{};
        mesh.vertices = Span<const Vertex2D>(triVerts, 3u);
        mesh.indices16 = Span<const uint16_t>(triIdx, 3u);
        mesh.texture = texA;
        mesh.pipeline = fx.meshPipe;
        NOVA_CHECK(ctx, g.DrawMesh(mesh).IsOk());

        // 3) 20B geometry + 64B analytic birth stream (8-slot regression from particle-analytic.md §4.2):
        //    zero instances -> skipped cleanly; contiguous slots (2, 1) + (3, 1) coalesce to (2, 2);
        //    non-contiguous slot (6, 2) breaks with BirthStream!
        AnalyticDrawDesc2D aZero{};
        aZero.geometryVertexBuffer = fx.analyticGeomVb;
        aZero.geometryVertexCount = 4u;
        aZero.geometryIndexBuffer = fx.analyticGeomIb;
        aZero.indexCount = 6u;
        aZero.birthBuffer = fx.analyticBirthBuf;
        aZero.birthBufferTotalBytes = 8u * sizeof(AnalyticBirthInstance64B);
        aZero.instanceCount = 0u;
        aZero.texture = texA;
        aZero.options.pipeline = fx.analyticPipe;
        NOVA_CHECK(ctx, g.DrawIndexedInstanced64B(aZero).IsOk());
        NOVA_CHECK(ctx, g.AnalyticPayloads().IsEmpty());

        // OOB birth byte offset (slot 7 + 2 instances = 9 > 8) -> rejected!
        AnalyticDrawDesc2D aOob = aZero;
        aOob.birthByteOffset = 7u * sizeof(AnalyticBirthInstance64B);
        aOob.instanceCount = 2u;
        NOVA_CHECK(ctx, g.DrawIndexedInstanced64B(aOob).Code() == ErrorCode::OutOfCapacity);

        // Valid contiguous slots 2 and 3 (coalesce into 1 draw of 2 instances), then gap to slot 6 (2 instances).
        AnalyticDrawDesc2D aSlot2 = aZero;
        aSlot2.birthByteOffset = 2u * sizeof(AnalyticBirthInstance64B);
        aSlot2.instanceCount = 1u;
        AnalyticDrawDesc2D aSlot3 = aZero;
        aSlot3.birthByteOffset = 3u * sizeof(AnalyticBirthInstance64B);
        aSlot3.instanceCount = 1u;
        AnalyticDrawDesc2D aSlot6 = aZero;
        aSlot6.birthByteOffset = 6u * sizeof(AnalyticBirthInstance64B);
        aSlot6.instanceCount = 2u;
        NOVA_CHECK(ctx, g.DrawIndexedInstanced64B(aSlot2).IsOk());
        NOVA_CHECK(ctx, g.DrawIndexedInstanced64B(aSlot3).IsOk());
        NOVA_CHECK(ctx, g.DrawIndexedInstanced64B(aSlot6).IsOk());

        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        // Expected batches: 1 (48B+4B) + 1 (20B) + 2 (64B: coalesced [2..3] + non-contiguous [6..7]) = 4 batches!
        NOVA_CHECK(ctx, batcher.Batches().Size() == 4u);
        NOVA_CHECK(ctx, batcher.Stats().instancedBatchCount == 1u);
        NOVA_CHECK(ctx, batcher.Stats().meshBatchCount == 1u);
        NOVA_CHECK(ctx, batcher.Stats().analyticBatchCount == 2u);
        NOVA_CHECK(ctx, batcher.Stats().analyticInstanceCount == 4u);
        NOVA_CHECK(ctx, batcher.Stats().inlineParamUploadBytes == 4u);
        NOVA_CHECK(ctx, batcher.Batches()[0].usesInlineParamStream);
        NOVA_CHECK(ctx, batcher.Batches()[2].kind == Draw2DKind::AnalyticIndexedInstanced64B &&
                            batcher.Batches()[2].analyticBirthByteOffset == 128u &&
                            batcher.Batches()[2].analyticInstanceCount == 2u);
        NOVA_CHECK(ctx, batcher.Batches()[3].breakReason == BatchBreakReason::BirthStream &&
                            batcher.Batches()[3].analyticBirthByteOffset == 384u &&
                            batcher.Batches()[3].analyticInstanceCount == 2u);

        // Submit through real NullDevice RHI command encoder to verify slot 0 + slot 1 binding validation!
        BatchSubmitConfig sc = fx.MakeSubmitCfg();
        const auto sub = batcher.SubmitToDevice(g, sc);
        NOVA_CHECK(ctx, sub.IsOk());
        if (sub.IsOk()) {
            NOVA_CHECK(ctx, sub.Value().drawCallsEncoded == 4u);
            NOVA_CHECK(ctx, fx.device->Stats().drawCalls == 1u && fx.device->Stats().drawIndexedCalls == 3u);
        }
        fx.device->CompleteAllSubmissions();
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ============================================================================
// P11-02: Composite Slots & Atomic Multi-Segment Reservation (Zero Half-Character)
// ============================================================================
void TestP11CompositeAndAtomicSegments(TestContext& ctx) {
    TestAllocator alloc;
    {
        P11NullFixture fx;
        const bool fxOk = fx.Create(alloc.Context());
        NOVA_CHECK(ctx, fxOk);
        if (!fxOk) return;
        const auto tex = fx.MakeTex();

        // --- Part A: CompositeSlotTable2D ---
        CompositeSlotTable2D slots;
        NOVA_CHECK(ctx, slots.Initialize(alloc.Context(), 8u).IsOk());
        CompositeSlotDesc2D d1{};
        d1.worldKey = 1u;
        d1.deviceEpoch = fx.device->GetEpoch();
        d1.extent = {256u, 256u};
        d1.dpr = 1.0f;
        const auto s1 = slots.AcquireSlot(d1);
        const auto s2 = slots.AcquireSlot(d1);
        NOVA_CHECK(ctx, s1.IsOk() && s2.IsOk());
        if (s1.IsErr() || s2.IsErr()) return;
        // Both have null physical handles initially, yet MUST NOT falsely batch together (presentation-plan.md §3)!
        NOVA_CHECK(ctx, !slots.CanBatchTogether(s1.Value().slotId, s2.Value().slotId));
        NOVA_CHECK(ctx, slots.CanBatchTogether(s1.Value().slotId, s1.Value().slotId));

        // Verify Batcher2D separates draws targeting distinct unresolved composite slots!
        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 32u, 64u, 64u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 32u, 64u, 64u).IsOk());
        g.SetDefaultPipelines(fx.quadPipe, fx.meshPipe);
        g.SetDefaultSampler(fx.sampler);
        DrawSubmitOptions o1{};
        o1.compositeSlotId = s1.Value().slotId;
        DrawSubmitOptions o2{};
        o2.compositeSlotId = s2.Value().slotId;
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(0, 0), Vec2(16, 16)), 0.0f, 0.0f,
                                    0xFFFFFFFFu, o1)
                            .IsOk());
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(0, 0), Vec2(16, 16)), 0.0f, 0.0f,
                                    0xFFFFFFFFu, o2)
                            .IsOk());
        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 2u &&
                            batcher.Batches()[1].breakReason == BatchBreakReason::CompositeSlot);

        // Publish backing, pin reader, block resize & retire until reader released AND GPU fence completes.
        const auto pub = slots.PublishPhysicalBacking(s1.Value().slotId, s1.Value().generation, fx.device->GetEpoch(),
                                                      fx.colorTex, fx.colorView, 1001u, 1u);
        NOVA_CHECK(ctx, pub.IsOk() && pub.Value().contentVersion == 1u);
        NOVA_CHECK(ctx, slots.AcquireReader(s1.Value().slotId, s1.Value().generation, 1u).IsOk());
        NOVA_CHECK(ctx, slots.ResizeSlot(s1.Value().slotId, s1.Value().generation, {512u, 512u}, 2.0f).Code() ==
                            ErrorCode::InvalidState);

        BatchSubmitConfig sc = fx.MakeSubmitCfg();
        const auto realSub = batcher.SubmitToDevice(g, sc);
        NOVA_CHECK(ctx, realSub.IsOk() && realSub.Value().lastSubmissionToken.IsValid());
        if (realSub.IsErr()) return;
        const rhi::SubmissionToken liveFence = realSub.Value().lastSubmissionToken;
        NOVA_CHECK(ctx, slots.RequestRetire(s1.Value().slotId, s1.Value().generation, liveFence).IsOk());
        NOVA_CHECK(ctx, slots.PollRetirements(*fx.device.Get()) == 0u); // Reader still active
        NOVA_CHECK(ctx, slots.ReleaseReader(s1.Value().slotId, s1.Value().generation).IsOk());
        NOVA_CHECK(ctx, slots.PollRetirements(*fx.device.Get()) == 0u); // GPU fence still pending
        fx.device->CompleteSubmissionsUpTo(liveFence.value);
        NOVA_CHECK(ctx, slots.PollRetirements(*fx.device.Get()) == 1u); // Now reclaimed cleanly!

        // --- Part B: Atomic Multi-Segment Reservation (Last-Segment Failure -> Zero Half-Character) ---
        g.BeginFrame();
        // Pre-submit 1 existing unrelated sprite (must remain completely untouched on failed character submit!).
        NOVA_CHECK(ctx, g.DrawImage(tex, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(0, 0), Vec2(8, 8)), 0.0f, 0.0f,
                                    0xFFFFFFFFu)
                            .IsOk());
        const size_t baselineItems = g.Items().Size();
        const size_t baselineVerts = g.MeshVertices().Size();

        // Build a 4-segment character (each segment = 4 verts, 6 indices = 16 verts total).
        const Vertex2D quadVerts[4] = {
            {0.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
            {10.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
            {10.0f, 10.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
            {0.0f, 10.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
        };
        const uint16_t quadIdx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
        const uint16_t badIdx[6] = {0u, 1u, 2u, 0u, 2u, 99u}; // OOB vertex index in last segment!

        MultiSegmentEntry2D charSegs[4]{};
        for (int i = 0; i < 4; ++i) {
            charSegs[i].kind = Draw2DKind::IndexedMesh20B;
            charSegs[i].mesh.vertices = Span<const Vertex2D>(quadVerts, 4u);
            charSegs[i].mesh.indices16 = Span<const uint16_t>(quadIdx, 6u);
            charSegs[i].mesh.texture = tex;
            charSegs[i].mesh.pipeline = fx.meshPipe;
            charSegs[i].options.sortingGroupId = 10u;
            charSegs[i].options.partOrder = static_cast<uint32_t>(i);
        }

        // Failure case 1: Hard vertex cap allows 3 segments (12 verts) but rejects the 4th (16 > 14)!
        Graphics2DFrameLimits tightLimits{};
        tightLimits.maxVertices = 14u;
        g.SetFrameLimits(tightLimits);
        const auto capFail = g.SubmitSegmentsAtomic(Span<const MultiSegmentEntry2D>(charSegs, 4u));
        NOVA_CHECK(ctx, capFail.Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, g.Items().Size() == baselineItems && g.MeshVertices().Size() == baselineVerts &&
                            g.MeshIndices16().IsEmpty() && g.MeshPayloads().IsEmpty());

        // Failure case 2: Unlimited capacity, but LAST segment (index 3) has invalid index 99 -> zero half-character!
        g.SetFrameLimits(Graphics2DFrameLimits{});
        charSegs[3].mesh.indices16 = Span<const uint16_t>(badIdx, 6u);
        const auto idxFail = g.SubmitSegmentsAtomic(Span<const MultiSegmentEntry2D>(charSegs, 4u));
        NOVA_CHECK(ctx, idxFail.Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, g.Items().Size() == baselineItems && g.MeshVertices().Size() == baselineVerts &&
                            g.MeshIndices16().IsEmpty() && g.MeshPayloads().IsEmpty());

        // Failure case 3: 4th segment is AnalyticIndexedInstanced64B with OOB birth range -> zero half-character!
        charSegs[3].kind = Draw2DKind::AnalyticIndexedInstanced64B;
        charSegs[3].analytic.geometryVertexBuffer = fx.analyticGeomVb;
        charSegs[3].analytic.geometryVertexCount = 4u;
        charSegs[3].analytic.geometryIndexBuffer = fx.analyticGeomIb;
        charSegs[3].analytic.indexCount = 6u;
        charSegs[3].analytic.birthBuffer = fx.analyticBirthBuf;
        charSegs[3].analytic.birthBufferTotalBytes = 512u;
        charSegs[3].analytic.birthByteOffset = 512u;
        charSegs[3].analytic.instanceCount = 1u;
        const auto analyticFail = g.SubmitSegmentsAtomic(Span<const MultiSegmentEntry2D>(charSegs, 4u));
        NOVA_CHECK(ctx, analyticFail.Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, g.Items().Size() == baselineItems && g.MeshVertices().Size() == baselineVerts &&
                            g.MeshIndices16().IsEmpty() && g.AnalyticPayloads().IsEmpty());

        // Recovery retry: fix 4th segment -> all 4 segments commit cleanly!
        charSegs[3].kind = Draw2DKind::IndexedMesh20B;
        charSegs[3].mesh.indices16 = Span<const uint16_t>(quadIdx, 6u);
        const auto okSubmit = g.SubmitSegmentsAtomic(Span<const MultiSegmentEntry2D>(charSegs, 4u));
        NOVA_CHECK(ctx, okSubmit.IsOk() && okSubmit.Value() == 4u);
        NOVA_CHECK(ctx, g.Items().Size() == baselineItems + 4u && g.MeshVertices().Size() == 16u &&
                            g.MeshIndices16().Size() == 24u);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ============================================================================
// P11-03: V02 Material Overrides, Param Pages (1, 3, 1 batches) & OOB Zero Upload
// ============================================================================
void TestP11V02MaterialParamPages(TestContext& ctx) {
    TestAllocator alloc;
    {
        // --- Part A: Exact material.md §2.3 inline packing & override priority ---
        const MaterialInlineFields2D base{0.0f, 0.0f, 1.0f, 0u};
        const auto defaultWord = ResolveMaterialInlineWord2D(base, nullptr, nullptr);
        NOVA_CHECK(ctx, defaultWord.IsOk() && defaultWord.Value() == 0x00FF0000u);

        MaterialPropertyBlock2D rendererBlock{};
        rendererBlock.SetFlash(0.5f);
        rendererBlock.SetOpacity(0.5f);
        const auto rendererWord = ResolveMaterialInlineWord2D(base, &rendererBlock, nullptr);
        NOVA_CHECK(ctx, rendererWord.IsOk() && rendererWord.Value() == 0x00800080u);

        // Index block overrides dissolve=0.25 -> flash returns to 0, opacity returns to 1 -> 0x00FF4000!
        MaterialPropertyBlock2D indexBlock{};
        indexBlock.SetDissolve(0.25f);
        const auto indexWord = ResolveMaterialInlineWord2D(base, &rendererBlock, &indexBlock);
        NOVA_CHECK(ctx, indexWord.IsOk() && indexWord.Value() == 0x00FF4000u);

        // Clear index block -> restores 0x00800080; clear both -> 0x00FF0000.
        indexBlock.Clear();
        const auto afterIndexClear = ResolveMaterialInlineWord2D(base, &rendererBlock, &indexBlock);
        NOVA_CHECK(ctx, afterIndexClear.IsOk() && afterIndexClear.Value() == 0x00800080u);
        rendererBlock.Clear();
        const auto afterBothClear = ResolveMaterialInlineWord2D(base, &rendererBlock, &indexBlock);
        NOVA_CHECK(ctx, afterBothClear.IsOk() && afterBothClear.Value() == 0x00FF0000u);

        // Mutual exclusion & invalid inputs.
        MaterialPropertyBlock2D conflictBlock{};
        conflictBlock.SetFlash(0.25f);
        conflictBlock.SetRawWord(0x12345678u);
        NOVA_CHECK(ctx, ResolveMaterialInlineWord2D(base, &conflictBlock, nullptr).Code() == ErrorCode::InvalidArgument);
        MaterialInlineFields2D badStyle{0.0f, 0.0f, 1.0f, 2u};
        NOVA_CHECK(ctx, PackMaterialInlineWord2D(badStyle).Code() == ErrorCode::InvalidArgument);
        MaterialInlineFields2D nanFlash{std::nanf(""), 0.0f, 1.0f, 0u};
        NOVA_CHECK(ctx, PackMaterialInlineWord2D(nanFlash).Code() == ErrorCode::InvalidArgument);

        // Verify Screen blend state exact factors (material.md §5).
        const rhi::BlendState screenBs = MakeBlendState2D(BlendMode2D::Screen);
        NOVA_CHECK(ctx, screenBs.enabled && screenBs.color.srcFactor == rhi::BlendFactor::One &&
                            screenBs.color.dstFactor == rhi::BlendFactor::OneMinusSrcColor &&
                            screenBs.alpha.srcFactor == rhi::BlendFactor::One &&
                            screenBs.alpha.dstFactor == rhi::BlendFactor::OneMinusSrcAlpha);

        // --- Part B: SelectTextureSlotVariant K=2 with FS limit 4 - 1(mask) - 1(param page) ---
        const uint32_t published[4] = {1u, 2u, 4u, 8u};
        TextureVariantSelection sel{};
        NOVA_CHECK(ctx, SelectTextureSlotVariant(4u, 2u, Span<const uint32_t>(published, 4u), sel).IsOk());
        NOVA_CHECK(ctx, sel.selectedK == 2u && sel.availableSlots == 2u);

        // --- Part C: V02 100 Instances Flash-White -> 1, 3, 1 Batches + Exact Upload Bytes + OOB Zero Upload ---
        P11NullFixture fx;
        const bool fxOk = fx.Create(alloc.Context());
        NOVA_CHECK(ctx, fxOk);
        if (!fxOk) return;
        const auto sourceTex = fx.MakeTex();
        const auto maskTexA = fx.MakeTex();
        const auto maskTexB = fx.MakeTex();

        MaterialSlotTable2D matTable;
        NOVA_CHECK(ctx, matTable.Initialize(alloc.Context(), 16u).IsOk());
        CustomMaterialDesc2D matA{};
        matA.deviceEpoch = fx.device->GetEpoch();
        matA.pipeline = fx.quadParamPipe;
        matA.fixedTextureCount = 1u;
        matA.fixedTextures[0].texture = maskTexA;
        matA.fixedTextures[0].sampler = fx.sampler;
        matA.blendMode = BlendMode2D::PremultipliedAlpha;
        const auto matIdA = matTable.RegisterOrFind(matA);
        const auto matIdADup = matTable.RegisterOrFind(matA); // Deduplicated -> zero material duplication!
        NOVA_CHECK(ctx, matIdA.IsOk() && matIdADup.IsOk() && matIdA.Value() == matIdADup.Value());

        CustomMaterialDesc2D matB = matA;
        matB.fixedTextures[0].texture = maskTexB;
        const auto matIdB = matTable.RegisterOrFind(matB);
        NOVA_CHECK(ctx, matIdB.IsOk() && matIdB.Value() != matIdA.Value());

        // Create 2x128 RGBA32F param page (32 B/row, 4096 B capacity).
        MaterialParamPagePool2D paramPool;
        NOVA_CHECK(ctx, paramPool.Initialize(alloc.Context(), 8u).IsOk());
        MaterialParamPageDesc2D pDesc{};
        pDesc.deviceEpoch = fx.device->GetEpoch();
        pDesc.frameSlot = 0u;
        pDesc.widthTexels = 2u;
        pDesc.heightRows = 128u;
        pDesc.rowStrideBytes = 32u;
        const auto page1Res = paramPool.CreatePage(pDesc);
        NOVA_CHECK(ctx, page1Res.IsOk());
        if (page1Res.IsErr()) return;
        const uint32_t page1Id = page1Res.Value();

        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 128u, 64u, 64u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 128u, 64u, 64u).IsOk());
        g.SetDefaultPipelines(fx.quadParamPipe, fx.meshPipe);
        g.SetDefaultSampler(fx.sampler);

        // 1) Inline 48B+4B mode: 100 instances -> 1 batch, 5200 B!
        g.BeginFrame();
        for (uint32_t i = 0u; i < 100u; ++i) {
            MaterialInlineFields2D f{static_cast<float>(i) / 99.0f, 0.0f, 1.0f, 0u};
            const auto word = PackMaterialInlineWord2D(f);
            NOVA_CHECK(ctx, word.IsOk());
            DrawSubmitOptions opts{};
            opts.pipeline = fx.quadParamPipe;
            opts.materialBindingId = matIdA.Value();
            opts.blendMode = static_cast<uint8_t>(BlendMode2D::PremultipliedAlpha);
            opts.usesInlineParamStream = true;
            opts.inlineParamWord = word.Value();
            NOVA_CHECK(ctx, g.DrawImage(sourceTex, Rect2(Vec2(0, 0), Vec2(1, 1)),
                                        Rect2(Vec2(static_cast<float>(i) * 4.0f, 0.0f), Vec2(32, 32)), 0.0f, 0.0f,
                                        0xFFFFFFFFu, opts)
                                .IsOk());
        }
        BatcherConfig cfgInline{};
        cfgInline.maxTextureSlots = sel.selectedK;
        NOVA_CHECK(ctx, batcher.Compile(g, cfgInline).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 1u && batcher.Stats().uploadBytes == 5200u);

        // 2) Paged mode (3 frames: initial -> middle swap -> restored = 1, 3, 1 batches!).
        auto runPagedFrame = [&](int swappedIndex, bool injectOobRow100) -> Result<void> {
            g.BeginFrame();
            NOVA_CHECK(ctx, paramPool.TryRecyclePage(page1Id, *fx.device.Get(), 0u).IsOk());
            NOVA_CHECK(ctx, paramPool.BeginCandidateFrame(fx.device->GetEpoch(), 0u).IsOk());
            MaterialParamRowRef2D refs[100]{};
            for (uint32_t i = 0u; i < 100u; ++i) {
                float rowData[8] = {static_cast<float>(i) / 99.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
                const auto r = paramPool.ReserveRowOnPage(
                    page1Id, Span<const uint8_t>(reinterpret_cast<const uint8_t*>(rowData), sizeof(rowData)));
                if (r.IsErr()) return r.GetError();
                refs[i] = r.Value();
            }
            // Check hand-calculated offsets for instances 0, 49, 99: 0, 1568, 3168 (material.md §4.2)!
            NOVA_CHECK(ctx, refs[0].byteOffset == 0u && refs[49].byteOffset == 1568u && refs[99].byteOffset == 3168u);

            for (uint32_t i = 0u; i < 100u; ++i) {
                DrawSubmitOptions opts{};
                opts.pipeline = fx.quadParamPipe;
                opts.materialBindingId = (static_cast<int>(i) == swappedIndex) ? matIdB.Value() : matIdA.Value();
                opts.blendMode = static_cast<uint8_t>(BlendMode2D::PremultipliedAlpha);
                opts.usesParamPage = true;
                opts.usesInlineParamStream = true;
                opts.paramPageId = refs[i].pageId;
                opts.paramPageGeneration = refs[i].pageGeneration;
                opts.paramPageEpoch = refs[i].deviceEpoch;
                opts.paramRowIndex = (injectOobRow100 && i == 99u) ? 100u : refs[i].rowIndex;
                const auto drawRes =
                    g.DrawImage(sourceTex, Rect2(Vec2(0, 0), Vec2(1, 1)),
                                Rect2(Vec2(static_cast<float>(i) * 4.0f, 0.0f), Vec2(32, 32)), 0.0f, 0.0f, 0xFFFFFFFFu,
                                opts);
                if (drawRes.IsErr()) return drawRes;
            }
            BatcherConfig cfg{};
            cfg.maxTextureSlots = sel.selectedK;
            cfg.paramPages = &paramPool;
            cfg.expectedDeviceEpoch = fx.device->GetEpoch();
            const Result<void> compiled = batcher.Compile(g, cfg);
            if (compiled.IsErr()) {
                paramPool.RollbackCandidateFrame();
                return compiled;
            }
            return paramPool.CommitCandidateFrame();
        };

        // Frame 1: 1 batch, exact 8400 B (4800 inst + 400 rowIdx + 3200 paramPage).
        NOVA_CHECK(ctx, runPagedFrame(-1, false).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 1u && batcher.Stats().uploadBytes == 8400u &&
                            batcher.Stats().paramPageUploadBytes == 3200u);

        // Frame 2: swap mask on instance #49 -> 3 batches: [0,49), [49,50), [50,100), break reason = Material!
        NOVA_CHECK(ctx, runPagedFrame(49, false).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 3u);
        NOVA_CHECK(ctx, batcher.Batches()[0].elementCount == 49u && batcher.Batches()[1].elementCount == 1u &&
                            batcher.Batches()[2].elementCount == 50u);
        NOVA_CHECK(ctx, batcher.Batches()[1].breakReason == BatchBreakReason::Material &&
                            batcher.Batches()[2].breakReason == BatchBreakReason::Material &&
                            batcher.Stats().BreakCount(BatchBreakReason::Material) == 2u);

        // Frame 3: restore mask on #49 -> back to 1 batch (1, 3, 1)!
        NOVA_CHECK(ctx, runPagedFrame(-1, false).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 1u && batcher.Stats().uploadBytes == 8400u);

        // Frame 4: OOB param page read (rowIndex = 100 when only 100 rows [0..99] written, inside pageHeight=128)
        //          -> preflight REJECTS with OutOfCapacity and ZERO upload bytes!
        const auto oobRes = runPagedFrame(-1, true);
        NOVA_CHECK(ctx, oobRes.Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, batcher.Batches().IsEmpty() && batcher.Stats().uploadBytes == 0u);
        FixedArray<MaterialParamUploadRange2D, 4> dirtyAfterRollback{};
        uint64_t dirtyBytesAfterRollback = 999u;
        const auto dirtyCnt = paramPool.CollectUploadRanges(dirtyAfterRollback.AsSpan(), &dirtyBytesAfterRollback);
        NOVA_CHECK(ctx, dirtyCnt.IsOk() && dirtyCnt.Value() == 0u && dirtyBytesAfterRollback == 0u);

        // Frame 5: Page height 64 spill -> 2 batches: 64 + 36 with BatchBreakReason::ParamPage!
        MaterialParamPagePool2D spillPool;
        NOVA_CHECK(ctx, spillPool.Initialize(alloc.Context(), 8u).IsOk());
        MaterialParamPageDesc2D p64 = pDesc;
        p64.heightRows = 64u;
        const auto sp1 = spillPool.CreatePage(p64);
        const auto sp2 = spillPool.CreatePage(p64);
        NOVA_CHECK(ctx, sp1.IsOk() && sp2.IsOk());
        NOVA_CHECK(ctx, spillPool.BeginCandidateFrame(fx.device->GetEpoch(), 0u).IsOk());
        g.BeginFrame();
        for (uint32_t i = 0u; i < 100u; ++i) {
            float rowData[8] = {static_cast<float>(i), 0, 1, 0, 0, 0, 0, 0};
            const auto r = spillPool.ReserveRowAuto(
                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(rowData), sizeof(rowData)), sp1.Value());
            NOVA_CHECK(ctx, r.IsOk());
            if (r.IsErr()) break;
            DrawSubmitOptions opts{};
            opts.pipeline = fx.quadParamPipe;
            opts.materialBindingId = matIdA.Value();
            opts.usesParamPage = true;
            opts.usesInlineParamStream = true;
            opts.paramPageId = r.Value().pageId;
            opts.paramPageGeneration = r.Value().pageGeneration;
            opts.paramPageEpoch = r.Value().deviceEpoch;
            opts.paramRowIndex = r.Value().rowIndex;
            NOVA_CHECK(ctx, g.DrawImage(sourceTex, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(0, 0), Vec2(16, 16)), 0.0f,
                                        0.0f, 0xFFFFFFFFu, opts)
                                .IsOk());
        }
        BatcherConfig spillCfg{};
        spillCfg.maxTextureSlots = sel.selectedK;
        spillCfg.paramPages = &spillPool;
        spillCfg.expectedDeviceEpoch = fx.device->GetEpoch();
        NOVA_CHECK(ctx, batcher.Compile(g, spillCfg).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 2u && batcher.Batches()[0].elementCount == 64u &&
                            batcher.Batches()[1].elementCount == 36u &&
                            batcher.Batches()[1].breakReason == BatchBreakReason::ParamPage);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ============================================================================
// P11-04: V06 Nested SortingGroups, Axial Tie-Break, Slot Interleaving & Scale
// ============================================================================
void TestP11V06SortingGroups(TestContext& ctx) {
    TestAllocator alloc;
    {
        // Exact order-mask.md §3 walkthrough:
        // Parts indexed 0..8:
        //   0: AC (A cloak), 1: AT (A torso), 2: AW (A weapon), 3: AH (A hand),
        //   4: G (loose grass, Y=110),
        //   5: BC (B cloak), 6: BT (B torso), 7: BW (B weapon), 8: BH (B hand).
        SortingDomain2D sorter;
        NOVA_CHECK(ctx, sorter.Initialize(alloc.Context(), 32u, 64u).IsOk());

        auto runWalkthrough = [&](float aY, float bY, bool bcSortAtRoot, bool cullG, bool reverseInput,
                                  const uint32_t* expectedIds, size_t expectedCount) {
            SortingDomainDesc2D dom{};
            dom.canvasId = 1u;
            dom.viewportId = 1u;
            dom.rootSortMode = SortingMode2D::LocalAxisProjection;
            dom.rootAxis = SortAxis2D{0.0f, 1.0f}; // Positive Y axis

            // Groups: 1=A, 2=AC(child of A), 3=B, 4=BC(child of B, clipChain=77).
            SortingGroupNode2D groups[4]{};
            groups[0] = SortingGroupNode2D{1u, 0u, 2, 0, SortingMode2D::NormalPainterOrder, {0, 1}, YSortRange2D{},
                                           {0, aY}, 0.0f, SourceOrderKey2D{10u, 0u, 0u}, 11u, true, false};
            groups[1] = SortingGroupNode2D{2u, 1u, 2, -1, SortingMode2D::NormalPainterOrder, {0, 1}, YSortRange2D{},
                                           {0, aY}, 0.0f, SourceOrderKey2D{10u, 1u, 0u}, 0u, true, false};
            groups[2] = SortingGroupNode2D{3u, 0u, 2, 0, SortingMode2D::NormalPainterOrder, {0, 1}, YSortRange2D{},
                                           {0, bY}, 0.0f, SourceOrderKey2D{20u, 0u, 0u}, 77u, true, false};
            groups[3] = SortingGroupNode2D{4u, 3u, 2, -1, SortingMode2D::NormalPainterOrder, {0, 1}, YSortRange2D{},
                                           {0, bY}, 0.0f, SourceOrderKey2D{20u, 1u, 0u}, 0u, true, bcSortAtRoot};

            SortingLeafItem2D leaves[9]{};
            // A parts
            leaves[0] = SortingLeafItem2D{0u, 2u, 2, 0, {0, aY}, 0.0f, {10u, 1u, 1u}, 0u, 0u, false, true}; // AC
            leaves[1] = SortingLeafItem2D{1u, 1u, 2, 0, {0, aY}, 0.0f, {10u, 2u, 0u}, 0u, 0u, false, true}; // AT
            leaves[2] = SortingLeafItem2D{2u, 1u, 2, 0, {0, aY}, 0.0f, {10u, 2u, 1u}, 0u, 0u, false, true}; // AW
            leaves[3] = SortingLeafItem2D{3u, 1u, 2, 0, {0, aY}, 0.0f, {10u, 2u, 2u}, 0u, 0u, false, true}; // AH
            // Grass G (loose at root)
            leaves[4] = SortingLeafItem2D{4u, 0u, 2, 0, {0, 110.0f}, 0.0f, {30u, 0u, 0u}, 0u, 0u, false, !cullG};
            // B parts
            leaves[5] = SortingLeafItem2D{5u, 4u, 2, 0, {0, bY}, 0.0f, {20u, 1u, 1u}, 0u, 0u, false, true}; // BC
            leaves[6] = SortingLeafItem2D{6u, 3u, 2, 0, {0, bY}, 0.0f, {20u, 2u, 0u}, 0u, 0u, false, true}; // BT
            leaves[7] = SortingLeafItem2D{7u, 3u, 2, 0, {0, bY}, 0.0f, {20u, 2u, 1u}, 0u, 0u, false, true}; // BW
            leaves[8] = SortingLeafItem2D{8u, 3u, 2, 0, {0, bY}, 0.0f, {20u, 2u, 2u}, 0u, 0u, false, true}; // BH

            if (reverseInput) {
                for (size_t i = 0u; i < 4u; ++i) {
                    SortingLeafItem2D tmp = leaves[i];
                    leaves[i] = leaves[8u - i];
                    leaves[8u - i] = tmp;
                }
            }

            NOVA_CHECK(ctx, sorter.BuildPlan(dom, Span<const SortingGroupNode2D>(groups, 4u),
                                             Span<const SortingLeafItem2D>(leaves, 9u))
                                .IsOk());
            NOVA_CHECK(ctx, sorter.Entries().Size() == expectedCount);
            if (sorter.Entries().Size() == expectedCount) {
                for (size_t i = 0u; i < expectedCount; ++i) {
                    NOVA_CHECK(ctx, sorter.Entries()[i].itemIndex == expectedIds[i]);
                    NOVA_CHECK(ctx, sorter.Entries()[i].orderedSeq == static_cast<uint32_t>(i + 1u));
                }
            }
        };

        // Row 1: A.Y=100, B.Y=120 -> AC AT AW AH · G · BC BT BW BH (AW=seq 3, AH=seq 4)
        const uint32_t row1[9] = {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
        runWalkthrough(100.0f, 120.0f, false, false, false, row1, 9u);
        const uint64_t hashRow1Normal = sorter.OrderHash();
        // Shuffled/reversed worker input order MUST yield identical sequence and identical OrderHash!
        runWalkthrough(100.0f, 120.0f, false, false, true, row1, 9u);
        NOVA_CHECK(ctx, sorter.OrderHash() == hashRow1Normal);

        // Culling G shifts BC rank from 6 to 5 without changing BC's SourceOrderKey2D!
        const uint32_t row1NoG[8] = {0u, 1u, 2u, 3u, 5u, 6u, 7u, 8u};
        runWalkthrough(100.0f, 120.0f, false, true, false, row1NoG, 8u);
        NOVA_CHECK(ctx, sorter.Entries()[4].orderedSeq == 5u &&
                            sorter.Entries()[4].sourceOrder == (SourceOrderKey2D{20u, 1u, 1u}));

        // Row 2: A.Y=120, B.Y=100 -> BC BT BW BH · G · AC AT AW AH
        const uint32_t row2[9] = {5u, 6u, 7u, 8u, 4u, 0u, 1u, 2u, 3u};
        runWalkthrough(120.0f, 100.0f, false, false, false, row2, 9u);

        // Row 3: A.Y=110, B.Y=110 -> tie-break by creation 10, 20, 30 -> AC AT AW AH · BC BT BW BH · G
        const uint32_t row3[9] = {0u, 1u, 2u, 3u, 5u, 6u, 7u, 8u, 4u};
        runWalkthrough(110.0f, 110.0f, false, false, false, row3, 9u);

        // Row 4: BC sortAtRoot=true -> BC · AC AT AW AH · BT BW BH · G (and BC still preserves explicit clipChain 77!)
        const uint32_t row4[9] = {5u, 0u, 1u, 2u, 3u, 6u, 7u, 8u, 4u};
        runWalkthrough(110.0f, 110.0f, true, false, false, row4, 9u);
        NOVA_CHECK(ctx, sorter.Entries()[0].itemIndex == 5u && sorter.Entries()[0].effectiveClipChainId == 77u);

        // --- Negative checks: cycle, duplicate key, zero axis, out-of-order plan to Batcher2D ---
        SortingDomainDesc2D simpleDom{};
        SortingGroupNode2D cyclic[2]{};
        cyclic[0] = SortingGroupNode2D{1u, 2u, 0, 0, SortingMode2D::NormalPainterOrder, {0, 1}, YSortRange2D{},
                                       {0, 0}, 0, {1, 0, 0}};
        cyclic[1] = SortingGroupNode2D{2u, 1u, 0, 0, SortingMode2D::NormalPainterOrder, {0, 1}, YSortRange2D{},
                                       {0, 0}, 0, {2, 0, 0}};
        NOVA_CHECK(ctx, sorter.BuildPlan(simpleDom, Span<const SortingGroupNode2D>(cyclic, 2u),
                                         Span<const SortingLeafItem2D>{})
                            .Code() == ErrorCode::InvalidArgument);

        SortingLeafItem2D dupLeaves[2]{};
        dupLeaves[0] = SortingLeafItem2D{0u, 0u, 0, 0, {0, 0}, 0.0f, {5u, 1u, 0u}, 0u, 0u, false, true};
        dupLeaves[1] = SortingLeafItem2D{1u, 0u, 0, 0, {0, 0}, 0.0f, {5u, 1u, 0u}, 0u, 0u, false, true};
        NOVA_CHECK(ctx, sorter.BuildPlan(simpleDom, Span<const SortingGroupNode2D>{},
                                         Span<const SortingLeafItem2D>(dupLeaves, 2u))
                            .Code() == ErrorCode::InvalidArgument);

        NOVA_CHECK(ctx, NormalizeSortAxis2D(0.0f, 0.0f).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, NormalizeSortAxis2D(std::nanf(""), 1.0f).Code() == ErrorCode::InvalidArgument);

        // Out-of-order orderedSeq MUST be rejected by Batcher2D::CompileOrdered!
        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 16u, 16u, 16u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 16u, 16u, 16u).IsOk());
        const rhi::TextureHandle t = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);
        NOVA_CHECK(ctx, g.DrawImage(t, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(0, 0), Vec2(10, 10)), 0, 0, 0xFFFFFFFFu)
                            .IsOk());
        NOVA_CHECK(ctx, g.DrawImage(t, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(0, 0), Vec2(10, 10)), 0, 0, 0xFFFFFFFFu)
                            .IsOk());
        OrderedDrawEntry2D badEntries[2]{};
        badEntries[0].orderedSeq = 2u;
        badEntries[0].itemIndex = 0u;
        badEntries[1].orderedSeq = 1u; // Out-of-order!
        badEntries[1].itemIndex = 1u;
        OrderedSegment2D badSeg{};
        badSeg.firstEntry = 0u;
        badSeg.entryCount = 2u;
        badSeg.firstSeq = 2u;
        badSeg.lastSeq = 1u;
        OrderedDrawPlanView2D badPlan{simpleDom, Span<const OrderedDrawEntry2D>(badEntries, 2u),
                                      Span<const OrderedSegment2D>(&badSeg, 1u), 1u};
        NOVA_CHECK(ctx, batcher.CompileOrdered(g, badPlan, BatcherConfig{}).Code() == ErrorCode::InvalidArgument);

        // --- Scale test: 50,000 transparent items sorted via iterative merge sort ---
        Array<SortingLeafItem2D> bigLeaves(alloc.Context());
        NOVA_CHECK(ctx, bigLeaves.Reserve(50000u));
        for (uint32_t i = 0u; i < 50000u; ++i) {
            SortingLeafItem2D lf{};
            lf.itemIndex = i;
            lf.sortingLayer = 0;
            lf.orderInLayer = static_cast<int16_t>((49999u - i) % 100u);
            lf.sourceOrder = SourceOrderKey2D{static_cast<uint64_t>(50000u - i), 0u, 0u};
            lf.visible = true;
            (void)bigLeaves.TryPushBack(lf);
        }
        NOVA_CHECK(ctx, sorter.BuildPlan(simpleDom, Span<const SortingGroupNode2D>{}, bigLeaves.AsSpan()).IsOk());
        NOVA_CHECK(ctx, sorter.Entries().Size() == 50000u && sorter.Entries()[0].effectiveOrder == 0 &&
                            sorter.Entries()[49999].effectiveOrder == 99 &&
                            sorter.Entries()[49999].orderedSeq == 50000u);
        // Sibling duplicate SourceOrderKey2D between a group and a sibling leaf MUST be rejected.
        {
            SortingGroupNode2D dupGrp{};
            dupGrp.groupId = 99u;
            dupGrp.parentGroupId = 0u;
            dupGrp.sourceOrder = SourceOrderKey2D{777u, 1u, 0u};
            SortingLeafItem2D dupLeaf{};
            dupLeaf.itemIndex = 0u;
            dupLeaf.parentGroupId = 0u;
            dupLeaf.sourceOrder = SourceOrderKey2D{777u, 1u, 0u};
            NOVA_CHECK(ctx, sorter.BuildPlan(simpleDom, Span<const SortingGroupNode2D>(&dupGrp, 1u),
                                             Span<const SortingLeafItem2D>(&dupLeaf, 1u))
                                    .Code() == ErrorCode::InvalidArgument);
        }
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ============================================================================
// P11-05: V08 SpriteMask Sweep-Line, Stencil Table, Soft Edge, Exhaustion & 65,537 Clips
// ============================================================================
void TestP11V08MasksAndStencil(TestContext& ctx) {
    TestAllocator alloc;
    {
        // --- Part A: Exact order-mask.md §4 4-point truth table ---
        // M1: [0, 20) x [0, 20), range [1, 3]
        // M2: [10, 30) x [0, 20), range [3, 5]
        // Parent clip: [0, 40) x [0, 20)
        // Points: P0=(5,10) M1-only, P1=(15,10) overlap, P2=(25,10) M2-only, P3=(35,10) outside.
        SpriteMaskDef2D m1{};
        m1.maskId = 1u;
        m1.hasCustomRange = true;
        m1.backLayer = 0;
        m1.backOrder = 1;
        m1.frontLayer = 0;
        m1.frontOrder = 3;
        m1.boundsRect = Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f));
        m1.alphaThreshold = 0.5f;

        SpriteMaskDef2D m2{};
        m2.maskId = 2u;
        m2.hasCustomRange = true;
        m2.backLayer = 0;
        m2.backOrder = 3;
        m2.frontLayer = 0;
        m2.frontOrder = 5;
        m2.boundsRect = Rect2(Vec2(10.0f, 0.0f), Vec2(20.0f, 20.0f));
        m2.alphaThreshold = 0.5f;

        const Vec2 pts[4] = {Vec2(5.0f, 10.0f), Vec2(15.0f, 10.0f), Vec2(25.0f, 10.0f), Vec2(35.0f, 10.0f)};
        const Rect2 parentAll(Vec2(0.0f, 0.0f), Vec2(40.0f, 20.0f));

        auto eval4Bits = [&](Span<const SpriteMaskDef2D> active, const Rect2* parent, MaskInteraction2D mode) -> uint32_t {
            uint32_t bits = 0u;
            for (int i = 0; i < 4; ++i) {
                if (EvaluateSpriteMaskPoint2D(pts[i], parent, active, mode)) {
                    bits |= (1u << (3 - i));
                }
            }
            return bits;
        };

        const SpriteMaskDef2D onlyM1[1] = {m1};
        const SpriteMaskDef2D both[2] = {m1, m2};
        const SpriteMaskDef2D onlyM2[1] = {m2};

        // Order 0 & 6: empty -> Inside 0000, Outside 1111, Ignore 1111
        NOVA_CHECK(ctx, eval4Bits({}, &parentAll, MaskInteraction2D::VisibleInsideMask) == 0b0000u);
        NOVA_CHECK(ctx, eval4Bits({}, &parentAll, MaskInteraction2D::VisibleOutsideMask) == 0b1111u);
        NOVA_CHECK(ctx, eval4Bits({}, &parentAll, MaskInteraction2D::None) == 0b1111u);
        // Order 1,2: M1 -> Inside 1100, Outside 0011, Ignore 1111
        NOVA_CHECK(ctx, eval4Bits(Span<const SpriteMaskDef2D>(onlyM1, 1u), &parentAll, MaskInteraction2D::VisibleInsideMask) == 0b1100u);
        NOVA_CHECK(ctx, eval4Bits(Span<const SpriteMaskDef2D>(onlyM1, 1u), &parentAll, MaskInteraction2D::VisibleOutsideMask) == 0b0011u);
        NOVA_CHECK(ctx, eval4Bits(Span<const SpriteMaskDef2D>(onlyM1, 1u), &parentAll, MaskInteraction2D::None) == 0b1111u);
        // Order 3: M1 & M2 -> Inside 1110, Outside 0001, Ignore 1111
        NOVA_CHECK(ctx, eval4Bits(Span<const SpriteMaskDef2D>(both, 2u), &parentAll, MaskInteraction2D::VisibleInsideMask) == 0b1110u);
        NOVA_CHECK(ctx, eval4Bits(Span<const SpriteMaskDef2D>(both, 2u), &parentAll, MaskInteraction2D::VisibleOutsideMask) == 0b0001u);
        NOVA_CHECK(ctx, eval4Bits(Span<const SpriteMaskDef2D>(both, 2u), &parentAll, MaskInteraction2D::None) == 0b1111u);
        // Order 4,5 (or after removing M1 at Order 3): M2 -> Inside 0110, Outside 1001, Ignore 1111
        NOVA_CHECK(ctx, eval4Bits(Span<const SpriteMaskDef2D>(onlyM2, 1u), &parentAll, MaskInteraction2D::VisibleInsideMask) == 0b0110u);
        NOVA_CHECK(ctx, eval4Bits(Span<const SpriteMaskDef2D>(onlyM2, 1u), &parentAll, MaskInteraction2D::VisibleOutsideMask) == 0b1001u);
        NOVA_CHECK(ctx, eval4Bits(Span<const SpriteMaskDef2D>(onlyM2, 1u), &parentAll, MaskInteraction2D::None) == 0b1111u);

        // Move point 2 (15,10) outside parent clip (e.g., parent clip height [0, 5) for P1 check -> clip out P1):
        // Better: move P1 outside parent rect [0,10) U ... use a parent rect [0, 12) so P1=(15,10) is outside!
        const Rect2 parentExcludesP1(Vec2(0.0f, 0.0f), Vec2(12.0f, 20.0f));
        NOVA_CHECK(ctx, !EvaluateSpriteMaskPoint2D(pts[1], &parentExcludesP1, Span<const SpriteMaskDef2D>(both, 2u),
                                                  MaskInteraction2D::VisibleInsideMask));
        NOVA_CHECK(ctx, !EvaluateSpriteMaskPoint2D(pts[1], &parentExcludesP1, Span<const SpriteMaskDef2D>(both, 2u),
                                                  MaskInteraction2D::VisibleOutsideMask));
        NOVA_CHECK(ctx, !EvaluateSpriteMaskPoint2D(pts[1], &parentExcludesP1, Span<const SpriteMaskDef2D>(both, 2u),
                                                  MaskInteraction2D::None));

        // --- Part B: Sweep-Line Resolver Exact Op Counts (order-mask.md §7: 1+2+1=4 writes, 2+1=3 clears) ---
        MaskSweepResolver2D resolver;
        NOVA_CHECK(ctx, resolver.Initialize(alloc.Context(), 64u).IsOk());
        StencilBitAllocator2D bitAlloc(0x0Fu); // Protect high 4 sentinel bits 0xF0!
        MaskCapabilities2D caps{};
        caps.hasStencilAttachment = true;
        caps.depthStencilFormat = rhi::Format::D24UnormS8Uint;
        caps.availableSamplerUnits = 4u;

        // Receivers at Orders 0, 1, 3, 4, 6 (plus an Ignore sibling at Order 3).
        const MaskReceiver2D receivers[6] = {
            {0u, 0, 0, MaskInteraction2D::VisibleInsideMask},  // skipped (empty set)
            {1u, 0, 1, MaskInteraction2D::VisibleInsideMask},  // set {M1}: 1 write
            {2u, 0, 3, MaskInteraction2D::VisibleInsideMask},  // set {M1, M2}: 1 clear + 2 writes
            {3u, 0, 3, MaskInteraction2D::None},               // ignore local: must not leak local bit
            {4u, 0, 4, MaskInteraction2D::VisibleOutsideMask}, // set {M2}: 1 clear + 1 write (redraws M2!)
            {5u, 0, 6, MaskInteraction2D::VisibleOutsideMask}, // empty set: draws everywhere
        };
        const auto sweepRes =
            resolver.ResolveDomain(1u, 1u, 0u, 0u, &parentAll, Span<const SpriteMaskDef2D>(both, 2u),
                                   Span<const MaskReceiver2D>(receivers, 6u), caps, bitAlloc);
        NOVA_CHECK(ctx, sweepRes.IsOk());
        if (sweepRes.IsOk()) {
            NOVA_CHECK(ctx, sweepRes.Value().selectedPath == MaskResolutionPath2D::Stencil);
            NOVA_CHECK(ctx, sweepRes.Value().stencilWriteCount == 4u); // 1 + 2 + 1
            NOVA_CHECK(ctx, sweepRes.Value().stencilClearCount == 3u); // 2 transition + 1 exit
            NOVA_CHECK(ctx, sweepRes.Value().unionRebuildCount == 3u);
            NOVA_CHECK(ctx, sweepRes.Value().skippedEmptyInsideCount == 1u);
            NOVA_CHECK(ctx, (sweepRes.Value().allocatedBit & 0xF0u) == 0u); // High sentinel bits untouched!
        }
        NOVA_CHECK(ctx, bitAlloc.UsedMask() == 0u); // Cleanly released on exit!

        // Unsorted receivers rejected with InvalidArgument (sweep-line requires non-decreasing layer/order).
        const MaskReceiver2D unsortedRecs[2] = {
            {0u, 0, 5, MaskInteraction2D::VisibleInsideMask},
            {1u, 0, 1, MaskInteraction2D::VisibleInsideMask},
        };
        NOVA_CHECK(ctx, resolver.ResolveDomain(1u, 1u, 0u, 0u, &parentAll, Span<const SpriteMaskDef2D>(onlyM1, 1u),
                                               Span<const MaskReceiver2D>(unsortedRecs, 2u), caps, bitAlloc)
                                .Code() == ErrorCode::InvalidArgument);

        // --- Part C: Stencil Pipeline State Table (P=1, R=1, b=2 from order-mask.md §5) ---
        const auto sClear = MakeStencilPipelineSpec2D(StencilOpRole2D::ClearBit, 1u, 1u, 2u);
        const auto sWrite = MakeStencilPipelineSpec2D(StencilOpRole2D::WriteUnionMember, 1u, 1u, 2u);
        const auto sIn = MakeStencilPipelineSpec2D(StencilOpRole2D::TestVisibleInside, 1u, 1u, 2u);
        const auto sOut = MakeStencilPipelineSpec2D(StencilOpRole2D::TestVisibleOutside, 1u, 1u, 2u);
        const auto sIgn = MakeStencilPipelineSpec2D(StencilOpRole2D::TestIgnoreLocal, 1u, 1u, 2u);
        NOVA_CHECK(ctx, sClear.IsOk() && sClear.Value().readMask == 0u && sClear.Value().writeMask == 2u &&
                            sClear.Value().colorWriteMask == 0u &&
                            sClear.Value().depthStencil.stencilFront.passOp == rhi::StencilOp::Zero);
        NOVA_CHECK(ctx, sWrite.IsOk() && sWrite.Value().readMask == 1u && sWrite.Value().reference == 3u &&
                            sWrite.Value().writeMask == 2u && sWrite.Value().colorWriteMask == 0u &&
                            sWrite.Value().depthStencil.stencilFront.passOp == rhi::StencilOp::Replace);
        NOVA_CHECK(ctx, sIn.IsOk() && sIn.Value().readMask == 3u && sIn.Value().reference == 3u &&
                            sIn.Value().writeMask == 0u && sIn.Value().colorWriteMask == 0x0Fu);
        NOVA_CHECK(ctx, sOut.IsOk() && sOut.Value().readMask == 3u && sOut.Value().reference == 1u &&
                            sOut.Value().writeMask == 0u && sOut.Value().colorWriteMask == 0x0Fu);
        NOVA_CHECK(ctx, sIgn.IsOk() && sIgn.Value().readMask == 1u && sIgn.Value().reference == 1u &&
                            sIgn.Value().writeMask == 0u && sIgn.Value().colorWriteMask == 0x0Fu);

        // --- Part D: Soft-Edge & Continuous Coverage Exact Math (order-mask.md §6) ---
        // Left inner 2 px, width 4 px -> 0.5; other widths 0 -> 1; parent=0.5, elemAlpha=0.8 -> k=0.2
        // Premul (0.4, 0.2, 0.1, 0.5) -> (0.08, 0.04, 0.02, 0.1)
        const SoftEdgeWidths2D soft{4.0f, 0.0f, 0.0f, 0.0f};
        const auto covRes = EvaluateSoftRectCoverage2D(Vec2(12.0f, 15.0f), Rect2(Vec2(10.0f, 10.0f), Vec2(20.0f, 20.0f)), soft);
        NOVA_CHECK(ctx, covRes.IsOk() && ApproxEq(covRes.Value(), 0.5f));
        const auto kRes = EvaluateContinuousMaskScale2D(covRes.Value(), 0.5f, 0.8f, false);
        NOVA_CHECK(ctx, kRes.IsOk() && ApproxEq(kRes.Value(), 0.2f));
        const ColorRGBAF2D premulOut = ApplyContinuousCoveragePremul2D(ColorRGBAF2D{0.4f, 0.2f, 0.1f, 0.5f}, kRes.Value());
        NOVA_CHECK(ctx, ApproxEq(premulOut.r, 0.08f) && ApproxEq(premulOut.g, 0.04f) && ApproxEq(premulOut.b, 0.02f) &&
                            ApproxEq(premulOut.a, 0.1f));
        // Negative soft edge rejected!
        NOVA_CHECK(ctx, ValidateSoftEdgeWidths2D(SoftEdgeWidths2D{-1.0f, 0.0f, 0.0f, 0.0f}).Code() ==
                            ErrorCode::InvalidArgument);

        // --- Part E: Stencil Bit Exhaustion Handling & Recovery Retry ---
        StencilBitAllocator2D smallAlloc(0x03u); // Only 2 writable bits: 0x01 and 0x02
        const auto b0 = smallAlloc.AllocateBit();
        const auto b1 = smallAlloc.AllocateBit();
        NOVA_CHECK(ctx, b0.IsOk() && b1.IsOk() && smallAlloc.AvailableCount() == 0u);

        // 3rd nested mask with no fallback -> MUST preflight-reject with OutOfCapacity and diagnostics!
        MaskCapabilities2D noFallbackCaps = caps;
        noFallbackCaps.allowDirectMaskSample = false;
        noFallbackCaps.allowCoverageTarget = false;
        const auto exhaustFail =
            resolver.ResolveDomain(2u, 3u, 0x03u, 0x03u, &parentAll, Span<const SpriteMaskDef2D>(onlyM1, 1u),
                                   Span<const MaskReceiver2D>(receivers + 1, 1u), noFallbackCaps, smallAlloc);
        NOVA_CHECK(ctx, exhaustFail.Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx, resolver.LastDiagnostics().availableStencilMask == 0u &&
                            resolver.LastDiagnostics().maskDepth == 3u &&
                            (resolver.LastDiagnostics().attemptedPathsMask & kMaskAttemptStencil) != 0u &&
                            (resolver.LastDiagnostics().attemptedPathsMask & kMaskAttemptCoverageTarget) != 0u);
        NOVA_CHECK(ctx, smallAlloc.UsedMask() == 0x03u); // No leaked state!

        // Enable equivalent CoverageTarget fallback -> succeeds via CoverageTarget!
        MaskCapabilities2D covFallbackCaps = caps;
        covFallbackCaps.allowCoverageTarget = true;
        covFallbackCaps.availableCoverageTargets = 1u;
        const auto fallbackOk =
            resolver.ResolveDomain(2u, 3u, 0x03u, 0x03u, &parentAll, Span<const SpriteMaskDef2D>(onlyM1, 1u),
                                   Span<const MaskReceiver2D>(receivers + 1, 1u), covFallbackCaps, smallAlloc);
        NOVA_CHECK(ctx, fallbackOk.IsOk() && fallbackOk.Value().selectedPath == MaskResolutionPath2D::CoverageTarget);

        // Release one bit -> retry via Stencil succeeds cleanly!
        NOVA_CHECK(ctx, smallAlloc.ReleaseBit(b1.Value()).IsOk());
        const auto retryOk =
            resolver.ResolveDomain(2u, 2u, 0x01u, 0x01u, &parentAll, Span<const SpriteMaskDef2D>(onlyM1, 1u),
                                   Span<const MaskReceiver2D>(receivers + 1, 1u), noFallbackCaps, smallAlloc);
        NOVA_CHECK(ctx, retryOk.IsOk() && retryOk.Value().selectedPath == MaskResolutionPath2D::Stencil &&
                            retryOk.Value().allocatedBit == 0x02u);
        NOVA_CHECK(ctx, smallAlloc.UsedMask() == 0x01u);

        // --- Part F: 65,537 Distinct Clip States Integrity (order-mask.md §8) ---
        Graphics2D clipG;
        NOVA_CHECK(ctx, clipG.Initialize(alloc.Context(), 16u, 16u, 16u).IsOk());
        uint32_t idFirst = 0u;
        uint32_t idLast = 0u;
        for (uint32_t i = 0u; i < 65537u; ++i) {
            const rhi::Rect2D r{static_cast<int32_t>(i), 0, 16u, 16u};
            if (clipG.PushClipRect(r).IsErr()) {
                NOVA_CHECK(ctx, false);
                break;
            }
            if (i == 0u) idFirst = clipG.CurrentClipStateId();
            if (i == 65536u) idLast = clipG.CurrentClipStateId();
            (void)clipG.PopClipRect();
        }
        NOVA_CHECK(ctx, clipG.ClipStateCount() == 65537u && idFirst == 1u && idLast == 65537u);
        const ClipState2D* firstClip = clipG.TryGetClipState(idFirst);
        const ClipState2D* lastClip = clipG.TryGetClipState(idLast);
        NOVA_CHECK(ctx, firstClip != nullptr && lastClip != nullptr && firstClip->rect.x == 0 &&
                            lastClip->rect.x == 65536);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ============================================================================
// P11-06: TD-020 Single-Physical-Pass RecordDrawsRange & Batch-Break Diagnostics
// ============================================================================
void TestP11Td020AndDiagnostics(TestContext& ctx) {
    TestAllocator alloc;
    {
        P11NullFixture fx;
        const bool fxOk = fx.Create(alloc.Context());
        NOVA_CHECK(ctx, fxOk);
        if (!fxOk) return;
        const auto texA = fx.MakeTex();

        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 32u, 64u, 64u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 32u, 64u, 64u).IsOk());
        g.SetDefaultPipelines(fx.quadPipe, fx.meshPipe);
        g.SetDefaultSampler(fx.sampler);

        // World canvas batch (batch 0) + Screen UI canvas batch (batch 1).
        g.SetActiveCanvas(1u, kWorldCanvasDefaultOrder, 1u, 1u);
        DrawSubmitOptions worldOpt{};
        worldOpt.sortingGroupId = 10u;
        worldOpt.materialBindingId = 1u;
        NOVA_CHECK(ctx, g.DrawImage(texA, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(0, 0), Vec2(32, 32)), 0.0f, 0.0f,
                                    0xFFFFFFFFu, worldOpt)
                            .IsOk());

        g.SetActiveCanvas(2u, kScreenCanvasDefaultOrder, 2u, 1u);
        DrawSubmitOptions uiOpt{};
        uiOpt.sortingGroupId = 20u;
        uiOpt.materialBindingId = 2u;
        NOVA_CHECK(ctx, g.DrawImage(texA, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(10, 10), Vec2(32, 32)), 0.0f, 0.0f,
                                    0xFFFFFFFFu, uiOpt)
                            .IsOk());

        NOVA_CHECK(ctx, batcher.Compile(g, BatcherConfig{}).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 2u);
        NOVA_CHECK(ctx, Batcher2D::CanMergePhysicalPass(batcher.Batches()[0], batcher.Batches()[1]));
        NOVA_CHECK(ctx, batcher.BreakRecords().Size() == 2u &&
                            batcher.BreakRecords()[1].primaryReason == BatchBreakReason::CanvasOrViewport &&
                            batcher.BreakRecords()[1].sortingGroupId == 20u &&
                            batcher.BreakRecords()[1].materialBindingId == 2u);

        // Path A: Merge World range [0, 1) and UI range [1, 2) inside ONE open physical render pass!
        BatchSubmitConfig sc = fx.MakeSubmitCfg();
        NOVA_CHECK(ctx, batcher.Prepare(g, sc).IsOk());
        rhi::CommandEncoder enc;
        NOVA_CHECK(ctx, enc.Initialize(*fx.device.Get(), alloc.Context()).IsOk());

        // Calling RecordDrawsRange outside an open render pass MUST fail!
        NOVA_CHECK(ctx, batcher.RecordDrawsRange(enc, 0u, 1u).Code() == ErrorCode::InvalidState);

        rhi::RenderPassColorAttachment colorAtt{};
        colorAtt.view = fx.colorView;
        colorAtt.loadOp = rhi::LoadOp::Clear;
        colorAtt.storeOp = rhi::StoreOp::Store;
        rhi::RenderPassDesc passDesc{};
        passDesc.label = StringView("TD020.MergedPass");
        passDesc.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);
        NOVA_CHECK(ctx, enc.BeginRenderPass(passDesc).IsOk());

        const auto rWorld = batcher.RecordDrawsRange(enc, 0u, 1u);
        const auto rUi = batcher.RecordDrawsRange(enc, 1u, 2u);
        NOVA_CHECK(ctx, rWorld.IsOk() && rWorld.Value().drawCallsEncoded == 1u);
        NOVA_CHECK(ctx, rUi.IsOk() && rUi.Value().drawCallsEncoded == 1u);
        NOVA_CHECK(ctx, enc.EndRenderPass().IsOk());
        NOVA_CHECK(ctx, enc.PassCount() == 1u); // Single physical render pass!

        auto cb = enc.Finish();
        NOVA_CHECK(ctx, cb.IsOk());
        if (cb.IsOk()) {
            for (size_t i = 0u; i < batcher.Uploads().Size(); ++i) {
                const auto& u = batcher.Uploads()[i];
                NOVA_CHECK(ctx, fx.device->WriteBuffer(u.buffer, u.offset, u.bytes).IsOk());
            }
            NOVA_CHECK(ctx, fx.device->Submit(cb.Value()).IsOk());
            NOVA_CHECK(ctx, fx.device->Stats().drawCalls == 2u);
        }
        fx.device->CompleteAllSubmissions();

        // Path B/C: Ordered segment with physicalPassBoundaryBefore=true blocks physical pass merge!
        OrderedDrawEntry2D entries[2]{};
        entries[0] = OrderedDrawEntry2D{1u, 0u, 10u, 0u, 0, 0, 0.0f, 0u, {1u, 0u, 0u}, 0u};
        entries[1] = OrderedDrawEntry2D{2u, 1u, 20u, 0u, 0, 0, 0.0f, 0u, {2u, 0u, 0u}, 0u};
        OrderedSegment2D segs[2]{};
        segs[0] = OrderedSegment2D{0u, 1u, 1u, 1u, 10u, 0u, SortingMode2D::NormalPainterOrder, 1u, 1u, false};
        segs[1] = OrderedSegment2D{1u, 1u, 2u, 2u, 20u, 0u, SortingMode2D::NormalPainterOrder, 2u, 1u, true};
        OrderedDrawPlanView2D plan{SortingDomainDesc2D{}, Span<const OrderedDrawEntry2D>(entries, 2u),
                                   Span<const OrderedSegment2D>(segs, 2u), 42u};
        NOVA_CHECK(ctx, batcher.CompileOrdered(g, plan, BatcherConfig{}).IsOk());
        NOVA_CHECK(ctx, batcher.Batches().Size() == 2u &&
                            !Batcher2D::CanMergePhysicalPass(batcher.Batches()[0], batcher.Batches()[1]) &&
                            batcher.Stats().physicalPassBoundaryCount == 1u);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ============================================================================
// P11-07: Quantized Y-Sort Keys, ComposedSortKey2D & SortingDomain2D Hardening
// ============================================================================
void TestP11QuantizedYSortAndDepthGuards(TestContext& ctx) {
    TestAllocator alloc;
    {
        const float kNaN = std::numeric_limits<float>::quiet_NaN();
        const float kInf = std::numeric_limits<float>::infinity();

        // 1. ValidateYSortRange2D & ComputeQuantizedSortKey / ComputeYSortKey fail-closed guards.
        NOVA_CHECK(ctx, ValidateYSortRange2D(YSortRange2D{-100.0f, 100.0f, 24u, false}).IsOk());
        NOVA_CHECK(ctx, ValidateYSortRange2D(YSortRange2D{100.0f, 100.0f, 24u, false}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ValidateYSortRange2D(YSortRange2D{100.0f, -100.0f, 24u, false}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ValidateYSortRange2D(YSortRange2D{kNaN, 100.0f, 24u, false}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ValidateYSortRange2D(YSortRange2D{-100.0f, kInf, 24u, false}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ValidateYSortRange2D(YSortRange2D{-100.0f, 100.0f, 0u, false}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ValidateYSortRange2D(YSortRange2D{-100.0f, 100.0f, 33u, false}).Code() == ErrorCode::InvalidArgument);

        NOVA_CHECK(ctx, ComputeYSortKey(kNaN, 0.0f, 100.0f).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeYSortKey(kInf, 0.0f, 100.0f).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, ComputeQuantizedSortKey(50.0f, 100.0f, 0.0f, 24u, false).Code() == ErrorCode::InvalidArgument);

        // Endpoint clamping, 1-bit & 32-bit extrema, and exact invertY reversal.
        const auto qLo = ComputeQuantizedSortKey(-500.0f, 0.0f, 100.0f, 24u, false);
        const auto qHi = ComputeQuantizedSortKey(500.0f, 0.0f, 100.0f, 24u, false);
        const auto qMid = ComputeQuantizedSortKey(25.0f, 0.0f, 100.0f, 24u, false);
        const auto qMidInv = ComputeQuantizedSortKey(25.0f, 0.0f, 100.0f, 24u, true);
        constexpr uint32_t kMax24 = (1u << 24u) - 1u;
        NOVA_CHECK(ctx, qLo.IsOk() && qLo.Value() == 0u);
        NOVA_CHECK(ctx, qHi.IsOk() && qHi.Value() == kMax24);
        NOVA_CHECK(ctx, qMid.IsOk() && qMidInv.IsOk() && (qMid.Value() + qMidInv.Value() == kMax24));

        const auto q32Hi = ComputeQuantizedSortKey(100.0f, 0.0f, 100.0f, 32u, false);
        const auto q32Lo = ComputeQuantizedSortKey(0.0f, 0.0f, 100.0f, 32u, false);
        const auto q1Hi = ComputeQuantizedSortKey(100.0f, 0.0f, 100.0f, 1u, false);
        NOVA_CHECK(ctx, q32Lo.IsOk() && q32Lo.Value() == 0u && q32Hi.IsOk() && q32Hi.Value() == UINT32_MAX);
        NOVA_CHECK(ctx, q1Hi.IsOk() && q1Hi.Value() == 1u);

        // 2. ComposedSortKey2D signed layer/order bias total-order & SourceOrderKey2D tie-break.
        const ComposedSortKey2D kNegLayer = ComposeSortingGroupKey(INT16_MIN, INT16_MAX, UINT32_MAX, 99u);
        const ComposedSortKey2D kMinusOne = ComposeSortingGroupKey(-1, 0, 0u, 1u);
        const ComposedSortKey2D kZeroA = ComposeSortingGroupKey(0, -10, 500u, 1u);
        const ComposedSortKey2D kZeroB = ComposeSortingGroupKey(0, -10, 500u, 2u);
        const ComposedSortKey2D kMaxLayer = ComposeSortingGroupKey(INT16_MAX, INT16_MIN, 0u, 1u);
        NOVA_CHECK(ctx, kNegLayer.SortingLayer() == INT16_MIN && kNegLayer.OrderInLayer() == INT16_MAX &&
                            kNegLayer.QuantizedKey() == UINT32_MAX);
        NOVA_CHECK(ctx, kNegLayer < kMinusOne && kMinusOne < kZeroA && kZeroA < kZeroB && kZeroB < kMaxLayer);

        // 3. SortingDomain2D with SortingMode2D::QuantizedYSort (forward, inverted, shuffled stability, NaN reject).
        SortingDomain2D sorter;
        NOVA_CHECK(ctx, sorter.Initialize(alloc.Context(), 16u, 32u).IsOk());

        SortingDomainDesc2D qDom{};
        qDom.rootSortMode = SortingMode2D::QuantizedYSort;
        qDom.rootYSortRange = YSortRange2D{-100.0f, 100.0f, 24u, false};

        SortingLeafItem2D qLeaves[4]{};
        qLeaves[0] = SortingLeafItem2D{0u, 0u, 0, 0, {0.0f, 50.0f}, 0.0f, {10u, 0u, 0u}, 0u, 0u, false, true};
        qLeaves[1] = SortingLeafItem2D{1u, 0u, 0, 0, {0.0f, -20.0f}, 0.0f, {20u, 0u, 0u}, 0u, 0u, false, true};
        qLeaves[2] = SortingLeafItem2D{2u, 0u, 0, 0, {0.0f, 10.0f}, 0.0f, {30u, 0u, 0u}, 0u, 0u, false, true};
        qLeaves[3] = SortingLeafItem2D{3u, 0u, 0, 0, {0.0f, 10.0f}, 0.0f, {15u, 0u, 0u}, 0u, 0u, false, true};

        NOVA_CHECK(ctx, sorter.BuildPlan(qDom, Span<const SortingGroupNode2D>{},
                                         Span<const SortingLeafItem2D>(qLeaves, 4u))
                            .IsOk());
        // Expected ascending Y with tie-break by creationOrder: 1 (-20), 3 (10, c=15), 2 (10, c=30), 0 (50).
        NOVA_CHECK(ctx, sorter.Entries().Size() == 4u && sorter.Entries()[0].itemIndex == 1u &&
                            sorter.Entries()[1].itemIndex == 3u && sorter.Entries()[2].itemIndex == 2u &&
                            sorter.Entries()[3].itemIndex == 0u);
        NOVA_CHECK(ctx, sorter.Entries()[0].quantizedSortKey < sorter.Entries()[1].quantizedSortKey &&
                            sorter.Entries()[1].quantizedSortKey == sorter.Entries()[2].quantizedSortKey &&
                            sorter.Entries()[2].quantizedSortKey < sorter.Entries()[3].quantizedSortKey);
        const uint64_t fwdHash = sorter.OrderHash();

        // Reversed input order must yield identical OrderHash!
        SortingLeafItem2D revLeaves[4] = {qLeaves[3], qLeaves[2], qLeaves[1], qLeaves[0]};
        NOVA_CHECK(ctx, sorter.BuildPlan(qDom, Span<const SortingGroupNode2D>{},
                                         Span<const SortingLeafItem2D>(revLeaves, 4u))
                            .IsOk());
        NOVA_CHECK(ctx, sorter.OrderHash() == fwdHash);

        // Inverted Y sort reverses Y order while keeping equal-Y tie-break (3 before 2): 0 (50), 3 (10), 2 (10), 1 (-20).
        qDom.rootYSortRange.invertY = true;
        NOVA_CHECK(ctx, sorter.BuildPlan(qDom, Span<const SortingGroupNode2D>{},
                                         Span<const SortingLeafItem2D>(qLeaves, 4u))
                            .IsOk());
        NOVA_CHECK(ctx, sorter.Entries().Size() == 4u && sorter.Entries()[0].itemIndex == 0u &&
                            sorter.Entries()[1].itemIndex == 3u && sorter.Entries()[2].itemIndex == 2u &&
                            sorter.Entries()[3].itemIndex == 1u);

        // NaN leaf Y rejected fail-closed!
        SortingLeafItem2D nanLeaf = qLeaves[0];
        nanLeaf.anchorPos.y = kNaN;
        NOVA_CHECK(ctx, sorter.BuildPlan(qDom, Span<const SortingGroupNode2D>{},
                                         Span<const SortingLeafItem2D>(&nanLeaf, 1u))
                            .Code() == ErrorCode::InvalidArgument);

        // Direct helpers ComposeSortingGroupYSortKey / ComposeSortingLeafYSortKey.
        const auto leafKeyA = ComposeSortingLeafYSortKey(qLeaves[3], -100.0f, 100.0f, false);
        const auto leafKeyB = ComposeSortingLeafYSortKey(qLeaves[2], -100.0f, 100.0f, false);
        NOVA_CHECK(ctx, leafKeyA.IsOk() && leafKeyB.IsOk() && leafKeyA.Value() < leafKeyB.Value());

        // Exceeding maxGroupDepth rejected cleanly.
        SortingDomainDesc2D shallowDom{};
        shallowDom.maxGroupDepth = 2u;
        SortingGroupNode2D deepChain[3]{};
        deepChain[0] = SortingGroupNode2D{1u, 0u, 0, 0, SortingMode2D::NormalPainterOrder, {0, 1}, YSortRange2D{},
                                          {0, 0}, 0.0f, {1u, 0u, 0u}, 0u, true, false};
        deepChain[1] = SortingGroupNode2D{2u, 1u, 0, 0, SortingMode2D::NormalPainterOrder, {0, 1}, YSortRange2D{},
                                          {0, 0}, 0.0f, {2u, 0u, 0u}, 0u, true, false};
        deepChain[2] = SortingGroupNode2D{3u, 2u, 0, 0, SortingMode2D::NormalPainterOrder, {0, 1}, YSortRange2D{},
                                          {0, 0}, 0.0f, {3u, 0u, 0u}, 0u, true, false};
        NOVA_CHECK(ctx, sorter.BuildPlan(shallowDom, Span<const SortingGroupNode2D>(deepChain, 3u),
                                         Span<const SortingLeafItem2D>{})
                            .Code() == ErrorCode::OutOfCapacity);
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ============================================================================
// P11-08: BatchBreakStats Telemetry, K-Slot Overflow, Clipping & Stencil Guards
// ============================================================================
void TestP11BatchBreakTelemetryAndClipping(TestContext& ctx) {
    TestAllocator alloc;
    {
        P11NullFixture fx;
        const bool fxOk = fx.Create(alloc.Context());
        NOVA_CHECK(ctx, fxOk);
        if (!fxOk) return;

        const auto tex0 = fx.MakeTex();
        const auto tex1 = fx.MakeTex();
        const auto tex2 = fx.MakeTex();

        Graphics2D g;
        Batcher2D batcher;
        NOVA_CHECK(ctx, g.Initialize(alloc.Context(), 32u, 64u, 64u).IsOk());
        NOVA_CHECK(ctx, batcher.Initialize(alloc.Context(), 32u, 64u, 64u).IsOk());
        g.SetDefaultPipelines(fx.quadPipe, fx.meshPipe);
        g.SetDefaultSampler(fx.sampler);

        // Empty clip pop MUST fail with InvalidState.
        NOVA_CHECK(ctx, g.PopClipRect().Code() == ErrorCode::InvalidState);
        NOVA_CHECK(ctx, g.TryGetClipState(0u) == nullptr && g.TryGetClipState(999u) == nullptr);

        // Item 0 + Item 1 (same state, tex0 & tex1 with K=2 -> merged!).
        NOVA_CHECK(ctx, g.DrawImage(tex0, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(0, 0), Vec2(16, 16)), 0, 0, 0xFFFFFFFFu)
                            .IsOk());
        NOVA_CHECK(ctx, g.DrawImage(tex1, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(16, 0), Vec2(16, 16)), 0, 0, 0xFFFFFFFFu)
                            .IsOk());
        // Item 2: 3rd texture tex2 overflows K=2 -> TextureSlotsFull (breaksByTexture += 1).
        NOVA_CHECK(ctx, g.DrawImage(tex2, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(32, 0), Vec2(16, 16)), 0, 0, 0xFFFFFFFFu)
                            .IsOk());
        // Item 3: Blend mode change -> Blend (breaksByBlend += 1).
        DrawSubmitOptions addOpt{};
        addOpt.blendMode = static_cast<uint8_t>(BlendMode2D::Additive);
        NOVA_CHECK(ctx, g.DrawImage(tex2, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(48, 0), Vec2(16, 16)), 0, 0, 0xFFFFFFFFu,
                                    addOpt)
                            .IsOk());
        // Item 4: Nested clip intersection [10,10,50,50] ∩ [30,20,50,50] = [30,20,30,40] -> Clip (breaksByScissorClip += 1).
        NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{10, 10, 50u, 50u}).IsOk());
        NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{30, 20, 50u, 50u}).IsOk());
        const ClipState2D* nestedClip = g.TryGetClipState(g.CurrentClipStateId());
        NOVA_CHECK(ctx, nestedClip != nullptr && nestedClip->rect.x == 30 && nestedClip->rect.y == 20 &&
                            nestedClip->rect.width == 30u && nestedClip->rect.height == 40u);
        NOVA_CHECK(ctx, g.DrawImage(tex2, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(32, 24), Vec2(16, 16)), 0, 0,
                                    0xFFFFFFFFu, addOpt)
                            .IsOk());
        // Disjoint nested clip produces empty clip rect cleanly.
        NOVA_CHECK(ctx, g.PushClipRect(rhi::Rect2D{200, 200, 10u, 10u}).IsOk());
        const ClipState2D* disjointClip = g.TryGetClipState(g.CurrentClipStateId());
        NOVA_CHECK(ctx, disjointClip != nullptr && disjointClip->rect.width == 0u && disjointClip->rect.height == 0u);
        NOVA_CHECK(ctx, g.PopClipRect().IsOk() && g.PopClipRect().IsOk() && g.PopClipRect().IsOk());

        // Item 5: Pipeline change (quadParamPipe) -> Pipeline (breaksByPipeline += 1).
        DrawSubmitOptions pipeOpt = addOpt;
        pipeOpt.pipeline = fx.quadParamPipe;
        pipeOpt.usesInlineParamStream = true;
        pipeOpt.inlineParamWord = 0x00FF0000u;
        NOVA_CHECK(ctx, g.DrawImage(tex2, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(64, 0), Vec2(16, 16)), 0, 0,
                                    0xFFFFFFFFu, pipeOpt)
                            .IsOk());
        // Item 6: Material binding change -> Material (breaksByMaterialParams += 1).
        DrawSubmitOptions matOpt = pipeOpt;
        matOpt.materialBindingId = 42u;
        NOVA_CHECK(ctx, g.DrawImage(tex2, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(80, 0), Vec2(16, 16)), 0, 0,
                                    0xFFFFFFFFu, matOpt)
                            .IsOk());

        BatcherConfig cfg{};
        cfg.maxTextureSlots = 2u;
        NOVA_CHECK(ctx, batcher.Compile(g, cfg).IsOk());

        const BatchBreakStats& bs = batcher.BreakStats();
        const BatchBreakStats projected = SummarizeBatchBreakStats(batcher.Stats());
        NOVA_CHECK(ctx, bs.totalBatches == 6u && bs.mergedDrawCalls == 1u);
        NOVA_CHECK(ctx, bs.breaksByTexture == 1u && bs.breaksByBlend == 1u && bs.breaksByScissorClip == 1u &&
                            bs.breaksByPipeline == 1u && bs.breaksByMaterialParams == 1u);
        NOVA_CHECK(ctx, bs.TotalBreaks() + 1u == bs.totalBatches);
        NOVA_CHECK(ctx, projected.totalBatches == bs.totalBatches && projected.TotalBreaks() == bs.TotalBreaks() &&
                            projected.mergedDrawCalls == bs.mergedDrawCalls);

        // SelectTextureSlotVariant & ApplyTextureVariantSelection negative edge cases.
        const uint32_t pubAll[4] = {1u, 2u, 4u, 8u};
        TextureVariantSelection badSel{};
        NOVA_CHECK(ctx, SelectTextureSlotVariant(2u, 2u, Span<const uint32_t>(pubAll, 4u), badSel).IsErr());
        NOVA_CHECK(ctx, SelectTextureSlotVariant(8u, 0u, Span<const uint32_t>{}, badSel).IsErr());
        BatcherConfig badCfg{};
        NOVA_CHECK(ctx, ApplyTextureVariantSelection(badCfg, badSel).IsErr());

        // Stencil & continuous mask negative guards.
        NOVA_CHECK(ctx, MakeStencilPipelineSpec2D(StencilOpRole2D::TestVisibleInside, 0x01u, 0x02u, 0x04u).Code() ==
                            ErrorCode::InvalidArgument); // parentRef outside parentReadMask
        NOVA_CHECK(ctx, MakeStencilPipelineSpec2D(StencilOpRole2D::TestVisibleInside, 0x01u, 0x01u, 0x01u).Code() ==
                            ErrorCode::InvalidArgument); // localBit overlaps parentReadMask
        NOVA_CHECK(ctx, MakeStencilPipelineSpec2D(StencilOpRole2D::TestVisibleInside, 0x01u, 0x01u, 0x06u).Code() ==
                            ErrorCode::InvalidArgument); // non-power-of-two localBit
        NOVA_CHECK(ctx, MakeStencilPipelineSpec2D(StencilOpRole2D::TestVisibleInside, 0x01u, 0x01u, 0x02u,
                                                  rhi::Format::D32Float)
                            .Code() == ErrorCode::InvalidArgument); // format has no stencil

        StencilBitAllocator2D sba(0x03u);
        NOVA_CHECK(ctx, sba.ReleaseBit(0x01u).IsErr()); // not allocated
        NOVA_CHECK(ctx, sba.ReleaseBit(0x04u).IsErr()); // outside writableMask
        const auto covOut = EvaluateSoftRectCoverage2D(Vec2(0.0f, 0.0f), Rect2(Vec2(10.0f, 10.0f), Vec2(20.0f, 20.0f)),
                                                       SoftEdgeWidths2D{2.0f, 2.0f, 2.0f, 2.0f});
        NOVA_CHECK(ctx, covOut.IsOk() && ApproxEq(covOut.Value(), 0.0f));
        const auto invScale = EvaluateContinuousMaskScale2D(0.25f, 0.5f, 0.8f, true);
        NOVA_CHECK(ctx, invScale.IsOk() && ApproxEq(invScale.Value(), 0.75f * 0.5f * 0.8f));
        const auto clampedScale = EvaluateContinuousMaskScale2D(1.5f, 0.5f, 0.8f, false);
        NOVA_CHECK(ctx, clampedScale.IsOk() && ApproxEq(clampedScale.Value(), 0.4f));
        NOVA_CHECK(ctx, EvaluateContinuousMaskScale2D(std::numeric_limits<float>::quiet_NaN(), 0.5f, 0.8f, false)
                            .Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ctx, EvaluateContinuousMaskScale2D(0.5f, std::numeric_limits<float>::infinity(), 0.8f, false)
                            .Code() == ErrorCode::InvalidArgument);
        const ColorRGBAF2D straightOut = ApplyContinuousCoverageStraight2D(ColorRGBAF2D{0.8f, 0.4f, 0.2f, 0.5f}, 0.5f);
        NOVA_CHECK(ctx, ApproxEq(straightOut.r, 0.8f) && ApproxEq(straightOut.g, 0.4f) &&
                            ApproxEq(straightOut.b, 0.2f) && ApproxEq(straightOut.a, 0.25f));
    }
    NOVA_CHECK(ctx, alloc.ActiveBlocks() == 0u);
}

// ============================================================================
// P11-09: Deterministic OOM Fault Injection & Atomic Rollback / Zero-Leak Checks
// ============================================================================
void TestP11OomRollbackAndZeroLeaks(TestContext& ctx) {
    TestAllocator oomAlloc;
    {
        // 1. Subsystems reject OOM cleanly during Initialize with zero leaked blocks.
        oomAlloc.FailAll();
        {
            Graphics2D g;
            NOVA_CHECK(ctx, g.Initialize(oomAlloc.Context(), 16u, 32u, 32u).Code() == ErrorCode::OutOfMemory);
            Batcher2D b;
            NOVA_CHECK(ctx, b.Initialize(oomAlloc.Context(), 16u, 32u, 32u).Code() == ErrorCode::OutOfMemory);
            SortingDomain2D s;
            NOVA_CHECK(ctx, s.Initialize(oomAlloc.Context(), 16u, 32u).Code() == ErrorCode::OutOfMemory);
            MaskSweepResolver2D m;
            NOVA_CHECK(ctx, m.Initialize(oomAlloc.Context(), 16u).Code() == ErrorCode::OutOfMemory);
            MaterialParamPagePool2D p;
            NOVA_CHECK(ctx, p.Initialize(oomAlloc.Context(), 8u).Code() == ErrorCode::OutOfMemory);
            MaterialSlotTable2D mt;
            NOVA_CHECK(ctx, mt.Initialize(oomAlloc.Context(), 8u).Code() == ErrorCode::OutOfMemory);
            CompositeSlotTable2D cs;
            NOVA_CHECK(ctx, cs.Initialize(oomAlloc.Context(), 8u).Code() == ErrorCode::OutOfMemory);
        }
        NOVA_CHECK(ctx, oomAlloc.ActiveBlocks() == 0u);
        oomAlloc.AllowAll();

        // 2. Atomic multi-segment SubmitSegmentsAtomic rollback on mid-growth OOM (zero half-character!).
        Graphics2D g;
        NOVA_CHECK(ctx, g.Initialize(oomAlloc.Context(), 2u, 4u, 6u).IsOk());
        const rhi::TextureHandle fakeTex = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);
        const rhi::RenderPipelineHandle fakePipe = rhi::MakeHandle<rhi::RenderPipelineTag>(1u, 1u, 1u);
        const rhi::SamplerHandle fakeSamp = rhi::MakeHandle<rhi::SamplerTag>(1u, 1u, 1u);
        g.SetDefaultPipelines(fakePipe, fakePipe);
        g.SetDefaultSampler(fakeSamp);

        // Pre-populate 1 baseline sprite.
        NOVA_CHECK(ctx, g.DrawImage(fakeTex, Rect2(Vec2(0, 0), Vec2(1, 1)), Rect2(Vec2(0, 0), Vec2(8, 8)), 0, 0,
                                    0xFFFFFFFFu)
                            .IsOk());
        const size_t baseItems = g.Items().Size();
        const size_t baseVerts = g.MeshVertices().Size();

        const Vertex2D triVerts[4] = {
            {0.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
            {10.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
            {10.0f, 10.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
            {0.0f, 10.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
        };
        const uint16_t triIdx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
        MultiSegmentEntry2D segs[4]{};
        for (int i = 0; i < 4; ++i) {
            segs[i].kind = Draw2DKind::IndexedMesh20B;
            segs[i].mesh.vertices = Span<const Vertex2D>(triVerts, 4u);
            segs[i].mesh.indices16 = Span<const uint16_t>(triIdx, 6u);
            segs[i].mesh.texture = fakeTex;
            segs[i].mesh.pipeline = fakePipe;
        }

        // Force growth allocation failure during 4-segment (16-vert, 24-index) submit -> must fail with OutOfMemory
        // and leave baseline item intact with zero partial mesh vertices/indices!
        oomAlloc.FailAll();
        const auto oomSegRes = g.SubmitSegmentsAtomic(Span<const MultiSegmentEntry2D>(segs, 4u));
        NOVA_CHECK(ctx, oomSegRes.Code() == ErrorCode::OutOfMemory);
        NOVA_CHECK(ctx, g.Items().Size() == baseItems && g.MeshVertices().Size() == baseVerts &&
                            g.MeshIndices16().IsEmpty() && g.MeshPayloads().IsEmpty());

        // Recovery after OOM clears -> full 4 segments commit cleanly!
        oomAlloc.AllowAll();
        const auto recSegRes = g.SubmitSegmentsAtomic(Span<const MultiSegmentEntry2D>(segs, 4u));
        NOVA_CHECK(ctx, recSegRes.IsOk() && recSegRes.Value() == 4u);
        NOVA_CHECK(ctx, g.Items().Size() == baseItems + 4u && g.MeshVertices().Size() == 16u &&
                            g.MeshIndices16().Size() == 24u);

        // 3. SortingDomain2D growth OOM fails cleanly and recovers on retry.
        SortingDomain2D sorter;
        NOVA_CHECK(ctx, sorter.Initialize(oomAlloc.Context(), 2u, 2u).IsOk());
        SortingLeafItem2D manyLeaves[16]{};
        for (uint32_t i = 0u; i < 16u; ++i) {
            manyLeaves[i] = SortingLeafItem2D{i, 0u, 0, static_cast<int16_t>(15u - i), {0, 0}, 0.0f,
                                              {static_cast<uint64_t>(i + 1u), 0u, 0u}, 0u, 0u, false, true};
        }
        oomAlloc.FailAll();
        NOVA_CHECK(ctx, sorter.BuildPlan(SortingDomainDesc2D{}, Span<const SortingGroupNode2D>{},
                                         Span<const SortingLeafItem2D>(manyLeaves, 16u))
                            .Code() == ErrorCode::OutOfMemory);
        oomAlloc.AllowAll();
        NOVA_CHECK(ctx, sorter.BuildPlan(SortingDomainDesc2D{}, Span<const SortingGroupNode2D>{},
                                         Span<const SortingLeafItem2D>(manyLeaves, 16u))
                            .IsOk() &&
                            sorter.Entries().Size() == 16u);
    }
    NOVA_CHECK(ctx, oomAlloc.ActiveBlocks() == 0u && oomAlloc.ActiveBytes() == 0u);
}

} // namespace

} // namespace nova::render::p11_test

int main() {
    nova::test::TestContext ctx;
    nova::render::p11_test::RunCase(ctx, "P11-01 dual-stream 48B+4B/20B/64B bindings",
                                    nova::render::p11_test::TestP11DualStreams);
    nova::render::p11_test::RunCase(ctx, "P11-02 composite slots & atomic multi-segment reservation",
                                    nova::render::p11_test::TestP11CompositeAndAtomicSegments);
    nova::render::p11_test::RunCase(ctx, "P11-03 V02 material overrides, param pages 1/3/1 & OOB zero-upload",
                                    nova::render::p11_test::TestP11V02MaterialParamPages);
    nova::render::p11_test::RunCase(ctx, "P11-04 V06 SortingGroups, axial tie-break, interleaving & 50k scale",
                                    nova::render::p11_test::TestP11V06SortingGroups);
    nova::render::p11_test::RunCase(ctx, "P11-05 V08 SpriteMask sweep, stencil, soft-edge, exhaustion & 65537 clips",
                                    nova::render::p11_test::TestP11V08MasksAndStencil);
    nova::render::p11_test::RunCase(ctx, "P11-06 TD-020 RecordDrawsRange single-pass merge & break diagnostics",
                                    nova::render::p11_test::TestP11Td020AndDiagnostics);
    nova::render::p11_test::RunCase(ctx, "P11-07 quantized Y-sort keys, ComposedSortKey2D & depth guards",
                                    nova::render::p11_test::TestP11QuantizedYSortAndDepthGuards);
    nova::render::p11_test::RunCase(ctx, "P11-08 BatchBreakStats telemetry, K-slot overflow, clipping & stencil",
                                    nova::render::p11_test::TestP11BatchBreakTelemetryAndClipping);
    nova::render::p11_test::RunCase(ctx, "P11-09 deterministic OOM injection, rollback & zero-leak checks",
                                    nova::render::p11_test::TestP11OomRollbackAndZeroLeaks);

    std::printf("NOVA_P11_RENDERER2D_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
                static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
                static_cast<unsigned long long>(ctx.failures), static_cast<unsigned long long>(ctx.failedCases));
    return ctx.failures == 0u ? 0 : 1;
}
